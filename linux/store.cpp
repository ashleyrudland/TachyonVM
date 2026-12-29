#include "store.hpp"
#include "packed.hpp"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fcntl.h>
#include <dirent.h>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <linux/mman.h>
#include <linux/futex.h>
#if defined(TACHYON_API) && defined(__x86_64__)
#include <linux/stat.h>
#endif
#include <sys/syscall.h>
#include <memory>
#include <sys/stat.h>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>

namespace tachyon {
namespace {
using namespace rv;
static_assert(Memory == RamSize);
constexpr size_t Huge = 2 * MiB;
constexpr unsigned Group = Huge / Block;
constexpr uint8_t Narrow = 3;
constexpr unsigned NarrowBytes = Block * 11 / 16;
bool valid_block(const Entry& e, unsigned available) {
    if (e.tag[0] != Narrow) return valid(e, available);
    for (auto t : e.tag) if (t != Narrow) return false;
    return e.bytes == NarrowBytes && e.offset <= available && !(e.offset & 15) &&
           e.bytes <= available - e.offset;
}
constexpr uint64_t Magic = 0x324d564b444c5552ull;
#if defined(__x86_64__)
constexpr unsigned Host = 62;
#else
constexpr unsigned Host = 183;
#endif
struct alignas(4096) Header {
    uint64_t magic;
    uint32_t host, state_size, memory, block, bytes, parts;
    CpuState cpu;
    Entry entries[Blocks];
};
static_assert(sizeof(Header) % 4096 == 0);

void require(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}
[[noreturn]] void fail(const char* what) {
    const int e = errno;
    throw std::runtime_error(std::string(what) + ": " + std::strerror(e));
}
struct File {
    int fd;
    explicit File(int descriptor) : fd(descriptor) { if (fd < 0) fail("open checkpoint"); }
    ~File() { if (fd >= 0) close(fd); }
    void finish() {
        while (fsync(fd))
            if (errno != EINTR) fail("sync checkpoint");
        int f = fd;
        fd = -1;
        if (close(f)) fail("close checkpoint");
    }
};
struct Mapping {
    size_t size;
    Header* data;
    Mapping(int fd, size_t len, bool write) : size(len) {
        data = static_cast<Header*>(mmap(nullptr, len, write ? PROT_READ|PROT_WRITE : PROT_READ,
                                        write ? MAP_SHARED : MAP_PRIVATE, fd, 0));
        if (data == MAP_FAILED) fail("map checkpoint");
    }
    ~Mapping() { munmap(data, size); }
};

#ifdef TACHYON_API
struct OccupancyReader {
    int fd = -1;
    ~OccupancyReader() { if (fd >= 0) close(fd); }
} reader;
#endif

// Only absent pages in a *private anonymous* mapping are known zero. Swapped
// pages count as populated. If pagemap isn't available, inspect every byte.
struct Occupancy {
    bool used[Blocks];
    explicit Occupancy(const Ram& ram) {
        if (ram.layout) std::memcpy(used, ram.populated, sizeof(used));
        else *this = Occupancy(ram.data);
    }
    explicit Occupancy(const uint8_t* ram) {
        std::memset(used, 1, sizeof(used));
        long ps = sysconf(_SC_PAGESIZE);
        if (ps < 4096 || ps > Block || Block % ps) return;
#ifdef TACHYON_API
        int fd = reader.fd >= 0 ? dup(reader.fd) : open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
#else
        int fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
#endif
        if (fd < 0) return;
        constexpr unsigned Count = 256;
        uint64_t entries[Count * (Block / 4096)];
        const unsigned pages = Block / ps;
        const size_t bytes = pages * Count * sizeof(uint64_t);
        for (unsigned b = 0; b < Blocks; b += Count) {
            const auto offset = uintptr_t(ram + b * Block) / ps * 8;
            if (pread(fd, entries, bytes, offset) != ssize_t(bytes)) break;
            for (unsigned i = 0; i < Count; ++i) {
                uint64_t bits = 0;
                for (unsigned j = 0; j < pages; ++j) bits |= entries[i * pages + j];
                used[b+i] = (bits >> 62) != 0;
            }
        }
        close(fd);
    }
};

template<class F> void indexed(int n, F fn) {
    uint32_t next = 0;
    auto work = [&](unsigned index) {
        for (;;) {
            unsigned begin = __atomic_fetch_add(&next, Group, __ATOMIC_RELAXED);
            if (begin >= Blocks) break;
            fn(index, begin);
        }
    };
    std::thread threads[3];
    for (int i = 1; i < n; ++i) threads[i-1] = std::thread(work, i);
    work(0);
    for (int i = 1; i < n; ++i) threads[i-1].join();
}
template<class F> void parallel(int n, F fn) {
    indexed(n, [&](unsigned, unsigned begin) { fn(begin); });
}
void init(Header& h, const CpuState& cpu) {
    h.magic = Magic;
    h.host = Host;
    h.state_size = sizeof(cpu);
    h.memory = RamSize;
    h.block = Block;
    std::memcpy(&h.cpu, &cpu, sizeof(cpu));
}

void describe(Entry& e, const uint8_t* src) {
    classify(e, src);
    // An entire block of small unsigned words can use a
    // narrower representation. Check all bits before packing.
    if (e.bytes == Block && narrow::fits(src, Block)) {
        std::memset(e.tag, Narrow, sizeof(e.tag));
        e.bytes = NarrowBytes;
    }
}

uint32_t measure(Header& h, unsigned begin, const Occupancy& occupied, const Ram& ram) {
    uint32_t length = 0;
    for (unsigned i = begin; i < begin + Group; ++i) {
        if (!occupied.used[i]) continue;
        auto& e = h.entries[i];
        auto src = ram.data + i * Block;
        if (ram.layout && ram.layout[i].bytes != UINT32_MAX) {
            e = ram.layout[i];
        } else {
            describe(e, src);
            if (ram.layout) ram.layout[i] = e;
        }
        length += e.bytes;
    }
    return length;
}
void pack(Header& h, unsigned begin, const Ram& ram, uint8_t* dst, uint32_t at) {
    for (unsigned i = begin; i < begin + Group; ++i) {
        auto& e = h.entries[i];
        if (!e.bytes) continue;
        e.offset = at;
        if (e.tag[0] == Narrow)
            narrow::pack44(dst, ram.data + i * Block, Block);
        else encode(e, dst, ram.data + i * Block);
        at += e.bytes;
        dst += e.bytes;
    }
}
constexpr unsigned Parts = 3;
constexpr const char* Names[] = {"0", "1", "2", "header"};
constexpr int Read = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
struct Input {
    std::unique_ptr<Mapping> header, chunks[Parts];
    const uint8_t* payload[Parts]{};
    explicit Input(const char* path) {
        File in(open(path, Read));
        struct stat s{};
        if (fstat(in.fd, &s)) fail("stat checkpoint");
        unsigned size[Parts]{}, bytes = 0;
        const bool bundle = S_ISDIR(s.st_mode);
        if (bundle) {
            for (unsigned i = 0; i <= Parts; ++i) {
                File part(openat(in.fd, Names[i], Read));
                if (fstat(part.fd, &s)) fail("stat checkpoint member");
                require(S_ISREG(s.st_mode) && s.st_size >= 0 && s.st_size <= off_t(RamSize),
                        "invalid checkpoint member");
                if (i == Parts) {
                    require(s.st_size == off_t(sizeof(Header)), "invalid checkpoint header");
                    header = std::make_unique<Mapping>(part.fd, sizeof(Header), false);
                } else if (s.st_size) {
                    size[i] = s.st_size;
                    bytes += size[i];
                    chunks[i] = std::make_unique<Mapping>(part.fd, size[i], false);
                    payload[i] = reinterpret_cast<const uint8_t*>(chunks[i]->data);
                }
            }
        } else {
            require(S_ISREG(s.st_mode) && s.st_size >= off_t(sizeof(Header)) &&
                    s.st_size <= off_t(sizeof(Header) + RamSize), "invalid checkpoint length");
            header = std::make_unique<Mapping>(in.fd, s.st_size, false);
            size[0] = bytes = s.st_size - sizeof(Header);
            payload[0] = reinterpret_cast<const uint8_t*>(header->data + 1);
        }
        const auto& h = *header->data;
        require(h.magic == Magic && h.host == Host && h.state_size == sizeof(CpuState) &&
                h.memory == RamSize && h.block == Block && h.bytes == bytes && bytes <= RamSize &&
                h.parts == (bundle ? Parts : 0), "incompatible checkpoint");
        for (auto e : h.entries) {
            const unsigned i = e.offset / RamSize;
            e.offset %= RamSize;
            require(i < (bundle ? Parts : 1) && valid_block(e, size[i]), "invalid checkpoint directory");
        }
    }
};

bool write_all(int fd, const void* data, size_t n) {
    const auto* p = static_cast<const uint8_t*>(data);
    while (n) {
        auto count = write(fd, p, n);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        p += count;
        n -= count;
    }
    return true;
}
void discard(const char* path) {
    const int d = open(path, Read | O_DIRECTORY);
    if (d < 0) return;
    for (auto name : Names) unlinkat(d, name, 0);
    close(d);
    rmdir(path);
}

// A monitor can alternate paused files and live directories at one path.
// rename cannot swap unlike types. Validate the old image before exchange.
void commit(const char* tmp, const char* path) {
    if (!rename(tmp, path)) return;
    if (errno != ENOTEMPTY && errno != EEXIST && errno != ENOTDIR && errno != EISDIR)
        fail("publish checkpoint");
    Input old(path);
    bool bundle = old.header->data->parts == Parts;
    if (bundle) {
        File dir(open(path, Read | O_DIRECTORY));
        // Linux dirent64 records match the 64-bit host dirent layout.
        alignas(dirent) char block[4096];
        for (;;) {
            long n = syscall(SYS_getdents64, dir.fd, block, sizeof(block));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) fail("list checkpoint");
            if (!n) break;
            for (long pos = 0; pos < n;) {
                auto* item = reinterpret_cast<const dirent*>(block + pos);
                const char* name = item->d_name;
                bool known = !std::strcmp(name, ".") || !std::strcmp(name, "..");
                for (auto member : Names) known |= !std::strcmp(name, member);
                require(known, "unexpected files in checkpoint directory");
                pos += item->d_reclen;
            }
        }
    }
    constexpr unsigned Exchange = 2; // RENAME_EXCHANGE
    if (syscall(SYS_renameat2, AT_FDCWD, tmp, AT_FDCWD, path, Exchange)) fail("replace checkpoint");
    if (bundle) discard(tmp);
    else if (unlink(tmp)) fail("retire previous checkpoint");
}

}

Ram::Ram() {
    auto start = static_cast<uint8_t*>(mmap(nullptr, RamSize + Huge, PROT_READ|PROT_WRITE,
                                           MAP_PRIVATE|MAP_ANONYMOUS, -1, 0));
    if (start == MAP_FAILED) fail("reserve guest RAM");
    size_t prefix = (-uintptr_t(start)) & (Huge - 1);
    data = start + prefix;
    if (prefix) munmap(start, prefix);
    munmap(data + RamSize, Huge - prefix);
    madvise(data, RamSize, MADV_HUGEPAGE);
}
Ram::~Ram() { munmap(data, RamSize); }

#ifdef TACHYON_API
void retain_occupancy_reader() {
    if (reader.fd < 0) reader.fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
}

namespace {
constexpr off_t PreparedSize = sizeof(Header) + RamSize;
void sync_prepared(int fd) {
    while (fsync(fd)) if (errno != EINTR) fail("sync prepared snapshot");
}
void write_at(int fd, off_t where, const void* data, size_t bytes) {
    auto* p = static_cast<const uint8_t*>(data);
    while (bytes) {
        auto n = pwrite(fd, p, bytes, where);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) fail("write prepared snapshot");
        require(n > 0, "short prepared snapshot write");
        where += n;
        p += n;
        bytes -= n;
    }
}
void read_at(int fd, off_t where, void* data, size_t bytes) {
    auto* p = static_cast<uint8_t*>(data);
    while (bytes) {
        auto n = pread(fd, p, bytes, where);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) fail("read prepared snapshot");
        require(n > 0, "truncated prepared snapshot");
        where += n;
        p += n;
        bytes -= n;
    }
}
}

PreparedImage::~PreparedImage() { if (fd >= 0) close(fd); }

void PreparedImage::prepare(const char* path, const Ram& ram, bool logged) {
    File out(open(path, O_RDWR | O_EXCL | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
#ifdef __x86_64__
    sealed = false;
#endif
    try {
        // The header stays a hole. The kernel copies guest bytes while the
        // vCPUs and DMA are live. Any torn blocks are repaired at completion.
        if (ftruncate(out.fd, PreparedSize)) fail("size prepared snapshot");
        const Occupancy occupied(ram.data);
#ifdef __x86_64__
        std::memcpy(present, occupied.used, sizeof(present));
        // Disjoint mappings avoid serializing every write under one inode
        // lock. Never touch an unallocated file page when tmpfs is full.
        // Failed/unsupported population falls back to checked pwrite.
        uint32_t fallback = 1;
#ifdef MADV_POPULATE_WRITE
        if (logged) {
            auto* payload = static_cast<uint8_t*>(mmap(nullptr, RamSize, PROT_READ | PROT_WRITE,
                                                        MAP_SHARED, out.fd, sizeof(Header)));
            if (payload != MAP_FAILED) {
                fallback = 0;
                parallel(3, [&](unsigned begin) {
                    if (rv::load(&fallback)) return;
                    for (unsigned i = begin; i < begin + Group;) {
                        if (!present[i]) { ++i; continue; }
                        auto first = i++;
                        while (i < begin + Group && present[i]) ++i;
                        auto* dst = payload + first * Block;
                        auto bytes = (i - first) * Block;
                        if (madvise(dst, bytes, MADV_POPULATE_WRITE)) {
                            rv::publish(&fallback, 1);
                            return;
                        }
                        std::memcpy(dst, ram.data + first * Block, bytes);
                    }
                });
                // Each munmap takes the process's memory-map write lock.
                // Give KVM faults a chance to run between small releases,
                // instead of blocking the guest on a 512 MiB teardown.
                constexpr size_t span = 16 * MiB;
                static_assert(RamSize % span == 0);
                for (size_t at = 0; at < RamSize; at += span) {
                    if (munmap(payload + at, span)) {
                        munmap(payload + at, RamSize - at);
                        break;
                    }
                    syscall(SYS_sched_yield);
                }
            }
        }
#endif
        if (fallback) {
            for (unsigned i = 0; i < Blocks;) {
                if (!present[i]) { ++i; continue; }
                const unsigned first = i++;
                while (i < Blocks && i - first < Group && present[i]) ++i;
                write_at(out.fd, sizeof(Header) + first * Block, ram.data + first * Block, (i - first) * Block);
            }
        }
#else
        (void)logged;
        for (unsigned i = 0; i < Blocks; ++i)
            if (occupied.used[i])
                write_at(out.fd, sizeof(Header) + i * Block, ram.data + i * Block, Block);
#endif
        sync_prepared(out.fd);
    } catch (...) {
        unlink(path);
        throw;
    }
    if (fd >= 0) close(fd);
    fd = out.fd;
    out.fd = -1;
}

void PreparedImage::validate(const char* path) const {
    require(fd >= 0, "no prepared snapshot");
    struct stat pinned{}, current{};
    if (fstat(fd, &pinned) || lstat(path, &current)) fail("stat prepared snapshot");
    require(S_ISREG(current.st_mode) && pinned.st_nlink == 1 && pinned.st_dev == current.st_dev &&
            pinned.st_ino == current.st_ino && pinned.st_size == PreparedSize,
            "prepared snapshot replaced or resized");
    uint64_t magic;
    read_at(fd, 0, &magic, sizeof(magic));
    require(!magic, "prepared snapshot header changed");
}

#ifdef __x86_64__
void PreparedImage::patch(const Ram& ram, const uint64_t* map, unsigned first, unsigned count) {
    require(fd >= 0 && first <= Words && count <= Words - first, "invalid dirty page range");
    for (unsigned i = first; i < first + count; ++i) {
        auto bits = map[i];
        while (bits) {
            const unsigned bit = __builtin_ctzll(bits);
            const auto tail = ~(bits >> bit);
            const unsigned n = tail ? __builtin_ctzll(tail) : 64;
            const unsigned offset = (i * 64 + bit) * 4096;
            write_at(fd, sizeof(Header) + offset, ram.data + offset, n * 4096);
            present[offset / Block] = true;
            present[(offset + n * 4096 - 1) / Block] = true;
            bits &= n == 64 ? 0 : ~(((uint64_t(1) << n) - 1) << bit);
        }
    }
}

void PreparedImage::seal_copy() {
    // Allocate and zero every remaining part of the header before pausing.
    // The leading magic stays zero until CPU, RAM and directory are durable.
    auto h = std::make_unique<Header>();
    h->host = Host;
    h->state_size = sizeof(CpuState);
    h->memory = RamSize;
    h->block = Block;
    h->bytes = RamSize;
    write_at(fd, 0, h.get(), sizeof(*h));
    sync_prepared(fd);
    struct statx st{};
    if (!syscall(SYS_statx, fd, "", 0x1000 /* AT_EMPTY_PATH */, STATX_MTIME, &st) &&
        (st.stx_mask & STATX_MTIME)) {
        seconds = st.stx_mtime.tv_sec;
        nanos = st.stx_mtime.tv_nsec;
        sealed = true;
    }
}

unsigned PreparedImage::complete(const char* path, const CpuState& cpu, const Ram& ram) {
    return finish_logged(path, cpu, ram, nullptr);
}

unsigned PreparedImage::finish_logged(const char* path, const CpuState& cpu, const Ram& ram, const uint64_t* map) {
    // Retry by full comparison if a short write or failed sync consumed bits.
    struct statx st{};
    const bool logged = map && sealed &&
        !syscall(SYS_statx, fd, "", 0x1000 /* AT_EMPTY_PATH */, STATX_MTIME, &st) &&
        (st.stx_mask & STATX_MTIME) && st.stx_mtime.tv_sec == seconds && st.stx_mtime.tv_nsec == nanos;
    sealed = false;
#else
unsigned PreparedImage::complete(const char* path, const CpuState& cpu, const Ram& ram) {
#endif
    validate(path);
    unsigned changed = 0;
#ifdef __x86_64__
    if (logged) {
        require(cpu.count > 0 && cpu.count <= MaxVcpus, "invalid prepared vCPU count");
        patch(ram, map, 0, Words);
        Entry entries[Blocks]{};
        for (unsigned i = 0; i < Blocks; ++i) {
            if (!present[i]) continue;
            changed += uint32_t(map[i / 2] >> (32 * (i % 2))) != 0;
            auto& e = entries[i];
            e.offset = i * Block;
            e.bytes = Block;
            std::memset(e.tag, Raw, sizeof(e.tag));
        }
        write_at(fd, offsetof(Header, cpu), &cpu, offsetof(CpuState, cores) + cpu.count * sizeof(CoreState));
        write_at(fd, offsetof(Header, entries), entries, sizeof(entries));
    } else
#endif
    {
        auto h = std::make_unique<Header>();
        init(*h, cpu);
        h->magic = 0;
        h->bytes = RamSize;
        auto buffer = std::make_unique<uint8_t[]>(Huge);
        auto zero = std::make_unique<uint8_t[]>(Block);
        // Compare the actual file to stopped RAM. This includes DMA, writes
        // back to zero, and pages that were absent during the initial scan.
        for (unsigned base = 0; base < RamSize; base += Huge) {
            read_at(fd, sizeof(Header) + base, buffer.get(), Huge);
            for (unsigned off = base; off < base + Huge; off += Block) {
                auto* p = ram.data + off;
                if (std::memcmp(buffer.get() + (off - base), p, Block)) {
                    write_at(fd, sizeof(Header) + off, p, Block);
                    ++changed;
                }
                if (!std::memcmp(p, zero.get(), Block)) continue;
                auto& e = h->entries[off / Block];
                e.offset = off;
                e.bytes = Block;
                std::memset(e.tag, Raw, sizeof(e.tag));
            }
        }
        write_at(fd, 0, h.get(), sizeof(*h));
    }
    sync_prepared(fd);
    validate(path);
    try {
        write_at(fd, 0, &Magic, sizeof(Magic));
        sync_prepared(fd);
    } catch (...) {
        const uint64_t invalid = 0;
        write_at(fd, 0, &invalid, sizeof(invalid));
        sync_prepared(fd);
        throw;
    }
    close(fd);
    fd = -1;
    return changed;
}
#endif

void seed_mirror(const Ram& source, Ram& mirror) {
    const Occupancy occupied(source.data);
    // Classify only the private copy. Dirty pages invalidate the whole
    // affected block before its next encode. Never cache payload bytes.
    mirror.layout = std::make_unique<Entry[]>(Blocks);
    std::memcpy(mirror.populated, occupied.used, sizeof(occupied.used));
    parallel(3, [&](unsigned start) {
        for (unsigned i = start; i < start + Group; ++i)
            if (occupied.used[i]) {
                std::memcpy(mirror.data + i * Block, source.data + i * Block, Block);
                describe(mirror.layout[i], mirror.data + i * Block);
            }
    });
}

void save_image(const char* path, const CpuState& cpu, const Ram& ram, bool live) {
    std::string tmp = std::string(path) + ".XXXXXX";
    File out(mkstemp(tmp.data()));
    try {
        const size_t max = sizeof(Header) + RamSize;
        if (ftruncate(out.fd, max)) fail("size checkpoint");
        uint32_t bytes = 0;
        {
            Mapping view(out.fd, max, true);
            auto& h = *view.data;
            init(h, cpu);
            auto payload = reinterpret_cast<uint8_t*>(view.data + 1);
            const Occupancy occupied(ram.data);
            // Classify and pack each group consecutively so restores can
            // read a whole huge page without competing for its first fault.
            parallel(live ? 3 : 4, [&](unsigned begin) {
                auto length = measure(h, begin, occupied, ram);
                if (!length) return;
                // Disjoint page-aligned writes let the kernel allocate tmpfs
                // pages in parallel without serialising pwrite on one inode.
                const auto stride = (length + 4095u) & ~4095u;
                auto at = __atomic_fetch_add(&bytes, stride, __ATOMIC_RELAXED);
#ifdef MADV_POPULATE_WRITE
                if (length >= Block) madvise(payload + at, stride, MADV_POPULATE_WRITE);
#endif
                pack(h, begin, ram, payload + at, at);
            });
            h.bytes = bytes;
        }
        if (ftruncate(out.fd, sizeof(Header) + bytes)) fail("trim checkpoint");
        out.finish();
        commit(tmp.c_str(), path);
    } catch (...) {
        unlink(tmp.c_str());
        throw;
    }
}

// Reuse scratch buffers and stacks so that starting the encoders after a
// live save does not repeatedly change the vCPU's address space.
struct BundleWriter::Team {
    struct Lane {
        uint32_t phase = 0;
        std::thread thread;
        void signal(unsigned state) {
            publish(&phase, state);
            syscall(SYS_futex, &phase, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
        }
        void wait(unsigned state) {
            while (load(&phase) == state)
                syscall(SYS_futex, &phase, FUTEX_WAIT_PRIVATE, state, nullptr, nullptr, 0);
        }
    } lanes[Parts-1];
    std::unique_ptr<uint8_t[]> scratch{new uint8_t[Parts * Huge]};
    void* task = nullptr;
    void (*execute)(void*, unsigned) = nullptr;
    Team() {
        try {
            for (unsigned i = 1; i < Parts; ++i) {
                lanes[i-1].thread = std::thread([this, i] {
                    auto& lane = lanes[i-1];
                    for (;;) {
                        lane.wait(0);
                        if (load(&lane.phase) == 2) return;
                        execute(task, i);
                        lane.signal(0);
                    }
                });
            }
        } catch (...) { stop(); throw; }
    }
    void stop() {
        for (auto& lane : lanes) {
            lane.signal(2);
            if (lane.thread.joinable()) lane.thread.join();
        }
    }
    ~Team() { stop(); }
    template<class F> void run(F work) {
        task = &work;
        execute = [](void* ptr, unsigned i) { (*static_cast<F*>(ptr))(i); };
        for (auto& lane : lanes) lane.signal(1);
        work(0);
        for (auto& lane : lanes) lane.wait(1);
    }
};
BundleWriter::BundleWriter() : team(std::make_unique<Team>()) {}
BundleWriter::~BundleWriter() = default;
void save_bundle(const char* path, const CpuState& cpu, const Ram& ram) {
    BundleWriter writer;
    writer.save(path, cpu, ram);
}

// Live checkpoints are standalone directories. Each encoder writes its own
// stream. No two threads contend for the same inode or share a file offset.
void BundleWriter::save(const char* path, const CpuState& cpu, const Ram& ram) {
    std::string tmp = std::string(path) + ".XXXXXX";
    if (!mkdtemp(tmp.data())) fail("create checkpoint directory");
    try {
        File dir(open(tmp.c_str(), Read | O_DIRECTORY));
        Header h{};
        init(h, cpu);
        h.parts = Parts;
        const Occupancy occupied(ram);
        std::unique_ptr<File> streams[Parts];
        constexpr int create = O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC;
        for (unsigned i = 0; i < Parts; ++i)
            streams[i] = std::make_unique<File>(openat(dir.fd, Names[i], create, 0600));
        uint32_t next = 0;
        unsigned size[Parts]{}, error[Parts]{};
        auto encode_group = [&](unsigned i, unsigned begin) {
            if (error[i]) return;
            auto n = measure(h, begin, occupied, ram);
            if (!n) return;
            auto* dst = team->scratch.get() + i * Huge;
            pack(h, begin, ram, dst, i * RamSize + size[i]);
            if (!write_all(streams[i]->fd, dst, n)) error[i] = errno ? errno : EIO;
            size[i] += n;
        };
        team->run([&](unsigned i) {
            for (;;) {
                auto begin = __atomic_fetch_add(&next, Group, __ATOMIC_RELAXED);
                if (begin >= Blocks) return;
                encode_group(i, begin);
            }
        });
        for (unsigned i = 0; i < Parts; ++i) {
            if (error[i]) { errno = error[i]; fail("write checkpoint data"); }
            streams[i]->finish();
            h.bytes += size[i];
        }
        File meta(openat(dir.fd, Names[Parts], create, 0600));
        if (!write_all(meta.fd, &h, sizeof(h))) fail("write checkpoint header");
        meta.finish();
        dir.finish();
        commit(tmp.c_str(), path);
    } catch (...) {
        discard(tmp.c_str());
        throw;
    }
}

namespace {
constexpr unsigned Groups = Blocks / Group;
void unpack(const Input& in, unsigned g, uint8_t* dst) {
    const auto& h = *in.header->data;
    for (unsigned j = 0; j < Group; ++j) {
        const auto& e = h.entries[g * Group + j];
        if (!e.bytes) continue;
        const auto* src = in.payload[e.offset / RamSize] + e.offset % RamSize;
        if (e.tag[0] == Narrow) narrow::unpack44(dst + j * Block, src, Block);
        else decode(e, dst + j * Block, src);
    }
}
#if defined(__x86_64__)
// A successful probe leaves both pages mapped. Older kernels and hosts
// with filtered mremap flags use synchronous reconstruction instead.
#ifndef MREMAP_DONTUNMAP
#define MREMAP_DONTUNMAP 4
#endif
constexpr int MoveFlags = MREMAP_MAYMOVE | MREMAP_FIXED | MREMAP_DONTUNMAP;
bool can_move() {
    constexpr size_t size = 4096;
    auto* p = static_cast<uint8_t*>(mmap(nullptr, 2 * size, PROT_READ|PROT_WRITE,
                                          MAP_PRIVATE|MAP_ANONYMOUS, -1, 0));
    if (p == MAP_FAILED) return false;
    bool ok = syscall(SYS_mremap, p, size, size, MoveFlags, p + size) == long(p + size);
    munmap(p, 2 * size);
    return ok;
}
// KVM uses these shared pages from inside device/clock ioctls. They must
// already be present before restoring an enabled paravirtual MSR.
void protect_late(const Input& in, Loader& job) {
    const auto& h = *in.header->data;
#ifdef TACHYON_API
    const auto& msrs = h.cpu.cores[0].msrs;
#else
    const auto& msrs = h.cpu.msrs;
#endif
    require(msrs.nmsrs <= 256, "invalid x86 MSR count");
    bool early[Groups]{};
    for (unsigned i = 0; i < msrs.nmsrs; ++i) {
        const auto& m = msrs.entries[i];
        if (m.index == 0x11 || m.index == 0x12 ||
            (m.index >= 0x4b564d00 && m.index <= 0x4b564dff)) {
            uint64_t addr = m.data & ~0x3full;
            if (m.data && addr < RamSize) early[addr / Huge] = true;
        }
    }
    for (unsigned g = 0; g < Groups; ++g) {
        bool used = false;
        for (unsigned j = 0; j < Group; ++j)
            used |= h.entries[g * Group + j].bytes != 0;
        if (used && early[g]) unpack(in, g, job.base + g * Huge);
        job.phase[g] = used && !early[g] ? Pending : Complete;
    }
    for (unsigned g = 0; g < Groups;) {
        if (job.phase[g] == Complete) { ++g; continue; }
        unsigned first = g++;
        while (g < Groups && job.phase[g] == Pending) ++g;
        if (mprotect(job.base + first * Huge, (g - first) * Huge, PROT_NONE)) fail("guard pending RAM");
    }
}

#ifdef MADV_POPULATE_WRITE
// After decoding, this worker no longer benefits from sharing an SMT core
// with the vCPU. Keep the original mask if no separate core is available.
void avoid_siblings(unsigned cpu) {
    unsigned long mask[16]{};
    if (cpu >= 1024 || syscall(SYS_sched_getaffinity, 0, sizeof(mask), mask) < 0) return;
    char path[96], hex[512];
    std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%u/topology/thread_siblings", cpu);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    auto n = read(fd, hex, sizeof(hex));
    close(fd);
    if (n <= 0 || size_t(n) == sizeof(hex)) return;
    unsigned index = 0;
    while (n && index < 1024) {
        char ch = hex[--n];
        if (ch == ',' || ch == '\n') continue;
        if (ch >= 'A' && ch <= 'F') ch += 'a' - 'A';
        if (!(ch >= '0' && ch <= '9') && !(ch >= 'a' && ch <= 'f')) return;
        unsigned long bits = ch <= '9' ? ch - '0' : ch - 'a' + 10;
        mask[index / 64] &= ~(bits << (index % 64));
        index += 4;
    }
    for (auto bits : mask) if (bits) {
        syscall(SYS_sched_setaffinity, 0, sizeof(mask), mask);
        return;
    }
}

// Look for sequential growth into previously empty RAM. Leave a demand-
// faulted extent between windows so the worker cannot trigger itself.
void follow_growth(Loader& job, const bool* used) {
    constexpr unsigned Window = 15, Stride = 5;
    constexpr long PaceNs = 610000;
    avoid_siblings(job.vcpu);
    auto cancelled_after = [&](long ns) {
        timespec t{0, ns};
        syscall(SYS_futex, &job.cancel, FUTEX_WAIT_PRIVATE, 0, &t, nullptr, 0);
        return load(&job.cancel) != 0;
    };
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage)) return;
    auto observed = usage.ru_minflt;
    auto resident = [&](unsigned g) {
        unsigned char v = 0;
        return !mincore(job.base + g * Huge, 1, &v) && (v & 1);
    };
    unsigned probe = 0;
    // Sample slowly until a stream is confirmed. At a window boundary we
    // need just one residency check. Both idle waits expire within ~40 ms.
    for (unsigned idle = 0; idle < (probe ? 60u : 20u); ++idle) {
        if (cancelled_after(probe ? 550000 : 2000000)) return;
        if (!probe) {
            if (getrusage(RUSAGE_SELF, &usage)) return;
            if (usage.ru_minflt - observed < 4) continue;
            observed = usage.ru_minflt;
            unsigned consecutive = 0;
            for (unsigned g = 0; g < Groups; ++g) {
                if (used[g]) consecutive = 0;
                else if (resident(g)) ++consecutive;
                else if (consecutive >= 3) { probe = g; break; }
                else consecutive = 0;
            }
            if (!probe) continue;
        } else {
            if (!resident(probe)) continue;
            ++probe;
        }
        // Leave the frontier and every fifth extent to demand allocation.
        // Skip memory the guest has reached and spread the remaining hints
        // out. Advice never stores bytes, even if a guest write races it.
        for (unsigned n = 0; n < Window; ++n, ++probe) {
            if (probe >= Groups || used[probe] || load(&job.cancel)) return;
            if (n % Stride == 0 || resident(probe)) continue;
            if (madvise(job.base + probe * Huge, Huge, MADV_POPULATE_WRITE)) return;
            if (n + 1 != Window && cancelled_after(PaceNs)) return;
        }
        if (probe >= Groups || used[probe]) return;
        idle = 0;
    }
}
#endif

void populate(const Input& in, Loader& job) {
    const auto& h = *in.header->data;
    while (load(&job.blocked))
        syscall(SYS_futex, &job.blocked, FUTEX_WAIT_PRIVATE, 1, nullptr, nullptr, 0);
    if (load(&job.cancel) == Loader::DiscardRam) return;
    Ram staging;
    constexpr unsigned Workers = 3;
    madvise(staging.data, Workers * Huge, MADV_NOHUGEPAGE);
    unsigned order[Groups];
    // Mixed groups tend to contain page tables, kernel objects and stacks.
    // Follow with contiguous raw blocks, then regular arithmetic arrays.
    unsigned head = 0, tail = Groups;
    for (unsigned g = Groups; g-- > 0;) {
        size_t bytes = 0;
        for (unsigned j = 0; j < Group; ++j) bytes += h.entries[g * Group + j].bytes;
        if (bytes >= Page && bytes < Huge) order[head++] = g;
        else order[--tail] = g;
    }
    for (auto i = tail; i < Groups; ++i) {
        auto g = order[i];
        if (h.entries[g * Group].bytes == Block) {
            order[i] = order[head];
            order[head++] = g;
        }
    }
#ifdef TACHYON_API
    const auto cr3 = h.cpu.cores[0].sregs.cr3;
    if (cr3 < RamSize) publish(&job.priority, cr3 / Huge);
#else
    if (h.cpu.sregs.cr3 < RamSize) publish(&job.priority, h.cpu.sregs.cr3 / Huge);
#endif
    // A restored Linux process often grows into partially used RAM. For
    // read-only pmem guests retain huge-page eligibility in up to eight
    // sparse regions (at most 16 MiB extra). Empty regions stay untouched.
    unsigned expanded = 0;
    auto materialize = [&](unsigned worker, unsigned g) {
        if (g >= Groups || !claim(job.phase + g, Pending, Encoding)) return;
        // Materialize sparsely occupied extents with base pages. Count decoded
        // pages, not bytes on disk: a short series can fill an entire extent.
        unsigned pages = 0;
        for (unsigned j = 0; j < Group; ++j)
            for (auto tag : h.entries[g * Group + j].tag) pages += tag != Zero;
        // MREMAP_DONTUNMAP moves the PTEs away, leaving a zero-on-demand
        // source. Each worker owns a separate sparse and dense source.
        bool sparse = pages * Page <= 640 * 1024;
        if (sparse && job.prefer_large_pages &&
            __atomic_fetch_add(&expanded, 1u, __ATOMIC_RELAXED) < 8) sparse = false;
        const unsigned slot = worker + (sparse ? 0 : Workers);
        uint8_t* src = staging.data + slot * Huge;
#ifdef MADV_POPULATE_WRITE
        if (pages * Page == Huge) madvise(src, Huge, MADV_POPULATE_WRITE);
#endif
        unpack(in, g, src);
        // Moving one complete anonymous extent replaces the inaccessible
        // reservation in one operation. KVM never observes partial data.
        void* dst = job.base + g * Huge;
        if (syscall(SYS_mremap, src, Huge, Huge, MoveFlags, dst) != long(dst)) {
            std::perror("publish RAM");
            _exit(1);
        }
        publish(job.phase + g, Complete);
        __atomic_add_fetch(&job.published, 1u, __ATOMIC_RELEASE);
        syscall(SYS_futex, &job.published, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
    };
    indexed(Workers, [&](unsigned worker, unsigned first) {
        // Never interrupt an in-flight mapping operation. Stop claiming
        // new extents only when this address space is being destroyed.
        if (load(&job.cancel) == Loader::DiscardRam) return;
        if (load(&job.priority) < Groups)
            materialize(worker, __atomic_exchange_n(&job.priority, Groups, __ATOMIC_ACQ_REL));
        materialize(worker, order[first/Group]);
    });
}
#endif
}
void Loader::join(uint32_t action) {
    if (!job.joinable()) return;
    // Saves, verification and normal scope exit still reconstruct all RAM.
    publish(&cancel, action);
    syscall(SYS_futex, &cancel, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
    // CPU or device restoration may have failed before normal publication.
    if (load(&blocked)) allow_publication();
    job.join();
}
void Loader::allow_publication() {
    publish(&blocked, 0);
    syscall(SYS_futex, &blocked, FUTEX_WAKE_PRIVATE, 0x7fffffff, nullptr, nullptr, 0);
}

bool Loader::available() {
#if defined(__x86_64__)
    return !std::getenv("TACHYON_EAGER") && can_move();
#else
    return false;
#endif
}
bool Loader::fault(void* opaque, uint64_t address) {
    auto& job = *static_cast<Loader*>(opaque);
    if (!job.job.joinable()) return false;
    if (!address) {
        // Some KVM hosts return EFAULT without a GPA. Retry only when at
        // least one whole extent has become accessible since the last retry.
        // Sleep on the counter so the decoder can use a shared CPU. The
        // final sentinel also wakes us if nothing remains to materialize.
        if (job.seen == 0xffffffffu) return false;
        uint32_t ready;
        while ((ready = load(&job.published)) == job.seen)
            syscall(SYS_futex, &job.published, FUTEX_WAIT_PRIVATE, ready, nullptr, nullptr, 0);
        job.seen = ready;
        return true;
    }
    uint64_t offset = address - uintptr_t(job.base);
    if (offset >= RamSize) return false;
    auto g = unsigned(offset / Huge);
    publish(&job.priority, g);
    while (load(job.phase + g) != Complete) syscall(SYS_sched_yield);
    return true;
}

void load_image(const char* path, CpuState& cpu, Ram& fresh, Loader* async) {
    auto view = std::make_unique<Input>(path);
    const auto& h = *view->header->data;
    std::memcpy(&cpu, &h.cpu, sizeof(cpu));
#if defined(__x86_64__)
    if (async && async->kvm && Loader::available()) {
        async->base = fresh.data;
        protect_late(*view, *async);
        async->demand = true;
        async->job = std::thread([source = std::move(view), async]() mutable {
            try {
                populate(*source, *async);
                publish(&async->published, 0xffffffffu);
                syscall(SYS_futex, &async->published, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
#ifdef MADV_POPULATE_WRITE
                if (load(&async->cancel)) return;
                bool used[Groups]{};
                for (unsigned g = 0; g < Groups; ++g)
                    for (unsigned j = 0; j < Group; ++j)
                        used[g] |= source->header->data->entries[g * Group + j].bytes != 0;
                source.reset();
                follow_growth(*async, used);
#endif
            } catch (const std::exception& e) {
                std::fprintf(stderr, "populate RAM: %s\n", e.what());
                _exit(1);
            }
        });
        return;
    }
#else
    (void)async;
#endif
    parallel(4, [&](unsigned i) { unpack(*view, i / Group, fresh.data + i * Block); });
}
}
