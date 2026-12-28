// ARM64 register selection and 16550 behaviour adapted from BloodVM (MIT).
#include "hvf.hpp"
#ifdef TACHYON_API
#include "../src/api_devices.hpp"
#include "boot.hpp"
#include <condition_variable>
#include <thread>
#include <cstdlib>
#endif

#include <Hypervisor/Hypervisor.h>
#include <mach/mach_time.h>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <stdexcept>

namespace tachyon {
namespace {

void check(hv_return_t result, const char* call) {
    if (result == HV_SUCCESS) return;
    char message[256];
    std::snprintf(message, sizeof(message), "%s failed (HVF 0x%x)", call, unsigned(result));
    throw std::runtime_error(message);
}
#define HV(call) check((call), #call)

// The GIC state does not contain its CPU interface. Save that separately.
constexpr hv_gic_icc_reg_t icc_regs[] = {
    HV_GIC_ICC_REG_SRE_EL1, HV_GIC_ICC_REG_CTLR_EL1, HV_GIC_ICC_REG_PMR_EL1,
    HV_GIC_ICC_REG_BPR0_EL1, HV_GIC_ICC_REG_BPR1_EL1, HV_GIC_ICC_REG_AP0R0_EL1,
    HV_GIC_ICC_REG_AP1R0_EL1, HV_GIC_ICC_REG_IGRPEN0_EL1, HV_GIC_ICC_REG_IGRPEN1_EL1
};
constexpr hv_sys_reg_t sys_regs[] = {
    HV_SYS_REG_MDCCINT_EL1, HV_SYS_REG_MDSCR_EL1,
    HV_SYS_REG_SCTLR_EL1, HV_SYS_REG_ACTLR_EL1, HV_SYS_REG_CPACR_EL1,
    HV_SYS_REG_TTBR0_EL1, HV_SYS_REG_TTBR1_EL1, HV_SYS_REG_TCR_EL1,
    HV_SYS_REG_APIAKEYLO_EL1, HV_SYS_REG_APIAKEYHI_EL1,
    HV_SYS_REG_APIBKEYLO_EL1, HV_SYS_REG_APIBKEYHI_EL1,
    HV_SYS_REG_APDAKEYLO_EL1, HV_SYS_REG_APDAKEYHI_EL1,
    HV_SYS_REG_APDBKEYLO_EL1, HV_SYS_REG_APDBKEYHI_EL1,
    HV_SYS_REG_APGAKEYLO_EL1, HV_SYS_REG_APGAKEYHI_EL1,
    HV_SYS_REG_SPSR_EL1, HV_SYS_REG_ELR_EL1, HV_SYS_REG_SP_EL0, HV_SYS_REG_SP_EL1,
    HV_SYS_REG_AFSR0_EL1, HV_SYS_REG_AFSR1_EL1, HV_SYS_REG_ESR_EL1,
    HV_SYS_REG_FAR_EL1, HV_SYS_REG_PAR_EL1, HV_SYS_REG_MAIR_EL1, HV_SYS_REG_AMAIR_EL1,
    HV_SYS_REG_VBAR_EL1, HV_SYS_REG_CONTEXTIDR_EL1, HV_SYS_REG_TPIDR_EL1,
    HV_SYS_REG_CNTKCTL_EL1, HV_SYS_REG_CSSELR_EL1, HV_SYS_REG_TPIDR_EL0,
    HV_SYS_REG_TPIDRRO_EL0, HV_SYS_REG_CNTV_CVAL_EL0, HV_SYS_REG_CNTV_CTL_EL0
};
static_assert(std::size(sys_regs) + 16 * 4 == std::size(CpuState{}.sys));
static_assert(std::size(icc_regs) == std::size(CpuState{}.icc));

hv_sys_reg_t sys_reg(unsigned i) {
    if (i < std::size(sys_regs)) return sys_regs[i];
    i -= std::size(sys_regs);
    // BVR, BCR, WVR, WCR for each of the 16 breakpoint/watchpoint indices.
    return hv_sys_reg_t(HV_SYS_REG_DBGBVR0_EL1 + (i / 4) * 8 + i % 4);
}

// Snapshot the writable GICv3 registers directly. hv_gic_state_create also
// serializes all unused redistributors. The UART uses pulses and the API
// devices reassert their level-triggered lines when restored.
// Restore onto a fresh controller, setting enables and CTLR last.
struct Range { unsigned base, count, stride = 4; };
constexpr Range dist[] = {
    {HV_GIC_DISTRIBUTOR_REG_GICD_IGROUPR1, 31},
    {HV_GIC_DISTRIBUTOR_REG_GICD_IPRIORITYR8, 247},
    {HV_GIC_DISTRIBUTOR_REG_GICD_ICFGR2, 62},
    {HV_GIC_DISTRIBUTOR_REG_GICD_IROUTER32, 988, 8},
    {HV_GIC_DISTRIBUTOR_REG_GICD_ISACTIVER1, 31},
    {HV_GIC_DISTRIBUTOR_REG_GICD_ISPENDR1, 31},
    {HV_GIC_DISTRIBUTOR_REG_GICD_ISENABLER1, 31},
    {HV_GIC_DISTRIBUTOR_REG_GICD_CTLR, 1}
};
constexpr Range redist[] = {
    {HV_GIC_REDISTRIBUTOR_REG_GICR_IGROUPR0, 1},
    {HV_GIC_REDISTRIBUTOR_REG_GICR_IPRIORITYR0, 8},
    {HV_GIC_REDISTRIBUTOR_REG_GICR_ICFGR0, 2},
    {HV_GIC_REDISTRIBUTOR_REG_GICR_ISACTIVER0, 1},
    {HV_GIC_REDISTRIBUTOR_REG_GICR_ISPENDR0, 1},
    {HV_GIC_REDISTRIBUTOR_REG_GICR_ISENABLER0, 1}
};
constexpr unsigned count_regs(const auto& ranges) {
    unsigned n = 0;
    for (auto r : ranges) n += r.count;
    return n;
}
static_assert(count_regs(dist) == std::size(CpuState{}.distributor));
static_assert(count_regs(redist) == std::size(CpuState{}.redistributor));

void each_reg(const auto& ranges, auto access) {
    unsigned index = 0;
    for (auto r : ranges)
        for (unsigned j = 0; j < r.count; ++j)
            access(r.base + j * r.stride, index++);
}

void pulse_uart() {
    HV(hv_gic_set_spi(UartSpi, true));
    HV(hv_gic_set_spi(UartSpi, false));
}

#ifdef TACHYON_API
void save_core(hv_vcpu_t id_, CoreState& s) {
    HV(hv_vcpu_get_vtimer_offset(id_, &s.offset));
    for (unsigned i = 0; i < std::size(s.reg); i++)
        HV(hv_vcpu_get_reg(id_, hv_reg_t(i), &s.reg[i]));
    for (unsigned i = 0; i < std::size(s.simd); i++) {
        hv_simd_fp_uchar16_t q;
        HV(hv_vcpu_get_simd_fp_reg(id_, hv_simd_fp_reg_t(i), &q));
        std::memcpy(s.simd[i], &q, sizeof(q));
    }
    for (unsigned i = 0; i < std::size(s.sys); i++)
        HV(hv_vcpu_get_sys_reg(id_, sys_reg(i), &s.sys[i]));
    for (unsigned i = 0; i < std::size(icc_regs); i++)
        HV(hv_gic_get_icc_reg(id_, icc_regs[i], &s.icc[i]));
    each_reg(redist, [&](unsigned reg, unsigned i) {
        HV(hv_gic_get_redistributor_reg(id_, hv_gic_redistributor_reg_t(reg), &s.redistributor[i]));
    });
}

void restore_core(hv_vcpu_t id_, const CoreState& s, uint64_t delta) {
    each_reg(redist, [&](unsigned reg, unsigned i) {
        HV(hv_gic_set_redistributor_reg(id_, hv_gic_redistributor_reg_t(reg), s.redistributor[i]));
    });
    for (unsigned i = 0; i < std::size(s.reg); i++)
        HV(hv_vcpu_set_reg(id_, hv_reg_t(i), s.reg[i]));
    for (unsigned i = 0; i < std::size(s.simd); i++) {
        hv_simd_fp_uchar16_t q;
        std::memcpy(&q, s.simd[i], sizeof(q));
        HV(hv_vcpu_set_simd_fp_reg(id_, hv_simd_fp_reg_t(i), q));
    }
    for (unsigned i = 0; i < std::size(s.sys); i++)
        HV(hv_vcpu_set_sys_reg(id_, sys_reg(i), s.sys[i]));
    for (unsigned i = 0; i < std::size(icc_regs); i++)
        HV(hv_gic_set_icc_reg(id_, icc_regs[i], s.icc[i]));
    HV(hv_vcpu_set_vtimer_offset(id_, s.offset + delta));
}
#endif

} // namespace

#ifdef TACHYON_API
// HVF register operations are thread-affine. Each secondary owns its handle
// from creation through destruction. Only the primary controls the shared GIC
// distributor; requests below execute the per-core work on the owning thread.
struct Machine::Team {
    enum Phase : uint32_t { Off, Started, Starting };
    struct Core {
        std::thread thread;
        uint64_t id{}, entry{}, context{};
        hv_vcpu_exit_t* info{};
        Phase phase = Off;
        bool running = false;
        CoreState* save = nullptr;
        const CoreState* restore = nullptr;
    } core[8];
    Machine& vm;
    const unsigned count = arm_vcpu_count();
    std::condition_variable wake;
    bool enabled = false, quit = false;
    uint64_t clock_delta = 0;

    explicit Team(Machine& machine) : vm(machine) {}

    void init() {
        core[0].id = vm.id_;
        core[0].info = static_cast<hv_vcpu_exit_t*>(vm.exit_);
        core[0].phase = Started;
        // Allocation order determines the redistributor frame and MPIDR.
        std::unique_lock lock(vm.io);
        for (unsigned i = 1; i < count; ++i) {
            core[i].thread = std::thread(&Team::secondary, this, i);
            wake.wait(lock, [&] { return core[i].info != nullptr; });
        }
    }

    void secondary(unsigned i) try {
        auto& c = core[i];
        std::unique_lock lock(vm.io);
        HV(hv_vcpu_create(&c.id, &c.info, nullptr));
        HV(hv_vcpu_set_sys_reg(c.id, HV_SYS_REG_MPIDR_EL1, 0x80000000u | i));
        uint64_t features;
        HV(hv_vcpu_get_sys_reg(c.id, HV_SYS_REG_ID_AA64PFR1_EL1, &features));
        HV(hv_vcpu_set_sys_reg(c.id, HV_SYS_REG_ID_AA64PFR1_EL1, features & ~(0xfull << 24)));
        uint64_t reset_sctlr;
        HV(hv_vcpu_get_sys_reg(c.id, HV_SYS_REG_SCTLR_EL1, &reset_sctlr));
        for (;;) {
            c.running = false;
            wake.notify_all();
            wake.wait(lock, [&] {
                return quit || c.save || c.restore || (enabled && c.phase != Off);
            });
            if (quit) break;
            if (c.save) {
                save_core(c.id, *c.save);
                c.save->phase = c.phase;
                c.save->entry = c.entry;
                c.save->context = c.context;
                c.save = nullptr;
            } else if (c.restore) {
                restore_core(c.id, *c.restore, clock_delta);
                c.phase = Phase(c.restore->phase);
                c.entry = c.restore->entry;
                c.context = c.restore->context;
                c.restore = nullptr;
            } else {
                if (c.phase == Starting) {
                    HV(hv_vcpu_set_sys_reg(c.id, HV_SYS_REG_SCTLR_EL1, reset_sctlr));
                    HV(hv_vcpu_set_reg(c.id, HV_REG_CPSR, 0x3c5));
                    HV(hv_vcpu_set_reg(c.id, HV_REG_PC, c.entry));
                    HV(hv_vcpu_set_reg(c.id, HV_REG_X0, c.context));
                    c.phase = Started;
                }
                c.running = true;
                lock.unlock();
                if (vm.run_core(i) == -2) throw std::runtime_error("guest shut down");
                lock.lock();
            }
        }
        HV(hv_vcpu_destroy(c.id));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "secondary vcpu %u: %s\n", i, e.what());
        std::_Exit(1);
    }

    void checkpoint(CpuState* dest, const CpuState* src) {
        std::unique_lock lock(vm.io);
        if (enabled) throw std::runtime_error("secondary CPUs must be paused");
        for (unsigned i = 1; i < count; ++i) {
            if (dest) core[i].save = &dest->peers[i-1];
            if (src) core[i].restore = &src->peers[i-1];
        }
        wake.notify_all();
        wake.wait(lock, [&] {
            for (unsigned i = 1; i < count; ++i)
                if (core[i].save || core[i].restore) return false;
            return true;
        });
    }

    void pause() {
        std::unique_lock lock(vm.io);
        enabled = false;
        for (;;) {
            uint64_t ids[7];
            unsigned n = 0;
            for (unsigned i = 1; i < count; ++i)
                if (core[i].running) ids[n++] = core[i].id;
            if (!n) return;
            // An exit can race an entry. Keep requesting exits until every
            // owner has completed its pending MMIO and parked under the lock.
            HV(hv_vcpus_exit(ids, n));
            wake.wait_for(lock, std::chrono::milliseconds(2));
        }
    }

    ~Team() {
        pause();
        {
            std::lock_guard lock(vm.io);
            quit = true;
            wake.notify_all();
        }
        for (auto& c : core) if (c.thread.joinable()) c.thread.join();
    }
};

unsigned Machine::cpus() const { return team_->count; }
void Machine::pause_peers() { team_->pause(); }
void Machine::resume_peers() {
    std::lock_guard lock(io);
    team_->enabled = true;
    team_->wake.notify_all();
}
#endif

Machine::Machine(void* ram)
#ifdef TACHYON_API
    : ram_bytes_(ApiDevices::memory_size())
#endif
{
    HV(hv_vm_create(nullptr));
    bool created = false;
    try {
        // The snapshot buffer has fixed capacity. Only the configured
        // prefix is guest RAM, even when the guest ignores its device tree.
        HV(hv_vm_map(ram, RamBase, ram_bytes_, HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC));
        auto gic = hv_gic_config_create();
        if (!gic) throw std::runtime_error("cannot create GIC configuration");
        auto status = hv_gic_config_set_distributor_base(gic, GicDist);
        if (!status) status = hv_gic_config_set_redistributor_base(gic, GicRedist);
        if (!status) status = hv_gic_create(gic);
        os_release(gic);
        check(status, "create GIC");
        hv_vcpu_exit_t* info;
        HV(hv_vcpu_create(&id_, &info, nullptr));
        created = true;
        exit_ = info;
        HV(hv_vcpu_set_sys_reg(id_, HV_SYS_REG_MPIDR_EL1, 0x80000000));
        // This machine saves Q registers only. Hide SME from Linux.
        uint64_t features;
        HV(hv_vcpu_get_sys_reg(id_, HV_SYS_REG_ID_AA64PFR1_EL1, &features));
        HV(hv_vcpu_set_sys_reg(id_, HV_SYS_REG_ID_AA64PFR1_EL1, features & ~(0xfull << 24)));
#ifdef TACHYON_API
        team_ = std::make_unique<Team>(*this);
        team_->init();
#endif
    } catch (...) {
#ifdef TACHYON_API
        team_.reset();
#endif
        if (created) hv_vcpu_destroy(id_);
        hv_vm_destroy();
        throw;
    }
    uart_.divisor = 12;
    uart_.lcr = 3;
    uart_.mcr = 8;
}

Machine::~Machine() {
#ifdef TACHYON_API
    team_.reset();
#endif
    hv_vcpu_destroy(id_);
    hv_vm_destroy();
}

void Machine::boot(uint64_t pc, uint64_t dtb) {
    HV(hv_vcpu_set_reg(id_, HV_REG_CPSR, 0x3c5)); // EL1h, DAIF masked
    HV(hv_vcpu_set_reg(id_, HV_REG_PC, pc));
    HV(hv_vcpu_set_reg(id_, HV_REG_X0, dtb));
}

#ifdef TACHYON_API
void Machine::save(CpuState& s) {
    std::memset(&s, 0, sizeof(s));
    s.ticks = mach_absolute_time();
    s.count = cpus();
    s.memory_mib = unsigned(ram_bytes_ >> 20);
    s.phase = Team::Started;
    save_core(id_, s);
    team_->checkpoint(&s, nullptr);
    each_reg(dist, [&](unsigned reg, unsigned i) {
        HV(hv_gic_get_distributor_reg(hv_gic_distributor_reg_t(reg), &s.distributor[i]));
    });
    s.serial = uart_;
    s.power = power;
}

void Machine::restore(const CpuState& s) {
    if (s.count != cpus() || s.memory_mib != ram_bytes_ >> 20 ||
        s.phase != Team::Started || !s.power.valid() ||
        s.serial.head >= sizeof(uart_.fifo) || s.serial.count > sizeof(uart_.fifo))
        throw std::runtime_error("invalid CPU count, RAM size or device state");
    for (unsigned i = 1; i < s.count; ++i)
        if (s.peers[i-1].phase > Team::Starting) throw std::runtime_error("invalid vCPU state");
    // A common delta preserves relative guest time across the whole cluster.
    team_->clock_delta = mach_absolute_time() - s.ticks;
    restore_core(id_, s, team_->clock_delta);
    team_->checkpoint(nullptr, &s);
    each_reg(dist, [&](unsigned reg, unsigned i) {
        HV(hv_gic_set_distributor_reg(hv_gic_distributor_reg_t(reg), s.distributor[i]));
    });
    uart_ = s.serial;
    power = s.power;
    if (devices) devices->sync_power();
}
#else
void Machine::save(CpuState& s) {
    std::memset(&s, 0, sizeof(s));
    s.ticks = mach_absolute_time();
    HV(hv_vcpu_get_vtimer_offset(id_, &s.offset));
    for (unsigned i = 0; i < std::size(s.reg); i++)
        HV(hv_vcpu_get_reg(id_, hv_reg_t(i), &s.reg[i]));
    for (unsigned i = 0; i < std::size(s.simd); i++) {
        hv_simd_fp_uchar16_t q;
        HV(hv_vcpu_get_simd_fp_reg(id_, hv_simd_fp_reg_t(i), &q));
        std::memcpy(s.simd[i], &q, sizeof(q));
    }
    for (unsigned i = 0; i < std::size(s.sys); i++)
        HV(hv_vcpu_get_sys_reg(id_, sys_reg(i), &s.sys[i]));
    for (unsigned i = 0; i < std::size(icc_regs); i++)
        HV(hv_gic_get_icc_reg(id_, icc_regs[i], &s.icc[i]));
    each_reg(dist, [&](unsigned reg, unsigned i) {
        HV(hv_gic_get_distributor_reg(hv_gic_distributor_reg_t(reg), &s.distributor[i]));
    });
    each_reg(redist, [&](unsigned reg, unsigned i) {
        HV(hv_gic_get_redistributor_reg(id_, hv_gic_redistributor_reg_t(reg), &s.redistributor[i]));
    });
    s.serial = uart_;
}

void Machine::restore(const CpuState& s) {
    if (s.serial.head >= sizeof(uart_.fifo) || s.serial.count > sizeof(uart_.fifo))
        throw std::runtime_error("invalid device state");
    each_reg(redist, [&](unsigned reg, unsigned i) {
        HV(hv_gic_set_redistributor_reg(id_, hv_gic_redistributor_reg_t(reg), s.redistributor[i]));
    });
    each_reg(dist, [&](unsigned reg, unsigned i) {
        HV(hv_gic_set_distributor_reg(hv_gic_distributor_reg_t(reg), s.distributor[i]));
    });
    for (unsigned i = 0; i < std::size(s.reg); i++)
        HV(hv_vcpu_set_reg(id_, hv_reg_t(i), s.reg[i]));
    for (unsigned i = 0; i < std::size(s.simd); i++) {
        hv_simd_fp_uchar16_t q;
        std::memcpy(&q, s.simd[i], sizeof(q));
        HV(hv_vcpu_set_simd_fp_reg(id_, hv_simd_fp_reg_t(i), q));
    }
    for (unsigned i = 0; i < std::size(s.sys); i++)
        HV(hv_vcpu_set_sys_reg(id_, sys_reg(i), s.sys[i]));
    for (unsigned i = 0; i < std::size(icc_regs); i++)
        HV(hv_gic_set_icc_reg(id_, icc_regs[i], s.icc[i]));
    uart_ = s.serial;
    // Restore freezes the virtual clock across the clone's offline interval.
    // The original running VM never has its counter adjusted during a snapshot.
    HV(hv_vcpu_set_vtimer_offset(id_, s.offset + mach_absolute_time() - s.ticks));
}

#endif

void Machine::kick() {
    auto target = id_;
    HV(hv_vcpus_exit(&target, 1));
}

void Machine::send(unsigned char ch) {
    auto& u = uart_;
    if (u.count == sizeof(u.fifo)) throw std::runtime_error("serial FIFO full");
    u.fifo[(u.head + u.count++) % sizeof(u.fifo)] = ch;
    if (u.ier & 1) pulse_uart();
}

int Machine::write_uart(unsigned offset, uint8_t value) {
    auto& u = uart_;
    if ((u.lcr & 0x80) && offset < 2) {
        if (!offset) u.divisor = (u.divisor & 0xff00) | value;
        else u.divisor = (u.divisor & 0xff) | (value << 8);
    } else switch (offset) {
    case 0:
        if (u.mcr & 0x10) {
            if (u.count < sizeof(u.fifo)) send(value);
            break;
        }
        if (u.ier & 2) { u.tx_pending = 1; pulse_uart(); }
        return value;
    case 1: {
        const uint8_t enabled = value & ~u.ier;
        u.ier = value & 15;
        if (!(u.ier & 2)) u.tx_pending = 0;
        if (enabled & 2) { u.tx_pending = 1; pulse_uart(); }
        if ((enabled & 1) && u.count) pulse_uart();
        break;
    }
    case 2: if (value & 2) u.head = u.count = 0; break;
    case 3: u.lcr = value; break;
    case 4: u.mcr = value; break;
    case 7: u.scratch = value; break;
    }
    return -1;
}

uint8_t Machine::read_uart(unsigned offset) {
    auto& u = uart_;
    if ((u.lcr & 0x80) && offset < 2) return u.divisor >> (offset * 8);
    switch (offset) {
    case 0: {
        if (!u.count) return 0;
        const auto ch = u.fifo[u.head];
        u.head = (u.head + 1) % sizeof(u.fifo);
        if (--u.count && (u.ier & 1)) pulse_uart();
        return ch;
    }
    case 1: return u.ier;
    case 2:
        if ((u.ier & 1) && u.count) return 0xc4;
        if (u.tx_pending) { u.tx_pending = 0; return 0xc2; }
        return 0xc1;
    case 3: return u.lcr;
    case 4: return u.mcr;
    case 5: return 0x60 | (u.count != 0);
    case 6:
        if (u.mcr & 0x10)
            return ((u.mcr & 12) << 4) | ((u.mcr & 2) << 3) | ((u.mcr & 1) << 5);
        return 0xb0;
    case 7: return u.scratch;
    default: return 0;
    }
}

#ifdef TACHYON_API
int Machine::run() { return run_core(0); }
int Machine::run_core(unsigned index) {
    auto& core = team_->core[index];
    const auto id_ = core.id;
    auto* info = core.info;
#else
int Machine::run() {
    auto* info = static_cast<hv_vcpu_exit_t*>(exit_);
#endif
    auto read = [&](hv_reg_t reg) {
        uint64_t val;
        HV(hv_vcpu_get_reg(id_, reg, &val));
        return val;
    };
    auto skip = [&] { HV(hv_vcpu_set_reg(id_, HV_REG_PC, read(HV_REG_PC) + 4)); };
    for (;;) {
        HV(hv_vcpu_run(id_));
        if (info->reason == HV_EXIT_REASON_CANCELED) return -1;
        if (info->reason != HV_EXIT_REASON_EXCEPTION)
            throw std::runtime_error("unexpected HVF exit");
#ifdef TACHYON_API
        std::lock_guard lock(io);
#endif
        const auto esr = info->exception.syndrome;
        const auto ec = (esr >> 26) & 63;
        if (page_fault && (ec == 0x20 || ec == 0x24) &&
            info->exception.physical_address - RamBase < ram_bytes_) {
            page_fault(info->exception.physical_address, opaque);
            continue;
        }
        if (ec == 0x24) { // stage 2 data abort
            const auto addr = info->exception.physical_address;
            const bool store = esr & (1u << 6);
            if (store && addr - RamBase < ram_bytes_ && write_fault) {
                write_fault(addr, opaque);
                continue;  // retry the trapped instruction
            }
#ifdef TACHYON_API
            if (devices && (esr & (1u << 24)) && addr - ApiDevices::Base <
                    ApiDevices::Stride * ApiDevices::Max) {
                const unsigned rt = (esr >> 16) & 31;
                const unsigned len = 1u << ((esr >> 22) & 3);
                uint64_t value = store && rt != 31 ? read(hv_reg_t(rt)) : 0;
                if (devices->access(addr, &value, len, store)) {
                    if (!store && rt != 31) HV(hv_vcpu_set_reg(id_, hv_reg_t(rt), value));
                    skip();
                    continue;
                }
            }
#endif
#ifdef TACHYON_IO
            // Loads hit the device's read-only register page directly.
            if (store && addr - DeviceBase < 4096 && device_store &&
                (esr & (1u << 24)) && ((esr >> 22) & 3) == 2) {
                const unsigned rt = (esr >> 16) & 31;
                device_store(addr - DeviceBase, rt == 31 ? 0 : read(hv_reg_t(rt)), opaque);
                skip();
                continue;
            }
#endif
            if (!(esr & (1u << 24)) || addr - UartBase >= 4096)
                throw std::runtime_error("unexpected guest data abort");
            const unsigned rt = (esr >> 16) & 31;
            skip();
            if (store) {
                int byte = write_uart(addr - UartBase, rt == 31 ? 0 : read(hv_reg_t(rt)));
#ifdef TACHYON_API
                if (byte >= 0 && serial_out) {
                    serial_out(static_cast<char>(byte));
                    return -1;
                }
#endif
                if (byte >= 0) return byte;
            } else {
                uint64_t val = read_uart(addr - UartBase);
                if ((esr & (1u << 21)) && !(esr & (3u << 22)) && (val & 128)) {
                    val |= ~uint64_t(255);
                    if (!(esr & (1u << 15))) val &= 0xffffffff;
                }
                if (rt != 31) HV(hv_vcpu_set_reg(id_, hv_reg_t(rt), val));
            }
        } else if (ec == 1) { // WFx
            skip();
        } else if (ec == 0x16 || ec == 0x17) { // PSCI over HVC or SMC
            if (ec == 0x17) skip();
            uint64_t answer = ~uint64_t(0); // PSCI_NOT_SUPPORTED
            switch (read(HV_REG_X0)) {
            case 0x84000000: answer = 0x10000; break; // PSCI 1.0
            case 0x84000006: answer = 2; break;       // no migration
#ifdef TACHYON_API
            case 0xc4000003: case 0x84000003: { // CPU_ON
                const uint64_t target = read(HV_REG_X1), entry = read(HV_REG_X2);
                if (target >= cpus()) { answer = -2; break; }
                auto& other = team_->core[target];
                if (other.phase != Team::Off) {
                    answer = other.phase == Team::Starting ? -5 : -4;
                } else if ((entry & 3) || entry - RamBase >= ram_bytes_) {
                    answer = -9;
                } else {
                    other.entry = entry;
                    other.context = read(HV_REG_X3);
                    other.phase = Team::Starting;
                    team_->wake.notify_all();
                    answer = 0;
                }
                break;
            }
            case 0xc4000004: case 0x84000004: { // AFFINITY_INFO
                const uint64_t target = read(HV_REG_X1);
                if (target >= cpus()) answer = -2;
                else if (read(HV_REG_X2)) answer = 0;
                else {
                    auto phase = team_->core[target].phase;
                    answer = phase == Team::Off ? 1 : phase == Team::Starting ? 2 : 0;
                }
                break;
            }
            case 0x84000002:
                if (!index) { answer = -3; break; }
                core.phase = Team::Off;
                return -1;
            case 0x84000008: case 0x84000009: return -2;
#else
            case 0xc4000004: answer = 1; break;       // other CPUs off
            case 0x84000002: case 0x84000008: case 0x84000009: return -2;
#endif
            case 0x8400000a:
                switch (read(HV_REG_X1)) {
#ifdef TACHYON_API
                case 0x84000003: case 0xc4000003: case 0x84000004:
#endif
                case 0x84000000: case 0x84000002: case 0x84000008:
                case 0x84000009: case 0xc4000004: answer = 0;
                }
            }
            HV(hv_vcpu_set_reg(id_, HV_REG_X0, answer));
        } else if (ec == 0x18) { // Unimplemented debug/PMU registers are RAZ/WI.
            const unsigned rt = (esr >> 5) & 31;
            if ((esr & 1) && rt != 31) HV(hv_vcpu_set_reg(id_, hv_reg_t(rt), 0));
            skip();
        } else {
            char text[128];
            std::snprintf(text, sizeof(text), "unhandled guest exception, ESR=%#llx PC=%#llx",
                          esr, read(HV_REG_PC));
            throw std::runtime_error(text);
        }
    }
}

} // namespace tachyon
