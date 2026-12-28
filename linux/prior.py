#!/usr/bin/env python3
"""Run only the prior TachyonVM executable using the Linux benchmark workloads.

Run from the repository root. The schema-2 JSON contains one monitor per round.
It can be compared with the TachyonVM slices of a full linux/bench.py report.
"""
import argparse
import datetime
import fcntl
import json
import os
from pathlib import Path
import platform
import shutil
import sys
import tempfile

if __package__:
    from . import bench, report
else:
    import bench
    import report

ROOT = bench.ROOT
MIRROR_SHA = "b4f7100ecb626a7e0c4626cad7fbbd779372fe190b36b0a0ae996ea69384170b"
RV = bench.RV


def preparation(sha):
    if sha == report.ON_DEMAND_SHA:
        return "on-demand"
    if sha == MIRROR_SHA:
        return "on-demand" if "TACHYON_ON_DEMAND" in os.environ else "background"
    raise SystemExit(f"Wrong prior TachyonVM SHA-256: {sha}")


def environment(cfg):
    # Collect the same host fields as bench.environment without requiring or
    # launching either upstream monitor, even for a --version query.
    if (platform.system(), platform.machine()) != ("Linux", "x86_64"):
        raise SystemExit("The prior executable needs an x86-64 Linux KVM host.")
    with open("/dev/kvm", "r+b", buffering=0) as kvm:
        if fcntl.ioctl(kvm.fileno(), 0xAE00) != 12:
            raise SystemExit("Unexpected KVM API version")
    if not cfg.tachyon.is_file() or not os.access(cfg.tachyon, os.X_OK):
        raise SystemExit(f"Missing prior executable: {cfg.tachyon}")
    sha = bench.wire.digest(cfg.tachyon)
    preparation(sha)  # Reject any unrecognized executable before starting a guest.
    if shutil.disk_usage(cfg.dir).free < 2 << 30:
        raise SystemExit(f"Need at least 2 GiB free in {cfg.dir}")
    affinity = sorted(os.sched_getaffinity(0))
    thp = Path("/sys/kernel/mm/transparent_hugepage/enabled")
    cpu = next((line.partition(":")[2].strip() for line in Path("/proc/cpuinfo").read_text().splitlines()
                if line.partition(":")[0].strip() == "model name"), platform.machine())
    return dict(backend="KVM", cpu=cpu, arch=platform.machine(), kernel=platform.release(),
                credentials=bench.credentials(), userfaultfd=bench.userfaultfd(),
                host_page_bytes=os.sysconf("SC_PAGE_SIZE"), host_logical_cpus=len(affinity),
                cpu_affinity=affinity, host_mem_kib=int(Path("/proc/meminfo").read_text().split()[1]),
                filesystem=bench.filesystem(cfg.dir), thp=thp.read_text().strip() if thp.exists() else "unknown",
                vcpus=1, mib=512, boot_args=bench.wire.ARGS, versions={},
                binaries_sha256={"tachyonvm": sha},
                assets_sha256={p: bench.wire.digest(cfg.assets / p)
                               for p in ("Image", "busy.cpio", "restored.cpio")})


def one_round(cfg, number):
    before = bench.conditions(cfg.dir)
    print(f"Round {number}, prior TachyonVM idle snapshot and restore", file=sys.stderr, flush=True)
    with tempfile.TemporaryDirectory(dir=cfg.dir, prefix="rv-idle-") as tmp:
        path = Path(tmp) / RV
        idle = bench.snapshot(cfg, RV, path)
        idle["restore_modes"] = [bench.restore(cfg, RV, path, idle["restore_us"])
                                 for _ in range(cfg.runs)]
    busy = {}
    for rate in bench.RATES:
        print(f"Round {number}, prior TachyonVM live rate {rate}", file=sys.stderr, flush=True)
        with tempfile.TemporaryDirectory(dir=cfg.dir, prefix="rv-live-") as tmp:
            busy[str(rate)] = {RV: bench.live(cfg, RV, Path(tmp) / "memory", rate)}
    return dict(snapshots={RV: idle}, live=busy, host_before=before, host_after=bench.conditions(cfg.dir))


def validate(data):
    # Scope the existing validator to a single monitor, retaining all per-trial,
    # credential, launch timing, full-memory verification and clock checks.
    names, modes = report.NAMES, report.MODES
    try:
        report.NAMES = report.MODES = (RV,)
        report.validate(data, data["environment"])
    finally:
        report.NAMES, report.MODES = names, modes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tachyon", type=Path, required=True)
    parser.add_argument("--assets", type=Path, default=ROOT / ".assets/linux/x86_64")
    parser.add_argument("--dir", type=Path, default=Path("/dev/shm"))
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--runs", type=int, default=9)
    parser.add_argument("--checks", type=int, default=2)
    cfg = parser.parse_args()
    if min(cfg.rounds, cfg.runs, cfg.checks) < 1:
        parser.error("rounds, runs and checks must be positive")
    cfg.tachyon, cfg.assets, cfg.dir = (p.resolve() for p in (cfg.tachyon, cfg.assets, cfg.dir))
    cfg.process_credentials = {}
    env = environment(cfg)
    sha = env["binaries_sha256"]["tachyonvm"]
    data = dict(schema=2, scope="prior-tachyonvm-only", executable=cfg.tachyon.name,
                started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                environment=env, live_preparation=preparation(sha), runs=cfg.runs, checks=cfg.checks, rounds=[],
                requested_rounds=cfg.rounds, process_credentials=cfg.process_credentials,
                gap_note="0 means no guest gap of at least 500 us was received. Serial output can be lost.")
    cfg.output.parent.mkdir(parents=True, exist_ok=True)
    for number in range(1, cfg.rounds + 1):
        data["rounds"].append(one_round(cfg, number))
        validate(data)
        if bench.wire.digest(cfg.tachyon) != sha:
            raise RuntimeError("Prior executable changed during the benchmark")
        with tempfile.NamedTemporaryFile("w", dir=cfg.output.parent, delete=False) as out:
            json.dump(data, out, indent=2, allow_nan=False)
            out.write("\n")
        os.replace(out.name, cfg.output)
        print(f"Validated and saved {number}/{cfg.rounds} rounds to {cfg.output}", file=sys.stderr, flush=True)


if __name__ == "__main__":
    main()
