#pragma once
#include "virtio.hpp"
#include <memory>
#include <string>

namespace tachyon::virtio {

struct NetBucket {
    uint64_t size = 0, refill_time = 0, one_time_burst = 0; // refill_time in milliseconds
};
struct NetRate { NetBucket bandwidth, ops; };

// The caller serializes configuration, polling and register operations on
// the vCPU thread. TAP frames carry no virtio header or checksum offloads.
class NetworkDevice final : public Device {
public:
    NetworkDevice(Memory, const std::string& host_dev_name, const std::string& guest_mac = "",
                  unsigned mtu = 0);
    ~NetworkDevice() override;
    // Replace a complete direction, leaving the other unchanged if null.
    void patch(const NetRate* rx, const NetRate* tx);
    // Empty IPv4 disables interception. Supply the whole updated MMDS tree.
    void mmds(const std::string& ipv4, bool v2, bool imds_compat, const std::string& json);
    static void publish(NetworkDevice* const* interfaces, unsigned count, const std::string& json);
    void poll() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    uint32_t config_read(unsigned, unsigned) const override;
    int process(unsigned, Chain&) override;
    void device_state(DeviceState&) override;
    void reset() override;
    friend struct NetworkTest; // Exercise the same datapath with a datagram pair.
    NetworkDevice(Memory, int owned_fd, const std::string&, unsigned);
};

} // namespace tachyon::virtio
