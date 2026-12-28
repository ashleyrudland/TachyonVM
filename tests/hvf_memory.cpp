// Check the actual HVF map without running guest code. A second mapping
// can start at the configured limit, but cannot overlap the last RAM page.
#include "hvf.hpp"
#include <Hypervisor/Hypervisor.h>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <unistd.h>

using namespace tachyon;

int main() try {
    const auto page = size_t(getpagesize());
    auto* bytes = static_cast<unsigned char*>(mmap(nullptr, RamSize + page, PROT_READ | PROT_WRITE,
                                                  MAP_PRIVATE | MAP_ANON, -1, 0));
    if (bytes == MAP_FAILED || setenv("TACHYON_VCPUS", "1", 1))
        throw std::runtime_error("Test setup failed");
    for (unsigned mib : {64u, 129u, 512u}) {
        if (setenv("TACHYON_RAM_MIB", std::to_string(mib).c_str(), 1))
            throw std::runtime_error("RAM configuration failed");
        Machine vm(bytes);
        const uint64_t end = RamBase + (uint64_t(mib) << 20);
        auto* extra = bytes + RamSize;
        if (hv_vm_map(extra, end - page, page, HV_MEMORY_READ) == HV_SUCCESS)
            throw std::runtime_error("Last guest page was missing");
        if (hv_vm_map(extra, end, page, HV_MEMORY_READ) != HV_SUCCESS)
            throw std::runtime_error("RAM mapping exceeds the requested size");
        if (hv_vm_unmap(end, page) != HV_SUCCESS)
            throw std::runtime_error("Failed to remove adjacent test mapping");
        std::printf("Verified HVF RAM boundary at %u MiB\n", mib);
    }
    munmap(bytes, RamSize + page);
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
