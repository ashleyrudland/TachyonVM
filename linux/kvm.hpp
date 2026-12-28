#pragma once
#if defined(__aarch64__)
#include "arm.hpp"
#elif defined(__x86_64__)
#include <cstdint>
#include "uapi.hpp"
#include <pthread.h>
#ifdef TACHYON_API
#include "smp.hpp"
#include "keyboard.hpp"
#endif

namespace tachyon {
inline constexpr uint64_t RamBase = 0, RamSize = 512ull << 20;
struct Boot {
    uint64_t pc, params, kernel_end, initrd, initrd_bytes;
};
Boot load_guest(void* ram, const char* kernel, const char* initrd, const char* args);

struct SerialState {
    uint16_t divisor;
    uint8_t ier, lcr, mcr, scratch, tx_pending, fifo[16], head, count;
};
struct CpuId {
    uint32_t nent, pad;
    kvm_cpuid_entry2 entries[256];
};
struct Registers {
    uint32_t nmsrs, pad;
    kvm_msr_entry entries[256];
};
// Same-host image. Kernel structures are copied only into a fresh KVM VM.
#ifdef TACHYON_API
struct CoreState {
#else
struct CpuState {
#endif
    uint32_t format, xsave_bytes, tsc_khz, has_deadline;
    uint64_t tsc, deadline;
    kvm_clock_data clock;
    kvm_regs regs;
    kvm_sregs sregs;
    kvm_mp_state mp;
    kvm_xcrs xcrs;
    kvm_debugregs debug;
    kvm_lapic_state lapic;
    kvm_vcpu_events events;
    kvm_irqchip chips[KVM_NR_IRQCHIPS];
    kvm_pit_state2 pit;
    CpuId cpuid;
    Registers msrs;
    SerialState serial;
    uint8_t xsave[32768];
#ifdef TACHYON_API
    Keyboard keyboard;
#endif
};
#ifdef TACHYON_API
using CpuState = SmpState<CoreState>;
#else
using CoreState = CpuState;
#endif
static_assert(sizeof(CoreState) <= 64 * 1024);

class Machine {
public:
    // Reserve a blank KVM instance. API standby can also create an empty
    // board and one vCPU. RAM and guest state wait for the request.
    Machine();
#ifdef TACHYON_API
    void prepare_platform();
#endif
    void attach(void* ram, bool log_dirty = false);
    explicit Machine(void* ram, bool log_dirty = false);
    ~Machine();
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;
    void boot(uint64_t pc, uint64_t params);
    void save(CpuState&);
    void restore(const CpuState&);
#ifdef TACHYON_API
    Smp smp;
    int run(unsigned index = 0);
#else
    int run(); // UART byte, -1 on kick, -2 on shutdown or reset
#endif
    void kick();
    void send(unsigned char);
#ifdef TACHYON_API
    class ApiDevices* devices = nullptr;
    Keyboard keyboard;
    void keyboard_irq();
    bool can_send() const { return uart_.count < sizeof(uart_.fifo); }
#endif
    int vm_fd() const { return vm_; }
    void set_memory(void* ram, bool log_dirty = false);
    bool manual_logging() const { return manual_; }
    void clear_pages(uint64_t* bitmap, unsigned start, unsigned pages);
    void dirty_pages(uint64_t* bitmap); // (RamSize / 4096) bits
    // A host address requests a specific page. Zero asks for forward
    // progress when KVM cannot identify the missing page.
    bool (*fault)(void* opaque, uint64_t host_addr) = nullptr;
    void* opaque = nullptr;

private:
    int kvm_ = -1, vm_ = -1, cpu_ = -1;
    kvm_run* run_ = nullptr;
    uint32_t run_bytes_ = 0, xsave_bytes_ = 0;
    pthread_t owner_;
    bool deadline_ = false, io_pending_ = false;
    bool manual_ = false;
    bool fault_info_ = false;
    uint64_t previous_fault_ = UINT64_MAX;
    uint32_t retries_ = 0;
    void* memory_ = nullptr;
    Registers marks_{};
    SerialState uart_{};
    void release();
#ifdef TACHYON_API
    void save_core(CoreState&, int cpu, unsigned index);
    void restore_core(const CoreState&, int cpu, unsigned index);
    void prepare_cpuid(int cpu, unsigned index, unsigned count);
#else
    void prepare_cpuid();
#endif
    void pulse();
    int write_uart(unsigned offset, uint8_t value);
    uint8_t read_uart(unsigned offset);
};
} // namespace tachyon
#else
#error "Supported Linux KVM hosts are x86-64 and arm64"
#endif
