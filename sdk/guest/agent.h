// SDK v2. Keep the control plane independent of the runtime used by a job.
// Both supported Linux guests are little-endian. No wire field is cast to
// an unaligned pointer. See sdk/src/protocol.ts for the host codec.
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <time.h>
#include "files.h"

enum { MAX_PACKET = 4096, CAPTURE = 65536, MAX_REPLY = 512 * 1024 };

static int transfer(int fd, void *data, size_t size, int sending) {
    unsigned char *p = data;
    while (size) {
        ssize_t n = sending ? write(fd, p, size) : read(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        size -= n;
        p += n;
    }
    return 0;
}

// Only the agent can access this four-byte virtual port. No host I/O
// permissions are needed. The Linux serial driver still handles wakeups.
#ifdef __x86_64__
#include <sys/io.h>
enum { CONSOLE_PORT = 0x4f0, CONSOLE_MAGIC = 0x32435654 };
static int bulk, idle;
static void probe_console(void) {
    if (ioperm(CONSOLE_PORT, 4, 1)) return;
    if (inl(CONSOLE_PORT) == CONSOLE_MAGIC) {
        outl(CONSOLE_MAGIC, CONSOLE_PORT);
        // The monitor can decline a switch with unread UART input.
        if (inl(CONSOLE_PORT) == (CONSOLE_MAGIC | 0x80000000u)) {
            bulk = 1;
            return;
        }
    }
    if (ioperm(CONSOLE_PORT, 4, 0)) die("port revoke");
}
static int revoke_console(void) {
    return bulk && ioperm(CONSOLE_PORT, 4, 0);
}
#else
enum { bulk = 0 };
static void probe_console(void) {}
static int revoke_console(void) { return 0; }
#endif

static int console_io(unsigned char *p, size_t size, int sending) {
#ifdef __x86_64__
    if (bulk) {
        if (sending) {
            // KVM can exit once per byte for REP OUTSB. Put up to 64
            // bytes directly in guest registers in a single exit instead.
            while (size) {
                uint64_t words[8] = {0};
                unsigned n = size < sizeof(words) ? (unsigned)size : sizeof(words);
                memcpy(words, p, n);
                __asm__ volatile (
                    "movq  0(%0), %%r8;  movq  8(%0), %%r9;"
                    "movq 16(%0), %%r10; movq 24(%0), %%r11;"
                    "movq 32(%0), %%r12; movq 40(%0), %%r13;"
                    "movq 48(%0), %%r14; movq 56(%0), %%r15;"
                    "outw %%ax, %%dx"
                    : : "r"(words), "a"(n), "d"(CONSOLE_PORT)
                    : "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15", "memory");
                p += n;
                size -= n;
            }
            return 0;
        }
        // Collect the entire host window in one bounded REP INSB. The
        // four-byte header and its payload normally share this window.
        static unsigned char window[MAX_PACKET] __attribute__((aligned(4096)));
        static unsigned head, available;
        while (size) {
            if (!available) {
                // Start in interrupt mode. An older monitor returns
                // 0xffff for the optional port, retaining v2 framing.
                // A control event (0xfffe) asks us to check again.
                static int direct;
                if (direct > 0) {
                    available = inw(CONSOLE_PORT + (idle ? 2 : 1));
                    if (available == 0xfffe) { available = 0; continue; }
                }
                if (!available) {
                    unsigned char wake;
                    if (transfer(0, &wake, 1, 0)) return -1;
                    if (direct >= 0) {
                        available = inw(CONSOLE_PORT + 1);
                        direct = available == 0xffff ? -1 : 1;
                    }
                    if (direct < 0) available = inw(CONSOLE_PORT);
                }
                if (!available || available > MAX_PACKET) return -1;
                head = 0;
                // Fault in this single aligned page before consuming bytes.
                ((volatile unsigned char *)window)[0] = 0;
                insb(CONSOLE_PORT, window, available);
                __asm__ volatile ("" ::: "memory");
            }
            unsigned n = size < available ? (unsigned)size : available;
            memcpy(p, window + head, n);
            explicit_bzero(window + head, n);
            head += n;
            available -= n;
            size -= n;
            p += n;
        }
        return 0;
    }
#endif
    return transfer(sending, p, size, sending);
}

static int64_t monotonic_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) _exit(1);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void close_pair(int fds[2]) {
    close(fds[0]);
    close(fds[1]);
}

// A pristine, single-use shell can wait while the host prepares a request.
// It gets the same private session, stdio and limits as a direct launch.
// Never run a second command in the same interpreter, even after an error.
struct job {
    pid_t pid;
    int output, errors, failure, submit;
};
static struct job next_job;
static int first_shell;
static char *const defaults[] = {"PATH=/usr/bin:/bin", "HOME=/tmp", "LANG=C", "TZ=UTC", NULL};

static int launch_job(struct job *job, char *cmd, char *cwd, char *const *env, int concurrent) {
    int pipes[4][2], total = cmd ? 3 : 4;
    for (int i = 0; i < total; ++i) {
        // Waiting Bash must not expose a writable script pipe via procfs
        // to a concurrent job in this sandbox. Socket endpoints cannot be
        // reopened via /proc/PID/fd; pidfd_getfd and ptrace are denied.
        int rc = concurrent && i == 3
            ? socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pipes[i])
            : pipe2(pipes[i], O_CLOEXEC);
        if (rc) {
            int error = errno;
            while (i) close_pair(pipes[--i]);
            return -error;
        }
    }
    pid_t pid = fork();
    if (!pid) {
        // FD 3 replaces the seed socket and is closed before any user code.
        // Read a single NUL-terminated script verbatim, including newlines.
        // The agent consumes this byte before it advertises readiness.
        // Subsequent commands never signal or wait.
#define WAIT_SCRIPT "IFS= read -r -d '' -u 3 BASH_EXECUTION_STRING || exit 125; " \
                    "exec 3<&-; RANDOM=$SRANDOM; SECONDS=0; " \
                    "builtin eval -- \"$BASH_EXECUTION_STRING\""
        char *wait_script = first_shell ? "printf R; " WAIT_SCRIPT : WAIT_SCRIPT;
#undef WAIT_SCRIPT
        char *args[] = {"/bin/bash", "--noprofile", "--norc", "-c", "--",
                        cmd ? cmd : wait_script, NULL};
        signal(SIGPIPE, SIG_DFL);
        int null = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (null >= 0 && !revoke_console() && setsid() >= 0 && !chdir(cwd) &&
            dup2(null, 0) == 0 && dup2(pipes[0][1], 1) == 1 && dup2(pipes[1][1], 2) == 2 &&
            (cmd || dup2(pipes[3][0], 3) == 3))
            execve(args[0], args, env);
        int error = errno;
        transfer(pipes[2][1], &error, sizeof(error), 1);
        _exit(127);
    }
    if (pid < 0) {
        int error = errno;
        for (int i = 0; i < total; ++i) close_pair(pipes[i]);
        return -error;
    }
    for (int i = 0; i < 3; ++i) close(pipes[i][1]);
    if (!cmd) close(pipes[3][0]);
    *job = (struct job){pid, pipes[0][0], pipes[1][0], pipes[2][0], cmd ? -1 : pipes[3][1]};
    return 0;
}

static void prepare_job(int concurrent) {
    if (!next_job.pid) launch_job(&next_job, NULL, "/tmp", defaults, concurrent);
}

// One fresh session and environment per command. Report chdir/exec failures
// separately from a shell intentionally returning a nonzero status.
static int run_job(unsigned char *data, size_t size, unsigned char *reply) {
    if (size < 7 || data[size - 1] != 0) return -EINVAL;
    uint32_t timeout;
    memcpy(&timeout, data, 4);
    if (!timeout || timeout > 300000) return -EINVAL;
    char *cmd = (char *)data + 4, *end = (char *)data + size;
    char *cwd = cmd + strlen(cmd) + 1;
    if (!*cmd || cwd >= end || (*cwd && *cwd != '/')) return -EINVAL;
    // The shortest possible environment field is "K=" and a NUL.
    char *env[MAX_PACKET / 3 + 5];
    memcpy(env, defaults, sizeof(defaults));
    size_t count = 4;
    for (char *p = cwd + strlen(cwd) + 1; p < end; p += strlen(p) + 1) {
        char *eq = strchr(p, '=');
        if (!eq || eq == p) return -EINVAL;
        size_t key = eq - p + 1, slot = 0;
        while (slot < count && strncmp(p, env[slot], key)) ++slot;
        env[slot] = p;
        if (slot == count) ++count;
    }
    env[count] = NULL;
    struct job job = {0};
    if (!*cwd && cwd + 1 == end && next_job.pid) {
        job = next_job;
        next_job.pid = 0;
        // The terminating NUL is required before Bash evaluates anything.
        // If the stream fails earlier, it remains safe to launch directly.
        int failed = transfer(job.submit, cmd, strlen(cmd) + 1, 1);
        close(job.submit);
        if (failed) {
            close(job.output);
            close(job.errors);
            close(job.failure);
            while (waitpid(job.pid, NULL, 0) < 0 && errno == EINTR) {}
            job.pid = 0;
        }
    }
    if (!job.pid) {
        int rc = launch_job(&job, cmd, *cwd ? cwd : "/tmp", env, 0);
        if (rc) return rc;
    }
    pid_t pid = job.pid;
    // A pidfd wakes poll even if grandchildren inherited the pipes. Kill the
    // entire session's original process group as soon as its leader exits.
    int pidfd = syscall(SYS_pidfd_open, pid, 0);
    struct pollfd fds[3] = {{job.output, POLLIN, 0}, {job.errors, POLLIN, 0}, {pidfd, POLLIN, 0}};
    int error = pidfd < 0 ? errno : 0, flags = 0, status = 0;
    static unsigned char errbuf[CAPTURE], discard[4096];
    unsigned char *dest[] = {reply + 7, errbuf};
    uint32_t used[2] = {0}, left = CAPTURE;
    int64_t begin = monotonic_ms(), deadline = begin + timeout;
    // After a client starts issuing multiple commands, overlap the next
    // single-use Bash startup with a long job. Keep the first command and
    // short jobs free of speculative work on a single vCPU.
    static int ran_job;
    int64_t prepare_at = begin + 8;
    int prefetch = bulk && ran_job && !next_job.pid && prepare_at < deadline;
    ran_job = 1;
    while (!error && (fds[0].fd >= 0 || fds[1].fd >= 0 || fds[2].fd >= 0)) {
        int64_t now = monotonic_ms();
        if (now >= deadline) { flags |= 1; break; }
        if (prefetch && now >= prepare_at) {
            prefetch = 0;
            prepare_job(1);
            continue;
        }
        int wait = (int)((prefetch ? prepare_at : deadline) - now);
        if (poll(fds, 3, wait) < 0) {
            if (errno != EINTR) error = errno;
            continue;
        }
        if (fds[2].revents) {
            kill(-pid, SIGKILL);
            fds[2].fd = -1;
        }
        for (int i = 0; i < 2; ++i) {
            if (!fds[i].revents) continue;
            ssize_t n = read(fds[i].fd, left ? dest[i] + used[i] : discard,
                             left ? left : sizeof(discard));
            if (n < 0) { if (errno != EINTR) error = errno; }
            else if (!n) fds[i].fd = -1;
            else if (left) { used[i] += n; left -= n; }
            else flags |= 2;
        }
    }
    if (error || (flags & 1)) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL); // Also covers a timeout before setsid.
    }
    if (pidfd >= 0) close(pidfd);
    close(job.output);
    close(job.errors);
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) { error = errno; break; }
    }
    int spawn_error;
    ssize_t n;
    do n = read(job.failure, &spawn_error, sizeof(spawn_error)); while (n < 0 && errno == EINTR);
    close(job.failure);
    if (error) return -error;
    if (n != 0) return n == sizeof(spawn_error) ? -spawn_error : -EIO;
    reply[1] = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
    reply[0] = (flags & 1) ? 124 : reply[1] ? 128 + reply[1] : WEXITSTATUS(status);
    reply[2] = flags;
    memcpy(reply + 3, used, 4);
    memcpy(reply + 7 + used[0], errbuf, used[1]);
    return 7 + used[0] + used[1];
}

static int dispatch_job(unsigned char op, unsigned char *data, size_t size, unsigned char *out) {
    if (op == 'X') return run_job(data, size, out);
    if (op == 'P') return size ? -EINVAL : 0;
    if (op == 'Z') {
        unsigned char ack = 0;
        int ok = size == SEED_BYTES && write(SEED_FD, data, size) == SEED_BYTES &&
                 read(SEED_FD, &ack, 1) == 1 && ack == '1';
        explicit_bzero(data, size);
        return ok ? 0 : -EIO;
    }
    return file_request(op, data, size, out, MAX_REPLY);
}

static _Noreturn void serve(void) {
    if (fcntl(SEED_FD, F_SETFD, FD_CLOEXEC) || prctl(PR_SET_DUMPABLE, 0, 0, 0, 0)) die("agent");
#ifdef __x86_64__
    const char arch[] = "x64";
#else
    const char arch[] = "arm64";
#endif
    signal(SIGPIPE, SIG_IGN);
#ifdef TACHYON_NODE_PMEM
    // A stock cold boot and a clean template both promise a ready shell.
    first_shell = 1;
#endif
    prepare_job(0);
    if (first_shell) {
        char ready;
        if (!next_job.pid || transfer(next_job.output, &ready, 1, 0) || ready != 'R')
            die("initial shell");
        first_shell = 0;
    }
    unsigned char hello[128];
    int len = snprintf((char *)hello, sizeof(hello),
                       "!{\"ready\":\"tachyon-sdk/2\",\"arch\":\"%s\",\"uid\":%u,\"reseed\":true}\n",
                       arch, (unsigned)getuid());
    if (len <= 0 || (size_t)len >= sizeof(hello) || console_io(hello, (size_t)len, 1)) _exit(1);
    static unsigned char input[MAX_PACKET], reply[MAX_REPLY + 6];
    for (;;) {
        uint16_t size;
        if (console_io(input, 4, 0)) _exit(1);
        memcpy(&size, input, 2);
        if (size < 4 || size > MAX_PACKET || console_io(input + 4, size - 4, 0)) _exit(1);
        int result = dispatch_job(input[3], input + 4, size - 4, reply + 6);
        if (result > MAX_REPLY || result < -255) result = -EIO;
        uint32_t total = 6 + (result < 0 ? 0 : result);
        memcpy(reply, &total, 4);
        reply[4] = input[2];
        reply[5] = result < 0 ? -result : 0;
        if (console_io(reply, total, 1)) _exit(1);
#ifdef __x86_64__
        // Do not hold up a freshly forked shell on a single vCPU.
        idle = next_job.pid != 0;
#endif
        prepare_job(0);
    }
}
