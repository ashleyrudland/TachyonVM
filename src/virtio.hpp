#pragma once
#include <cstdint>
#include <cstdio>
#include <string>

namespace tachyon::virtio {

// Device calls are serialized by the VM bus. Other guest CPUs may run.
// All RAM banks must remain mapped for the duration of each device call.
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

// A versioned, little-endian stream of explicit fields. Host pointers, file
// descriptors, C++ layouts and absolute clock readings never enter an image.
// Restore is into a fresh, parked board. Reject the whole board on any error.
class DeviceState {
public:
    DeviceState(int fd, bool loading);
    ~DeviceState();
    DeviceState(const DeviceState&) = delete;
    DeviceState& operator=(const DeviceState&) = delete;
    bool loading() const { return loading_; }
    void bytes(void* data, unsigned size);
    void value(uint16_t& n) { bytes(&n, 2); }
    void value(uint32_t& n) { bytes(&n, 4); }
    void value(uint64_t& n) { bytes(&n, 8); }
    void value(bool& flag);
    void text(std::string& s, unsigned limit);
    void match(uint64_t expected);
    void match(const std::string& expected);
    void balance(uint64_t limit, uint64_t ms, uint64_t burst, uint64_t& updated, double& credit);
    void finish();
    static void require(bool valid);
private:
    int fd_;
    bool loading_;
    FILE* file_ = nullptr;
    uint64_t checksum_ = 0xcbf29ce484222325ull;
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
    // Queue restoration checks address ranges without reading RAM. Let a
    // single-vCPU pager finish before the first real descriptor walk.
    void before_first_dma(void (*fn)(void*), void* context) {
        dma_barrier_ = fn;
        dma_context_ = context;
    }
    // A transport reset may publish a used-ring entry. Call before copying
    // the rest of the VM (RAM and interrupt controllers).
    void snapshot(DeviceState& state);

protected:
    Memory memory_;
    uint64_t negotiated_ = 0;
    void changed();
    void drain(unsigned queue);
    bool charge(unsigned bytes);
    virtual void reset() {}
    virtual void before_save() {}
    virtual void device_state(DeviceState&) {}
    virtual bool accept_features(uint64_t) const { return true; }
    // Device-specific config offsets start at zero (MMIO address 0x100).
    virtual uint32_t config_read(unsigned, unsigned) const { return 0; }
    virtual void config_write(unsigned, uint32_t, unsigned) {}
    // Return the number of bytes written, or -1 to defer this chain until
    // another drain(). Never retain a reference into a chain across calls.
    virtual int process(unsigned queue, Chain& chain) = 0;

private:
    void (*dma_barrier_)(void*) = nullptr;
    void* dma_context_ = nullptr;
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
    void device_state(DeviceState&) override;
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
