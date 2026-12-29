#!/usr/bin/env python3
"""Pack the SDK's isolated Linux root filesystem as a deterministic newc archive."""
import argparse
from pathlib import Path, PurePosixPath
import re
import stat
import tarfile

TARGETS = {"aarch64": (183, "lib/ld-linux-aarch64.so.1"), "x86_64": (62, "lib64/ld-linux-x86-64.so.2")}


def check_elf(data, machine, name):
    if (data[:6] != b"\x7fELF\x02\x01" or int.from_bytes(data[18:20], "little") != machine):
        raise ValueError(f"Wrong Linux guest architecture or format for {name}")


def build(arch, source, init, bash, output):
    machine, loader = TARGETS[arch]
    check_elf(init, machine, "init")
    check_elf(bash, machine, "bash-static")
    files = {}
    # Never unpack the tar onto the host. Only the selected ELF binaries and
    # libraries enter the guest. Discard container paths, modes and ownership.
    for member in source:
        name = "usr/bin/node" if member.name == "usr/local/bin/node" else member.name
        allowed = re.fullmatch(r"(usr/bin|lib/[\w-]+-linux-gnu)/[\w+.-]+", name)
        if (not member.isfile() or name in files or name in ("usr/bin/bash", "usr/bin/sh")
                or name.split("/")[-1] in (".", "..")
                or (not allowed and name != loader)):
            raise ValueError(f"Unexpected runtime file {name}")
        files[name] = member
    if not {loader, "usr/bin/node"} <= files.keys():
        raise ValueError("Incomplete guest runtime")
    ino = 0

    def put(path, mode, body=b"", major=0, minor=0):
        nonlocal ino
        ino += 1
        name = path.encode() + b"\0"
        fields = (ino, mode, 0, 0, 1, 0, len(body), 0, 0, major, minor, len(name), 0)
        output.write(b"070701" + b"".join(b"%08x" % x for x in fields) + name)
        output.write(b"\0" * (-output.tell() % 4))
        output.write(body)
        output.write(b"\0" * (-output.tell() % 4))

    dirs = {"dev", "proc", "sys", "etc", "tmp"}
    for name in files:
        dirs.update(str(p) for p in PurePosixPath(name).parents if str(p) != ".")
    for name in sorted(dirs):
        put(name, stat.S_IFDIR | (0o1777 if name == "tmp" else 0o755))
    for name, major, minor, mode in (("console", 5, 1, 0o600), ("ttyS0", 4, 64, 0o600),
                                     ("null", 1, 3, 0o666), ("zero", 1, 5, 0o666),
                                     ("random", 1, 8, 0o666), ("urandom", 1, 9, 0o666)):
        put("dev/" + name, stat.S_IFCHR | mode, b"", major, minor)
    for name, target in (("bin", "usr/bin"), ("usr/bin/sh", "bash"), ("dev/fd", "/proc/self/fd"),
                         ("dev/stdin", "fd/0"), ("dev/stdout", "fd/1"), ("dev/stderr", "fd/2")):
        put(name, stat.S_IFLNK | 0o777, target.encode())
    put("etc/passwd", stat.S_IFREG | 0o444,
        b"root:x:0:0:root:/:/bin/bash\nnobody:x:65534:65534:nobody:/tmp:/bin/bash\n")
    put("etc/group", stat.S_IFREG | 0o444, b"root:x:0:\nnogroup:x:65534:\n")
    put("usr/bin/bash", stat.S_IFREG | 0o555, bash)
    for name, member in sorted(files.items()):
        with source.extractfile(member) as stream:
            body = stream.read()
        check_elf(body, machine, name)
        executable = name.startswith("usr/bin/") or name == loader
        put(name, stat.S_IFREG | (0o555 if executable else 0o444), body)
    put("init", stat.S_IFREG | 0o500, init)
    put("TRAILER!!!", 0)
    output.write(b"\0" * (-output.tell() % 512))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arch", choices=TARGETS)
    for name in ("runtime", "init", "bash", "output"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    with tarfile.open(args.runtime, "r:") as source, args.output.open("xb") as output:
        build(args.arch, source, args.init.read_bytes(), args.bash.read_bytes(), output)
