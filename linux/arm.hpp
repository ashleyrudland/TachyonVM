#pragma once

#include "../src/boot.hpp"
#include "uapi.hpp"

#ifdef TACHYON_API
#include "smp.hpp"
#include "../src/power.hpp"
#endif

namespace tachyon {
// The same board description as the Apple Hypervisor backend.
inline constexpr uint64_t RamBase = 0x80000000, RamSize = 512ull << 20;
inline constexpr uint64_t UartBase = 0x40000000, GicDist = 0x3fff0000;
inline constexpr uint64_t GicRedist = GicDist - 256 * 0x20000;
inline constexpr unsigned UartSpi = 32;

struct SerialState {
    uint16_t divisor;
    uint8_t ier, lcr, mcr, scratch, tx_pending, fifo[16], head, count;
};

// KVM_GET_REG_LIST varies by host. Keep the register IDs along with their
// values, and require exactly the same list on the destination vCPU.
#ifdef TACHYON_API
struct CoreState {
#else
struct CpuState {
#endif
    uint32_t format, words;
    kvm_mp_state mp;
    kvm_vcpu_events events;
    SerialState serial;
    uint32_t distributor[235], redistributor[16];
    uint64_t icc[15];
    uint64_t registers[7936];
#ifdef TACHYON_API
    PowerButton power;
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
    explicit Machine(void* ram);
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
    int run(); // UART byte, -1 on signal, -2 on shutdown or reset.
#endif
    void send(unsigned char);
#ifdef TACHYON_API
    PowerButton power;
    class ApiDevices* devices = nullptr;
    bool can_send() const { return uart_.count < sizeof(uart_.fifo); }
#endif
    int vm_fd() const { return vm_; }

private:
    int kvm_ = -1, vm_ = -1, cpu_ = -1, gic_ = -1;
    kvm_run* run_ = nullptr;
    uint32_t run_bytes_ = 0;
    bool io_pending_ = false;
    SerialState uart_{};
    void release();
#ifdef TACHYON_API
    void save_core(CoreState&, int cpu, unsigned index);
    void restore_core(const CoreState&, int cpu, unsigned index);
#endif
    void pulse();
    int write_uart(unsigned offset, uint8_t value);
    uint8_t read_uart(unsigned offset);
};
} // namespace tachyon
