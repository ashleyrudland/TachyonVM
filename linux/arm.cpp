// Linux arm64, one PSCI vCPU, GICv3 and a serial console. The register ranges
// and migration order follow BloodVM's KVM backend (MIT, see LICENSES).
#if defined(__linux__) && defined(__aarch64__)
#include "arm.hpp"
#ifdef TACHYON_API
#include "../src/api_devices.hpp"
#endif

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <iterator>
#include <stdexcept>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace tachyon {
namespace {
constexpr uint32_t Format = 0x314d5241; // ARM1
constexpr uint64_t Core = KVM_REG_ARM64 | KVM_REG_SIZE_U64 | KVM_REG_ARM_CORE;
constexpr uint64_t Pc = Core | KVM_REG_ARM_CORE_REG(regs.pc);
constexpr uint64_t Pstate = Core | KVM_REG_ARM_CORE_REG(regs.pstate);
constexpr uint64_t X0 = Core | KVM_REG_ARM_CORE_REG(regs.regs[0]);
static_assert(Pc == Core + 64 && Pstate == Core + 66 && X0 == Core);

void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}
[[noreturn]] void fail(const char* what) {
    const auto error = errno;
    throw std::runtime_error(std::string(what) + ": " + std::strerror(error));
}
template<class Arg> int call(int fd, unsigned long op, Arg arg, const char* what) {
    int result;
    do { result = ioctl(fd, op, arg); } while (result == -1 && errno == EINTR);
    if (result == -1) fail(what);
    return result;
}
#define KVM(fd, op, arg) call(fd, op, arg, #op)

void reg(int cpu, bool write, uint64_t id, const void* value) {
    kvm_one_reg r{id, reinterpret_cast<uintptr_t>(value)};
    if (write) KVM(cpu, KVM_SET_ONE_REG, &r);
    else KVM(cpu, KVM_GET_ONE_REG, &r);
}

struct RegisterList {
    uint64_t n, ids[4096];
    explicit RegisterList(int fd) : n(std::size(ids)) {
        KVM(fd, KVM_GET_REG_LIST, this);
        require(n > 0 && n <= std::size(ids), "invalid KVM register list");
    }
};
static_assert(offsetof(RegisterList, ids) == offsetof(kvm_reg_list, reg));

unsigned words(uint64_t id) {
    const unsigned shift = (id & KVM_REG_SIZE_MASK) >> KVM_REG_SIZE_SHIFT;
    require(shift <= 8, "unsupported KVM register width");
    return shift <= 3 ? 1 : (1u << (shift - 3));
}
bool counter(uint64_t id) {
    // KVM's TIMER_CNT and TIMER_CVAL IDs have historically swapped encodings.
    return id == KVM_REG_ARM_TIMER_CNT || id == KVM_REG_ARM_PTIMER_CNT;
}

void attribute(int gic, bool write, uint32_t group, uint64_t id, const void* value) {
    kvm_device_attr a{0, group, id, reinterpret_cast<uintptr_t>(value)};
    if (write) KVM(gic, KVM_SET_DEVICE_ATTR, &a);
    else KVM(gic, KVM_GET_DEVICE_ATTR, &a);
}

// The distributor has 96 SPIs. All per-CPU attributes use MPIDR affinity 0.
// On a new GIC, enable, pending and active bits can be set without clearing.
struct Range { unsigned offset, bytes; };
constexpr Range dist[] = {
    {0,4}, {0x84,12}, {0x6100,768}, {0xc08,24}, {0x104,12},
    {0x204,12}, {0x304,12}, {0x420,96}
};
constexpr Range redist[] = {
    {0x14,4}, {0,4}, {0x10080,4}, {0x10c00,8}, {0x10100,4},
    {0x10200,4}, {0x10300,4}, {0x10400,32}
};
constexpr unsigned count(const auto& ranges) {
    unsigned total = 0;
    for (auto r : ranges) total += r.bytes / 4;
    return total;
}
static_assert(count(dist) == std::size(CpuState{}.distributor));
static_assert(count(redist) == std::size(CpuState{}.redistributor));

template<class State> void transfer_gic(int fd, bool write, State& state) {
    auto ranges = [&](uint32_t group, const auto& layout, auto& values) {
        unsigned i = 0;
        for (auto r : layout)
            for (unsigned n = 0; n < r.bytes; n += 4)
                attribute(fd, write, group, r.offset + n, &values[i++]);
    };
    ranges(KVM_DEV_ARM_VGIC_GRP_DIST_REGS, dist, state.distributor);
    ranges(KVM_DEV_ARM_VGIC_GRP_REDIST_REGS, redist, state.redistributor);
    // SRE, CTLR, IGRPEN0/1, PMR, BPR0/1 followed by active priority registers.
    constexpr unsigned icc[] = {0xc665, 0xc664, 0xc666, 0xc667, 0xc230, 0xc643, 0xc663};
    unsigned pos = 0;
    auto access = [&](unsigned id) {
        attribute(fd, write, KVM_DEV_ARM_VGIC_GRP_CPU_SYSREGS, id, &state.icc[pos++]);
    };
    for (auto id : icc) access(id);
    unsigned bits = ((state.icc[1] >> 8) & 7) + 1;
    unsigned groups = bits <= 5 ? 1 : bits == 6 ? 2 : 4;
    for (unsigned i = 0; i < groups; ++i) {
        access(0xc644 + i);
        access(0xc648 + i);
    }
}
} // namespace

Machine::Machine(void* ram) {
    try {
        kvm_ = open("/dev/kvm", O_RDWR | O_CLOEXEC);
        if (kvm_ < 0) fail("open /dev/kvm");
        require(KVM(kvm_, KVM_GET_API_VERSION, 0) == KVM_API_VERSION, "KVM API mismatch");
        require(KVM(kvm_, KVM_CHECK_EXTENSION, KVM_CAP_IMMEDIATE_EXIT), "missing immediate_exit");
        vm_ = KVM(kvm_, KVM_CREATE_VM, 0);
        kvm_userspace_memory_region memory{0, 0, RamBase, RamSize, reinterpret_cast<uintptr_t>(ram)};
        KVM(vm_, KVM_SET_USER_MEMORY_REGION, &memory);
        kvm_create_device dev{KVM_DEV_TYPE_ARM_VGIC_V3, 0, 0};
        KVM(vm_, KVM_CREATE_DEVICE, &dev);
        gic_ = dev.fd;
        cpu_ = KVM(vm_, KVM_CREATE_VCPU, 0);
        run_bytes_ = KVM(kvm_, KVM_GET_VCPU_MMAP_SIZE, 0);
        require(run_bytes_ >= sizeof(kvm_run), "small KVM vCPU mapping");
        run_ = static_cast<kvm_run*>(mmap(nullptr, run_bytes_, PROT_READ | PROT_WRITE, MAP_SHARED, cpu_, 0));
        if (run_ == MAP_FAILED) fail("map KVM vCPU");
        kvm_vcpu_init init{};
        KVM(vm_, KVM_ARM_PREFERRED_TARGET, &init);
        init.features[0] |= 1u << KVM_ARM_VCPU_PSCI_0_2;
        KVM(cpu_, KVM_ARM_VCPU_INIT, &init);
        // Configure after vCPU creation. KVM sizes the redistributor array here.
        attribute(gic_, true, KVM_DEV_ARM_VGIC_GRP_ADDR, KVM_VGIC_V3_ADDR_TYPE_DIST, &GicDist);
        attribute(gic_, true, KVM_DEV_ARM_VGIC_GRP_ADDR, KVM_VGIC_V3_ADDR_TYPE_REDIST, &GicRedist);
        uint32_t irqs = 128;
        attribute(gic_, true, KVM_DEV_ARM_VGIC_GRP_NR_IRQS, 0, &irqs);
        attribute(gic_, true, KVM_DEV_ARM_VGIC_GRP_CTRL, KVM_DEV_ARM_VGIC_CTRL_INIT, nullptr);
        uart_.divisor = 12;
        uart_.lcr = 3;
        uart_.mcr = 8;
    } catch (...) { release(); throw; }
}

void Machine::release() {
    if (run_ && run_ != MAP_FAILED) munmap(run_, run_bytes_);
    if (cpu_ >= 0) close(cpu_);
    if (gic_ >= 0) close(gic_);
    if (vm_ >= 0) close(vm_);
    if (kvm_ >= 0) close(kvm_);
}
Machine::~Machine() { release(); }

void Machine::boot(uint64_t pc, uint64_t params) {
    uint64_t pstate = 0x3c5; // EL1h with asynchronous exceptions masked.
    reg(cpu_, true, Pstate, &pstate);
    reg(cpu_, true, Pc, &pc);
    reg(cpu_, true, X0, &params);
}

void Machine::save(CpuState& s) {
    // A KVM MMIO exit is committed only on the next KVM_RUN. Complete a
    // pending serial write without allowing another guest instruction.
    if (io_pending_) {
        run_->immediate_exit = 1;
        int status = ioctl(cpu_, KVM_RUN, 0);
        run_->immediate_exit = 0;
        require(status == -1 && errno == EINTR, "could not complete ARM MMIO");
        io_pending_ = false;
    }
    std::memset(&s, 0, sizeof(s));
    s.format = Format;
    s.serial = uart_;
#ifdef TACHYON_API
    s.power = power;
#endif
    KVM(cpu_, KVM_GET_MP_STATE, &s.mp);
    KVM(cpu_, KVM_GET_VCPU_EVENTS, &s.events);
    RegisterList list(cpu_);
    for (unsigned i = 0; i < list.n; ++i) {
        auto id = list.ids[i];
        const unsigned n = words(id);
        require(s.words + n + 1 <= std::size(s.registers), "too many ARM register bytes");
        s.registers[s.words++] = id;
        reg(cpu_, false, id, &s.registers[s.words]);
        s.words += n;
    }
    transfer_gic(gic_, false, s);
}

void Machine::restore(const CpuState& s) {
    require(s.format == Format && s.words <= std::size(s.registers), "incompatible ARM snapshot");
    require(s.serial.head < sizeof(uart_.fifo) && s.serial.count <= sizeof(uart_.fifo),
            "invalid ARM UART state");
    RegisterList list(cpu_);
    unsigned pos = 0;
    for (unsigned i = 0; i < list.n; ++i) {
        require(pos < s.words && s.registers[pos] == list.ids[i], "incompatible ARM register list");
        const auto id = s.registers[pos++];
        const auto n = words(id);
        require(n <= s.words - pos, "truncated ARM register");
        if (!counter(id)) reg(cpu_, true, id, &s.registers[pos]);
        pos += n;
    }
    require(pos == s.words, "excess ARM register data");
    KVM(cpu_, KVM_SET_VCPU_EVENTS, &s.events);
    KVM(cpu_, KVM_SET_MP_STATE, &s.mp);
    transfer_gic(gic_, true, s);
    uart_ = s.serial;
#ifdef TACHYON_API
    require(s.power.valid(), "invalid power button state");
    power = s.power;
    if (devices) devices->sync_power();
#endif
    // Restore virtual and physical time last, freezing the offline interval.
    for (unsigned i = 0; i < s.words;) {
        auto id = s.registers[i++];
        if (counter(id)) reg(cpu_, true, id, &s.registers[i]);
        i += words(id);
    }
}

void Machine::pulse() {
    kvm_irq_level line{};
    line.irq = (KVM_ARM_IRQ_TYPE_SPI << KVM_ARM_IRQ_TYPE_SHIFT) | UartSpi;
    line.level = 1;
    KVM(vm_, KVM_IRQ_LINE, &line);
    line.level = 0;
    KVM(vm_, KVM_IRQ_LINE, &line);
}

#include "kvm_uart.inc"

int Machine::run() {
    for (;;) {
        int status = ioctl(cpu_, KVM_RUN, 0);
        io_pending_ = false;
        if (status == -1) {
            if (errno == EINTR || errno == EAGAIN) return -1;
            fail("KVM_RUN");
        }
        switch (run_->exit_reason) {
        case KVM_EXIT_MMIO: {
            io_pending_ = true;
#ifdef TACHYON_API
            auto& mmio = run_->mmio;
            if (devices && devices->access(mmio.phys_addr, mmio.data, mmio.len, mmio.is_write))
                break;
#endif
            const auto offset = run_->mmio.phys_addr - UartBase;
            require(offset < 8 && run_->mmio.len == 1, "unexpected ARM MMIO exit");
            if (run_->mmio.is_write) {
                int ch = write_uart(offset, run_->mmio.data[0]);
                if (ch >= 0) return ch;
            } else run_->mmio.data[0] = read_uart(offset);
            break;
        }
        case KVM_EXIT_INTR: return -1;
        case KVM_EXIT_SYSTEM_EVENT:
            if (run_->system_event.type == KVM_SYSTEM_EVENT_RESET ||
                run_->system_event.type == KVM_SYSTEM_EVENT_SHUTDOWN) return -2;
            throw std::runtime_error("unexpected ARM system event");
        default:
            throw std::runtime_error("unexpected ARM KVM exit " + std::to_string(run_->exit_reason));
        }
    }
}
} // namespace tachyon
#endif
