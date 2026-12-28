#pragma once
// Shared by the API worker's ARM and x86 backends. The benchmark monitor
// retains its original single-vCPU layout and execution path.
#include "uapi.hpp"
#include <cerrno>
#include <cstdlib>
#include <cstdint>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <stdexcept>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace tachyon {
inline constexpr unsigned MaxVcpus = 8;
inline unsigned vcpu_count() {
    const char* value = std::getenv("TACHYON_VCPUS");
    if (!value) return 1;
    if (*value < '1' || *value > '0' + int(MaxVcpus) || value[1])
        throw std::runtime_error("expected 1 to 8 vCPUs");
    return unsigned(value[0] - '0');
}

template<class Core> struct SmpState {
    uint32_t count, memory_mib;
    Core cores[MaxVcpus];
};

struct Smp {
    enum : uint32_t { Parked, Running, Stopping, Quit };
    struct Slot {
        int fd = -1;
        kvm_run* area = nullptr;
        bool pending = false;
        uint32_t phase = Parked;
        bool running() const { return __atomic_load_n(&phase, __ATOMIC_ACQUIRE) == Running; }
    };
    const unsigned count = vcpu_count();
    Slot slots[MaxVcpus];
    uint32_t bus = 0;

    void create(int vm, int cpu, kvm_run* first, unsigned bytes) {
        slots[0].fd = cpu;
        slots[0].area = first;
        for (unsigned i = 1; i < count; ++i) {
            auto& slot = slots[i];
            slot.fd = ioctl(vm, KVM_CREATE_VCPU, i);
            if (slot.fd < 0) throw std::runtime_error("create secondary KVM vCPU");
            slot.area = static_cast<kvm_run*>(mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                                                   MAP_SHARED, slot.fd, 0));
            if (slot.area == MAP_FAILED) throw std::runtime_error("map secondary KVM vCPU");
        }
    }
    void release(unsigned bytes) {
        for (unsigned i = 1; i < count; ++i) {
            auto& slot = slots[i];
            if (slot.area && slot.area != MAP_FAILED) munmap(slot.area, bytes);
            if (slot.fd >= 0) close(slot.fd);
        }
    }
    // KVM retires a PIO/MMIO instruction only on the following KVM_RUN.
    // Called after every thread has parked and before capturing any state.
    void finish_io() {
        for (unsigned i = 0; i < count; ++i) {
            auto& slot = slots[i];
            if (!slot.pending) continue;
            slot.area->immediate_exit = 1;
            int rc = ioctl(slot.fd, KVM_RUN, 0);
            int error = errno;
            slot.area->immediate_exit = 0;
            if (rc != -1 || error != EINTR) throw std::runtime_error("finish pending vCPU I/O");
            slot.pending = false;
        }
    }
};

// Never hold this lock while executing guest code. It protects the shared
// UART and emulated devices across all vCPU exits and API control operations.
struct BusLock {
    Smp& smp;
    explicit BusLock(Smp& s) : smp(s) {
        if (s.count == 1) return;
        uint32_t expected = 0;
        while (!__atomic_compare_exchange_n(&s.bus, &expected, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            syscall(SYS_futex, &s.bus, FUTEX_WAIT_PRIVATE, 1, nullptr, nullptr, 0);
            expected = 0;
        }
    }
    ~BusLock() {
        if (smp.count == 1) return;
        __atomic_store_n(&smp.bus, 0, __ATOMIC_RELEASE);
        syscall(SYS_futex, &smp.bus, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
    }
};
} // namespace tachyon
