#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
if [ ! -x .tools/zig/zig ] || [ ! -f .assets/io.c ]; then io/guest.sh; fi
echo 'b576b9bf630e64010650bf7976ad209ea45fcebd03ffccbb412674f57f30fcc7  .assets/io.c' | shasum -a 256 -c -
tmp=$(mktemp -d .assets/net.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
.tools/zig/zig cc --target=aarch64-linux-musl -static -O2 -s .assets/io.c -o "$tmp/io"
.tools/zig/zig cc --target=aarch64-linux-musl -static -O2 -s net/init.c -o "$tmp/init"
python3 -I .assets/mkcpio.py "$tmp/net.cpio" dev=@dir dev/console=@node:5:1 init="$tmp/init" io="$tmp/io"
mv "$tmp/net.cpio" .assets/net.cpio
