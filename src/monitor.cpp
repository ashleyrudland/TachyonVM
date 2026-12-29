// Linux guest monitor. This process alone links Apple's Hypervisor framework.
// The FTLC worker and this monitor map the same unlinked POSIX memory object.
#include "boot.hpp"
#ifdef TACHYON_API
#include "api_devices.hpp"
#include <filesystem>
#include <mach-o/dyld.h>
#include <poll.h>
#endif
#include "hvf.hpp"
#include "shared.hpp"
#include <Hypervisor/Hypervisor.h>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <memory>
#include <semaphore>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;
using namespace tachyon;
using namespace rv;
using namespace std::chrono_literals;
static_assert(Memory == RamSize && sizeof(CpuState) <= StateLimit);

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void send_byte(int fd, char c) {
    require(write(fd, &c, 1) == 1, "write to pipe failed");
}
char receive(int fd) {
    char c;
    ssize_t n;
    do { n = read(fd, &c, 1); } while (n == -1 && errno == EINTR);
    require(n >= 0, "read from pipe failed");
    return n ? c : 0;
}
#ifdef TACHYON_API
// Resolve the installed worker, including any symlinks, independently of
// the directory from which the client started the API.
std::string store_executable() {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    require(size && !_NSGetExecutablePath(path.data(), &size), "cannot find API worker");
    return (std::filesystem::canonical(path.c_str()).parent_path() / "rv-store-api").string();
}
#endif
class Store {
    pid_t pid{};
    int tx{}, rx{};
public:
    Shared* shm;
    explicit Store(const char* file, bool defer_ready = false) {
#ifdef TACHYON_API
        auto path = store_executable();
        char* exe = path.data();
#endif
        char name[32];
        std::snprintf(name, sizeof(name), "/rv-%d-%08x", getpid(), arc4random());
        int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
        require(fd >= 0, "shm_open failed");
        shm_unlink(name);
        require(!ftruncate(fd, sizeof(Shared)), "cannot size shared memory");
        shm = static_cast<Shared*>(mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
        require(shm != MAP_FAILED, "cannot map shared memory");
        shm->cpu_bytes = sizeof(CpuState);
        int in[2], out[2];
        require(!pipe(in) && !pipe(out), "cannot create worker pipes");
        posix_spawn_file_actions_t a;
        posix_spawn_file_actions_init(&a);
        posix_spawn_file_actions_adddup2(&a, in[0], 0);
        posix_spawn_file_actions_adddup2(&a, out[1], 1);
        // shm_open sets FD_CLOEXEC. Dup to a distinct descriptor.
        int child_fd = fd == 3 ? 4 : 3;
        posix_spawn_file_actions_adddup2(&a, fd, child_fd);
        posix_spawn_file_actions_addinherit_np(&a, 2);
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
#ifndef TACHYON_API
        char exe[] = "build/rv-store";
#endif
        char arg[] = {char('0' + child_fd), 0};
        char* args[] = {exe, arg, const_cast<char*>(file), nullptr};
        int rc = posix_spawn(&pid, exe, &a, &attr, args, environ);
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&a);
        close(fd);
        close(in[0]);
        close(out[1]);
#ifdef TACHYON_API
        require(!rc, "cannot start rv-store-api beside the API worker");
#else
        require(!rc, "cannot start build/rv-store");
#endif
        tx = in[1];
        rx = out[0];
        if (!defer_ready) finish();
    }
    Store(const Store&) = delete;
    ~Store() {
        close(tx);
#ifndef TACHYON_API
        close(rx);
#endif
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
#ifdef TACHYON_API
        // A quit during decode can leave one final K in flight. Keep the
        // reader open until the worker has seen EOF on its command pipe.
        close(rx);
#endif
        munmap(shm, sizeof(Shared));
    }
    void start(char op) { send_byte(tx, op); }
    void finish() { require(receive(rx) == 'K', "snapshot worker failed"); }
};

struct Tracker {
    Shared& shared;
    std::array<bool, Blocks> used{};
    bool concurrent = false;

    void mark(uint64_t gpa, uint64_t bytes) {
        for (auto i = (gpa - RamBase) / Block; i * Block < gpa - RamBase + bytes; ++i)
            used.at(i) = true;
    }
    static void protect(const Machine& vm) {
        require(!hv_vm_protect(RamBase, vm.ram_bytes(), HV_MEMORY_READ | HV_MEMORY_EXEC), "protect failed");
    }
#ifdef TACHYON_API
    Store* decoder = nullptr;
    Machine* restoring = nullptr;

    // On the vCPU thread, consume L's second acknowledgement exactly once,
    // before reusing phase[] for snapshots. Include every decoded block and
    // every previously empty block granted write access during lazy loading.
    void resume_tracking() {
        if (!restoring) return;
        decoder->finish();
        require(load(&shared.restored), "restore incomplete");
        for (unsigned i = 0; i < Blocks; ++i)
            if (load(shared.phase + i) == Complete) used[i] = true;
        protect(*restoring);
        restoring->page_fault = nullptr;
        restoring->write_fault = Tracker::fault;
        restoring = nullptr;
    }
#endif
    // Restore guest access only after the worker publishes the entire block.
    // On completion of the background decode, a single call releases the rest.
    static void page_in(uint64_t ipa, void* ctx) {
        auto& tracker = *static_cast<Tracker*>(ctx);
        auto& shm = tracker.shared;
        unsigned i = (ipa - RamBase) / Block;
        constexpr auto rwx = HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC;
        if (load(&shm.restored)) {
#ifdef TACHYON_API
            tracker.resume_tracking();
#else
            require(!hv_vm_protect(RamBase, RamSize, rwx), "release restored RAM failed");
#endif
            return;
        }
#ifdef TACHYON_API
        tracker.used[i] = true;
        const auto phase = load(shm.phase+i);
        if (phase != Empty && phase != Complete) {
#else
        if (load(shm.phase+i) != Complete) {
#endif
            publish(&shm.demand, i);
            auto deadline = std::chrono::steady_clock::now() + 5s;
            while (load(shm.phase+i) != Complete) {
                if (std::chrono::steady_clock::now() > deadline)
                    throw std::runtime_error("restore worker stalled");
            }
        }
        require(!hv_vm_protect(RamBase + i * Block, Block, rwx), "map restored block failed");
    }
    static void fault(uint64_t ipa, void* ctx) {
        auto& self = *static_cast<Tracker*>(ctx);
        unsigned i = (ipa - RamBase) / Block;
        if (self.concurrent) preserve(self.shared, i);
        self.used[i] = true;
        require(!hv_vm_protect(RamBase + i * Block, Block,
                               HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC), "unprotect failed");
    }
    void capture(Machine& vm, bool live) {
        CpuState cpu;
        vm.save(cpu);
        std::memcpy(shared.cpu, &cpu, sizeof(cpu));
        concurrent = live;
        if (live) protect(vm);
        for (unsigned i = 0; i < Blocks; ++i) shared.phase[i] = used[i] ? Pending : Empty;
    }
};

struct Reference {
    CpuState cpu;
    uint8_t ram[Memory];
};

// A single request can be in flight. A live save acknowledges the CPU-side
// handoff immediately and waits for the FTLC worker on the control thread.
class Monitor {
    const char* file;
#ifdef TACHYON_API
    const char* kernel;
    unsigned char serial_input[sizeof(SerialState::fifo)]{};
    unsigned serial_size{}, serial_accepted{};
    bool poll_devices{};
    std::string device_request, device_response;
#else
    static constexpr const char* kernel = ".assets/Image";
#endif
    Store store;
    Tracker tracker;
    std::unique_ptr<Reference> ref;
    std::binary_semaphore ready{0}, request{0}, completed{0};
    std::atomic<char> command{0};
    Machine* machine = nullptr;
    bool paused = false;
    uint32_t changed = 0;
    std::thread vcpu;

    void start(Machine& vm, const char* image, const char* args) {
        if (image) {
            Boot b = load_guest(store.shm->ram, kernel, image, args);
            tracker.mark(b.pc, b.kernel_bytes);
            tracker.mark(b.initrd, b.initrd_bytes);
            tracker.mark(b.dtb, b.dtb_bytes);
            vm.opaque = &tracker;
            vm.write_fault = Tracker::fault;
            Tracker::protect(vm);
            vm.boot(b.pc, b.dtb);
        } else {
#ifdef TACHYON_API
            tracker.decoder = &store;
            tracker.restoring = &vm;
#endif
            vm.opaque = &tracker;
            vm.page_fault = Tracker::page_in;
            require(!hv_vm_protect(RamBase, vm.ram_bytes(), 0), "protect loading RAM failed");
            CpuState cpu;
            std::memcpy(&cpu, store.shm->cpu, sizeof(cpu));
            vm.restore(cpu);
#ifdef TACHYON_API
            // The GIC's saved registers can miss an interrupt that was
            // pulsed while paused. Reassert pending UART work on the new GIC.
            if (((cpu.serial.ier & 1) && cpu.serial.count) ||
                ((cpu.serial.ier & 2) && cpu.serial.tx_pending)) {
                require(!hv_gic_set_spi(UartSpi, true) && !hv_gic_set_spi(UartSpi, false),
                        "cannot restore UART interrupt");
            }
#else
            if (command.load() == 'B') vm.send('p');
#endif
        }
    }
    void check(bool idle) {
        require(idle ? paused : ref != nullptr, "no verification image");
        Store clone(file);
        clone.start('R');
        clone.finish();
        const void* cpu = idle ? static_cast<void*>(store.shm->cpu) : static_cast<void*>(&ref->cpu);
        const auto* ram = idle ? store.shm->ram : ref->ram;
        require(!std::memcmp(cpu, clone.shm->cpu, sizeof(CpuState)), "CPU state mismatch");
        require(!std::memcmp(ram, clone.shm->ram, Memory), "RAM mismatch");
        if (idle) return;
        changed = 0;
        for (size_t i=0; i<Memory; i+=4096)
            changed += std::memcmp(ref->ram+i, store.shm->ram+i, 4096) != 0;
        ref.reset();
    }
    void run(const char* image, const char* args) try {
        ready.release();
        request.acquire();
#ifdef TACHYON_API
        const char initial = command.load();
        require(image ? initial == 'B' : (initial == 'L' || initial == 'H'),
                "expected boot with a kernel or restore without one");
        paused = initial == 'H';
#endif
        if (!image) store.start('L');
#ifndef TACHYON_API
        if (!image) store.finish();
#endif
        Machine vm(store.shm->ram);
        machine = &vm;
#ifdef TACHYON_API
        ApiDevices devices(vm, store.shm->ram);
        vm.devices = &devices;
        // The command pipe can queue L as the store process starts. Overlap
        // that startup and header validation with HVF setup. Do not touch
        // CPU state or run any guest code until both replies have arrived.
        store.finish();
        if (!image) store.finish();
        vm.serial_out = [](char ch) { send_byte(1, ch); };
        poll_devices = devices.needs_poll();
#endif
        start(vm, image, args);
#ifdef TACHYON_API
        // Read-only pmem serves loads directly from its own mapping. Its
        // flush queue is the only way it can touch guest RAM. Join the
        // decoder and account for DMA writes before walking that ring.
        const bool passive = vm.cpus() == 1 && ApiDevices::only_readonly_pmem();
        if (!image && !passive && (ApiDevices::count() || vm.cpus() > 1)) tracker.resume_tracking();
        if (ApiDevices::count()) {
            if (passive) {
                devices.before_first_dma([](void* ctx) {
                    auto& t = *static_cast<Tracker*>(ctx);
                    t.resume_tracking();
                    t.used.fill(true);
                }, &tracker);
            } else tracker.used.fill(true);
            if (!image) devices.restore();
        }
        if (!paused) vm.resume_peers();
#endif
        completed.release();
        for (;;) {
            if (paused) request.acquire();
            else if (!request.try_acquire()) {
#ifdef TACHYON_API
                if (poll_devices) {
                    std::lock_guard lock(vm.io);
                    devices.poll();
                }
#endif
                int ch = vm.run();
                require(ch != -2, "guest shut down");
                if (ch >= 0) send_byte(1, static_cast<char>(ch));
                continue;
            }
            char c = command.load();
#ifdef TACHYON_API
            if (c == 'P' || c == 'Q') vm.pause_peers();
            if (c == 'U') vm.resume_peers();
#endif
            if (c == 'Q') { completed.release(); request.acquire(); return; }
            if (c == 'P') paused = true;
            else if (c == 'U') paused = false;
#ifdef TACHYON_API
            else if (c == 'D') {
                std::lock_guard lock(vm.io);
                device_response = devices.control(device_request);
                poll_devices = devices.needs_poll();
            }
            else if (c == 'T' || c == 'A') {
                std::lock_guard lock(vm.io);
                serial_accepted = 0;
                while (serial_accepted < serial_size && vm.can_send())
                    vm.send(serial_input[serial_accepted++]);
            } else if (c == 'S') {
                require(paused, "snapshot requires a paused VM");
                tracker.resume_tracking();
                if (ApiDevices::count()) devices.save();
                tracker.capture(vm, false);
                store.start('S');
            }
#else
            else if (c == 'X' || c == 'I') check(c == 'I');
            else if (c == 'S' || c == 'C' || c == 'V') {
                require(image && (paused == (c == 'S')), "snapshot in wrong VM state");
                tracker.capture(vm, c != 'S');
                if (c == 'V') {
                    // Extra validation round only. Save a full oracle while
                    // paused, then let the guest mutate RAM during encoding.
                    ref.reset(new Reference);
                    std::memcpy(ref->ram, store.shm->ram, Memory);
                    std::memcpy(&ref->cpu, store.shm->cpu, sizeof(CpuState));
                }
                store.start(c == 'S' ? 'S' : 'C');
            } else if (c == 'p' || c == 's' || c == 'w' || c == 'f') vm.send(c);
#endif
            else throw std::runtime_error("unknown command");
            completed.release();
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "vcpu: %s\n", e.what());
        std::_Exit(1);
    }
public:
#ifdef TACHYON_API
    Monitor(const char* path, const char* kernel, const char* image, const char* args)
        : file(path), kernel(kernel), store(path, true), tracker{*store.shm},
          vcpu(&Monitor::run, this, image, args) {}
#else
    Monitor(const char* path, const char* image, const char* args)
        : file(path), store(path), tracker{*store.shm}, vcpu(&Monitor::run, this, image, args) {}
#endif
    void serve(int ack) {
        ready.acquire();
        send_byte(ack, 'K');
        const char start_op = receive(0);
#ifndef TACHYON_API
        require(start_op == 'B' || start_op == 'L', "expected boot or load");
#endif
        command.store(start_op);
        request.release();
        completed.acquire();
        send_byte(ack, 'K');
#ifdef TACHYON_API
        bool running = start_op != 'H';
#endif
        for (;;) {
#ifdef TACHYON_API
            if (running && poll_devices) {
                pollfd input{0, POLLIN, 0};
                const int n = poll(&input, 1, 5);
                if (!n) { machine->kick(); continue; }
                if (n < 0 && errno == EINTR) continue;
                require(n > 0, "device poll failed");
            }
#endif
            char c = receive(0);
            if (!c) c = 'Q';
#ifdef TACHYON_API
            if (c == 'P') running = false;
            if (c == 'U') running = true;
            if (c == 'D') device_request = read_device_request();
            if (c == 'T' || c == 'A') {
                // T carries one byte. A carries a count and up to one FIFO
                // of raw bytes, including NUL and worker command characters.
                serial_size = c == 'T' ? 1 : static_cast<unsigned char>(receive(0));
                require(serial_size && serial_size <= sizeof(serial_input), "invalid UART length");
                for (unsigned got = 0; got < serial_size;) {
                    ssize_t n = read(0, serial_input + got, serial_size - got);
                    if (n < 0 && errno == EINTR) continue;
                    require(n > 0, "missing UART data");
                    got += n;
                }
            }
#endif
            command.store(c);
            request.release();
            machine->kick();
            while (!completed.try_acquire_for(2ms)) machine->kick();
            if (c == 'Q') { request.release(); break; }
#ifdef TACHYON_API
            if (c == 'D') { send_device_response(ack, device_response); continue; }
            if (c == 'S') store.finish();
            if (c == 'A') send_byte(ack, static_cast<char>(serial_accepted));
            else send_byte(ack, c == 'T' && !serial_accepted ? 'F' : 'K');
#else
            if (c == 'S' || c == 'C' || c == 'V') store.finish();
            send_byte(ack, 'K');
            if (c == 'X') require(write(ack, &changed, sizeof(changed)) == sizeof(changed), "ack failed");
#endif
        }
        vcpu.join();
    }
    ~Monitor() {
        // On a broken pipe the vCPU could still be in the guest. Process exit
        // tears down HVF and closes the worker pipe even on this error path.
        if (vcpu.joinable()) {
            std::fprintf(stderr, "tachyonvm: control or worker connection failed\n");
            std::_Exit(1);
        }
    }
};
}

int main(int argc, char** argv) try {
#ifdef TACHYON_API
    require(argc == 3 || argc == 6,
            "usage: tachyonvm-api-worker CHECKPOINT ACK_FD [KERNEL INITRD BOOT_ARGS]");
    Monitor monitor(argv[1], argc == 6 ? argv[3] : nullptr, argc == 6 ? argv[4] : nullptr,
                    argc == 6 ? argv[5] : nullptr);
#else
    require(argc == 3 || argc == 5, "usage: tachyonvm CHECKPOINT ACK_FD [INITRD BOOT_ARGS]");
    Monitor monitor(argv[1], argc == 5 ? argv[3] : nullptr, argc == 5 ? argv[4] : nullptr);
#endif
    monitor.serve(std::atoi(argv[2]));
} catch (const std::exception& e) {
    std::fprintf(stderr, "tachyonvm: %s\n", e.what());
    return 1;
}
