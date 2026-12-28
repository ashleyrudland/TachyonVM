#!/bin/sh
# Optional functional test on Linux arm64 without direct access to /dev/kvm.
# Requires an ARM64 Linux host Image with built-in KVM, devtmpfs and PL011,
# a static C toolchain and qemu-system-aarch64. No timings are compared.
set -eu
if [ "$#" -lt 1 ] || [ "$#" -gt 2 ]; then
    echo "usage: linux/guest-arm-check.sh ARM64_HOST_KERNEL [STATIC_MONITOR]" >&2
    exit 2
fi
host=$(realpath "$1")
monitor=$(realpath "${2:-build/linux/tachyonvm}")
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
archive=.assets/linux/cache/mkcpio.py
echo "190fea495a4bd5608c8136917b83b48282d7039b7f9e218df819548d64219539  $archive" | sha256sum -c -
"${CC:-cc}" -O2 -static linux/guest-arm-check.c -o "$work/init"
python3 -I "$archive" "$work/host.cpio" dev=@dir proc=@dir dev/console=@node:5:1 \
    init="$work/init" tachyonvm="$monitor" Image=.assets/linux/aarch64/Image \
    busy.cpio=.assets/linux/aarch64/busy.cpio restored.cpio=.assets/linux/aarch64/restored.cpio
timeout 480 qemu-system-aarch64 -M virt,virtualization=on,gic-version=3 \
    -cpu max -accel tcg -display none -monitor none -serial stdio -nodefaults -smp 3 -m 3072 \
    -no-reboot -kernel "$host" -initrd "$work/host.cpio" -append 'console=ttyAMA0 quiet panic=1 reboot=k' \
    2>&1 | tee "$work/log"
grep -q '^ARM KVM PASS' "$work/log"
