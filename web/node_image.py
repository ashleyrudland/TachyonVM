#!/usr/bin/env python3
"""Build a self-contained ARM64 Node guest from web/guest.sh's Ubuntu image."""
import argparse
import gzip
from pathlib import Path
import posixpath
import re
import stat
import struct
import tempfile

ROOT = Path(__file__).resolve().parents[1]
NODE = "usr/bin/node"
LIB = "usr/lib/aarch64-linux-gnu/"
LOADER = "ld-linux-aarch64.so.1"


def members(stream):
    """Read a newc stream without unpacking guest paths onto the host."""
    while True:
        header = stream.read(110)
        if len(header) != 110 or header[:6] != b"070701":
            raise ValueError("Expected a newc archive")
        mode = int(header[14:22], 16)
        size = int(header[54:62], 16)
        n = int(header[94:102], 16)
        name = stream.read(n)
        if not n or len(name) != n or name[-1]:
            raise ValueError("Malformed archive filename")
        stream.read(-(110 + n) % 4)
        data = stream.read(size)
        if len(data) != size:
            raise ValueError("Truncated archive body")
        stream.read(-size % 4)
        if name == b"TRAILER!!!\0":
            return
        yield name[:-1].decode(), mode, data


def ubuntu(base):
    # web/guest.sh prefixes the gzip member with a 512-byte-aligned archive
    # containing /dev/console. Recreate all devices with explicit modes below.
    with base.open("rb") as source:
        for _ in members(source):
            pass
        source.read(-source.tell() % 512)
        with gzip.GzipFile(fileobj=source) as stream:
            return {name: (mode, data) for name, mode, data in members(stream)
                    if name == NODE or name.startswith((LIB, "usr/share/nodejs/"))}


def regular(files, path):
    """Resolve links inside the archive, never against the host filesystem."""
    seen = set()
    while path not in seen:
        seen.add(path)
        mode, data = files[path]
        if stat.S_ISREG(mode) and data:
            return data
        if not stat.S_ISLNK(mode):
            break
        path = posixpath.normpath(posixpath.join(posixpath.dirname(path), data.decode())).lstrip("/")
    raise ValueError(f"Invalid Node runtime entry {path}")


def segments(data):
    if data[:6] != b"\x7fELF\x02\x01" or data[18:20] != b"\xb7\0":
        raise ValueError("Expected a little-endian AArch64 ELF binary")
    offset, = struct.unpack_from("<Q", data, 32)
    size, count = struct.unpack_from("<HH", data, 54)
    return [struct.unpack_from("<II6Q", data, offset + i * size) for i in range(count)]


def needed(data):
    # Read PT_DYNAMIC directly. The host may be macOS and cannot run ldd
    # on these guest executables. DT_STRTAB holds a virtual address.
    headers = segments(data)
    for kind, _, offset, _, _, size, _, _ in headers:
        if kind != 2:
            continue
        tags = list(struct.iter_unpack("<QQ", data[offset:offset + size]))
        address = dict(tags)[5]
        for t, _, start, vaddr, _, length, _, _ in headers:
            if t == 1 and vaddr <= address < vaddr + length:
                strings = start + address - vaddr
                for tag, value in tags:
                    if tag == 1:
                        p = strings + value
                        name = data[p:data.index(b"\0", p)].decode("ascii")
                        if not re.fullmatch(r"[\w+.-]+\.so[\d.]*", name):
                            raise ValueError(f"Invalid ELF dependency {name}")
                        yield name
                return
    raise ValueError("Missing dynamic string table")


def runtime(files):
    result = {NODE: regular(files, NODE)}
    pending = [LOADER, *needed(result[NODE])]
    while pending:
        lib = pending.pop()
        path = LIB + lib
        if path in result:
            continue
        data = result[path] = regular(files, path)
        pending.extend(needed(data))
        if lib.startswith("libnode.so."):
            # Ubuntu externalizes several builtins, including the JS parser.
            for js in set(re.findall(rb"/usr/share/nodejs/[A-Za-z0-9/_.@-]+\.js\0", data)):
                name = js[1:-1].decode("ascii")
                if posixpath.normpath(name) != name:
                    raise ValueError("Invalid external builtin path")
                result[name] = regular(files, name)
    return result


def write_image(out, runtime_files, init, app):
    ino = 0

    def put(path, mode, body=b"", major=0, minor=0):
        nonlocal ino
        ino += 1
        name = path.encode() + b"\0"
        fields = (ino, mode, 0, 0, 1, 0, len(body), 0, 0, major, minor, len(name), 0)
        out.write(b"070701" + b"".join(b"%08x" % x for x in fields) + name)
        out.write(b"\0" * (-out.tell() % 4))
        out.write(body)
        out.write(b"\0" * (-out.tell() % 4))

    dirs = {"dev", "proc", "sys", "etc", "tmp", "lib"}
    for name in runtime_files:
        dirs.update(str(p) for p in Path(name).parents if str(p) != ".")
    for directory in sorted(dirs):
        put(directory, stat.S_IFDIR | (0o1777 if directory == "tmp" else 0o755))
    for name, major, minor, mode in (("console", 5, 1, 0o600), ("ttyS0", 4, 64, 0o600),
                                     ("null", 1, 3, 0o666), ("zero", 1, 5, 0o666),
                                     ("random", 1, 8, 0o666), ("urandom", 1, 9, 0o666)):
        put("dev/" + name, stat.S_IFCHR | mode, b"", major, minor)
    put("lib/" + LOADER, stat.S_IFLNK | 0o777, ("/" + LIB + LOADER).encode())
    for name, data in sorted(runtime_files.items()):
        put(name, stat.S_IFREG | (0o555 if name in (NODE, LIB + LOADER) else 0o444), data)
    put("init", stat.S_IFREG | 0o500, init)
    put("app.js", stat.S_IFREG | 0o444, app)
    put("TRAILER!!!", 0)
    out.write(b"\0" * (-out.tell() % 512))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, default=ROOT / ".assets/ubuntu.cpio")
    parser.add_argument("--init", type=Path, required=True)
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.resolve() in (args.base.resolve(), args.init.resolve(), args.app.resolve()):
        parser.error("Output must be distinct from the inputs")
    if not args.base.is_file():
        parser.error("Run web/guest.sh to create the ARM64 Ubuntu image")
    init, app = args.init.read_bytes(), args.app.read_bytes()
    if any(header[0] == 3 for header in segments(init)):
        parser.error("Use a statically linked ARM64 Linux init")
    files = runtime(ubuntu(args.base))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
        image = Path(tmp) / "node.cpio"
        with image.open("wb") as out:
            write_image(out, files, init, app)
        image.replace(args.output)


if __name__ == "__main__":
    main()
