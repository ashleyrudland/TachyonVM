// The API board owns all device state on the vCPU thread. Host commands and
// MMIO exits therefore never race a descriptor walk or file replacement.
#include "api_devices.hpp"
#include "virtio.hpp"
#include "memory_devices.hpp"
#include "network_devices.hpp"
#include "vsock.hpp"
#ifndef __x86_64__
#include "power.hpp"
#endif
#ifdef __linux__
#include "../linux/kvm.hpp"
#include <sys/ioctl.h>
#else
#include "hvf.hpp"
#include <Hypervisor/Hypervisor.h>
#endif
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace tachyon {
using namespace virtio;
namespace {
constexpr uint64_t MiB = 1ull << 20;
void check(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }
void transfer(int fd, void* buffer, size_t size, bool output) {
    auto* data = static_cast<char*>(buffer);
    while (size) {
        ssize_t n = output ? write(fd, data, size) : read(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        check(n > 0, "device channel closed");
        data += n;
        size -= n;
    }
}

using Fields = std::vector<std::string>;
Fields split(const std::string& data, char sep) {
    Fields out;
    size_t start = 0;
    for (;;) {
        const size_t end = data.find(sep, start);
        out.push_back(data.substr(start, end - start));
        if (end == std::string::npos) return out;
        start = end + 1;
    }
}
uint64_t number(const std::string& s) {
    char* end = nullptr;
    errno = 0;
    const auto n = std::strtoull(s.c_str(), &end, 10);
    check(!errno && !s.empty() && !*end && s[0] != '-', "invalid device field");
    return n;
}

struct Mapping {
    Memory region{};
    int fd = -1;
    unsigned slot = 0;
    int vm = -1;
    bool registered = false, read_only = false;
    ~Mapping() {
        if (registered) {
#ifdef __linux__
            kvm_userspace_memory_region r{};
            r.slot = slot;
            ioctl(vm, KVM_SET_USER_MEMORY_REGION, &r);
#else
            hv_vm_unmap(region.base, region.size);
#endif
        }
        if (region.ram && region.ram != MAP_FAILED) munmap(region.ram, region.size);
        if (fd >= 0) close(fd);
    }
    void attach(Machine& machine, unsigned index, uint64_t base, uint64_t size,
                const char* file = nullptr, bool readonly = false) {
        if (file) {
            read_only = readonly;
            fd = open(file, (readonly ? O_RDONLY : O_RDWR) | O_CLOEXEC | O_NOFOLLOW);
            struct stat st{};
            check(fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0,
                  "invalid pmem backing file");
            size = st.st_size;
            check(size % (2*MiB) == 0 && size <= (2ull << 30), "pmem size must be 2 MiB aligned and <= 2 GiB");
        }
        check(size && size <= (2ull << 30), "invalid memory region size");
        int prot = PROT_READ | (readonly ? 0 : PROT_WRITE);
        int flags = file ? MAP_SHARED : MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef __APPLE__
        // HVF requires a writable host mapping even for guest read-only
        // memory. Keep the descriptor O_RDONLY and make any host write
        // private. The guest mapping below still forbids writes.
        if (readonly) {
            flags = MAP_PRIVATE;
            prot |= PROT_WRITE;
        }
#endif
        auto* area = mmap(nullptr, size, prot, flags, fd, 0);
        check(area != MAP_FAILED, "device memory mapping failed");
        region = {static_cast<uint8_t*>(area), base, size};
        slot = index + 1;
#ifdef __linux__
        vm = machine.vm_fd();
        kvm_userspace_memory_region r{slot, readonly ? uint32_t(KVM_MEM_READONLY) : 0u, base,
                                      size, reinterpret_cast<uintptr_t>(area)};
        check(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &r) == 0, "KVM device memory mapping failed");
#else
        (void)machine;
        auto access = readonly ? HV_MEMORY_READ : HV_MEMORY_READ | HV_MEMORY_WRITE;
        // DAX can map a read-only executable straight into a guest process.
        // Writable file mappings remain non-executable.
        if (!file || readonly) access |= HV_MEMORY_EXEC;
        check(hv_vm_map(area, base, size, access) == HV_SUCCESS, "HVF device memory mapping failed");
#endif
        registered = true;
    }
};

class Pmem final : public Device {
    Mapping& mapping;
public:
    Pmem(Memory ram, Mapping& m) : Device(ram, 27, 1), mapping(m) {}
    void device_state(DeviceState& state) override {
        auto& r = mapping.region;
        state.match(r.base);
        state.match(r.size);
        state.match(mapping.read_only);
        struct stat st{};
        state.require(!fstat(mapping.fd, &st) && uint64_t(st.st_size) == r.size);
        if (!state.loading() && !mapping.read_only)
            state.require(!msync(r.ram, r.size, MS_SYNC) && !fsync(mapping.fd));
    }
    uint32_t config_read(unsigned off, unsigned len) const override {
        const uint64_t fields[] = {mapping.region.base, mapping.region.size};
        uint32_t value = 0;
        if (len <= 4 && off <= sizeof(fields) - len)
            std::memcpy(&value, reinterpret_cast<const uint8_t*>(fields) + off, len);
        return value;
    }
    int process(unsigned, Chain& chain) override {
        uint32_t op, result;
        if (chain.readable != 4 || chain.writable != 4 || !chain.read(0, &op, 4) || op) return 0;
        result = fsync(mapping.fd) == 0 ? 0 : UINT32_MAX;
        return chain.write(0, &result, 4) ? 4 : 0;
    }
};

NetRate rate(const Fields& f, unsigned pos) {
    return {{number(f.at(pos)), number(f.at(pos+1)), number(f.at(pos+2))},
            {number(f.at(pos+3)), number(f.at(pos+4)), number(f.at(pos+5))}};
}
} // namespace

std::string read_device_request() {
    uint32_t size;
    transfer(0, &size, sizeof(size), false);
    check(size && size <= 65536, "bad device command size");
    std::string data(size, '\0');
    transfer(0, data.data(), size, false);
    return data;
}
void send_device_response(int fd, const std::string& result) {
    uint32_t size = result.size();
    transfer(fd, &size, sizeof(size), true);
    transfer(fd, const_cast<char*>(result.data()), size, true);
}

static const std::string& configuration() {
    static const std::string config = [] {
        const char* value = std::getenv("TACHYON_CONFIG_FD");
        if (!value) return std::string{};
        int fd = int(number(value));
        struct stat st{};
        check(fd > 2 && !fstat(fd, &st) && st.st_size >= 0 && uint64_t(st.st_size) <= 2*MiB,
              "invalid device configuration");
        std::string result(size_t(st.st_size), char(0));
        transfer(fd, result.data(), result.size(), false);
        close(fd);
        return result;
    }();
    return config;
}
unsigned ApiDevices::count() {
    const char* s = configuration().c_str();
    if (!*s) return 0;
    unsigned n = 1;
    while (*s) if (*s++ == '\n') ++n;
    check(n <= Max, "too many devices");
    return n;
}
bool ApiDevices::only_readonly_pmem() {
    if (!count()) return false;
    for (const auto& line : split(configuration(), '\n')) {
        const auto f = split(line, '\x1f');
        if (f.size() != 4 || f[0] != "pmem" || f[3] != "1") return false;
    }
    return true;
}
uint64_t ApiDevices::memory_size() {
    const char* size = std::getenv("TACHYON_RAM_MIB");
    const uint64_t mib = size ? number(size) : 512;
    check(mib >= 64 && mib <= 512, "unsupported memory size");
    return mib * MiB;
}
unsigned ApiDevices::irq(unsigned n) {
#ifdef __x86_64__
    static constexpr unsigned irqs[] = {5, 6, 7, 9, 10, 11, 12, 14, 15, 16, 17, 18, 19, 20, 21, 22};
    return irqs[n];
#else
    return 36 + n;
#endif
}
std::string ApiDevices::boot_args(const char* args) {
    std::string result(args);
#ifdef __x86_64__
    // ACPI already describes every virtio slot. Only supply the legacy
    // device arguments if the caller explicitly disabled ACPI.
    const auto end = result.find(" -- ");
    if ((" " + result.substr(0, end) + " ").find(" acpi=off ") == std::string::npos)
        return result;
    std::string devices;
    for (unsigned i = 0; i < count(); ++i) {
        char arg[80];
        std::snprintf(arg, sizeof(arg), " virtio_mmio.device=4K@0x%x:%u",
                      unsigned(Base + i * Stride), irq(i));
        devices += arg;
    }
    result.insert(end == std::string::npos ? result.size() : end, devices);
#endif
    return result;
}

struct ApiDevices::Impl {
    Machine& vm;
    Memory ram, extra{};
#ifndef __x86_64__
    bool power_level = false;
    void update_power() {
        if (vm.power.irq() != power_level) {
            set_irq(PowerButton::Irq, vm.power.irq());
            power_level = vm.power.irq();
        }
    }
#endif
    Mapping maps[Max];
    struct Slot {
        std::unique_ptr<Device> device;
        std::string id;
        NetworkDevice* net = nullptr;
        bool level = false, disk = false, metadata = false;
    } slots[Max];
    unsigned n = 0;
    bool periodic = false;
    Balloon* balloon = nullptr;
    Hotplug* hotplug = nullptr;

    void set_rate(Device& d, const Fields& f, unsigned at) {
        auto r = rate(f, at);
        d.set_rate(r.bandwidth.size, r.bandwidth.refill_time, r.bandwidth.one_time_burst,
                   r.ops.size, r.ops.refill_time, r.ops.one_time_burst);
    }
    bool needs_poll() const {
        if (periodic) return true;
        for (unsigned i = 0; i < n; ++i)
            if (slots[i].device->rate_limited()) return true;
        return false;
    }
    Impl(Machine& machine, void* memory) : vm(machine),
        ram{static_cast<uint8_t*>(memory), RamBase, ApiDevices::memory_size()} {
        ram.opaque = this;
        ram.extra = [](void* obj, uint64_t addr, uint64_t len) {
            auto& r = static_cast<Impl*>(obj)->extra;
            return r.ram ? r.map(addr, len) : nullptr;
        };
        if (!count()) return;
        for (const auto& line : split(configuration(), '\n')) {
            auto f = split(line, '\x1f');
            auto u = [&](unsigned at) { return uint32_t(number(f.at(at))); };
            const auto& kind = f.at(0);
            auto& slot = slots[n];
            auto& device = slot.device;
            slot.id = f.at(1);
            if (kind == "disk") {
                auto* disk = new Block(ram, f.at(2).c_str(), u(3), u(4));
                device.reset(disk);
                check(disk->valid(), "cannot open block device");
                slot.disk = true;
                set_rate(*disk, f, 5);
            } else if (kind == "rng") {
                auto* rng = new Entropy(ram);
                device.reset(rng);
                check(rng->valid(), "entropy is unavailable");
                set_rate(*rng, f, 2);
            } else if (kind == "balloon") {
                BalloonConfig c{u(2), uint16_t(u(3)), bool(u(4)), bool(u(5)), bool(u(6))};
                balloon = new Balloon(ram, c);
                device.reset(balloon);
                periodic = true;
            } else if (kind == "memory") {
                maps[n].attach(vm, n, 4ull << 30, u(2) * MiB);
                extra = maps[n].region;
                hotplug = new Hotplug(ram, HotplugConfig{u(2),u(3),u(4)}, extra);
                device.reset(hotplug);
            } else if (kind == "pmem") {
                maps[n].attach(vm, n, (8ull + 2*n) << 30, 0, f.at(2).c_str(), u(3));
                device.reset(new Pmem(ram, maps[n]));
            } else if (kind == "vsock") {
                auto* vsock = new Vsock(ram, u(2), f.at(3));
                device.reset(vsock);
                check(vsock->valid(), "cannot bind vsock");
                periodic = true;
            } else if (kind == "net") {
                auto* net = new NetworkDevice(ram, f.at(2), f.at(3), u(4));
                device.reset(net);
                slot.net = net;
                const auto rx = rate(f, 5), tx = rate(f, 11);
                net->patch(&rx, &tx);
                slot.metadata = !f.at(17).empty();
                if (slot.metadata) net->mmds(f.at(17), u(18), u(19), f.at(20));
                periodic = true;
            } else throw std::runtime_error("unknown device class");
            ++n;
        }
    }
    void set_irq(unsigned line_number, bool level) {
#ifdef __linux__
        kvm_irq_level line{};
        line.irq = line_number;
#ifdef __aarch64__
        line.irq |= KVM_ARM_IRQ_TYPE_SPI << KVM_ARM_IRQ_TYPE_SHIFT;
#endif
        line.level = level;
        int rc;
        do rc = ioctl(vm.vm_fd(), KVM_IRQ_LINE, &line); while (rc == -1 && errno == EINTR);
        check(rc >= 0, "setting virtio IRQ failed");
#else
        check(hv_gic_set_spi(line_number, level) == HV_SUCCESS, "setting virtio IRQ failed");
#endif
    }
    void update(unsigned i) {
        auto& s = slots[i];
        const bool level = s.device->irq();
        if (level == s.level) return;
        set_irq(irq(i), level);
        s.level = level;
    }
    void snapshot(bool loading) {
        if (!n) return;
        const char* handle = std::getenv("TACHYON_DEVICE_STATE_FD");
        check(handle && *handle, "missing device snapshot descriptor");
        uint64_t fd = number(handle);
        check(fd > 2 && fd <= INT32_MAX, "invalid device snapshot descriptor");
        DeviceState state(int(fd), loading);
        state.match(ram.base);
        state.match(ram.size);
        state.match(n);
        for (unsigned i = 0; i < n; ++i) {
            auto& s = slots[i];
            state.match(s.id);
            state.match(irq(i));
            s.device->snapshot(state);
            // An active vsock may have completed an event buffer on save.
            // Publish its IRQ before the worker captures the interrupt chip.
            if (!loading) update(i);
        }
        state.finish();
        if (loading) {
            for (unsigned i = 0; i < n; ++i) update(i);
        }
    }
    std::string operation(const Fields& f) {
        const auto& op = f.at(0);
        if (op == "power") {
#ifdef __x86_64__
            if (!vm.keyboard.press()) return "-Keyboard buffer full";
            vm.keyboard_irq();
#else
            if (!vm.power.press()) return "-Power button is busy";
            update_power();
#endif
            return "+";
        }
        auto val = [&] { return uint32_t(number(f.at(1))); };
        if (op == "mmds") {
            NetworkDevice* interfaces[Max];
            unsigned count = 0;
            for (unsigned i = 0; i < n; ++i)
                if (slots[i].metadata) interfaces[count++] = slots[i].net;
            try {
                NetworkDevice::publish(interfaces, count, f.at(1));
            } catch (const std::exception&) {
                return "-Cannot update metadata";
            }
            return "+";
        }
        if (op == "disk" || op == "net") {
            for (unsigned i = 0; i < n; ++i) {
                auto& s = slots[i];
                if (s.id != f.at(1)) continue;
                if (op == "disk" && s.disk) {
                    if (!f.at(2).empty() && !s.device->replace(f.at(2).c_str()))
                        return "-Cannot replace the backing file";
                    set_rate(*s.device, f, 3);
                    return "+";
                }
                if (op != "net" || !s.net) continue;
                const auto rx = rate(f, 2), tx = rate(f, 8);
                s.net->patch(&rx, &tx);
                return "+";
            }
        }
        if (balloon) {
            if (op == "stats") {
                auto b = balloon->statistics();
                std::string out = "+" + std::to_string(b.target_pages) + " " +
                    std::to_string(b.actual_pages) + " " + std::to_string(b.host_cmd) + " " +
                    std::to_string(b.guest_cmd) + " " + std::to_string(b.valid);
                for (uint64_t value : b.values) out += " " + std::to_string(value);
                return out;
            }
            if (op == "balloon" && balloon->resize(val())) return "+";
            if (op == "interval" && balloon->set_interval(val())) return "+";
            if (op == "start" && balloon->start_hinting(val())) return "+";
            if (op == "stop" && balloon->stop_hinting()) return "+";
        }
        if (hotplug) {
            if (op == "memory" && hotplug->resize(val())) return "+";
            if (op == "hotplug") {
                auto s = hotplug->status();
                return "+" + std::to_string(s.plugged_size_mib) + " " + std::to_string(s.requested_size_mib);
            }
        }
        return "-Device rejected the operation or is unavailable";
    }
};

ApiDevices::ApiDevices(Machine& machine, void* memory) : impl(new Impl(machine, memory)) {
#ifndef __x86_64__
    sync_power();
#endif
}
#ifndef __x86_64__
void ApiDevices::sync_power() { impl->update_power(); }
#endif
ApiDevices::~ApiDevices() = default;
void ApiDevices::before_first_dma(void (*fn)(void*), void* context) {
    for (unsigned i = 0; i < impl->n; ++i)
        impl->slots[i].device->before_first_dma(fn, context);
}
void ApiDevices::save() { impl->snapshot(false); }
void ApiDevices::restore() { impl->snapshot(true); }
bool ApiDevices::needs_poll() const { return impl->needs_poll(); }
void ApiDevices::poll() {
    for (unsigned i = 0; i < impl->n; ++i) {
        impl->slots[i].device->poll();
        impl->update(i);
    }
}
bool ApiDevices::access(uint64_t address, void* data, unsigned len, bool write) {
#ifndef __x86_64__
    if (impl->vm.power.access(address, data, len, write)) {
        impl->update_power();
        return true;
    }
#endif
    const uint64_t delta = address - Base;
    if (delta >= impl->n * Stride || delta % Stride >= 4096) return false;
    const unsigned i = delta / Stride, off = delta % Stride;
    check((len == 1 || len == 2 || len == 4 || len == 8) && off + len <= 4096,
          "invalid virtio access");
    auto& device = *impl->slots[i].device;
    for (unsigned pos = 0; pos < len; pos += 4) {
        const auto width = len > 4 ? 4 : len;
        auto* p = static_cast<uint8_t*>(data) + pos;
        uint32_t value = 0;
        if (write) {
            std::memcpy(&value, p, width);
            device.write(off+pos, value, width);
        } else {
            value = device.read(off+pos, width);
            std::memcpy(p, &value, width);
        }
    }
    impl->update(i);
    return true;
}
std::string ApiDevices::control(const std::string& request) {
    auto response = impl->operation(split(request, '\x1f'));
    for (unsigned i = 0; i < impl->n; ++i) impl->update(i);
    return response;
}
} // namespace tachyon
