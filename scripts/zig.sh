#!/bin/sh
# Same cross compiler pinned in BloodVM's tools/setup.sh.
set -eu
cd "$(dirname "$0")/.."
if [ -x .tools/zig/zig ]; then exit 0; fi
mkdir -p .tools
tmp=$(mktemp -d .tools/zig.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
curl --proto '=https' --retry 3 -fsSL https://ziglang.org/download/0.17.1/zig-aarch64-macos-0.17.1.tar.xz -o "$tmp/compiler.tar.xz"
echo "75f1bc7a1e9852f17ec9a0c1895f767c4ec56d46bc8a834920eece1d0359dd8d  $tmp/compiler.tar.xz" | shasum -a 256 -c -
mkdir "$tmp/zig"
tar -xJf "$tmp/compiler.tar.xz" -C "$tmp/zig" --strip-components 1
mv "$tmp/zig" .tools/zig
