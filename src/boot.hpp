#pragma once

#include <cstdint>

namespace tachyon {
#if defined(TACHYON_API) && !defined(__x86_64__)
unsigned arm_vcpu_count();
#endif
struct Boot {
#if defined(__linux__) && defined(__aarch64__)
    uint64_t pc, params; // Linux KVM names the boot parameter address uniformly.
#else
    uint64_t pc, dtb;
#endif
    uint64_t kernel_bytes, initrd, initrd_bytes, dtb_bytes;
};

// Load a little-endian ARM64 Linux Image into fresh, zero-filled guest RAM.
// All addresses in the return value are guest physical addresses.
Boot load_guest(void* ram, const char* kernel, const char* initrd, const char* args);
}
