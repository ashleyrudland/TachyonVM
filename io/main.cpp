#include "boot.hpp"
#include "driver.hpp"
#include "hvf.hpp"

#include <cstdio>
#include <exception>
#include <sys/mman.h>

using namespace tachyon;

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: build/rv-io DISK\n");
        return 2;
    }
    auto ram = mmap(nullptr, RamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (ram == MAP_FAILED) {
        std::perror("guest RAM");
        return 1;
    }
    int result = 0;
    try {
        auto boot = load_guest(ram, ".assets/Image", ".assets/io.cpio",
                               "console=ttyS0 quiet reboot=k panic=1");
        Machine vm(ram);
        BlockDevice disk(ram, argv[1]);
        vm.opaque = &disk;
        vm.device_store = [](unsigned offset, uint32_t value, void* context) {
            static_cast<BlockDevice*>(context)->store(offset, value);
        };
        vm.boot(boot.pc, boot.dtb);
        std::setvbuf(stdout, nullptr, _IOLBF, 0);
        for (;;) {
            int ch = vm.run();
            if (ch == -2) break;
            if (ch >= 0) std::putchar(ch);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "rv-io: %s\n", e.what());
        result = 1;
    }
    munmap(ram, RamSize);
    return result;
}
