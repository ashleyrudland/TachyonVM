#!/usr/bin/env python3
"""Exercise full device checkpoints in fresh two-vCPU workers. Run tests/api_devices.sh first."""
import http.client
import os
from pathlib import Path
import platform
import shutil
import sys
import tempfile

from api_devices_guest import Probe, boot_devices, exercise_io, supported
from api_guest import ASSETS, ROOT, bench, server, wire


def save(vm, image):
    vm.call(wire.PAUSE)
    vm.state("Paused")
    vm.call(bench.save_packet(image))
    vm.state("Paused")


def packet(image, **options):
    return wire.request("/snapshot/load", snapshot_path=str(image) + ".state",
                        mem_backend={"backend_type": "File", "backend_path": str(image)}, **options)


def restore(vm, image, **options):
    vm.call(packet(image, **options))
    vm.state("Paused")
    probe = Probe(vm)
    probe.expect("/machine-config", vcpu_count=2, mem_size_mib=512)
    return probe


def resume(vm, uart=False):
    vm.call(wire.RESUME)
    vm.state("Running")
    if uart:
        vm.proc.stdin.write(b"r")


def check_rejected(root, image, devices):
    def reject(label, request):
        with server(root / (label + ".sock")) as vm:
            vm.api.sendall(request)
            with http.client.HTTPResponse(vm.api) as response:
                response.begin()
                body = response.read()
                if response.status != 400:
                    raise RuntimeError(f"Expected rejection of {label}, got {response.status} {body!r}")
            vm.state("Not started")

    # The last bytes are the device checksum. Keep the RAM and manifest
    # identical so that matching only the two image headers cannot pass.
    payload = bytearray(Path(str(image) + ".state").read_bytes())
    for name, data in (("truncated", payload[:-1]), ("corrupt", payload)):
        if name == "corrupt":
            data[-1] ^= 1
        state = root / (name + ".state")
        state.write_bytes(data)
        reject(name, wire.request("/snapshot/load", snapshot_path=str(state), mem_file_path=str(image)))
    wrong = root / "wrong-size"
    with wrong.open("xb") as fp:
        fp.truncate(2 << 20)  # Aligned, accessible, and smaller than either backing.
    if "disk" in devices:
        reject("disk-size", packet(image, drive_overrides=[dict(drive_id="data", path_on_host=str(wrong))]))
    if "pmem" in devices:
        reject("pmem-size", packet(image, pmem_overrides=[dict(id="data", path_on_host=str(wrong))]))
    print("Rejected truncated/corrupt state and mismatched storage capacities", flush=True)


def run(root, image, initrd, devices):
    first, second, third = root / "first", root / "second", root / "third"
    with server(root / "boot.sock") as vm:
        boot_devices(vm, root, devices, image, initrd, cpus=2, snapshot=True)
        probe = Probe(vm)
        probe.marker("ok cpu-count")
        probe.marker("ok devices-ready")
        save(vm, first)

    check_rejected(root, first, devices)
    # The original external files go away. Writes after restore must reach
    # the supplied copies, and the vsock listener must bind its new path.
    clone = root / "clone"
    clone.mkdir()
    overrides = {}
    for name in ("disk", "pmem"):
        if name not in devices:
            continue
        path = clone / name
        shutil.copyfile(root / name, path)
        (root / name).unlink()
        if name == "disk":
            overrides["drive_overrides"] = [dict(drive_id="data", path_on_host=str(path))]
        else:
            overrides["pmem_overrides"] = [dict(id="data", path_on_host=str(path))]
    if "vsock" in devices:
        overrides["vsock_override"] = dict(uds_path=str(clone / "vsock"))
    stats = "/balloon/statistics"
    memory = "/hotplug/memory"
    with server(root / "io.sock") as vm:
        probe = restore(vm, first, **overrides)
        resume(vm, uart=True)
        probe.marker("ok checkpoint-resumed")
        exercise_io(probe, clone, devices)
        if not devices.intersection({"balloon", "hotplug"}):
            probe.marker("guest done")
            return
        if "balloon" in devices:
            probe.patch("/balloon", amount_mib=64)
            probe.marker("ok balloon-grew")
            probe.expect(stats, target_pages=16384, actual_pages=16384)
            probe.patch(stats, stats_polling_interval_s=2)
        save(vm, second)
        if "balloon" in devices:
            saved_stats = probe.get(stats)

    with server(root / "balloon.sock") as vm:
        probe = restore(vm, second)
        if "balloon" in devices:
            probe.expect("/balloon", amount_mib=64, stats_polling_interval_s=2)
            if probe.get(stats) != saved_stats:
                raise RuntimeError("Paused restore lost balloon counters or guest statistics")
        resume(vm)
        if "balloon" in devices:
            probe.patch("/balloon", amount_mib=0)
            probe.marker("ok balloon-shrank")
            probe.expect(stats, target_pages=0, actual_pages=0)
        if "hotplug" not in devices:
            probe.marker("guest done")
            return
        probe.patch(memory, requested_size_mib=256)
        probe.expect(memory, requested_size_mib=256, plugged_size_mib=256)
        probe.marker("ok memory-plugged")
        # Touching more than a full guest's worth of pages can be slow on
        # emulated CPUs. It is separate from the device control deadlines.
        probe.marker("ok hotplug-filled", timeout=120)
        save(vm, third)

    with server(root / "hotplug.sock") as vm:
        probe = restore(vm, third)
        probe.expect(memory, requested_size_mib=256, plugged_size_mib=256)
        resume(vm, uart=True)
        probe.marker("ok hotplug-intact", timeout=120)
        probe.patch(memory, requested_size_mib=0)
        probe.expect(memory, requested_size_mib=0, plugged_size_mib=0)
        probe.marker("ok memory-unplugged")
        probe.marker("guest done")


def main():
    if sys.platform == "linux" and not os.access("/dev/kvm", os.R_OK | os.W_OK):
        print("SKIP device checkpoint test, /dev/kvm unavailable")
        return
    arch = {"arm64": "aarch64"}.get(platform.machine(), platform.machine())
    image = ASSETS / "Image"
    initrd = ROOT / "build" / "api-devices" / arch / "init.cpio"
    if not image.is_file() or not initrd.is_file():
        sys.exit("Run make guest and tests/api_devices.sh first")
    devices = supported(image) - {"power"}
    if not devices:
        sys.exit("No built-in guest device drivers available")
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="tvm-snap-") as tmp:
        run(Path(tmp), image, initrd, devices)
    print("Two-vCPU guest device checkpoints passed for " + ", ".join(sorted(devices)))


if __name__ == "__main__":
    main()
