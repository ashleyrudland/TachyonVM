// Synthetic guest exercising the MMIO interface. Pass two unused paths in a
// private temporary directory. Both are unlinked after a successful test.
#include "virtio.hpp"
#include "../linux/keyboard.hpp"
#include "power.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <unistd.h>
#ifdef TACHYON_VSOCK_TEST
#include "vsock.hpp"
#include <sys/socket.h>
#include <sys/un.h>
#endif

using namespace tachyon::virtio;
namespace {
void check(bool ok, int line) {
    if (!ok) {
        std::fprintf(stderr, "virtio check failed at line %d\n", line);
        std::exit(1);
    }
}
#define EXPECT(ok) check((ok), __LINE__)

struct Image {
    FILE* stream = std::tmpfile();
    int fd;
    explicit Image(Device& d) {
        EXPECT(stream);
        fd = fileno(stream);
        save(d);
    }
    ~Image() { std::fclose(stream); }
    void save(Device& d) {
        DeviceState out(fd, false);
        d.snapshot(out);
        out.finish();
    }
    void load(Device& d) {
        DeviceState in(fd, true);
        d.snapshot(in);
        in.finish();
    }
    void reject(Device& d) {
        try { load(d); }
        catch (const std::runtime_error&) { return; }
        EXPECT(false);
    }
};

void input_devices() {
    tachyon::Keyboard keyboard;
    keyboard.write(true, 0xaa);
    EXPECT(keyboard.read(true) & 1);
    EXPECT(keyboard.read(false) == 0x55);
    EXPECT(keyboard.press() && keyboard.read(false) == 0x14);
    auto saved = keyboard;
    EXPECT(saved.valid() && saved.read(false) == 0x11);
    EXPECT(saved.read(false) == 0xe0 && saved.read(false) == 0x71);
    EXPECT(!(saved.read(true) & 1));
    for (int i = 0; i < 4; ++i) EXPECT(saved.press());
    EXPECT(!saved.press());

    tachyon::PowerButton power;
    uint32_t pins = 1;
    const auto base = tachyon::PowerButton::Address;
    EXPECT(power.access(base + 0x408, &pins, 4, true)); // Both edges
    EXPECT(power.access(base + 0x410, &pins, 4, true)); // Interrupt enable
    EXPECT(power.press() && power.irq());
    auto restored = power;
    EXPECT(restored.valid() && restored.irq());
    EXPECT(restored.access(base + 0x41c, &pins, 4, true) && !restored.irq());
    EXPECT(restored.access(base + 4, &pins, 4, false) && pins == 1 && restored.irq());
    EXPECT(restored.access(base + 4, &pins, 4, false) && pins == 0);
}

constexpr uint64_t base = 0x1'1000'0000;
struct Ring {
    struct Desc { uint64_t addr; uint32_t len; uint16_t flags, next; } desc[8];
    uint16_t flags, avail, heads[8], reserved, used;
    struct { uint32_t head, len; } results[8];
    uint8_t data[2048];
    uint64_t region;

    Memory mem() { return {reinterpret_cast<uint8_t*>(this), base, sizeof(Ring)}; }
    uint64_t addr(const void* p) {
        return base + region + (static_cast<const uint8_t*>(p) - mem().ram);
    }
    void attach(Device& dev, bool start = true) {
        std::memset(this, 0, sizeof(*this));
        dev.write(0x70, 0);
        EXPECT(!dev.active() && !dev.irq() && !dev.read(0x44));
        EXPECT(dev.read(0) == 0x74726976 && dev.read(4) == 2);
        dev.write(0x70, 1);
        dev.write(0x70, 3);
        for (unsigned i = 0; i < 2; ++i) {
            dev.write(0x14, i);
            dev.write(0x24, i);
            dev.write(0x20, dev.read(0x10));
        }
        dev.write(0x70, 11);
        EXPECT(dev.read(0x70) == 11);
        dev.write(0x30, 8);
        EXPECT(dev.read(0x34) == 0);
        queue(dev, 0);
        if (start) dev.write(0x70, 15);
    }
    void queue(Device& dev, unsigned index) {
        dev.write(0x30, index);
        EXPECT(dev.read(0x34) >= 8);
        dev.write(0x38, 8);
        uint64_t areas[] = {addr(desc), addr(&flags), addr(&reserved)};
        for (unsigned i = 0; i < 3; ++i) {
            dev.write(0x80 + i * 16, uint32_t(areas[i]));
            dev.write(0x84 + i * 16, uint32_t(areas[i] >> 32));
        }
        dev.write(0x44, 1);
        EXPECT(dev.read(0x44) == 1);
    }
    void submit(Device& dev, unsigned index = 0) {
        heads[avail++ % 8] = 0;
        dev.write(0x50, index);
    }
    void complete(Device& dev, unsigned written) {
        submit(dev);
        EXPECT(used == avail && results[(used - 1) % 8].head == 0);
        EXPECT(results[(used - 1) % 8].len == written);
        EXPECT(dev.irq() == !(flags & 1));
        dev.write(0x64, 1);
        EXPECT(!dev.irq());
    }
    void request(uint32_t type, uint64_t sector, uint32_t bytes = 512) {
        // Split the request header and data on non-sector boundaries.
        std::memcpy(data, &type, 4);
        std::memcpy(data + 8, &sector, 8);
        data[1024] = 0xff;
        desc[0] = {addr(data), 5, 1, 1};
        desc[1] = {addr(data + 5), 11, 1, 2};
        if (bytes) {
            uint16_t f = type == 1 ? 1 : 3;
            desc[2] = {addr(data + 16), 9, f, 3};
            desc[3] = {addr(data + 25), bytes - 9, f, 4};
        }
        desc[bytes ? 4 : 2] = {addr(data + 1024), 1, 2, 0};
    }
};

void disk(const char* first, const char* second) {
    int a = open(first, O_CREAT | O_EXCL | O_RDWR, 0600);
    int b = open(second, O_CREAT | O_EXCL | O_RDWR, 0600);
    EXPECT(a >= 0 && b >= 0);
    EXPECT(!ftruncate(a, 1024) && !ftruncate(b, 513));
    Ring r{};
    Block dev(r.mem(), first, false, true);
    EXPECT(dev.valid() && dev.read(8) == 2);
    EXPECT(dev.read(0x10) == (516 | 64 | 1024) && dev.read(0x100) == 2 && dev.read(0x10c) == 254);
    EXPECT(dev.read(0x114) == 512 && dev.read(0x11c) == 128);
    r.attach(dev);
    uint8_t expected[512], readback[512];
    for (unsigned i = 0; i < 512; ++i) expected[i] = uint8_t(i * 11 + 3);
    std::memcpy(r.data + 16, expected, 512);
    r.request(1, 1);
    r.complete(dev, 1);
    EXPECT(!r.data[1024]);
    r.request(4, 0, 0);
    r.complete(dev, 1);
    EXPECT(!r.data[1024] && pread(a, readback, 512, 512) == 512);
    EXPECT(!std::memcmp(expected, readback, 512));
    std::memset(r.data + 16, 0, 512);
    r.request(0, 1);
    r.complete(dev, 513);
    EXPECT(!r.data[1024] && !std::memcmp(expected, r.data + 16, 512));
    r.request(8, 0, 20);
    r.complete(dev, 21);
    EXPECT(!r.data[1024] && r.data[16]);
    r.request(8, 0, 19);
    r.complete(dev, 1);
    EXPECT(r.data[1024] == 1);
    r.request(1, UINT64_MAX);
    r.complete(dev, 1);
    EXPECT(r.data[1024] == 1);
    r.request(1, 0, 511);
    r.complete(dev, 1);
    EXPECT(r.data[1024] == 1);
    r.request(42, 0, 0);
    r.complete(dev, 1);
    EXPECT(r.data[1024] == 2);
    EXPECT(!dev.replace("/") && !dev.irq() && dev.read(0x100) == 2);
    EXPECT(dev.replace(second) && dev.read(0x100) == 1);
    EXPECT(dev.read(0x60) == 2 && dev.read(0xfc) == 1);
    {
        Image image(dev);
        Ring copy = r;
        Block wrong(copy.mem(), first, false, true);
        image.reject(wrong); // Different capacity.
        Block restored(copy.mem(), second, false, true);
        // Queue metadata can be restored while RAM is unavailable. Only
        // the first descriptor walk should wait for the pager.
        struct Barrier { Ring& ring; int calls = 0; } barrier{copy};
        restored.before_first_dma([](void* opaque) {
            auto& b = *static_cast<Barrier*>(opaque);
            EXPECT(b.calls++ == 0 && b.ring.avail == b.ring.used + 1);
            b.ring.request(0, 0);
        }, &barrier);
        image.load(restored);
        EXPECT(restored.active() && restored.read(0x60) == 2 && restored.read(0xfc) == 1);
        restored.write(0x64, 2);
        EXPECT(!barrier.calls);
        copy.desc[0].addr = 0; // Replaced by the barrier before any read.
        copy.complete(restored, 513);
        EXPECT(barrier.calls == 1);
        copy.complete(restored, 513);
        EXPECT(!copy.data[1024]);
    }
    dev.write(0x64, 2);
    r.flags = 1;
    r.request(0, 0);
    r.complete(dev, 513);
    EXPECT(!r.data[1024]);
    for (unsigned i = 0; i < 512; ++i) EXPECT(!r.data[16 + i]);
    r.request(0, 1);
    r.complete(dev, 1);
    EXPECT(r.data[1024] == 1);
    // A sector larger than the bucket can proceed once, then carries debt.
    dev.set_rate(128, 60000, 0, 0, 0, 0);
    EXPECT(dev.rate_limited());
    r.request(0, 0);
    r.complete(dev, 513);
    r.request(0, 0);
    r.submit(dev);
    dev.poll();
    EXPECT(r.used != r.avail && r.data[1024] == 0xff);
    dev.set_rate(0, 0, 0, 0, 0, 0);
    EXPECT(!dev.rate_limited() && r.used == r.avail && !r.data[1024]);
    Block ro(r.mem(), first, true);
    EXPECT(ro.valid() && ro.read(0x10) == (36 | 64 | 1024));
    r.attach(ro);
    r.request(1, 1);
    r.complete(ro, 1);
    EXPECT(r.data[1024] == 1 && pread(a, readback, 512, 512) == 512);
    EXPECT(!std::memcmp(expected, readback, 512));
    close(a);
    close(b);
    EXPECT(!unlink(first) && !unlink(second));
}

void entropy() {
    Ring r{};
    Entropy rng(r.mem());
    EXPECT(rng.valid() && rng.read(8) == 4);
    r.attach(rng, false);
    r.desc[0] = {r.addr(r.data), 64, 2, 0};
    r.submit(rng);
    EXPECT(!r.used && !rng.irq());
    rng.write(0x70, 15);
    EXPECT(r.used == 1 && r.results[0].len == 64 && rng.irq());
    uint8_t zeros[64]{};
    EXPECT(std::memcmp(zeros, r.data, 64) != 0);
    rng.write(0x64, 1);
    rng.set_rate(0, 0, 0, 1, 60000, 1);
    r.complete(rng, 64);
    r.complete(rng, 64);
    r.submit(rng);
    EXPECT(r.used == 3 && !rng.irq());
    {
        Image image(rng);
        Ring copy = r;
        Entropy clone(copy.mem());
        clone.set_rate(0, 0, 0, 1, 60000, 1);
        image.load(clone);
        clone.poll();
        EXPECT(copy.used == 3 && !clone.irq());
        clone.set_rate(0, 0, 0, 0, 0, 0);
        EXPECT(copy.used == 4 && clone.irq());
        // Corruption, appended garbage and truncation are distinct failures.
        auto end = lseek(image.fd, 0, SEEK_END);
        uint8_t v = 0;
        Entropy invalid(copy.mem());
        invalid.set_rate(0, 0, 0, 1, 60000, 1);
        EXPECT(end > 8 && pread(image.fd, &v, 1, end - 1) == 1);
        v ^= 1;
        EXPECT(pwrite(image.fd, &v, 1, end - 1) == 1);
        image.reject(invalid);
        image.save(rng);
        EXPECT(pwrite(image.fd, &v, 1, end) == 1);
        image.reject(invalid);
        EXPECT(!ftruncate(image.fd, end - 3));
        image.reject(invalid);
    }
    // Replacing a limit must release a stalled chain. The next request
    // then completes through polling alone once that bucket refills.
    rng.set_rate(64, 20, 0, 0, 0, 0);
    EXPECT(r.used == 4 && rng.irq());
    rng.write(0x64, 1);
    r.submit(rng);
    for (int i = 0; i < 100 && r.used != r.avail; ++i) {
        usleep(2000);
        rng.poll();
    }
    EXPECT(r.used == 5 && rng.irq());
    rng.write(0x64, 1);
    r.desc[0] = {UINT64_MAX - 7, 16, 2, 0};
    r.submit(rng);
    EXPECT(!rng.active() && (rng.read(0x70) & 64) && r.used == 5);
    r.attach(rng);
    r.desc[0] = {r.addr(r.data), 64, 3, 0};
    r.submit(rng);
    EXPECT(!rng.active() && !r.used);
    r.attach(rng);
    r.avail = 9;
    rng.write(0x50, 0);
    EXPECT(!rng.active() && !r.used);
}

#ifdef TACHYON_VSOCK_TEST
int host_socket(const std::string& path, bool server) {
    sockaddr_un sa{};
    sa.sun_family = AF_UNIX;
    EXPECT(path.size() < sizeof(sa.sun_path));
    std::memcpy(sa.sun_path, path.c_str(), path.size() + 1);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    EXPECT(fd >= 0);
    auto* addr = reinterpret_cast<const sockaddr*>(&sa);
    if (server) EXPECT(!bind(fd, addr, sizeof(sa)) && !listen(fd, 4));
    else EXPECT(!connect(fd, addr, sizeof(sa)));
    return fd;
}

void streams(const std::string& path) {
    Ring rings[3]{};
    Ring& rx = rings[0];
    Ring& tx = rings[1];
    Vsock vs({rx.mem().ram, base, sizeof(rings)}, 7, path);
    EXPECT(vs.valid() && vs.read(8) == 19 && vs.read(0x100) == 7);
    Vsock collision(rx.mem(), 8, path);
    EXPECT(!collision.valid());
    rx.attach(vs, false);
    tx.region = sizeof(Ring);
    tx.queue(vs, 1);
    auto& event = rings[2];
    event.region = 2 * sizeof(Ring);
    event.queue(vs, 2);
    vs.write(0x70, 15);
    event.data[0] = 0xff;
    event.desc[0] = {event.addr(event.data), 4, 2, 0};
    event.submit(vs, 2);
    EXPECT(!event.used);
    struct Header {
        uint64_t src, dst;
        uint32_t sport, dport, len;
        uint16_t type, op;
        uint32_t flags, alloc, fwd;
    } h{};
    auto receive = [&](unsigned op) {
        rx.desc[0] = {rx.addr(rx.data), sizeof(rx.data), 2, 0};
        rx.submit(vs);
        for (int i = 0; i < 50 && rx.used != rx.avail; ++i) vs.poll();
        EXPECT(rx.used == rx.avail);
        std::memcpy(&h, rx.data, 44);
        if (h.op != op)
            std::fprintf(stderr, "vsock packet %u expected op %u, got %u\n", rx.used, op, h.op);
        EXPECT(h.src == 2 && h.dst == 7 && h.type == 1 && h.op == op);
        EXPECT(rx.results[(rx.used-1) % 8].len == 44 + h.len);
    };
    uint32_t guest = 7000, host = 0, forwarded = 0;
    auto send_packet = [&](uint16_t op, const char* bytes) {
        uint32_t len = std::strlen(bytes);
        Header packet{7, 2, guest, host, len, 1, op, 0, 4, forwarded};
        std::memcpy(tx.data, &packet, 44);
        std::memcpy(tx.data + 44, bytes, len);
        tx.desc[0] = {tx.addr(tx.data), 44 + len, 0, 0};
        tx.submit(vs, 1);
        EXPECT(tx.used == tx.avail);
    };
    int client = host_socket(path, false);
    EXPECT(write(client, "CONNECT 7000\nabcdefgh", 21) == 21);
    receive(1);
    host = h.sport;
    EXPECT(h.dport == guest && h.alloc == 65536);
    send_packet(2, "");
    char buf[64];
    EXPECT(recv(client, buf, sizeof(buf), MSG_DONTWAIT) == 14);
    EXPECT(!std::memcmp(buf, "OK 1073741824\n", 14));
    receive(5);
    EXPECT(h.len == 4 && !std::memcmp(rx.data + 44, "abcd", 4));
    receive(7);  // Four bytes of credit are exhausted.
    forwarded = 4;
    send_packet(6, "");
    receive(5);
    EXPECT(h.len == 4 && !std::memcmp(rx.data + 44, "efgh", 4));
    forwarded = 8;
    send_packet(5, "echo");
    EXPECT(recv(client, buf, sizeof(buf), MSG_DONTWAIT) == 4 && !std::memcmp(buf, "echo", 4));
    send_packet(7, "");
    receive(6);
    EXPECT(h.fwd == 4);
    Image image(vs);
    EXPECT(event.used == 1 && event.results[0].len == 4 && !event.data[0]);
    EXPECT(recv(client, buf, sizeof(buf), MSG_DONTWAIT) == 0);
    image.save(vs); // Repeated save during one pause cannot emit another event.
    EXPECT(event.used == 1);
    Ring clone[3];
    std::memcpy(clone, rings, sizeof(rings));
    Vsock restored({clone[0].mem().ram, base, sizeof(clone)}, 7, path + "_new");
    EXPECT(restored.valid());
    image.load(restored);
    EXPECT(restored.active() && restored.irq());
    clone[2].submit(restored, 2);
    EXPECT(clone[2].used == 1);
    int next = host_socket(path + "_new", false);
    EXPECT(write(next, "CONNECT 7000\n", 13) == 13);
    clone[0].submit(restored);
    for (int i = 0; i < 50 && clone[0].used != clone[0].avail; ++i) restored.poll();
    EXPECT(clone[0].used == clone[0].avail);
    std::memcpy(&h, clone[0].data, 44);
    EXPECT(h.sport == host + 1 && h.op == 1);
    close(next);
    close(client);

    guest = 12000;
    host = 7001;
    forwarded = 0;
    send_packet(1, "");
    receive(3);  // No host is listening yet.
    std::string service = path + "_7001";
    int listener = host_socket(service, true);
    send_packet(1, "");
    receive(2);
    int accepted = accept(listener, nullptr, nullptr);
    EXPECT(accepted >= 0);
    send_packet(5, "out");
    EXPECT(recv(accepted, buf, sizeof(buf), MSG_DONTWAIT) == 3 && !std::memcmp(buf, "out", 3));
    EXPECT(write(accepted, "in", 2) == 2);
    receive(5);
    EXPECT(h.len == 2 && !std::memcmp(rx.data + 44, "in", 2));
    close(accepted);
    receive(4);
    send_packet(3, "");
    close(listener);
    EXPECT(!unlink(service.c_str()));
}
#endif
} // namespace

int main(int argc, char** argv) {
    EXPECT(argc == 3);
    input_devices();
    disk(argv[1], argv[2]);
    entropy();
#ifdef TACHYON_VSOCK_TEST
    streams(argv[1]);
    EXPECT(access(argv[1], F_OK) != 0);
    std::puts("vsock host and guest connections, credits and resets passed");
#endif
    std::puts("virtio MMIO, block I/O, flush, replacement, entropy, rate limits and invalid rings passed");
}
