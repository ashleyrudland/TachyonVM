"""Run one TachyonVM API worker. The native benchmark never imports this module."""
import contextlib
import hashlib
import os
from pathlib import Path
import platform
import select
import subprocess
import sys
import tempfile
import time

from api_devices import encode

ROOT = Path(__file__).resolve().parents[1]
LINUX = sys.platform.startswith("linux")
NAME = "tachyonvm-api-worker"
BINARY = ROOT / ("build/linux" if LINUX else "build") / NAME
if LINUX and not BINARY.is_file():
    packaged = ROOT / "bin" / (NAME + "-" + platform.machine())
    if packaged.is_file():
        BINARY = packaged


def fingerprint(path):
    """Match a state file to a native image without scanning the guest RAM."""
    with path.open("rb") as image:
        size = os.fstat(image.fileno()).st_size
        if not size:
            raise ValueError("Empty memory file")
        return [size, hashlib.sha256(image.read(65536)).hexdigest()]


class Worker:
    def __init__(self, boot, stop, memory=None, paused=False, output=None, log=None, ram_mib=512, devices=""):
        if not BINARY.is_file():
            raise ValueError("Missing TachyonVM API worker. Run 'make api' first.")
        self.process = None
        self.stop = stop
        self.scratch = tempfile.TemporaryDirectory(prefix="tachyon-api-")
        self.link = Path(self.scratch.name) / "target"
        self.image = self.link / (memory.name if memory else "image")
        self.ack = None
        try:
            args = []
            if boot:
                args.extend([Path(boot["kernel_image_path"]).absolute(),
                             Path(boot["initrd_path"]).absolute() if boot.get("initrd_path") else "",
                             boot["boot_args"]])
            # A restore opens the existing image once. Saves always use a new
            # staging directory, even if the client reuses the restore paths.
            with self.directory(memory.parent if memory else None):
                self.ack, reply = os.pipe()
                try:
                    # Full paused saves never need the live snapshot mirror.
                    env = dict(os.environ, TACHYON_ON_DEMAND="1", TACHYON_RAM_MIB=str(ram_mib))
                    # No metadata in argv or the environment. The worker consumes
                    # this private file once before acknowledging startup.
                    with tempfile.TemporaryFile(dir=self.scratch.name) as config:
                        config.write(devices.encode())
                        config.seek(0)
                        env["TACHYON_CONFIG_FD"] = str(config.fileno())
                        self.process = subprocess.Popen(
                            [BINARY, self.image, str(reply), *args], cwd=ROOT,
                            pass_fds=(reply, config.fileno()), env=env, stdin=subprocess.PIPE,
                            stdout=output, stderr=log, bufsize=0)
                finally:
                    os.close(reply)
                self.receive()
                self.command(b"B" if boot else b"H" if paused else b"L")
        except BaseException:
            self.close()
            raise

    @contextlib.contextmanager
    def directory(self, target):
        # The worker uses a fixed path. Redirect its parent inside our private
        # directory so publication stays on the destination file system.
        if target is not None:
            self.link.symlink_to(target.absolute(), target_is_directory=True)
        try:
            yield
        finally:
            if target is not None:
                self.link.unlink(missing_ok=True)

    def receive(self, serial=False):
        deadline = time.monotonic() + 60
        while not select.select([self.ack], [], [], 0.2)[0]:
            if self.stop.is_set():
                raise RuntimeError("Instance is shutting down")
            if time.monotonic() >= deadline:
                raise TimeoutError("TachyonVM worker timed out")
        result = os.read(self.ack, 1)
        if result == b"F" and serial:
            return False  # UART full, retry later without holding the control lock
        if result != b"K":
            raise RuntimeError("TachyonVM worker failed. Check the monitor log.")
        return True

    def command(self, packet):
        try:
            if self.process.stdin.write(packet) != len(packet):
                raise RuntimeError("Short worker command")
            return self.receive(serial=packet.startswith(b"T"))
        except (OSError, RuntimeError):
            self.close()
            raise

    def device(self, *parts):
        request = encode(*parts).encode()
        if len(request) > 65536:
            raise ValueError("Device command exceeds 64 KiB")

        def read_exact(size):
            data = bytearray()
            deadline = time.monotonic() + 30
            while len(data) < size:
                if not select.select([self.ack], [], [], 0.2)[0]:
                    if self.stop.is_set() or time.monotonic() > deadline:
                        raise TimeoutError("Device command timed out")
                    continue
                chunk = os.read(self.ack, size - len(data))
                if not chunk:
                    raise RuntimeError("Device command failed")
                data.extend(chunk)
            return data

        try:
            packet = memoryview(b"D" + len(request).to_bytes(4, "little") + request)
            while packet:
                written = self.process.stdin.write(packet)
                if not written:
                    raise RuntimeError("Failed to send device command")
                packet = packet[written:]
            size = int.from_bytes(read_exact(4), "little")
            if not 0 < size <= 4096:
                raise RuntimeError("Invalid device response")
            reply = read_exact(size).decode()
        except (OSError, RuntimeError):
            self.close()
            raise
        if reply[0] != "+":
            raise ValueError(reply[1:])
        return [int(field) for field in reply[1:].split()]

    def save(self, staging):
        with self.directory(staging):
            self.command(b"S")
        return staging / self.image.name

    def close(self):
        if self.process:
            self.process.stdin.close()  # EOF stops the vCPU, then joins the store
            try:
                self.process.wait(timeout=1)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        if self.ack is not None:
            os.close(self.ack)
            self.ack = None
        self.scratch.cleanup()
