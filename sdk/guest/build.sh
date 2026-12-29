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
compile_init() {
    "$zig" cc --target="$arch-linux-musl" -O2 -s -static -Wall -Wextra -Werror sdk/guest/init.c "$@"
}
compile_init -o "$tmp/init"
compile_init -DTACHYON_NODE_PMEM -o "$tmp/init-pmem"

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

# Debian Bookworm Node 22 multi-platform index. All steps run offline and
# without capabilities. Temporary files never touch a mounted host directory.
image=node:22-bookworm-slim@sha256:c88745c2d38bc82ba20d2bdfdb18423b1d2b8968dbcfc6dbae140044ed14b31e
extract_runtime() {
    docker run --rm --platform "$platform" --network none --read-only --cap-drop ALL \
        --security-opt no-new-privileges --user 65534:65534 --entrypoint /bin/bash -i \
        --tmpfs /tmp:rw,nosuid,nodev,noexec,size=260m,mode=1777 \
        "$image" -eo pipefail "$@"
}
extract_runtime -c 'dpkg-deb --fsys-tarfile - | tar -xOf - ./bin/bash-static' < "$deb" > "$tmp/bash"
extract_runtime -s > "$tmp/runtime.tar" <<'SCRIPT'
cd /
set -- usr/local/bin/node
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

# Put the runtime in a fixed-size, journal-free filesystem without mounting
# it. Pin all filesystem metadata so repeating a build reuses the same file.
cat > "$tmp/node.sh" <<'SCRIPT'
cd /tmp
export E2FSPROGS_FAKE_TIME=1700000000
uuid=47978327-1509-42c3-8950-692827fbba6d
truncate -s 128M runtime
mke2fs -q -F -t ext4 -b 4096 -N 128 -m 0 -U "$uuid" -L TachyonNode -O ^has_journal \
    -E "hash_seed=$uuid,lazy_itable_init=0,nodiscard" runtime >&2

# Reserve the free blocks below 2 MiB in this fixed filesystem layout.
# debugfs normally creates holes for zero pages, so allocate one fully
# populated extent first, then overwrite it with the unmodified Node ELF.
size=$(stat -c %s /usr/local/bin/node)
count=$(((size + 4095) / 4096))
test "$count" -ge 1 && test "$count" -le 32256
touch padding
head -c "$size" /dev/zero | LC_ALL=C tr '\000' B >placeholder
debugfs -w -f - runtime >&2 <<'COMMANDS'
write padding /pad
fallocate /pad 0 478
write placeholder /node
set_inode_field /node mode 0100555
rm /pad
COMMANDS
layout=$(debugfs -R 'stat /node' runtime | tail -1)
test "$layout" = "(0-$((count - 1))):512-$((511 + count))"
dd if=/usr/local/bin/node of=runtime bs=2M seek=1 conv=notrunc status=none
# On x86, read the utilities and secondary shared libraries on demand.
# Keep the shell, dynamic loader and libc in the initramfs.
if [ "$1" = x86_64 ]; then
    tar -tf - >paths
    cat >commands <<'COMMANDS'
mkdir /bin
mkdir /lib
write padding /bin/bash
write padding /bin/node
write padding /lib/libc.so.6
symlink /bin/sh bash
COMMANDS
    while read -r path; do
        case "$path" in
            usr/bin/*) dest="/bin/${path##*/}"; mode=0100555 ;;
            lib/x86_64-linux-gnu/libc.so.6) continue ;;
            lib/x86_64-linux-gnu/*) dest="/lib/${path##*/}"; mode=0100444 ;;
            *) continue ;;
        esac
        printf 'write /%s %s\nset_inode_field %s mode %s\n' "$path" "$dest" "$dest" "$mode" >>commands
        printf '/%s %s\n' "$path" "$dest" >>targets
    done <paths
    debugfs -w -f commands runtime >&2
    while read -r path dest; do
        test "$(sha256sum <"$path")" = "$(debugfs -R "cat $dest" runtime 2>/dev/null | sha256sum)"
    done <targets
fi
e2fsck -f -n runtime >&2
expected=$(sha256sum < /usr/local/bin/node)
actual=$(debugfs -R 'cat /node' runtime | sha256sum)
test "$actual" = "$expected"
cat runtime
SCRIPT
extract_runtime -c "$(cat "$tmp/node.sh")" node-image "$arch" < "$tmp/runtime.tar" > "$tmp/node.ext4"

python3 -I sdk/guest/image.py "$arch" "$tmp" "$out"
echo "Built $out/guest.cpio, $out/boot.cpio and $out/runtime.sha256"
