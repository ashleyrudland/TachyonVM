#!/usr/bin/env python3
"""Compare two fresh TachyonVM boots and their costs before the first live save."""
import argparse
import datetime
import json
import os
from pathlib import Path
import platform
import re
from statistics import median_high
import tempfile

import bench

EXTRA = " MIB=200 WINDOW=64 RATE=-1"
HZ = os.sysconf("SC_CLK_TCK")


def cpu_ticks(proc):
    # Fields 14 and 15, after removing pid and the parenthesized command.
    # Process utime already includes guest time. Count each thread only once.
    fields = (proc / "stat").read_text().rsplit(") ", 1)[1].split()
    return int(fields[11]) + int(fields[12])


def sample(cfg, path):
    # tachyon() waits for busy.c's ready byte after the initial 200 MiB fill.
    with bench.tachyon(cfg, path, "busy", EXTRA) as vm:
        ready = bench.CLOCK()
        proc = Path(f"/proc/{vm.proc.pid}")
        initial = cpu_ticks(proc)
        start = bench.CLOCK()
        serial = vm.serial(0.3)
        end = bench.CLOCK()
        final = cpu_ticks(proc)
        rollup = (proc / "smaps_rollup").read_text().splitlines()
        rss = next(int(line.split()[1]) for line in rollup if line.startswith("Rss:"))
        gaps = [int(x) for x in re.findall(rb"gap (\d+)\r?\n", serial)]
        return dict(launch_to_ready_ms=(ready - vm.launched_ns) / 1e6,
                    ready_cpu_s=initial / HZ, quiet_ms=(end - start) / 1e6,
                    quiet_cpu_s=(final - initial) / HZ, pre_save_cpu_s=final / HZ,
                    pre_save_rss_mib=rss / 1024, quiet_gaps_us=gaps,
                    quiet_max_gap_ms=max(gaps) / 1000 if gaps else None)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for key in ("prior", "candidate", "output"):
        p.add_argument("--" + key, type=Path, required=True)
    cfg = p.parse_args()
    cfg.assets = bench.ROOT / ".assets/linux" / platform.machine()
    cfg.process_credentials = {}
    binaries = {"prior": cfg.prior.resolve(), "candidate": cfg.candidate.resolve()}
    report = dict(started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                  arch=platform.machine(), kernel=platform.release(), clock_ticks_per_s=HZ,
                  boot_args=bench.wire.ARGS + EXTRA, vcpus=1, mib=512,
                  method="Fresh processes and guests, host caches not flushed. No snapshot requested.",
                  gap_note="Null if no gap of at least 500 us reported. Gap medians use reporting windows only.",
                  binaries_sha256={k: bench.wire.digest(v) for k, v in binaries.items()},
                  assets_sha256={k: bench.wire.digest(cfg.assets / k) for k in ("Image", "busy.cpio")},
                  process_credentials=cfg.process_credentials, rounds=[], medians={})
    for i in range(3):
        order = bench.rotated(list(binaries), i)
        row = dict(order=order)
        for name in order:
            cfg.tachyon = binaries[name]
            with tempfile.TemporaryDirectory(prefix="rv-prep-") as tmp:
                row[name] = sample(cfg, Path(tmp) / "image")
        report["rounds"].append(row)
    for name in binaries:
        samples = [r[name] for r in report["rounds"]]
        values = {}
        for k in samples[0]:
            if k != "quiet_gaps_us":
                valid = [s[k] for s in samples if s[k] is not None]
                values[k] = median_high(valid) if valid else None
        values["windows_with_gap"] = sum(bool(s["quiet_gaps_us"]) for s in samples)
        report["medians"][name] = values
    cfg.output.parent.mkdir(parents=True, exist_ok=True)
    cfg.output.write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
