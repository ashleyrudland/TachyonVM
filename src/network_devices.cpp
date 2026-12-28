// Virtio-net with an optional per-interface, guest-only metadata endpoint.
// The host supplies the store over the control channel. No listener, proxy
// or host network connection is needed to answer a metadata request.
#include "network_devices.hpp"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <string_view>
#include <time.h>
#include <unistd.h>
#include <vector>
#ifdef __linux__
#include <linux/if.h>
#include <linux/if_tun.h>
#include <linux/sockios.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#endif

namespace tachyon::virtio {
namespace {
using Byte = uint8_t;
using std::string;
using View = std::string_view;
constexpr unsigned Header = 12, Frame = 65535 + 18;
constexpr Byte ServiceMac[] = {6, 1, 0x23, 0x45, 0x67, 1};
constexpr uint64_t Second = 1000000000;
uint64_t now() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * Second + ts.tv_nsec;
}
void require(bool value, const char* what) {
    if (!value) throw std::runtime_error(what);
}

int open_tap(const string& name) {
#ifdef __linux__
    ifreq request{};
    require(!name.empty() && name.size() < IFNAMSIZ && !std::strchr(name.c_str(), '%') &&
            std::strlen(name.c_str()) == name.size(), "Invalid TAP name");
    std::memcpy(request.ifr_name, name.c_str(), name.size());
    // Never rely on TUNSETIFF to create or provision a host interface.
    int ctl = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    require(ctl >= 0, "Cannot query host interfaces");
    int status = ioctl(ctl, SIOCGIFINDEX, &request);
    close(ctl);
    require(status == 0, "TAP interface does not exist");
    int fd = open("/dev/net/tun", O_RDWR | O_CLOEXEC | O_NONBLOCK);
    require(fd >= 0, "Cannot open /dev/net/tun");
    request.ifr_flags = IFF_TAP | IFF_NO_PI;
    if (ioctl(fd, TUNSETIFF, &request) != 0) {
        close(fd);
        throw std::runtime_error("Cannot attach to TAP interface");
    }
    return fd;
#else
    (void)name;
    throw std::runtime_error("TAP is available only on Linux");
#endif
}

int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    throw std::runtime_error("Invalid hex digit");
}
uint16_t u16(const Byte* p) { return uint16_t(unsigned(p[0]) * 256 + p[1]); }
uint32_t u32(const Byte* p) { return uint32_t(u16(p)) << 16 | u16(p+2); }
void put16(Byte* p, unsigned x) { p[0] = x >> 8; p[1] = x; }
void put32(Byte* p, uint32_t x) { put16(p, x >> 16); put16(p+2, x); }
uint16_t checksum(const Byte* p, unsigned n, uint32_t sum = 0) {
    while (n >= 2) { sum += u16(p); p += 2; n -= 2; }
    if (n) sum += *p << 8;
    while (sum >> 16) sum = (sum & 65535) + (sum >> 16);
    return uint16_t(~sum);
}

// A request larger than a full bucket can still make progress. The negative
// balance delays subsequent frames until the excess has been paid back.
struct Bucket {
    NetBucket config{};
    double credit = 0;
    uint64_t updated = 0;
    void set(NetBucket b) {
        // PATCH carries the merged configuration. Preserve depletion, burst
        // and any oversize debt when only a different bucket changed.
        if (config.size == b.size && config.refill_time == b.refill_time &&
            config.one_time_burst == b.one_time_burst) return;
        config = b;
        credit = double(b.size) + double(b.one_time_burst);
        updated = now();
    }
    bool take(unsigned n, uint64_t time) {
        if (!config.size || !config.refill_time) return true;
        double cap = double(config.size);
        if (credit < cap) {
            double added = double(time - updated) * cap / (double(config.refill_time) * 1000000.0);
            credit = std::min(cap, credit + added);
        }
        updated = time;
        if (credit < std::min(cap, double(n))) return false;
        credit -= n;
        return true;
    }
};
struct Limit {
    Bucket bytes, ops;
    void set(const NetRate& r) { bytes.set(r.bandwidth); ops.set(r.ops); }
    bool take(unsigned n) {
        auto trial = *this;
        auto t = now();
        if (!trial.ops.take(1, t) || !trial.bytes.take(n, t)) return false;
        *this = trial;
        return true;
    }
};

bool decimal(View text, unsigned limit, unsigned& value) {
    value = 0;
    if (text.empty()) return false;
    for (char c : text) {
        if (c < '0' || c > '9' || value > (limit - unsigned(c - '0')) / 10) return false;
        value = value * 10 + unsigned(c - '0');
    }
    return true;
}
uint32_t service_ip(View ip) {
    if (ip.empty()) return 0;
    uint32_t result = 0;
    for (int i = 0; i < 4; ++i) {
        size_t dot = ip.find('.');
        unsigned part = 0;
        require((i == 3) == (dot == View::npos) && decimal(ip.substr(0, dot), 255, part),
                "Invalid MMDS IPv4 address");
        result = (result << 8) | part;
        if (i != 3) ip.remove_prefix(dot + 1);
    }
    require((result >> 16) == 0xa9fe, "MMDS requires an IPv4 link-local address");
    return result;
}

// The host has already parsed and merged the JSON. Index its compact form by
// offsets so a subtree response does not duplicate the tree or lose precision.
struct Tree {
    struct Node { string key; unsigned start, end, next; };
    string text;
    std::vector<Node> nodes;
    unsigned at = 0;

    char peek() const {
        require(at < text.size(), "Incomplete MMDS JSON");
        return text[at];
    }
    unsigned code() {
        unsigned value = 0;
        for (int i = 0; i < 4; ++i) { value = value * 16 + hex(peek()); ++at; }
        return value;
    }
    string quoted() {
        require(peek() == '"', "Expected MMDS string");
        ++at;
        string out;
        while (peek() != '"') {
            char c = text[at++];
            if (c != '\\') { out += c; continue; }
            c = peek(); ++at;
            if (c != 'u') {
                size_t k = View("\"\\/bfnrt").find(c);
                require(k != View::npos, "Invalid MMDS escape");
                out += "\"\\/\b\f\n\r\t"[k];
                continue;
            }
            unsigned u = code();
            if (u >= 0xd800 && u < 0xdc00) {
                require(text.compare(at, 2, "\\u") == 0, "Invalid MMDS surrogate");
                at += 2;
                unsigned low = code();
                require(low >= 0xdc00 && low < 0xe000, "Invalid MMDS surrogate");
                u = 65536 + (u - 0xd800) * 1024 + low - 0xdc00;
            }
            require(u < 0xd800 || u >= 0xe000, "Invalid MMDS surrogate");
            if (u < 128) out += char(u);
            else {
                int n = u < 2048 ? 1 : u < 65536 ? 2 : 3;
                out += char((n == 1 ? 0xc0 : n == 2 ? 0xe0 : 0xf0) | (u >> (6*n)));
                while (n--) out += char(0x80 | ((u >> (6*n)) & 63));
            }
        }
        ++at;
        return out;
    }
    void spaces() {
        while (at < text.size() && (text[at] == ' ' || text[at] == '\n' || text[at] == '\r' || text[at] == '\t')) ++at;
    }
    void parse(string key, unsigned depth) {
        require(depth <= 128, "MMDS nesting limit exceeded");
        spaces();
        unsigned i = nodes.size();
        nodes.push_back({std::move(key), at, 0, 0});
        char kind = peek();
        if (kind == '"') quoted();
        else if (kind == '{' || kind == '[') {
            ++at; spaces();
            char end = kind == '{' ? '}' : ']';
            for (unsigned j = 0; peek() != end; ++j) {
                if (j) { require(peek() == ',', "Invalid MMDS member"); ++at; spaces(); }
                string name;
                if (kind == '{') {
                    name = quoted(); spaces();
                    require(peek() == ':', "Invalid MMDS key");
                    ++at;
                } else name = std::to_string(j);
                parse(std::move(name), depth + 1);
                spaces();
            }
            ++at;
        } else {
            while (at < text.size() && View(" \n\r\t,]}").find(text[at]) == View::npos) ++at;
            require(at > nodes[i].start, "Invalid MMDS value");
        }
        nodes[i].end = at;
        nodes[i].next = nodes.size();
    }
    explicit Tree(const string& json) : text(json) {
        require(text.size() <= 51200, "MMDS exceeds 50 KiB");
        parse("", 0); spaces();
        require(at == text.size() && text[nodes[0].start] == '{', "Expected MMDS object");
    }
    unsigned lookup(View path) const {
        unsigned i = 0;
        while (!path.empty()) {
            if (path[0] == '/') { path.remove_prefix(1); continue; }
            string name;
            while (!path.empty() && path[0] != '/') {
                char c = path.front();
                path.remove_prefix(1);
                if (c == '~' && !path.empty() && (path[0] == '0' || path[0] == '1')) {
                    c = path[0] == '0' ? '~' : '/';
                    path.remove_prefix(1);
                }
                name += c;
            }
            unsigned j = i + 1;
            while (j < nodes[i].next && nodes[j].key != name) j = nodes[j].next;
            if (j == nodes[i].next) return nodes.size();
            i = j;
        }
        return i;
    }
    bool render(unsigned i, bool json, string& out) {
        const auto& n = nodes[i];
        char kind = text[n.start];
        if (json) out = text.substr(n.start, n.end - n.start);
        else if (kind == '"') { at = n.start; out = quoted(); }
        else if (kind == '{') {
            for (unsigned j = i + 1; j < n.next; j = nodes[j].next) {
                if (j > i + 1) out += '\n';
                out += nodes[j].key;
                if (text[nodes[j].start] == '{') out += '/';
            }
        } else return false;
        return true;
    }
};

bool random_bytes(Byte* bytes, size_t count) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    while (count) {
        auto n = read(fd, bytes, count);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        bytes += n;
        count -= size_t(n);
    }
    close(fd);
    return count == 0;
}

struct Metadata {
    Tree tree{"{}"};
    bool v2 = false, compat = false;
    struct Token { string value; uint64_t expiry = 0; };
    Token tokens[256];
    unsigned next = 0;

    // Opaque tokens stay local to this VM and never survive device removal.
    string issue(unsigned seconds) {
        Byte entropy[48];
        if (!random_bytes(entropy, sizeof entropy)) return {};
        string value;
        for (auto b : entropy) value += "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"[b & 63];
        tokens[next++ % 256] = {value, now() + seconds * Second};
        return value;
    }
    bool valid(View token) const {
        if (token.size() != 48) return false;
        const auto t = now();
        for (const auto& item : tokens) if (item.expiry > t && token == item.value) return true;
        return false;
    }

    string answer(View input) {
        auto line = [&]() {
            auto end = input.find("\r\n");
            if (end == View::npos) return View{};
            View part = input.substr(0, end);
            input.remove_prefix(end + 2);
            return part;
        };
        View first = line();
        size_t a = first.find(' '), b = first.rfind(' ');
        string version = "HTTP/1.1";
        auto reply = [&](unsigned status, const string& body, bool json = false, const string& headers = "") {
            return version + " " + std::to_string(status) + " \r\nServer: Firecracker API\r\n"
                "Connection: keep-alive\r\n" + headers + "Content-Type: " + (json ? "application/json" : "text/plain")
                + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
        };
        if (a == View::npos || b <= a + 1) return reply(400, "Invalid request.", true);
        View method = first.substr(0, a), target = first.substr(a+1, b-a-1);
        if (first.substr(b+1) == "HTTP/1.0") version = "HTTP/1.0";
        else if (first.substr(b+1) != "HTTP/1.1") return reply(501, "Unsupported HTTP version.", true);
        if (target.substr(0,7) == "http://") {
            size_t slash = target.find('/', 7);
            if (slash == View::npos) return reply(400, "Invalid URI.");
            target.remove_prefix(slash);
        }
        if (target.empty() || target.front() != '/') return reply(400, "Invalid URI.");
        bool json = false, forwarded = false, sized = false;
        View token, ttl;
        string ttl_name;
        while (!input.empty()) {
            View h = line();
            if (h.empty()) break;
            size_t colon = h.find(':');
            if (!colon || colon == View::npos) return reply(400, "Invalid request.", true);
            string name(h.substr(0, colon));
            for (char& c : name) {
                if (c >= 'A' && c <= 'Z') c += 32;
                if (c <= 32 || c == 127) return reply(400, "Invalid request.", true);
            }
            View val = h.substr(colon + 1);
            while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
            while (!val.empty() && (val.back() == ' ' || val.back() == '\t')) val.remove_suffix(1);
            if (name == "accept") json = val == "application/json";
            if (name == "x-forwarded-for") forwarded = true;
            if (name == "x-metadata-token" || name == "x-aws-ec2-metadata-token") token = val;
            if (name == "x-metadata-token-ttl-seconds" || name == "x-aws-ec2-metadata-token-ttl-seconds") {
                ttl_name = string(h.substr(0, colon));
                ttl = val;
            }
            if (name == "transfer-encoding" || (name == "content-length" && (sized || val != "0")))
                return reply(400, "Invalid request.", true);
            if (name == "content-length") sized = true;
            if (name == "accept-encoding" && (val.empty() || val.find("identity;q=0") != View::npos ||
                (val.find("*;q=0") != View::npos && val.find("identity") == View::npos)))
                return reply(400, "Invalid value. Key:Accept-Encoding; Value:" + string(val), true);
        }
        auto missing = [&]() { return reply(404, "Resource not found: " + string(target) + "."); };
        if (method == "PUT") {
            if (forwarded) return reply(400, "Invalid header. Reason: Unsupported header name. Key: X-Forwarded-For");
            if (target != "/latest/api/token") return missing();
            if (ttl_name.empty()) return reply(400, "Token time to live value not found. Use "
                "`X-metadata-token-ttl-seconds` or `X-aws-ec2-metadata-token-ttl-seconds` header to specify the token's lifetime.");
            unsigned seconds;
            if (!decimal(ttl, UINT32_MAX, seconds))
                return reply(400, "Invalid header. Reason: Invalid value. Key:" + ttl_name + "; Value:" + string(ttl));
            if (!seconds || seconds > 21600)
                return reply(400, "Invalid time to live value provided for token: " + std::to_string(seconds)
                             + ". Please provide a value between 1 and 21600.");
            string issued = issue(seconds);
            if (issued.empty()) return reply(500, "Metadata token unavailable.");
            return reply(200, issued, false, ttl_name + ": " + std::to_string(seconds) + "\r\n");
        }
        if (method == "DELETE" || method == "PATCH")
            return reply(405, "Not allowed HTTP method.", false, "Allow: GET, PUT\r\n");
        if (method != "GET") return reply(501, "Unsupported HTTP method.", true);
        if (v2 && !valid(token)) return reply(401, token.empty() ?
            "No MMDS token provided. Use `X-metadata-token` or `X-aws-ec2-metadata-token` header to specify the session token." :
            "MMDS token not valid.");
        unsigned i = tree.lookup(target);
        if (i == tree.nodes.size()) return missing();
        string body;
        if (!tree.render(i, json && !compat, body)) return reply(501, "Cannot retrieve value. The value has an unsupported type.");
        return reply(200, body, json && !compat);
    }
};

constexpr unsigned Fin = 1, Syn = 2, Rst = 4, Push = 8, Ack = 16;
struct Connection {
    Byte mac[6]{};
    uint32_t addr = 0, send = 0, receive = 0;
    uint16_t port = 0;
    unsigned mss = 536, window = 0, sent = 0;
    bool active = false, opening = false, ending = false, ack = false;
    uint64_t touched = 0, retry = 0;
    string request, response;

    void input(Metadata& store, const Byte* data, unsigned size, uint32_t seq,
               uint32_t confirmed, unsigned flags) {
        if (flags & Rst) { active = false; return; }
        if (!(flags & Ack)) return;
        uint32_t accepted = confirmed - send;
        if (accepted && accepted <= sent) {
            send = confirmed;
            if (opening) opening = false;
            else if (!response.empty()) response.erase(0, accepted);
            else if (ending) { active = false; return; }
            sent = 0;
        }
        if (opening || (!size && !(flags & Fin))) return;
        ack = true;
        if (seq != receive || ending) return;
        receive += size;
        if (flags & Fin) { ending = true; ++receive; }
        if (request.size() + size > 16384) { active = false; return; }
        request.append(reinterpret_cast<const char*>(data), size);
        // Bound pipelined output even if the peer stops acknowledging.
        for (;;) {
            size_t end = request.find("\r\n\r\n");
            if (end == string::npos) break;
            string result = store.answer(View(request.data(), end + 4));
            if (response.size() + result.size() > 128 * 1024) { active = false; return; }
            response += result;
            request.erase(0, end + 4);
        }
    }
    // A single outstanding segment keeps memory and retransmission bounded.
    // Only acknowledged bytes are removed from the response.
    unsigned output(Byte* frame, uint32_t ip, uint64_t t) {
        if (!active) return 0;
        if (t - touched > 60 * Second) { active = false; return 0; }
        unsigned flags = Ack, n = 0;
        if (!sent || t >= retry) {
            if (opening) flags |= Syn;
            else if (!response.empty() && window) {
                n = std::min<unsigned>(mss, std::min<unsigned>(window, response.size()));
                flags |= Push;
            } else if (ending && response.empty()) flags |= Fin;
        }
        if (flags == Ack && !ack) return 0;
        ack = false;
        if (flags != Ack) {
            sent = n ? n : 1;
            retry = t + Second / 4;
        }
        auto* h = frame + 14;
        auto* tcp = h + 20;
        const unsigned header = opening ? 24 : 20;
        std::memcpy(frame, mac, 6);
        std::memcpy(frame+6, ServiceMac, 6);
        put16(frame+12, 0x0800);
        std::memset(h, 0, 20 + header);
        h[0] = 0x45; h[8] = 64; h[9] = 6;
        put16(h+2, 20 + header + n);
        put32(h+12, ip); put32(h+16, addr);
        put16(h+10, checksum(h, 20));
        put16(tcp, 80); put16(tcp+2, port);
        put32(tcp+4, send); put32(tcp+8, receive);
        tcp[12] = Byte(header << 2); tcp[13] = Byte(flags);
        put16(tcp+14, 16384);
        if (opening) {
            tcp[20] = 2; tcp[21] = 4;
            put16(tcp+22, mss);
        }
        if (n) std::memcpy(tcp+header, response.data(), n);
        put16(tcp+16, checksum(h+12, 8 + header + n, 6 + header + n));
        return 34 + header + n;
    }
};

struct Stack {
    uint32_t address = 0;
    unsigned mtu = 1500;
    Metadata store;
    Byte arp[42]{};
    bool pending = false;
    Connection clients[32];
    unsigned turn = 0;

    void clear() {
        pending = false;
        for (auto& c : clients) c.active = false;
    }
    bool intercept(const Byte* frame, unsigned size) {
        if (!address || size < 34) return false;
        unsigned protocol = u16(frame+12);
        if (protocol == 0x0806) {
            if (size < 42 || u32(frame+38) != address) return false;
            constexpr Byte query[] = {0, 1, 8, 0, 6, 4, 0, 1};
            if (!std::memcmp(frame+14, query, 8)) {
                std::memcpy(arp, frame+22, 6);
                std::memcpy(arp+6, ServiceMac, 6);
                std::memcpy(arp+12, frame+12, 10);
                arp[21] = 2;
                std::memcpy(arp+22, ServiceMac, 6);
                put32(arp+28, address);
                std::memcpy(arp+32, frame+22, 10);
                pending = true;
            }
            return true;
        }
        if (protocol != 0x0800 || u32(frame+30) != address) return false;
        // Do not forward malformed or non-TCP metadata packets to the TAP.
        auto* ip = frame + 14;
        unsigned ihl = (ip[0] & 15) * 4, total = u16(ip+2);
        if (ip[0] >> 4 != 4 || ihl < 20 || total < ihl + 20 || total > size - 14 ||
            ip[9] != 6 || (u16(ip+6) & 0x3fff)) return true;
        auto* tcp = ip + ihl;
        unsigned thl = (tcp[12] >> 4) * 4, flags = tcp[13];
        if (thl < 20 || thl + ihl > total || u16(tcp+2) != 80) return true;
        auto src = u32(ip+12), seq = u32(tcp+4);
        auto port = u16(tcp);
        Connection* found = nullptr;
        Connection* free = nullptr;
        uint64_t t = now();
        for (auto& c : clients) {
            if (!c.active || t - c.touched > 60 * Second) free = &c;
            else if (c.addr == src && c.port == port) found = &c;
        }
        if ((flags & (Syn | Ack | Rst)) == Syn) {
            auto* c = found ? found : free;
            if (!c) return true;
            *c = Connection{};
            if (!random_bytes(reinterpret_cast<Byte*>(&c->send), 4)) return true;
            c->active = c->opening = true;
            c->receive = seq + 1;
            c->port = port;
            c->addr = src;
            c->touched = t;
            std::memcpy(c->mac, frame+6, 6);
            unsigned requested = 536;
            for (unsigned i = 20; i < thl && tcp[i] != 0;) {
                if (tcp[i] == 1) { ++i; continue; }
                if (i+1 >= thl || tcp[i+1] < 2 || tcp[i+1] > thl-i) break;
                if (tcp[i] == 2 && tcp[i+1] == 4 && u16(tcp+i+2)) requested = u16(tcp+i+2);
                i += tcp[i+1];
            }
            c->mss = std::min(requested, std::min(mtu, 1500u) - 40);
        } else if (found) {
            found->window = u16(tcp+14);
            found->touched = t;
            found->input(store, tcp+thl, total-ihl-thl, seq, u32(tcp+8), flags);
        }
        return true;
    }
    unsigned output(Byte* buf) {
        if (!address) return 0;
        if (pending) {
            pending = false;
            std::memcpy(buf, arp, sizeof arp);
            return sizeof arp;
        }
        auto t = now();
        for (unsigned i = 0; i < 32; ++i) {
            auto n = clients[turn++ % 32].output(buf, address, t);
            if (n) return n;
        }
        return 0;
    }
};
} // namespace

struct NetworkDevice::Impl {
    int fd = -1;
    Byte config[12]{};
    Byte input[Header + Frame]{}, output[Header + Frame]{};
    unsigned held = 0;
    bool local = false;
    Limit rx, tx;
    Stack stack;
    ~Impl() { if (fd >= 0) close(fd); }
};

NetworkDevice::NetworkDevice(Memory mem, const string& name, const string& mac, unsigned mtu)
    : NetworkDevice(mem, -1, mac, mtu) {
    impl_->fd = open_tap(name);
}
NetworkDevice::NetworkDevice(Memory mem, int fd, const string& mac, unsigned mtu)
    : Device(mem, 1, 2, (mac.empty() ? 0 : 1u << 5) | (mtu ? 1u << 3 : 0)),
      impl_(std::make_unique<Impl>()) {
    impl_->fd = fd;
    if (!mac.empty()) {
        require(mac.size() == 17, "Invalid guest MAC");
        for (unsigned i = 0; i < 6; ++i) {
            require(i == 5 || mac[3*i+2] == ':', "Invalid guest MAC");
            impl_->config[i] = Byte(16 * hex(mac[3*i]) + hex(mac[3*i+1]));
        }
    }
    if (mtu) {
        require(mtu >= 68 && mtu <= 65535, "Invalid MTU");
        impl_->config[10] = Byte(mtu);
        impl_->config[11] = Byte(mtu >> 8);
        impl_->stack.mtu = mtu;
    }
}
NetworkDevice::~NetworkDevice() = default;
void NetworkDevice::device_state(DeviceState& state) {
    auto& d = *impl_;
    // A TAP override changes the backend, never the MAC, MTU or guest queues.
    for (auto byte : d.config) state.match(byte);
    for (auto* b : {&d.rx.bytes, &d.rx.ops, &d.tx.bytes, &d.tx.ops}) {
        state.balance(b->config.size, b->config.refill_time, b->config.one_time_burst,
                      b->updated, b->credit);
    }
    // Retain frames already consumed from TAP while waiting for RX credit.
    // Omit replies from local MMDS sessions, including pending token data.
    uint32_t held = d.local ? 0 : d.held;
    state.value(held);
    state.require(!held || (held >= Header && held <= sizeof(d.input)));
    state.bytes(d.input, held);
    if (state.loading()) { d.held = held; d.local = false; }
    auto& s = d.stack;
    state.match(s.address);
    state.match(s.store.v2);
    state.match(s.store.compat);
    state.value(s.pending);
    if (s.pending) state.bytes(s.arp, sizeof(s.arp));
    // The frontend provides the canonical MMDS store. As with a new TAP,
    // callers reconnect any host sessions and obtain fresh instance tokens.
    if (state.loading()) {
        for (auto& client : s.clients) client.active = false;
        for (auto& token : s.store.tokens) token.expiry = 0;
    }
}
void NetworkDevice::patch(const NetRate* rx, const NetRate* tx) {
    if (rx) impl_->rx.set(*rx);
    if (tx) impl_->tx.set(*tx);
}
void NetworkDevice::mmds(const string& ip, bool v2, bool compat, const string& json) {
    auto address = service_ip(ip);
    auto& s = impl_->stack;
    Tree updated(address ? json : "{}");
    if (address != s.address || v2 != s.store.v2) {
        s.clear();
        for (auto& token : s.store.tokens) token.expiry = 0;
        if (impl_->local) impl_->held = 0;
    }
    s.address = address;
    s.store.v2 = v2;
    s.store.compat = compat;
    s.store.tree = std::move(updated);
}
// Stage every copy before changing any guest-visible store. The caller
// serializes this commit with packet processing on the vCPU thread.
void NetworkDevice::publish(NetworkDevice* const* interfaces, unsigned count, const string& json) {
    std::vector<Tree> copies(count, Tree(json));
    for (unsigned i = 0; i < count; ++i)
        interfaces[i]->impl_->stack.store.tree = std::move(copies[i]);
}
void NetworkDevice::reset() {
    impl_->held = 0;
    impl_->stack.clear();
}
uint32_t NetworkDevice::config_read(unsigned offset, unsigned len) const {
    uint32_t value = 0;
    if (len <= 4 && offset <= sizeof(impl_->config) - len)
        std::memcpy(&value, impl_->config + offset, len);
    return value;
}
void NetworkDevice::poll() {
    if (!active()) return;
    drain(1);
    drain(0);
}
int NetworkDevice::process(unsigned queue, Chain& chain) {
    auto& d = *impl_;
    if (queue == 1) {
        unsigned len = chain.readable;
        if (chain.writable || len < Header + 14 || len > sizeof d.output) return 0;
        auto limit = d.tx;
        if (!limit.take(len)) return -1;
        if (!chain.read(0, d.output, len)) return 0;
        // Nothing may require the host to compute a checksum or split a GSO packet.
        if (d.output[0] || d.output[1]) return 0;
        if (d.stack.intercept(d.output + Header, len - Header)) return 0;
        auto n = ::write(d.fd, d.output + Header, len - Header);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return -1;
        d.tx = limit;
        return 0;
    }
    if (chain.readable || chain.writable < Header + 14) return 0;
    if (!d.held) {
        unsigned n = d.stack.output(d.input + Header);
        d.local = n != 0;
        if (!n) {
            auto count = ::read(d.fd, d.input + Header, Frame);
            if (count <= 0) return -1;
            n = unsigned(count);
        }
        d.held = n + Header;
    }
    // Rate limiting may defer a packet which was already read from TAP.
    if (!d.rx.take(d.held)) return -1;
    unsigned size = d.held;
    d.held = 0;
    return chain.writable >= size && chain.write(0, d.input, size) ? int(size) : 0;
}

} // namespace tachyon::virtio
