#!/usr/bin/env python3
"""Isolated zero-write diagnostic with a 100 µs serial reporting threshold.

python3 -B linux/gap_probe.py --all-monitors --prior prev/tachyonvm --candidate build/linux/tachyonvm --output build/linux/gaps.json
"""
import argparse
import datetime
import json
import math
import os
from pathlib import Path
import platform
import resource
from statistics import median_high
import subprocess
import sys
import tempfile

if __package__:
    from . import bench, report
else:
    import bench
    import report

ROOT = bench.ROOT
CACHE = ROOT / ".assets/linux/cache"
GUEST = ROOT / ".assets/linux/x86_64"


def make_probe(directory):
    # Do not touch the sources or initramfs used in the three-way run.
    original = CACHE / "busy.c"
    builder = CACHE / "mkcpio.py"
    if (bench.wire.digest(original) != "5b88004a785d405d75997a52a8ea115d94b948ab3076f20750ab2998613b9dda" or
            bench.wire.digest(builder) != "190fea495a4bd5608c8136917b83b48282d7039b7f9e218df819548d64219539"):
        raise ValueError("Run make kvm-assets for the pinned guest and archive builder")
    text = original.read_text()
    if text.count("at - last >= 500000") != 1:
        raise ValueError("Unexpected guest threshold")
    probe = directory / "probe.c"
    probe.write_text(text.replace("at - last >= 500000", "at - last >= 100000"))
    zig = CACHE / "zig-x86_64-linux-0.17.1/zig"
    subprocess.run([zig, "cc", "--target=x86_64-linux-musl", "-static", "-O2", "-s", probe,
                    "-o", "init"], cwd=directory, check=True)
    subprocess.run(["python3", "-I", builder, "busy.cpio", "dev=@dir", "dev/console=@node:5:1",
                    "init=init"], cwd=directory, check=True)
    (directory / "Image").symlink_to(GUEST / "Image")


def verify(sample, mode, cfg):
    gaps = [sample["first_gap_ms"], *sample["gap_ms"], sample["quiet_gap_ms"]]
    report.require(len(sample["gap_ms"]) == cfg.runs and
                   all(math.isfinite(g) and (g == 0 or g >= 0.100) for g in gaps), "Invalid probe gaps")
    times = [sample["first_total_ms"], *sample["total_ms"]]
    report.require(len(times) == cfg.runs + 1 and all(math.isfinite(t) and t > 0 for t in times),
                   "Invalid save timings")
    counts = sample["changed_4k_pages"]
    checks = cfg.checks if mode in (bench.RV, bench.PREPARED) else 0
    report.require(len(counts) == checks and all(0 <= x <= bench.MEMORY // 4096 for x in counts),
                   "Missing memory checks")
    report.require(sample["restore_mode"] in (report.RESTORE if mode == bench.RV else ("file",)),
                   "Unexpected restore mode")
    # The official validator expects >=500 us. Shorter background gaps can't
    # match a 25 or 55 ms control pulse. Keep every original line in the JSON.
    controls = []
    for attempt in sample["clock_probes"]:
        values = attempt["gaps_ms"]
        report.require(all(math.isfinite(x) and x >= 0.100 for x in values), "Invalid clock gap")
        controls.append(dict(attempt, gaps_ms=[x for x in values if x >= 0.500]))
    report.validate_probes(dict(sample, clock_probes=controls))


def stats(samples):
    first = [s["first_gap_ms"] for s in samples]
    repeat = [g for s in samples for g in s["gap_ms"]]
    gaps = first + repeat
    result = dict(worst_observed_ms=max(gaps) if all(gaps) else None, missing=gaps.count(0),
                  cpu_s=sum(s["cpu_s"] for s in samples), verified_restores=len(samples))
    for prefix, values in (("first", first), ("repeat", repeat)):
        result[prefix + "_count"] = len(values)
        result[prefix + "_missing"] = values.count(0)
        for label, aggregate in (("median", median_high), ("p95", report.p95), ("max", max)):
            result[f"{prefix}_{label}_ms"] = aggregate(values) if all(values) else None
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("prior", "candidate", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--dir", type=Path, default=Path("/dev/shm"))
    parser.add_argument("--all-monitors", action="store_true", help="include BloodVM Full, prepared and Firecracker")
    parser.add_argument("--rounds", type=int, help="default 5 with --all-monitors, otherwise 3")
    cfg = parser.parse_args(argv)
    if cfg.rounds is None:
        cfg.rounds = 5 if cfg.all_monitors else 3
    if cfg.rounds < 1:
        parser.error("rounds must be positive")
    if (platform.system(), platform.machine()) != ("Linux", "x86_64"):
        raise SystemExit("Run this auxiliary diagnostic on the x86-64 KVM host")
    cfg.dir = cfg.dir.resolve()
    cfg.runs, cfg.checks = 9, 2
    paths = dict(prior=cfg.prior.resolve(), candidate=cfg.candidate.resolve())
    if cfg.all_monitors:
        paths.update({bench.BV: GUEST / "bloodvm", bench.PREPARED: GUEST / "bloodvm",
                      bench.FC: GUEST / "firecracker"})
    records = {k: [] for k in paths}
    data = dict(started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                diagnostic="Zero writes only. Reporting threshold 100 us. Excluded from official timings.",
                statistics_note="Upper median and nearest-rank p95. With fewer than 20 first samples p95 equals max. "
                                "Zero denotes a missing report. Incomplete distributions have null estimates.",
                cpu_note="Child CPU seconds include guest execution, boot, timed saves, verification, restore and probes.",
                threshold_us=100, rate=0, requested_rounds=cfg.rounds, runs=cfg.runs, checks=cfg.checks,
                binaries_sha256={k: bench.wire.digest(p) for k, p in paths.items()},
                process_credentials=records, rounds=[], orders=[], statistics={})
    data["live_preparation"] = {
        k: "on-demand" if ("TACHYON_ON_DEMAND" in os.environ or data["binaries_sha256"][k] == report.ON_DEMAND_SHA)
        else "background" for k in ("prior", "candidate")}
    with tempfile.TemporaryDirectory() as tmp:
        cfg.assets = Path(tmp)
        make_probe(cfg.assets)
        data["hashes"] = {p: bench.wire.digest(cfg.assets / p) for p in ("Image", "probe.c", "busy.cpio")}
        if cfg.all_monitors:
            # Run the standard host checks against the temporary diagnostic assets.
            for name in ("bloodvm", "firecracker", "restored.cpio"):
                (cfg.assets / name).symlink_to(GUEST / name)
            cfg.tachyon = paths["candidate"]
            data["environment"] = bench.environment(cfg)
        else:
            data["environment"] = dict(credentials=bench.credentials(), arch=platform.machine(), kernel=platform.release())
        for i in range(cfg.rounds):
            row = {}
            order = bench.rotated(list(paths), i)
            data["orders"].append(order)
            for key in order:
                print(f"Round {i + 1}/{cfg.rounds}, 100 us probe, {key}", file=sys.stderr, flush=True)
                mode = bench.RV if key in ("prior", "candidate") else key
                cfg.tachyon = paths[key]
                cfg.process_credentials = {bench.BV if mode == bench.PREPARED else mode: records[key]}
                with tempfile.TemporaryDirectory(dir=cfg.dir) as folder:
                    before = resource.getrusage(resource.RUSAGE_CHILDREN)
                    sample = bench.live(cfg, mode, Path(folder) / "memory", 0)
                    after = resource.getrusage(resource.RUSAGE_CHILDREN)
                    sample["cpu_user_s"] = after.ru_utime - before.ru_utime
                    sample["cpu_system_s"] = after.ru_stime - before.ru_stime
                    sample["cpu_s"] = sample["cpu_user_s"] + sample["cpu_system_s"]
                    verify(sample, mode, cfg)
                    row[key] = sample
            data["rounds"].append(row)
            report.require({k: bench.wire.digest(p) for k, p in paths.items()} == data["binaries_sha256"],
                           "Monitor binary changed")
            report.require(all(bench.wire.digest(cfg.assets / p) == h for p, h in data["hashes"].items()),
                           "Diagnostic guest changed")
    for key in paths:
        creds = data["environment"]["credentials"]
        report.require(sum(r["instances"] for r in records[key]) == cfg.rounds * 2 and
                       all(r["credentials"][k] == creds[k] for r in records[key] for k in ("euid", "cap_eff")),
                       f"Incomplete or inconsistent credentials for {key}")
        data["statistics"][key] = stats([r[key] for r in data["rounds"]])
    cfg.output.parent.mkdir(exist_ok=True, parents=True)
    cfg.output.write_text(json.dumps(data, indent=2, allow_nan=False) + "\n")


if __name__ == "__main__":
    main()
