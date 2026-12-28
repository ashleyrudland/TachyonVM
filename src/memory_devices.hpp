#pragma once

#include "virtio.hpp"
#include <cstdint>
#include <vector>

namespace tachyon::virtio {

struct BalloonConfig {
    uint32_t amount_mib = 0;
    uint16_t stats_polling_interval_s = 0;
    bool deflate_on_oom = false;
    bool free_page_hinting = false;
    bool free_page_reporting = false;
};

struct BalloonStats {
    uint32_t target_pages = 0, actual_pages = 0;
    uint32_t host_cmd = 0, guest_cmd = UINT32_MAX;
    uint32_t valid = 0;  // Bit n indicates that Linux supplied statistic n.
    uint64_t values[16]{};
};

// A custom reclaim function can coordinate with a snapshot or remapped RAM.
// It receives checked guest physical ranges. By default only complete host
// pages are discarded from anonymous guest RAM.
using Reclaim = void (*)(void* context, uint64_t gpa, uint64_t bytes);

class Balloon final : public Device {
public:
    Balloon(Memory ram, BalloonConfig config);
    bool resize(uint32_t amount_mib);
    bool set_interval(uint16_t seconds);
    bool start_hinting(bool acknowledge);
    bool stop_hinting();
    BalloonStats statistics() const { return stats_; }
    BalloonConfig config() const { return config_; }
    void poll() override;
    Reclaim reclaim = nullptr;
    void* reclaim_context = nullptr;

private:
    BalloonConfig config_;
    BalloonStats stats_{};
    uint64_t due_ns_ = 0;
    uint32_t last_run_ = 1;
    bool release_stats_ = false, acknowledge_ = false;
    void request_stats();
    void discard(uint64_t addr, uint64_t bytes);
    void inflate(const Chain& chain);
    int collect(const Chain& chain);
    void device_state(DeviceState&) override;
    void reset() override;
    uint32_t config_read(unsigned offset, unsigned len) const override;
    void config_write(unsigned offset, uint32_t value, unsigned len) override;
    int process(unsigned queue, Chain& chain) override;
};

struct HotplugConfig {
    uint32_t total_size_mib = 0, block_size_mib = 2, slot_size_mib = 128;
};

struct HotplugStatus {
    uint32_t block_size_mib, total_size_mib, slot_size_mib;
    uint32_t plugged_size_mib, requested_size_mib;
};

// The backend owns and registers the external guest-physical range. It must
// remain mapped for the lifetime of this device.
class Hotplug final : public Device {
public:
    Hotplug(Memory ram, HotplugConfig config, Memory region);
    bool resize(uint32_t requested_size_mib);
    HotplugStatus status() const { return status_; }
    Reclaim reclaim = nullptr;
    void* reclaim_context = nullptr;

private:
    Memory region_;
    HotplugStatus status_;
    uint64_t usable_ = 0;
    std::vector<uint8_t> blocks_;
    void device_state(DeviceState&) override;
    void discard(uint64_t addr, uint64_t bytes);
    bool accept_features(uint64_t accepted) const override;
    uint32_t config_read(unsigned offset, unsigned len) const override;
    int process(unsigned queue, Chain& chain) override;
};

} // namespace tachyon::virtio
