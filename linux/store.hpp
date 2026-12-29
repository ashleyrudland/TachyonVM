#pragma once
#include "kvm.hpp"
#include <thread>
#include <memory>
#include "../src/codec.hpp"

namespace tachyon {
// Aligned anonymous mappings allow KVM to use huge pages for guest RAM.
struct Ram {
    uint8_t* data;
    // Only worker-owned mirrors carry explicit occupancy information.
    std::unique_ptr<rv::Entry[]> layout;
    void invalidate(size_t offset) {
        populated[offset / rv::Block] = true;
        layout[offset / rv::Block].bytes = UINT32_MAX;
    }
    bool populated[rv::Blocks]{};
    Ram();
    ~Ram();
    Ram(const Ram&) = delete;
    Ram& operator=(const Ram&) = delete;
};
void seed_mirror(const Ram& source, Ram& mirror);
class BundleWriter {
    struct Team;
    std::unique_ptr<Team> team;
public:
    BundleWriter();
    ~BundleWriter();
    void save(const char* path, const CpuState& cpu, const Ram& ram);
};
void save_bundle(const char* path, const CpuState& cpu, const Ram& ram);
void save_image(const char* path, const CpuState& cpu, const Ram& ram, bool live);
#ifdef TACHYON_API
// An unprivileged, non-dumpable worker cannot reopen its own pagemap.
// Retain a read-only handle if the inherited filesystem policy allows it.
void retain_occupancy_reader();
// Hold an open reference across the controller's atomic rename. The initial
// copy is deliberately not a valid checkpoint until a paused completion.
class PreparedImage {
    int fd = -1;
public:
    PreparedImage() = default;
    PreparedImage(const PreparedImage&) = delete;
    PreparedImage& operator=(const PreparedImage&) = delete;
    ~PreparedImage();
    void prepare(const char* path, const Ram& ram, bool logged = false);
    void validate(const char* path) const;
    unsigned complete(const char* path, const CpuState& cpu, const Ram& ram);
#ifdef __x86_64__
    // KVM logs writes in 4 KiB units. Only the device-free fast path can
    // rely solely on those bits. The generic path also covers host DMA.
    static constexpr unsigned Words = RamSize / 4096 / 64;
    void begin_log() { sealed = false; }
    void patch(const Ram& ram, const uint64_t* map, unsigned first, unsigned count);
    void seal_copy();
    unsigned finish_logged(const char* path, const CpuState& cpu,
                           const Ram& ram, const uint64_t* map);
private:
    bool present[rv::Blocks]{};
    bool sealed = false;
    int64_t seconds = 0, nanos = 0;
#endif
};
#endif
struct Loader {
    std::thread job;
    bool demand = false;
    // Only a KVM monitor can handle absent pages. Ordinary callers and
    // verification tools always receive a complete mapping synchronously.
    bool kvm = false;
    // Read-only pmem guests can grow into sparse RAM immediately after resume.
    bool prefer_large_pages = false;
    uint32_t blocked = 0;
    void allow_publication();
    uint8_t* base = nullptr;
    uint32_t phase[RamSize / (2 << 20)]{};
    uint32_t priority = 256, published = 0, seen = 0;
    static bool available();
    static bool fault(void* opaque, uint64_t address);
    unsigned vcpu = 1024;
    enum : uint32_t { StopPrefetch = 1, DiscardRam = 2 };
    uint32_t cancel = 0;
    void finish() { join(StopPrefetch); }
    // Only after the last RAM consumer has stopped, on VM destruction.
    void discard() { join(DiscardRam); }
    ~Loader() { finish(); }
private:
    void join(uint32_t action);
};
void load_image(const char* path, CpuState& cpu, Ram& fresh, Loader* async = nullptr);
}
