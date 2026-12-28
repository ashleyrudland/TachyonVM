#!/usr/bin/env python3
"""Measure complete maximum-write saves with no pre-request mirror."""
import argparse
import datetime
import json
import os
from pathlib import Path
import platform
import sys
import tempfile
from statistics import median_high
import bench

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--tachyon", type=Path, default=bench.ROOT / "build/linux/tachyonvm")
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--dir", type=Path, default=Path("/dev/shm"))
    cfg = p.parse_args()
    cfg.tachyon = cfg.tachyon.resolve()
    cfg.assets = bench.ROOT / ".assets/linux" / platform.machine()
    cfg.runs, cfg.checks, cfg.process_credentials = 9, 2, {}
    os.environ["TACHYON_ON_DEMAND"] = "1"
    samples = []
    result = dict(started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                  live_preparation="on-demand", environment=bench.environment(cfg),
                  runs=cfg.runs, checks=cfg.checks, rate=-1, samples=samples,
                  process_credentials=cfg.process_credentials,
                  note="Zero indicates no reported gap of at least 0.5 ms.")
    for i in range(3):
        print("On-demand round", i + 1, file=sys.stderr)
        with tempfile.TemporaryDirectory(dir=cfg.dir) as tmp:
            samples.append(bench.live(cfg, bench.RV, Path(tmp) / "memory", -1))
    result["upper_medians"] = {
        k: median_high([x for s in samples for x in (s[k] if isinstance(s[k], list) else [s[k]])])
        for k in ("first_gap_ms", "gap_ms", "first_total_ms", "total_ms")}
    cfg.output.parent.mkdir(parents=True, exist_ok=True)
    cfg.output.write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    main()
