// Exercise the guest-facing virtqueues over a datagram pair, no TAP or root.
#include "network_devices.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <sys/socket.h>
#include <unistd.h>

namespace tachyon::virtio {
using std::string;
using Byte = uint8_t;

static void check(bool ok, int line) {
    if (!ok) {
        std::fprintf(stderr, "Network check failed at line %d\n", line);
        std::exit(1);
    }
}
#define EXPECT(x) check((x), __LINE__)
static void put16(Byte* p, unsigned v) { p[0] = v >> 8; p[1] = v; }
static void put32(Byte* p, uint32_t v) { put16(p, v >> 16); put16(p+2, v); }
static uint32_t number(const Byte* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | p[2] << 8 | p[3];
}
static bool valid_checksum(const Byte* p, unsigned n, uint32_t sum = 0) {
    for (unsigned i = 0; i < n; ++i) sum += unsigned(p[i]) << (i % 2 ? 0 : 8);
    while (sum > 65535) sum = (sum & 65535) + (sum >> 16);
    return sum == 65535;
}

struct NetworkTest {
    struct alignas(16) Ring {
        struct { uint64_t addr; uint32_t len; uint16_t flags, next; } desc[2];
        uint16_t flags, next, heads[2], reserved, used;
        struct { uint32_t id, len; } result[2];
        Byte data[2048];
    } rings[2]{};
    NetworkDevice dev;
    int peer;
    Byte* out = rings[1].data + 12;
    Byte* in = rings[0].data + 12;
    static constexpr uint32_t ip = 0xa9fea9fe, client = 0xac100002;
    uint32_t seq = 0xffffffe8, ack = 0; // wrap sequence space during first request

    unsigned offset(void* p) { return static_cast<Byte*>(p) - reinterpret_cast<Byte*>(rings); }
    NetworkTest(int fd, int peer_fd) :
        dev({reinterpret_cast<Byte*>(rings), 0, sizeof rings}, fd, "02:aa:bb:cc:dd:ee", 1400), peer(peer_fd) {
        EXPECT(dev.read(8) == 1 && dev.read(0x10) == 40);
        EXPECT(dev.read(0x100) == 0xccbbaa02 && dev.read(0x104, 2) == 0xeedd);
        EXPECT(dev.read(0x10a, 2) == 1400);
        dev.write(0x70, 1);
        dev.write(0x70, 3);
        for (unsigned i = 0; i < 2; ++i) {
            dev.write(0x14, i);
            dev.write(0x24, i);
            dev.write(0x20, dev.read(0x10));
        }
        dev.write(0x70, 11);
        for (unsigned i = 0; i < 2; ++i) {
            auto& r = rings[i];
            dev.write(0x30, i);
            dev.write(0x38, 2);
            dev.write(0x80, offset(r.desc));
            dev.write(0x90, offset(&r.flags));
            dev.write(0xa0, offset(&r.reserved));
            dev.write(0x44, 1);
            // Split the twelve-byte virtio header between two descriptors.
            uint16_t flag = i ? 0 : 2;
            r.desc[0] = {offset(r.data), 5, uint16_t(flag | 1), 1};
            r.desc[1] = {offset(r.data + 5), uint32_t(sizeof r.data - 5), flag, 0};
        }
        dev.write(0x70, 15);
        EXPECT(dev.active());
    }
    bool submit(unsigned q) {
        auto& r = rings[q];
        EXPECT(r.used == r.next);
        ++r.next;
        dev.write(0x50, q);
        EXPECT(dev.active());
        if (r.used != r.next) return false;
        EXPECT(dev.irq());
        dev.write(0x64, 1);
        return true;
    }
    bool tx(unsigned size) {
        rings[1].desc[1].len = size + 7;
        return submit(1);
    }
    unsigned rx() {
        EXPECT(submit(0));
        auto& r = rings[0];
        for (unsigned i = 0; i < 12; ++i) EXPECT(r.data[i] == 0);
        return r.result[(r.used - 1) % 2].len - 12;
    }
    void passthrough() {
        Byte frame[512]{};
        std::memset(out, 0xab, 64);
        NetRate rate{}, off{};
        rate.ops = {1, 60000, 1};
        dev.patch(nullptr, &rate);
        EXPECT(tx(64) && tx(64) && !tx(64));
        // A merged PATCH for the other buckets must not mint another burst.
        rate.bandwidth = {4096, 60000, 0};
        dev.patch(&rate, &rate);
        dev.poll();
        EXPECT(rings[1].next != rings[1].used);
        for (unsigned i = 0; i < 2; ++i)
            EXPECT(read(peer, frame, sizeof frame) == 64 && !std::memcmp(frame, out, 64));
        EXPECT(read(peer, frame, sizeof frame) < 0);
        dev.patch(nullptr, &off);
        dev.poll();
        EXPECT(rings[1].next == rings[1].used && read(peer, frame, sizeof frame) == 64);
        EXPECT(tx(13)); // undersized Ethernet
        rings[1].data[1] = 1; // unnegotiated segmentation offload
        EXPECT(tx(64));
        rings[1].data[1] = 0;
        EXPECT(read(peer, frame, sizeof frame) < 0);

        rate = {};
        rate.bandwidth = {76, 60000, 0};
        dev.patch(&rate, nullptr);
        EXPECT(write(peer, frame, 64) == 64);
        EXPECT(rx() == 64 && !std::memcmp(frame, in, 64));
        frame[17] = 0x18;
        EXPECT(write(peer, frame, 64) == 64 && !submit(0));
        // The frame has already left the host socket. Resetting the board
        // destroys the held copy, so only the image can supply it again.
        FILE* image = std::tmpfile();
        EXPECT(image);
        DeviceState save(fileno(image), false);
        dev.snapshot(save);
        save.finish();
        dev.write(0x70, 0);
        dev.patch(&off, nullptr);
        dev.patch(&rate, nullptr);
        DeviceState load(fileno(image), true);
        dev.snapshot(load);
        load.finish();
        std::fclose(image);
        dev.poll();
        EXPECT(dev.active() && rings[0].next != rings[0].used);
        dev.patch(&off, nullptr);
        dev.poll();
        EXPECT(rings[0].next == rings[0].used && !std::memcmp(frame, in, 64));
        EXPECT(!submit(0));
        EXPECT(write(peer, frame, 64) == 64);
        dev.poll();
        EXPECT(rings[0].next == rings[0].used && !std::memcmp(frame, in, 64));
    }
    void arp() {
        std::memset(out, 0, 42);
        std::memset(out, 0xff, 6);
        std::memcpy(out+6, "\x02\xaa\xbb\xcc\xdd\xee", 6);
        std::memcpy(out+12, "\x08\x06\x00\x01\x08\x00\x06\x04\x00\x01", 10);
        std::memcpy(out+22, out+6, 6);
        put32(out+28, client);
        put32(out+38, ip);
        EXPECT(tx(42) && rx() == 42);
        EXPECT(in[21] == 2 && !std::memcmp(in, out+6, 6));
        EXPECT(number(in+28) == ip && number(in+38) == client);
        std::memcpy(out, in+6, 6);
    }
    string exchange(unsigned flags, const string& body, bool deferred = false) {
        put16(out+12, 0x0800);
        auto h = out+14;
        auto tcp = h+20;
        std::memset(h, 0, 40);
        h[0] = 0x45; h[8] = 64; h[9] = 6;
        put16(h+2, 40 + body.size());
        put32(h+12, client); put32(h+16, ip);
        put16(tcp, 1234); put16(tcp+2, 80);
        put32(tcp+4, seq); put32(tcp+8, ack);
        tcp[12] = 0x50; tcp[13] = flags;
        put16(tcp+14, 0x8000);
        EXPECT(body.size() < 1900);
        std::memcpy(tcp+20, body.data(), body.size());
        EXPECT(tx(54 + body.size()));
        seq += body.size() + (flags == 2);
        if (deferred) { EXPECT(!submit(0)); return {}; }
        unsigned n = rx();
        EXPECT(n >= 54 && n <= 1400 + 14);
        h = in+14;
        tcp = h+20;
        EXPECT(valid_checksum(h, 20));
        EXPECT(valid_checksum(h+12, n-26, 6+n-34));
        EXPECT(number(h+12) == ip && number(h+16) == client);
        EXPECT(number(tcp+8) == seq && tcp[13] & 16);
        if (flags == 2) {
            EXPECT(tcp[13] == 18);
            ack = number(tcp+4) + 1;
        } else {
            EXPECT(number(tcp+4) == ack);
            ack += n - 54;
        }
        auto begin = tcp + (tcp[12] >> 4) * 4;
        return string(reinterpret_cast<char*>(begin), in+n-begin);
    }
    string http(const string& request, unsigned status) {
        auto reply = exchange(24, request + "\r\n\r\n");
        EXPECT(reply.find("HTTP/1.1 " + std::to_string(status) + " ") == 0);
        size_t pos = reply.find("Content-Length: ");
        size_t end = reply.find("\r\n\r\n");
        EXPECT(pos < end && end != string::npos);
        auto len = std::strtoul(reply.c_str()+pos+16, nullptr, 10);
        while (reply.size() < end + 4 + len) {
            auto next = exchange(16, "");
            EXPECT(!next.empty());
            reply += next;
        }
        EXPECT(reply.size() == end + 4 + len);
        return reply.substr(end + 4);
    }
    void metadata() {
        string address = "169.254.169.254";
        string json = R"({"a/b":"x","dir":{"child":"ok\u0021"},"list":[1,2],"valid":true})";
        dev.mmds(address, false, false, json);
        arp();
        exchange(2, "");
        EXPECT(exchange(24, "GET /dir").empty());
        EXPECT(http("//child/ HTTP/1.1", 200) == "ok!");
        EXPECT(http("GET / HTTP/1.1", 200) == "a/b\ndir/\nlist\nvalid");
        EXPECT(http("GET /a~1b HTTP/1.1", 200) == "x");
        EXPECT(http("GET /list/1 HTTP/1.1\r\nAccept: application/json", 200) == "2");
        http("GET /valid HTTP/1.1", 501);
        http("GET /absent HTTP/1.1", 404);
        string large(4096, 'r');
        dev.mmds(address, false, false, "{\"updated\":\"" + large + "\"}");
        EXPECT(http("GET /updated HTTP/1.1", 200) == large);
        dev.mmds(address, true, false, json);
        exchange(2, "");
        http("GET / HTTP/1.1", 401);
        string put = "PUT /latest/api/token HTTP/1.1\r\nX-metadata-token-ttl-seconds: ";
        http(put + "0", 400);
        http(put + "21601", 400);
        http(put + "60\r\nX-Forwarded-For: 0.0.0.0", 400);
        string token = http(put + "60", 200);
        EXPECT(token.size() == 48);
        string get = "GET /a~1b HTTP/1.1\r\nAccept: application/json\r\nX-AWS-EC2-Metadata-Token: ";
        http(get + string(48, 'f'), 401);
        EXPECT(http(get + token, 200) == "\"x\"");
        dev.mmds(address, true, true, json);
        NetRate once{}, off{};
        once.ops = {1, 60000, 0};
        dev.patch(&once, nullptr);
        EXPECT(http(get + token, 200) == "x");
        // Leave a private MMDS response behind the RX limiter. It should
        // remain deliverable on this VM, but never enter the device image.
        dev.mmds(address, true, true, R"({"a/b":"private-response"})");
        exchange(24, get + token + "\r\n\r\n", true);
        FILE* image = std::tmpfile();
        EXPECT(image);
        DeviceState save(fileno(image), false);
        dev.snapshot(save);
        save.finish();
        char bytes[4096];
        ssize_t size = pread(fileno(image), bytes, sizeof(bytes), 0);
        EXPECT(size > 0 && size < ssize_t(sizeof(bytes)));
        EXPECT(string(bytes, size).find("private-response") == string::npos);
        std::fclose(image);
        dev.patch(&off, nullptr);
        dev.poll();
        EXPECT(rings[0].used == rings[0].next);
        EXPECT(string(reinterpret_cast<char*>(in), 512).find("private-response") != string::npos);
        // Malformed packets to MMDS must never be emitted on the host TAP.
        EXPECT(tx(34));
        Byte peer_frame[512];
        EXPECT(read(peer, peer_frame, sizeof peer_frame) < 0);
        dev.mmds("", false, false, "");
        EXPECT(tx(34) && read(peer, peer_frame, sizeof peer_frame) == 34);
    }
};
} // namespace tachyon::virtio

int main() {
    using namespace tachyon::virtio;
    bool refused = false;
    try { NetworkDevice invalid({}, "tap-missing-xyz"); }
    catch (const std::runtime_error&) { refused = true; }
    EXPECT(refused);
    int pair[2];
    EXPECT(socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) == 0);
    for (int fd : pair) EXPECT(fcntl(fd, F_SETFL, O_NONBLOCK) == 0);
    NetworkTest test(pair[0], pair[1]);
    test.passthrough();
    test.metadata();
    close(pair[1]);
    std::puts("virtio-net TAP, rate limiters and MMDS V1/V2 passed");
}
