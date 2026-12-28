#pragma once
#include "worker.hpp"
#ifdef __linux__
#include <linux/prctl.h>
#include <sys/syscall.h>
#endif

namespace api {
// Optional Landlock ABI 3 policy, inherited across worker exec. This confines
// filesystem content access, not metadata visibility or Unix socket connects.
// Fixed-width UAPI layouts keep builds working with older userspace headers.
inline void confine(const string& root) {
#ifdef __linux__
    constexpr long Create = 444, Add = 445, Restrict = 446; // x86-64 and AArch64
    constexpr uint64_t execute = 1, write = 2, read = 4;
    constexpr uint64_t handled = (1ULL << 15) - 1;
    constexpr uint64_t workspace = handled & ~(execute | (1<<6) | (1<<10) | (1<<11));
    struct Rule { uint64_t access; int32_t fd; } __attribute__((packed));
    struct Ruleset { uint64_t access; };
    Ruleset attr{handled};
    check(syscall(Create,nullptr,0,1) >= 3, "Sandbox directory requires Linux Landlock ABI 3 or newer");
    Fd rules(syscall(Create,&attr,sizeof(attr),0));
    syscheck(rules.fd >= 0, "create Landlock rules");
    auto grant = [&](const string& name, uint64_t access, bool optional = false) {
        constexpr int path_only = 010000000; // O_PATH
        Fd path(open(name.c_str(), path_only | O_CLOEXEC | O_NOFOLLOW));
        if (path.fd < 0 && optional && errno==ENOENT) return;
        syscheck(path.fd >= 0, "open Landlock resource");
        struct stat info{};
        syscheck(!fstat(path.fd,&info), "stat Landlock resource");
        if (name==root)
            check(S_ISDIR(info.st_mode) && info.st_uid==syscall(SYS_geteuid) && !(info.st_mode & 0077),
                  "Use a private sandbox directory owned by the current user");
        else check(!S_ISLNK(info.st_mode), "Sandbox resources cannot be symbolic links");
        Rule rule{access,path.fd};
        syscheck(!syscall(Add,rules.fd,1,&rule,0), "grant Landlock resource");
    };
    grant(root,workspace);
    grant(executable,execute | read);
    grant("/dev/kvm",read | write,true);
    grant("/dev/urandom",read,true);
    grant("/dev/null",read | write,true);
    grant("/dev/net/tun",read | write,true);
    syscheck(!syscall(SYS_prctl, PR_SET_NO_NEW_PRIVS,1,0,0,0) && !syscall(Restrict,rules.fd,0),
             "apply Landlock policy");
    scratch_root = root;
#else
    (void)root;
    throw std::runtime_error("Sandbox directory requires Linux Landlock");
#endif
}
} // namespace api
