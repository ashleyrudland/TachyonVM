#pragma once
#include <cstdint>

namespace tachyon {
// Minimal i8042 with scan set 2. As in BloodVM's MIT-licensed controller,
// guest commands are acknowledged and the host can inject Ctrl+Alt+Delete.
struct Keyboard {
    uint8_t control = 5, output = 0, pending = 0;
    uint8_t data[16]{}, head = 0, count = 0;
    bool valid() const { return head < sizeof(data) && count <= sizeof(data); }
    void push(uint8_t value) {
        if (count < sizeof(data)) {
            data[(head + count) % sizeof(data)] = value;
            ++count;
        }
    }
    bool press() {
        if (count > sizeof(data) - 4) return false;
        push(0x14);
        push(0x11);
        push(0xe0);
        push(0x71);
        return true;
    }
    uint8_t read(bool status) {
        if (status) return 0x10 | (pending ? 8 : 0) | (count ? 1 : 0);
        if (!count) return 0;
        --count;
        auto value = data[head];
        head = (head + 1) % sizeof(data);
        return value;
    }
    void write(bool command, uint8_t value) {
        if (command) {
            switch (value) {
                case 0x20: push(control); break;
                case 0x60: head = count = 0; pending = value; break;
                case 0xd0: push(output); break;
                case 0xd1: pending = value; break;
                case 0xaa: push(0x55); break;
                case 0xab: push(0); break;
                case 0xad: control |= 0x10; break;
                case 0xae: control &= ~0x10; break;
            }
        } else {
            if (pending == 0x60) control = value;
            else if (pending == 0xd1) output = value;
            else push(0xfa);
            pending = 0;
        }
    }
};
} // namespace tachyon
