// Minimal Linux PID 1 for the API's optional virtio devices. The host drives
// each resize after the previous UART marker. All t.* arguments are optional.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <linux/input.h>
#include <linux/vm_sockets.h>
#include <termios.h>
#include <unistd.h>

static char cmdline[4096];
static unsigned char data[4096] __attribute__((aligned(4096)));

static void check(const char *name, int ok) {
    printf("%s%s\n", ok ? "ok " : "not ok ", name);
    fflush(stdout);
    // Keep the failed guest alive so the API client can read its console.
    if (!ok) for (;;) pause();
}

static int read_text(const char *path, char *out, size_t capacity) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, out, capacity - 1);
    close(fd);
    if (n <= 0) return 0;
    out[n] = 0;
    return 1;
}

static unsigned setting(const char *key) {
    char *p = strstr(cmdline, key);
    return p ? (unsigned)strtoul(p + strlen(key), NULL, 10) : 0;
}

static void storage_test(unsigned sectors, int pmem) {
    const char *node = pmem ? "/dev/pmem0" : "/dev/vda";
    const char *sys = pmem ? "/sys/block/pmem0/size" : "/sys/block/vda/size";
    const char *marker = pmem ? "TACHYONVM-PMEM-OK" : "TACHYONVM-DISK-OK";
    char size[64] = {0};
    for (int i = 0; i < 100 && !read_text(sys, size, sizeof(size)); ++i)
        usleep(50000);
    check(pmem ? "pmem-size" : "disk-size", strtoull(size, NULL, 10) == sectors);
    int fd = open(node, O_RDWR | O_DIRECT);
    check(pmem ? "pmem-read" : "disk-read", fd >= 0 && pread(fd, data, sizeof(data), 0) == sizeof(data) &&
                                            !memcmp(data, marker, strlen(marker)));
    // This is a labelled, disposable guest disk. Never write to an unlabelled image.
    for (size_t i = 0; i < sizeof(data); ++i) data[i] = (unsigned char)(i * 37 + 15);
    const off_t at = 64 * 1024;
    int ok = pwrite(fd, data, sizeof(data), at) == sizeof(data) && !fsync(fd);
    memset(data, 0, sizeof(data));
    ok = ok && pread(fd, data, sizeof(data), at) == sizeof(data);
    for (size_t i = 0; i < sizeof(data); ++i)
        if (data[i] != (unsigned char)(i * 37 + 15)) ok = 0;
    close(fd);
    check(pmem ? "pmem-write-read" : "disk-write-read", ok);
}

static void swap_test(unsigned sectors) {
    char size[64];
    const char marker[] = "TACHYONVM-DISK-REPLACED";
    int resized = 0;
    for (int i = 0; i < 200; ++i) {
        if (read_text("/sys/block/vda/size", size, sizeof(size)) &&
            strtoull(size, NULL, 10) == sectors) {
            resized = 1;
            break;
        }
        usleep(50000);
    }
    check("disk-resized", resized);
    int fd = open("/dev/vda", O_RDONLY | O_DIRECT);
    check("disk-replaced", fd >= 0 && pread(fd, data, sizeof(data), 0) == sizeof(data) &&
                           !memcmp(data, marker, sizeof(marker) - 1));
    close(fd);
}

static int send_payload(int fd) {
    size_t sent = 0;
    while (sent < sizeof(data)) {
        ssize_t n = send(fd, data + sent, sizeof(data) - sent, MSG_NOSIGNAL);
        if (n <= 0) return 0;
        sent += (size_t)n;
    }
    return 1;
}

static void echo_test(void) {
    int server = socket(AF_VSOCK, SOCK_STREAM, 0);
    struct sockaddr_vm addr = {.svm_family = AF_VSOCK, .svm_port = 7000, .svm_cid = VMADDR_CID_ANY};
    check("vsock-listen", server >= 0 && bind(server, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
                          listen(server, 1) == 0);
    int fd = accept(server, NULL, NULL);
    check("vsock-accept", fd >= 0);
    int ok = recv(fd, data, sizeof(data), MSG_WAITALL) == sizeof(data) && send_payload(fd);
    close(fd);
    close(server);
    check("vsock-echo", ok);
    // Open a second connection from the guest to the host's port socket.
    int client = socket(AF_VSOCK, SOCK_STREAM, 0);
    addr.svm_cid = VMADDR_CID_HOST;
    addr.svm_port = 7001;
    char reply[4];
    check("vsock-connect", client >= 0 && connect(client, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
                           send_payload(client) && recv(client, reply, sizeof(reply), MSG_WAITALL) == sizeof(reply) &&
                           !memcmp(reply, "pong", sizeof(reply)));
    close(client);
}

static void rng_test(void) {
    char names[512] = {0};
    for (int i = 0; i < 100; ++i) {
        if (read_text("/sys/class/misc/hw_random/rng_available", names, sizeof(names)) &&
            strstr(names, "virtio")) break;
        usleep(50000);
    }
    check("rng-present", strstr(names, "virtio") != NULL);
    int fd = open("/dev/hwrng", O_RDONLY | O_NONBLOCK);
    size_t got = 0;
    for (int i = 0; fd >= 0 && i < 200 && got < 512; ++i) {
        ssize_t n = read(fd, data + got, 512 - got);
        if (n > 0) got += (size_t)n;
        else if (n < 0 && errno != EAGAIN && errno != EINTR) break;
        else usleep(25000);
    }
    if (fd >= 0) close(fd);
    check("rng-read", got == 512 && memcmp(data, data + 256, 256) != 0);
}

static long total_kib(void) {
    char info[1024];
    long total = 0;
    if (!read_text("/proc/meminfo", info, sizeof(info)) ||
        sscanf(info, "MemTotal: %ld", &total) != 1) return -1;
    return total;
}

static void wait_for(const char *name, long threshold, int growing) {
    long total = 0;
    for (int i = 0; i < 300; ++i) {
        total = total_kib();
        if (total > 0 && (growing ? total >= threshold : total <= threshold)) {
            check(name, 1);
            return;
        }
        usleep(50000);
    }
    printf("MemTotal %ld KiB, expected %s %ld KiB\n", total, growing ? ">=" : "<=", threshold);
    check(name, 0);
}

// Stop in a blocking UART read until a fresh worker restores this instance.
static void checkpoint(const char *name) {
    int fd = open("/dev/ttyS0", O_RDWR | O_NOCTTY);
    struct termios t;
    check("checkpoint-uart", fd >= 0 && tcgetattr(fd, &t) == 0);
    cfmakeraw(&t);
    check(name, tcsetattr(fd, TCSANOW, &t) == 0);
    char c;
    check("checkpoint-resumed", read(fd, &c, 1) == 1 && c == 'r');
    close(fd);
}

static void check_plugged_data(long base_kib) {
    // Touch more than all original usable RAM, forcing some of these
    // anonymous pages into the new memory bank even without NUMA support.
    size_t bytes = ((size_t)base_kib + 16384) * 1024;
    volatile uint32_t *pages = mmap(NULL, bytes, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check("hotplug-allocation", pages != MAP_FAILED);
    for (size_t i = 0; i < bytes / sizeof(*pages); i += 1024)
        pages[i] = (uint32_t)i ^ 0x8ae270ab;
    checkpoint("hotplug-filled");
    int intact = 1;
    for (size_t i = 0; i < bytes / sizeof(*pages); i += 1024)
        if (pages[i] != ((uint32_t)i ^ 0x8ae270ab)) intact = 0;
    check("hotplug-intact", intact && !munmap((void *)pages, bytes));
}

static void power_test(void) {
    // Match the actual GPIO input device instead of assuming evdev numbering.
    int fd = -1;
    for (int i = 0; i < 32; ++i) {
        char path[64], name[128] = {0};
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int candidate = open(path, O_RDONLY | O_NONBLOCK);
        if (candidate < 0) continue;
        if (ioctl(candidate, EVIOCGNAME(sizeof(name)), name) >= 0 && strstr(name, "gpio-keys")) {
            fd = candidate;
            break;
        }
        close(candidate);
    }
    check("power-listening", fd >= 0);
    int events = 0;
    for (int i = 0; i < 100 && events < 2; ++i) {
        struct pollfd wait = {.fd = fd, .events = POLLIN};
        if (poll(&wait, 1, 100) <= 0) continue;
        struct input_event event;
        if (read(fd, &event, sizeof(event)) != sizeof(event)) continue;
        if (event.type == EV_KEY && event.code == KEY_POWER && event.value == (events ? 0 : 1))
            ++events;
    }
    close(fd);
    check("power-press-release", events == 2);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    check("mount", mount("dev", "/dev", "devtmpfs", 0, NULL) == 0 &&
                   mount("proc", "/proc", "proc", 0, NULL) == 0 &&
                   mount("sys", "/sys", "sysfs", 0, NULL) == 0);
    check("cmdline", read_text("/proc/cmdline", cmdline, sizeof(cmdline)));
    unsigned disk = setting("t.disk="), balloon = setting("t.balloon=");
    unsigned hotplug = setting("t.hotplug=");
    if (setting("t.cpus=")) check("cpu-count", sysconf(_SC_NPROCESSORS_ONLN) == setting("t.cpus="));
    if (setting("t.snapshot=")) checkpoint("devices-ready");
    if (disk) storage_test(disk, 0);
    if (setting("t.swap=")) swap_test(setting("t.swap="));
    if (setting("t.pmem=")) storage_test(setting("t.pmem="), 1);
    if (setting("t.rng=")) rng_test();
    if (setting("t.vsock=")) echo_test();
    if (hotplug) {
        const char mode[] = "online_movable\n";
        int fd = open("/sys/devices/system/memory/auto_online_blocks", O_WRONLY);
        check("hotplug-online", fd >= 0 && write(fd, mode, sizeof(mode)-1) == sizeof(mode)-1);
        close(fd);
    }
    long base = total_kib();
    check("meminfo", base > 0);
    printf("MemTotal %ld KiB\nguest waiting\n", base);
    if (balloon) {
        wait_for("balloon-grew", base - (long)balloon * 1024 + 1024, 0);
        wait_for("balloon-shrank", base, 1);
    }
    if (hotplug) {
        // Linux reserves a small part of added RAM for struct page metadata.
        wait_for("memory-plugged", base + (long)hotplug * 960, 1);
        if (setting("t.snapshot=")) check_plugged_data(base);
        wait_for("memory-unplugged", base, 0);
    }
    if (setting("t.power=")) power_test();
    puts("guest done");
    for (;;) pause();
}
