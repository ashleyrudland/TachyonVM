// Run as a separate process. The worker's seccomp filter is irreversible.
#include "../linux/restrict.hpp"
#include <cstdio>
#include <sys/socket.h>
#include <thread>

static bool blocked() {
    errno = 0;
    if (socket(AF_INET, SOCK_STREAM, 0) != -1 || errno != EPERM) return false;
    errno = 0;
    if (syscall(SYS_execve, "/nonexistent-tachyonvm-test", nullptr, nullptr) != -1 || errno != EPERM)
        return false;
    // Signal 0 only checks permissions, and never delivers a signal.
    errno = 0;
    if (syscall(SYS_tgkill, getpid()+1, getpid()+1, 0) != -1 || errno != EPERM) return false;
    int allowed = socket(AF_UNIX, SOCK_STREAM, 0);
    return allowed >= 0 && !close(allowed);
}

int main() {
    tachyon::drop_worker_caps();
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3,0};
    __user_cap_data_struct caps[2]{};
    if (syscall(SYS_capget,&header,caps) || syscall(SYS_prctl, PR_GET_NO_NEW_PRIVS,0,0,0,0) != 1) return 1;
    for (auto cap : caps) if (cap.effective || cap.permitted || cap.inheritable) return 2;
    unsigned ready = 0;
    bool other = false;
    std::thread existing([&] {
        while (!__atomic_load_n(&ready,__ATOMIC_ACQUIRE)) usleep(1000);
        other = blocked();
    });
    tachyon::restrict_worker();
    __atomic_store_n(&ready,1,__ATOMIC_RELEASE);
    existing.join();
    bool child = false;
    std::thread later([&]{ child = blocked(); });
    later.join();
    if (!other || !child || !blocked()) return 3;
    std::puts("PASS empty capabilities, no_new_privs and seccomp on existing and new threads");
    std::puts("PASS AF_UNIX available, AF_INET, execve and cross-process tgkill denied");
}
