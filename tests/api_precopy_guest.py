#!/usr/bin/env python3
"""Exercise prepared Diff snapshots and working sets on a real Linux KVM guest."""
import http.client
import json
import os
from pathlib import Path
import struct
import sys
import tempfile

from api_guest import ASSETS, bench, server, wire

PAGE = 4096
WRITTEN = (16 << 20) // PAGE


def reject(vm, packet):
    vm.api.sendall(packet)
    with http.client.HTTPResponse(vm.api) as reply:
        reply.begin()
        body = reply.read()
        if reply.status != 400 or not json.loads(body).get("fault_message"):
            raise RuntimeError(f"Expected rejection of {packet[:48]!r}, got {reply.status}, {body!r}")


def initial_pages(image):
    # The prepared KVM format is a header followed by raw guest RAM. In
    # restored.c, command w changes an mmap of 16 MiB from 0x01 to 0x02.
    # Physical pages may be discontiguous. Record their actual file offsets.
    ones = b"\x01" * PAGE
    offsets = []
    with image.open("rb") as f:
        start = f.seek(-bench.MEMORY, os.SEEK_END)
        if start <= 0 or start % PAGE:
            raise RuntimeError("Missing prepared image header")
        for pos in range(start, start + bench.MEMORY, bench.MIB):
            data = f.read(bench.MIB)
            if len(data) != bench.MIB:
                raise RuntimeError("Short prepared RAM image")
            offsets.extend(pos + i for i in range(0, len(data), PAGE) if data.startswith(ones, i))
    if len(offsets) < WRITTEN:
        raise RuntimeError(f"Expected at least {WRITTEN} initialized pages, saw {len(offsets)}")
    return offsets


def check_updates(image, offsets):
    twos = b"\x02" * PAGE
    with image.open("rb") as f:
        changed = sum(os.pread(f.fileno(), PAGE, offset) == twos for offset in offsets)
    if changed < WRITTEN:
        raise RuntimeError(f"Diff included only {changed} of {WRITTEN} guest page updates")


def check_advice(path):
    header, record = struct.Struct("<8sIQII"), struct.Struct("<II")
    if not header.size <= path.stat().st_size <= 1 << 20:
        raise RuntimeError("Wrong working-set file size")
    data = path.read_bytes()
    magic, version, pages, written, read = header.unpack_from(data)
    if (magic, version, pages) != (b"BLOODWS\0", 1, bench.MEMORY // PAGE):
        raise RuntimeError("Invalid working-set header or memory size")
    if written + read == 0 or len(data) != header.size + (written + read) * record.size:
        raise RuntimeError("Empty or malformed working-set list")
    cursor = header.size
    for count in (written, read):
        end = 0
        for _ in range(count):
            first, length = record.unpack_from(data, cursor)
            if not length or first < end or first + length > pages:
                raise RuntimeError("Invalid or overlapping working-set range")
            cursor += record.size
            end = first + length
    print(f"Verified {written} write and {read} read ranges in working-set file", flush=True)


def capture(vm, image, advice):
    vm.call(wire.request("/machine-config", vcpu_count=1, mem_size_mib=512, track_dirty_pages=True))
    vm.call(wire.request("/boot-source", kernel_image_path=str(ASSETS / "Image"),
                         initrd_path=str(ASSETS / "restored.cpio"), boot_args=wire.ARGS))
    vm.call(wire.request("/actions", action_type="InstanceStart"))
    vm.serial()
    vm.state("Running")
    vm.ping()
    reject(vm, wire.request("/snapshot/working-set", path=str(advice)))
    if advice.exists():
        raise RuntimeError("Working-set export before restore left a file")

    prepare = wire.request("/snapshot/prepare", mem_file_path=str(image))
    diff = bench.save_packet(image, "Diff")
    state = Path(str(image) + ".state")
    vm.call(wire.PAUSE)
    reject(vm, prepare)
    image.write_bytes(b"untouched")
    reject(vm, diff)
    if state.exists() or image.read_bytes() != b"untouched":
        raise RuntimeError("Unprepared Diff modified the destination")
    image.unlink()
    vm.call(wire.RESUME)

    # Keep a guest command in flight with prepare. Monitor.call drains the
    # serial pipe while awaiting HTTP. Scheduling can deliver either one first.
    vm.proc.stdin.write(b"s")
    vm.call(prepare)
    if vm.serial().count(b"\x01") != 1:
        raise RuntimeError("Missing or duplicate probe while preparing")
    vm.state("Running")
    vm.ping()
    prepared = image.stat()
    offsets = initial_pages(image)
    vm.ping(b"t")
    vm.ping(b"w")
    vm.call(wire.PAUSE)
    vm.state("Paused")

    # Replace the prepared pathname with a different inode of identical
    # length. An unsuccessful completion must leave the real copy usable.
    held = image.with_name("held")
    image.rename(held)
    with image.open("xb") as f:
        f.truncate(prepared.st_size)
    replacement = image.stat()
    reject(vm, diff)
    if state.exists() or not os.path.samestat(replacement, image.stat()):
        raise RuntimeError("Diff accepted or replaced a different inode")
    held.replace(image)
    vm.call(diff)
    vm.state("Paused")
    if not os.path.samestat(prepared, image.stat()):
        raise RuntimeError("Diff replaced the prepared file")
    check_updates(image, offsets)
    saved = state.read_bytes()
    reject(vm, diff)
    if not saved or state.read_bytes() != saved or not os.path.samestat(prepared, image.stat()):
        raise RuntimeError("A second Diff changed the completed snapshot")
    vm.call(wire.RESUME)
    vm.ping()
    print("Prepared Diff retained the inode and 16 MiB of guest updates", flush=True)


def run(root):
    image, advice = root / "memory", root / "advice"
    with server(root / "boot.sock") as vm:
        capture(vm, image, advice)
    with server(root / "restored.sock") as vm:
        vm.call(bench.load_packet(image))
        vm.state("Running")
        vm.ping()
        vm.ping(b"s")
        vm.ping(b"t")
        export = wire.request("/snapshot/working-set", path=str(advice))
        vm.call(export)
        check_advice(advice)
        saved = advice.read_bytes()
        reject(vm, export)
        if advice.read_bytes() != saved:
            raise RuntimeError("Working-set export replaced an existing file")
        vm.ping()
    with server(root / "advised.sock") as vm:
        vm.call(wire.request("/snapshot/load", snapshot_path=str(image) + ".state",
                             mem_backend={"backend_type": "File", "backend_path": str(image)},
                             working_set_path=str(advice), resume_vm=True))
        vm.state("Running")
        vm.ping()
        vm.call(wire.PAUSE)
        vm.state("Paused")
        vm.call(wire.RESUME)
        vm.ping(b"s")
        vm.ping()
    print("Fresh KVM restores with and without working-set advice passed", flush=True)


if __name__ == "__main__":
    if sys.platform != "linux" or not os.access("/dev/kvm", os.R_OK | os.W_OK):
        sys.exit("Linux and access to /dev/kvm are required")
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="api-precopy-") as tmp:
        run(Path(tmp))
