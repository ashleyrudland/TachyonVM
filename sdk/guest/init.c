// PID 1 for the SDK image. Only the guest agent owns the serial console.
// Keep a reaper for shell grandchildren after a timeout or an early exit.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/audit.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/random.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#if defined(__aarch64__)
#define GUEST_ARCH AUDIT_ARCH_AARCH64
#elif defined(__x86_64__)
#define GUEST_ARCH AUDIT_ARCH_X86_64
#else
#error Unsupported SDK guest architecture
#endif

static void die(const char *stage) {
    dprintf(2, "\n!init %s (%d)\n", stage, errno);
    _exit(1);
}

// A restored VM inherits the kernel RNG state of its snapshot. A write to
// /dev/urandom alone mixes in bytes but does not force an immediate reseed.
// Keep the privileged ioctl in a separate, non-dumpable process which can
// neither open files nor execute code. Its only input is a fixed-size packet.
enum { SEED_FD = 3, SEED_BYTES = 32 };

static _Noreturn void seed_helper(int channel) {
    int rng = open("/dev/urandom", O_WRONLY | O_NOFOLLOW);
    if (rng < 0) die("rng");
    close(0);
    close(1);
    close(2);
    struct __user_cap_header_struct header = {_LINUX_CAPABILITY_VERSION_3, 0};
    struct __user_cap_data_struct caps[2] = {0};
    caps[0].effective = caps[0].permitted = 1U << CAP_SYS_ADMIN;
    if (syscall(SYS_capset, &header, caps) || prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) ||
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) _exit(1);
#define ALLOW BPF_STMT(BPF_RET|BPF_K, SECCOMP_RET_ALLOW)
#define KILL BPF_STMT(BPF_RET|BPF_K, SECCOMP_RET_KILL_PROCESS)
#define ARG(n) BPF_STMT(BPF_LD|BPF_W|BPF_ABS, offsetof(struct seccomp_data, args[n]))
#define EQ(value, yes, no) BPF_JUMP(BPF_JMP|BPF_JEQ|BPF_K, value, yes, no)
    struct sock_filter filter[] = {
        BPF_STMT(BPF_LD|BPF_W|BPF_ABS, offsetof(struct seccomp_data, arch)),
        EQ(GUEST_ARCH, 1, 0), KILL,
        BPF_STMT(BPF_LD|BPF_W|BPF_ABS, offsetof(struct seccomp_data, nr)),
        EQ(SYS_exit_group, 0, 1), ALLOW,
        EQ(SYS_exit, 0, 1), ALLOW,
        EQ(SYS_read, 0, 4), ARG(0), EQ(channel, 0, 1), ALLOW, KILL,
        EQ(SYS_write, 0, 5), ARG(0), EQ(channel, 1, 0), EQ(rng, 0, 1), ALLOW, KILL,
        EQ(SYS_ioctl, 0, 5), ARG(0), EQ(rng, 0, 3), ARG(1), EQ(RNDRESEEDCRNG, 0, 1), ALLOW,
        KILL
    };
#undef EQ
#undef ARG
#undef KILL
#undef ALLOW
    struct sock_fprog program = {sizeof(filter) / sizeof(filter[0]), filter};
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program)) _exit(1);
    unsigned char seed[SEED_BYTES + 1];
    for (;;) {
        if (read(channel, seed, sizeof(seed)) != SEED_BYTES) _exit(1);
        int ok = write(rng, seed, SEED_BYTES) == SEED_BYTES && ioctl(rng, RNDRESEEDCRNG, 0) == 0;
        explicit_bzero(seed, sizeof(seed));
        if (!ok || write(channel, "1", 1) != 1) _exit(1);
    }
}

#define DENY(n) BPF_JUMP(BPF_JMP|BPF_JEQ|BPF_K, SYS_##n, 0, 1), \
                BPF_STMT(BPF_RET|BPF_K, SECCOMP_RET_ERRNO | EPERM)

static void confine(void) {
    // No NIC, vsock, writable disk or shared directories. Local socket pairs are
    // needed by libuv to pipe stdout/stderr, but cannot initiate connections.
    struct sock_filter filter[] = {
        BPF_STMT(BPF_LD|BPF_W|BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP|BPF_JEQ|BPF_K, GUEST_ARCH, 1, 0),
        BPF_STMT(BPF_RET|BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD|BPF_W|BPF_ABS, offsetof(struct seccomp_data, nr)),
#ifdef __x86_64__
        BPF_JUMP(BPF_JMP|BPF_JSET|BPF_K, 0x40000000, 0, 1),
        BPF_STMT(BPF_RET|BPF_K, SECCOMP_RET_KILL_PROCESS),
#endif
        DENY(socket), DENY(connect), DENY(bind), DENY(listen), DENY(io_uring_setup),
        DENY(mount), DENY(umount2), DENY(pivot_root), DENY(ptrace),
        DENY(setns), DENY(unshare), DENY(bpf), DENY(pidfd_getfd),
        DENY(process_vm_readv), DENY(process_vm_writev),
        BPF_STMT(BPF_RET|BPF_K, SECCOMP_RET_ALLOW)
    };
    struct sock_fprog program = {sizeof(filter) / sizeof(filter[0]), filter};
    struct rlimit core = {0, 0}, files = {256, 256}, processes = {96, 96};
    if (setrlimit(RLIMIT_CORE, &core) || setrlimit(RLIMIT_NOFILE, &files) ||
        setrlimit(RLIMIT_NPROC, &processes)) die("limits");
    if (setgroups(0, NULL) || setgid(65534) || setuid(65534)) die("drop privileges");
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
        prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program)) die("seccomp");
}

#include "agent.h"

#ifdef TACHYON_NODE_PMEM
#if defined(__x86_64__)
static void bind_runtime(const char *source, const char *target, int directory) {
    struct stat src, dst;
    if (lstat(source, &src) || lstat(target, &dst) || src.st_uid || src.st_gid ||
        dst.st_uid || dst.st_gid || (directory ? !S_ISDIR(src.st_mode) || !S_ISDIR(dst.st_mode)
            : !S_ISREG(src.st_mode) || !S_ISREG(dst.st_mode) || !src.st_size || dst.st_size))
        die("runtime path");
    if (mount(source, target, NULL, MS_BIND | (directory ? MS_REC : 0), NULL) ||
        mount(NULL, target, NULL, MS_BIND | MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV, NULL))
        die("runtime tree");
}
#endif

// Give jobs the same regular /usr/bin/node as the full initramfs. Only PID 1
// ever sees the block device. The mounted file remains executable but cannot
// be written, used as a device or used to gain privileges.
static void mount_node(void) {
    const char *device = "/dev/pmem0", *source = "/runtime/node", *target = "/usr/bin/node";
    if (mount("devtmpfs", "/dev", "devtmpfs", MS_NOSUID | MS_NOEXEC, "mode=0700"))
        die("runtime devtmpfs");
    struct stat media, node, bound;
    for (int attempt = 0; stat(device, &media); ++attempt) {
        if (errno != ENOENT || attempt >= 3000) die("runtime pmem");
        usleep(1000);
    }
    if (!S_ISBLK(media.st_mode)) die("runtime device type");
    const unsigned long flags = MS_RDONLY | MS_NOSUID | MS_NODEV;
    // Some kernels support virtio-pmem without filesystem DAX.
    if (mount(device, "/runtime", "ext4", flags, "noload,dax=always") &&
        mount(device, "/runtime", "ext4", flags, "noload")) die("runtime mount");
    if (lstat(source, &node) || !S_ISREG(node.st_mode) || node.st_uid || node.st_gid ||
        (node.st_mode & 07777) != 0555 || node.st_size <= 0) die("runtime node");
#if defined(__x86_64__)
    // Keep Bash and libc RAM-backed. Recursive binds carry those two
    // submounts to the final directories before detaching the staging tree.
    bind_runtime("/usr/bin/bash", "/runtime/bin/bash", 0);
    bind_runtime("/lib/x86_64-linux-gnu/libc.so.6", "/runtime/lib/libc.so.6", 0);
    bind_runtime(source, "/runtime/bin/node", 0);
    bind_runtime("/runtime/bin", "/usr/bin", 1);
    bind_runtime("/runtime/lib", "/lib/x86_64-linux-gnu", 1);
#else
    if (mount(source, target, NULL, MS_BIND, NULL) ||
        mount(NULL, target, NULL, MS_BIND | MS_REMOUNT | flags, NULL)) die("runtime bind");
#endif
    if (umount2("/runtime", MNT_DETACH) || umount2("/dev", MNT_DETACH) ||
        rmdir("/runtime")) die("runtime detach");
    if (lstat(device, &media) == 0 || errno != ENOENT || lstat(target, &bound) ||
        bound.st_dev != node.st_dev || bound.st_ino != node.st_ino) die("runtime isolation");
}
#endif

int main(void) {
    if (getpid() != 1) return 1;
    int fd = open("/dev/ttyS0", O_RDWR | O_NOCTTY);
    struct termios tty;
    if (fd < 0 || tcgetattr(fd, &tty)) die("serial");
    cfmakeraw(&tty);
    if (tcsetattr(fd, TCSANOW, &tty)) die("raw mode");
    for (int i = 0; i < 3; ++i) if (dup2(fd, i) != i) die("stdio");
    if (fd > 2) close(fd);
    if (write(1, "\n!linux\n", 8) != 8) die("greeting");
#ifdef TACHYON_NODE_PMEM
    mount_node();
#endif
    const unsigned long flags = MS_NOSUID | MS_NODEV | MS_NOEXEC;
    if (mount("proc", "/proc", "proc", flags | MS_RDONLY, NULL)) die("proc");
    if (mount("tmpfs", "/tmp", "tmpfs", flags, "size=32m,mode=1777")) die("tmpfs");
    if (chdir("/tmp")) die("chdir");
    umask(0077);
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair)) die("seed channel");
    pid_t helper = fork();
    if (helper < 0) die("seed helper");
    if (!helper) {
        close(pair[0]);
        seed_helper(pair[1]);
    }
    close(pair[1]);
    if (pair[0] != SEED_FD) {
        if (dup2(pair[0], SEED_FD) < 0) die("seed descriptor");
        close(pair[0]);
    }
    probe_console();
    confine();
    pid_t agent = fork();
    if (agent < 0) die("fork");
    if (!agent) serve();
    if (revoke_console()) die("port revoke");
    close(SEED_FD);
    close(0);
    close(1);
    close(2);
    for (;;) {
        pid_t child = waitpid(-1, NULL, 0);
        if (child < 0 && errno == EINTR) continue;
        if (child == agent || child == helper || child < 0) return 1;
    }
}
