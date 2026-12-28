// Check the generated x86 firmware without a hypervisor or kernel image.
#include "acpi.hpp"
#include <cstdio>
#include <cstring>
#include <stdexcept>

using namespace tachyon;

// Isolated fixture. Pass nonconsecutive IRQs to catch hard-coded slot IDs.
unsigned ApiDevices::irq(unsigned slot) { return 22 - slot; }

namespace {
uint8_t ram[1 << 20];
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
template<class T> T read(const uint8_t* p) {
    T value;
    std::memcpy(&value, p, sizeof(value));
    return value;
}
bool balanced(const uint8_t* p, size_t n) {
    unsigned sum = 0;
    while (n--) sum += *p++;
    return !(sum & 0xff);
}

const uint8_t* table(const uint8_t* ptr, const char* name) {
    auto at = read<uint64_t>(ptr);
    check(at >= acpi::Root && at <= acpi::End - 36, "table address");
    const auto* t = ram + at;
    auto n = read<uint32_t>(t + 4);
    check(n >= 36 && n <= acpi::End - at && !std::memcmp(t, name, 4) && balanced(t, n),
          "table header, bounds or checksum");
    return t;
}

void verify(unsigned cpus, unsigned devices) {
    acpi::install(ram, cpus, devices);
    check(ram[acpi::Root - 1] == 0xa5 && ram[acpi::End] == 0xa5, "firmware exceeded reserved page");
    auto* root = ram + acpi::Root;
    check(!std::memcmp(root, "RSD PTR ", 8) && root[15] == 2 && read<uint32_t>(root + 20) == 36 &&
          balanced(root, 20) && balanced(root, 36), "invalid RSDP");
    auto* xsdt = table(root + 24, "XSDT");
    auto* fixed = table(xsdt + 36, "FACP");
    check(read<uint32_t>(fixed + 112) & (1 << 20), "expected hardware-reduced ACPI");
    auto* apic = table(xsdt + 44, "APIC");
    check(read<uint32_t>(apic + 4) == 56 + cpus * 8 && read<uint32_t>(apic + 36) == 0xfee00000 &&
          apic[44] == 1 && apic[45] == 12 && read<uint32_t>(apic + 48) == 0xfec00000, "APIC routing");
    for (unsigned i = 0; i < cpus; ++i) {
        auto* lapic = apic + 56 + 8 * i;
        check(!lapic[0] && lapic[1] == 8 && lapic[2] == i && lapic[3] == i &&
              read<uint32_t>(lapic + 4) == 1, "disabled or mismatched processor");
    }

    auto* dsdt = table(fixed + 140, "DSDT");
    auto* end = dsdt + read<uint32_t>(dsdt + 4);
    auto* p = dsdt + 36;
    for (unsigned i = 0; i < devices + 2; ++i) {
        check(end - p >= 5 && p[0] == 0x5b && p[1] == 0x82, "missing AML Device");
        p += 2;
        unsigned size = p[0] & 0x40 ? (p[0] & 15) + (p[1] << 4) : p[0];
        check(size >= 25 && size <= unsigned(end - p), "invalid AML package length");
        p += size;
        const unsigned irq = i < devices ? ApiDevices::irq(i) : i == devices ? 4 : 1;
        check(p[-11] == 0x89 && read<uint32_t>(p - 6) == irq && p[-2] == 0x79, "device IRQ");
        if (i < devices)
            check(p[-23] == 0x86 && read<uint32_t>(p - 19) == ApiDevices::Base + i * ApiDevices::Stride &&
                  read<uint32_t>(p - 15) == 4096, "virtio registers");
    }
    check(p == end, "unexpected devices");
}
}

int main() try {
    std::memset(ram, 0xa5, sizeof(ram));
    for (unsigned cpus = 1; cpus <= 8; ++cpus)
        for (unsigned n = 0; n <= ApiDevices::Max; ++n) verify(cpus, n);
    std::puts("ACPI checksums, CPU IDs and device resources passed for 1–8 CPUs and 0–16 devices");
} catch (const std::exception& e) {
    std::fprintf(stderr, "ACPI test failed: %s\n", e.what());
    return 1;
}
