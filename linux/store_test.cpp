// File-format and RAM tests, independent of KVM permissions and guest boot.
#include "store.hpp"
#include "packed.hpp"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

using namespace tachyon;
namespace {
constexpr unsigned PackedAt = 4 * rv::MiB;
constexpr unsigned PackedBytes = rv::Block * 11 / 16;

void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
void fill_narrow(Ram& ram) {
    uint8_t* src = ram.data + PackedAt;
    auto* words = reinterpret_cast<uint64_t*>(src);
    constexpr unsigned count = rv::Block / 8;
    constexpr uint64_t max = (1ull << 44) - 1;
    uint64_t x = 0xa6b6a908d7e3b257ull;
    for (unsigned i = 0; i < count; ++i) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        words[i] = x & max;
    }
    // Exercise every bit in each of the 32 positions in a vector batch.
    for (unsigned bit = 0; bit < 44; ++bit)
        for (unsigned lane = 0; lane < 32; ++lane)
            words[32 * bit + lane] = 1ull << bit;
    words[count - 2] = 0;
    words[count - 1] = max;
    check(narrow::fits(src, rv::Block), "rejected 44-bit words");
    for (unsigned bit = 44; bit < 64; ++bit) {
        unsigned i = bit == 44 ? 0 : bit == 63 ? count - 1 : count / 2 + bit;
        words[i] ^= 1ull << bit;
        check(!narrow::fits(src, rv::Block), "missed an out-of-range bit");
        words[i] ^= 1ull << bit;
    }
    // The adjacent block differs by one high bit that must survive raw fallback.
    std::memcpy(src + rv::Block, src, rv::Block);
    words[2 * count - 2] |= 1ull << 44;
}
void verify(const char* file, const CpuState& cpu, const Ram& ram, bool allow_faults) {
    CpuState decoded{};
    Ram clone;
    Loader loader;
    loader.kvm = allow_faults;
    load_image(file, decoded, clone, allow_faults ? &loader : nullptr);
#if defined(__x86_64__)
    check(loader.demand == (allow_faults && Loader::available()), "wrong restore mode");
    if (loader.demand) {
        check(rv::load(loader.phase) == rv::Complete && clone.data[0] == ram.data[0],
              "clock page missing before restore");
        auto base = uintptr_t(clone.data);
        check(!Loader::fault(&loader, base + RamSize), "accepted an out-of-range fault");
        check(Loader::fault(&loader, base + PackedAt), "packed RAM fault failed");
        check(!std::memcmp(clone.data + PackedAt, ram.data + PackedAt, rv::Block),
              "fault returned before packed RAM was ready");
        check(Loader::fault(&loader, base + RamSize-1), "tail fault failed");
        check(clone.data[RamSize-1] == ram.data[RamSize-1], "tail mismatch");
        check(Loader::fault(&loader, 0), "fault without a guest address failed");
    }
#endif
    loader.finish();
    check(!std::memcmp(&decoded, &cpu, sizeof(cpu)), "state mismatch");
    check(!std::memcmp(clone.data, ram.data, RamSize), "RAM mismatch");
    std::printf("Compared all 512 MiB and CPU bytes (%s)\n", loader.demand ? "demand" : "eager");
}
void check_restore_growth(const char* path) {
    constexpr unsigned extent = 2 * rv::MiB, begin = 4 * extent, end = begin + 32 * extent;
    CpuState cpu{};
    Ram expected;
    // A run of empty extents between sparse data and a densely decoded series.
    expected.data[begin - 1] = 0xa5;
    expected.data[end + 4096] = 0x5a;
    auto* series = reinterpret_cast<uint64_t*>(expected.data + end + extent);
    for (unsigned i = 0; i < extent / 8; ++i) series[i] = 3 + 11 * i;
    // Four extents of each kind force reuse across three decoder workers.
    // Moving the nonzero page and the hole exposes stale bytes in either slot.
    for (unsigned i = 0; i < 4; ++i) {
        auto* sparse = expected.data + end + (2 + 2 * i) * extent;
        auto* dense = sparse + extent;
        const unsigned offset = i * 31 * rv::Page;
        std::memset(sparse + offset, 0x20 + i, rv::Page);
        std::memset(dense, 0x80 + i, extent);
        std::memset(dense + offset, 0, rv::Page);
    }
    save_image(path, cpu, expected, false);

    // A VM destroyed before its first entry must release the publication
    // barrier and join the decoder without touching the remaining extents.
    {
        CpuState decoded{};
        Ram abandoned;
        Loader loader;
        loader.kvm = true;
        loader.blocked = 1;
        load_image(path, decoded, abandoned, &loader);
        loader.discard();
        loader.finish();
        check(!loader.job.joinable(), "discard left a decoder running");
        if (loader.demand) {
            check(!rv::load(&loader.blocked), "discard left the publication barrier closed");
            check(rv::load(&loader.phase[(begin - 1) / extent]) == rv::Pending,
                  "discard unnecessarily decoded an abandoned extent");
            check(!Loader::fault(&loader, uintptr_t(abandoned.data)), "fault after discard");
        }
    }

    for (bool grow : {false, true}) {
        CpuState decoded{};
        Ram clone;
        Loader loader;
        loader.kvm = true;
        // Teardown must also work if device setup failed before the decoder
        // was released. The eager path ignores this publication barrier.
        if (!grow) loader.blocked = 1;
        load_image(path, decoded, clone, &loader);
        if (grow) {
            // Start writing when reconstruction is complete but optional lookahead
            // may still be running. No assumption about residency or hint support.
            if (loader.demand)
                while (rv::load(&loader.published) != UINT32_MAX)
                    check(Loader::fault(&loader, 0), "restore made no progress");
            for (unsigned at = begin; at < end; at += extent) {
                clone.data[at] = uint8_t(1 + at / extent);
                clone.data[at + extent - 1] = 0xbd;
                if (loader.demand && (at - begin) % (8 * extent) == 7 * extent) usleep(3000);
            }
        }
        // The immediate finish must still decode all data. The later finish
        // may cancel speculation, and both joins must be safe to repeat.
        loader.finish();
        loader.finish();
        if (loader.demand)
            check(rv::load(&loader.published) == UINT32_MAX &&
                  !Loader::fault(&loader, uintptr_t(clone.data)), "restore did not finish");
        if (grow) {
            for (unsigned at = begin; at < end; at += extent) {
                expected.data[at] = uint8_t(1 + at / extent);
                expected.data[at + extent - 1] = 0xbd;
            }
        }
        check(!std::memcmp(&decoded, &cpu, sizeof(cpu)), "restore changed CPU state");
        check(!std::memcmp(clone.data, expected.data, RamSize), "restore lost data or guest writes");
        if (grow) {
            save_image(path, decoded, clone, false);
            verify(path, cpu, expected, false);
        }
    }
    check(!unlink(path), "remove growth test image");
    std::puts("Immediate finish, sequential growth, repeated join and re-snapshot passed");
}
void reject(const char* file) {
    CpuState cpu{};
    Ram clone;
    try {
        load_image(file, cpu, clone);
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("accepted damaged checkpoint");
}
rv::Entry check_directory(const char* file, int dir = -1) {
    // The v2 disk format puts the directory immediately after the CPU state.
    struct Prefix { uint64_t magic; uint32_t fields[5], parts; CpuState cpu; };
    constexpr off_t at = sizeof(Prefix) + PackedAt / rv::Block * sizeof(rv::Entry);
    int fd = dir < 0 ? open(file, O_RDWR) : openat(dir, "header", O_RDWR);
    rv::Entry entries[2]{};
    check(fd >= 0 && pread(fd, entries, sizeof(entries), at) == sizeof(entries), "read directory");
    const auto original = entries[0];
    check(original.bytes == PackedBytes, "wrong packed size");
    for (auto tag : original.tag) check(tag == 3, "missing narrow tag");
    check(entries[1].bytes == rv::Block, "expected a raw fallback block");
    for (auto tag : entries[1].tag) check(tag == rv::Raw, "wrong fallback tag");
    auto replace = [&](const rv::Entry& e) {
        check(pwrite(fd, &e, sizeof(e), at) == sizeof(e), "write directory");
    };
    for (unsigned i : {0u, 1u, rv::Block / rv::Page - 1}) {
        auto bad = original;
        bad.tag[i] = rv::Raw;
        replace(bad);
        reject(file);
    }
    auto bad = original;
    bad.tag[0] = 255;
    replace(bad);
    reject(file);
    bad = original;
    bad.bytes -= 16;
    replace(bad);
    reject(file);
    bad = original;
    ++bad.offset;
    replace(bad);
    reject(file);
    // The high bits select a stream. The low bits must fit that stream.
    bad = original;
    bad.offset = (dir < 0 ? 1 : 3) * RamSize + original.offset % RamSize;
    replace(bad);
    reject(file);
    bad.offset = (original.offset / RamSize + 1) * RamSize - 16;
    replace(bad);
    reject(file);
    replace(original);
    auto set_parts = [&](uint32_t n) {
        check(pwrite(fd, &n, sizeof(n), offsetof(Prefix, parts)) == sizeof(n), "write part count");
    };
    set_parts(dir < 0 ? 3 : 0);
    reject(file);
    set_parts(dir < 0 ? 0 : 3);
    check(!close(fd), "close directory");
    return original;
}
void check_bundle(const char* path, CpuState& cpu, Ram& ram) {
    save_bundle(path, cpu, ram);
    verify(path, cpu, ram, false);
    int dir = open(path, O_RDONLY | O_DIRECTORY);
    check(dir >= 0, "open bundle");
    const auto packed = check_directory(path, dir);
    const char* members[] = {"0", "1", "2", "header"};
    for (auto name : members) {
        check(!syscall(SYS_renameat2, dir, name, dir, "held", 0), "hide member");
        reject(path);
        // Even a symlink to the original member must not be followed.
        check(!syscall(SYS_symlinkat, "held", dir, name), "substitute symlink");
        reject(path);
        check(!syscall(SYS_renameat2, dir, "held", dir, name, 0), "restore member");
    }
    // The worker that claimed the packed block varies from run to run.
    int payload = openat(dir, members[packed.offset / RamSize], O_RDWR);
    struct stat st{};
    check(payload >= 0 && !fstat(payload, &st) && st.st_size > 0, "open packed payload");
    uint8_t last;
    const auto end = st.st_size - 1;
    check(pread(payload, &last, 1, end) == 1 && !ftruncate(payload, end), "truncate payload");
    reject(path);
    check(pwrite(payload, &last, 1, end) == 1, "restore payload length");

    // The format has no payload checksum. A same-size bit flip must be
    // caught by comparing decoded memory against the reference snapshot.
    const auto pos = packed.offset % RamSize;
    uint8_t byte;
    check(pread(payload, &byte, 1, pos) == 1, "read packed byte");
    uint8_t changed = byte ^ 1;
    check(pwrite(payload, &changed, 1, pos) == 1, "flip packed bit");
    bool mismatch = false;
    try { verify(path, cpu, ram, false); }
    catch (const std::runtime_error& e) { mismatch = !std::strcmp(e.what(), "RAM mismatch"); }
    check(mismatch, "verification missed a corrupt payload");
    check(pwrite(payload, &byte, 1, pos) == 1 && !close(payload) && !close(dir), "restore packed byte");
    verify(path, cpu, ram, true);

    // Overwrite with just one nonempty group. Two streams are guaranteed
    // to be empty, and no old pages or CPU bytes may survive replacement.
    Ram sparse;
    sparse.data[PackedAt] = 0xb7;
    cpu.format ^= 1;
    save_bundle(path, cpu, sparse);
    verify(path, cpu, sparse, true);
    dir = open(path, O_RDONLY | O_DIRECTORY);
    int header = openat(dir, "header", O_RDWR);
    check(header >= 0 && !ftruncate(header, 12) && !close(header), "truncate bundle header");
    reject(path);
    for (auto name : members) check(!unlinkat(dir, name, 0), "unlink bundle member");
    check(!close(dir) && !rmdir(path), "remove bundle");
    std::puts("Bundle round trips, replacement, member validation and corruption checks passed");
}
}
int main(int argc, char** argv) try {
    check(argc == 2, "expected a temporary checkpoint path");
    const char* path = argv[1];
    Ram ram;
    CpuState cpu{};
    std::memset(&cpu, 0x53, sizeof(cpu));
#if defined(__x86_64__)
    cpu.msrs.nmsrs = 1;
    cpu.msrs.entries[0].index = 0x12;
    cpu.msrs.entries[0].data = 1; // enabled KVM clock at GPA zero
#endif
    // Two noncontiguous sparse pages, a series and a full group of raw data.
    ram.data[0] = 0xa1;
    ram.data[RamSize-1] = 0x42;
    auto* series = reinterpret_cast<uint64_t*>(ram.data + 7 * rv::Block);
    for (size_t i = 0; i < rv::Page / 8; ++i) series[i] = 7 + 17 * i;
    uint32_t x = 17;
    for (size_t i = 2 * rv::MiB; i < 4 * rv::MiB; ++i) {
        x = x * 1664525u + 1013904223u;
        ram.data[i] = uint8_t(x >> 24);
    }
    fill_narrow(ram);
    save_image(path, cpu, ram, false);
    check_directory(path);
    verify(path, cpu, ram, false);
    verify(path, cpu, ram, true);
    std::memset(ram.data + 2 * rv::MiB, 0, 2 * rv::MiB);
    save_image(path, cpu, ram, true);
    verify(path, cpu, ram, true);
    int fd = open(path, O_RDWR);
    check(fd >= 0 && pwrite(fd, "BAD!", 4, 0) == 4, "cannot corrupt magic");
    reject(path);
    check(!ftruncate(fd, 12) && !close(fd), "cannot truncate image");
    reject(path);
    check(!unlink(path), "cannot remove test image");
    std::puts("Packed words, raw fallback, malformed entries, overwrite, magic and truncation passed");
    save_image(path, cpu, ram, false);
    save_bundle(path, cpu, ram);
    verify(path, cpu, ram, true);
    save_image(path, cpu, ram, false);
    verify(path, cpu, ram, true);
    check(!unlink(path), "remove switched image");
    check_bundle(path, cpu, ram);
    check_restore_growth(path);
    {
        BundleWriter writer;
        Ram mirror;
        seed_mirror(ram, mirror);
        writer.save(path, cpu, mirror);
        verify(path, cpu, ram, true);
        // A high bit anywhere must invalidate the entire packed layout.
        const auto bit = PackedAt + rv::Block / 2 + 7;
        const auto fresh = RamSize / 2 + 4096;
        mirror.data[bit] |= 0x80;
        mirror.invalidate(bit);
        mirror.data[fresh] = 0x36;
        mirror.invalidate(fresh);
        writer.save(path, cpu, mirror);
        check(mirror.layout[PackedAt / rv::Block].bytes == rv::Block, "stale packed layout");
        verify(path, cpu, mirror, false);
        std::memset(mirror.data + PackedAt, 0, rv::Block);
        mirror.invalidate(PackedAt);
        writer.save(path, cpu, mirror);
        check(!mirror.layout[PackedAt / rv::Block].bytes, "stale raw layout");
        verify(path, cpu, mirror, true);
        save_image(path, cpu, ram, false);
        check(!unlink(path), "remove mirror test image");
        std::puts("Mirror seed, packed-to-raw, absent-to-present and raw-to-zero checks passed");
    }
} catch (const std::exception& e) {
    std::fprintf(stderr, "store test: %s\n", e.what());
    return 1;
}
