#include "vsock.hpp"
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

namespace tachyon::virtio {
namespace {
// VIRTIO_VSOCK_TYPE_STREAM, split RX/TX/event queues. The wire header has
// no tail padding, and it may cross several unaligned descriptors.
struct Header {
    uint64_t src, dst;
    uint32_t sport, dport, len;
    uint16_t type, op;
    uint32_t flags, alloc, fwd;
};
constexpr unsigned header_bytes = 44, buffer_bytes = 65536;
static_assert(offsetof(Header, fwd) + 4 == header_bytes);
constexpr unsigned max_peers = 64;
enum Op { Request = 1, Response, Rst, Shutdown, Data, Credit, Ask };
constexpr uint32_t first_port = 1u << 30, last_port = (1u << 31) - 1;

uint64_t now_ms() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

bool transient() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }

bool setup(int fd) {
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0)
        return false;
#ifdef __APPLE__
    int on = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on))) return false;
#endif
    return true;
}

int unix_socket(const std::string& path, bool listener) {
    sockaddr_un addr{};
    if (path.empty() || path.size() >= sizeof(addr.sun_path) ||
        std::strlen(path.c_str()) != path.size()) return -1;
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    auto* sa = reinterpret_cast<const sockaddr*>(&addr);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (setup(fd)) {
        if (listener && !bind(fd, sa, sizeof(addr))) return fd;
        // A local Unix connection either succeeds immediately or the port is
        // unavailable. A full listening queue is a refused connection too.
        if (!listener && !connect(fd, sa, sizeof(addr))) return fd;
    }
    close(fd);
    return -1;
}

bool port_number(const char* s, uint32_t& port) {
    while (*s == ' ' || *s == '\t') ++s;
    for (const char* k = "connect"; *k; ++k, ++s)
        if ((*s | 32) != *k) return false;
    if (*s != ' ' && *s != '\t') return false;
    while (*s == ' ' || *s == '\t') ++s;
    if (*s < '0' || *s > '9') return false;
    uint64_t n = 0;
    while (*s >= '0' && *s <= '9') {
        n = n * 10 + (*s++ - '0');
        if (n > UINT32_MAX) return false;
    }
    while (*s == ' ' || *s == '\t' || *s == '\r') ++s;
    port = uint32_t(n);
    return !*s;
}

struct Peer {
    enum State { Command, Calling, Accepted, Open, Closing, Dead } state = Command;
    int fd;
    uint32_t host = 0, guest = 0;
    uint32_t sent = 0, forwarded = 0, reported = 0, alloc = 0, fwd = 0;
    uint32_t used = 0, shutdown_flags = 0;
    bool greeting = true, readable = false, asked = false, owe_credit = false;
    uint64_t deadline = now_ms() + 5000;
    // First the host's bounded CONNECT line, then any bytes that didn't fit
    // the Unix send buffer. Only forwarded bytes return credit to the guest.
    uint8_t pending[buffer_bytes];
    explicit Peer(int stream) : fd(stream) {}
    ~Peer() { close(fd); }

    uint32_t credit() const {
        uint32_t outstanding = sent - fwd; // both counters wrap modulo 2^32
        return outstanding < alloc ? alloc - outstanding : 0;
    }

    void command(uint32_t port) {
        while (used < 63) {
            ssize_t n = recv(fd, pending + used, 1, 0);
            if (n < 0 && transient()) return;
            if (n != 1 || !pending[used]) break;
            if (pending[used] == '\n') {
                pending[used] = 0;
                if (!port_number(reinterpret_cast<const char*>(pending), guest)) break;
                used = 0;
                host = port;
                state = Calling;
                return;
            }
            ++used;
        }
        state = Dead;
    }

    ssize_t send_bytes(const void* data, unsigned len) {
#ifdef __APPLE__
        return send(fd, data, len, 0);
#else
        return send(fd, data, len, MSG_NOSIGNAL);
#endif
    }

    void flush() {
        if (used) {
            ssize_t n = send_bytes(pending, used);
            if (n < 0 && transient()) return;
            if (n <= 0) { state = Dead; return; }
            used -= n;
            forwarded += n;
            if (used) std::memmove(pending, pending + n, used);
            if (forwarded - reported >= buffer_bytes / 2) owe_credit = true;
        }
        if (!used && (shutdown_flags & 2)) {
            shutdown(fd, SHUT_WR);
            if (shutdown_flags == 3) state = Dead;
        }
    }

    void receive(const Header& h, const Chain& chain) {
        alloc = h.alloc;
        fwd = h.fwd;
        if (credit()) asked = false;
        if (state == Calling && !greeting && h.op == Response) {
            char reply[32];
            int n = std::snprintf(reply, sizeof(reply), "OK %u\n", host);
            state = send_bytes(reply, n) == n ? Open : Dead;
            deadline = 0;
        }
        if (state != Open) return;
        if (h.op == Ask) owe_credit = true;
        if (h.op == Shutdown) {
            shutdown_flags |= (h.flags & 3);
            if (shutdown_flags & 1) shutdown(fd, SHUT_RD);
            if (shutdown_flags == 3) deadline = now_ms() + 5000;
            flush();
        }
        if (h.op == Data && !(shutdown_flags & 2)) {
            if (h.len > buffer_bytes - used ||
                !chain.read(header_bytes, pending + used, h.len)) { state = Dead; return; }
            used += h.len;
            flush();
        }
    }

    // Generate one packet at a time so other active connections get a turn.
    unsigned packet(Chain& chain, uint8_t* buf, unsigned room, uint32_t& len) {
        if (state == Dead) return Rst;
        if (state == Command || state == Closing) return 0;
        if (greeting) {
            greeting = false;
            if (state == Calling) return Request;
            state = Open;
            deadline = 0;
            return Response;
        }
        if (state != Open) return 0;
        if (readable && !(shutdown_flags & 1) && room) {
            uint32_t available = credit();
            if (!available && !asked) { asked = true; return Ask; }
            if (available) {
                if (room > available) room = available;
                if (room > buffer_bytes) room = buffer_bytes;
                ssize_t n = recv(fd, buf, room, 0);
                if (n > 0) {
                    len = uint32_t(n);
                    chain.write(header_bytes, buf, len);
                    sent += len;
                    return Data;
                }
                if (!n) {
                    state = Closing;
                    deadline = now_ms() + 5000;
                    return Shutdown;
                }
                if (!transient()) return Rst;
                readable = false;
            }
        }
        return owe_credit ? Credit : 0;
    }
};
} // namespace

struct Vsock::Impl {
    uint32_t cid;
    std::string path;
    int listener = -1;
    struct stat bound{};
    std::unique_ptr<Peer> peers[max_peers];
    unsigned cursor = 0, reset_count = 0, first_reset = 0;
    uint32_t port = first_port;
    struct { uint32_t host, guest; } resets[max_peers];
    uint8_t data[buffer_bytes];

    Impl(uint32_t guest_cid, const std::string& name) : cid(guest_cid), path(name) {
        if (cid < 3 || cid == UINT32_MAX) return;
        listener = unix_socket(path, true);
        if (listener < 0) return;
        if (lstat(path.c_str(), &bound) || !S_ISSOCK(bound.st_mode) ||
            listen(listener, max_peers)) close_listener();
    }
    ~Impl() { close_listener(); }

    void close_listener() {
        if (listener < 0) return;
        struct stat current;
        if (!lstat(path.c_str(), &current) && S_ISSOCK(current.st_mode) &&
            current.st_dev == bound.st_dev && current.st_ino == bound.st_ino)
            unlink(path.c_str());
        close(listener);
        listener = -1;
    }

    void step() {
        uint64_t now = now_ms();
        for (unsigned i = 0; i < 8; ++i) {
            int fd = accept(listener, nullptr, nullptr);
            if (fd < 0) break;
            unsigned slot = 0;
            while (slot < max_peers && peers[slot]) ++slot;
            if (slot == max_peers || !setup(fd)) close(fd);
            else peers[slot].reset(new Peer(fd));
        }
        pollfd fds[max_peers];
        for (unsigned i = 0; i < max_peers; ++i) {
            Peer* p = peers[i].get();
            short events = 0;
            if (p && (p->state == Peer::Command || (p->state == Peer::Open &&
                !(p->shutdown_flags & 1) && (!p->asked || p->credit())))) events |= POLLIN;
            if (p && p->state == Peer::Open && p->used) events |= POLLOUT;
            fds[i] = {events ? p->fd : -1, events, 0};
        }
        if (::poll(fds, max_peers, 0) < 0) return;
        for (unsigned i = 0; i < max_peers; ++i) {
            Peer* p = peers[i].get();
            if (!p) continue;
            if (p->deadline && now >= p->deadline) {
                if (p->state == Peer::Command) peers[i].reset();
                else p->state = Peer::Dead;
                continue;
            }
            if (!fds[i].revents) continue;
            if (p->state == Peer::Command) {
                p->command(port);
                if (p->state == Peer::Calling) port = port == last_port ? first_port : port + 1;
                if (p->state == Peer::Dead) peers[i].reset();
            } else if (p->state == Peer::Open) {
                if (p->used) p->flush();
                if (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) p->readable = true;
            }
        }
    }

    void send_from_guest(const Chain& chain) {
        Header h{};
        if (!chain.read(0, &h, header_bytes) || h.src != cid || h.dst != 2 ||
            h.len > chain.readable - header_bytes) return;
        unsigned slot = max_peers;
        for (unsigned i = 0; i < max_peers; ++i) {
            Peer* p = peers[i].get();
            if (!p) { slot = i; continue; }
            if (p->state != Peer::Command && p->host == h.dport && p->guest == h.sport) {
                if (h.op == Rst) peers[i].reset();
                else if (h.type != 1 || h.op == Request) p->state = Peer::Dead;
                else p->receive(h, chain);
                return;
            }
        }
        if (h.op == Rst) return;
        if (h.type == 1 && h.op == Request && slot < max_peers &&
            (h.dport < first_port || h.dport > last_port)) {
            char suffix[16];
            std::snprintf(suffix, sizeof(suffix), "_%u", h.dport);
            int fd = unix_socket(path + suffix, false);
            if (fd >= 0) {
                peers[slot].reset(new Peer(fd));
                Peer& p = *peers[slot];
                p.host = h.dport;
                p.guest = h.sport;
                p.state = Peer::Accepted;
                p.alloc = h.alloc;
                return;
            }
        }
        if (reset_count < max_peers)
            resets[(first_reset + reset_count++) % max_peers] = {h.dport, h.sport};
    }

    int receive_at_guest(Chain& chain) {
        if (chain.writable < header_bytes) return 0;
        Header h{2, cid, 0, 0, 0, 1, 0, 0, 0, 0};
        if (reset_count) {
            h.sport = resets[first_reset].host;
            h.dport = resets[first_reset].guest;
            h.op = Rst;
            first_reset = (first_reset + 1) % max_peers;
            --reset_count;
        } else {
            for (unsigned j = 0; j < max_peers; ++j) {
                unsigned i = cursor;
                cursor = (cursor + 1) % max_peers;
                Peer* p = peers[i].get();
                if (!p) continue;
                h.op = p->packet(chain, data, chain.writable - header_bytes, h.len);
                if (!h.op) continue;
                h.sport = p->host;
                h.dport = p->guest;
                h.alloc = buffer_bytes;
                h.fwd = p->reported = p->forwarded;
                p->owe_credit = false;
                if (h.op == Shutdown) h.flags = 3;
                if (h.op == Rst) peers[i].reset();
                break;
            }
        }
        if (!h.op) return -1;
        chain.write(0, &h, header_bytes);
        return int(header_bytes + h.len);
    }
};

Vsock::Vsock(Memory ram, uint32_t cid, const std::string& path)
    : Device(ram, 19, 3), impl_(new Impl(cid, path)) {}
Vsock::~Vsock() = default;
bool Vsock::valid() const { return impl_->listener >= 0; }

void Vsock::reset() {
    for (auto& peer : impl_->peers) peer.reset();
    impl_->reset_count = impl_->first_reset = 0;
    reset_pending_ = reset_sent_ = false;
}

void Vsock::before_save() {
    // Unix streams cannot be transferred to a clone. Signal one standard
    // transport-reset event to both the paused VM and its future clones.
    if (!active()) return;
    for (auto& peer : impl_->peers) peer.reset();
    impl_->reset_count = impl_->first_reset = 0;
    if (reset_sent_ || reset_pending_) return;
    reset_pending_ = true;
    drain(2);
}

void Vsock::device_state(DeviceState& state) {
    state.match(impl_->cid);
    state.value(impl_->port);
    state.require(impl_->port >= first_port && impl_->port <= last_port);
    state.value(reset_pending_);
    state.value(reset_sent_);
    state.require(!reset_pending_ || !reset_sent_);
}

void Vsock::poll() {
    if (active() && valid()) {
        impl_->step();
        drain(0);
    }
}

uint32_t Vsock::config_read(unsigned offset, unsigned len) const {
    if (offset > 8 - len) return 0;
    uint64_t guest = impl_->cid;
    uint32_t result = 0;
    std::memcpy(&result, reinterpret_cast<const uint8_t*>(&guest) + offset, len);
    return result;
}

int Vsock::process(unsigned queue, Chain& chain) {
    if (queue == 0) return impl_->receive_at_guest(chain);
    if (queue == 2) {
        reset_sent_ = false;
        if (!reset_pending_) return -1;
        const uint32_t transport_reset = 0;
        if (!chain.write(0, &transport_reset, 4)) return 0;
        reset_pending_ = false;
        reset_sent_ = true;
        return 4;
    }
    impl_->send_from_guest(chain);
    drain(0);
    return 0;
}
} // namespace tachyon::virtio
