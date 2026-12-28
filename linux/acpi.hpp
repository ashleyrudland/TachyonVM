#pragma once
// ACPI 6.5 tables for the x86 API board. The Linux guest can be built
// without the legacy MP parser or virtio-mmio command-line enumeration.
// The hardware-reduced board and AML resources follow BloodVM's x86
// layout (MIT, see LICENSES/BloodVM.txt).
#include "../src/api_devices.hpp"
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace tachyon::acpi {
constexpr uint32_t Root = 0xe0000, Xsdt = Root + 64, Fadt = Root + 128;
constexpr uint32_t Madt = Root + 512, Dsdt = Root + 768, End = Root + 4096;
constexpr uint32_t Header = 36;
using Bytes = std::vector<uint8_t>;

template<class T> inline void write(uint8_t* address, T value) {
    std::memcpy(address, &value, sizeof(value));
}
inline uint8_t balance(const uint8_t* bytes, unsigned length) {
    uint8_t sum = 0;
    for (unsigned i = 0; i < length; ++i) sum -= bytes[i];
    return sum;
}

// Write the header last so the checksum covers the complete body.
inline void finish(uint8_t* p, const char* signature, unsigned length, uint8_t revision) {
    std::memcpy(p, signature, 4);
    write(p + 4, uint32_t(length));
    p[8] = revision;
    std::memcpy(p + 10, "TACHYNTACHYON ", 14);
    write(p + 24, 1u);
    std::memcpy(p + 28, "TVMM", 4);
    write(p + 32, 1u);
    p[9] = balance(p, length);
}

inline void dword(Bytes& dst, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) dst.push_back(uint8_t(n >> (i * 8)));
}
inline void package(Bytes& dst, const Bytes& body) {
    // AML PkgLength includes its own encoding, but excludes the opcode.
    if (body.size() < 63) dst.push_back(uint8_t(body.size() + 1));
    else {
        if (body.size() + 2 >= 4096) throw std::runtime_error("ACPI package too large");
        const unsigned n = body.size() + 2;
        dst.push_back(0x40 | (n & 15));
        dst.push_back(n >> 4);
    }
    dst.insert(dst.end(), body.begin(), body.end());
}
inline void device(Bytes& aml, const char* name, const char* hid, uint8_t uid,
                   Bytes resources, unsigned irq) {
    Bytes body{0x2e, '_', 'S', 'B', '_'}; // DualNamePrefix, _SB_.xxxx
    body.insert(body.end(), name, name + 4);
    body.insert(body.end(), {0x08, '_', 'H', 'I', 'D', 0x0d});
    body.insert(body.end(), hid, hid + std::strlen(hid) + 1);
    body.insert(body.end(), {0x08, '_', 'U', 'I', 'D', 0x0a, uid});
    body.insert(body.end(), {0x08, '_', 'C', 'C', 'A', 1});
    resources.insert(resources.end(), {0x89, 6, 0, 3, 1}); // ExtendedIRQ, edge, high
    dword(resources, irq);
    resources.insert(resources.end(), {0x79, 0}); // EndTag
    Bytes buffer{0x0a, uint8_t(resources.size())};
    buffer.insert(buffer.end(), resources.begin(), resources.end());
    body.insert(body.end(), {0x08, '_', 'C', 'R', 'S', 0x11});
    package(body, buffer);
    aml.insert(aml.end(), {0x5b, 0x82}); // DeviceOp
    package(aml, body);
}

inline void install(uint8_t* ram, unsigned cpus, unsigned devices) {
    if (!cpus || cpus > 8 || devices > ApiDevices::Max)
        throw std::runtime_error("invalid ACPI board size");
    std::memset(ram + Root, 0, End - Root);

    Bytes aml;
    for (unsigned i = 0; i < devices; ++i) {
        const char name[] = {'V', '0', char('0' + i / 10), char('0' + i % 10)};
        Bytes registers{0x86, 9, 0, 1}; // Memory32Fixed, read/write
        dword(registers, ApiDevices::Base + i * ApiDevices::Stride);
        dword(registers, 4096);
        device(aml, name, "LNRO0005", i, registers, ApiDevices::irq(i));
    }
    // I/O port resource descriptors for the UART and i8042 controller.
    device(aml, "COM1", "PNP0501", 0, {0x47, 1, 0xf8, 3, 0xf8, 3, 1, 8}, 4);
    device(aml, "PS2_", "PNP0303", 0, {0x47, 1, 0x60, 0, 0x60, 0, 1, 1,
                                       0x47, 1, 0x64, 0, 0x64, 0, 1, 1}, 1);
    if (Dsdt + Header + aml.size() > End) throw std::runtime_error("oversized DSDT");
    std::memcpy(ram + Dsdt + Header, aml.data(), aml.size());
    finish(ram + Dsdt, "DSDT", Header + aml.size(), 2);

    auto* fixed = ram + Fadt;
    write(fixed + 109, uint16_t(6)); // i8042 present, no VGA
    write(fixed + 112, (1u << 20) | (1u << 5) | (1u << 4)); // HW_REDUCED_ACPI
    fixed[131] = 5;
    write(fixed + 140, uint64_t(Dsdt));
    std::memcpy(fixed + 268, "TACHYON ", 8);
    finish(fixed, "FACP", 276, 6);

    auto* apic = ram + Madt;
    write(apic + Header, 0xfee00000u);
    auto* io = apic + Header + 8;
    io[0] = 1;
    io[1] = 12;
    io[2] = cpus + 1;
    write(io + 4, 0xfec00000u);
    for (unsigned i = 0; i < cpus; ++i) {
        auto* cpu = io + 12 + 8 * i;
        cpu[1] = 8;
        cpu[2] = cpu[3] = i; // UID and KVM local APIC ID
        write(cpu + 4, 1u); // enabled
    }
    finish(apic, "APIC", Header + 20 + 8 * cpus, 6);

    auto* xsdt = ram + Xsdt;
    write(xsdt + Header, uint64_t(Fadt));
    write(xsdt + Header + 8, uint64_t(Madt));
    finish(xsdt, "XSDT", Header + 16, 1);
    auto* root = ram + Root;
    std::memcpy(root, "RSD PTR ", 8);
    std::memcpy(root + 9, "TACHYN", 6);
    root[15] = 2;
    write(root + 20, 36u);
    write(root + 24, uint64_t(Xsdt));
    root[8] = balance(root, 20);
    root[32] = balance(root, 36);
}
} // namespace tachyon::acpi
