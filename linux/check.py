#!/usr/bin/env python3
"""Check the host by creating and closing an empty VM. No guest code is loaded."""
import os
import platform
import sys


def check():
    if sys.platform != "linux" or platform.machine() not in ("x86_64", "aarch64"):
        sys.exit("KVM requires a Linux x86-64 or ARM64 host. Use linux/remote.py with an SSH host.")
    import fcntl
    try:
        with open("/dev/kvm", "r+b", buffering=0) as fd:
            if fcntl.ioctl(fd, 0xAE00) != 12:
                sys.exit("Unsupported KVM API.")
            vm = fcntl.ioctl(fd, 0xAE01, 0)
            os.close(vm)
    except OSError as exc:
        sys.exit(f"KVM_CREATE_VM unavailable ({exc}). Check virtualisation support and /dev/kvm permissions.")
    print(f"Linux {platform.release()} {platform.machine()} passed KVM_CREATE_VM.")


if __name__ == "__main__":
    check()
