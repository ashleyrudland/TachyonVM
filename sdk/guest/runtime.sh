# Invoked inside the pinned image, with the runtime tar on stdin.
# Build a fixed-size, journal-free filesystem without mounting it.
cd /tmp
export E2FSPROGS_FAKE_TIME=1700000000
arch=$1
program=$2
label=$3
uuid=$4
touch padding
if [ -n "$program" ]; then truncate -s 128M runtime; else truncate -s 16M runtime; fi
mke2fs -q -F -t ext4 -b 4096 -N 128 -m 0 -U "$uuid" -L "$label" -O ^has_journal \
    -E "hash_seed=$uuid,lazy_itable_init=0,nodiscard" runtime >&2

if [ -n "$program" ]; then
    # Reserve the free blocks below 2 MiB in this fixed filesystem layout.
    # debugfs normally creates holes for zero pages, so allocate one fully
    # populated extent first, then overwrite it with the unmodified program ELF.
    size=$(stat -c %s "/usr/local/bin/$program")
    count=$(((size + 4095) / 4096))
    test "$count" -ge 1 && test "$count" -le 32256
    head -c "$size" /dev/zero | LC_ALL=C tr '\000' B >placeholder
    debugfs -w -f - runtime >&2 <<COMMANDS
write padding /pad
fallocate /pad 0 478
write placeholder /$program
set_inode_field /$program mode 0100555
rm /pad
COMMANDS
    layout=$(debugfs -R "stat /$program" runtime | tail -1)
    test "$layout" = "(0-$((count - 1))):512-$((511 + count))"
    dd if="/usr/local/bin/$program" of=runtime bs=2M seek=1 conv=notrunc status=none
fi
# On x86, read the utilities and secondary shared libraries on demand.
# Keep the shell, dynamic loader and libc in the initramfs.
if [ "$arch" = x86_64 ]; then
    tar -tf - >paths
    cat >commands <<'COMMANDS'
mkdir /bin
mkdir /lib
write padding /bin/bash
COMMANDS
    if [ -n "$program" ]; then echo "write padding /bin/$program" >>commands; fi
    cat >>commands <<'COMMANDS'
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
if [ -n "$program" ]; then
    expected=$(sha256sum < "/usr/local/bin/$program")
    actual=$(debugfs -R "cat /$program" runtime | sha256sum)
    test "$actual" = "$expected"
fi
cat runtime
