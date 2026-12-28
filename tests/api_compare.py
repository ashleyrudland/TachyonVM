#!/usr/bin/env python3
"""Run the same HTTP and UART sequence against three monitors on Linux KVM."""
import contextlib
import http.client
import json
import os
from pathlib import Path
import platform
import select
import signal
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
API = ROOT / ("build/linux" if sys.platform == "linux" else "build") / "tachyonvm-api"
ASSETS = ROOT / ".assets/linux" / platform.machine()
COMMANDS = {
    "Firecracker": [ASSETS / "firecracker"],
    "BloodVM": [ASSETS / "bloodvm"],
    "TachyonVM": [API],
}


def normalized(obj, folder):
    # Only remove per-run paths. Product names, defaults, field presence,
    # error text and version strings all count toward body differences.
    text = json.dumps(obj, sort_keys=True)
    return text.replace(str(folder), "$RUN").replace(str(ASSETS), "$ASSETS")


@contextlib.contextmanager
def server(name, case, folder, rows):
    sock = folder / "api"
    sock.unlink(missing_ok=True)
    args = [*COMMANDS[name], "--api-sock", sock, "--id", "demo"]
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          start_new_session=True, bufsize=0) as proc:
        try:
            until = time.monotonic() + 30
            while not sock.exists():
                if proc.poll() is not None or time.monotonic() > until:
                    raise RuntimeError(f"{name} failed to start in {case}")
                time.sleep(.01)

            def request(method, path, data=None, expected=None):
                body = b"" if data is None else json.dumps(data, separators=(",", ":")).encode()
                packet = f"{method} {path} HTTP/1.1\r\nHost: localhost\r\n".encode()
                if body:
                    packet += f"Content-Type: application/json\r\nContent-Length: {len(body)}\r\n".encode()
                with socket.socket(socket.AF_UNIX) as client:
                    client.settimeout(100)
                    client.connect(str(sock))
                    client.sendall(packet + b"\r\n" + body)
                    with http.client.HTTPResponse(client) as reply:
                        reply.begin()
                        raw = reply.read()
                        status = reply.status
                response = json.loads(raw) if raw else None
                rows.append((case, method, path, normalized(data, folder), status,
                             normalized(response, folder)))
                if expected is not None and status != expected:
                    raise RuntimeError(f"{name} {case} {path} returned {status}, expected {expected}")

            def uart(command=None):
                if command:
                    proc.stdin.write(command)
                until = time.monotonic() + 90
                while True:
                    left = until - time.monotonic()
                    if left <= 0 or not select.select([proc.stdout], [], [], left)[0]:
                        raise TimeoutError(f"{name} {case} missing guest reply")
                    data = os.read(proc.stdout.fileno(), 4096)
                    if not data:
                        raise RuntimeError(f"{name} {case} guest ended")
                    if b"\x01" in data:
                        break
                rows.append((case, "UART", command.decode() if command else "ready", None, "SOH", None))

            yield request, uart
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    os.killpg(proc.pid, signal.SIGKILL)
                    proc.wait()
            sock.unlink(missing_ok=True)


def run(name, folder):
    rows = []
    machine = dict(vcpu_count=1, mem_size_mib=512, track_dirty_pages=True)
    boot = dict(kernel_image_path=str(ASSETS / "Image"), initrd_path=str(ASSETS / "restored.cpio"),
                boot_args="console=ttyS0 quiet reboot=k panic=1")
    snapshot = dict(snapshot_path=str(folder / "vmstate"), mem_file_path=str(folder / "vmram"),
                    snapshot_type="Full")
    with server(name, "boot", folder, rows) as (q, ping):
        q("GET", "/")
        q("GET", "/version")
        q("GET", "/machine-config")
        q("PUT", "/machine-config", machine, 204)
        q("PATCH", "/machine-config", {"track_dirty_pages": True})
        q("GET", "/machine-config")
        q("PUT", "/boot-source", boot, 204)
        q("GET", "/vm/config")
        q("PUT", "/actions", {"action_type": "InstanceStart"}, 204)
        ping()
        q("GET", "/")
        ping(b"p")
        q("PATCH", "/vm", {"state": "Paused"}, 204)
        q("GET", "/")
        q("PUT", "/snapshot/create", snapshot, 204)
        q("PATCH", "/vm", {"state": "Resumed"}, 204)
        ping(b"p")
    for case in ("paused", "resumed"):
        with server(name, case, folder, rows) as (q, ping):
            load = dict(snapshot_path=snapshot["snapshot_path"],
                        mem_backend=dict(backend_type="File", backend_path=snapshot["mem_file_path"]))
            if case == "resumed":
                load["resume_vm"] = True
            q("PUT", "/snapshot/load", load, 204)
            q("GET", "/")
            q("GET", "/vm/config")
            if case == "paused":
                q("PATCH", "/vm", {"state": "Resumed"}, 204)
            ping(b"p")
            ping(b"s")
    with server(name, "config", folder, rows) as (q, _):
        disk = folder / "data"
        with disk.open("wb") as f:
            f.truncate(4 * 1024 * 1024)
        q("PUT", "/machine-config", dict(vcpu_count=2, mem_size_mib=256))
        q("GET", "/machine-config")
        q("PUT", "/machine-config", dict(vcpu_count=1, mem_size_mib=512))
        q("PUT", "/boot-source", {"kernel_image_path": boot["kernel_image_path"]})
        q("PUT", "/drives/data", dict(drive_id="data", path_on_host=str(disk),
                                      is_root_device=False, is_read_only=True))
        q("PUT", "/entropy", {})
        q("PUT", "/balloon", dict(amount_mib=16, deflate_on_oom=True))
        q("GET", "/balloon")
        q("PUT", "/vsock", dict(guest_cid=3, uds_path=str(folder / "v.sock")))
        q("PUT", "/serial", dict(serial_out_path=str(folder / "serial")))
        q("PUT", "/logger", dict(log_path=str(folder / "log"), level="Info", show_level=True))
        q("PUT", "/metrics", dict(metrics_path=str(folder / "metrics")))
        q("PUT", "/mmds", {"test": {"foo": "x"}})
        q("PATCH", "/mmds", {"test": {"bar": "y"}})
        q("GET", "/mmds")
        q("GET", "/vm/config")
        q("PUT", "/actions", {"action_type": "FlushMetrics"})
        q("PUT", "/machine-config", dict(vcpu_count=0, mem_size_mib=512))
        q("PATCH", "/vm", {"state": "Paused"})
        q("PUT", "/snapshot/load", {"snapshot_path": "invalid"})
    return rows


def report(results):
    if any(len(rows) != 48 for rows in results):
        raise RuntimeError("Incomplete test sequence")
    print("| Case | Request | Firecracker | BloodVM | TachyonVM | Bodies matching Firecracker |")
    print("|---|---|---:|---:|---:|---|")
    status = [0, 0]
    bodies = [0, 0]
    replies = 0
    for ref, blood, tachyon in zip(*results):
        if not ref[:4] == blood[:4] == tachyon[:4]:
            raise RuntimeError("Requests differ between monitors")
        case, method, path = ref[:3]
        same = []
        if method == "UART":
            replies += 1
        else:
            for i, (label, other) in enumerate((("BloodVM", blood), ("TachyonVM", tachyon))):
                status[i] += other[4] == ref[4]
                if other[5] == ref[5]:
                    bodies[i] += 1
                    same.append(label)
        match = ", ".join(same) or ("—" if method == "UART" else "Neither")
        print(f"| {case} | `{method} {path}` | {ref[4]} | {blood[4]} | {tachyon[4]} | {match} |")
    if replies != 7:
        raise RuntimeError("Incomplete UART checks")
    print()
    for i, name in enumerate(("BloodVM", "TachyonVM")):
        print(f"- {name} matched Firecracker on {status[i]}/41 HTTP statuses and {bodies[i]}/41 bodies.")
    print(f"- All three monitors completed {replies}/7 guest checks.")


if __name__ == "__main__":
    results = []
    for name in COMMANDS:
        with tempfile.TemporaryDirectory(dir="/tmp", prefix="compare-") as tmp:
            results.append(run(name, Path(tmp)))
    report(results)
