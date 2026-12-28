#pragma once
#include <cstdint>

namespace tachyon {

// A synchronous virtio-mmio v2 block device. All calls run on the vCPU thread.
// The backing image is private to the VM. Writes never change the input file.
class BlockDevice {
public:
    BlockDevice(void* ram, const char* image);
    ~BlockDevice();
    BlockDevice(const BlockDevice&) = delete;
    BlockDevice& operator=(const BlockDevice&) = delete;
    void store(unsigned offset, uint32_t value);

private:
    static constexpr uint32_t slots = 512;
    static constexpr uint64_t capacity = 128ull << 20;
    uint8_t* ram_;
    uint8_t* disk_;
    uint32_t* page_;
    struct Queue {
        uint64_t table, avail, used;
        uint32_t size;
        uint16_t last;
        bool ready;
    } q_{};
    uint32_t selected_ = 0, feature_word_ = 0;
    uint64_t accepted_ = 0;
    uint8_t* guest(uint64_t address, uint64_t length);
    void show(unsigned offset, uint32_t value);
    void reset();
    void drain();
    uint32_t request(const uint8_t* table, uint16_t head);
};

} // namespace tachyon
