#!/usr/bin/env python3
"""Measure load latency in balanced rotations through the first real guest reply."""
import argparse
import datetime
import json
from pathlib import Path
import platform
import statistics
import tempfile

import bench
import report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prior", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, default=bench.ROOT / "build/linux/tachyonvm")
    parser.add_argument("--dir", type=Path, default=Path("/dev/shm"))
    parser.add_argument("--output", type=Path, required=True)
    cfg = parser.parse_args()
    cfg.assets = bench.ROOT / ".assets/linux" / platform.machine()
    cfg.runs = 1  # One new image and overwrite per monitor per round.
    cfg.tachyon = cfg.candidate.resolve()
    cfg.process_credentials = {}
    names = [bench.RV, bench.BV, "prior", bench.FC]
    data = dict(started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                environment=bench.environment(cfg), prior_sha256=bench.wire.digest(cfg.prior),
                process_credentials=cfg.process_credentials, rounds=[], timings_ms={})

    def select_monitor(name):
        cfg.tachyon = (cfg.prior if name == "prior" else cfg.candidate).resolve()
        return bench.RV if name == "prior" else name

    for r in range(4):
        order = bench.rotated(names, r)
        with tempfile.TemporaryDirectory(dir=cfg.dir) as d:
            images = {name: bench.snapshot(cfg, select_monitor(name), Path(d) / name) for name in order}
            for i in range(30):
                for name in bench.rotated(order, i):
                    sample = images[name]
                    mode = bench.restore(cfg, select_monitor(name), Path(d) / name,
                                         sample["restore_us"], ping_only=True)
                    sample.setdefault("restore_modes", []).append(mode or "file")
            data["rounds"].append(dict(starting_order=order, snapshots=images))
    for name in names:
        metrics = {}
        for key in ("answer", "launch_answer", "p", "launch_p"):
            samples = [v / 1000 for r in data["rounds"]
                       for v in r["snapshots"][name]["restore_us"][key]]
            if len(samples) != 120 or min(samples) <= 0:
                raise RuntimeError("missing restore timing")
            metrics[key] = dict(median=statistics.median_high(samples), p95=report.p95(samples))
        data["timings_ms"][name] = metrics
    cfg.output.parent.mkdir(parents=True, exist_ok=True)
    cfg.output.write_text(json.dumps(data, indent=2, allow_nan=False) + "\n")


if __name__ == "__main__":
    main()
