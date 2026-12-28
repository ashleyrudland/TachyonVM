#!/usr/bin/env python3
"""Alternate native HVF boots using BloodVM's unchanged Linux disk tests."""
import argparse
import json
import os
from pathlib import Path
import platform
import re
from statistics import median
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import baseline as blood

MIB = 1 << 20
IMAGE = blood.ASSETS / "Image"
INITRD = blood.ASSETS / "io.cpio"
TACHYON = ROOT / "build/rv-io"
TESTS = {
    "disk-read-4k": "us",
    "disk-read-4k-q32": "iops",  # Upstream's filters match name prefixes.
    "disk-read-1m-scattered": "us",
}


def prepare(tmp):
    disk = tmp / "disk"
    with disk.open("wb") as f:
        for _ in range(128):
            f.write(os.urandom(MIB))
        f.flush()
        os.fsync(f.fileno())
    with disk.open("rb") as f:
        f.seek(8 * MIB + 4096)
        first = zlib.adler32(f.read(4096))
        f.seek(2 * MIB)
        probe = f"{zlib.adler32(f.read(MIB), first):08x}"
    config = tmp / "vm.json"
    config.write_text(json.dumps({
        "boot-source": {"kernel_image_path": str(IMAGE), "initrd_path": str(INITRD),
                        "boot_args": blood.ARGS},
        "machine-config": {"vcpu_count": 1, "mem_size_mib": 512},
        "drives": [{"drive_id": "data", "is_root_device": False,
                    "is_read_only": False, "path_on_host": str(disk)}],
    }))
    commands = {"BloodVM": [blood.VMM, "--no-api", "--config-file", config],
                "TachyonVM": [TACHYON, disk]}
    return disk, probe, commands


def boot(argv, probe):
    run = subprocess.run(argv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, cwd=ROOT,
                         stderr=subprocess.STDOUT, timeout=30)
    text = run.stdout.decode(errors="replace").replace("\r", "")
    if run.returncode or f"probe {probe}" not in text.splitlines() or "guest complete" not in text.splitlines():
        raise RuntimeError(f"{argv[0]} failed guest verification (code {run.returncode}):\n{text[-2048:]}")
    sample = {}
    for name, unit in TESTS.items():
        pattern = rf"^io {re.escape(name)} {unit} ([0-9.]+)" + (r" ([0-9.]+)" if unit == "us" else "") + "$"
        rows = list(re.finditer(pattern, text, re.M))
        if len(rows) != 1:
            raise RuntimeError(f"Expected one sample for {name}:\n{text[-2048:]}")
        values = list(map(float, rows[0].groups()))
        if not all(v > 0 for v in values) or values != sorted(values):
            raise RuntimeError(f"Invalid {name} sample {values}")
        if unit == "us":
            sample[name] = dict(median_us=values[0], p95_us=values[1])
        else:
            sample[name] = dict(iops=values[0])
    return sample


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--output", type=Path)
    opts = parser.parse_args()
    if opts.rounds <= 0:
        parser.error("rounds must be positive")
    blood.build()
    samples = []
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="tachyon-io-") as tmp:
        disk, probe, commands = prepare(Path(tmp))
        initial = blood.digest(disk)
        for i in range(opts.rounds):
            order = list(commands)
            if i % 2:
                order.reverse()
            for name in order:
                print(f"Boot {i + 1}/{opts.rounds}  {name}", file=sys.stderr)
                # Read the entire file before every run, then drop this process's buffer.
                with disk.open("rb") as f:
                    while f.read(MIB):
                        pass
                metrics = boot(commands[name], probe)
                samples.append(dict(round=i + 1, monitor=name, metrics=metrics))
        if initial != blood.digest(disk):
            raise RuntimeError("The guest modified the backing file")
    summary = {}
    for name in commands:
        boots = [s["metrics"] for s in samples if s["monitor"] == name]
        if len(boots) != opts.rounds:
            raise RuntimeError(f"Missing {name} boot")
        summary[name] = {
            test: {key: median(b[test][key] for b in boots) for key in boots[0][test]}
            for test in TESTS
        }
        print(name, summary[name], file=sys.stderr)
    report = dict(cpu=subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip(),
                  macos=platform.mac_ver()[0], backend="Hypervisor.framework", vcpus=1, ram_mib=512,
                  disk_mib=128, host_cache="warm", guest_io="O_DIRECT", warmup_ms=50, timed_ms=500,
                  rounds=opts.rounds, bloodvm_revision=blood.REV, probe_adler32=probe, disk_sha256=initial,
                  assets_sha256={p.name: blood.digest(p) for p in (IMAGE, INITRD, blood.ASSETS / "io.c")},
                  binaries_sha256={name: blood.digest(argv[0]) for name, argv in commands.items()},
                  medians_across_boots=summary, samples=samples)
    output = json.dumps(report, indent=2) + "\n"
    if opts.output:
        opts.output.parent.mkdir(parents=True, exist_ok=True)
        opts.output.write_text(output)
    else:
        sys.stdout.write(output)


if __name__ == "__main__":
    main()
