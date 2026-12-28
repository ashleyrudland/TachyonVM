#pragma once
// Install on the API worker after device setup and before executing guest code.
// Restrict every existing thread and its descendants. Fail closed on an error.
#include <cerrno>
#include <cstddef>
#include <linux/filter.h>
#include <linux/capability.h>
#include <linux/seccomp.h>
#include <linux/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <stdexcept>

namespace tachyon {
inline void drop_worker_caps() {
    // Linux capability sets belong to individual threads. Clear them before
    // any helper or vCPU thread exists so all descendants inherit empty sets.
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3,0};
    __user_cap_data_struct empty[2]{};
    if (syscall(SYS_prctl, PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
        syscall(SYS_capset, &header, empty))
        throw std::runtime_error("cannot clear worker capabilities");
}

inline void restrict_worker() {
    rlimit core{0, 0};
    if (setrlimit(RLIMIT_CORE, &core) ||
        syscall(SYS_prctl, PR_SET_DUMPABLE, 0, 0, 0, 0) ||
        syscall(SYS_prctl, PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
        throw std::runtime_error("cannot restrict API worker");

    constexpr unsigned deny = SECCOMP_RET_ERRNO | EPERM;
#ifdef __x86_64__
    constexpr unsigned arch = 0xc000003e; // AUDIT_ARCH_X86_64
#else
    constexpr unsigned arch = 0xc00000b7; // AUDIT_ARCH_AARCH64
#endif
#define TVM_LOAD(field) BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, field))
#define TVM_IF(n) BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_##n, 0, 1)
#define TVM_RET(v) BPF_STMT(BPF_RET | BPF_K, v)
#define TVM_ALLOW(n) TVM_IF(n), TVM_RET(SECCOMP_RET_ALLOW)
    sock_filter code[] = {
        TVM_LOAD(arch), BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, arch, 1, 0),
        TVM_RET(SECCOMP_RET_KILL_PROCESS), TVM_LOAD(nr),
        TVM_ALLOW(ioctl), TVM_ALLOW(read), TVM_ALLOW(write), TVM_ALLOW(futex),
        TVM_ALLOW(rt_sigreturn), TVM_ALLOW(rt_sigprocmask), TVM_ALLOW(rt_sigaction),
        TVM_ALLOW(clock_gettime), TVM_ALLOW(clock_nanosleep), TVM_ALLOW(nanosleep),
        TVM_ALLOW(gettimeofday), TVM_ALLOW(sched_yield), TVM_ALLOW(restart_syscall),
        TVM_ALLOW(getpid), TVM_ALLOW(gettid), TVM_ALLOW(getcpu),
        TVM_ALLOW(setitimer), TVM_ALLOW(getitimer),
        TVM_ALLOW(sched_getaffinity), TVM_ALLOW(sched_setaffinity),
        TVM_ALLOW(exit), TVM_ALLOW(exit_group), TVM_ALLOW(sigaltstack),
        TVM_ALLOW(mmap), TVM_ALLOW(mprotect), TVM_ALLOW(munmap), TVM_ALLOW(mremap),
        TVM_ALLOW(madvise), TVM_ALLOW(msync), TVM_ALLOW(mincore), TVM_ALLOW(brk),
        TVM_ALLOW(set_tid_address), TVM_ALLOW(set_robust_list), TVM_ALLOW(rseq),
        TVM_ALLOW(getrandom), TVM_ALLOW(close), TVM_ALLOW(fcntl), TVM_ALLOW(lseek), TVM_ALLOW(dup),
        TVM_ALLOW(pread64), TVM_ALLOW(pwrite64), TVM_ALLOW(readv), TVM_ALLOW(writev),
        TVM_ALLOW(fstat), TVM_ALLOW(newfstatat), TVM_ALLOW(statx), TVM_ALLOW(openat),
        TVM_ALLOW(fsync), TVM_ALLOW(fdatasync), TVM_ALLOW(ftruncate), TVM_ALLOW(fchmod),
        TVM_ALLOW(renameat), TVM_ALLOW(renameat2), TVM_ALLOW(unlinkat), TVM_ALLOW(ppoll),
        TVM_ALLOW(sendto), TVM_ALLOW(recvfrom), TVM_ALLOW(sendmsg), TVM_ALLOW(recvmsg),
        TVM_ALLOW(shutdown), TVM_ALLOW(connect), TVM_ALLOW(accept), TVM_ALLOW(accept4),
        TVM_ALLOW(getsockopt), TVM_ALLOW(setsockopt), TVM_ALLOW(getsockname),
#ifdef __x86_64__
        TVM_ALLOW(poll), TVM_ALLOW(open), TVM_ALLOW(unlink), TVM_ALLOW(rename),
        TVM_ALLOW(stat), TVM_ALLOW(lstat), TVM_ALLOW(time),
#endif
#ifdef SYS_clone3
        TVM_IF(clone3), TVM_RET(SECCOMP_RET_ERRNO | ENOSYS),
#endif
        // A vCPU may kick another thread in this process only.
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_tgkill, 0, 4),
        TVM_LOAD(args[0]), BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, unsigned(getpid()), 0, 1),
        TVM_RET(SECCOMP_RET_ALLOW), TVM_RET(deny),
        // Only AF_UNIX sockets may be created after TAP setup.
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 0, 4),
        TVM_LOAD(args[0]), BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, 1),
        TVM_RET(SECCOMP_RET_ALLOW), TVM_RET(deny),
        // Only a clone sharing the calling thread group, address space and files.
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone, 0, 4),
        TVM_LOAD(args[0]), BPF_STMT(BPF_ALU | BPF_AND | BPF_K, 0x10500),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0x10500, 0, 1), TVM_RET(SECCOMP_RET_ALLOW),
        TVM_RET(deny)
    };
#undef TVM_LOAD
#undef TVM_IF
#undef TVM_RET
#undef TVM_ALLOW
    sock_fprog filter{static_cast<unsigned short>(sizeof(code)/sizeof(*code)), code};
    if (syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &filter))
        throw std::runtime_error("cannot install seccomp on all API worker threads");
}
} // namespace tachyon
