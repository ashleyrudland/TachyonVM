// Exercise the shared KVM UART without /dev/kvm or an IRQ controller.
#include "uart.hpp"
#include <cerrno>
#include <cstdio>
#include <stdexcept>
#include <unistd.h>

namespace tachyon {
struct Machine {
    SerialState uart_{};
    SerialInput input_;
    struct { unsigned count = 1; } smp;
    unsigned pulses = 0;
    void pulse() { ++pulses; }
    void send(unsigned char);
    unsigned queue_serial(const uint8_t*, unsigned);
    uint8_t read_uart(unsigned);
    int write_uart(unsigned, uint8_t);
};
#include "kvm_uart.inc"
}

void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

int main() try {
    tachyon::Machine vm;
    vm.write_uart(1, 1);
    uint8_t data[8193];
    for (unsigned i = 0; i < sizeof(data); ++i) data[i] = uint8_t(i ^ (i >> 8));
    // Fill both the 16-byte device FIFO and the host queue. A partial
    // acknowledgement leaves the unaccepted suffix with the caller.
    unsigned sent = 0;
    while (true) {
        unsigned n = vm.queue_serial(data + sent, 255);
        sent += n;
        if (n != 255) break;
    }
    check(sent == 16 + sizeof(vm.input_.bytes), "input capacity");
    check(vm.pulses == 1 && vm.uart_.count == 16, "initial RX interrupt");
    check(!vm.queue_serial(data + sent, 1), "input overflow");
    unsigned received = 0;
    while (received < sizeof(data)) {
        check(vm.read_uart(5) & 1, "RX unexpectedly idle");
        check(vm.read_uart(0) == data[received++], "lost or reordered input");
        if (sent < sizeof(data) && received % 11 == 0) {
            unsigned n = sizeof(data) - sent;
            sent += vm.queue_serial(data + sent, n < 29 ? n : 29);
        }
    }
    check(!(vm.read_uart(5) & 1) && vm.read_uart(2) == 0xc1, "RX did not drain");
    check(vm.queue_serial(data, 17) == 17, "short append");
    vm.write_uart(2, 2); // FCR clears the device FIFO only.
    check(vm.read_uart(0) == data[16] && !(vm.read_uart(5) & 1), "FIFO reset");
    vm.pulses = 0;
    vm.write_uart(1, 2);
    for (unsigned i = 0; i < 16; ++i)
        check(vm.write_uart(0, data[i]) == data[i], "lost output");
    check(vm.pulses == 1 && vm.read_uart(2) == 0xc2, "duplicate THRE interrupt");
    check(vm.read_uart(2) == 0xc1, "THRE still pending");
    vm.write_uart(0, 255);
    check(vm.pulses == 2 && vm.read_uart(2) == 0xc2, "missing THRE rearm");
#ifdef __x86_64__
    vm.uart_.bulk = tachyon::SerialState::Bulk;
    vm.write_uart(1, 1);
    check(vm.queue_serial(data, 4096) == 4096 && vm.uart_.count == 1, "one bulk wake");
    vm.write_uart(2, 2);
    check(vm.uart_.count == 1, "lost bulk wake after FIFO reset");
    check(vm.read_uart(0) == 1 && !(vm.read_uart(5) & 1), "wake drained");
    check(vm.input_.available() == 4096, "wrong bulk length");
    uint8_t received_bytes[4096];
    vm.input_.receive(received_bytes, 12);
    check(vm.queue_serial(data + 4096, 17) == 12, "bulk backpressure");
    vm.input_.receive(received_bytes + 12, 4084);
    for (unsigned i = 0; i < 4096; ++i) check(received_bytes[i] == data[i], "bulk payload");
    check(vm.read_uart(0) == 1 && vm.input_.available() == 12, "second bulk wake");
    vm.input_.receive(received_bytes, 13);
    for (unsigned i = 0; i < 12; ++i) check(received_bytes[i] == data[i+4096], "bulk wrap");
    check(!received_bytes[12] && !vm.input_.count, "bulk overread");
    check(vm.queue_serial(data, 17) == 17 && vm.read_uart(0) == 1, "direct handshake wake");
    check(vm.input_.next(vm.uart_) == 17, "direct handshake size");
    const auto pulses = vm.pulses;
    vm.input_.receive(received_bytes, 17);
    check(vm.queue_serial(data, 4096) == 4096 && vm.input_.next(vm.uart_) == 4096,
          "direct back-to-back window");
    check(!vm.uart_.count && vm.pulses == pulses, "direct notification duplicated");
    vm.input_.receive(received_bytes, 4096);
    for (unsigned i = 0; i < 4096; ++i) check(received_bytes[i] == data[i], "direct payload");
    check(!vm.input_.next(vm.uart_), "expected empty direct window");
    check(vm.queue_serial(data, 1) == 1 && vm.pulses == pulses + 1 && vm.read_uart(0) == 1,
          "idle direct reader lost its wake");
    check(vm.input_.next(vm.uart_) == 1, "idle direct reader lost its data");
#endif
    std::puts("KVM UART backpressure, wraparound, FIFO reset and IRQ checks passed");
} catch (const std::exception& e) {
    std::fprintf(stderr, "UART test failed: %s\n", e.what());
    return 1;
}
