#!/usr/bin/env python3
"""Alternate two TachyonVM releases to check restore or zero-write snapshot timings."""
import argparse
import datetime
import json
from pathlib import Path
import platform
import tempfile
from statistics import median_high
import bench


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("prior", "candidate", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--dir", type=Path, default=Path("/dev/shm"))
    parser.add_argument("--zero-writes", action="store_true",
                        help="alternate nine fresh guests per build at zero writes instead of restoring idle images")
    cfg = parser.parse_args()
    cfg.runs, cfg.process_credentials = 11, {}
    cfg.assets = bench.ROOT / ".assets/linux" / platform.machine()
    binaries = {"prior": cfg.prior.resolve(), "candidate": cfg.candidate.resolve()}
    cfg.tachyon = binaries["candidate"]
    data = dict(started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                environment=bench.environment(cfg), runs=cfg.runs, rounds=[],
                binaries_sha256={k: bench.wire.digest(p) for k, p in binaries.items()},
                process_credentials=cfg.process_credentials, medians_ms={})
    if cfg.zero_writes:
        cfg.runs, cfg.checks = 9, 2
        data.update(rate=0, runs=cfg.runs, checks=cfg.checks)
        for r in range(9):
            order = bench.rotated(list(binaries), r)
            samples = {}
            for name in order:
                cfg.tachyon = binaries[name]
                with tempfile.TemporaryDirectory(dir=cfg.dir) as d:
                    samples[name] = bench.live(cfg, bench.RV, Path(d) / "memory", 0)
            data["rounds"].append(dict(order=order, live=samples))
        for name in binaries:
            live = [r["live"][name] for r in data["rounds"]]
            data["medians_ms"][name] = dict(first=median_high([s["first_total_ms"] for s in live]),
                                            repeat=median_high([v for s in live for v in s["total_ms"]]))
    else:
        compare_restores(cfg, data, binaries)
    cfg.output.parent.mkdir(parents=True, exist_ok=True)
    cfg.output.write_text(json.dumps(data, indent=2, allow_nan=False) + "\n")


def compare_restores(cfg, data, binaries):
    for r in range(5):
        order = bench.rotated(list(binaries), r)
        with tempfile.TemporaryDirectory(dir=cfg.dir) as d:
            snapshots = {}
            for name in order:
                cfg.tachyon = binaries[name]
                snapshots[name] = bench.snapshot(cfg, bench.RV, Path(d) / name)
            for i in range(cfg.runs):
                for name in bench.rotated(order, i):
                    cfg.tachyon = binaries[name]
                    s = snapshots[name]
                    mode = bench.restore(cfg, bench.RV, Path(d) / name, s["restore_us"])
                    s.setdefault("restore_modes", []).append(mode)
            data["rounds"].append(dict(order=order, snapshots=snapshots))
    for name in binaries:
        parts = [r["snapshots"][name] for r in data["rounds"]]
        medians = {key: median_high([v for s in parts for v in s[key]])
                   for key in ("snapshot_ms", "overwrite_ms")}
        for k in ("answer", "launch_answer", "p", "launch_p", "s", "w", "f"):
            medians[k] = median_high([v for s in parts for v in s["restore_us"][k]]) / 1000
        data["medians_ms"][name] = medians


if __name__ == "__main__":
    main()
