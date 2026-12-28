#!/bin/sh
# Build the device-test initramfs offline. Run make guest first on this host,
# or linux/assets.sh TARGET before cross-building for another Linux host.
set -eu
cd "$(dirname "$0")/.."
case ${1:-$(uname -m)} in
    x86_64|amd64) arch=x86_64 ;;
    aarch64|arm64) arch=aarch64 ;;
    *) echo "Usage: tests/api_devices.sh [x86_64|aarch64]" >&2; exit 2 ;;
esac
assets=.assets/linux/$arch
if [ "$(uname -s)" = Darwin ] && [ "$#" = 0 ]; then assets=.assets; fi
zig=${ZIG:-.tools/zig/zig}
if [ ! -x "$zig" ]; then zig=.assets/linux/cache/zig-$(uname -m)-linux-0.17.1/zig; fi
mkcpio=.assets/linux/cache/mkcpio.py
if [ ! -f "$mkcpio" ]; then mkcpio=.assets/mkcpio.py; fi
if [ ! -f "$assets/Image" ] || [ ! -x "$zig" ] || [ ! -f "$mkcpio" ]; then
    echo "Need the kernel, Zig and mkcpio.py. Run make guest or linux/assets.sh $arch first." >&2
    exit 1
fi
out=build/api-devices/$arch
mkdir -p "$out"
tmp=$(mktemp -d "$out/work.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"$zig" cc --target="$arch-linux-musl" -static -O2 -s -Wall -Wextra -Werror tests/api_devices.c -o "$tmp/init"
python3 -I "$mkcpio" "$tmp/init.cpio" dev=@dir dev/console=@node:5:1 proc=@dir sys=@dir init="$tmp/init"
mv "$tmp/init.cpio" "$out/init.cpio"
echo "Built $out/init.cpio for $assets/Image"
