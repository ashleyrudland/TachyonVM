#!/usr/bin/env python3
"""Boot, pause, snapshot and restore an SMP guest. Build with tests/api_smp.sh."""
import argparse
import http.client
import json
from pathlib import Path
import platform
import tempfile

from api_guest import ASSETS, ROOT, bench, server, wire


def response(vm, packet):
    vm.api.sendall(packet)
    with http.client.HTTPResponse(vm.api) as reply:
        reply.begin()
        return reply.status, reply.read()


def check_config(vm, count):
    for path in ("/machine-config", "/vm/config"):
        status, body = response(vm, f"GET {path} HTTP/1.1\r\nHost: localhost\r\n\r\n".encode())
        if status != 200:
            raise RuntimeError(f"GET {path} returned {status}, {body!r}")
        info = json.loads(body)
        if path == "/vm/config":
            info = info["machine-config"]
        if info["vcpu_count"] != count or info["mem_size_mib"] != 512:
            raise RuntimeError(f"Unexpected machine configuration {info!r}")


def expect_still(vm):
    vm.state("Paused")
    if b"\x01" in vm.serial(0.35):
        raise RuntimeError("Delayed probe ran while vCPUs were paused")


def complete(vm):
    vm.call(wire.RESUME)
    vm.state("Running")
    if vm.serial().count(b"\x01") != 1:
        raise RuntimeError("Delayed probe failed to resume")
    vm.ping()


def check_mismatch(root, image, count):
    # Preserve the RAM pairing bytes and device state. Only the recorded
    # guest topology in this temporary copy disagrees with the CPU image.
    manifest = Path(str(image) + ".state").read_bytes()
    end = 4 + int.from_bytes(manifest[:4], "little")
    data = json.loads(manifest[4:end])
    machine = data["machine-config"]
    if machine["vcpu_count"] != count or machine["mem_size_mib"] != 512:
        raise RuntimeError("Saved machine configuration does not match the running guest")
    incorrect = root / "incorrect.state"
    with server(root / "mismatch.sock") as vm:
        for key, value in (("vcpu_count", 1 if count != 1 else 2), ("mem_size_mib", 256)):
            data["machine-config"] = dict(machine, **{key: value})
            config = json.dumps(data, separators=(",", ":")).encode()
            incorrect.write_bytes(len(config).to_bytes(4, "little") + config + manifest[end:])
            status, body = response(vm, wire.request("/snapshot/load", snapshot_path=str(incorrect),
                                                    mem_file_path=str(image)))
            if not 400 <= status < 500:
                raise RuntimeError(f"Expected mismatched {key} rejection, got {status}, {body!r}")
            vm.state("Not started")
        # The same server and RAM must accept the original topology.
        vm.call(wire.request("/snapshot/load", snapshot_path=str(image) + ".state",
                             mem_file_path=str(image)))
        vm.state("Paused")
        check_config(vm, count)
        vm.call(wire.RESUME)
        vm.ping()


def run(count, initrd):
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="tvm-smp-") as tmp:
        root = Path(tmp)
        first, second = root / "first", root / "second"
        with server(root / "boot.sock") as vm:
            vm.call(wire.request("/machine-config", vcpu_count=count, mem_size_mib=512))
            check_config(vm, count)
            vm.call(wire.request("/boot-source", kernel_image_path=str(ASSETS / "Image"),
                                 initrd_path=str(initrd), boot_args=wire.ARGS + f" t.cpus={count}"))
            vm.call(wire.request("/actions", action_type="InstanceStart"))
            vm.state("Running")
            boot = vm.serial()
            if f"online {count} expected {count}".encode() not in boot or boot.count(b"\x01") != 1:
                raise RuntimeError(f"Guest CPU count or first pinned probe failed, tail {boot[-512:]!r}")
            vm.ping()
            vm.ping(b"d")
            vm.call(wire.PAUSE)
            expect_still(vm)
            vm.call(bench.save_packet(first))
            complete(vm)
        with server(root / "paused.sock") as vm:
            vm.call(wire.request("/snapshot/load", snapshot_path=str(first) + ".state",
                                 mem_backend={"backend_type": "File", "backend_path": str(first)}))
            check_config(vm, count)
            expect_still(vm)
            complete(vm)
            vm.snapshot(second)
        with server(root / "resumed.sock") as vm:
            vm.call(bench.load_packet(second))
            vm.state("Running")
            check_config(vm, count)
            vm.ping()
            vm.ping()
        check_mismatch(root, second, count)
    print(f"{count} vCPUs passed pinned work, pause, snapshots, both restore modes and topology checks",
          flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("counts", type=int, nargs="*", default=[2, 8], help="vCPU counts (default 2 8)")
    args = parser.parse_args()
    arch = {"arm64": "aarch64"}.get(platform.machine(), platform.machine())
    initrd = ROOT / "build" / "api-smp" / arch / "init.cpio"
    if not initrd.is_file() or not (ASSETS / "Image").is_file():
        parser.error("Run make guest and tests/api_smp.sh first")
    for count in args.counts:
        if not 1 <= count <= 8:
            parser.error("vCPU count must be between 1 and 8")
        run(count, initrd)


if __name__ == "__main__":
    main()
