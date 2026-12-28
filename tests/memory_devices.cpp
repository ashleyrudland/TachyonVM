// Exercise the devices through real virtio-mmio registers and split rings.
#include "../src/memory_devices.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <sys/mman.h>
#include <unistd.h>

using namespace tachyon::virtio;
namespace {
constexpr uint64_t MiB = 1ull << 20, base = 0x80000000, extra = 1ull << 32;
alignas(16384) uint8_t bytes[4 * MiB];
constexpr unsigned in = 0x10000, out = 0x11000, page = 0x20000;
Memory ram{bytes, base, sizeof(bytes)};
struct Descriptor { uint64_t addr; uint32_t len; uint16_t flags, next; };
struct Ring {
    Descriptor table[8];
    uint16_t flags, available, entries[8];
    uint16_t used_flags, used;
    struct { uint32_t head, len; } completion[8];
};
static_assert(sizeof(Ring) < 1024);
Ring& ring(unsigned q) { return *reinterpret_cast<Ring*>(bytes + q * 1024); }

void start(Device& d, unsigned queues, uint32_t mask = UINT32_MAX) {
    d.write(0x70, 0);
    d.write(0x70, 3);
    for (unsigned i = 0; i < 2; ++i) {
        d.write(0x14, i);
        d.write(0x24, i);
        d.write(0x20, d.read(0x10) & (i ? 1u : mask));
    }
    d.write(0x70, 11);
    for (unsigned i = 0; i < queues; ++i) {
        auto& r = ring(i);
        r = {};
        d.write(0x30, i);
        assert(d.read(0x34) >= 8);
        d.write(0x38, 8);
        d.write(0x80, base + i * 1024);
        d.write(0x90, base + i * 1024 + offsetof(Ring, flags));
        d.write(0xa0, base + i * 1024 + offsetof(Ring, used_flags));
        d.write(0x44, 1);
    }
    d.write(0x70, 15);
}

void submit(Device& d, unsigned q, unsigned readable, unsigned writable = 0, unsigned dest = out) {
    auto& r = ring(q);
    r.table[0] = Descriptor{base + in, readable, uint16_t(writable ? 1 : 0), 1};
    r.table[1] = Descriptor{base + dest, writable, 2, 0};
    r.entries[r.available % 8] = readable ? 0 : 1;
    ++r.available;
    d.write(0x50, q);
    assert(d.active());
}

void restore_into(Device& source, Device& clone) {
    FILE* file = std::tmpfile();
    assert(file);
    int fd = fileno(file);
    DeviceState save(fd, false);
    source.snapshot(save);
    save.finish();
    assert(lseek(fd, 0, SEEK_END) < 128 * 1024); // sparse hotplug
    DeviceState load(fd, true);
    clone.snapshot(load);
    load.finish();
    std::fclose(file);
}

struct Released {
    unsigned count = 0;
    uint64_t addr = 0, len = 0;
    static void record(void* context, uint64_t addr, uint64_t len) {
        auto& self = *static_cast<Released*>(context);
        ++self.count;
        self.addr = addr;
        self.len = len;
    }
};

void test_balloon() {
    Balloon b(ram, BalloonConfig{1, 2, true, true, true});
    Released calls;
    b.reclaim = Released::record;
    b.reclaim_context = &calls;
    assert(b.read(0x08) == 5 && b.read(0x10) == 46 && b.read(0x100) == 256);
    assert(!b.resize(0) && !b.start_hinting(false));
    start(b, 5);
    assert(b.active() && b.resize(3) && !b.resize(5) && b.config().amount_mib == 3);
    assert(b.read(0x60) == 2 && b.read(0x100) == 768 && b.read(0xfc) == 1);
    b.write(0x64, 2);
    b.write(0x100, 42);
    b.write(0x104, 0x34, 1);
    b.write(0x105, 0x12, 1);
    assert(b.statistics().actual_pages == 0x1234 && b.read(0x100) == 768);
    constexpr uint32_t pfn = (base + page) / 4096;
    uint32_t pfns[] = {pfn+2, pfn+1, pfn+3, pfn, pfn+1, UINT32_MAX};
    std::memcpy(bytes+in, pfns, sizeof(pfns));
    submit(b, 0, sizeof(pfns));
    assert(calls.count == 1 && calls.addr == base+page && calls.len == 16384);
    assert(ring(0).used == 1 && b.irq());
    submit(b, 1, sizeof(pfns));
    submit(b, 0, 257 * 4);
    assert(calls.count == 1 && ring(1).used == 1);
    uint16_t tags[] = {4, 5, 16, 15};
    for (unsigned i = 0; i < 4; ++i) {
        uint64_t n = 10000000000ull + i;
        std::memcpy(bytes+in+i*10, &tags[i], 2);
        std::memcpy(bytes+in+i*10+2, &n, 8);
    }
    submit(b, 2, 43);
    auto stats = b.statistics();
    assert(stats.valid == ((1u<<4) | (1u<<5) | (1u<<15)));
    assert(stats.values[15] == 10000000003ull && !ring(2).used);
    assert(!b.set_interval(0) && b.set_interval(1) && ring(2).used == 1);
    submit(b, 2, 40);
    assert(ring(2).used == 1);
    Balloon restored(ram, b.config());
    restore_into(b, restored);
    assert(restored.active() && restored.irq() && restored.statistics().actual_pages == 0x1234);
    assert(restored.statistics().values[15] == 10000000003ull);
    assert(restored.config().stats_polling_interval_s == 1 && ring(2).used == 1);
    usleep(1010000);
    restored.poll();
    assert(ring(2).used == 2);
    assert(b.start_hinting(false));
    auto cmd = b.read(0x108);
    assert(cmd == 2 && b.statistics().guest_cmd == UINT32_MAX);
    std::memcpy(bytes+in, &cmd, 4);
    submit(b, 3, 4);
    submit(b, 3, 0, 16384, page);
    assert(calls.count == 2 && b.statistics().guest_cmd == cmd);
    assert(b.start_hinting(true));
    submit(b, 3, 0, 16384, page);
    assert(calls.count == 2); // stale run
    cmd = b.read(0x108);
    std::memcpy(bytes+in, &cmd, 4);
    submit(b, 3, 4);
    std::memset(bytes+in, 0, 4);
    submit(b, 3, 4);
    assert(b.read(0x108) == 1 && b.statistics().guest_cmd == 0);
    submit(b, 4, 0, 4096, page);
    assert(calls.count == 3 && calls.len == 4096);
    b.write(0x70, 0);
    assert(!b.statistics().valid && !b.statistics().actual_pages && !b.read(0x108));
    Balloon simple(ram, {});
    start(simple, 2);
    assert(!simple.set_interval(1) && !simple.start_hinting(true) && !simple.stop_hinting());
    Balloon report_only(ram, BalloonConfig{0, 0, false, false, true});
    report_only.reclaim = Released::record;
    report_only.reclaim_context = &calls;
    start(report_only, 3);
    submit(report_only, 2, 0, 4096, page);
    assert(calls.count == 4);
}

unsigned ask(Hotplug& device, uint16_t kind, uint64_t addr, uint16_t count) {
    std::memset(bytes+in, 0, 24);
    std::memset(bytes+out, 0xee, 10);
    std::memcpy(bytes+in, &kind, 2);
    std::memcpy(bytes+in+8, &addr, 8);
    std::memcpy(bytes+in+16, &count, 2);
    submit(device, 0, 24, 10);
    auto& r = ring(0);
    assert(r.completion[(r.used-1) % 8].len == 10);
    return bytes[out] + unsigned(bytes[out+8]) * 256;
}

void test_hotplug() {
    void* mapping = mmap(nullptr, 256*MiB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(mapping != MAP_FAILED);
    Memory region{static_cast<uint8_t*>(mapping), extra, 256*MiB};
    Hotplug h(ram, HotplugConfig{256}, region);
    Released calls;
    h.reclaim = Released::record;
    h.reclaim_context = &calls;
    assert(h.read(8) == 24 && h.read(0x100) == 2*MiB && h.read(0x114) == 1);
    assert(!h.resize(128));
    start(h, 1, 0);
    assert(!h.active()); // Driver must not access unplugged blocks.
    start(h, 1);
    assert(h.active() && !h.resize(3) && !h.resize(258) && h.resize(130));
    assert(h.irq() && h.read(0x120) == 256*MiB && h.read(0x130) == 130*MiB);
    assert(ask(h, 0, extra-2*MiB, 1) == 3 && ask(h, 0, extra+1, 1) == 3);
    assert(ask(h, 0, extra+254*MiB, 2) == 3 && ask(h, 0, extra, 0) == 3);
    assert(ask(h, 0, extra, 66) == 1 && !h.status().plugged_size_mib);
    assert(ask(h, 0, extra+126*MiB, 2) == 0 && h.status().plugged_size_mib == 4);
    assert(ask(h, 0, extra+126*MiB, 1) == 3);
    assert(ask(h, 3, extra, 63) == 256 && ask(h, 3, extra, 64) == 512);
    assert(ask(h, 3, extra+126*MiB, 2) == 0);
    submit(h, 0, 23, 10);
    submit(h, 0, 24, 9);
    assert(h.read(0x128) == 4*MiB && !calls.count);
    auto* fresh = static_cast<uint8_t*>(mmap(nullptr, region.size, PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(fresh != MAP_FAILED);
    region.ram[126 * MiB] = 19;
    region.ram[128 * MiB - 1] = 72;
    region.ram[129 * MiB + 6] = 222;
    region.ram[130 * MiB] = 99; // not plugged
    Hotplug restored(ram, HotplugConfig{256}, {fresh, extra, region.size});
    restore_into(h, restored);
    assert(restored.active() && restored.status().plugged_size_mib == 4);
    assert(restored.status().requested_size_mib == 130 && restored.read(0x120) == 256*MiB);
    assert(!std::memcmp(fresh + 126 * MiB, region.ram + 126 * MiB, 4 * MiB));
    auto saved_ring = ring(0);
    assert(!fresh[130 * MiB] && ask(restored, 3, extra + 126 * MiB, 2) == 0);
    assert(munmap(fresh, region.size) == 0);
    // Continue the original device with its original driver's ring position.
    ring(0) = saved_ring;
    assert(h.resize(0) && ask(h, 1, extra+126*MiB, 1) == 0);
    assert(calls.count == 1 && calls.addr == extra+126*MiB && calls.len == 2*MiB);
    start(h, 1);
    assert(h.status().plugged_size_mib == 2);
    assert(ask(h, 2, 0, 0) == 0 && calls.count == 2 && h.read(0x120) == 0);
    assert(h.status().plugged_size_mib == 0);
    bool rejected = false;
    try { Hotplug invalid(ram, HotplugConfig{256,3,128}, region); }
    catch (const std::invalid_argument&) { rejected = true; }
    assert(rejected);
    munmap(mapping, 256*MiB);
}
} // namespace

int main() {
    test_balloon();
    test_hotplug();
    std::puts("virtio balloon, statistics, hinting, reporting and memory hotplug passed");
}
