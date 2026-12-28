#pragma once

#include <cstdint>

#ifdef TACHYON_API
#include "power.hpp"
#include <memory>
#include <mutex>
#endif

namespace tachyon {

inline constexpr uint64_t RamBase = 0x80000000, GicDist = 0x3fff0000;
#ifdef TACHYON_STARTUP
// The upstream bare-metal timing image addresses this UART directly.
inline constexpr uint64_t RamSize = 128ull << 20, UartBase = 0x40002000;
#else
inline constexpr uint64_t RamSize = 512ull << 20, UartBase = 0x40000000;
#endif
// HVF reserves 256 GICv3 redistributor frames even for a single CPU.
inline constexpr uint64_t GicRedist = GicDist - 256 * 0x20000;
inline constexpr unsigned UartSpi = 32;
#ifdef TACHYON_IO
inline constexpr uint64_t DeviceBase = 0x40004000;
inline constexpr unsigned DeviceSpi = 36;
#endif

struct SerialState {
    uint16_t divisor;
    uint8_t ier, lcr, mcr, scratch, tx_pending;
    uint8_t fifo[16], head, count;
};

// Host-specific CPU and device state. The API board has one redistributor,
// CPU interface and register bank per core, with a single shared distributor.
#ifdef TACHYON_API
struct CoreState {
    uint64_t offset, reg[35], sys[102], icc[9];
    alignas(16) uint8_t simd[32][16];
    uint64_t redistributor[14];
    uint64_t entry, context;
    uint32_t phase;
};
struct CpuState : CoreState {
    uint64_t ticks;
    SerialState serial;
    uint64_t distributor[1422];
    PowerButton power;
    unsigned count, memory_mib;
    CoreState peers[7];
};
static_assert(sizeof(CpuState) <= 32 * 1024);
#else
struct CpuState {
    uint64_t ticks, offset;
    uint64_t reg[35], sys[102], icc[9];
    alignas(16) uint8_t simd[32][16];
    SerialState serial;
    uint64_t distributor[1422], redistributor[14];
};
static_assert(sizeof(CpuState) <= 16 * 1024);
#endif

class Machine {
public:
    // The caller owns page-aligned RAM and keeps it valid for this lifetime.
    explicit Machine(void* ram);
    ~Machine();
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;
    void boot(uint64_t pc, uint64_t dtb);
    void save(CpuState&);
    void restore(const CpuState&);
    int run();     // One serial byte, -1 on kick, -2 on shutdown.
    void kick();   // Only this method can be called from another thread.
    void send(unsigned char ch);
    uint64_t ram_bytes() const { return ram_bytes_; }
#ifdef TACHYON_API
    PowerButton power;
    class ApiDevices* devices = nullptr;
    // Guest entries run concurrently. UART, traps, host controls and all
    // device access share this lock, which is never held across guest entry.
    std::mutex io;
    void pause_peers();
    void resume_peers();
    void (*serial_out)(char) = nullptr;
    unsigned cpus() const;
    bool can_send() const { return uart_.count < sizeof(uart_.fifo); }
#endif

    // For write-protected guest RAM, unprotect the page before returning.
    void (*page_fault)(uint64_t ipa, void* opaque) = nullptr;
    void (*write_fault)(uint64_t ipa, void* opaque) = nullptr;
#ifdef TACHYON_IO
    void (*device_store)(unsigned offset, uint32_t value, void* opaque) = nullptr;
#endif
    void* opaque = nullptr;

private:
#ifdef TACHYON_API
    const uint64_t ram_bytes_;
    struct Team;
    std::unique_ptr<Team> team_;
    int run_core(unsigned index);
#else
    static constexpr uint64_t ram_bytes_ = RamSize;
#endif
    uint64_t id_{};
    void* exit_{};
    SerialState uart_{};
    int write_uart(unsigned offset, uint8_t value);
    uint8_t read_uart(unsigned offset);
};

} // namespace tachyon
