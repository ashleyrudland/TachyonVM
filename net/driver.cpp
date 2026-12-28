// One point-to-host virtio-net interface. No forwarding, TAP, or external route.
// The guest's Ethernet and IP headers stay local. The host kernel answers ICMP.
#include "boot.hpp"
#include "hvf.hpp"

#include <Hypervisor/Hypervisor.h>
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {
using namespace tachyon;
using Byte = uint8_t;
constexpr Byte guest_mac[] = {6, 0, 0xac, 0x10, 0, 2};
constexpr Byte host_mac[] = {6, 0, 0xac, 0x10, 0, 1};
constexpr Byte host_ip[] = {172, 16, 0, 1}, guest_ip[] = {172, 16, 0, 2};
constexpr unsigned net_hdr = 12, eth_hdr = 14, frame_limit = 2048;
constexpr unsigned page_size = 16384, slots = 256;
constexpr uint64_t mac = 1u << 5, version_one = 1ull << 32;
static_assert(std::endian::native == std::endian::little);

template<class T>
T load(const Byte* p) {
    T value;
    std::memcpy(&value, p, sizeof(value));
    return value;
}

class LocalICMP {
    int fd_;
    unsigned replies_ = 0;

public:
    LocalICMP() : fd_(socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP)) {
        if (fd_ < 0) throw std::runtime_error("ICMP datagram socket unavailable");
        sockaddr_in local{};
        local.sin_len = sizeof(local);
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        timeval timeout{1, 0};
        if (setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
            connect(fd_, reinterpret_cast<const sockaddr*>(&local), sizeof(local))) {
            close(fd_);
            throw std::runtime_error("cannot connect local ICMP socket");
        }
    }
    ~LocalICMP() { close(fd_); }
    unsigned replies() const { return replies_; }

    // Accept only the test LAN's ARP requests and 64-byte IPv4 echo requests.
    // Return the response length in bytes, including the virtio-net header.
    unsigned respond(Byte* frame, unsigned length) {
        if (length < net_hdr + eth_hdr) return 0;
        auto* eth = frame + net_hdr;
        auto* packet = eth + eth_hdr;
        if (std::memcmp(eth + 6, guest_mac, 6)) return 0;
        unsigned payload = length - net_hdr - eth_hdr;
        if (eth[12] == 8 && eth[13] == 6) {
            constexpr Byte arp_request[] = {0, 1, 8, 0, 6, 4, 0, 1};
            if (payload < 28 || std::memcmp(packet, arp_request, 8) ||
                std::memcmp(packet + 24, host_ip, 4)) return 0;
            packet[7] = 2;
            std::memcpy(packet + 18, packet + 8, 10);
            std::memcpy(packet + 8, host_mac, 6);
            std::memcpy(packet + 14, host_ip, 4);
            payload = 28;
        } else if (eth[12] == 8 && eth[13] == 0) {
            if (payload < 84 || packet[0] != 0x45 || packet[2] || packet[3] != 84 ||
                (packet[6] & 0x3f) || packet[7] || packet[9] != IPPROTO_ICMP ||
                std::memcmp(packet + 12, guest_ip, 4) || std::memcmp(packet + 16, host_ip, 4) ||
                packet[20] != 8 || packet[21]) return 0;
            auto* request = packet + 20;
            Byte answer[128];
            if (send(fd_, request, 64, 0) != 64)
                throw std::runtime_error("loopback ICMP send failed");
            const auto n = recv(fd_, answer, sizeof(answer), 0);
            if (n != 84 || answer[0] != 0x45 || answer[9] != IPPROTO_ICMP ||
                answer[20] || answer[21] || std::memcmp(request + 4, answer + 24, 60))
                throw std::runtime_error("missing or mismatched ICMP echo reply");
            ++replies_;
            // Preserve the kernel's ICMP checksum and payload. Swapping source
            // and destination leaves the original IPv4 header checksum valid.
            std::memcpy(request, answer + 20, 64);
            std::memcpy(packet + 12, host_ip, 4);
            std::memcpy(packet + 16, guest_ip, 4);
            payload = 84;
        } else return 0;
        std::memcpy(eth, guest_mac, 6);
        std::memcpy(eth + 6, host_mac, 6);
        std::memset(frame, 0, net_hdr);
        return net_hdr + eth_hdr + payload;
    }
};

struct Descriptor { uint64_t address; uint32_t size; uint16_t flags, link; };
struct Used { uint32_t head, size; };
static_assert(sizeof(Descriptor) == 16 && sizeof(Used) == 8);

struct Queue {
    uint64_t table, avail, used;
    uint32_t size;
    uint16_t last;
    bool ready;
};

void write_half(uint64_t& dest, unsigned offset, uint32_t value) {
    if (offset & 4) dest = uint32_t(dest) | (uint64_t(value) << 32);
    else dest = (dest & ~uint64_t(0xffffffff)) | value;
}

void irq(bool level) {
    if (hv_gic_set_spi(DeviceSpi, level) != HV_SUCCESS)
        throw std::runtime_error("virtio-net interrupt failed");
}

class Net {
    LocalICMP loopback_;
    Byte* ram_;
    uint32_t* page_;
    Queue queues_[2]{};
    uint32_t selected_ = 0, features_ = 0;
    uint64_t accepted_ = 0;

    void show(unsigned offset, uint32_t value) {
        auto* reg = page_ + offset / 4;
        *reg = value;
        asm volatile("dc cvac, %0; dsb ish" : : "r"(reg) : "memory");
    }

    void reset() {
        queues_[0] = queues_[1] = {};
        selected_ = features_ = accepted_ = 0;
        show(0x10, mac);
        show(0x34, slots);
        show(0x44, 0);
        show(0x60, 0);
        show(0x70, 0);
        irq(false);
    }

    Byte* guest(uint64_t address, uint64_t len) {
        if (len > RamSize || address - RamBase > RamSize - len)
            throw std::runtime_error("virtio-net address outside guest RAM");
        return ram_ + (address - RamBase);
    }

    // Consume one split-ring request. TX gathers a frame. RX scatters a
    // reply. The sole vCPU stays stopped until both completions are visible.
    bool transfer(unsigned which, Byte* frame, unsigned& length, bool& notify) {
        auto& q = queues_[which];
        if (!q.ready) return false;
        auto* avail = guest(q.avail, 4 + 2 * q.size);
        const uint16_t pending = load<uint16_t>(avail + 2) - q.last;
        if (!pending) return false;
        if (pending > q.size) throw std::runtime_error("virtio-net ring overrun");
        auto* table = guest(q.table, q.size * sizeof(Descriptor));
        auto* used = guest(q.used, 4 + q.size * sizeof(Used));
        auto slot = q.last & (q.size - 1);
        auto head = load<uint16_t>(avail + 4 + slot * 2);
        auto index = head;
        unsigned copied = 0;
        const bool tx = which == 1;
        for (unsigned i = 0;; ++i) {
            if (index >= q.size || i >= q.size) throw std::runtime_error("bad virtio-net chain");
            auto d = load<Descriptor>(table + index * sizeof(Descriptor));
            if ((d.flags & ~1u) != (tx ? 0u : 2u)) throw std::runtime_error("bad virtio-net flags");
            auto* data = guest(d.address, d.size);
            if (tx) {
                if (d.size > frame_limit - copied) throw std::runtime_error("oversized TX frame");
                std::memcpy(frame + copied, data, d.size);
                copied += d.size;
            } else {
                auto count = std::min(d.size, length - copied);
                std::memcpy(data, frame + copied, count);
                copied += count;
            }
            if (!(d.flags & 1)) break;
            index = d.link;
        }
        if (tx) length = copied;
        else if (copied != length) throw std::runtime_error("short virtio-net RX buffer");
        Used completion{head, tx ? 0 : copied};
        std::memcpy(used + 4 + slot * sizeof(Used), &completion, sizeof(completion));
        ++q.last;
        std::memcpy(used + 2, &q.last, 2);
        notify |= !(load<uint16_t>(avail) & 1);
        return true;
    }

    void drain() {
        Byte frame[frame_limit];
        unsigned length = 0;
        bool notify = false;
        for (unsigned n = 0; n < slots && transfer(1, frame, length, notify); ++n) {
            length = loopback_.respond(frame, length);
            if (length && !transfer(0, frame, length, notify))
                throw std::runtime_error("no virtio-net receive buffers");
        }
        if (notify) { show(0x60, 1); irq(true); }
    }

public:
    explicit Net(void* ram) : ram_(static_cast<Byte*>(ram)) {
        page_ = static_cast<uint32_t*>(mmap(nullptr, page_size, PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANON, -1, 0));
        if (page_ == MAP_FAILED || hv_vm_map(page_, DeviceBase, page_size, HV_MEMORY_READ)) {
            if (page_ != MAP_FAILED) munmap(page_, page_size);
            throw std::runtime_error("cannot map virtio-net registers");
        }
        show(0, 0x74726976);
        show(4, 2);
        show(8, 1); // network device
        show(12, 0x56445552);
        show(0x100, load<uint32_t>(guest_mac));
        show(0x104, load<uint16_t>(guest_mac + 4));
        reset();
    }
    ~Net() {
        hv_vm_unmap(DeviceBase, page_size);
        munmap(page_, page_size);
    }
    unsigned replies() const { return loopback_.replies(); }

    void store(unsigned offset, uint32_t value) {
        auto* q = selected_ < 2 ? &queues_[selected_] : nullptr;
        switch (offset) {
        case 0x14: show(0x10, value == 0 ? mac : value == 1 ? 1 : 0); break;
        case 0x20: if (features_ < 2) write_half(accepted_, features_ * 4, value); break;
        case 0x24: features_ = value; break;
        case 0x30:
            selected_ = value;
            show(0x34, value < 2 ? slots : 0);
            show(0x44, value < 2 && queues_[value].ready);
            break;
        case 0x38: if (q && !q->ready) q->size = value; break;
        case 0x44:
            if (!q) break;
            if (value && (!std::has_single_bit(q->size) || q->size > slots))
                throw std::runtime_error("invalid virtio-net queue size");
            q->ready = value != 0;
            show(0x44, q->ready);
            break;
        case 0x50: if (value == 1 && (page_[0x70 / 4] & 4)) drain(); break;
        case 0x64: if (value & 1) { show(0x60, 0); irq(false); } break;
        case 0x70:
            if (!value) { reset(); break; }
            if (!(accepted_ & version_one) || (accepted_ & ~(version_one | mac))) value &= ~8u;
            show(offset, value);
            break;
        case 0x80: case 0x84: case 0x90: case 0x94: case 0xa0: case 0xa4:
            if (!q || q->ready) break;
            write_half(offset < 0x90 ? q->table : offset < 0xa0 ? q->avail : q->used, offset, value);
            break;
        }
    }
};
} // namespace

int main() {
    auto ram = mmap(nullptr, RamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (ram == MAP_FAILED) { std::perror("guest RAM"); return 1; }
    int result = 0;
    try {
        auto boot = load_guest(ram, ".assets/Image", ".assets/net.cpio",
                               "console=ttyS0 quiet reboot=k panic=1");
        Machine vm(ram);
        Net net(ram);
        vm.opaque = &net;
        vm.device_store = [](unsigned offset, uint32_t value, void* context) {
            static_cast<Net*>(context)->store(offset, value);
        };
        vm.boot(boot.pc, boot.dtb);
        std::setvbuf(stdout, nullptr, _IOLBF, 0);
        for (;;) {
            int ch = vm.run();
            if (ch == -2) break;
            if (ch >= 0) std::putchar(ch);
        }
        std::printf("kernel replies %u\n", net.replies());
        if (!net.replies()) result = 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "rv-net: %s\n", e.what());
        result = 1;
    }
    munmap(ram, RamSize);
    return result;
}
