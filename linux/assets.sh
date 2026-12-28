#!/bin/sh
# Usage: linux/assets.sh [x86_64|aarch64]. Cross-build either guest on either host.
. "$(dirname "$0")/assets-common.sh"
zig_setup
ci=https://s3.amazonaws.com/spec.ccfc.min/firecracker-ci/20261223-b7cee793f541-0
case $arch in
    x86_64) kernel_sha=9cb9fd35172f639bbdf0ccde6274e0a13175efb8278117fc5d1b0db1f039afef ;;
    aarch64) kernel_sha=10fb17188c2e9eaabe5eac159f24edd8314a263b3e2633b40eb7a4cfb76784d9 ;;
esac
fetch "$cache/busy.c" "$base/tests/guest/busy.c" 5b88004a785d405d75997a52a8ea115d94b948ab3076f20750ab2998613b9dda
fetch "$cache/restored.c" "$base/tests/guest/restored.c" 33788719f7d104bbe55eeea46f96ab3e1e18bcd255dd1e6bdfaa1f9aa8048e80
fetch "$cache/mkcpio.py" "$base/tools/nested/mkcpio.py" 190fea495a4bd5608c8136917b83b48282d7039b7f9e218df819548d64219539
for name in busy restored; do
    "$zigdir/zig" cc --target="$arch-linux-musl" -static -O2 -s "$cache/$name.c" -o "$tmp/$name"
    set -- dev=@dir dev/console=@node:5:1
    if [ "$name" = restored ]; then set -- "$@" dev/ttyS0=@node:4:64; fi
    python3 -I "$cache/mkcpio.py" "$tmp/$name.cpio" "$@" init="$tmp/$name"
    mv "$tmp/$name.cpio" "$out/$name.cpio"
done
fetch "$out/Image" "$ci/$arch/vmlinux-6.1.188" "$kernel_sha"
for file in Image busy.cpio restored.cpio; do echo "$(digest "$out/$file")  $out/$file"; done
