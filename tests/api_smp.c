// PID 1 pins one worker to each virtual CPU. A probe succeeds only if all of
// them execute on their assigned CPU again after the request.
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/mount.h>

enum { Max = 8 };
static unsigned sequence, observed[Max];
static int console;
static void fail(const char *reason) {
    dprintf(console, "SMP failure %s\n", reason);
    for (;;) pause();
}

static void *observe(void *arg) {
    unsigned cpu = (unsigned)(uintptr_t)arg;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set)) fail("pin");
    for (;;) {
        unsigned n = __atomic_load_n(&sequence, __ATOMIC_ACQUIRE);
        if (n != __atomic_load_n(observed + cpu, __ATOMIC_RELAXED)) {
            if (sched_getcpu() != (int)cpu) fail("affinity");
            __atomic_store_n(observed + cpu, n, __ATOMIC_RELEASE);
        }
        usleep(500);
    }
    return NULL;
}

int main(void) {
    console = open("/dev/ttyS0", O_RDWR | O_NOCTTY);
    struct termios t;
    if (console < 0 || tcgetattr(console, &t)) return 1;
    cfmakeraw(&t);
    if (tcsetattr(console, TCSANOW, &t)) fail("raw UART");
    if (mount("proc", "/proc", "proc", 0, NULL)) fail("proc mount");
    char cmdline[2048];
    int fd = open("/proc/cmdline", O_RDONLY);
    ssize_t len = read(fd, cmdline, sizeof(cmdline)-1);
    if (len <= 0) fail("cmdline");
    close(fd);
    cmdline[len] = 0;
    char *option = strstr(cmdline, "t.cpus=");
    int count = option ? atoi(option + 7) : 2;
    int online = (int)sysconf(_SC_NPROCESSORS_ONLN);
    dprintf(console, "online %d expected %d\n", online, count);
    if (count <= 0 || count > Max || online != count) fail("online count");
    for (int i = 0; i < count; ++i) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, observe, (void *)(uintptr_t)i)) fail("pthread_create");
    }
    for (;;) {
        unsigned n = __atomic_add_fetch(&sequence, 1, __ATOMIC_ACQ_REL);
        for (int i = 0; i < count; ++i) {
            for (int j = 0; __atomic_load_n(observed + i, __ATOMIC_ACQUIRE) != n; ++j) {
                if (j >= 5000) fail("worker timeout");
                usleep(500);
            }
        }
        if (write(console, "\1", 1) != 1) fail("reply");
        unsigned char command;
        if (read(console, &command, 1) != 1) fail("probe");
        if (command == 'd') {
            // Arm a delayed probe inside the guest. An HTTP pause must stop
            // this reply even when the host sends no further console data.
            if (write(console, "\1", 1) != 1) fail("delayed reply");
            usleep(250000);
        } else if (command != 'p') fail("probe");
    }
}
