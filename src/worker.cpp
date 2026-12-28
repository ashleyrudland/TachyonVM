// The FTLC process owns the checkpoint format, parallel RAM encoder, file
// I/O and restore. stdin/stdout are a private command channel.
#include "codec.hpp"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <string>
#include <unistd.h>

using namespace rv;
namespace {
constexpr uint64_t Magic = 0x31304d5652445552ULL;
struct Header {
    uint64_t magic;
    uint32_t bytes, cpu_bytes;
    uint8_t cpu[StateLimit];
    Entry block[Blocks];
};
static_assert(sizeof(Header) == 16 + StateLimit + Blocks * sizeof(Entry));

[[noreturn]] void fail(const char* why) {
    std::fprintf(stderr, "snapshot: %s (%s)\n", why, std::strerror(errno));
    std::exit(1);
}
void need(bool ok, const char* why) {
    if (!ok) { errno = EINVAL; fail(why); }
}
void send_all(int fd, const void* data, size_t len) {
    auto* p = static_cast<const uint8_t*>(data);
    while (len) {
        auto n = write(fd, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) fail("write");
        p += n;
        len -= n;
    }
}
template<int Threads, class F> void parallel(F body) {
    uint32_t next = 0;
    auto run = [&] {
        for (;;) {
            unsigned i = __atomic_fetch_add(&next, 1u, __ATOMIC_RELAXED);
            if (i >= Blocks) return;
            body(i);
        }
    };
    std::thread workers[Threads - 1];
    for (auto& t : workers) t = std::thread(run);
    run();
    for (auto& t : workers) t.join();
}

// The virtual reservation touches physical memory proportional to the
// largest encoded image so far.
alignas(16384) uint8_t buffer[sizeof(Header) + Memory];

void save(Shared& shm, const char* path, bool live) {
    auto* h = reinterpret_cast<Header*>(buffer);
    std::memset(h, 0, sizeof(*h));
    h->magic = Magic;
    h->cpu_bytes = shm.cpu_bytes;
    need(h->cpu_bytes && h->cpu_bytes <= StateLimit, "invalid CPU state");
    std::memcpy(h->cpu, shm.cpu, h->cpu_bytes);
    auto* payload = buffer + sizeof(Header);
    auto pack = [&](unsigned i) {
        auto* phase = shm.phase + i;
        if (load(phase) == Empty) return;
        const uint8_t* src = shm.ram;
        if (!claim(phase, Pending, Encoding)) {
            while (load(phase) == Copying) {}
            need(load(phase) == Shadowed, "invalid block ownership");
            src = shm.shadow;
        }
        src += i * Block;
        auto& e = h->block[i];
        classify(e, src);
        if (e.bytes) {
            e.offset = __atomic_fetch_add(&h->bytes, e.bytes, __ATOMIC_RELAXED);
            encode(e, payload + e.offset, src);
        }
        publish(phase, Complete);
    };
    // Too many concurrent faults on a shared mapping can stall a running
    // vCPU. A paused full save can use the extra cores without that cost.
    if (live) parallel<2>(pack);
    else parallel<6>(pack);
    // A failed write must leave the last complete checkpoint usable.
    std::string tmp = std::string(path) + ".XXXXXX";
    int fd = mkstemp(tmp.data());
    if (fd < 0) fail("open output");
    send_all(fd, buffer, sizeof(Header) + h->bytes);
    if (fsync(fd) || close(fd)) fail("sync output");
    if (rename(tmp.c_str(), path)) fail("publish snapshot");
}

void restore(Shared& shm, const char* path, bool resume) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) fail("open input");
    struct stat s{};
    if (fstat(fd, &s)) fail("stat");
    need(s.st_size >= (off_t)sizeof(Header) && s.st_size <= (off_t)sizeof(buffer), "invalid length");
    auto* h = static_cast<const Header*>(mmap(nullptr, s.st_size, PROT_READ, MAP_PRIVATE, fd, 0));
    if (h == MAP_FAILED) fail("map input");
    close(fd);
    need(h->magic == Magic && h->bytes == s.st_size - sizeof(Header) &&
         h->cpu_bytes == shm.cpu_bytes && h->cpu_bytes <= StateLimit, "incompatible snapshot");
    std::memcpy(shm.cpu, h->cpu, h->cpu_bytes);
    auto* payload = reinterpret_cast<const uint8_t*>(h + 1);
    // Check all offsets before allowing the guest to run. Zero blocks
    // need no work. Give a faulting vCPU priority over sequential decode.
    for (unsigned i = 0; i < Blocks; ++i) {
        const auto& e = h->block[i];
        need(valid(e, h->bytes), "malformed block");
#ifdef TACHYON_API
        // Keep holes distinguishable from decoded blocks. The monitor uses
        // this map to resume sparse snapshot tracking after a lazy restore.
        publish(shm.phase + i, e.bytes ? Pending : Empty);
#else
        publish(shm.phase + i, e.bytes ? Pending : Complete);
#endif
    }
    publish(&shm.demand, Blocks);
    if (resume) send_all(1, "K", 1);
    auto fill = [&](unsigned i) {
        if (!claim(shm.phase + i, Pending, Encoding)) return;
        const auto& e = h->block[i];
        decode(e, shm.ram + i * Block, payload + e.offset);
        publish(shm.phase + i, Complete);
    };
    parallel<2>([&](unsigned i) {
        if (load(&shm.demand) < Blocks) {
            unsigned wanted = __atomic_exchange_n(&shm.demand, Blocks, __ATOMIC_ACQ_REL);
            if (wanted < Blocks) fill(wanted);
        }
        fill(i);
    });
    publish(&shm.restored, 1);
    munmap((void*)h, s.st_size);
}
}

int main(int argc, char** argv) {
    need(argc == 3, "usage: rv-store SHM_FD SNAPSHOT");
    int fd = std::atoi(argv[1]);
    auto* shm = static_cast<Shared*>(mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    if (shm == MAP_FAILED) fail("map shared RAM");
    close(fd);
    bool fresh = true;
    for (;;) {
        send_all(1, "K", 1);
        char op;
        auto n = read(0, &op, 1);
        if (!n) break;
        if (n < 0) fail("read command");
        if (op == 'S' || op == 'C') save(*shm, argv[2], op == 'C');
        else if ((op == 'R' || op == 'L') && fresh) {
            restore(*shm, argv[2], op == 'L');
#ifndef TACHYON_API
            if (op == 'L') return 0;
#endif
            // The API worker stays alive. The K at the top of the next
            // iteration signals decode completion after L's early K.
        } else need(false, "unexpected operation");
        fresh = false;
    }
}
