#!/bin/sh
# Build the SDK's uncompressed x86 guest kernel as an ordinary user.
set -eu
cd "$(dirname "$0")/../.."
if [ "$(uname -sm)" != "Linux x86_64" ]; then
    echo "The SDK x86 kernel must be built on x86_64 Linux." >&2
    exit 1
fi

version=6.1.188
sha=ed4d0acb1307c235230c89efc094e210e6290593f94a7e617f28b1001101a33a
archive=linux-$version.tar.xz
cache=.assets/sdk/$archive
out=build/sdk/x86_64
jobs=${KERNEL_JOBS:-$(nproc)}
case $jobs in
    0*|*[!0-9]*|'') echo "KERNEL_JOBS must be a positive integer." >&2; exit 2 ;;
esac
mkdir -p .assets/sdk "$out"
tmp=$(mktemp -d "$out/kernel.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT TERM

verify() {
    printf '%s  %s\n' "$sha" "$1" | sha256sum -c - >/dev/null
}
if [ ! -f "$cache" ] || ! verify "$cache"; then
    curl --proto '=https' --proto-redir '=https' -fsSL --retry 3 \
        "https://cdn.kernel.org/pub/linux/kernel/v6.x/$archive" -o "$tmp/$archive"
    verify "$tmp/$archive"
    mv "$tmp/$archive" "$cache"
fi

echo "Building Linux $version for the x86_64 SDK guest ($jobs jobs)"
tar -xJf "$cache" --no-same-owner -C "$tmp"
src=$tmp/linux-$version
export KBUILD_BUILD_TIMESTAMP='2026-01-01 00:00:00 UTC'
export KBUILD_BUILD_USER=tachyon KBUILD_BUILD_HOST=builder KBUILD_BUILD_VERSION=1
export LC_ALL=C TZ=UTC
make -s -C "$src" ARCH=x86_64 KCONFIG_ALLCONFIG="$PWD/sdk/guest/kernel.config" allnoconfig

# Kconfig silently ignores settings with unmet dependencies. Require the
# confinement, command channel and runtime drivers to be built in.
for option in X86_64 SMP X86_MPPARSE KVM_GUEST BLK_DEV_INITRD BINFMT_ELF BINFMT_SCRIPT \
              CPU_MITIGATIONS RETPOLINE RETHUNK STRICT_KERNEL_RWX STACKPROTECTOR_STRONG \
              MULTIUSER SECCOMP SECCOMP_FILTER UNIX FUTEX EPOLL EVENTFD PROC_FS TMPFS \
              SERIAL_8250 X86_IOPL_IOPERM DEVTMPFS VIRTIO_MMIO VIRTIO_PMEM \
              VIRTIO_MMIO_CMDLINE_DEVICES BLK_DEV_PMEM NVDIMM_PFN ZONE_DEVICE \
              FS_DAX FS_DAX_PMD EXT4_FS; do
    if ! grep -Fqx "CONFIG_$option=y" "$src/.config"; then
        echo "SDK kernel requires CONFIG_$option=y" >&2
        exit 1
    fi
done
make -s -C "$src" ARCH=x86_64 -j"$jobs" vmlinux
test -s "$src/vmlinux"
mv "$src/vmlinux" "$out/vmlinux"
echo "Built $out/vmlinux"
