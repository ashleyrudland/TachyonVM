#!/bin/sh
# Build the network-test initramfs offline after linux/assets.sh ARCH.
set -eu
cd "$(dirname "$0")/.."
case ${1:-$(uname -m)} in
    x86_64|amd64) arch=x86_64 ;;
    aarch64|arm64) arch=aarch64 ;;
    *) echo "Usage: tests/api_net.sh [x86_64|aarch64]" >&2; exit 2 ;;
esac
zig=${ZIG:-.tools/zig/zig}
if [ ! -x "$zig" ]; then zig=.assets/linux/cache/zig-$(uname -m)-linux-0.17.1/zig; fi
mkcpio=.assets/linux/cache/mkcpio.py
if [ ! -f "$mkcpio" ]; then mkcpio=.assets/mkcpio.py; fi
out=build/api-net/$arch
mkdir -p "$out"
tmp=$(mktemp -d "$out/work.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"$zig" cc --target="$arch-linux-musl" -static -O2 -s -Wall -Wextra -Werror tests/api_net.c -o "$tmp/init"
python3 -I "$mkcpio" "$tmp/init.cpio" dev=@dir dev/console=@node:5:1 proc=@dir init="$tmp/init"
mv "$tmp/init.cpio" "$out/init.cpio"
echo "Built $out/init.cpio"
