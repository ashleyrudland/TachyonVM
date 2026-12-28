#include "driver.hpp"
#include "hvf.hpp"

#include <Hypervisor/Hypervisor.h>
#include <bit>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tachyon {
namespace {
constexpr size_t page_bytes = 16 * 1024;
constexpr uint64_t version_one = 1ull << 32, seg_max = 1ull << 2;
constexpr unsigned driver_ok = 4, features_ok = 8;
constexpr unsigned next = 1, writable = 2;
struct Descriptor { uint64_t address; uint32_t size; uint16_t flags, link; };
struct Header { uint32_t type, reserved; uint64_t sector; };
struct Used { uint32_t head, size; };
static_assert(sizeof(Descriptor) == 16 && sizeof(Header) == 16 && sizeof(Used) == 8);
static_assert(std::endian::native == std::endian::little);

template<class T>
T read(const void* ptr) {
    T value;
    std::memcpy(&value, ptr, sizeof(value));
    return value;
}

void interrupt(bool level) {
    if (hv_gic_set_spi(DeviceSpi, level) != HV_SUCCESS)
        throw std::runtime_error("virtio interrupt failed");
}

void write_half(uint64_t& pair, unsigned offset, uint32_t value) {
    if (offset & 4) pair = uint32_t(pair) | (uint64_t(value) << 32);
    else pair = (pair & ~uint64_t(0xffffffff)) | value;
}
} // namespace

BlockDevice::BlockDevice(void* ram, const char* image) : ram_(static_cast<uint8_t*>(ram)) {
    int fd = open(image, O_RDONLY);
    if (fd < 0) throw std::runtime_error("cannot open disk");
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size != capacity) {
        close(fd);
        throw std::runtime_error("expected a 128 MiB regular disk image");
    }
    disk_ = static_cast<uint8_t*>(mmap(nullptr, capacity, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0));
    close(fd);
    if (disk_ == MAP_FAILED) throw std::runtime_error("cannot map disk");
    page_ = static_cast<uint32_t*>(mmap(nullptr, page_bytes, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANON, -1, 0));
    if (page_ == MAP_FAILED || hv_vm_map(page_, DeviceBase, page_bytes, HV_MEMORY_READ) != HV_SUCCESS) {
        if (page_ != MAP_FAILED) munmap(page_, page_bytes);
        munmap(disk_, capacity);
        throw std::runtime_error("cannot map virtio registers");
    }
    show(0, 0x74726976);           // MagicValue
    show(4, 2);                    // modern MMIO
    show(8, 2);                    // block device
    show(12, 0x56445552);          // vendor
    show(0x100, capacity / 512);
    show(0x10c, slots - 2);        // header and status occupy two descriptors
    reset();
}

BlockDevice::~BlockDevice() {
    hv_vm_unmap(DeviceBase, page_bytes);
    munmap(page_, page_bytes);
    munmap(disk_, capacity);
}

uint8_t* BlockDevice::guest(uint64_t address, uint64_t length) {
    if (length > RamSize || address - RamBase > RamSize - length)
        throw std::runtime_error("virtio address outside guest RAM");
    return ram_ + (address - RamBase);
}

void BlockDevice::show(unsigned offset, uint32_t value) {
    auto* reg = page_ + offset / 4;
    *reg = value;
    // The guest maps device registers uncached. Publish the changed cache line.
    asm volatile("dc cvac, %0; dsb ish" : : "r"(reg) : "memory");
}

void BlockDevice::reset() {
    q_ = {};
    feature_word_ = selected_ = accepted_ = 0;
    show(0x10, seg_max);
    show(0x34, slots);
    show(0x44, 0);
    show(0x60, 0);
    show(0x70, 0);
    interrupt(false);
}

void BlockDevice::store(unsigned offset, uint32_t value) {
    switch (offset) {
    case 0x14: show(0x10, value == 0 ? seg_max : value == 1 ? 1 : 0); break;
    case 0x20:
        if (feature_word_ < 2) write_half(accepted_, 4 * feature_word_, value);
        break;
    case 0x24: feature_word_ = value; break;
    case 0x30:
        selected_ = value;
        show(0x34, selected_ ? 0 : slots);
        show(0x44, !selected_ && q_.ready);
        break;
    case 0x38:
        if (!selected_ && !q_.ready) q_.size = value;
        break;
    case 0x44:
        if (selected_) break;
        if (value && (!std::has_single_bit(q_.size) || q_.size > slots))
            throw std::runtime_error("invalid virtqueue size");
        q_.ready = value != 0;
        show(0x44, q_.ready);
        break;
    case 0x50:
        if (!value && q_.ready && (page_[0x70 / 4] & driver_ok)) drain();
        break;
    case 0x64:
        if (value & 1) { show(0x60, 0); interrupt(false); }
        break;
    case 0x70:
        if (!value) { reset(); break; }
        if (!(accepted_ & version_one) || (accepted_ & ~(version_one | seg_max)))
            value &= ~features_ok;
        show(offset, value);
        break;
    case 0x80: case 0x84: case 0x90: case 0x94: case 0xa0: case 0xa4:
        if (selected_ || q_.ready) break;
        write_half(offset < 0x90 ? q_.table : offset < 0xa0 ? q_.avail : q_.used, offset, value);
        break;
    }
}

// One vCPU is stopped throughout the kick. No guest writer can move the ring
// or modify a request as we consume it. Complete a batch with one interrupt.
void BlockDevice::drain() {
    const auto* table = guest(q_.table, q_.size * sizeof(Descriptor));
    const auto* avail = guest(q_.avail, 4 + 2 * q_.size);
    auto* used = guest(q_.used, 4 + 8 * q_.size);
    const auto limit = read<uint16_t>(avail + 2);
    if (uint16_t(limit - q_.last) > q_.size)
        throw std::runtime_error("virtqueue overrun");
    if (limit == q_.last) return;
    while (q_.last != limit) {
        const unsigned slot = q_.last & (q_.size - 1);
        const auto head = read<uint16_t>(avail + 4 + 2 * slot);
        const Used completion{head, request(table, head)};
        std::memcpy(used + 4 + 8 * slot, &completion, sizeof(completion));
        ++q_.last;
    }
    std::memcpy(used + 2, &q_.last, sizeof(q_.last));
    if (!(read<uint16_t>(avail) & 1)) {
        show(0x60, 1);
        interrupt(true);
    }
}

uint32_t BlockDevice::request(const uint8_t* table, uint16_t head) {
    auto descriptor = [&](uint16_t i) {
        if (i >= q_.size) throw std::runtime_error("invalid virtqueue index");
        return read<Descriptor>(table + i * sizeof(Descriptor));
    };
    auto first = descriptor(head);
    if (first.flags != next || first.size != sizeof(Header))
        throw std::runtime_error("invalid block request header");
    const auto header = read<Header>(guest(first.address, sizeof(Header)));
    const bool input = header.type == 0;
    const bool output = header.type == 1;
    const bool identify = header.type == 8;
    uint8_t status = input || output || identify ? 0 : 2; // VIRTIO_BLK_S_UNSUPP
    if ((input || output) && header.sector >= capacity / 512) status = 1;
    auto pos = header.sector * 512;
    uint32_t written = 0;
    auto index = first.link;
    for (unsigned count = 1; count < q_.size; ++count) {
        const auto d = descriptor(index);
        if (!(d.flags & next)) {
            if (d.flags != writable || d.size != 1)
                throw std::runtime_error("invalid block request status");
            *guest(d.address, 1) = status;
            return written + 1;
        }
        index = d.link;
        if (status) continue;
        if (d.flags != (next | (output ? 0 : writable))) {
            status = 1;
            continue;
        }
        auto buffer = guest(d.address, d.size);
        if (identify) {
            constexpr char id[20] = "tachyon-ephemeral";
            if (d.size < sizeof(id) || written) status = 1;
            else { std::memcpy(buffer, id, sizeof(id)); written = sizeof(id); }
        } else if (d.size > capacity - pos || d.size % 512) {
            status = 1;
        } else {
            if (input) { std::memcpy(buffer, disk_ + pos, d.size); written += d.size; }
            else std::memcpy(disk_ + pos, buffer, d.size);
            pos += d.size;
        }
    }
    throw std::runtime_error("unterminated block descriptor chain");
}
} // namespace tachyon
