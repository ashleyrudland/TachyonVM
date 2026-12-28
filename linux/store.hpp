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
struct Loader {
    std::thread job;
    bool demand = false;
    // Only a KVM monitor can handle absent pages. Ordinary callers and
    // verification tools always receive a complete mapping synchronously.
    bool kvm = false;
    uint32_t blocked = 0;
    void allow_publication();
    uint8_t* base = nullptr;
    uint32_t phase[RamSize / (2 << 20)]{};
    uint32_t priority = 256, published = 0, seen = 0;
    static bool available();
    static bool fault(void* opaque, uint64_t address);
    unsigned vcpu = 1024;
    uint32_t cancel = 0;
    void finish();
    ~Loader() { finish(); }
};
void load_image(const char* path, CpuState& cpu, Ram& fresh, Loader* async = nullptr);
}
