#pragma once
#include <cstdint>

namespace tachyon::virtio {

// Access is serialized on the vCPU thread. The normal RAM range and any
// additional banks must remain mapped for the duration of each device call.
struct Memory {
    uint8_t* ram;
    uint64_t base, size;
    void* opaque = nullptr;
    uint8_t* (*extra)(void*, uint64_t addr, uint64_t len) = nullptr;
    uint8_t* map(uint64_t addr, uint64_t len) const;
};

struct Segment {
    uint8_t* data;
    uint32_t len;
    bool writable;
    uint64_t addr;
};

struct Chain {
    unsigned count;
    Segment segments[256];
    uint32_t readable, writable;
    // Offsets are relative to the start of the readable or writable area.
    bool read(uint32_t offset, void* dst, uint32_t len) const;
    bool write(uint32_t offset, const void* src, uint32_t len) const;
};

// Modern virtio-mmio, split rings, direct descriptors. The bus samples irq()
// after register accesses, control changes and polling, and drives a level IRQ.
class Device {
public:
    Device(Memory mem, uint32_t id, unsigned queues, uint64_t features = 0,
           unsigned queue_size = 256);
    virtual ~Device() = default;
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
    uint32_t read(unsigned offset, unsigned len = 4);
    void write(unsigned offset, uint32_t value, unsigned len = 4);
    bool irq() const { return interrupts_ != 0; }
    bool active() const;
    virtual void poll();
    virtual bool replace(const char*) { return false; }
    // Sync block and RNG queues use bandwidth and operation buckets. A
    // zero-sized bucket is unlimited. The bus polls deferred requests.
    void set_rate(uint64_t bytes, uint64_t bytes_ms, uint64_t bytes_burst,
                  uint64_t ops, uint64_t ops_ms, uint64_t ops_burst);
    bool rate_limited() const;

protected:
    Memory memory_;
    uint64_t negotiated_ = 0;
    void changed();
    void drain(unsigned queue);
    bool charge(unsigned bytes);
    virtual void reset() {}
    virtual bool accept_features(uint64_t) const { return true; }
    // Device-specific config offsets start at zero (MMIO address 0x100).
    virtual uint32_t config_read(unsigned, unsigned) const { return 0; }
    virtual void config_write(unsigned, uint32_t, unsigned) {}
    // Return the number of bytes written, or -1 to defer this chain until
    // another drain(). Never retain a reference into a chain across calls.
    virtual int process(unsigned queue, Chain& chain) = 0;

private:
    struct Bucket {
        double capacity = 0, per_ns = 0, credit = 0;
        uint64_t updated = 0, limit = 0, refill = 0, initial = 0;
        void set(uint64_t size, uint64_t ms, uint64_t burst, uint64_t now);
        bool take(unsigned amount, uint64_t now);
    };
    Bucket bandwidth_, operations_;
    bool throttled_ = false;
    struct Queue {
        uint64_t table, avail, used;
        uint32_t size;
        uint16_t last;
        bool ready, pending;
    };
    Queue queues_[8]{};
    uint32_t id_, count_, max_size_;
    uint64_t features_;
    uint32_t select_ = 0, device_word_ = 0, driver_word_ = 0;
    uint32_t status_ = 0, interrupts_ = 0, generation_ = 0;
    bool describe(const Queue& q, const uint8_t* table, uint16_t head, Chain& chain);
    void fail();
};

class Block final : public Device {
public:
    Block(Memory mem, const char* path, bool read_only = false, bool writeback = false);
    ~Block() override;
    bool valid() const { return fd_ >= 0; }
    bool replace(const char* path) override;

private:
    int fd_ = -1;
    bool read_only_, writeback_;
    uint64_t sectors_ = 0;
    char serial_[20]{};
    uint32_t config_read(unsigned offset, unsigned len) const override;
    int process(unsigned queue, Chain& chain) override;
};

class Entropy final : public Device {
public:
    explicit Entropy(Memory mem);
    ~Entropy() override;
    bool valid() const { return fd_ >= 0; }

private:
    int fd_;
    int process(unsigned queue, Chain& chain) override;
};

} // namespace tachyon::virtio
