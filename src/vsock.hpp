#pragma once

#include "virtio.hpp"
#include <memory>
#include <string>

namespace tachyon::virtio {

class Vsock final : public Device {
public:
    Vsock(Memory ram, uint32_t cid, const std::string& path);
    ~Vsock() override;
    bool valid() const;
    void poll() override;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool reset_pending_ = false, reset_sent_ = false;
    void before_save() override;
    void device_state(DeviceState&) override;
    void reset() override;
    uint32_t config_read(unsigned offset, unsigned len) const override;
    int process(unsigned queue, Chain& chain) override;
};

} // namespace tachyon::virtio
