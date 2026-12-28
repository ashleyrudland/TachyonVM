#!/usr/bin/env python3
"""Paired HTTP lifecycle timings. Point --baseline at a built previous checkout."""
import argparse
import contextlib
import json
import math
from pathlib import Path
import resource
import socket
import statistics
import subprocess
import sys
import tempfile
import time

from api_guest import API, ASSETS, ROOT, bench, wire

clock = time.monotonic_ns


def cpu_ms():
    # Include client overhead and reaped monitor processes in both arms.
    total = 0
    for who in (resource.RUSAGE_SELF, resource.RUSAGE_CHILDREN):
        usage = resource.getrusage(who)
        total += usage.ru_utime + usage.ru_stime
    return total * 1000


@contextlib.contextmanager
def launch(root, sock):
    binary = root / API.relative_to(ROOT)
    command = [binary] if binary.is_file() else [sys.executable, "-B", root / "scripts/firecracker.py"]
    with subprocess.Popen([*command, "--api-sock", sock, "--id", "demo"], cwd=root,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as proc, \
            socket.socket(socket.AF_UNIX) as client:
        try:
            deadline = time.monotonic() + 20
            while True:
                try:
                    client.connect(str(sock))
                    break
                except (FileNotFoundError, ConnectionRefusedError):
                    if proc.poll() is not None or time.monotonic() >= deadline:
                        raise RuntimeError("Server failed to start")
                    time.sleep(.0005)
            yield bench.Monitor(proc, client)
        finally:
            proc.terminate()
            proc.wait(timeout=10)


def elapsed(start):
    return (clock() - start) / 1e6


def sample(root):
    record = {}
    with tempfile.TemporaryDirectory(prefix="tvm-bench-", dir="/tmp") as tmp:
        work = Path(tmp)
        image = work / "memory"
        cpu = cpu_ms()
        started = clock()
        with launch(root, work / "boot.sock") as vm:
            record["API ready"] = elapsed(started)
            vm.call(wire.request("/machine-config", vcpu_count=1, mem_size_mib=512))
            vm.call(wire.request("/boot-source", kernel_image_path=str(ASSETS / "Image"),
                                 initrd_path=str(ASSETS / "restored.cpio"), boot_args=wire.ARGS))
            vm.call(wire.request("/actions", action_type="InstanceStart"))
            vm.serial()
            record["Start to guest ready"] = elapsed(started)
            save = bench.save_packet(image)
            t = clock()
            vm.call(wire.PAUSE)
            record["Pause acknowledgement"] = elapsed(t)
            t = clock()
            vm.call(save)
            record["Full snapshot"] = elapsed(t)
            t = clock()
            vm.call(wire.RESUME)
            record["Resume acknowledgement"] = elapsed(t)
        with launch(root, work / "restore.sock") as vm:
            load = bench.load_packet(image)
            t = clock()
            vm.call(load)
            record["Load acknowledgement"] = elapsed(t)
            for op, task in ((b"p", "First guest reply"), (b"s", "Scattered access"),
                             (b"w", "16 MiB write"), (b"f", "256 MiB write")):
                vm.proc.stdin.write(op)
                if vm.serial().count(b"\x01") != 1:
                    raise RuntimeError("Missing or repeated guest acknowledgement")
                record[task] = elapsed(t)
        record["CPU time"] = cpu_ms() - cpu
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--pairs", type=int, default=31)
    parser.add_argument("--samples", type=Path)
    args = parser.parse_args()
    if args.pairs < 2:
        parser.error("Run at least two pairs")
    roots = (args.baseline.resolve(), ROOT)
    if roots[0] == roots[1]:
        parser.error("Select a distinct baseline checkout")
    results = [[], []]
    for i in range(args.pairs + 1):
        for arm in ((0, 1) if i % 2 == 0 else (1, 0)):
            row = sample(roots[arm])
            if i:
                results[arm].append(row)
    if args.samples:
        args.samples.write_text(json.dumps(dict(previous=results[0], current=results[1]), indent=2) + "\n")
    print("| Time in ms | Prior median | Current median | Prior p95 | Current p95 |")
    print("|---|---:|---:|---:|---:|")
    for key in results[0][0]:
        a, b = (sorted(x[key] for x in arm) for arm in results)
        i = math.ceil(.95 * len(a)) - 1
        print(f"| {key} | {statistics.median(a):.3f} | {statistics.median(b):.3f} | {a[i]:.3f} | {b[i]:.3f} |")


if __name__ == "__main__":
    main()
