#!/bin/sh
# Assemble a disposable Linux guest. Only the selected runtime files cross
# the container boundary. No host folders or sockets are mounted in it.
set -eu
cd "$(dirname "$0")/../.."
case ${1:-$(uname -m)} in
    aarch64|arm64)
        arch=aarch64; platform=linux/arm64
        bash_sha=b592f626c16f70b65dc44a8018a49bd115c97249102f6a41260b10d9aa6428eb ;;
    x86_64|amd64)
        arch=x86_64; platform=linux/amd64
        bash_sha=f62e37fc6c2c14417f270323066b4c621db5dc151a26f7a1f58e3fc24111d1c8 ;;
    *) echo "Usage: sdk/guest/build.sh [aarch64|x86_64] [profile]" >&2; exit 2 ;;
esac
case $(uname -s) in
    Darwin) zig=${ZIG:-.tools/zig/zig} ;;
    Linux) zig=${ZIG:-.assets/linux/cache/zig-$(uname -m)-linux-0.17.1/zig} ;;
    *) echo "Build on Apple silicon or Linux." >&2; exit 1 ;;
esac
command -v "$zig" >/dev/null || { echo "Run make guest first or set ZIG." >&2; exit 1; }
# The base guest has an agent, Bash and standard Linux tools. Optional
# profiles can add a program from a separate pinned image.
profile=${2:-base}
case $profile in
    [!a-zA-Z0-9]*|*[!a-zA-Z0-9_-]*) echo "Invalid SDK image profile" >&2; exit 2 ;;
esac
[ "${#profile}" -le 64 ] || { echo "Invalid SDK image profile" >&2; exit 2; }
image=debian:bookworm-slim@sha256:8fc23199a66929a35c183c2592c022cd5a99f07fd512fc0e1b9cee4b7329fe2c
program=
label=TachyonTools
uuid=05b37712-8934-4322-a4db-cf21bd0eb925
if [ "$profile" != base ]; then
    example=sdk/guest/examples/$profile
    . "$example/profile.sh"
fi
store=build/sdk/$arch
out=$store/images/$profile
mkdir -p "$out"
tmp=$(mktemp -d "$out/stage.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
compile_init() {
    "$zig" cc --target="$arch-linux-musl" -O2 -s -static -Wall -Wextra -Werror sdk/guest/init.c "$@"
}
compile_init -o "$tmp/init"

# A fresh shell runs for each command. Use Bookworm's static build to avoid
# loading and relocating shared libraries on every exec. Pin the package to
# the SHA-256 in Debian's signed Bookworm index and recheck cached bytes.
package=bash-static_5.2.15-2+b13_${platform#linux/}.deb
deb=.assets/sdk/$package
verify_bash() {
    if command -v sha256sum >/dev/null; then
        echo "$bash_sha  $1" | sha256sum -c - >/dev/null
    else
        echo "$bash_sha  $1" | shasum -a 256 -c - >/dev/null
    fi
}
if [ ! -f "$deb" ] || ! verify_bash "$deb"; then
    mkdir -p .assets/sdk
    curl --proto '=https' --proto-redir '=https' -fsSL --retry 3 \
        "https://deb.debian.org/debian/pool/main/b/bash/$package" -o "$tmp/bash.deb"
    verify_bash "$tmp/bash.deb"
    mv "$tmp/bash.deb" "$deb"
fi

# Only file contents cross the container boundary. No mounts or network.
extract_runtime() {
    docker run --rm --platform "$platform" --network none --read-only --cap-drop ALL \
        --security-opt no-new-privileges --user 65534:65534 --entrypoint /bin/bash -i \
        --tmpfs /tmp:rw,nosuid,nodev,noexec,size=260m,mode=1777 \
        "$image" -eo pipefail "$@"
}
extract_runtime -c 'dpkg-deb --fsys-tarfile - | tar -xOf - ./bin/bash-static' < "$deb" > "$tmp/bash"
extract_runtime -s -- "$program" > "$tmp/runtime.tar" <<'SCRIPT'
cd /
if [ -n "$1" ]; then set -- "usr/local/bin/$1"; else set --; fi
for command in awk base64 basename cat chmod cmp cp cut date dd df diff dirname du echo \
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

set -- "$arch" "$tmp" "$out"
if [ "$arch" = x86_64 ] || [ -n "$program" ]; then
    compile_init "-DTACHYON_PROGRAM=\"$program\"" -o "$tmp/init-pmem"
    extract_runtime -c "$(cat sdk/guest/runtime.sh)" runtime-image "$arch" "$program" "$label" "$uuid" \
        < "$tmp/runtime.tar" > "$tmp/runtime.ext4"
    set -- "$@" --program "$program" --store "$store"
fi
python3 -I sdk/guest/image.py "$@"
echo "Built $out/guest.cpio"
if [ -f "$out/runtime.sha256" ]; then echo "Built $out/boot.cpio and $out/runtime.sha256"; fi
