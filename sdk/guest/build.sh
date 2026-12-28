#!/bin/sh
# Assemble a disposable Linux guest. Only the selected runtime files cross
# the container boundary. No host folders or sockets are mounted in it.
set -eu
cd "$(dirname "$0")/../.."
case ${1:-$(uname -m)} in
    aarch64|arm64) arch=aarch64; platform=linux/arm64 ;;
    x86_64|amd64) arch=x86_64; platform=linux/amd64 ;;
    *) echo "Usage: sdk/guest/build.sh [aarch64|x86_64]" >&2; exit 2 ;;
esac
case $(uname -s) in
    Darwin) zig=${ZIG:-.tools/zig/zig} ;;
    Linux) zig=${ZIG:-.assets/linux/cache/zig-$(uname -m)-linux-0.17.1/zig} ;;
    *) echo "Build on Apple silicon or Linux." >&2; exit 1 ;;
esac
command -v "$zig" >/dev/null || { echo "Run make guest first or set ZIG." >&2; exit 1; }
out=build/sdk/$arch
mkdir -p "$out"
tmp=$(mktemp -d "$out/stage.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"$zig" cc --target="$arch-linux-musl" -O2 -s -static -Wall -Wextra -Werror sdk/guest/init.c -o "$tmp/init"

# Debian Bookworm Node 22 multi-platform index. After the initial pull the
# build container itself runs offline, read-only and without capabilities.
image=node:22-bookworm-slim@sha256:c88745c2d38bc82ba20d2bdfdb18423b1d2b8968dbcfc6dbae140044ed14b31e
docker run --rm --platform "$platform" --network none --read-only --cap-drop ALL \
    --security-opt no-new-privileges --user 65534:65534 --entrypoint /bin/bash -i "$image" -se > "$tmp/runtime.tar" <<'SCRIPT'

set -o pipefail
cd /
set -- usr/local/bin/node
for command in awk base64 basename bash cat chmod cmp cp cut date dd df diff dirname du echo \
    env false find grep gzip head id ln ls mkdir mktemp mv od paste printf pwd readlink realpath \
    rm rmdir sed seq sha256sum sleep sort stat tail tar tee test touch tr true uname uniq wc \
    whoami xargs yes; do
    set -- "$@" "usr/bin/$command"
done
# Resolve transitive ELF dependencies on the target architecture. Copy
# the bytes under their requested names, including the loader and SONAMEs.
libraries=$(ldd "$@" | awk '$2 == "=>" && index($3, "/") == 1 {print substr($3, 2)}
    index($1, "/lib") == 1 {print substr($1, 2)}' | sort -u)
tar --dereference --hard-dereference -cf - "$@" $libraries
SCRIPT

python3 -I sdk/guest/image.py "$arch" "$tmp/runtime.tar" "$tmp/init" sdk/guest/agent.js "$tmp/guest.cpio"
mv "$tmp/guest.cpio" "$out/guest.cpio"
echo "Built $out/guest.cpio"
