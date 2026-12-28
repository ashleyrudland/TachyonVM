#include "virtio.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace tachyon::virtio {
namespace {
// Both supported guest and host architectures are little endian. Guest data
// buffers need not be aligned, so even fixed-size fields use memcpy.
struct Descriptor { uint64_t addr; uint32_t len; uint16_t flags, next; };
struct Used { uint32_t head, length; };
struct BlockRequest { uint32_t type, reserved; uint64_t sector; };
static_assert(sizeof(Descriptor) == 16 && sizeof(Used) == 8 && sizeof(BlockRequest) == 16);
constexpr uint64_t version_one = 1ull << 32;
constexpr uint32_t driver_ok = 4, features_ok = 8, needs_reset = 64, failed = 128;

uint64_t clock_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

uint16_t get16(const uint8_t* data) {
    uint16_t value;
    std::memcpy(&value, data, 2);
    return value;
}

void half(uint64_t& dest, bool high, uint32_t val) {
    if (high) dest = uint32_t(dest) | (uint64_t(val) << 32);
    else dest = (dest & 0xffffffff00000000ull) | val;
}

bool scatter(const Chain& chain, bool write, uint32_t offset, void* data, uint32_t len) {
    uint32_t room = write ? chain.writable : chain.readable;
    if (offset > room || len > room - offset) return false;
    auto* p = static_cast<uint8_t*>(data);
    for (unsigned i = 0; i < chain.count && len; ++i) {
        const Segment& seg = chain.segments[i];
        if (seg.writable != write) continue;
        if (offset >= seg.len) { offset -= seg.len; continue; }
        uint32_t n = seg.len - offset;
        if (n > len) n = len;
        if (write) std::memcpy(seg.data + offset, p, n);
        else std::memcpy(p, seg.data + offset, n);
        len -= n;
        p += n;
        offset = 0;
    }
    return !len;
}
} // namespace

uint8_t* Memory::map(uint64_t addr, uint64_t len) const {
    if (addr >= base && len <= size && addr - base <= size - len)
        return ram + (addr - base);
    if (!extra || len > UINT64_MAX - addr) return nullptr;
    return extra(opaque, addr, len);
}

bool Chain::read(uint32_t offset, void* dst, uint32_t len) const {
    return scatter(*this, false, offset, dst, len);
}

bool Chain::write(uint32_t offset, const void* src, uint32_t len) const {
    return scatter(*this, true, offset, const_cast<void*>(src), len);
}

Device::Device(Memory mem, uint32_t id, unsigned queues, uint64_t features, unsigned size)
    : memory_(mem), id_(id), count_(queues <= 8 ? queues : 0),
      max_size_(size <= 256 ? size : 0), features_(features | version_one) {}

void Device::Bucket::set(uint64_t size, uint64_t ms, uint64_t burst, uint64_t now) {
    if (limit == size && refill == ms && initial == burst) return;
    limit = size;
    refill = ms;
    initial = burst;
    capacity = ms ? double(size) : 0;
    per_ns = capacity ? capacity / (double(ms) * 1000000.0) : 0;
    credit = capacity + double(burst);
    updated = now;
}

bool Device::Bucket::take(unsigned amount, uint64_t now) {
    if (!capacity) return true;
    if (credit < capacity) {
        credit += double(now - updated) * per_ns;
        if (credit > capacity) credit = capacity;
    }
    updated = now;
    // An oversized single request may spend a full bucket and carry debt
    // into the next request. Otherwise it would stay blocked forever.
    if (credit < amount && credit < capacity) return false;
    credit -= amount;
    return true;
}

void Device::set_rate(uint64_t bytes, uint64_t bytes_ms, uint64_t bytes_burst,
                      uint64_t ops, uint64_t ops_ms, uint64_t ops_burst) {
    const uint64_t now = clock_ns();
    bandwidth_.set(bytes, bytes_ms, bytes_burst, now);
    operations_.set(ops, ops_ms, ops_burst, now);
    if (throttled_) drain(0);
}

bool Device::rate_limited() const {
    return bandwidth_.capacity || operations_.capacity;
}

bool Device::charge(unsigned bytes) {
    throttled_ = false;
    if (!rate_limited()) return true;
    const uint64_t now = clock_ns();
    // Commit both debits together. Polling a blocked request must not
    // consume operation tokens as it waits for bandwidth, or vice versa.
    auto ops = operations_, bw = bandwidth_;
    if (!ops.take(1, now) || !bw.take(bytes, now)) {
        throttled_ = true;
        return false;
    }
    operations_ = ops;
    bandwidth_ = bw;
    return true;
}

void Device::poll() {
    if (throttled_) drain(0);
}

bool Device::active() const {
    return (status_ & (driver_ok | features_ok | needs_reset | failed)) ==
           (driver_ok | features_ok);
}

void Device::changed() {
    generation_ = (generation_ + 1) & 255;
    if (active()) interrupts_ |= 2;
}

void Device::fail() {
    if (active()) interrupts_ |= 2;
    status_ |= needs_reset;
}

uint32_t Device::read(unsigned offset, unsigned len) {
    if (len != 1 && len != 2 && len != 4) return 0;
    if (offset >= 0x100) return config_read(offset - 0x100, len);
    if (len != 4) return 0;
    switch (offset) {
    case 0x00: return 0x74726976; // "virt"
    case 0x04: return 2;
    case 0x08: return id_;
    case 0x0c: return 0x59484354; // "TCHY"
    case 0x10: return device_word_ < 2 ? uint32_t(features_ >> (32 * device_word_)) : 0;
    case 0x34: return select_ < count_ ? max_size_ : 0;
    case 0x44: return select_ < count_ && queues_[select_].ready;
    case 0x60: return interrupts_;
    case 0x70: return status_;
    case 0xfc: return generation_;
    default: return 0;
    }
}

void Device::write(unsigned offset, uint32_t value, unsigned len) {
    if (len != 1 && len != 2 && len != 4) return;
    if (offset >= 0x100) { config_write(offset - 0x100, value, len); return; }
    if (len != 4) return;
    switch (offset) {
    case 0x14: device_word_ = value; return;
    case 0x20:
        if (driver_word_ < 2 && !(status_ & features_ok))
            half(negotiated_, driver_word_ != 0, value);
        return;
    case 0x24: driver_word_ = value; return;
    case 0x30: select_ = value; return;
    case 0x50:
        if (value < count_ && queues_[value].ready) {
            if (active()) drain(value);
            else queues_[value].pending = true;
        }
        return;
    case 0x64: interrupts_ &= ~value; return;
    case 0x70:
        if (!value) {
            for (auto& q : queues_) q = {};
            throttled_ = false;
            select_ = device_word_ = driver_word_ = status_ = interrupts_ = 0;
            negotiated_ = 0;
            reset();
            return;
        }
        if ((value & features_ok) && (!(negotiated_ & version_one) ||
            (negotiated_ & ~features_) || !accept_features(negotiated_))) {
            value &= ~(features_ok | driver_ok);
        }
        status_ = (value & 255) | (status_ & needs_reset);
        if (active()) {
            for (unsigned i = 0; i < count_; ++i)
                if (queues_[i].pending) drain(i);
        }
        return;
    }
    if (select_ >= count_) return;
    Queue& q = queues_[select_];
    if (offset == 0x44) {
        if (!value) { q.ready = q.pending = false; q.last = 0; return; }
        if (!q.size || q.size > max_size_ || (q.size & (q.size - 1)) ||
            (q.table & 15) || (q.avail & 1) || (q.used & 3)) { fail(); return; }
        q.ready = true;
    } else if (!q.ready) {
        switch (offset) {
        case 0x38: q.size = value; break;
        case 0x80: case 0x84: half(q.table, offset & 4, value); break;
        case 0x90: case 0x94: half(q.avail, offset & 4, value); break;
        case 0xa0: case 0xa4: half(q.used, offset & 4, value); break;
        }
    }
}

bool Device::describe(const Queue& q, const uint8_t* table, uint16_t head, Chain& chain) {
    chain.count = chain.readable = chain.writable = 0;
    bool writing = false;
    // Only NEXT and WRITE are negotiated. Indirect lists, loops, bad guest
    // addresses and a readable descriptor after a writable one are invalid.
    while (chain.count < q.size) {
        if (head >= q.size) return false;
        Descriptor d;
        std::memcpy(&d, table + head * sizeof(d), sizeof(d));
        if (d.flags & ~3u) return false;
        bool output = d.flags & 2;
        if (writing && !output) return false;
        writing = output;
        uint32_t& total = output ? chain.writable : chain.readable;
        if (d.len > uint32_t(INT32_MAX) - total) return false;
        uint8_t* data = memory_.map(d.addr, d.len);
        if (!data && d.len) return false;
        chain.segments[chain.count++] = {data, d.len, output, d.addr};
        total += d.len;
        if (!(d.flags & 1)) return true;
        head = d.next;
    }
    return false;
}

void Device::drain(unsigned index) {
    if (!active() || index >= count_) return;
    Queue& q = queues_[index];
    if (!q.ready) return;
    q.pending = false;
    auto* table = memory_.map(q.table, 16 * q.size);
    auto* avail = memory_.map(q.avail, 4 + 2 * q.size);
    auto* used = memory_.map(q.used, 4 + 8 * q.size);
    if (!table || !avail || !used) { fail(); return; }
    const uint16_t limit = get16(avail + 2);
    if (uint16_t(limit - q.last) > q.size) { fail(); return; }
    const uint16_t before = q.last;
    Chain chain;
    while (q.last != limit) {
        unsigned slot = q.last & (q.size - 1);
        uint16_t head = get16(avail + 4 + 2 * slot);
        if (!describe(q, table, head, chain)) { fail(); break; }
        int n = process(index, chain);
        if (n < 0) break;
        if (uint32_t(n) > chain.writable) { fail(); break; }
        Used completed{head, uint32_t(n)};
        std::memcpy(used + 4 + 8 * slot, &completed, sizeof(completed));
        ++q.last;
    }
    // The vCPU remains stopped for the whole batch, including poll() calls.
    if (before != q.last) {
        std::memcpy(used + 2, &q.last, 2);
        if (!(get16(avail) & 1)) interrupts_ |= 1;
    }
}

Block::Block(Memory mem, const char* path, bool read_only, bool writeback)
    : Device(mem, 2, 1, (1u << 2) | (1u << 6) | (1u << 10) | (read_only ? 1u << 5 : 0) |
                        (writeback ? 1u << 9 : 0)),
      read_only_(read_only), writeback_(writeback) {
    replace(path);
}

Block::~Block() { if (fd_ >= 0) close(fd_); }

bool Block::replace(const char* path) {
    if (!path) return false;
    int fd = open(path, (read_only_ ? O_RDONLY : O_RDWR) | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return false;
    }
    int old = fd_;
    fd_ = fd;
    sectors_ = uint64_t(st.st_size) / 512;
    // Stable for a file, and distinct when its backing inode is replaced.
    std::memset(serial_, 0, sizeof(serial_));
    std::snprintf(serial_, sizeof(serial_), "%llx-%llx",
                  (unsigned long long)st.st_dev, (unsigned long long)st.st_ino);
    if (old >= 0) { close(old); changed(); }
    return true;
}

uint32_t Block::config_read(unsigned offset, unsigned len) const {
    if (offset > 32 - len) return 0;
    uint32_t value = 0;
    uint8_t buf[32]{};
    uint32_t segments = 254, block_size = 512, optimal_blocks = 128;
    std::memcpy(buf, &sectors_, 8);
    std::memcpy(buf + 12, &segments, 4);
    std::memcpy(buf + 20, &block_size, 4);
    std::memcpy(buf + 28, &optimal_blocks, 4);
    std::memcpy(&value, buf + offset, len);
    return value;
}

namespace {
// The final writable byte is the status, even when scattered across buffers.
// Limit each transfer so repeated guest addresses cannot cause unlimited I/O.
bool transfer(int fd, const Chain& chain, bool input, uint64_t pos, uint32_t left) {
    uint32_t skip = input ? 0 : sizeof(BlockRequest);
    for (unsigned i = 0; i < chain.count && left; ++i) {
        const Segment& seg = chain.segments[i];
        if (seg.writable != input) continue;
        if (skip >= seg.len) { skip -= seg.len; continue; }
        uint8_t* data = seg.data + skip;
        uint32_t len = seg.len - skip;
        skip = 0;
        if (len > left) len = left;
        while (len) {
            ssize_t n = input ? pread(fd, data, len, pos) : pwrite(fd, data, len, pos);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            data += n;
            pos += n;
            left -= n;
            len -= n;
        }
    }
    return !left;
}
} // namespace

int Block::process(unsigned, Chain& chain) {
    if (!chain.writable) return 0;
    uint32_t room = chain.writable - 1, filled = 0;
    uint8_t status = 1; // VIRTIO_BLK_S_IOERR
    BlockRequest req;
    if (fd_ >= 0 && chain.read(0, &req, sizeof(req))) {
        if (req.type == 0 || req.type == 1) {
            bool input = req.type == 0;
            uint32_t bytes = input ? room : chain.readable - sizeof(req);
            if ((input ? chain.readable == sizeof(req) : (!read_only_ && !room)) &&
                bytes <= (32u << 20) && !(bytes % 512) && req.sector <= sectors_ &&
                bytes / 512 <= sectors_ - req.sector) {
                if (!charge(bytes)) return -1;
                if (transfer(fd_, chain, input, req.sector * 512, bytes)) {
                    status = 0;
                    if (input) filled = bytes;
                }
            }
        } else if (req.type == 4) { // FLUSH
            if (!charge(0)) return -1;
            int result = 0;
            if (writeback_ && !read_only_) {
                do { result = fsync(fd_); } while (result && errno == EINTR);
            }
            if (!result) status = 0;
        } else if (req.type == 8) { // GET_ID
            if (!charge(0)) return -1;
            if (room >= sizeof(serial_) && chain.write(0, serial_, sizeof(serial_))) {
                filled = sizeof(serial_);
                status = 0;
            }
        } else status = 2; // VIRTIO_BLK_S_UNSUPP
    }
    chain.write(room, &status, 1);
    return int(filled + 1);
}

Entropy::Entropy(Memory mem) : Device(mem, 4, 1) {
    fd_ = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
}

Entropy::~Entropy() { if (fd_ >= 0) close(fd_); }

int Entropy::process(unsigned, Chain& chain) {
    if (!charge(chain.writable < 65536 ? chain.writable : 65536)) return -1;
    unsigned done = 0;
    for (unsigned i = 0; i < chain.count && done < 65536; ++i) {
        const Segment& seg = chain.segments[i];
        if (!seg.writable) continue;
        unsigned len = seg.len;
        if (len > 65536 - done) len = 65536 - done;
        unsigned off = 0;
        while (off < len) {
            ssize_t n = ::read(fd_, seg.data + off, len - off);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return int(done);
            off += n;
            done += n;
        }
    }
    return int(done);
}
} // namespace tachyon::virtio
