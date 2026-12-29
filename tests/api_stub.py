#!/usr/bin/env python3
"""Test a real TachyonVM HTTP server with only its sibling worker substituted."""
import contextlib
import http.client
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
API = ROOT / ("build/linux" if sys.platform == "linux" else "build") / "tachyonvm-api"


def worker():
    root = Path(__file__).parent
    image, reply = Path(sys.argv[1]), int(sys.argv[2])
    state = int(os.environ["TACHYON_DEVICE_STATE_FD"])
    with os.fdopen(int(os.environ["TACHYON_CONFIG_FD"])) as fp:
        board = [line.rstrip("\n").split("\x1f") for line in fp]
    os.write(reply, b"K")
    stream = sys.stdin.buffer
    batches = 0
    while True:
        op = stream.read(1)
        if not op or op == b"Q":
            return
        options = json.loads((root / "options").read_text())
        if op in (b"B", b"H", b"L"):
            launch = dict(args=sys.argv[5] if op == b"B" else "", board=board,
                          cpus=int(os.environ["TACHYON_VCPUS"]), ram_mib=int(os.environ["TACHYON_RAM_MIB"]),
                          op=op.decode(), image=str(image),
                          restored="" if op == b"B" else image.read_bytes().hex(),
                          state=os.read(state, os.fstat(state).st_size).hex())
            (root / "launch").write_text(json.dumps(launch))
            if options["fail_start"]:
                return
        elif op == b"S":
            image.write_bytes(bytes.fromhex(options["payload"]))
            blob = options["device_state"]
            data = bytes.fromhex(blob) if blob is not None else (b"device A" if board else b"")
            os.ftruncate(state, 0)
            os.lseek(state, 0, os.SEEK_SET)
            os.write(state, data)
            if options["unlink_staging"]:
                # Simulate a failed rename after the new RAM was published.
                directory = Path(options["unlink_staging"])
                staged, = directory.glob(".tachyon-*/state")
                staged.unlink()
        elif op == b"D":
            size = int.from_bytes(stream.read(4), "little")
            fields = stream.read(size).decode().split("\x1f")
            with (root / "commands").open("a") as out:
                print(json.dumps(fields), file=out)
            data = options["response"].encode()
            os.write(reply, len(data).to_bytes(4, "little") + data)
            continue
        elif op in (b"T", b"A", b"W"):
            width = 2 if op == b"W" else 1
            size = 1 if op == b"T" else int.from_bytes(stream.read(width), "little")
            if op == b"W":
                if sys.platform != "linux" or not 256 <= size <= 4096:
                    raise ValueError("Invalid wide UART batch size")
            elif not 1 <= size <= (16 if sys.platform == "darwin" else 255):
                raise ValueError("Invalid UART batch size")
            data = stream.read(size)
            if len(data) != size:
                raise ValueError("Truncated UART batch")
            if op != b"T" and options["serial_backpressure"]:
                # First a full FIFO. Leave four bytes after a wide retry
                # so the suffix goes through a short batch and a single byte.
                batches += 1
                accepted = size - 4 if op == b"W" else 3
                data = data[:0 if batches == 1 else accepted]
            with (root / "batches").open("a") as out:
                print(op.decode(), size, len(data), file=out)
            with (root / "serial").open("ab") as out:
                out.write(data)
            if op != b"T":
                os.write(reply, len(data).to_bytes(width, "little"))
                continue
        elif op not in (b"P", b"U"):
            raise ValueError(f"Unexpected worker command {op!r}")
        os.write(reply, b"K")


class Client:
    payload = b"snapshot A"
    device_state = None
    unlink_staging = None
    fail_start = False
    serial_backpressure = False
    response = "+"

    def __init__(self, root, sock, stdin):
        self.root = root
        self.sock = sock
        self.stdin = stdin

    @property
    def launch(self):
        path = self.root / "launch"
        if not path.exists():
            return None
        record = json.loads(path.read_text())
        for field in ("state", "restored"):
            record[field] = bytes.fromhex(record[field])
        return record

    @property
    def commands(self):
        return [json.loads(line) for line in (self.root / "commands").read_text().splitlines()]

    def reply(self, *numbers):
        self.response = "+" + " ".join(map(str, numbers))

    @contextlib.contextmanager
    def device_failure(self):
        before, self.response = self.response, "-device rejected request"
        try:
            yield
        finally:
            self.response = before

    def request(self, method, route, body=None, status=None):
        options = dict(payload=self.payload.hex(), fail_start=self.fail_start, response=self.response,
                       device_state=None if self.device_state is None else self.device_state.hex(),
                       unlink_staging=str(self.unlink_staging) if self.unlink_staging else None,
                       serial_backpressure=self.serial_backpressure)
        (self.root / "options").write_text(json.dumps(options))
        payload = b"" if body is None else json.dumps(body).encode()
        headers = (f"{method} {route} HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\n"
                   f"Content-Length: {len(payload)}\r\n\r\n")
        self.sock.sendall(headers.encode() + payload)
        with http.client.HTTPResponse(self.sock) as response:
            response.begin()
            data = response.read()
            expected = status or (200 if method == "GET" else 204)
            if response.status != expected:
                raise AssertionError(f"{method} {route}: expected {expected}, got {response.status} {data[:500]!r}")
            result = json.loads(data) if data else None
            if expected >= 400 and not result["fault_message"].strip():
                raise AssertionError("Missing fault message")
            return result


@contextlib.contextmanager
def server(path):
    with tempfile.TemporaryDirectory(prefix="api-stub-", dir="/tmp") as tmp:
        root = Path(tmp)
        executable = root / API.name
        executable.symlink_to(API)
        stub = root / "tachyonvm-api-worker"
        stub.write_bytes(Path(__file__).read_bytes())
        stub.chmod(0o700)
        (root / "commands").touch()
        with subprocess.Popen([executable, "--api-sock", path, "--id", "demo"], cwd=ROOT,
                              env=dict(os.environ, TACHYON_NO_STANDBY="1"),
                              stdin=subprocess.PIPE) as proc, socket.socket(socket.AF_UNIX) as sock:
            try:
                sock.settimeout(10)
                deadline = time.monotonic() + 5
                while True:
                    try:
                        sock.connect(str(path))
                        break
                    except (FileNotFoundError, ConnectionRefusedError):
                        if proc.poll() is not None or time.monotonic() >= deadline:
                            raise RuntimeError("Native API did not start")
                        time.sleep(0.01)
                yield Client(root, sock, proc.stdin)
            finally:
                sock.close()
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                    raise


if __name__ == "__main__":
    worker()
