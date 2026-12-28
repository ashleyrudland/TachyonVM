// PID 1 of a disposable emulated ARM Linux host. Exercise real KVM ioctls
// and the monitor's control protocol without reporting emulator timings.
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int command_fd, serial_fd, reply_fd;
static pid_t child;

static void halt(void) {
    reboot(RB_POWER_OFF);
    for (;;) pause();
}
static void need(int ok, const char *message) {
    if (!ok) {
        fprintf(stderr, "ARM KVM FAIL: %s\n", message);
        halt();
    }
}
static unsigned char byte(int fd) {
    unsigned char value;
    need(read(fd, &value, 1) == 1, "unexpected EOF");
    return value;
}
static void ready(void) { need(byte(reply_fd) == 'K', "bad monitor reply"); }
static void command(char op) {
    need(write(command_fd, &op, 1) == 1, "monitor control");
    ready();
}
static void ack(void) {
    while (byte(serial_fd) != 1) {}
}

static void launch(int boot, int busy) {
    int in[2], out[2], done[2];
    need(!pipe(in) && !pipe(out) && !pipe(done), "pipe");
    child = fork();
    need(child >= 0, "fork");
    if (!child) {
        close(in[1]);
        close(out[0]);
        close(done[0]);
        dup2(in[0], 0);
        dup2(out[1], 1);
        char fd[16];
        snprintf(fd, sizeof fd, "%d", done[1]);
        if (boot)
            execl("/tachyonvm", "tachyonvm", "/snap", fd, "/Image",
                  busy ? "/busy.cpio" : "/restored.cpio",
                  busy ? "console=ttyS0 quiet reboot=k panic=1 MIB=200 WINDOW=64 RATE=-1"
                       : "console=ttyS0 quiet reboot=k panic=1", (char *)0);
        else
            execl("/tachyonvm", "tachyonvm", "/snap", fd, (char *)0);
        _exit(1);
    }
    close(in[0]);
    close(out[1]);
    close(done[1]);
    command_fd = in[1];
    serial_fd = out[0];
    reply_fd = done[0];
    ready();
    command(!boot && busy ? 'L' : 'B');
    if (boot || !busy) ack();
}

static void stop(void) {
    int status = 0;
    close(command_fd);
    need(waitpid(child, &status, 0) == child && status == 0, "monitor exit");
    close(serial_fd);
    close(reply_fd);
}

static long milliseconds(void) {
    struct timespec now;
    need(!clock_gettime(CLOCK_MONOTONIC, &now), "host clock");
    return now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

// busy.c resets its clock after printing a line. A pause during the UART
// write is therefore invisible. Repeat the probe if it landed in that window.
static void probe_clock(void) {
    struct pollfd serial = {serial_fd, POLLIN, 0};
    for (int attempt = 0; attempt < 8; ++attempt) {
        usleep(100000);
        command('P');
        usleep(200000);
        command('U');
        char line[64];
        int n = 0;
        long until = milliseconds() + 1000;
        while (milliseconds() < until && poll(&serial, 1, 200) == 1) {
            unsigned char c = byte(serial_fd);
            if (c == '\n') {
                line[n] = 0;
                int gap = 0;
                if (sscanf(line, "gap %d", &gap) == 1 && gap >= 100000) return;
                n = 0;
            } else if (n < 63) line[n++] = c;
        }
    }
    need(0, "restored guest clock");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (getpid() != 1) return 2;
    need(!mount("devtmpfs", "/dev", "devtmpfs", 0, NULL), "devtmpfs");
    need(!mount("proc", "/proc", "proc", 0, NULL), "proc");
    need(!access("/dev/kvm", R_OK | W_OK), "/dev/kvm");
    puts("ARM KVM available");
    launch(1, 0);
    usleep(300000);
    command('P');
    command('S');
    command('I');
    stop();
    launch(0, 0);
    for (const char *p = "swf"; *p; ++p) {
        command(*p);
        ack();
    }
    stop();
    puts("ARM KVM full snapshot, byte verification and fresh pswf restore passed");
    launch(1, 1);
    usleep(300000);
    command('V');
    command('X');
    uint32_t changed = 0;
    need(read(reply_fd, &changed, sizeof changed) == sizeof changed && changed, "no changed pages");
    stop();
    printf("ARM KVM live byte verification passed, %u pages changed concurrently\n", changed);
    launch(0, 1);
    probe_clock();
    stop();
    puts("ARM KVM live restore and clock probe passed");
    puts("ARM KVM PASS");
    halt();
}
