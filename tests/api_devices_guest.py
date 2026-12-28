#!/usr/bin/env python3
"""Exercise real guest drivers. Run make api guest and tests/api_devices.sh first."""
import http.client
import json
import os
from pathlib import Path
import platform
import re
import socket
import sys
import tempfile
import time
import zlib

from api_guest import ASSETS, ROOT, bench, server, wire

DRIVERS = {
    "disk": ("VIRTIO_BLK",),
    "pmem": ("VIRTIO_PMEM", "BLK_DEV_PMEM"),
    "rng": ("HW_RANDOM_VIRTIO",),
    "vsock": ("VIRTIO_VSOCKETS",),
    "balloon": ("VIRTIO_BALLOON",),
    "hotplug": ("VIRTIO_MEM", "MEMORY_HOTPLUG", "MEMORY_HOTREMOVE"),
    "power": ("ARM_AMBA", "GPIO_PL061", "KEYBOARD_GPIO", "INPUT_EVDEV"),
}


def supported(image):
    # There are no modules in this initramfs. Skip only drivers known to be
    # absent from the kernel, never turn a failed device test into a skip.
    data = image.read_bytes()
    marker = b"IKCFG_ST"
    start = data.find(marker)
    if start < 0:
        print("No embedded kernel config. Attempting all device tests.")
        return set(DRIVERS)
    config = set(zlib.decompress(data[start + len(marker):], 31).decode().splitlines())
    selected = set()
    for device, flags in DRIVERS.items():
        missing = [key for key in flags if "CONFIG_" + key + "=y" not in config]
        if missing:
            print("SKIP", device, "kernel lacks built-in", ", ".join(missing))
        else:
            selected.add(device)
    return selected


class Probe:
    def __init__(self, vm):
        self.vm = vm
        self.log = b""

    def marker(self, name, timeout=20):
        deadline = time.monotonic() + timeout
        line = name.encode() + b"\n"
        while line not in self.log:
            if time.monotonic() >= deadline:
                raise TimeoutError(f"Waiting for {name!r}, serial tail {self.log[-2048:]!r}")
            self.log += bytes(self.vm.serial(0.025)).replace(b"\r", b"")
            if b"not ok " in self.log or b"Kernel panic" in self.log:
                raise RuntimeError(f"Guest check failed, serial tail {self.log[-2048:]!r}")
        print(name, flush=True)

    def get(self, route):
        self.vm.api.sendall(f"GET {route} HTTP/1.1\r\nHost: localhost\r\n\r\n".encode())
        with http.client.HTTPResponse(self.vm.api) as response:
            response.begin()
            body = response.read()
            if response.status != 200:
                raise RuntimeError(f"GET {route} returned {response.status}, {body!r}")
        return json.loads(body)

    def patch(self, route, **options):
        self.vm.call(wire.request(route, "PATCH", **options))

    def expect(self, route, **expected):
        deadline = time.monotonic() + 8
        while True:
            result = self.get(route)
            if all(result.get(k) == v for k, v in expected.items()):
                return result
            if time.monotonic() >= deadline:
                raise RuntimeError(f"GET {route} expected {expected}, received {result}")
            time.sleep(0.025)

    def balloon(self):
        stats = "/balloon/statistics"
        hint = "/balloon/hinting/"
        self.expect("/balloon", amount_mib=0)
        self.patch("/balloon", amount_mib=64)
        self.marker("ok balloon-grew")
        self.expect(stats, target_pages=16384, actual_pages=16384, actual_mib=64)
        self.patch(stats, stats_polling_interval_s=2)
        self.expect("/balloon", stats_polling_interval_s=2)
        # An old report can carry fresh target/actual counters. Require the
        # guest-reported memory total to reflect this particular inflation.
        before = re.search(rb"MemTotal (\d+) KiB\n", self.log)
        if not before:
            raise RuntimeError("Guest did not report its initial memory size")
        report = self.expect(stats, total_memory=int(before[1]) * 1024 - (64 << 20))
        if not (report.get("total_memory", 0) > report.get("free_memory", -1) >= 0):
            raise RuntimeError(f"Missing or invalid guest statistics {report}")
        self.patch("/balloon", amount_mib=0)
        self.marker("ok balloon-shrank")
        self.expect(stats, target_pages=0, actual_pages=0)
        self.patch(hint + "start", acknowledge_on_stop=False)
        self.expect(hint + "status", host_cmd=2, guest_cmd=0)
        self.patch(hint + "stop")
        self.expect(hint + "status", host_cmd=1)
        self.patch(hint + "start", acknowledge_on_stop=True)
        self.expect(hint + "status", host_cmd=1, guest_cmd=0)
        print("Guest statistics and both hinting modes passed", flush=True)

    def hotplug(self):
        path = "/hotplug/memory"
        self.expect(path, plugged_size_mib=0, requested_size_mib=0)
        for size, name in ((256, "memory-plugged"), (0, "memory-unplugged")):
            self.patch(path, requested_size_mib=size)
            self.expect(path, plugged_size_mib=size, requested_size_mib=size)
            self.marker("ok " + name)


def echo(path):
    with socket.socket(socket.AF_UNIX) as listener, socket.socket(socket.AF_UNIX) as stream:
        listener.settimeout(10)
        listener.bind(str(path) + "_7001")
        listener.listen(1)
        stream.settimeout(10)
        stream.connect(str(path))
        stream.sendall(b"CONNECT 7000\n")
        with stream.makefile("rb") as reader:
            reply = reader.readline(64).split()
            if len(reply) != 2 or reply[0] != b"OK" or not reply[1].isdigit():
                raise RuntimeError(f"Guest vsock handshake failed {reply!r}")
            message = os.urandom(4096)
            stream.sendall(message)
            if reader.read(len(message)) != message:
                raise RuntimeError("Guest vsock echo differed")
        inbound, _ = listener.accept()
        with inbound, inbound.makefile("rb") as reader:
            inbound.settimeout(10)
            if reader.read(len(message)) != message:
                raise RuntimeError("Guest-initiated vsock payload differed")
            inbound.sendall(b"pong")


def boot_devices(vm, root, devices, image, initrd, *, cpus=1, snapshot=False):
    def put(route, **data):
        vm.call(wire.request(route, **data))

    put("/machine-config", vcpu_count=cpus, mem_size_mib=512)
    args = wire.ARGS + f" t.cpus={cpus}"
    if snapshot:
        args += " t.snapshot=1"
    for name, mib in (("disk", 8), ("pmem", 4)):
        if name not in devices:
            continue
        path = root / name
        with path.open("xb") as fp:
            fp.write(f"TACHYONVM-{name.upper()}-OK".encode())
            fp.truncate(mib << 20)
        args += f" t.{name}={mib * 2048}"
        if name == "disk":
            args += " t.swap=20480"
            put("/drives/data", drive_id="data", path_on_host=str(path),
                is_root_device=False, is_read_only=False, cache_type="Writeback")
        else:
            put("/pmem/data", id="data", path_on_host=str(path), root_device=False, read_only=False)
    if "rng" in devices:
        put("/entropy")
        args += " t.rng=1"
    if "balloon" in devices:
        put("/balloon", amount_mib=0, deflate_on_oom=False, stats_polling_interval_s=1,
            free_page_hinting=True, free_page_reporting=True)
        args += " t.balloon=64"
    if "hotplug" in devices:
        put("/hotplug/memory", total_size_mib=256, block_size_mib=2, slot_size_mib=128)
        args += " t.hotplug=256"
    if "vsock" in devices:
        put("/vsock", guest_cid=42, uds_path=str(root / "vsock"))
        args += " t.vsock=1"
    if "power" in devices:
        args += " t.power=1"
    put("/boot-source", kernel_image_path=str(image), initrd_path=str(initrd), boot_args=args)
    put("/actions", action_type="InstanceStart")
    vm.state("Running")


def exercise_io(probe, root, devices):
    for name in ("disk", "pmem"):
        if name in devices:
            probe.marker("ok " + name + "-write-read")
            with (root / name).open("rb") as fp:
                fp.seek(65536)
                if fp.read(4096) != bytes((i*37 + 15) % 256 for i in range(4096)):
                    raise RuntimeError(f"{name} backing file did not receive guest writes")
            if name == "disk":
                replacement = root / "replacement"
                with replacement.open("xb") as fp:
                    fp.write(b"TACHYONVM-DISK-REPLACED")
                    fp.truncate(10 << 20)
                probe.patch("/drives/data", drive_id="data", path_on_host=str(replacement))
                probe.marker("ok disk-resized")
                probe.marker("ok disk-replaced")
    if "rng" in devices:
        probe.marker("ok rng-read")
    if "vsock" in devices:
        probe.marker("ok vsock-listen")
        echo(root / "vsock")
        probe.marker("ok vsock-echo")
        probe.marker("ok vsock-connect")
    probe.marker("guest waiting")


def run(vm, root, devices, image, initrd):
    boot_devices(vm, root, devices, image, initrd)
    probe = Probe(vm)
    probe.marker("ok cpu-count")
    exercise_io(probe, root, devices)
    if "balloon" in devices:
        probe.balloon()
    if "hotplug" in devices:
        probe.hotplug()
    if "power" in devices:
        probe.marker("ok power-listening")
        vm.call(wire.request("/actions", action_type="SendCtrlAltDel"))
        probe.marker("ok power-press-release")
    probe.marker("guest done")


def power_after_restore(root, image, initrd):
    # Save with the guest blocked on an open evdev descriptor. Restoring only
    # RAM and the GIC loses the PL061 interrupt-enable and edge configuration.
    checkpoint = root / "power"
    with server(root / "before.sock") as vm:
        vm.call(wire.request("/machine-config", vcpu_count=1, mem_size_mib=512))
        vm.call(wire.request("/boot-source", kernel_image_path=str(image),
                             initrd_path=str(initrd), boot_args=wire.ARGS + " t.power=1"))
        vm.call(wire.request("/actions", action_type="InstanceStart"))
        Probe(vm).marker("ok power-listening")
        vm.call(wire.PAUSE)
        vm.call(bench.save_packet(checkpoint))
    with server(root / "after.sock") as vm:
        vm.call(bench.load_packet(checkpoint))
        vm.state("Running")
        vm.call(wire.request("/actions", action_type="SendCtrlAltDel"))
        probe = Probe(vm)
        probe.marker("ok power-press-release")
        probe.marker("guest done")
    print("Restored ARM GPIO power button passed", flush=True)


def main():
    if sys.platform == "linux" and not os.access("/dev/kvm", os.R_OK | os.W_OK):
        print("SKIP guest API devices, /dev/kvm unavailable")
        return
    arch = {"arm64": "aarch64"}.get(platform.machine(), platform.machine())
    image = ASSETS / "Image"
    initrd = ROOT / "build" / "api-devices" / arch / "init.cpio"
    if not image.is_file() or not initrd.is_file():
        sys.exit("Run make guest and tests/api_devices.sh before the guest device test")
    devices = supported(image)
    if arch != "aarch64":
        devices.discard("power")
    if not devices:
        sys.exit("No built-in guest device drivers available")
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="tvm-dev-") as tmp:
        root = Path(tmp)
        with server(root / "api.sock") as vm:
            run(vm, root, devices, image, initrd)
        if "power" in devices:
            power_after_restore(root, image, initrd)
    print("Passed guest device tests for " + ", ".join(sorted(devices)))


if __name__ == "__main__":
    main()
