// The control thread also owns the bootstrap vCPU. APs run until requested
// to park. Acknowledge a pause only after every AP has left KVM and completed
// its device exit. The signal wakes halted CPUs, immediate_exit covers a kick
// arriving immediately before entry, and the phases order userspace writes.
class Secondaries {
    Machine& vm;
    struct Worker { Machine* vm; unsigned id; uint32_t tid; std::thread thread; } workers[MaxVcpus]{};
    unsigned started = 0;
    static void wake_one(uint32_t* ptr, uint32_t phase) {
        rv::publish(ptr, phase);
        syscall(SYS_futex, ptr, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
    }
    static void run(Worker& cpu) {
        rv::publish(&cpu.tid, uint32_t(syscall(SYS_gettid)));
        auto* phase = &cpu.vm->smp.slots[cpu.id].phase;
        try {
            for (;;) {
                auto state = rv::load(phase);
                if (state == Smp::Quit) return;
                if (state == Smp::Stopping) wake_one(phase, Smp::Parked);
                else if (state == Smp::Parked)
                    syscall(SYS_futex, phase, FUTEX_WAIT_PRIVATE, Smp::Parked, nullptr, nullptr, 0);
                else require(cpu.vm->run(cpu.id) != -2, "guest shutdown on secondary vCPU");
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "vCPU %u: %s\n", cpu.id, e.what());
            _exit(1);
        }
    }
    void stop() {
        for (unsigned i = 1; i <= started; ++i) {
            auto& slot = vm.smp.slots[i];
            if (rv::claim(&slot.phase, Smp::Running, Smp::Stopping))
                __atomic_store_n(&slot.area->immediate_exit, 1, __ATOMIC_RELEASE);
        }
        for (unsigned i = 1; i <= started; ++i) {
            auto& slot = vm.smp.slots[i];
            const timespec delay{0, 2000000};
            while (rv::load(&slot.phase) == Smp::Stopping) {
                auto tid = rv::load(&workers[i].tid);
                if (tid) syscall(SYS_tgkill, getpid(), tid, SIGUSR1);
                syscall(SYS_futex, &slot.phase, FUTEX_WAIT_PRIVATE, Smp::Stopping, &delay, nullptr, 0);
            }
            slot.area->immediate_exit = 0;
        }
    }

public:
    explicit Secondaries(Machine& machine) : vm(machine) {}
    void start() {
        if (vm.smp.count == 1) return;
        struct sigaction sa{};
        sa.sa_handler = wake;
        sigemptyset(&sa.sa_mask);
        require(!sigaction(SIGUSR1, &sa, nullptr), "install vCPU kick handler");
        sigset_t block, before;
        sigemptyset(&block);
        sigaddset(&block, SIGUSR1);
        require(!pthread_sigmask(SIG_UNBLOCK, &block, nullptr), "unblock vCPU kick");
        sigemptyset(&block);
        for (int sig : {SIGIO, SIGALRM, SIGCHLD}) sigaddset(&block, sig);
        require(!pthread_sigmask(SIG_BLOCK, &block, &before), "block control signals");
        for (unsigned i = 1; i < vm.smp.count; ++i) {
            auto& w = workers[i];
            w.vm = &vm;
            w.id = i;
            w.thread = std::thread([&w] { run(w); });
            ++started;
        }
        require(!pthread_sigmask(SIG_SETMASK, &before, nullptr), "unblock control signals");
    }
    void pause() {
        stop();
        vm.smp.finish_io();
    }
    void resume() {
        for (unsigned i = 1; i <= started; ++i) wake_one(&vm.smp.slots[i].phase, Smp::Running);
    }
    ~Secondaries() {
        stop();
        for (unsigned i = 1; i <= started; ++i) {
            wake_one(&vm.smp.slots[i].phase, Smp::Quit);
            workers[i].thread.join();
        }
    }
};
