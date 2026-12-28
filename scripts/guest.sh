#!/bin/sh
# Build the same Linux userspace as BloodVM's live.sh and bench-restore.sh.
set -eu
cd "$(dirname "$0")/.."
if [ -z "${ZIG:-}" ]; then
    scripts/zig.sh
    ZIG="$PWD/.tools/zig/zig"
fi
mkdir -p .assets
cd .assets
base=https://raw.githubusercontent.com/Deepam02/bloodvm/da15244a9f85af3a433de4ce1bbb3e2601c53dc9
guest=https://s3.amazonaws.com/spec.ccfc.min/firecracker-ci/20261223-b7cee793f541-0/aarch64
tmp=$(mktemp -d ./stage.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
digest() { shasum -a 256 "$1" | cut -d' ' -f1; }
fetch() {
    if [ -f "$1" ] && [ "$(digest "$1")" = "$3" ]; then return; fi
    curl -fsSL --retry 3 "$2" -o "$tmp/$1"
    if [ "$(digest "$tmp/$1")" != "$3" ]; then echo "Checksum mismatch for $1" >&2; exit 1; fi
    mv "$tmp/$1" "$1"
}
fetch Image "$guest/vmlinux-6.1.188" 10fb17188c2e9eaabe5eac159f24edd8314a263b3e2633b40eb7a4cfb76784d9
fetch busy.c "$base/tests/guest/busy.c" 5b88004a785d405d75997a52a8ea115d94b948ab3076f20750ab2998613b9dda
fetch restored.c "$base/tests/guest/restored.c" 33788719f7d104bbe55eeea46f96ab3e1e18bcd255dd1e6bdfaa1f9aa8048e80
fetch mkcpio.py "$base/tools/nested/mkcpio.py" 190fea495a4bd5608c8136917b83b48282d7039b7f9e218df819548d64219539
for name in busy restored; do
    "$ZIG" cc --target=aarch64-linux-musl -static -O2 -s "$name.c" -o "$tmp/$name"
    set -- dev=@dir dev/console=@node:5:1
    if [ "$name" = restored ]; then set -- "$@" dev/ttyS0=@node:4:64; fi
    python3 -I mkcpio.py "$tmp/$name.cpio" "$@" init="$tmp/$name"
    mv "$tmp/$name.cpio" "$name.cpio"
done
