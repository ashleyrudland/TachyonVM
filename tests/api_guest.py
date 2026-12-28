#!/usr/bin/env python3
"""Black-box Firecracker API smoke test. Run after make api guest on a KVM or HVF host."""
import contextlib
import http.client
import json
import os
from pathlib import Path
import platform
import signal
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
API = ROOT / ("build/linux" if sys.platform == "linux" else "build") / "tachyonvm-api"
sys.path.insert(0, str(ROOT))
from linux import bench

wire = bench.wire
ASSETS = ROOT / ".assets"
if sys.platform == "linux":
    ASSETS = ASSETS / "linux" / platform.machine()


class Guest(bench.Monitor):
    def state(self, expected):
        self.api.sendall(b"GET / HTTP/1.1\r\nHost: localhost\r\n\r\n")
        with http.client.HTTPResponse(self.api) as reply:
            reply.begin()
            body = reply.read()
            if reply.status != 200:
                raise RuntimeError(f"GET / returned {reply.status}: {body!r}")
        info = json.loads(body)
        if info.get("id") != "demo" or info.get("state") != expected:
            raise RuntimeError(f"Expected demo in state {expected}, got {info!r}")

    def ping(self, op=b"p"):
        # restored.c acknowledges exactly one command with SOH. It also
        # sends SOH at boot, so drain that separately before any pings.
        if b"\x01" in self.serial(0.02):
            raise RuntimeError("Unexpected guest acknowledgement before command")
        self.proc.stdin.write(op)
        if self.serial().count(b"\x01") != 1:
            raise RuntimeError(f"Unexpected guest response to {op!r}")

    def snapshot(self, image):
        self.call(wire.PAUSE)
        self.state("Paused")
        self.call(bench.save_packet(image))
        for path in (image, Path(str(image) + ".state")):
            if not path.is_file() or not path.stat().st_size:
                raise RuntimeError(f"Missing or empty snapshot file: {path}")
        self.state("Paused")
        self.call(wire.RESUME)
        self.state("Running")
        self.ping()


@contextlib.contextmanager
def server(path):
    # Short, unique AF_UNIX pathname for each fresh server.
    args = [API, "--api-sock", path,
            "--id", "demo", "--log-path", "/dev/null"]
    with subprocess.Popen(args, cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          bufsize=0, start_new_session=True) as proc, socket.socket(socket.AF_UNIX) as api:
        try:
            api.settimeout(60)
            deadline = time.monotonic() + 20
            while True:
                try:
                    api.connect(str(path))
                    break
                except (FileNotFoundError, ConnectionRefusedError):
                    if proc.poll() is not None or time.monotonic() >= deadline:
                        raise RuntimeError("Firecracker API server failed to start")
                    time.sleep(0.01)
            vm = Guest(proc, api)
            vm.state("Not started")
            yield vm
        finally:
            api.close()
            proc.terminate()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()
                raise


def main():
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="api-guest-") as tmp:
        root = Path(tmp)
        first, second = root / "first", root / "second"
        with server(root / "boot.sock") as vm:
            metrics = root / "metrics"
            vm.call(wire.request("/metrics", metrics_path=str(metrics), emit_id=True, properties={"run": "smoke"}))
            vm.call(wire.request("/machine-config", vcpu_count=1, mem_size_mib=512, track_dirty_pages=True))
            vm.call(wire.request("/boot-source", kernel_image_path=str(ASSETS / "Image"),
                                 initrd_path=str(ASSETS / "restored.cpio"), boot_args=wire.ARGS))
            vm.call(wire.request("/actions", action_type="InstanceStart"))
            vm.serial()
            vm.state("Running")
            for _ in range(2):
                vm.call(wire.request("/actions", action_type="FlushMetrics"))
            first_metrics, second_metrics = map(json.loads, metrics.read_text().splitlines())
            if (first_metrics["id"] != "demo" or first_metrics["properties"] != {"run": "smoke"} or
                    first_metrics["utc_timestamp_ms"] <= 0 or
                    second_metrics["tachyonvm"]["api_requests"] != first_metrics["tachyonvm"]["api_requests"] + 1):
                raise RuntimeError("Unexpected metrics output")
            vm.ping()
            vm.ping(b"Q")  # A UART payload must not shut down the worker.
            vm.ping(b"\0")
            vm.snapshot(first)
        print("Boot, UART, full snapshot and resume passed", flush=True)

        with server(root / "paused.sock") as vm:
            vm.call(wire.request("/snapshot/load", snapshot_path=str(first) + ".state",
                                 mem_backend={"backend_type": "File", "backend_path": str(first)}))
            vm.state("Paused")
            vm.proc.stdin.write(b"p")
            if b"\x01" in vm.serial(0.05):
                raise RuntimeError("Guest ran before resume")
            vm.call(wire.RESUME)
            if vm.serial().count(b"\x01") != 1:
                raise RuntimeError("Missing or duplicate queued UART reply")
            vm.state("Running")
            vm.ping()
            vm.ping(b"s")  # Touch scattered restored pages before saving again.
            vm.snapshot(second)
        print("Default paused restore, guest memory writes and second snapshot passed", flush=True)

        with server(root / "auto.sock") as vm:
            vm.call(bench.load_packet(second))  # resume_vm=true
            vm.state("Running")
            vm.ping()
            if sys.platform == "darwin":
                # Multiple HVF FIFO loads plus a trailing byte. The raw
                # guest replies once per character, including NUL.
                burst = b"pAQ\0" * 64 + b"p"
                vm.call(wire.PAUSE)
                vm.proc.stdin.write(burst)
                if b"\x01" in vm.serial(0.05):
                    raise RuntimeError("Serial burst reached paused guest")
                vm.call(wire.RESUME)
                replies = 0
                until = time.monotonic() + 5
                while replies < len(burst) and time.monotonic() < until:
                    replies += vm.serial(0.05).count(b"\x01")
                if replies != len(burst) or b"\x01" in vm.serial(0.05):
                    raise RuntimeError(f"Expected {len(burst)} guest replies, got {replies}")
        print("Fresh auto-resumed restore and UART ping passed", flush=True)


if __name__ == "__main__":
    main()
