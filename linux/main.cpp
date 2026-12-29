// One KVM vCPU and one control pipe. x86 uses a persistent copy worker.
// The ARM monitor forks only when the vCPU is stopped and no helpers exist.
#include "store.hpp"
#ifdef TACHYON_API
#include "../src/api_devices.hpp"
#include "restrict.hpp"
#include "workingset.hpp"
#endif
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <linux/futex.h>
#include <memory>
#include <stdexcept>
#include <sys/time.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace tachyon;
void require(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}
void send_all(int fd, const void* p, size_t n) {
    const char* data = static_cast<const char*>(p);
    while (n) {
        auto count = write(fd, data, n);
        if (count < 0 && errno == EINTR) continue;
        require(count > 0, "pipe write failed");
        data += count;
        n -= count;
    }
}
void ack(int fd) { send_all(fd, "K", 1); }
#ifdef TACHYON_API
char command(bool payload = false) {
#else
char command() {
#endif
    char c = 0;
    ssize_t rc;
    do rc = read(0, &c, 1); while (rc < 0 && errno == EINTR);
    require(rc >= 0, "pipe read failed");
#ifdef TACHYON_API
    // EOF at a command boundary means quit. It must never inject a 'Q'.
    require(!payload || rc == 1, "missing UART byte");
#endif
    return rc == 0 ? 'Q' : c;
}

#ifdef TACHYON_API
// Target the control thread even when a snapshot helper is alive. A SIGIO
// arriving between poll() and KVM_RUN must also wake an otherwise idle guest.
uint8_t* control_exit = nullptr;
struct ControlWake {
    explicit ControlWake(Machine& vm) {
        __atomic_store_n(&control_exit, &vm.smp.slots[0].area->immediate_exit, __ATOMIC_RELEASE);
    }
    ~ControlWake() { __atomic_store_n(&control_exit, static_cast<uint8_t*>(nullptr), __ATOMIC_RELEASE); }
};
void wake(int signal) {
    if (signal == SIGIO) {
        auto* byte = __atomic_load_n(&control_exit, __ATOMIC_ACQUIRE);
        if (byte) __atomic_store_n(byte, 1, __ATOMIC_RELEASE);
    }
}
#else
void wake(int) {}
#endif
void controls() {
    struct sigaction sa{};
    sa.sa_handler = wake;
    sigemptyset(&sa.sa_mask);
    sigset_t signals;
    sigemptyset(&signals);
    for (int sig : {SIGIO, SIGALRM, SIGCHLD}) {
        sigaddset(&signals, sig);
        require(!sigaction(sig, &sa, nullptr), "cannot install KVM interrupt handler");
    }
    require(!sigprocmask(SIG_UNBLOCK, &signals, nullptr), "cannot unblock control signals");
    int flags = fcntl(0, F_GETFL);
#ifdef TACHYON_API
    // FTLC's libc headers omit f_owner_ex. This is the Linux UAPI layout
    // on both x86-64 and arm64, with F_OWNER_TID = 0 and F_SETOWN_EX = 15.
    struct ThreadOwner { int type; pid_t pid; } owner{0, pid_t(syscall(SYS_gettid))};
    constexpr int SetOwnerEx = 15;
    int attached = fcntl(0, SetOwnerEx, &owner);
#else
    int attached = fcntl(0, F_SETOWN, getpid());
#endif
    require(flags >= 0 && attached >= 0 && fcntl(0, F_SETFL, flags | O_ASYNC) >= 0,
            "cannot watch command pipe");
    // Retain a watchdog for idle guests and device polling.
    itimerval timer{};
    timer.it_interval.tv_usec = timer.it_value.tv_usec = 10000;
    require(!setitimer(ITIMER_REAL, &timer, nullptr), "cannot arm KVM watchdog");
}
bool pending() {
    pollfd p{0, POLLIN, 0};
    int n;
    do n = poll(&p, 1, 0); while (n < 0 && errno == EINTR);
    require(n >= 0, "cannot poll command pipe");
    return n != 0;
}

#ifdef TACHYON_API
#include "smp.inc"
#ifdef __x86_64__
void place_copy_helper();
#endif

// The control pipe is synchronous. Defer its response, returning to KVM
// and device polling until the copy worker has synced the initial file.
struct Preparation {
    PreparedImage image;
    std::thread helper;
    uint32_t done = 0;
    std::string result;
    ~Preparation() {
        if (helper.joinable()) helper.join();
#ifdef __x86_64__
        if (arming.joinable()) arming.join();
#endif
    }
#ifdef __x86_64__
    uint64_t map[PreparedImage::Words]{};
    bool logged = false;
    std::thread arming;
    void arm(Machine& vm, const Ram& ram) {
        if (!logged || !vm.manual_logging()) return;
        // KVM can start with every bit set. Arm write protection gradually
        // during boot without reading guest memory or producing a snapshot.
        arming = std::thread([this, &vm, &ram] {
            try { pass(vm, ram, true); }
            catch (const std::exception&) {
                // The actual request always retries the complete re-arm.
            }
        });
    }
    // Retire the sampled bits *before* writing each batch. Any stores that
    // race the copy remain in the next log, even on a never-resident page.
    unsigned pass(Machine& vm, const Ram& ram, bool initial) {
        vm.dirty_pages(map);
        const unsigned words = ApiDevices::memory_size() / (4096 * 64);
        unsigned count = 0;
        for (unsigned i = 0; i < words; ++i) count += __builtin_popcountll(map[i]);
        if (!count || (!initial && count < 96 && vm.manual_logging())) return 0;
        for (unsigned i = 0; i < words;) {
            // Bound each write-protection update to 4 MiB on dense maps.
            unsigned n = count >= 2048 ? 16 : 128;
            if (n > words - i) n = words - i;
            uint64_t any = 0;
            for (unsigned j = i; j < i+n; ++j) any |= map[j];
            if (any) {
                if (vm.manual_logging()) vm.clear_pages(map+i, i*64, n*64);
                if (!initial) image.patch(ram, map, i, n);
                else if (vm.manual_logging()) {
                    // Allow guest progress between consecutive remote TLB
                    // invalidations. No writes need copying in this pass.
                    const timespec t{0, 50000};
                    nanosleep(&t, nullptr);
                }
            }
            i += n;
        }
        return count;
    }
    unsigned complete(Machine& vm, const std::string& path, const CpuState& cpu, const Ram& ram) {
        if (logged) {
            vm.dirty_pages(map);
            return image.finish_logged(path.c_str(), cpu, ram, map);
        }
        return image.complete(path.c_str(), cpu, ram);
    }
#endif
    void start(const std::string& path, const Ram& ram, Machine& vm) {
        require(!helper.joinable(), "snapshot preparation in progress");
        done = 0;
        helper = std::thread([this, path, &ram, &vm] {
            try {
#ifdef __x86_64__
                place_copy_helper();
                if (arming.joinable()) arming.join();
                if (logged) {
                    // A failed second preparation must not retire dirty bits
                    // needed by an older image that is still open for retry.
                    image.begin_log();
                    pass(vm, ram, true);
                }
                image.prepare(path.c_str(), ram, logged);
                if (logged) {
                    // Bound pre-copy work even for a saturated write stream.
                    for (unsigned i = 0; i < 3 && pass(vm, ram, false); ++i) {}
                    image.seal_copy();
                }
#else
                image.prepare(path.c_str(), ram);
#endif
                result = "+";
            } catch (const std::exception& e) {
                result = std::string("-") + e.what();
            }
            rv::publish(&done, 1);
#ifdef __x86_64__
            // Promptly return the HTTP acknowledgement. The deferred worker
            // may otherwise wait a whole watchdog tick inside KVM_RUN.
            vm.kick();
#endif
        });
    }
    void reap(int reply) {
        if (!helper.joinable() || !rv::load(&done)) return;
        helper.join();
        send_device_response(reply, result);
    }
};
#endif

// Keep workers off the vCPU within the affinity mask granted to this process.
struct Placement {
    unsigned long helpers[16]{};
    bool active = false, attempted = false;
    unsigned long all[16]{};
    void release() { if (active) syscall(SYS_sched_setaffinity, 0, sizeof(all), all); }
    void pin() {
        if (!active) return;
        unsigned long cpu[16];
        for (unsigned i = 0; i < 16; ++i) cpu[i] = all[i] ^ helpers[i];
        syscall(SYS_sched_setaffinity, 0, sizeof(cpu), cpu);
    }
    void reserve() {
        attempted = true;
        unsigned long cpu[16]{};
        if (syscall(SYS_sched_getaffinity, 0, sizeof(helpers), helpers) < 0) return;
        unsigned count = 0, last = 1024;
        for (unsigned i = 0; i < 1024; i++) if (helpers[i/64] & (1ul << (i%64))) {
            last = i;
            ++count;
        }
        if (count < 3) return;
        // Prefer the CPU we already occupy, avoiding a migration on launch.
        unsigned here;
        if (!syscall(SYS_getcpu, &here, nullptr, nullptr) && here < 1024 &&
            (helpers[here/64] & (1ul << (here%64)))) last = here;
        cpu[last/64] = 1ul << (last%64);
        std::memcpy(all, helpers, sizeof(all));
        helpers[last/64] &= ~cpu[last/64];
        active = syscall(SYS_sched_setaffinity, 0, sizeof(cpu), cpu) == 0;
    }
    void worker() {
        if (active) syscall(SYS_sched_setaffinity, 0, sizeof(helpers), helpers);
    }
};
Placement cpus;
#if defined(TACHYON_API) && defined(__x86_64__)
// A restored guest may have reserved one logical CPU for KVM_RUN. The
// pre-copy thread and its parallel workers should inherit the other CPUs.
void place_copy_helper() { cpus.worker(); }
#endif

bool run_guest(Machine& vm) {
    int c = vm.run();
    require(c != -2, "guest shut down");
    if (c >= 0) {
        const char byte = char(c);
        send_all(1, &byte, 1);
    }
    return c == 1;
}
struct Checkpoint {
    const char* path;
    int reply;
    CpuState saved{};
    Ram* reference = nullptr;
    Checkpoint(const char* file, int fd) : path(file), reply(fd) {}

#ifdef __x86_64__
    // One worker owns the mirror until it asks the vCPU thread to finish
    // the copy. A release/acquire handoff protects both RAM and CPU state.
    enum State : uint32_t { Idle, Requested, StopGuest, Write, Quit };
    uint32_t phase = Idle;
    std::thread helper;
    std::unique_ptr<Ram> mirror;
    static constexpr unsigned Words = RamSize / 4096 / 64;
    uint64_t map[Words]{};

    void signal(State state) {
        rv::publish(&phase, state);
        syscall(SYS_futex, &phase, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
    }
    void wait(State state, const timespec* timeout = nullptr) {
        // The caller checks the predicate again after interrupts and races.
        syscall(SYS_futex, &phase, FUTEX_WAIT_PRIVATE, state, timeout, nullptr, 0);
    }

    void refresh(Machine& vm, const Ram& ram, bool running, bool background = false) {
        vm.dirty_pages(map);
        unsigned count = 0;
        for (auto bits : map) count += __builtin_popcountll(bits);
        // Only manual logging allows us to inspect bits without retiring
        // them. Keep small changes pending until there is an actual request.
        if (!count || (background && count < (48 * rv::MiB / 4096))) return;
        const bool split = running && vm.manual_logging();
        // Below 512 KiB, finish with one stopped copy. No bits have been
        // cleared, so writes after this sample are included in that copy.
        if (split && count < 128) return;

        // Re-arm writes before copying. Limiting each dense clear to 4 MiB
        // lets KVM resume the guest between MMU updates. During the stopped
        // pass keep bits set for the next request on manual-logging hosts.
        // A sparse batch may span 32 MiB. Each set bit still names one page.
        constexpr unsigned SparseBatch = 128;
        static_assert(Words % SparseBatch == 0 && (Words & (Words - 1)) == 0);
        const bool sparse = split && count < 2048;
        const unsigned batch = count >= 2048 ? 16 : SparseBatch;
        for (unsigned offset = 0; offset < Words; offset += batch) {
            // Separate adjacent hot regions with work elsewhere in RAM.
            // The odd stride permutes all the power-of-two batches once.
            // Keep the stopped pass sequential so it can drain every bit.
            const unsigned i = sparse ? (offset * 5) % Words : offset;
            uint64_t any = 0;
            for (unsigned j = i; j < i + batch; ++j) any |= map[j];
            if (!any) continue;
            if (sparse) {
                // Sparse writes take very little time to copy. Space out
                // successive TLB invalidations so the vCPU can make progress.
                timespec t{0, 80000};
                nanosleep(&t, nullptr);
            }
            if (split) vm.clear_pages(map + i, i * 64, batch * 64);
            for (unsigned j = i; j < i + batch; ++j) {
                for (auto bits = map[j]; bits; bits &= bits - 1) {
                    size_t offset = (j * 64 + __builtin_ctzll(bits)) * 4096;
                    mirror->invalidate(offset);
                    std::memcpy(mirror->data + offset, ram.data + offset, 4096);
                }
            }
        }
    }
    void work(Machine& vm, const Ram& ram) {
        cpus.worker();
        vm.set_memory(ram.data, true);
        mirror = std::make_unique<Ram>();
        // Start logging before reading any bytes. Writes racing this seed
        // remain in KVM's bitmap, including newly allocated guest pages.
        BundleWriter encoder;
        if (vm.manual_logging()) {
            vm.dirty_pages(map);
            // Start with an all-dirty bitmap when supported. Enable
            // protection gradually, before sampling anonymous residency.
            for (unsigned i = 0; i < Words; i += 16) {
                vm.clear_pages(map + i, i * 64, 16 * 64);
                timespec t{0, 100000};
                nanosleep(&t, nullptr);
            }
        }
        seed_mirror(ram, *mirror);
        const timespec interval{0, 8000000};
        for (;;) {
            while (rv::load(&phase) == Idle) {
                wait(Idle, vm.manual_logging() ? &interval : nullptr);
                if (vm.manual_logging() && rv::load(&phase) == Idle)
                    refresh(vm, ram, true, true);
            }
            if (rv::load(&phase) == Quit) return;
            refresh(vm, ram, true);
            if (!rv::claim(&phase, Requested, StopGuest)) return;
            vm.kick();
            while (rv::load(&phase) == StopGuest) wait(StopGuest);
            if (rv::load(&phase) == Quit) return;
            encoder.save(path, saved, *mirror);
            // Keep subsequent control replies behind this acknowledgement.
            ack(reply);
            if (!rv::claim(&phase, Write, Idle)) return;
            syscall(SYS_futex, &phase, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
        }
    }
    void launch(Machine& vm, const Ram& ram) {
        helper = std::thread([&] {
            try {
                work(vm, ram);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "checkpoint: %s\n", e.what());
                _exit(1);
            }
        });
    }
    void prepare(Machine& vm, const Ram& ram) {
        signal(Requested);
        if (!helper.joinable()) launch(vm, ram);
        while (rv::load(&phase) == Requested) run_guest(vm);
    }
    void reap(bool command_pending) {
        // EOF can follow a live request before publication completes.
        // Drain the writer so that closing stdin does not lose its reply.
        if (command_pending)
            while (rv::load(&phase) == Write) wait(Write);
    }
    void dispatch(Machine& vm, const Ram& ram) {
        refresh(vm, ram, false);
        signal(Write);
    }
    ~Checkpoint() {
        signal(Quit);
        if (helper.joinable()) helper.join();
        delete reference;
    }
#else
    pid_t writer = 0;
    // ARM KVM uses the portable fork path for every live save.
    void reap(bool wait) {
        if (!writer) return;
        int status;
        pid_t rc;
        do rc = waitpid(writer, &status, wait ? 0 : WNOHANG); while (rc < 0 && errno == EINTR);
        if (!rc) return;
        require(rc == writer && WIFEXITED(status) && !WEXITSTATUS(status), "checkpoint child failed");
        writer = 0;
        ack(reply);
    }
    void dispatch(Machine&, const Ram& ram) {
        writer = fork();
        require(writer >= 0, "fork checkpoint writer failed");
        if (!writer) {
            try {
                cpus.worker();
                save_image(path, saved, ram, true);
                _exit(0);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "checkpoint: %s\n", e.what());
                _exit(1);
            }
        }
    }
    ~Checkpoint() { delete reference; }
#endif
    void save(Machine& vm, const Ram& ram, char op) {
        if (op != 'S' && !cpus.attempted) cpus.reserve();
#ifdef __x86_64__
        if (op != 'S') prepare(vm, ram);
#endif
        vm.save(saved);
        if (op == 'S') {
            cpus.release();
            save_image(path, saved, ram, false);
            cpus.pin();
            ack(reply);
            return;
        }
        if (op == 'V') {
            require(!reference, "unverified snapshot");
            reference = new Ram;
            std::memcpy(reference->data, ram.data, RamSize);
        }
        dispatch(vm, ram);
    }
    void verify(const Ram& ram, bool live) {
        require(!live || reference, "no reference for live snapshot");
        Ram decoded;
        CpuState state{};
        Loader verify_loader;
        verify_loader.kvm = true;
        load_image(path, state, decoded, &verify_loader);
        verify_loader.finish();
        const auto bytes = live ? reference->data : ram.data;
        require(!std::memcmp(&saved, &state, sizeof(saved)), "checkpoint CPU or device mismatch");
        require(!std::memcmp(bytes, decoded.data, RamSize), "checkpoint RAM mismatch");
        uint32_t changed = 0;
        if (live) {
            for (size_t i = 0; i < RamSize; i += 4096)
                changed += std::memcmp(bytes + i, ram.data + i, 4096) != 0;
            delete reference;
            reference = nullptr;
        }
        ack(reply);
        if (live) send_all(reply, &changed, sizeof(changed));
    }
};
}

int main(int argc, char** argv) try {
#if defined(TACHYON_API) && defined(__x86_64__)
    const bool standby = argc == 4 && !std::strcmp(argv[3], "--standby");
    require(standby || argc == 3 || argc == 6, "invalid API worker invocation");
    bool boot = argc == 6;
#else
    require(argc == 3 || argc == 6, "usage: tachyonvm CHECKPOINT ACK_FD [KERNEL INITRD BOOT_ARGS]");
    const bool boot = argc == 6;
#endif
    const int reply = std::atoi(argv[2]);
#ifdef TACHYON_API
    drop_worker_caps();
#endif
#ifdef __x86_64__
    Machine vm;
#ifdef TACHYON_API
    // KVM_CREATE_VCPU can take several milliseconds on nested hosts. Let
    // request parsing and snapshot validation proceed while KVM builds the
    // board. Only the owner thread binds RAM or runs a vCPU.
    struct Platform {
        std::thread setup;
        void finish() { if (setup.joinable()) setup.join(); }
        ~Platform() { finish(); }
    } platform;
    if (standby) platform.setup = std::thread([&vm] {
        try { vm.prepare_platform(); }
        catch (const std::exception& e) {
            std::fprintf(stderr, "prepare KVM: %s\n", e.what());
            _exit(1);
        }
    });
#endif
#endif
    ack(reply);
    char start = command();
#if defined(TACHYON_API) && defined(__x86_64__)
    std::string fields[8], image;
    char* configured[6]{};
    if (standby) {
        if (start == 'Q') return 0;
        require(start == 'B' || start == 'L' || start == 'H', "missing worker configuration");
        const auto frame = read_device_request();
        size_t offset = 0;
        for (auto& field : fields) {
            auto end = frame.find('\0', offset);
            require(end != std::string::npos, "incomplete worker configuration");
            field = frame.substr(offset, end - offset);
            offset = end + 1;
        }
        require(offset == frame.size() && !fields[0].empty() && fields[0].find('/') == std::string::npos,
                "invalid worker configuration");
        image = std::string(argv[1]) + "/" + fields[0];
        configured[1] = image.data();
        for (int i = 3; i < 6; ++i) configured[i] = fields[i + 2].data();
        argv = configured;
        require(!setenv("TACHYON_VCPUS",fields[1].c_str(),1) &&
                !setenv("TACHYON_RAM_MIB",fields[2].c_str(),1) &&
                !setenv("TACHYON_TRACK_DIRTY",fields[3].c_str(),1) &&
                !setenv("TACHYON_WORKING_SET",fields[4].c_str(),1), "set worker configuration");
        vm.smp.count = vcpu_count();
        boot = start == 'B';
    }
#endif
#ifdef TACHYON_API
    // Hold a restored vCPU before its first KVM_RUN, without queuing a ping.
    const bool hold = !boot && start == 'H';
    if (hold) start = 'L';
#endif
    require(start == 'B' || (!boot && start == 'L'), "expected boot or restore");
    Ram ram;
    Checkpoint snap{argv[1], reply};
    Loader loader;
#ifdef __x86_64__
    loader.kvm = true;
#ifdef TACHYON_API
    // Read-only pmem maps its own backing. A queue barrier below prevents
    // its flush requests from racing the single-consumer RAM pager.
    loader.prefer_large_pages = ApiDevices::only_readonly_pmem();
    loader.kvm = vm.smp.count == 1 && (!ApiDevices::count() || loader.prefer_large_pages);
    if (loader.kvm) vm.fault = Loader::fault;
#else
    vm.fault = Loader::fault;
#endif
    vm.opaque = &loader;
    bool prepare_live = boot && !std::getenv("TACHYON_ON_DEMAND");
#ifdef TACHYON_API
    prepare_live = false;
    const char* tracking = std::getenv("TACHYON_TRACK_DIRTY");
    const bool log_api = tracking && !std::strcmp(tracking, "1") && !ApiDevices::count();
    Boot boot_info{};
#endif
    if (boot) {
        if (prepare_live) cpus.reserve();
#ifdef TACHYON_API
        // Boot data depends only on the validated configuration and RAM.
        // KVM can finish creating the platform while we populate the image.
        const auto line = ApiDevices::boot_args(argv[5]);
        boot_info = load_guest(ram.data, argv[3], argv[4], line.c_str());
        platform.finish();
        vm.attach(ram.data, log_api);
#else
        vm.attach(ram.data);
#endif
    } else {
        // Validate the snapshot alongside KVM setup. Keep the decoder's
        // mapping changes out of the vCPU and device restore path.
#ifdef TACHYON_API
        if (loader.kvm)
#endif
            cpus.reserve();
        if (cpus.active) syscall(SYS_getcpu, &loader.vcpu, nullptr, nullptr);
        loader.blocked = 1;
        std::thread prep([&] {
            cpus.worker();
            try {
                load_image(snap.path, snap.saved, ram, &loader);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "load: %s\n", e.what());
                _exit(1);
            }
        });
        try {
#ifdef TACHYON_API
            platform.finish();
            vm.attach(ram.data, log_api);
#else
            vm.attach(ram.data);
#endif
        } catch (...) {
            loader.allow_publication();
            prep.join();
            throw;
        }
        prep.join();
    }

#else
    Machine vm(ram.data);
    if (!boot) load_image(snap.path, snap.saved, ram, &loader);
#endif
#ifdef TACHYON_API
    ApiDevices devices(vm, ram.data);
    vm.devices = &devices;
    if (loader.demand && ApiDevices::count()) {
        require(ApiDevices::only_readonly_pmem(), "unsafe device during demand restore");
        devices.before_first_dma([](void* ctx) { static_cast<Loader*>(ctx)->finish(); }, &loader);
    }
#endif
    if (boot) {
#if defined(TACHYON_API) && defined(__x86_64__)
        const auto& info = boot_info;
#elif defined(TACHYON_API)
        const auto line = ApiDevices::boot_args(argv[5]);
        auto info = load_guest(ram.data, argv[3], argv[4], line.c_str());
#else
        auto info = load_guest(ram.data, argv[3], argv[4], argv[5]);
#endif
        vm.boot(info.pc, info.params);
    } else {
        vm.restore(snap.saved);
#ifdef TACHYON_API
        if (ApiDevices::count()) devices.restore();
#endif
        if (loader.demand) loader.allow_publication();
#ifdef TACHYON_API
        WorkingSet::apply(ram.data, ApiDevices::memory_size(), loader);
#endif
        if (start == 'B') vm.send('p');
    }
#ifdef TACHYON_API
    ControlWake control_wake(vm);
#endif
    controls();
#ifdef TACHYON_API
    Secondaries aps(vm);
    Preparation preparation;
#ifdef __x86_64__
    preparation.logged = log_api;
#endif
    aps.start();
    // The kernel changes ownership of /proc/self/pagemap on PR_SET_DUMPABLE.
    // Read only our own present/swapped bits, under the original user and
    // Landlock policy. A denied open still forces a complete scan.
    retain_occupancy_reader();
    restrict_worker();
#ifdef __x86_64__
    if (boot) preparation.arm(vm, ram);
#endif
    if (!hold) aps.resume();
#endif
    ack(reply);
    bool paused = false, have_paused_save = false;
#ifdef TACHYON_API
    paused = hold;
#endif
    for (;;) {
        snap.reap(false);
#ifdef TACHYON_API
        // Clear stale kicks before checking both sources of pending work.
        __atomic_store_n(&vm.smp.slots[0].area->immediate_exit, 0, __ATOMIC_RELEASE);
        preparation.reap(reply);
#endif
        if (!paused && !pending()) {
#ifdef TACHYON_API
            {
                BusLock lock(vm.smp);
                if (devices.needs_poll()) devices.poll();
            }
#endif
            const bool ready = run_guest(vm);
#ifdef __x86_64__
            // The guest signals readiness with SOH on its UART. Defer the
            // background mirror until then, avoiding dirty tracking during
            // startup. An earlier live request always starts it immediately.
            if (ready && prepare_live) {
                prepare_live = false;
                if (!snap.helper.joinable()) snap.launch(vm, ram);
            }
#else
            (void)ready;
#endif
            continue;
        }
        char op = command();
        snap.reap(true);
        if (op == 'Q') {
#if defined(TACHYON_API) && defined(__x86_64__)
            // Demand restore has one vCPU and no asynchronous DMA readers.
            // This thread will never re-enter KVM. A save (including a
            // prepared save) has already joined the loader before reading.
            if (loader.demand) loader.discard();
#endif
            return 0;
        }
        if (op == 'M') {
            ack(reply);
            send_all(reply, loader.demand ? "F" : "E", 1);
            continue;
        }
        if (op == 'P') {
#ifdef TACHYON_API
            aps.pause();
#endif
            paused = true;
        } else if (op == 'U') {
#ifdef TACHYON_API
            aps.resume();
#endif
            paused = false;
            have_paused_save = false;
        } else if (op == 'S' || op == 'C' || op == 'V') {
            require(paused == (op == 'S'), "wrong VM state for snapshot");
            loader.finish();
#ifdef TACHYON_API
            require(op == 'S', "API snapshots require a paused guest");
            if (ApiDevices::count()) devices.save();
#endif
            snap.save(vm, ram, op);
            have_paused_save = op == 'S';
            continue;
        } else if (op == 'X' || op == 'I') {
            require(paused == (op == 'I'), "wrong VM state for verification");
            // Restoring the KVM wall clock can update its shared page
            // before the first instruction. I compares only a paused save.
            require(op != 'I' || have_paused_save, "no snapshot from this pause");
            loader.finish();
            snap.verify(ram, op == 'X');
            continue;
        }
#ifndef TACHYON_API
        else if (op == 'p' || op == 's' || op == 'w' || op == 'f') vm.send(op);
#endif
#ifdef TACHYON_API
        else if (op == 'D') {
            const auto request = read_device_request();
            std::string result;
            if (request.starts_with("working-set\x1f")) {
                result = boot ? "-Working set error: the microVM wasn't restored from a snapshot" :
                         WorkingSet::record(request.substr(12), ram.data, ApiDevices::memory_size());
            } else if (request.starts_with("prepare\x1f") || request.starts_with("diff\x1f")) {
                try {
                    const bool preparing = request[0] == 'p';
                    const auto path = request.substr(preparing ? 8 : 5);
                    require(!path.empty() && path.front() == '/' &&
                            path.find('\x1f') == std::string::npos && path.find('\0') == std::string::npos,
                            "invalid prepared snapshot path");
                    require(paused != preparing, "wrong VM state for prepared snapshot");
                    loader.finish();
                    if (preparing) {
                        preparation.start(path, ram, vm);
                        continue;
                    }
                    preparation.image.validate(path.c_str());
                    if (ApiDevices::count()) devices.save();
                    vm.save(snap.saved);
#ifdef __x86_64__
                    auto changed = preparation.complete(vm, path, snap.saved, ram);
#else
                    auto changed = preparation.image.complete(path.c_str(), snap.saved, ram);
#endif
                    result = "+" + std::to_string(changed);
                    have_paused_save = true;
                } catch (const std::exception& e) {
                    result = std::string("-") + e.what();
                }
            } else {
                BusLock lock(vm.smp);
                result = devices.control(request);
            }
            send_device_response(reply, result);
            continue;
        }
        else if (op == 'T' || op == 'A' || op == 'W') {
            // Consume the whole frame even if the sender must retry later.
            unsigned size = op == 'T' ? 1 : static_cast<unsigned char>(command(true));
            if (op == 'W') size |= static_cast<unsigned char>(command(true)) << 8;
            uint8_t bytes[sizeof(SerialInput::bytes)];
            require(size && size <= sizeof(bytes) && (op != 'W' || size > 255), "invalid UART batch");
            for (unsigned pos = 0; pos < size;) {
                auto n = read(0, bytes + pos, size - pos);
                if (n < 0 && errno == EINTR) continue;
                require(n > 0, "truncated UART batch");
                pos += n;
            }
            unsigned accepted;
            {
                BusLock lock(vm.smp);
                accepted = vm.queue_serial(bytes, size);
            }
            if (op == 'T') accepted = accepted ? 'K' : 'F';
            const uint8_t count[] = {uint8_t(accepted), uint8_t(accepted >> 8)};
            send_all(reply, count, op == 'W' ? 2 : 1);
            continue;
        }
#endif
        else throw std::runtime_error("unknown monitor command");
        ack(reply);
    }
} catch (const std::exception& e) {
    std::fprintf(stderr, "tachyonvm: %s\n", e.what());
    return 1;
}
