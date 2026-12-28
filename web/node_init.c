// Minimal Linux PID 1. Hand only the serial FDs to a non-root Node process.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <termios.h>
#include <unistd.h>

static void fail(const char *step) {
    dprintf(2, "\n!init %s errno=%d\n", step, errno);
    for (;;) pause();
}

#define DENY(n) BPF_JUMP(BPF_JMP|BPF_JEQ|BPF_K, SYS_##n, 0, 1), \
                BPF_STMT(BPF_RET|BPF_K, SECCOMP_RET_ERRNO | EPERM)

static void isolate(void) {
    // No NIC is attached. Also reject socket creation, even for loopback,
    // Unix sockets and vsock. No sockets are inherited by PID 1.
    struct sock_filter filter[] = {
        BPF_STMT(BPF_LD|BPF_W|BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP|BPF_JEQ|BPF_K, AUDIT_ARCH_AARCH64, 1, 0),
        BPF_STMT(BPF_RET|BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD|BPF_W|BPF_ABS, offsetof(struct seccomp_data, nr)),
        DENY(socket), DENY(connect), DENY(bind), DENY(listen),
        DENY(io_uring_setup), DENY(mount), DENY(umount2), DENY(pivot_root),
        DENY(ptrace), DENY(setns), DENY(unshare), DENY(bpf),
        BPF_STMT(BPF_RET|BPF_K, SECCOMP_RET_ALLOW)
    };
    struct sock_fprog program = {sizeof(filter) / sizeof(filter[0]), filter};
    struct rlimit core = {0, 0}, files = {128, 128}, processes = {48, 48};
    if (setrlimit(RLIMIT_CORE, &core) || setrlimit(RLIMIT_NOFILE, &files) ||
        setrlimit(RLIMIT_NPROC, &processes)) fail("limits");
    if (setgroups(0, NULL) || setgid(65534) || setuid(65534)) fail("drop privileges");
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
        prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program)) fail("seccomp");
}

int main(void) {
    if (getpid() != 1) return 1;
    int fd = open("/dev/ttyS0", O_RDWR | O_NOCTTY);
    struct termios tty;
    if (fd < 0 || tcgetattr(fd, &tty)) fail("serial");
    cfmakeraw(&tty);
    if (tcsetattr(fd, TCSANOW, &tty)) fail("serial raw mode");
    for (int i = 0; i < 3; ++i) if (dup2(fd, i) != i) fail("stdio");
    if (fd > 2) close(fd);
    if (write(1, "\n!linux\n", 8) != 8) fail("ready");
    unsigned long flags = MS_NOSUID | MS_NODEV | MS_NOEXEC;
    if (mount("proc", "/proc", "proc", flags | MS_RDONLY, NULL)) fail("proc");
    if (mount("tmpfs", "/tmp", "tmpfs", flags, "size=16m,mode=1777")) fail("tmpfs");
    if (chdir("/tmp")) fail("chdir");
    isolate();
    char *args[] = {"/usr/bin/node", "--max-old-space-size=128", "/app.js", NULL};
    char *env[] = {"HOME=/tmp", "PATH=/usr/bin", "LANG=C", "TZ=UTC", NULL};
    execve(args[0], args, env);
    fail("node");
}
