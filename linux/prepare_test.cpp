// API snapshot file tests. No VM, privileges or guest assets required.
#include "store.hpp"
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

using namespace tachyon;
namespace {
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
template<class F> void reject(F test, const char* why) {
    try { test(); }
    catch (const std::exception&) { return; }
    throw std::runtime_error(why);
}
}

int main(int argc, char** argv) try {
    check(argc == 2, "expected an unused path in a temporary directory");
    const char* image = argv[1];
    const std::string staging = std::string(image) + ".stage";
    const char* stage = staging.c_str();
    PreparedImage prepared;
    Ram ram;
    CpuState cpu{}, decoded{};
    cpu.count = MaxVcpus;
    cpu.memory_mib = RamSize >> 20;
    for (unsigned i = 0; i < cpu.count; ++i) cpu.cores[i].format = 0x54321000 + i;
    ram.data[0] = 0xfe;
    ram.data[rv::Block + 8] = 0xd1;
    ram.data[RamSize - 1] = 0xff;
    prepared.prepare(stage, ram);
    reject([&] { prepared.prepare(stage, ram); }, "overwrote an existing file");
    struct stat before{}, after{};
    check(!lstat(stage, &before), "stat initial image");
    check(lstat(image, &after) && !rename(stage, image), "publish prepared image");
    prepared.validate(image);
    reject([&] { Ram fresh; load_image(image, decoded, fresh); }, "loaded incomplete image");

    // A matching pathname or file length alone is insufficient.
    check(!link(image, stage), "link prepared image");
    reject([&] { prepared.validate(stage); }, "accepted hard link");
    check(!unlink(stage) && !symlink(image, stage), "create symbolic link");
    reject([&] { prepared.validate(stage); }, "accepted symbolic link");
    check(!unlink(stage), "remove symbolic link");
    int fd = open(stage, O_RDWR | O_CREAT | O_EXCL, 0600);
    check(fd >= 0 && !ftruncate(fd, before.st_size) && !close(fd), "create unrelated file");
    reject([&] { prepared.complete(stage, cpu, ram); }, "completed an unrelated inode");
    check(!unlink(stage), "remove unrelated file");

    fd = open(image, O_RDWR);
    check(fd >= 0 && !ftruncate(fd, before.st_size - 1), "truncate prepared image");
    reject([&] { prepared.validate(image); }, "accepted truncated file");
    check(!ftruncate(fd, before.st_size) && pwrite(fd, "x", 1, before.st_size - 1) == 1 &&
          !close(fd), "change a payload byte");
    // One cleared block, one newly populated block and the altered last byte.
    ram.data[0] = 0;
    ram.data[4 * rv::Block] = 0xc5;
    check(prepared.complete(image, cpu, ram) == 3, "wrong changed block count");
    check(!lstat(image, &after) && after.st_dev == before.st_dev &&
          after.st_ino == before.st_ino && after.st_size == before.st_size, "replaced prepared inode");
    reject([&] { prepared.complete(image, cpu, ram); }, "completed a snapshot twice");
    {
        Ram fresh;
        load_image(image, decoded, fresh);
        check(!std::memcmp(fresh.data, ram.data, RamSize), "RAM mismatch");
        check(!std::memcmp(&cpu, &decoded, sizeof(cpu)), "CPU state mismatch");
    }
    prepared.prepare(stage, ram);
    check(!prepared.complete(stage, cpu, ram), "rewrote an unchanged block");
    check(!unlink(stage) && !unlink(image), "remove prepared test images");
    std::puts("Prepared snapshot identity, rejection, changed blocks and full RAM/CPU roundtrip passed");
} catch (const std::exception& e) {
    std::fprintf(stderr, "prepare test: %s\n", e.what());
    return 1;
}
