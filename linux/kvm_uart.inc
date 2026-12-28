// Single 16550A shared by the arm64 and x86-64 KVM monitors.
void Machine::send(unsigned char ch) {
    auto& u = uart_;
    if (u.count == sizeof(u.fifo)) throw std::runtime_error("serial FIFO full");
    u.fifo[(u.head + u.count++) % sizeof(u.fifo)] = ch;
    if (u.ier & 1) pulse();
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
        if (u.ier & 2) { u.tx_pending = 1; pulse(); }
#ifdef TACHYON_API
        if (smp.count > 1) {
            // Keep writes in the order in which the shared UART handled them.
            ssize_t n;
            do n = ::write(1, &value, 1); while (n < 0 && errno == EINTR);
            if (n != 1) throw std::runtime_error("guest UART output failed");
            return -1;
        }
#endif
        return value;
    case 1: {
        const uint8_t enabled = value & ~u.ier;
        u.ier = value & 15;
        if (!(u.ier & 2)) u.tx_pending = 0;
        if (enabled & 2) { u.tx_pending = 1; pulse(); }
        if ((enabled & 1) && u.count) pulse();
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
        if (--u.count && (u.ier & 1)) pulse();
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

