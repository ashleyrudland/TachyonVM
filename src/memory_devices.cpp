// Virtio 1.2 §§5.5 and 5.15. The guest controls every descriptor and PFN.
// Only mapped guest bytes may be released, even for overlapping ranges.
#include "memory_devices.hpp"
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

namespace tachyon::virtio {
namespace {
constexpr uint64_t MiB = 1ull << 20, Stats = 1u << 1, DeflateOOM = 1u << 2,
                   Hint = 1u << 3, Reporting = 1u << 5, Inaccessible = 1u << 1;
constexpr uint32_t Done = 1;

uint64_t features(const BalloonConfig& c) {
    return (c.stats_polling_interval_s ? Stats : 0) | (c.deflate_on_oom ? DeflateOOM : 0) |
           (c.free_page_hinting ? Hint : 0) | (c.free_page_reporting ? Reporting : 0);
}

uint64_t now_ns() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
}

uint32_t reg(const void* config, unsigned size, unsigned offset, unsigned len) {
    if (len > 4 || offset >= size || len > size - offset) return 0;
    uint32_t value = 0;
    std::memcpy(&value, static_cast<const uint8_t*>(config) + offset, len);
    return value;
}

void release(const Memory& memory, uint64_t addr, uint64_t bytes, Reclaim callback, void* ctx) {
    if (!bytes || bytes > UINT64_MAX - addr) return;
    auto* data = memory.map(addr, bytes);
    if (!data) return;
    if (callback) {
        callback(ctx, addr, bytes);
        return;
    }
    // Guest PFNs always use 4 KiB. On a 16 KiB host a partially covered
    // page can contain unrelated, live guest data. Leave such pages alone.
    const uint64_t page = getpagesize();
    const auto skip = (page - uintptr_t(data) % page) % page;
    if (skip >= bytes) return;
    const auto length = (bytes - skip) / page * page;
    if (!length) return;
#ifdef MADV_FREE_REUSABLE
    if (madvise(data + skip, length, MADV_FREE_REUSABLE) == 0) return;
#endif
    madvise(data + skip, length, MADV_DONTNEED);
}
} // namespace

Balloon::Balloon(Memory ram, BalloonConfig config)
    : Device(ram, 5, 2 + (config.stats_polling_interval_s != 0) +
             config.free_page_hinting + config.free_page_reporting, features(config)),
      config_(config) {
    if (config.amount_mib > ram.size / MiB || config.amount_mib > UINT32_MAX / 256)
        throw std::invalid_argument("balloon exceeds guest memory");
    reset();
}

void Balloon::reset() {
    stats_ = BalloonStats{};
    stats_.target_pages = config_.amount_mib * 256;
    release_stats_ = acknowledge_ = false;
    due_ns_ = 0;
}

void Balloon::device_state(DeviceState& state) {
    state.match(config_.amount_mib);
    state.match(config_.stats_polling_interval_s);
    state.match(stats_.target_pages);
    state.value(stats_.actual_pages);
    state.value(stats_.host_cmd);
    state.value(stats_.guest_cmd);
    state.value(stats_.valid);
    state.require(!(stats_.valid & ~0xffffu));
    for (auto& v : stats_.values) state.value(v);
    state.value(last_run_);
    state.value(acknowledge_);
    // A statistics request holds its descriptor in the saved ring. Do not
    // complete or resubmit it here. Resume the timer from its saved delay.
    const uint64_t now = now_ns();
    uint64_t wait = !due_ns_ ? 0 : due_ns_ > now ? due_ns_ - now : 1;
    state.value(wait);
    state.require(wait <= uint64_t(config_.stats_polling_interval_s) * 1000000000);
    if (state.loading()) {
        release_stats_ = false;
        due_ns_ = wait ? now + wait : 0;
    }
}

bool Balloon::resize(uint32_t mib) {
    if (!active() || mib > memory_.size / MiB || mib > UINT32_MAX / 256) return false;
    config_.amount_mib = mib;
    stats_.target_pages = mib * 256;
    changed();
    return true;
}

uint32_t Balloon::config_read(unsigned off, unsigned len) const {
    const uint32_t space[] = {stats_.target_pages, stats_.actual_pages, stats_.host_cmd};
    return reg(space, sizeof(space), off, len);
}

void Balloon::config_write(unsigned off, uint32_t value, unsigned len) {
    if (off < 4 || off >= 8 || len > 8 - off) return;
    std::memcpy(reinterpret_cast<uint8_t*>(&stats_.actual_pages) + (off - 4), &value, len);
}

void Balloon::discard(uint64_t addr, uint64_t bytes) {
    release(memory_, addr, bytes, reclaim, reclaim_context);
}

void Balloon::inflate(const Chain& chain) {
    uint32_t pages[256];
    if (chain.readable > sizeof(pages) || chain.readable % 4 ||
        !chain.read(0, pages, chain.readable)) return;
    const unsigned count = chain.readable / 4;
    std::sort(pages, pages + count);
    // Coalesce neighbours and duplicate PFNs, widening before the addition.
    for (unsigned i = 0; i < count;) {
        const uint64_t first = pages[i++];
        uint64_t end = first + 1;
        while (i < count && pages[i] <= end) end = uint64_t(pages[i++]) + 1;
        discard(first << 12, (end - first) << 12);
    }
}

int Balloon::collect(const Chain& chain) {
    if (chain.readable <= 256 * 10) {
        uint8_t report[256 * 10];
        if (chain.read(0, report, chain.readable)) {
            for (unsigned i = 0; i + 10 <= chain.readable; i += 10) {
                uint16_t tag;
                std::memcpy(&tag, report + i, sizeof(tag));
                if (tag >= 16) continue;
                std::memcpy(stats_.values + tag, report + i + 2, 8);
                stats_.valid |= 1u << tag;
            }
        }
    }
    // A stats descriptor remains outstanding until the host returns it to
    // solicit a new report. Defer it in the ring without retaining guest pointers.
    if (!due_ns_) due_ns_ = now_ns() + 1000000000ull * config_.stats_polling_interval_s;
    if (!release_stats_) return -1;
    release_stats_ = false;
    return 0;
}

void Balloon::request_stats() {
    due_ns_ = now_ns() + 1000000000ull * config_.stats_polling_interval_s;
    if (!active() || !(negotiated_ & Stats)) return;
    release_stats_ = true;
    drain(2);
    release_stats_ = false;
}

void Balloon::poll() {
    if (due_ns_ && now_ns() >= due_ns_) request_stats();
}

bool Balloon::set_interval(uint16_t seconds) {
    if (seconds == config_.stats_polling_interval_s) return true;
    if (!seconds || !config_.stats_polling_interval_s) return false;
    config_.stats_polling_interval_s = seconds;
    request_stats();
    return true;
}

bool Balloon::start_hinting(bool acknowledge) {
    if (!active() || !(negotiated_ & Hint)) return false;
    ++last_run_;
    if (last_run_ <= Done || last_run_ == UINT32_MAX) last_run_ = Done + 1;
    stats_.host_cmd = last_run_;
    acknowledge_ = acknowledge;
    changed();
    return true;
}

bool Balloon::stop_hinting() {
    if (!active() || !(negotiated_ & Hint)) return false;
    stats_.host_cmd = Done;
    acknowledge_ = false;
    changed();
    return true;
}

int Balloon::process(unsigned queue, Chain& chain) {
    if (queue == 0) inflate(chain);
    if (queue < 2) return 0; // Deflate gives pages back without accessing RAM.
    // Linux packs optional queues in the order of the negotiated features.
    unsigned next = 2;
    if ((negotiated_ & Stats) && queue == next++) return collect(chain);
    if ((negotiated_ & Hint) && queue == next++) {
        uint32_t command;
        if (chain.readable) {
            if (chain.readable != 4 || !chain.read(0, &command, 4)) return 0;
            stats_.guest_cmd = command;
            if (command <= Done && acknowledge_ && stats_.host_cmd > Done) stop_hinting();
        }
        // A previous run's pages may already be in use by the guest.
        if (stats_.host_cmd <= Done || stats_.guest_cmd != stats_.host_cmd) return 0;
    } else if (!(negotiated_ & Reporting) || queue != next) {
        return 0;
    }
    for (unsigned i = 0; i < chain.count; ++i) {
        const Segment& seg = chain.segments[i];
        if (seg.writable) discard(seg.addr, seg.len);
    }
    return 0;
}

Hotplug::Hotplug(Memory ram, HotplugConfig c, Memory region)
    : Device(ram, 24, 1, Inaccessible), region_(region),
      status_{c.block_size_mib, c.total_size_mib, c.slot_size_mib, 0, 0} {
    const uint32_t b = c.block_size_mib, s = c.slot_size_mib, n = c.total_size_mib;
    if (b < 2 || (b & (b - 1)) || s < 128 || s % b || n < s || n % s ||
        !region.ram || region.size != MiB * n || region.base % (MiB * b) ||
        region.size > UINT64_MAX - region.base || ram.size > UINT64_MAX - ram.base ||
        (region.base < ram.base + ram.size && ram.base < region.base + region.size))
        throw std::invalid_argument("invalid virtio-mem region or block/slot size");
    blocks_.resize(n / b);
}

bool Hotplug::accept_features(uint64_t accepted) const {
    return (accepted & Inaccessible) != 0;
}

void Hotplug::device_state(DeviceState& state) {
    state.match(region_.base);
    state.match(region_.size);
    state.match(status_.block_size_mib);
    state.match(status_.total_size_mib);
    state.match(status_.slot_size_mib);
    state.value(status_.plugged_size_mib);
    state.value(status_.requested_size_mib);
    state.value(usable_);
    const uint64_t block = MiB * status_.block_size_mib;
    state.require(usable_ <= region_.size && usable_ % (MiB * status_.slot_size_mib) == 0 &&
                  status_.requested_size_mib <= status_.total_size_mib &&
                  status_.requested_size_mib % status_.block_size_mib == 0);
    state.bytes(blocks_.data(), unsigned(blocks_.size()));
    uint64_t total = 0;
    for (unsigned i = 0; i < blocks_.size(); ++i) {
        if (!blocks_[i]) continue;
        state.require(blocks_[i] == 1 && (i + 1) * block <= usable_);
        total += block;
    }
    state.require(total == MiB * status_.plugged_size_mib);

    // Preserve only plugged blocks. Each MiB has a bitmap of nonzero 16 KiB
    // extents, so untouched bytes stay sparse in the fresh anonymous mapping.
    constexpr unsigned page = 16384;
    static const uint8_t zero[page]{};
    for (unsigned i = 0; i < blocks_.size(); ++i) {
        if (!blocks_[i]) continue;
        for (uint64_t off = 0; off < block; off += MiB) {
            auto* data = region_.ram + i * block + off;
            uint64_t present = 0;
            if (!state.loading()) {
                for (unsigned j = 0; j < 64; ++j)
                    if (std::memcmp(data + j * page, zero, page)) present |= 1ull << j;
            }
            state.value(present);
            for (unsigned j = 0; j < 64; ++j)
                if ((present >> j) & 1) state.bytes(data + j * page, page);
        }
    }
}

bool Hotplug::resize(uint32_t mib) {
    if (!active() || mib > status_.total_size_mib || mib % status_.block_size_mib) return false;
    const uint64_t slot = MiB * status_.slot_size_mib;
    const uint64_t target = MiB * mib;
    if (target > usable_) usable_ = (target + slot - 1) / slot * slot;
    status_.requested_size_mib = mib;
    changed();
    return true;
}

uint32_t Hotplug::config_read(unsigned off, unsigned len) const {
    const uint64_t space[] = {MiB * status_.block_size_mib, 0, region_.base, region_.size,
                              usable_, MiB * status_.plugged_size_mib, MiB * status_.requested_size_mib};
    return reg(space, sizeof(space), off, len);
}

void Hotplug::discard(uint64_t addr, uint64_t bytes) {
    release(region_, addr, bytes, reclaim, reclaim_context);
}

int Hotplug::process(unsigned, Chain& chain) {
    // virtio_mem_req and virtio_mem_resp contain explicit wire padding.
    uint8_t req[24];
    if (chain.readable != sizeof(req) || chain.writable < 10 || !chain.read(0, req, sizeof(req)))
        return 0;
    uint16_t kind, count;
    uint64_t addr;
    std::memcpy(&kind, req, 2);
    std::memcpy(&addr, req + 8, 8);
    std::memcpy(&count, req + 16, 2);
    enum : uint16_t { Plug, Unplug, UnplugAll, State };
    enum : uint16_t { Ack = 0, Nack = 1, Error = 3 };
    uint16_t reply[5] = {Error, 0, 0, 0, 0};
    const uint64_t block = MiB * status_.block_size_mib;
    const uint64_t offset = addr - region_.base;
    const uint64_t bytes = block * count;
    if (kind == UnplugAll) {
        if (status_.plugged_size_mib) discard(region_.base, usable_);
        for (auto& b : blocks_) b = 0;
        status_.plugged_size_mib = 0;
        usable_ = 0;
        reply[0] = Ack;
    } else if (addr >= region_.base && count && offset % block == 0 &&
               offset < usable_ && bytes <= usable_ - offset) {
        const uint64_t first = offset / block;
        unsigned plugged = 0;
        for (unsigned i = 0; i < count; ++i) plugged += blocks_[first+i];
        if (kind == State) {
            reply[0] = Ack;
            reply[4] = !plugged ? 1 : plugged == count ? 0 : 2;
        } else if (kind == Plug && !plugged) {
            if (MiB * status_.plugged_size_mib + bytes > MiB * status_.requested_size_mib) {
                reply[0] = Nack;
            } else {
                for (unsigned i = 0; i < count; ++i) blocks_[first+i] = 1;
                status_.plugged_size_mib += count * status_.block_size_mib;
                reply[0] = Ack;
            }
        } else if (kind == Unplug && plugged == count) {
            discard(addr, bytes);
            for (unsigned i = 0; i < count; ++i) blocks_[first+i] = 0;
            status_.plugged_size_mib -= count * status_.block_size_mib;
            reply[0] = Ack;
        }
    }
    return chain.write(0, reply, sizeof(reply)) ? int(sizeof(reply)) : 0;
}

} // namespace tachyon::virtio
