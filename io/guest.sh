#!/bin/sh
# Use the upstream Linux disk workload unchanged, with a minimal PID 1.
set -eu
cd "$(dirname "$0")/.."
if [ ! -x .tools/zig/zig ] || [ ! -f .assets/Image ] || [ ! -f .assets/mkcpio.py ]; then
    scripts/guest.sh
fi
revision=da15244a9f85af3a433de4ce1bbb3e2601c53dc9
sha=b576b9bf630e64010650bf7976ad209ea45fcebd03ffccbb412674f57f30fcc7
tmp=$(mktemp -d .assets/io.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
if [ ! -f .assets/io.c ] || [ "$(shasum -a 256 .assets/io.c | cut -d' ' -f1)" != "$sha" ]; then
    curl -fsSL --retry 3 --proto '=https' -o "$tmp/io.c" \
        "https://raw.githubusercontent.com/Deepam02/bloodvm/$revision/tests/guest/io.c"
    echo "$sha  $tmp/io.c" | shasum -a 256 -c -
    mv "$tmp/io.c" .assets/io.c
fi
echo "190fea495a4bd5608c8136917b83b48282d7039b7f9e218df819548d64219539  .assets/mkcpio.py" | shasum -a 256 -c -
.tools/zig/zig cc --target=aarch64-linux-musl -static -O2 -s .assets/io.c -o "$tmp/io"
.tools/zig/zig cc --target=aarch64-linux-musl -static -O2 -s io/init.c -o "$tmp/init"
python3 -I .assets/mkcpio.py "$tmp/io.cpio" dev=@dir dev/console=@node:5:1 init="$tmp/init" io="$tmp/io"
mv "$tmp/io.cpio" .assets/io.cpio
