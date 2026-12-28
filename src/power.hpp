#pragma once
#include <cstdint>
#include <cstring>

namespace tachyon {

// ARM PL061 with GPIO 0 wired to an active-high power key. The key stays
// depressed until Linux samples it, even if the guest is paused. Model and
// register selection adapted from BloodVM's vmm/gpio.blood (MIT).
class PowerButton {
public:
    static constexpr uint32_t Address = 0x40005000, Irq = 33;

    bool press() {
        if (direction_ & 1) return false;
        down_ = true;
        drive(true);
        return true;
    }

    bool irq() const { return (pending() & enabled_) != 0; }
    bool valid() const { return down_ <= 1; }

    bool access(uint64_t address, void* data, unsigned len, bool write) {
        const uint64_t offset = address - Address;
        if (offset >= 4096 || len > 4096 - offset || (len != 1 && len != 2 && len != 4 && len != 8))
            return false;
        // One byte per word. RAZ/WI on unsupported accesses.
        bool valid = len == 1 || (len == 4 && !(offset & 3));
        if (write) {
            if (valid) store(unsigned(offset), *static_cast<const uint8_t*>(data));
        } else {
            std::memset(data, 0, len);
            if (valid) *static_cast<uint8_t*>(data) = load(unsigned(offset));
        }
        return true;
    }

private:
    uint8_t pins_ = 0, direction_ = 0, sense_ = 0, both_ = 0, high_ = 0;
    uint8_t enabled_ = 0, edges_ = 0, alternate_ = 0;
    uint8_t down_ = 0;

    uint8_t pending() const {
        // Edge interrupts are latched until GPIOIC clears them. Level
        // interrupts directly reflect whether the pin matches its polarity.
        return (edges_ & ~sense_) | (sense_ & ~(pins_ ^ high_));
    }

    void drive(bool high) {
        const bool changed = bool(pins_ & 1) != high;
        pins_ = (pins_ & ~1u) | unsigned(high);
        if (changed && !(sense_ & 1) && ((both_ & 1) || high == bool(high_ & 1))) edges_ |= 1;
    }

    uint8_t load(unsigned off) {
        if (off < 0x400) {
            const unsigned mask = off >> 2;
            const uint8_t result = pins_ & mask;
            if (down_ && (mask & 1) && !(direction_ & 1)) {
                down_ = false;
                drive(false);
            }
            return result;
        }
        switch (off) {
        case 0x400: return direction_;
        case 0x404: return sense_;
        case 0x408: return both_;
        case 0x40c: return high_;
        case 0x410: return enabled_;
        case 0x414: return pending();
        case 0x418: return pending() & enabled_;
        case 0x420: return alternate_;
        default:
            // AMBA reads the PrimeCell peripheral and component IDs at probe.
            constexpr uint8_t id[] = {0x61, 0x10, 0x04, 0, 0x0d, 0xf0, 0x05, 0xb1};
            return off >= 0xfe0 && !(off & 3) ? id[(off - 0xfe0) / 4] : 0;
        }
    }

    void store(unsigned off, uint8_t bits) {
        if (off < 0x400) {
            const unsigned mask = (off >> 2) & direction_;
            pins_ = (pins_ & ~mask) | (bits & mask);
            return;
        }
        switch (off) {
        case 0x400: direction_ = bits; break;
        case 0x404: sense_ = bits; edges_ &= ~bits; break;
        case 0x408: both_ = bits; break;
        case 0x40c: high_ = bits; break;
        case 0x410: enabled_ = bits; break;
        case 0x41c: edges_ &= ~bits; break;
        case 0x420: alternate_ = bits; break;
        }
    }
};

} // namespace tachyon
