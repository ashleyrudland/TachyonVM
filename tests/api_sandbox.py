#!/usr/bin/env python3
"""Exercise Linux Landlock on real HTTP file requests and a two-vCPU boot."""
import http.client
import json
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time

from api_guest import API, ASSETS, Guest, wire


def main():
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="tvm-ll-") as tmp:
        root = Path(tmp)
        inside = root / "vm"
        inside.mkdir(mode=0o700)
        sock = inside / "api"
        outside = root / "outside"
        outside.write_bytes(b"private")
        (inside / "escape").symlink_to(root, target_is_directory=True)
        for name in ("Image", "restored.cpio"):
            shutil.copyfile(ASSETS / name, inside / name)
        with subprocess.Popen([API, "--api-sock", sock, "--sandbox-dir", inside, "--id", "demo"],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as proc, \
                socket.socket(socket.AF_UNIX) as client:
            try:
                deadline = time.monotonic() + 10
                while not sock.exists():
                    if proc.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError("Landlock enforcement unavailable or failed to start")
                    time.sleep(.01)
                client.settimeout(90)
                client.connect(str(sock))
                vm = Guest(proc, client)

                def reject(packet):
                    client.sendall(packet)
                    with http.client.HTTPResponse(client) as response:
                        response.begin()
                        body = json.loads(response.read())
                        if response.status != 400 or not body.get("fault_message"):
                            raise RuntimeError(f"Unexpected sandbox response {response.status} {body}")

                reject(wire.request("/boot-source", kernel_image_path=str(outside)))
                reject(wire.request("/logger", log_path=str(root / "forbidden")))
                reject(wire.request("/metrics", metrics_path=str(inside / "escape" / "forbidden")))
                vm.call(wire.request("/logger", log_path=str(inside / "events")))
                vm.call(wire.request("/machine-config", vcpu_count=2, mem_size_mib=512))
                vm.call(wire.request("/boot-source", kernel_image_path=str(inside / "Image"),
                                     initrd_path=str(inside / "restored.cpio"), boot_args=wire.ARGS))
                vm.call(wire.request("/actions", action_type="InstanceStart"))
                if b"\x01" not in vm.serial():
                    raise RuntimeError("Sandbox guest did not boot")
                vm.ping()
                vm.snapshot(inside / "checkpoint")
                if outside.read_bytes() != b"private" or (root / "forbidden").exists():
                    raise RuntimeError("Unexpected access outside sandbox")
                print("PASS Landlock denied outside reads, writes and symlink traversal")
                print("PASS sandboxed 2-vCPU kernel boot, ping, full snapshot and resume")
            finally:
                proc.terminate()
                proc.wait(timeout=10)


if __name__ == "__main__":
    main()
