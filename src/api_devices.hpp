#pragma once
#include <cstdint>
#include <memory>
#include <string>

namespace tachyon {
class Machine;

// The monitor and vCPU thread communicate over a private, length-framed pipe.
// This control channel is deliberately separate from the guest UART.
std::string read_device_request();
void send_device_response(int fd, const std::string& result);

class ApiDevices {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    ApiDevices(Machine&, void* ram);
    ~ApiDevices();
    static constexpr unsigned Max = 16, Stride = 0x4000;
    static constexpr uint64_t Base = 0x40004000;
    static unsigned irq(unsigned slot);
    static unsigned count();
    static bool only_readonly_pmem();
    void before_first_dma(void (*fn)(void*), void* context);
    static uint64_t memory_size();
    static std::string boot_args(const char* args);
    bool access(uint64_t address, void* data, unsigned len, bool write);
    std::string control(const std::string& request);
    bool needs_poll() const;
    void poll();
    // Park every vCPU and finish any RAM decode before saving. On restore
    // only read-only pmem with a DMA barrier can overlap RAM decoding.
    // The API owns the private, inherited TACHYON_DEVICE_STATE_FD file.
    void save();
    void restore();
#ifndef __x86_64__
    void sync_power();
#endif
};
} // namespace tachyon
