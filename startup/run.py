#!/usr/bin/env python3
"""Run paired ARM64 InstanceStart and launch trials on macOS HVF."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import struct
import subprocess
import tempfile

BUILD = Path("build/startup")
REV = "da15244a9f85af3a433de4ce1bbb3e2601c53dc9"
MONITORS = {"TachyonVM": BUILD / "monitor", "BloodVM": Path(".assets/bloodvm-" + REV[:12])}
DELAYS = {"instance_start": 50_000, "launch_to_guest": 0}


def kernel(path):
    # ARM64 variant of upstream tests/tiny_kernel.py (MIT). Jump over the
    # 64-byte Linux Image header, store byte 1 at 0x40002000, then spin.
    header = struct.pack("<2I6Q4sI", 0x14000010, 0, 0, 4096, 0xA, 0, 0, 0, b"ARM\x64", 0)
    code = struct.pack("<5I", 0xD2A80001, 0x91400821, 0x52800020, 0x39000020, 0x14000000)
    with path.open("wb") as guest:
        guest.write((header + code).ljust(4096, b"\0"))
        guest.write(os.urandom((36 << 20) - 4096))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def stats(samples):
    # Same upper median and percentile indices as upstream's instance.c.
    ordered = sorted(samples)
    n = len(ordered)
    return dict(min_us=ordered[0], median_us=ordered[n // 2], p95_us=ordered[n * 95 // 100],
                samples_us=samples)


def trial(monitor, path, delay):
    with tempfile.TemporaryDirectory(dir="/tmp") as directory:
        cmd = [BUILD / "controller", monitor, path, directory + "/api", str(delay)]
        result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if result.returncode != 0:
            raise RuntimeError(f"{monitor} failed: {result.stderr}")
        return float(result.stdout)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runs", type=int, default=40, help="paired trials for each metric")
    parser.add_argument("--output", type=Path, default=Path("build/startup.json"))
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    image = (BUILD / "large").resolve()
    kernel(image)
    output = dict(host=subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"],
                                               text=True).strip(),
                  macos=platform.mac_ver()[0], backend="Hypervisor.framework", mib=128, vcpus=1,
                  bloodvm_revision=REV, image_bytes=image.stat().st_size, image_sha256=digest(image),
                  binaries_sha256={name: digest(p) for name, p in MONITORS.items()},
                  controller_sha256=digest(BUILD / "controller"), runs=args.runs,
                  order="TachyonVM first on even pairs (zero-based), BloodVM first on odd pairs")
    names = list(MONITORS)
    for metric, delay in DELAYS.items():
        samples = {name: [] for name in names}
        for i in range(args.runs):
            for name in names[::1 if i % 2 == 0 else -1]:
                samples[name].append(trial(MONITORS[name], image, delay))
        output[metric] = {"delay_us": delay, **{name: stats(samples[name]) for name in names}}
        medians = [output[metric][name]["median_us"] for name in names]
        print(f"{metric} median in us: {names[0]} {medians[0]:.1f}, {names[1]} {medians[1]:.1f}")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(output, indent=2) + "\n")


if __name__ == "__main__":
    main()
