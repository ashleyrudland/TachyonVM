#pragma once
#include <cstdint>
#include <cstring>

// Only fixed-size data crosses the Clang/FTLC process boundary.
namespace rv {
constexpr unsigned MiB = 1024 * 1024, Memory = 512 * MiB;
constexpr unsigned Page = 16384, Block = 128 * 1024, Blocks = Memory / Block;
#ifdef TACHYON_API
constexpr unsigned StateLimit = 32 * 1024;
#else
constexpr unsigned StateLimit = 16 * 1024;
#endif
enum Phase : uint32_t { Empty, Pending, Encoding, Copying, Shadowed, Complete };

struct Shared {
    alignas(16384) uint8_t ram[Memory];
    uint8_t shadow[Memory];
    uint32_t phase[Blocks];
    uint32_t cpu_bytes, demand, restored;
    alignas(16) uint8_t cpu[StateLimit];
};
static_assert(sizeof(Shared) == 2ull * Memory + 2 * Page + StateLimit);
static_assert(__atomic_always_lock_free(sizeof(uint32_t), nullptr));

inline uint32_t load(const uint32_t* p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
inline void publish(uint32_t* p, uint32_t v) {
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}
inline bool claim(uint32_t* p, uint32_t from, uint32_t to) {
    return __atomic_compare_exchange_n(p, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

// Called on the vCPU thread before lifting write protection. An encoder
// holds a block only while it is reading RAM, never over file I/O.
inline bool preserve(Shared& shm, unsigned i) {
    auto* phase = shm.phase + i;
    if (claim(phase, Pending, Copying)) {
        std::memcpy(shm.shadow + i * Block, shm.ram + i * Block, Block);
        publish(phase, Shadowed);
        return true;
    }
    while (load(phase) == Encoding) {}
    return false;
}
}
