#!/usr/bin/env python3
"""Run BloodVM's Full snapshot and pswf workloads on native Apple HVF.

Uses the unmodified BloodVM monitor, an API socket and serial pipes, as in
tests/{client.h,live.c,restore.c}. Guests and kernel come from .assets.
Only JSON is written to stdout. Snapshot files are temporary, under /tmp.
"""
import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import select
import socket
import subprocess
import sys
import tempfile
import time

ASSETS = Path(__file__).resolve().parents[1] / ".assets"
REV = "da15244a9f85af3a433de4ce1bbb3e2601c53dc9"
VMM = ASSETS / ("bloodvm-" + REV[:12])
ARGS = "console=ttyS0 quiet reboot=k panic=1"
CLOCK = time.monotonic_ns


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as fp:
        for block in iter(lambda: fp.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def unpack(url, checksum, dest, strip=0):
    archive = dest.with_suffix(".tar.gz")
    subprocess.run(["curl", "-fsSL", "--retry", "3", "--max-time", "300",
                    "--proto", "=https", "-o", archive, url], check=True)
    if digest(archive) != checksum:
        raise SystemExit("SHA-256 mismatch for " + url)
    dest.mkdir()
    subprocess.run(["tar", "xzf", archive, "-C", dest, f"--strip-components={strip}"],
                   check=True)


def build():
    """Build with the same Blood release as upstream's tools/setup.sh."""
    if VMM.is_file():
        return
    ASSETS.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ASSETS) as tmp:
        src = Path(tmp) / "src"
        compiler = Path(tmp) / "blood"
        unpack(f"https://codeload.github.com/Deepam02/bloodvm/tar.gz/{REV}",
               "dd72283713f606fb555f35eaac39113696e750a2c3e759a43ad95cb3537c8088", src, 1)
        # Published in anomalyco/blood's v0.0.23 SHA256SUMS.txt.
        unpack("https://github.com/anomalyco/blood/releases/download/v0.0.23/"
               "blood-0.0.23-macos-arm64.tar.gz",
               "f211878a859e2c230a952092a10b07979783afc18d68ab321f4ea927c3e34355",
               compiler)
        subprocess.run(["tools/build-mac.sh"], cwd=src, stdout=sys.stderr, check=True,
                       env=dict(os.environ, PATH=str(compiler) + ":" + os.environ["PATH"]))
        (src / ".build/bloodvm").replace(VMM)


def request(path, /, method="PUT", **fields):
    body = json.dumps(fields, separators=(",", ":")).encode()
    return (f"{method} {path} HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\n"
            f"Content-Length: {len(body)}\r\n\r\n").encode() + body


PAUSE = request("/vm", "PATCH", state="Paused")
RESUME = request("/vm", "PATCH", state="Resumed")


class Monitor:
    def __init__(self, proc, api):
        self.proc = proc
        self.api = api
        self.partial_line = b""

    def call(self, packet):
        self.api.sendall(packet)
        data = b""
        while b"\r\n\r\n" not in data:
            part = self.api.recv(4096)
            if not part:
                raise RuntimeError(f"BloodVM closed API socket: {data!r}")
            data += part
        if not data.startswith(b"HTTP/1.1 204 "):
            raise RuntimeError(f"{packet.splitlines()[0]!r}: {data!r}")

    def serial(self, seconds=None):
        """Wait for an acknowledgement, or collect a fixed window of output."""
        deadline = time.monotonic() + (20 if seconds is None else seconds)
        out = self.proc.stdout
        data = bytearray()
        while True:
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([out], [], [], left)[0]:
                if seconds is None:
                    raise TimeoutError(f"no guest acknowledgement, tail: {data[-1024:]!r}")
                return data
            chunk = os.read(out.fileno(), 4096)
            if not chunk:
                raise RuntimeError(f"BloodVM ended, serial tail: {data[-1024:]!r}")
            data += chunk
            if seconds is None and b"\x01" in chunk:
                return data

    def gap(self, seconds):
        # Retain incomplete lines across collection windows. busy.c prints
        # CRLF on a tty and emits no line at all for a gap under 500 us.
        complete, _, self.partial_line = (self.partial_line + self.serial(seconds)).rpartition(b"\n")
        return gap_ms(complete + b"\n")

    def boot(self, init, extra=""):
        self.call(request("/machine-config", vcpu_count=1, mem_size_mib=512,
                          track_dirty_pages=init == "busy"))
        self.call(request("/boot-source", kernel_image_path=str(ASSETS / "Image"),
                          initrd_path=str(ASSETS / (init + ".cpio")), boot_args=ARGS + extra))
        self.call(request("/actions", action_type="InstanceStart"))
        self.serial()


@contextlib.contextmanager
def launch(tmp):
    sock = tmp / "api.sock"
    sock.unlink(missing_ok=True)
    with subprocess.Popen([VMM, "--api-sock", sock, "--log-path", "/dev/null"],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as proc, \
            socket.socket(socket.AF_UNIX) as api:
        try:
            deadline = time.monotonic() + 10
            api.settimeout(20)
            while True:
                try:
                    api.connect(str(sock))
                    break
                except (FileNotFoundError, ConnectionRefusedError):
                    if proc.poll() is not None or time.monotonic() >= deadline:
                        raise RuntimeError("BloodVM failed to start its API")
                    time.sleep(0.0001)
            yield Monitor(proc, api)
        finally:
            proc.kill()
            proc.wait()


def restore(tmp, runs):
    memory, state = tmp / "memory", tmp / "state"
    save = request("/snapshot/create", snapshot_type="Full", snapshot_path=str(state),
                   mem_file_path=str(memory))
    fresh, overwrite = [], []
    fresh_allocated = None
    with launch(tmp) as vm:
        vm.boot("restored")
        vm.serial(0.3)
        vm.call(PAUSE)
        for _ in range(runs):
            memory.unlink(missing_ok=True)
            for series in (fresh, overwrite):
                start = CLOCK()
                vm.call(save)
                series.append((CLOCK() - start) / 1e6)
                if series is fresh:
                    # sync_snapshot_files defaults to true. The API has already
                    # fsynced the new file. On macOS, writing over it fills holes.
                    fresh_allocated = memory.stat().st_blocks * 512
    os.sync()  # Match restore.c, outside the measured snapshot interval.
    info = memory.stat()
    if info.st_size != 512 << 20:
        raise RuntimeError(f"unexpected logical memory size: {info.st_size}")
    load = request("/snapshot/load", snapshot_path=str(state), resume_vm=True,
                   mem_backend={"backend_path": str(memory), "backend_type": "File"})
    timings = {key: [] for key in ["answer", "p", "s", "w", "f"]}
    for _ in range(runs):
        with launch(tmp) as vm:
            for key in "pswf":
                time.sleep(0.005)
                start = CLOCK()
                vm.proc.stdin.write(key.encode())
                if key == "p":
                    vm.call(load)
                    timings["answer"].append((CLOCK() - start) / 1e3)
                vm.serial()
                timings[key].append((CLOCK() - start) / 1e3)
    return dict(snapshot_ms=fresh, overwrite_ms=overwrite, fresh_allocated_bytes=fresh_allocated,
                allocated_bytes=info.st_blocks * 512,
                logical_bytes=info.st_size, state_bytes=state.stat().st_size, restore_us=timings)


def gap_ms(output):
    # busy.c only prints gaps >= 500 us. Zero means below the reporting threshold.
    return max((int(x) for x in re.findall(rb"gap (\d+)\r?\n", output)), default=0) / 1e3


def live(tmp, runs, rate):
    memory = tmp / "memory"
    save = request("/snapshot/create", snapshot_type="Full", snapshot_path=str(tmp / "state"),
                   mem_file_path=str(memory))
    gaps, total = [], []
    with launch(tmp) as vm:
        vm.boot("busy", f" MIB=200 WINDOW=64 RATE={rate}")
        vm.serial(0.2)
        for _ in range(runs + 1):
            start = CLOCK()
            memory.unlink(missing_ok=True)
            vm.call(PAUSE)
            vm.call(save)
            vm.call(RESUME)
            total.append((CLOCK() - start) / 1e6)
            gaps.append(vm.gap(0.1))
        quiet_gap = vm.gap(0.3)
    return dict(first_gap_ms=gaps[0], gap_ms=gaps[1:], total_ms=total[1:],
                first_total_ms=total[0], quiet_gap_ms=quiet_gap)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runs", type=int, default=7, help="samples per metric (default 7)")
    parser.add_argument("--build-only", action="store_true")
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    if (platform.system(), platform.machine()) != ("Darwin", "arm64"):
        parser.error("requires macOS on Apple silicon")
    build()
    subprocess.run(["codesign", "--verify", VMM], check=True)
    if args.build_only:
        return
    inputs = {name: digest(ASSETS / name) for name in ["Image", "busy.cpio", "restored.cpio"]}
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="bloodvm-") as tmp:
        result = restore(Path(tmp), args.runs)
        result["live"] = {str(rate): live(Path(tmp), args.runs, rate) for rate in (0, 5, -1)}
    result.update(monitor="BloodVM", revision=REV, compiler="Blood 0.0.23", backend="HVF",
                  runs=args.runs, vcpus=1, mib=512, assets_sha256=inputs)
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
