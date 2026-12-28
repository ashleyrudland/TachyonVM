#!/usr/bin/env python3
"""Send JavaScript to a disposable ARM64 Linux VM over its serial console."""
import argparse
from contextlib import contextmanager
import http.client
import json
import os
from pathlib import Path
import secrets
import select
import signal
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
API = ROOT / "build/tachyonvm-api"
KERNEL = ROOT / ".assets/Image"
IMAGE = ROOT / "build/node/node.cpio"
GZIP = IMAGE.with_suffix(".cpio.gz")
LIMIT = 4096
CLOCK = time.monotonic_ns
EMPTY = {"drives": [], "pmem": [], "network-interfaces": [], "device-passthrough": [],
         "vsock": None, "mmds-config": None, "memory-hotplug": None, "balloon": None, "entropy": None}


def ms(start):
    return (CLOCK() - start) / 1e6


def check_config(config):
    if any(k not in config or config[k] != v for k, v in EMPTY.items()):
        raise RuntimeError("Unexpected guest device or metadata configuration")
    machine = config["machine-config"]
    if (machine["vcpu_count"], machine["mem_size_mib"]) != (1, 512):
        raise RuntimeError("Unexpected CPU or RAM configuration")


def check_isolation(checks):
    expected = dict(uid=65534, gid=65534, caps="0000000000000000", noNewPrivs="1", seccomp="2",
                    interfaces=["lo"], routes=0, mounts=["rootfs", "proc", "tmpfs"],
                    missing=["ENOENT", "ENOENT"], hostEnv=False, external="EPERM", loopback="EPERM")
    if checks != expected:
        raise RuntimeError("Guest isolation check failed: " + ascii(checks))


class Guest:
    def __init__(self, proc, api, start, folder):
        self.proc, self.api, self.start, self.folder = proc, api, start, folder
        self.buffer = bytearray()
        self.seq = 0
        self.timings = {"socket_ms": ms(start)}
        self.info = {}
        os.set_blocking(proc.stdin.fileno(), False)

    def http(self, method, path, **options):
        body = json.dumps(options).encode() if options else b""
        headers = f"{method} {path} HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\n"
        self.api.sendall((headers + f"Content-Length: {len(body)}\r\n\r\n").encode() + body)
        with http.client.HTTPResponse(self.api) as resp:
            resp.begin()
            payload = resp.read()
            if resp.status != (200 if method == "GET" else 204):
                raise RuntimeError(f"{path} HTTP {resp.status}: {payload[:250]!r}")
            return json.loads(payload) if payload else None

    def line(self, until, limit=LIMIT):
        while b"\n" not in self.buffer:
            left = until - time.monotonic()
            if left <= 0 or not select.select([self.proc.stdout], [], [], left)[0]:
                raise TimeoutError(f"No complete serial reply within deadline ({len(self.buffer)} bytes)")
            chunk = os.read(self.proc.stdout.fileno(), limit)
            if not chunk:
                raise RuntimeError("VM closed the console")
            self.buffer.extend(chunk)
            if len(self.buffer) > limit and b"\n" not in self.buffer[:limit]:
                raise RuntimeError("Oversized guest frame")
        data, _, self.buffer = self.buffer.partition(b"\n")
        if len(data) >= limit:
            raise RuntimeError("Oversized guest frame")
        return bytes(data)

    def boot(self, image):
        self.http("PUT", "/machine-config", vcpu_count=1, mem_size_mib=512)
        self.http("PUT", "/boot-source", kernel_image_path=str(KERNEL), initrd_path=str(image),
                  boot_args="console=ttyS0 quiet reboot=k panic=1 rootfstype=ramfs")
        check_config(self.http("GET", "/vm/config"))
        self.http("PUT", "/actions", action_type="InstanceStart")
        deadline = time.monotonic() + 15
        # Ignore bounded Linux console diagnostics only up to PID 1's greeting.
        for _ in range(128):
            data = self.line(deadline)
            if data == b"!linux":
                break
        else:
            raise RuntimeError("Missing Linux init greeting")
        self.timings["linux_init_ms"] = ms(self.start)
        data = self.line(deadline)
        if not data.startswith(b"!{"):
            raise RuntimeError(f"Node startup failed: {data[:240]!r}")
        self.info = json.loads(data[1:])
        if self.info.get("platform") != "linux" or self.info.get("arch") != "arm64" or not self.info.get("ready"):
            raise RuntimeError("Expected Node.js on Linux ARM64")
        self.timings["node_ready_ms"] = ms(self.start)

    def snapshot(self, image):
        self.http("PATCH", "/vm", state="Paused")
        self.http("PUT", "/snapshot/create", snapshot_type="Full",
                  mem_file_path=str(image), snapshot_path=str(image) + ".state")

    def restore(self, image):
        self.http("PUT", "/snapshot/load", snapshot_path=str(image) + ".state", resume_vm=False,
                  mem_backend={"backend_path": str(image), "backend_type": "File"})
        check_config(self.http("GET", "/vm/config"))
        self.http("PATCH", "/vm", state="Resumed")
        self.timings["resumed_ms"] = ms(self.start)

    def exchange(self, timeout=5, **fields):
        until = time.monotonic() + timeout
        self.seq += 1
        frame = json.dumps(dict(id=self.seq, **fields), separators=(",", ":")).encode() + b"\n"
        if len(frame) > LIMIT:
            raise ValueError("Request exceeds 4096 bytes on the wire")
        while frame:
            left = until - time.monotonic()
            if left <= 0 or not select.select([], [self.proc.stdin], [], left)[1]:
                raise TimeoutError("Serial send timed out")
            frame = frame[os.write(self.proc.stdin.fileno(), frame):]
        data = self.line(until)
        if not data.startswith(b"!{"):
            raise RuntimeError("Invalid guest response frame")
        reply = json.loads(data[1:])
        if type(reply.get("id")) is not int or reply["id"] != self.seq:
            raise RuntimeError("Unexpected response ID")
        return reply

    def inspect(self):
        paths = [str(self.folder / "host-only"), str(self.folder / "api")]
        if not Path(paths[0]).is_file() or not Path(paths[1]).is_socket():
            raise RuntimeError("Host probes missing")
        checks = self.exchange(paths=paths)["checks"]
        check_isolation(checks)
        return checks

    def evaluate(self, source, timeout=5):
        start = CLOCK()
        reply = self.exchange(source=source, timeout=timeout)
        elapsed = ms(start)
        if "error" not in reply and ("value" not in reply or not isinstance(reply.get("logs"), list)):
            raise RuntimeError("Malformed guest result")
        return {**reply, "roundtrip_ms": elapsed, "from_launch_ms": ms(self.start)}


@contextmanager
def launch(image=IMAGE, snapshot=None):
    if sys.platform != "darwin" or not API.is_file() or (snapshot is None and not image.is_file()):
        raise RuntimeError("Run make node-image api on Apple silicon first")
    with tempfile.TemporaryDirectory(prefix="tvm-", dir="/tmp") as temp:
        root = Path(temp)
        marker = secrets.token_hex(16)
        (root / "host-only").write_text(marker)
        path = root / "api"
        # Pass no parent credentials or development environment to the VMM.
        env = dict(PATH="/usr/bin:/bin", HOME=temp, TMPDIR=temp, TACHYON_HOST_CANARY=marker)
        args = [API, "--api-sock", path, "--log-path", "/dev/null"]
        start = CLOCK()
        with subprocess.Popen(args, cwd=root, env=env, bufsize=0, start_new_session=True,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc, \
                socket.socket(socket.AF_UNIX) as api:
            try:
                api.settimeout(15)
                while True:
                    try:
                        api.connect(str(path))
                        break
                    except (FileNotFoundError, ConnectionRefusedError):
                        if proc.poll() is not None or ms(start) > 5000:
                            raise RuntimeError("TachyonVM API failed to start")
                        time.sleep(.0001)
                guest = Guest(proc, api, start, root)
                if snapshot is None:
                    guest.boot(image)
                else:
                    guest.restore(snapshot)
                yield guest
            finally:
                # A hung guest must not survive a caller deadline.
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    os.killpg(proc.pid, signal.SIGKILL)
                    proc.wait()
                finally:
                    try:
                        os.killpg(proc.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-e", "--eval", action="append", help="send one line, repeat for the same VM")
    parser.add_argument("-i", "--interactive", action="store_true", help="read more expressions until EOF")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--gzip", action="store_true", help="boot the smaller compressed archive")
    mode.add_argument("--save-ready", type=Path, metavar="NEW_DIR",
                      help="save a clean Node snapshot in a new private directory and exit")
    mode.add_argument("--restore", type=Path, metavar="DIR", help="load a trusted local Node snapshot")
    args = parser.parse_args()
    if args.save_ready:
        if args.eval or args.interactive:
            parser.error("Save the ready guest before running any user commands")
        args.save_ready.mkdir(mode=0o700)
        snapshot = args.save_ready.resolve() / "ready"
        with launch() as guest:
            guest.snapshot(snapshot)
            print(json.dumps({**guest.info, "bytes": snapshot.stat().st_size +
                              snapshot.with_suffix(".state").stat().st_size}))
        return
    snapshot = args.restore.resolve() / "ready" if args.restore else None
    if snapshot and not (snapshot.is_file() and snapshot.with_suffix(".state").is_file()):
        parser.error("Expected both ready and ready.state from --save-ready")
    with launch(GZIP if args.gzip else IMAGE, snapshot) as guest:
        print(json.dumps({**guest.info, **guest.timings, "isolation": guest.inspect()}), flush=True)
        failed = False

        def run(source):
            nonlocal failed
            reply = guest.evaluate(source)
            print(json.dumps(reply, ensure_ascii=True), flush=True)
            failed |= "error" in reply

        for source in args.eval or ([] if args.interactive else ["6 * 7"]):
            run(source)
        if args.interactive:
            while True:
                try:
                    source = input("js> " if sys.stdin.isatty() else "")
                except EOFError:
                    break
                if source.strip():
                    run(source)
        if failed:
            raise SystemExit(1)


if __name__ == "__main__":
    main()
