#!/usr/bin/env python3
"""Pack self-contained and demand-loaded SDK guests and publish their runtime."""
import argparse
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import stat
import tarfile

TARGETS = {"aarch64": (183, "lib/ld-linux-aarch64.so.1"), "x86_64": (62, "lib64/ld-linux-x86-64.so.2")}


def check_elf(data, machine, name):
    if (data[:6] != b"\x7fELF\x02\x01" or int.from_bytes(data[18:20], "little") != machine):
        raise ValueError(f"Wrong Linux guest architecture or format for {name}")


def build(arch, source, init, bash, output, *, external_program=None):
    machine, loader = TARGETS[arch]
    check_elf(init, machine, "init")
    check_elf(bash, machine, "bash-static")
    files = {}
    # Never unpack the tar onto the host. Only the selected ELF binaries and
    # libraries enter the guest. Discard container paths, modes and ownership.
    for member in source:
        name = re.sub(r"^usr/local/bin/", "usr/bin/", member.name)
        allowed = re.fullmatch(r"(usr/bin|lib/[\w-]+-linux-gnu)/[\w+.-]+", name)
        if (not member.isfile() or name in files or name in ("usr/bin/bash", "usr/bin/sh")
                or name.split("/")[-1] in (".", "..")
                or (not allowed and name != loader)):
            raise ValueError(f"Unexpected runtime file {name}")
        files[name] = member
    if loader not in files or (external_program and f"usr/bin/{external_program}" not in files):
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

    # None selects the complete archive. An empty string splits only the tools.
    dirs = {"dev", "proc", "sys", "etc", "tmp"}
    if external_program is not None:
        dirs.add("runtime")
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
        if external_program is not None and arch == "x86_64" and name not in (loader, "lib/x86_64-linux-gnu/libc.so.6"):
            # PID 1 overlays /usr/bin and the library directory with the read-only image.
            continue
        if external_program and name == f"usr/bin/{external_program}":
            # PID 1 bind-mounts just the read-only executable here.
            put(name, stat.S_IFREG | 0o555)
            continue
        with source.extractfile(member) as stream:
            body = stream.read()
        check_elf(body, machine, name)
        executable = name.startswith("usr/bin/") or name == loader
        put(name, stat.S_IFREG | (0o555 if executable else 0o444), body)
    put("init", stat.S_IFREG | 0o500, init)
    put("TRAILER!!!", 0)
    output.write(b"\0" * (-output.tell() % 512))


def digest(path, copy_to=None):
    sha = hashlib.sha256()
    with path.open("rb") as data:
        for part in iter(lambda: data.read(2 * 1024 * 1024), b""):
            sha.update(part)
            if copy_to is not None:
                copy_to.write(part)
    return sha.hexdigest()


def stage_medium(stage):
    # Container stdout arrives in small fragments. Issue aligned 2 MiB
    # writes so supporting Linux filesystems can cache the image in large
    # folios, matching the executable's extent in the guest filesystem.
    source = stage / "runtime.ext4"
    size = source.stat().st_size
    if not 0 < size <= 2 * 1024**3 or size % (2 * 1024**2):
        raise ValueError("Expected a 2 MiB aligned runtime image up to 2 GiB")
    medium = stage / "aligned.ext4"
    with medium.open("xb") as output:
        sha = digest(source, output)
    medium.chmod(0o444)
    return medium, sha


def publish(arch, stage, output, program=None, store=None):
    bash = (stage / "bash").read_bytes()
    archives = [("guest.cpio", "init", None)]
    if store:
        archives.append(("boot.cpio", "init-pmem", program))
    for archive, init, external in archives:
        with tarfile.open(stage / "runtime.tar", "r:") as source, (stage / archive).open("xb") as out:
            build(arch, source, (stage / init).read_bytes(), bash, out, external_program=external)

    if not store:
        (stage / "guest.cpio").replace(output / "guest.cpio")
        # A profile may have used separate media in an earlier build.
        # Retain the backing file itself for existing checkpoints.
        for name in ("runtime.sha256", "boot.cpio"):
            (output / name).unlink(missing_ok=True)
        return

    # A resumed VM can still reference an older filesystem. Never replace
    # a backing inode, even when a second build publishes the same content.
    medium, sha = stage_medium(stage)
    dest = store / f"runtime-{sha}.ext4"
    try:
        os.link(medium, dest)
    except FileExistsError:
        mode = dest.lstat().st_mode
        if not stat.S_ISREG(mode) or stat.S_IMODE(mode) != 0o444 or digest(dest) != sha:
            raise ValueError(f"Damaged SDK runtime at {dest}") from None
    (stage / "runtime.sha256").write_text(sha + "\n", encoding="ascii")
    for name in ("guest.cpio", "boot.cpio", "runtime.sha256"):
        (stage / name).replace(output / name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arch", choices=TARGETS)
    parser.add_argument("stage", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--program")
    parser.add_argument("--store", type=Path)
    args = parser.parse_args()
    if (args.program is None) != (args.store is None):
        parser.error("--program and --store must be supplied together")
    publish(args.arch, args.stage, args.output, args.program, args.store)
