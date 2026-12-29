#pragma once
#include <cstdint>

namespace tachyon {
// Only the 16550 registers and hardware FIFO belong to the VM image.
struct SerialState {
    uint16_t divisor;
    uint8_t ier, lcr, mcr, scratch, tx_pending, fifo[16], head, count;
    // Use the old trailing padding byte. Only an explicit x86 handshake
    // switches the standard COM1 data path to notification mode.
    uint8_t bulk;
    static constexpr uint8_t Bulk = 0xb2, Direct = 0xb3;
    bool is_bulk() const { return bulk == Bulk || bulk == Direct; }
};

static_assert(sizeof(SerialState) == 26);

#ifdef TACHYON_API
// Host console input remains outside the snapshot, like unread stdin. Keep
// one bounded window close to the vCPU so a guest draining a packet does not
// have to wait for another server scheduling turn at every FIFO boundary.
struct SerialInput {
    uint8_t bytes[4096];
    unsigned head = 0, count = 0;

    bool notified = false;

    unsigned available() {
        notified = false;
        return count;
    }
    // In Direct mode the agent checks this queue before blocking, so
    // arrivals need no synthetic wake byte. Preserve that decision across
    // snapshots in the existing bulk mode byte.
    unsigned next(SerialState& u) {
        u.bulk = count ? SerialState::Direct : SerialState::Bulk;
        return available();
    }
    void receive(uint8_t* dest, unsigned n) {
        for (unsigned i = 0; i < n; ++i) {
            if (!count) { dest[i] = 0; continue; }
            dest[i] = bytes[head];
            head = (head + 1) % sizeof(bytes);
            --count;
        }
    }
    void refill(SerialState& u) {
#ifdef __x86_64__
        if (u.bulk == SerialState::Direct) return;
        if (u.bulk == SerialState::Bulk) {
            if (count && !notified && !u.count) {
                u.fifo[u.head] = 1;
                u.count = 1;
                notified = true;
            }
            return;
        }
#endif
        while (count && u.count < sizeof(u.fifo)) {
            u.fifo[(u.head + u.count++) % sizeof(u.fifo)] = bytes[head];
            head = (head + 1) % sizeof(bytes);
            --count;
        }
    }
    unsigned append(SerialState& u, const uint8_t* data, unsigned size) {
        unsigned used = 0;
        while (used < size && count < sizeof(bytes))
            bytes[(head + count++) % sizeof(bytes)] = data[used++];
        refill(u);
        return used;
    }
};
#endif
} // namespace tachyon
