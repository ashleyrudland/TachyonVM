#include "boot.hpp"
#if defined(__linux__) && defined(__aarch64__)
#include "../linux/arm.hpp"
#include <sys/random.h>
#else
#include "hvf.hpp"
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace tachyon {
namespace {
constexpr uint64_t alignment = 2ULL << 20;
constexpr uint64_t tree_offset = RamSize - alignment;
using Bytes = std::vector<uint8_t>;

// Flattened device tree v17. All cells in the blob are big-endian.
void word(Bytes& out, uint32_t x) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(static_cast<uint8_t>(x >> shift));
}

void string0(Bytes& out, const char* s) {
    out.insert(out.end(), s, s + std::strlen(s) + 1);
}

struct Fdt {
    Bytes tree, names;

    void begin(const char* name) {
        word(tree, 1);
        string0(tree, name);
        while (tree.size() % 4) tree.push_back(0);
    }
    void end() { word(tree, 2); }

    void prop(const char* name, const Bytes& data = {}) {
        word(tree, 3);
        word(tree, static_cast<uint32_t>(data.size()));
        word(tree, static_cast<uint32_t>(names.size()));
        string0(names, name);
        tree.insert(tree.end(), data.begin(), data.end());
        while (tree.size() % 4) tree.push_back(0);
    }
    void text(const char* name, const char* value) {
        Bytes bytes;
        string0(bytes, value);
        prop(name, bytes);
    }
    void cells(const char* name, std::initializer_list<uint32_t> values) {
        Bytes bytes;
        for (auto val : values) word(bytes, val);
        prop(name, bytes);
    }
    Bytes finish() {
        word(tree, 9);
        const auto strings_at = static_cast<uint32_t>(56 + tree.size());
        const auto total = static_cast<uint32_t>(strings_at + names.size());
        Bytes blob;
        // 40-byte header followed by a terminating 16-byte reservation record.
        for (uint32_t h : {0xd00dfeedu, total, 56u, strings_at, 40u, 17u, 16u, 0u,
                           static_cast<uint32_t>(names.size()), static_cast<uint32_t>(tree.size())})
            word(blob, h);
        blob.resize(56);
        blob.insert(blob.end(), tree.begin(), tree.end());
        blob.insert(blob.end(), names.begin(), names.end());
        return blob;
    }
};

// Board layout follows BloodVM's ARM64 test machine, with a single 16550A UART.
Bytes describe(const char* args, uint32_t start, uint32_t end) {
    Fdt f;
    f.begin("");
    f.text("compatible", "linux,dummy-virt");
    f.cells("#address-cells", {2});
    f.cells("#size-cells", {2});
    f.cells("interrupt-parent", {1});

    f.begin("cpus");
    f.cells("#address-cells", {2});
    f.cells("#size-cells", {0});
    f.begin("cpu@0");
    f.text("device_type", "cpu");
    f.text("compatible", "arm,arm-v8");
    f.text("enable-method", "psci");
    f.cells("reg", {0, 0});
    f.end();
    f.end();

    f.begin("memory@80200000");
    f.text("device_type", "memory");
    f.cells("reg", {0, RamBase + alignment, 0, RamSize - alignment});
    f.end();

    f.begin("chosen");
    f.text("bootargs", args);
    f.cells("linux,initrd-start", {0, start});
    f.cells("linux,initrd-end", {0, end});
    Bytes seed(64);
#if defined(__linux__) && defined(__aarch64__)
    if (getrandom(seed.data(), seed.size(), 0) != static_cast<ssize_t>(seed.size()))
        throw std::runtime_error("Cannot seed guest RNG");
#else
    arc4random_buf(seed.data(), seed.size());
#endif
    f.prop("rng-seed", seed);
    f.end();

    f.begin("intc@3fff0000");
    f.text("compatible", "arm,gic-v3");
    f.prop("interrupt-controller");
    f.cells("#interrupt-cells", {3});
    f.cells("reg", {0, GicDist, 0, 0x10000, 0, GicRedist, 0, 0x20000});
    f.cells("phandle", {1});
    f.cells("#address-cells", {2});
    f.cells("#size-cells", {2});
    f.prop("ranges");
    f.cells("interrupts", {1, 9, 4});
    f.end();

    f.begin("timer");
    f.text("compatible", "arm,armv8-timer");
    f.prop("always-on");
    f.cells("interrupts", {1, 13, 4, 1, 14, 4, 1, 11, 4, 1, 10, 4});
    f.end();

    f.begin("psci");
    f.text("compatible", "arm,psci-0.2");
    f.text("method", "hvc");
    f.end();

    f.begin("uart@40000000");
    f.text("compatible", "ns16550a");
    f.cells("reg", {0, UartBase, 0, 0x1000});
    f.cells("clock-frequency", {24'000'000});
    f.cells("interrupts", {0, UartSpi - 32, 1}); // SPI 32, edge triggered
    f.end();
#ifdef TACHYON_IO
    f.begin("virtio_mmio@40004000");
    f.text("compatible", "virtio,mmio");
    f.cells("reg", {0, DeviceBase, 0, 0x1000});
    f.cells("interrupts", {0, DeviceSpi - 32, 4});
    f.prop("dma-coherent");
    f.end();
#endif
    f.end();
    return f.finish();
}

struct File {
    std::ifstream stream;
    uint64_t size;

    explicit File(const char* path) : stream(path, std::ios::binary | std::ios::ate) {
        if (!stream || stream.tellg() <= 0)
            throw std::runtime_error(std::string("Missing or empty guest file: ") + path);
        size = static_cast<uint64_t>(stream.tellg());
    }

    void read(void* dst, uint64_t n) {
        if (!stream.seekg(0).read(static_cast<char*>(dst), static_cast<std::streamsize>(n)))
            throw std::runtime_error("Short read of guest file");
    }
};
} // namespace

Boot load_guest(void* ram, const char* kernel, const char* initrd, const char* args) {
    File image(kernel), archive(initrd);
    std::array<uint8_t, 64> header;
    image.read(header.data(), header.size());
    if (std::memcmp(header.data() + 56, "ARM\x64", 4))
        throw std::runtime_error("Expected an uncompressed ARM64 Linux Image");
    uint64_t text, occupied;
    std::memcpy(&text, header.data() + 8, sizeof text);
    std::memcpy(&occupied, header.data() + 16, sizeof occupied);
    if (occupied == 0) text = 0x80000; // Linux before 3.17
    if (text >= alignment || archive.size > RamSize / 2)
        throw std::runtime_error("Invalid kernel offset or initrd size");
    const auto entry = alignment + text;
    const auto init = (tree_offset - archive.size) & ~0xffffULL;
    if (std::max(occupied, image.size) > init - entry)
        throw std::runtime_error("Kernel overlaps initrd");
    if (std::strlen(args) >= 2048) throw std::runtime_error("Kernel command line too long");
    auto tree = describe(args, static_cast<uint32_t>(RamBase + init),
                         static_cast<uint32_t>(RamBase + init + archive.size));
    if (tree.size() > alignment) throw std::runtime_error("Device tree too large");
    auto memory = static_cast<uint8_t*>(ram);
    image.read(memory + entry, image.size);
    archive.read(memory + init, archive.size);
    std::memcpy(memory + tree_offset, tree.data(), tree.size());
    return {RamBase + entry, RamBase + tree_offset, image.size, RamBase + init, archive.size, tree.size()};
}
} // namespace tachyon
