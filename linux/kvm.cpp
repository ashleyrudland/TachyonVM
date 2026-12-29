// x86-64 Linux boot protocol and KVM backend. The MSR groups,
// register ordering and UART behaviour follow BloodVM (MIT, see LICENSES).
#if defined(__x86_64__)
#include "kvm.hpp"
#ifdef TACHYON_API
#include "../src/api_devices.hpp"
#include "acpi.hpp"
#include <exception>
#include <poll.h>
#include <thread>
#endif
#include <algorithm>
#include <asm/bootparam.h>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <elf.h>
#include <fcntl.h>
#include <iterator>
#include <stdexcept>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tachyon {
namespace {
constexpr uint64_t Gdt = 0x500, Idt = 0x520, Params = 0x7000, Stack = 0x8ff0;
constexpr uint64_t Pml4 = 0x9000, Pdpt = 0xa000, Pde = 0xb000, Args = 0x20000;
constexpr uint64_t Mp = 0x9fc00, High = 1 << 20;
constexpr uint32_t StateFormat = 0x31564b52; // RKV1
constexpr uint32_t Tsc = 0x10, Deadline = 0x6e0;
constexpr int Kick = SIGUSR1;
static_assert(offsetof(CpuId, entries) == offsetof(kvm_cpuid2, entries));
static_assert(offsetof(Registers, entries) == offsetof(kvm_msrs, entries));
static_assert(sizeof(boot_params) == 4096);

void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}
[[noreturn]] void fail(const char* what) {
    const int error = errno;
    throw std::runtime_error(std::string(what) + ": " + std::strerror(error));
}
template<class Arg> int call(int fd, unsigned long op, Arg arg, const char* what) {
    int result;
    do { result = ioctl(fd, op, arg); } while (result == -1 && errno == EINTR);
    if (result == -1) fail(what);
    return result;
}
#define KVM(fd, op, arg) call(fd, op, arg, #op)

struct File {
    int fd;
    uint64_t size;
    explicit File(const char* path) : fd(open(path, O_RDONLY | O_CLOEXEC)) {
        if (fd < 0) fail(path);
        struct stat status{};
        if (fstat(fd, &status) || status.st_size <= 0 || !S_ISREG(status.st_mode)) {
            close(fd);
            throw std::runtime_error(std::string("invalid guest file: ") + path);
        }
        size = status.st_size;
    }
    ~File() { close(fd); }
    void get(void* dst, uint64_t count, uint64_t pos = 0) const {
        require(pos <= size && count <= size - pos, "truncated guest file");
        while (count) {
            auto n = pread(fd, dst, count, pos);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) fail("pread");
            require(n > 0, "short guest file read");
            dst = static_cast<uint8_t*>(dst) + n;
            count -= n;
            pos += n;
        }
    }
};

#ifdef TACHYON_API
// Preserve the private anonymous RAM mapping used by snapshots. Large
// ELF segments and initramfs images can use two readers. Split on
// a host huge-page boundary so the two readers never fault the same page.
void load_parallel(const File& file, uint8_t* dst, uint64_t size, uint64_t offset = 0) {
    if (size < (8ull << 20)) return file.get(dst, size, offset);
    constexpr uintptr_t huge = 2ull << 20;
    const auto middle = ((uintptr_t(dst) + size / 2) & ~(huge - 1)) - uintptr_t(dst);
    std::exception_ptr error;
    std::jthread tail;
    try {
        tail = std::jthread([&] {
            try { file.get(dst + middle, size - middle, offset + middle); }
            catch (...) { error = std::current_exception(); }
        });
    } catch (const std::exception&) {
        // A host thread or memory limit should not prevent a serial boot.
        return file.get(dst, size, offset);
    }
    // jthread also joins during unwinding if the first read fails.
    file.get(dst, middle, offset);
    tail.join();
    if (error) std::rethrow_exception(error);
}
#endif

template<class T> void put(uint8_t* dest, T value) {
    std::memcpy(dest, &value, sizeof(value));
}
uint8_t checksum(const uint8_t* p, unsigned n) {
    uint8_t sum = 0;
    for (unsigned i = 0; i < n; ++i) sum -= p[i];
    return sum;
}

// Intel MP 1.4: processors, ISA, an IOAPIC, external IRQs and local inputs.
// Linux probes this table in the last KiB of conventional memory.
void mp_table(uint8_t* p) {
    std::memset(p, 0, 1024);
    std::memcpy(p, "_MP_", 4);
    put(p + 4, uint32_t(Mp + 16));
    p[8] = 1; p[9] = 4; p[10] = checksum(p, 16);
    auto* h = p + 16;
    std::memcpy(h, "PCMP", 4);
    h[6] = 4;
    std::memcpy(h + 8, "TACHYON MICROVM     ", 20);
#ifdef TACHYON_API
    const unsigned cpus = vcpu_count();
#else
    constexpr unsigned cpus = 1;
#endif
    const unsigned ioapic = cpus + 1;
    put(h + 34, uint16_t(cpus + 2 + 16 + 2));
    put(h + 36, 0xfee00000u);
    auto* t = h + 44;
    t[2] = 0x14; t[3] = 3;
    put(t + 4, 0x600u); put(t + 8, 0x201u);
    t += 20;
#ifdef TACHYON_API
    for (unsigned i = 1; i < cpus; ++i, t += 20) {
        std::memcpy(t, h + 44, 20);
        t[1] = i;
        t[3] = 1; // enabled secondary
    }
#endif
    t[0] = 1; std::memcpy(t + 2, "ISA   ", 6); t += 8;
    t[0] = 2; t[1] = ioapic; t[2] = 0x14; t[3] = 1;
    put(t + 4, 0xfec00000u); t += 8;
    for (unsigned i = 0; i < 16; ++i, t += 8) {
        t[0] = 3; t[5] = i; t[6] = ioapic; t[7] = i;
    }
    t[0] = 4; t[1] = 3; t += 8;
    t[0] = 4; t[1] = 1; t[6] = 0xff; t[7] = 1; t += 8;
    put(h + 4, uint16_t(t - h));
    h[7] = checksum(h, t - h);
}

void encode_boot(uint8_t* ram, const Boot& b, const char* line) {
    size_t len = std::strlen(line) + 1;
    require(len <= 2048, "guest command line too long");
    std::memcpy(ram + Args, line, len);
    mp_table(ram + Mp);
    boot_params p{};
    p.hdr.boot_flag = 0xaa55;
    p.hdr.header = 0x53726448; // HdrS
    p.hdr.version = 0x020c;
    p.hdr.type_of_loader = 0xff;
    p.hdr.loadflags = LOADED_HIGH;
    p.hdr.xloadflags = XLF_KERNEL_64;
    p.hdr.kernel_alignment = 16 << 20;
    p.hdr.cmd_line_ptr = Args;
    p.hdr.cmdline_size = len;
    p.hdr.ramdisk_image = b.initrd;
    p.hdr.ramdisk_size = b.initrd_bytes;
    p.e820_entries = 3;
    p.e820_table[0] = {0, Mp, 1};
    p.e820_table[1] = {Mp, High - Mp, 2};
#ifdef TACHYON_API
    p.e820_table[2] = {High, ApiDevices::memory_size() - High, 1};
    if (vcpu_count() > 1 || ApiDevices::count()) {
        acpi::install(ram, vcpu_count(), ApiDevices::count());
        p.hdr.version = 0x020e;
        p.acpi_rsdp_addr = acpi::Root;
    }
#else
    p.e820_table[2] = {High, RamSize - High, 1};
#endif
    put(ram + Params, p);
    const uint64_t gdt[] = {0, 0x00af9b000000ffff, 0x00cf93000000ffff, 0x008f8b000000ffff};
    std::memcpy(ram + Gdt, gdt, sizeof(gdt));
    put(ram + Idt, uint64_t(0));
    std::memset(ram + Pml4, 0, 3 * 4096);
    put(ram + Pml4, Pdpt | 3);
    put(ram + Pdpt, Pde | 3);
    for (uint64_t i = 0; i < 512; ++i) put(ram + Pde + 8 * i, (i << 21) | 0x83);
}

kvm_segment segment(unsigned index) {
    kvm_segment s{};
    s.limit = 0xffffffff;
    s.selector = index * 8;
    s.type = index == 2 ? 3 : 11;
    s.present = s.g = 1;
    s.db = index == 2;
    s.s = index != 3;
    s.l = index == 1;
    return s;
}

// Keep signal handling minimal. The sender sets immediate_exit first to close
// the race between checking for a command and entering KVM_RUN.
void interrupt(int) {}

void append(Registers& regs, uint32_t index, uint64_t value = 0) {
    require(regs.nmsrs < std::size(regs.entries), "too many guest MSRs");
    regs.entries[regs.nmsrs++] = {index, 0, value};
}
void transfer(int cpu, unsigned long op, void* regs, uint32_t count, const kvm_msr_entry* entries) {
    auto name = op == KVM_GET_MSRS ? "KVM_GET_MSRS" : "KVM_SET_MSRS";
    unsigned done = call(cpu, op, regs, name);
    if (done != count) {
        char msg[100];
        std::snprintf(msg, sizeof(msg), "%s stopped at MSR %#x", name, entries[done].index);
        throw std::runtime_error(msg);
    }
}
void set_msrs(int cpu, const Registers& regs) {
    transfer(cpu, KVM_SET_MSRS, const_cast<Registers*>(&regs), regs.nmsrs, regs.entries);
}
void get_msrs(int cpu, Registers& regs) {
    transfer(cpu, KVM_GET_MSRS, &regs, regs.nmsrs, regs.entries);
}
void set_one(int cpu, uint32_t index, uint64_t data) {
    Registers regs{};
    append(regs, index, data);
    set_msrs(cpu, regs);
}

bool migratable(uint32_t i) {
    // Omit registers represented by sregs, clocks handled separately, nested
    // hypervisors, Hyper-V, profiling registers and read-only capabilities.
    static constexpr uint32_t ranges[][2] = {
        {0x34,0x34}, {0x3a,0x3b}, {0x48,0x48}, {0x8b,0x8b}, {0x9e,0x9e},
        {0xce,0xce}, {0x122,0x122}, {0x140,0x140}, {0x174,0x176}, {0x17a,0x17a},
        {0x1a0,0x1a0}, {0x1c4,0x1c5}, {0x1d9,0x1d9}, {0x1fc,0x1fc}, {0xda0,0xda0},
        {0x4b564d00,0x4b564dff}, {0xc0000081,0xc0000084}, {0xc0000102,0xc0000103},
        {0xc0010015,0xc0010015}, {0xc001011f,0xc001011f}
    };
    for (auto& r : ranges) if (i >= r[0] && i <= r[1]) return true;
    return false;
}
} // namespace

Boot load_guest(void* memory, const char* kernel, const char* initrd, const char* args) {
    auto* ram = static_cast<uint8_t*>(memory);
#ifdef TACHYON_API
    File image(kernel);
    std::unique_ptr<File> archive;
    if (*initrd) archive = std::make_unique<File>(initrd);
    const auto archive_bytes = archive ? archive->size : 0;
    const auto guest_bytes = ApiDevices::memory_size();
    require(archive_bytes <= guest_bytes / 2, "initramfs too large");
#else
    File image(kernel), archive(initrd);
    require(archive.size <= RamSize / 2, "initramfs too large");
    const auto archive_bytes = archive.size, guest_bytes = RamSize;
#endif
    Elf64_Ehdr e{};
    image.get(&e, sizeof(e));
    require(!std::memcmp(e.e_ident, ELFMAG, SELFMAG) && e.e_ident[EI_CLASS] == ELFCLASS64 &&
            e.e_ident[EI_DATA] == ELFDATA2LSB && e.e_machine == EM_X86_64 &&
            e.e_phentsize == sizeof(Elf64_Phdr) && e.e_phnum <= 256 &&
            e.e_phoff <= image.size && e.e_phnum * sizeof(Elf64_Phdr) <= image.size - e.e_phoff,
            "expected a little-endian x86-64 Linux vmlinux ELF image");
    Boot b{e.e_entry, Params, 0, (guest_bytes - archive_bytes) & ~4095ull, archive_bytes};
#ifdef TACHYON_API
    // The kernel and initramfs occupy disjoint ranges. Each segment is
    // bounds-checked against b.initrd before any write below. Keep the
    // existing split reader for large archives and avoid threads for tiny ones.
    std::exception_ptr initrd_error;
    std::jthread reader;
    if (archive_bytes >= (2ull << 20) && archive_bytes < (64ull << 20)) {
        try {
            reader = std::jthread([&, dst = ram + b.initrd] {
                try { archive->get(dst, archive_bytes); }
                catch (...) { initrd_error = std::current_exception(); }
            });
        } catch (const std::exception&) {
            // Use the serial path when a worker thread is unavailable.
        }
    }
#endif
    bool entry_found = false;
    for (unsigned i = 0; i < e.e_phnum; ++i) {
        Elf64_Phdr ph{};
        image.get(&ph, sizeof(ph), e.e_phoff + i * sizeof(ph));
        if (ph.p_type != PT_LOAD || !ph.p_memsz) continue;
        require(ph.p_paddr >= High && ph.p_paddr < b.initrd &&
                ph.p_memsz <= b.initrd - ph.p_paddr && ph.p_filesz <= ph.p_memsz,
                "invalid or overlapping ELF segment");
#ifdef TACHYON_API
        if (reader.joinable()) load_parallel(image, ram + ph.p_paddr, ph.p_filesz, ph.p_offset);
        else image.get(ram + ph.p_paddr, ph.p_filesz, ph.p_offset);
#else
        image.get(ram + ph.p_paddr, ph.p_filesz, ph.p_offset);
#endif
        std::memset(ram + ph.p_paddr + ph.p_filesz, 0, ph.p_memsz - ph.p_filesz);
        b.kernel_end = std::max<uint64_t>(b.kernel_end, ph.p_paddr + ph.p_memsz);
        if ((ph.p_flags & PF_X) && b.pc - ph.p_paddr < ph.p_filesz) entry_found = true;
    }
    require(entry_found, "no executable ELF segment at physical kernel entry");
#ifdef TACHYON_API
    if (reader.joinable()) {
        reader.join();
        if (initrd_error) std::rethrow_exception(initrd_error);
    } else if (archive) load_parallel(*archive, ram + b.initrd, archive_bytes);
    else b.initrd = 0;
#else
    archive.get(ram + b.initrd, b.initrd_bytes);
#endif
    encode_boot(ram, b, args);
    return b;
}

void Machine::release() {
#ifdef TACHYON_API
    smp.release(run_bytes_);
#endif
    if (run_ && run_ != MAP_FAILED) munmap(run_, run_bytes_);
    if (cpu_ >= 0) close(cpu_);
    if (vm_ >= 0) close(vm_);
    if (kvm_ >= 0) close(kvm_);
}

Machine::Machine() : owner_(pthread_self()) {
    try {
        kvm_ = open("/dev/kvm", O_RDWR | O_CLOEXEC);
        if (kvm_ < 0) fail("open /dev/kvm");
        require(KVM(kvm_, KVM_GET_API_VERSION, 0) == KVM_API_VERSION, "KVM API mismatch");
        require(KVM(kvm_, KVM_CHECK_EXTENSION, KVM_CAP_IMMEDIATE_EXIT), "missing immediate_exit");
        vm_ = KVM(kvm_, KVM_CREATE_VM, 0);
    } catch (...) { release(); throw; }
}

Machine::Machine(void* ram, bool log_dirty) : Machine() { attach(ram, log_dirty); }

void Machine::attach(void* ram, bool log_dirty) {
#ifdef TACHYON_API
    require(ram && !memory_, "invalid KVM attachment");
    if (cpu_ < 0) prepare_platform();
    set_memory(ram, log_dirty);
    smp.create(vm_, cpu_, run_, run_bytes_);
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, Kick);
    require(!pthread_sigmask(SIG_UNBLOCK, &signals, nullptr), "unblock vCPU kick");
}

// Create only the guest-independent KVM objects. RAM slots, secondary
// processors, guest files and all vCPU state wait for the HTTP request.
void Machine::prepare_platform() {
    require(cpu_ < 0, "KVM platform already initialized");
#else
    require(ram && !memory_ && cpu_ < 0, "invalid KVM attachment");
#endif
#ifdef KVM_CAP_PMU_CAPABILITY
    if (KVM(vm_, KVM_CHECK_EXTENSION, KVM_CAP_PMU_CAPABILITY) & 1) {
        kvm_enable_cap cap{};
        cap.cap = KVM_CAP_PMU_CAPABILITY;
        cap.args[0] = 1;
        KVM(vm_, KVM_ENABLE_CAP, &cap);
    }
#endif
#ifdef KVM_CAP_EXCEPTION_PAYLOAD
    if (KVM(vm_, KVM_CHECK_EXTENSION, KVM_CAP_EXCEPTION_PAYLOAD)) {
        kvm_enable_cap cap{};
        cap.cap = KVM_CAP_EXCEPTION_PAYLOAD;
        cap.args[0] = 1;
        KVM(vm_, KVM_ENABLE_CAP, &cap);
    }
#endif
    KVM(vm_, KVM_SET_TSS_ADDR, 0xfffbd000ul);
    KVM(vm_, KVM_CREATE_IRQCHIP, 0);
    kvm_pit_config pit{};
    pit.flags = KVM_PIT_SPEAKER_DUMMY;
    KVM(vm_, KVM_CREATE_PIT2, &pit);
    // Overlap device creation with the loader's initial RAM protections.
    // Install the slot before restoring any CPU state or entering KVM.
    cpu_ = KVM(vm_, KVM_CREATE_VCPU, 0);
#ifndef TACHYON_API
    set_memory(ram, log_dirty);
#endif
    run_bytes_ = KVM(kvm_, KVM_GET_VCPU_MMAP_SIZE, 0);
    require(run_bytes_ >= sizeof(kvm_run), "small KVM vCPU mapping");
    run_ = static_cast<kvm_run*>(mmap(nullptr, run_bytes_, PROT_READ | PROT_WRITE, MAP_SHARED, cpu_, 0));
    if (run_ == MAP_FAILED) fail("map KVM vCPU");
    xsave_bytes_ = sizeof(kvm_xsave);
#ifdef KVM_CAP_XSAVE2
    int bytes = KVM(vm_, KVM_CHECK_EXTENSION, KVM_CAP_XSAVE2);
    if (bytes > 0) xsave_bytes_ = bytes;
#endif
    require(xsave_bytes_ <= sizeof(CoreState::xsave), "unsupported KVM XSAVE size");
#ifdef KVM_CAP_MEMORY_FAULT_INFO
    fault_info_ = KVM(vm_, KVM_CHECK_EXTENSION, KVM_CAP_MEMORY_FAULT_INFO) > 0;
#endif
    struct sigaction sa{};
    sa.sa_handler = interrupt;
    sigemptyset(&sa.sa_mask);
    if (sigaction(Kick, &sa, nullptr)) fail("sigaction");
#ifndef TACHYON_API
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, Kick);
    require(!pthread_sigmask(SIG_UNBLOCK, &signals, nullptr), "unblock vCPU kick");
#endif
    uart_.divisor = 12;
    uart_.lcr = 3;
    uart_.mcr = 8;
}

Machine::~Machine() { release(); }

void Machine::set_memory(void* ram, bool log_dirty) {
    kvm_userspace_memory_region region{};
#if defined(KVM_CAP_MANUAL_DIRTY_LOG_PROTECT2) && defined(KVM_CLEAR_DIRTY_LOG)
    if (log_dirty && !manual_) {
        kvm_enable_cap cap{};
        cap.cap = KVM_CAP_MANUAL_DIRTY_LOG_PROTECT2;
        cap.args[0] = KVM_DIRTY_LOG_MANUAL_PROTECT_ENABLE;
#ifdef KVM_DIRTY_LOG_INITIALLY_SET
        int flags = ioctl(vm_, KVM_CHECK_EXTENSION, cap.cap);
        if (flags > 0 && (flags & KVM_DIRTY_LOG_INITIALLY_SET))
            cap.args[0] |= KVM_DIRTY_LOG_INITIALLY_SET;
#endif
        manual_ = ioctl(vm_, KVM_ENABLE_CAP, &cap) == 0;
    }
#endif
    // KVM cannot move the host virtual address of an existing slot in place.
    if (memory_ && memory_ != ram) {
        KVM(vm_, KVM_SET_USER_MEMORY_REGION, &region);
        memory_ = nullptr;
    }
    region.flags = log_dirty ? KVM_MEM_LOG_DIRTY_PAGES : 0;
#ifdef TACHYON_API
    region.memory_size = ApiDevices::memory_size();
#else
    region.memory_size = RamSize;
#endif
    region.userspace_addr = reinterpret_cast<uintptr_t>(ram);
    KVM(vm_, KVM_SET_USER_MEMORY_REGION, &region);
    if (memory_ != ram) memory_ = ram;
}

void Machine::dirty_pages(uint64_t* bitmap) {
    kvm_dirty_log log{};
    log.dirty_bitmap = bitmap;
    KVM(vm_, KVM_GET_DIRTY_LOG, &log);
}

void Machine::clear_pages(uint64_t* bits, unsigned start, unsigned pages) {
#if defined(KVM_CAP_MANUAL_DIRTY_LOG_PROTECT2) && defined(KVM_CLEAR_DIRTY_LOG)
    if (manual_) {
        kvm_clear_dirty_log clear{};
        clear.first_page = start;
        clear.num_pages = pages;
        clear.dirty_bitmap = bits;
        KVM(vm_, KVM_CLEAR_DIRTY_LOG, &clear);
    }
#endif
}

#ifdef TACHYON_API
void Machine::prepare_cpuid(int cpu_, unsigned index, unsigned count) {
    unsigned width = 0;
    while ((1u << width) < count) ++width;
#else
void Machine::prepare_cpuid() {
#endif
    CpuId info{};
    info.nent = std::size(info.entries);
    KVM(kvm_, KVM_GET_SUPPORTED_CPUID, &info);
#ifdef TACHYON_API
    // New KVM versions may return only subleaf zero for an indexed
    // topology leaf. Supply the core level before filling in guest values.
    if (count > 1) for (uint32_t leaf : {0xbu, 0x1fu}) {
        bool present = false, cores = false;
        for (unsigned i = 0; i < info.nent; ++i) {
            const auto& entry = info.entries[i];
            if (entry.function != leaf) continue;
            present |= entry.index == 0;
            cores |= entry.index == 1;
        }
        if (present && !cores) {
            require(info.nent < std::size(info.entries), "too many CPUID entries");
            auto& extra = info.entries[info.nent++];
            extra = {};
            extra.function = leaf;
            extra.index = 1;
            extra.flags = KVM_CPUID_FLAG_SIGNIFCANT_INDEX;
        }
    }
#endif
    bool mtrr = false, mce = false;
    deadline_ = KVM(kvm_, KVM_CHECK_EXTENSION, KVM_CAP_TSC_DEADLINE_TIMER) != 0;
    for (unsigned i = 0; i < info.nent; ++i) {
        auto& cp = info.entries[i];
        switch (cp.function) {
        case 1:
            cp.ebx = (cp.ebx & 0xff) | (8u << 8) | (1u << 16);
            cp.ecx &= ~((1u << 5) | (1u << 15) | (1u << 24)); // no VMX or PMU
            cp.ecx |= (1u << 31) | (deadline_ ? 1u << 24 : 0);
            cp.edx &= ~(1u << 28);
            mtrr = cp.edx & (1u << 12);
            mce = cp.edx & (1u << 7);
            break;
        case 4: case 0x8000001d: cp.eax &= 0x3fff; break; // private caches
        case 7:
            if (cp.index) break;
            cp.ebx &= ~(1u << 14); // no MPX
            cp.ecx &= ~(1u << 7);  // no user shadow stacks
            cp.edx &= ~((1u << 20) | (7u << 22) | (1u << 25)); // IBT, AMX
            break;
        case 0xa: cp.eax = cp.ebx = cp.ecx = cp.edx = 0; break;
        case 0xb: case 0x1f:
            cp.eax = cp.edx = 0;
            cp.ebx = cp.index < 2 ? 1 : 0;
            cp.ecx = cp.index | (cp.index < 2 ? (cp.index + 1) << 8 : 0);
            break;
        case 0x80000001: cp.ecx &= ~(1u << 2); break; // no SVM
        case 0x80000008: cp.ecx &= ~0xf0ffu; break;
        case 0x8000001e: cp.eax = cp.ebx = cp.ecx = 0; break;
        }
#ifdef TACHYON_API
        // One package, one thread per core. Do not leak host APIC IDs or
        // cache-sharing widths, including in the AMD topology leaves.
        switch (cp.function) {
        case 1:
            cp.ebx = (cp.ebx & 0xffff) | ((1u << width) << 16) | (index << 24);
            if (count > 1) cp.edx |= 1u << 28;
            break;
        case 4: case 0x8000001d:
            if (cp.eax & 31) cp.eax |= (count - 1) << 26;
            break;
        case 0xb: case 0x1f:
            cp.flags |= KVM_CPUID_FLAG_SIGNIFCANT_INDEX;
            if (cp.index == 1) {
                cp.eax = width;
                cp.ebx = count;
            }
            cp.edx = index;
            break;
        case 0x80000008: cp.ecx |= (width << 12) | (count - 1); break;
        case 0x8000001e: cp.eax = cp.ebx = index; break;
        }
#endif
    }
    KVM(cpu_, KVM_SET_CPUID2, &info);
    struct { uint32_t count, index[1024]; } listed{};
    listed.count = std::size(listed.index);
    KVM(kvm_, KVM_GET_MSR_INDEX_LIST, &listed);
    marks_ = {};
    for (unsigned i = 0; i < listed.count; ++i)
        if (migratable(listed.index[i])) append(marks_, listed.index[i]);
    // KVM omits some emulated ranges from its migration list.
    if (mtrr) {
        for (unsigned i = 0x200; i <= 0x20f; ++i) append(marks_, i);
        for (unsigned i : {0x250, 0x258, 0x259, 0x277, 0x2ff}) append(marks_, i);
        for (unsigned i = 0x268; i <= 0x26f; ++i) append(marks_, i);
    }
    if (mce)
        for (unsigned i = 0x400; i <= 0x47f; ++i) append(marks_, i);
}

void Machine::boot(uint64_t pc, uint64_t params) {
#ifdef TACHYON_API
    for (unsigned i = 0; i < smp.count; ++i) {
        int cpu_ = smp.slots[i].fd;
        prepare_cpuid(cpu_, i, smp.count);
#else
    prepare_cpuid();
#endif
    Registers initial{};
    append(initial, Tsc);
    for (unsigned i = 0x174; i <= 0x176; ++i) append(initial, i);
    append(initial, 0x1a0, 1); // fast strings
    append(initial, 0x2ff, 0x806); // default write-back
    for (unsigned i = 0xc0000081; i <= 0xc0000084; ++i) append(initial, i);
    append(initial, 0xc0000102);
    set_msrs(cpu_, initial);
    kvm_fpu fpu{};
    fpu.fcw = 0x37f;
    fpu.mxcsr = 0x1f80;
    KVM(cpu_, KVM_SET_FPU, &fpu);
    kvm_lapic_state lapic{};
    KVM(cpu_, KVM_GET_LAPIC, &lapic);
    for (unsigned i : {0x350, 0x360}) {
        uint32_t reg;
        std::memcpy(&reg, lapic.regs + i, sizeof(reg));
        reg = (reg & ~0x700u) | (i == 0x350 ? 0x700 : 0x400);
        std::memcpy(lapic.regs + i, &reg, sizeof(reg));
    }
    KVM(cpu_, KVM_SET_LAPIC, &lapic);
#ifdef TACHYON_API
        // Leave secondary cores in reset, waiting for Linux's INIT/SIPI.
        if (i) {
            kvm_mp_state state{KVM_MP_STATE_UNINITIALIZED};
            KVM(cpu_, KVM_SET_MP_STATE, &state);
        }
    }
#endif
    kvm_sregs sr{};
    KVM(cpu_, KVM_GET_SREGS, &sr);
    sr.cs = segment(1);
    sr.ds = sr.es = sr.fs = sr.gs = sr.ss = segment(2);
    sr.tr = segment(3);
    sr.gdt.base = Gdt;
    sr.gdt.limit = 31;
    sr.idt.base = Idt;
    sr.idt.limit = 7;
    sr.cr0 |= 0x80000001u; // paging and protected mode
    sr.cr3 = Pml4;
    sr.cr4 |= 1u << 5; // PAE
    sr.efer |= 0x500; // LME and LMA
    KVM(cpu_, KVM_SET_SREGS, &sr);
    kvm_regs r{};
    r.rip = pc; r.rsi = params; r.rflags = 2; r.rsp = r.rbp = Stack;
    KVM(cpu_, KVM_SET_REGS, &r);
}

#ifdef TACHYON_API
void Machine::save(CpuState& image) {
    smp.finish_io();
    image.count = smp.count;
    image.memory_mib = uint32_t(ApiDevices::memory_size() >> 20);
    for (unsigned i = 0; i < smp.count; ++i)
        save_core(image.cores[i], smp.slots[i].fd, i);
}
void Machine::save_core(CoreState& s, int cpu_, unsigned index) {
#else
void Machine::save(CpuState& s) {
    constexpr unsigned index = 0;
    // A UART exit is only architecturally complete after KVM_RUN re-entry.
    // immediate_exit performs that completion without executing another instruction.
    if (io_pending_) {
        __atomic_store_n(&run_->immediate_exit, 1, __ATOMIC_RELEASE);
        int result = ioctl(cpu_, KVM_RUN, 0);
        int error = errno;
        __atomic_store_n(&run_->immediate_exit, 0, __ATOMIC_RELEASE);
        require(result < 0 && error == EINTR, "could not finish pending KVM I/O");
        io_pending_ = false;
    }
#endif
    std::memset(static_cast<void*>(&s), 0, sizeof(s));
    s.format = StateFormat;
    s.xsave_bytes = xsave_bytes_;
    s.has_deadline = deadline_;
    KVM(cpu_, KVM_GET_MP_STATE, &s.mp);
    s.cpuid.nent = std::size(s.cpuid.entries);
    KVM(cpu_, KVM_GET_CPUID2, &s.cpuid);
    while (s.cpuid.nent && !s.cpuid.entries[s.cpuid.nent - 1].function &&
           !s.cpuid.entries[s.cpuid.nent - 1].eax) --s.cpuid.nent;
    const int khz = ioctl(cpu_, KVM_GET_TSC_KHZ, 0);
    s.tsc_khz = khz > 0 ? khz : 0;
    Registers timer{};
    append(timer, Tsc);
    if (deadline_) append(timer, Deadline);
    get_msrs(cpu_, timer);
    if (!index) KVM(vm_, KVM_GET_CLOCK, &s.clock);
    s.tsc = timer.entries[0].data;
    s.deadline = timer.entries[1].data;
    KVM(cpu_, KVM_GET_REGS, &s.regs);
    KVM(cpu_, KVM_GET_SREGS, &s.sregs);
    KVM(cpu_, KVM_GET_XCRS, &s.xcrs);
    KVM(cpu_, KVM_GET_DEBUGREGS, &s.debug);
    KVM(cpu_, KVM_GET_LAPIC, &s.lapic);
#ifdef KVM_GET_XSAVE2
    if (xsave_bytes_ > sizeof(kvm_xsave)) KVM(cpu_, KVM_GET_XSAVE2, s.xsave);
    else
#endif
        KVM(cpu_, KVM_GET_XSAVE, s.xsave);
    s.msrs = marks_;
    get_msrs(cpu_, s.msrs);
    KVM(cpu_, KVM_GET_VCPU_EVENTS, &s.events);
    if (index) return;
    for (unsigned i = 0; i < KVM_NR_IRQCHIPS; ++i) {
        s.chips[i].chip_id = i;
        KVM(vm_, KVM_GET_IRQCHIP, &s.chips[i]);
    }
    KVM(vm_, KVM_GET_PIT2, &s.pit);
    s.serial = uart_;
#ifdef TACHYON_API
    s.keyboard = keyboard;
#endif
}

#ifdef TACHYON_API
void Machine::restore(const CpuState& image) {
    require(image.count == smp.count, "x86 snapshot vCPU count mismatch");
    require((uint64_t(image.memory_mib) << 20) == ApiDevices::memory_size(), "x86 snapshot RAM size mismatch");
    for (unsigned i = 0; i < smp.count; ++i)
        restore_core(image.cores[i], smp.slots[i].fd, i);
}

void Machine::restore_core(const CoreState& s, int cpu_, unsigned index) {
#else
void Machine::restore(const CpuState& s) {
    constexpr unsigned index = 0;
#endif
    require(s.format == StateFormat && s.cpuid.nent && s.cpuid.nent <= std::size(s.cpuid.entries) &&
            s.msrs.nmsrs <= std::size(s.msrs.entries) && s.xsave_bytes == xsave_bytes_ &&
            s.serial.head < sizeof(s.serial.fifo) && s.serial.count <= sizeof(s.serial.fifo) &&
            s.has_deadline <= 1, "incompatible x86 KVM checkpoint");
    KVM(cpu_, KVM_SET_CPUID2, &s.cpuid);
    if (s.tsc_khz) {
        int rate = ioctl(cpu_, KVM_GET_TSC_KHZ, 0);
        if (rate > 0 && unsigned(rate) != s.tsc_khz)
            KVM(cpu_, KVM_SET_TSC_KHZ, static_cast<unsigned long>(s.tsc_khz));
    }
    KVM(cpu_, KVM_SET_MP_STATE, &s.mp);
    KVM(cpu_, KVM_SET_REGS, &s.regs);
    KVM(cpu_, KVM_SET_SREGS, &s.sregs);
    KVM(cpu_, KVM_SET_XSAVE, s.xsave);
    KVM(cpu_, KVM_SET_XCRS, &s.xcrs);
    KVM(cpu_, KVM_SET_DEBUGREGS, &s.debug);
    KVM(cpu_, KVM_SET_LAPIC, &s.lapic);
    marks_ = s.msrs;
    set_msrs(cpu_, marks_);
    KVM(cpu_, KVM_SET_VCPU_EVENTS, &s.events);
    if (!index) {
        KVM(vm_, KVM_SET_PIT2, &s.pit);
        for (const auto& chip : s.chips) KVM(vm_, KVM_SET_IRQCHIP, &chip);
        uart_ = s.serial;
#ifdef TACHYON_API
        require(s.keyboard.valid(), "invalid keyboard state");
        keyboard = s.keyboard;
#endif
    }
    deadline_ = s.has_deadline;
    // Avoid KVM's near-equal-TSC synchronization heuristic on this fresh vCPU.
    if (!index) set_one(cpu_, Tsc, s.tsc + (1ull << 62));
    set_one(cpu_, Tsc, s.tsc);
    kvm_clock_data clock{};
    clock.clock = s.clock.clock;
    if (!index) KVM(vm_, KVM_SET_CLOCK, &clock);
    if (deadline_) set_one(cpu_, Deadline, s.deadline);
    // Guest watchdog hint. Guests without a registered pvclock reject it.
    (void)ioctl(cpu_, KVM_KVMCLOCK_CTRL, 0);
}

void Machine::kick() {
    __atomic_store_n(&run_->immediate_exit, 1, __ATOMIC_RELEASE);
    require(!pthread_kill(owner_, Kick), "kick vCPU");
}

#ifdef TACHYON_API
void Machine::keyboard_irq() {
    if (!(keyboard.control & 1) || !keyboard.count) return;
    kvm_irq_level line{};
    line.irq = 1;
    line.level = 1;
    KVM(vm_, KVM_IRQ_LINE, &line);
    line.level = 0;
    KVM(vm_, KVM_IRQ_LINE, &line);
}
#endif
void Machine::pulse() {
    kvm_irq_level line{};
    line.irq = 4;
    line.level = 1;
    KVM(vm_, KVM_IRQ_LINE, &line);
    line.level = 0;
    KVM(vm_, KVM_IRQ_LINE, &line);
}

#include "kvm_uart.inc"

#ifdef TACHYON_API
int Machine::run(unsigned index) {
    auto& slot = smp.slots[index];
    const int cpu_ = slot.fd;
    auto* run_ = slot.area;
    auto& io_pending_ = slot.pending;
#else
int Machine::run() {
#endif
    for (;;) {
#ifdef TACHYON_API
        if (index && !slot.running()) return -1;
#endif
        int status = ioctl(cpu_, KVM_RUN, 0);
        // KVM completes previous PIO/MMIO before testing immediate_exit.
        io_pending_ = false;
        if (status < 0) {
            if (errno == EINTR) {
                __atomic_store_n(&run_->immediate_exit, 0, __ATOMIC_RELEASE);
                return -1;
            }
            if (errno == EAGAIN) continue;
            if (errno == EFAULT && fault) {
                uint64_t host = 0;
#ifdef KVM_CAP_MEMORY_FAULT_INFO
                if (fault_info_ && run_->exit_reason == KVM_EXIT_MEMORY_FAULT) {
                    const auto& info = run_->memory_fault;
                    require(!info.flags && info.size && info.gpa < RamSize &&
                            info.size <= RamSize - info.gpa, "invalid KVM memory fault");
                    host = uintptr_t(memory_) + info.gpa;
                    // An unannotated EFAULT on the next entry must never
                    // reuse this fault's address.
                    run_->exit_reason = KVM_EXIT_UNKNOWN;
                }
#endif
                auto resolve = fault;
                require((!host || host != previous_fault_) && retries_++ < RamSize / 4096,
                        "KVM memory fault did not make progress");
                previous_fault_ = host;
                require(resolve(opaque, host), "unresolved KVM memory fault");
                continue;
            }
            fail("KVM_RUN");
        }
#ifdef TACHYON_API
        BusLock lock(smp);
#endif
        switch (run_->exit_reason) {
        case KVM_EXIT_IO: {
            io_pending_ = true;
            auto& io = run_->io;
            uint64_t n = uint64_t(io.count) * io.size;
            require(io.data_offset <= run_bytes_ && n <= run_bytes_ - io.data_offset, "invalid PIO exit");
            auto data = reinterpret_cast<uint8_t*>(run_) + io.data_offset;
#ifdef TACHYON_API
            // Optional bulk console for the SDK. No guest address or host
            // descriptor is supplied by the guest. KVM bounds each string
            // operation to the validated run buffer above. COM1 still wakes
            // a sleeping guest, so idle VMs do not spin.
            // A direct read either returns queued data or rearms COM1
            // atomically under the bus lock. 0x4f1 never waits. On 0x4f2
            // a single idle vCPU can sleep briefly on the control pipe
            // instead of taking an interrupt for the next small request.
            if ((io.port == 0x4f1 || io.port == 0x4f2) && uart_.is_bulk() &&
                io.direction == KVM_EXIT_IO_IN && io.size == 2 && n == 2) {
                if (io.port == 0x4f2 && smp.count == 1 && !input_.count &&
                    uart_.bulk == SerialState::Direct) {
                    pollfd control{0, POLLIN, 0};
                    const timespec timeout{0, 250000};
                    if (ppoll(&control, 1, &timeout, nullptr) > 0 ||
                        __atomic_load_n(&run_->immediate_exit, __ATOMIC_ACQUIRE)) {
                        // Service the control command before retrying. Never
                        // take a frame out of order or consume it here.
                        const uint16_t retry = 0xfffe;
                        std::memcpy(data, &retry, 2);
                        return -1;
                    }
                }
                const uint16_t size = input_.next(uart_);
                std::memcpy(data, &size, 2);
                break;
            }
            if (io.port == 0x4f0) {
                constexpr uint32_t signature = 0x32435654; // TVC2
                const bool reading = io.direction == KVM_EXIT_IO_IN;
                if (io.size == 4 && n == 4) {
                    if (reading) {
                        const uint32_t status = signature | (uart_.is_bulk() ? 0x80000000u : 0u);
                        std::memcpy(data, &status, 4);
                    } else if (!std::memcmp(data, &signature, 4) && !uart_.count && !input_.count) {
                        uart_.bulk = SerialState::Bulk;
                    }
                } else if (uart_.is_bulk() && reading && io.size == 2 && n == 2) {
                    const uint16_t size = input_.available();
                    std::memcpy(data, &size, 2);
                } else if (uart_.is_bulk() && reading && io.size == 1) {
                    input_.receive(data, unsigned(n));
                } else if (uart_.is_bulk() && !reading && io.size == 2 && n == 2) {
                    uint16_t size;
                    std::memcpy(&size, data, 2);
                    if (!size || size > 64) break;
                    kvm_regs regs{};
                    KVM(cpu_, KVM_GET_REGS, &regs);
                    const uint64_t words[] = {regs.r8, regs.r9, regs.r10, regs.r11,
                                              regs.r12, regs.r13, regs.r14, regs.r15};
                    const auto* bytes = reinterpret_cast<const uint8_t*>(words);
                    while (size) {
                        const ssize_t written = ::write(1, bytes, size);
                        if (written < 0 && errno == EINTR) continue;
                        require(written > 0, "guest console output failed");
                        bytes += written;
                        size -= written;
                    }
                } else if (reading) std::memset(data, 0xff, n);
                break;
            }
            if ((io.port == 0x60 || io.port == 0x64) && n == 1) {
                const bool status = io.port == 0x64;
                if (io.direction == KVM_EXIT_IO_IN) {
                    *data = keyboard.read(status);
                    if (!status) keyboard_irq();
                } else {
                    if (status && *data == 0xfe) return -2;
                    keyboard.write(status, *data);
                    if (!status) keyboard_irq();
                }
                break;
            }
#endif
            const bool com1 = io.port >= 0x3f8 && io.port < 0x400 && io.count == 1 && io.size == 1;
            if (io.direction == KVM_EXIT_IO_IN) {
                if (com1) *data = read_uart(io.port - 0x3f8);
                else std::memset(data, io.port == 0x71 || io.port == 0x64 ? 0 : 0xff, n);
            } else if (com1) {
                int ch = write_uart(io.port - 0x3f8, *data);
                if (ch >= 0) return ch;
            } else if (io.port == 0x64 && n == 1 && *data == 0xfe) return -2;
            break;
        }
        case KVM_EXIT_MMIO: {
            io_pending_ = true;
            auto& m = run_->mmio;
#ifdef TACHYON_API
            if (devices && devices->access(m.phys_addr, m.data, m.len, m.is_write)) break;
            const uint64_t limit = ApiDevices::memory_size();
#else
            constexpr uint64_t limit = RamSize;
#endif
            // A failed emulated access to a guarded page can arrive as
            // MMIO. Never return an unmapped-device value for guest RAM.
            if (m.phys_addr < limit) {
                require(m.len && m.len <= sizeof(m.data) && m.len <= limit - m.phys_addr,
                        "invalid KVM RAM access");
                auto* ptr = static_cast<uint8_t*>(memory_) + m.phys_addr;
                require(fault && fault(opaque, uintptr_t(ptr)) &&
                        fault(opaque, uintptr_t(ptr + m.len - 1)), "unresolved RAM access");
                if (m.is_write) std::memcpy(ptr, m.data, m.len);
                else std::memcpy(m.data, ptr, m.len);
            } else if (!m.is_write) std::memset(m.data, 0xff, sizeof(m.data));
            break;
        }
        case KVM_EXIT_INTR: return -1;
        case KVM_EXIT_SYSTEM_EVENT: case KVM_EXIT_SHUTDOWN: case KVM_EXIT_HLT: return -2;
        default: {
            char error[144];
            std::snprintf(error, sizeof(error), "unexpected KVM exit %u (detail %#llx)",
                          run_->exit_reason, static_cast<unsigned long long>(run_->hw.hardware_exit_reason));
            throw std::runtime_error(error);
        }
        }
    }
}

} // namespace tachyon
#endif
