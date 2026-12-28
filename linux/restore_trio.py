#!/usr/bin/env python3
"""Compare three TachyonVM builds with matched fresh-process PSWF restores.

python3 -B linux/restore_trio.py --prior prev/tachyonvm --previous last/tachyonvm --candidate build/linux/tachyonvm --rounds 4 --runs 30 --output build/linux/trio.json
python3 -B linux/restore_trio.py --input build/linux/trio.json
"""
import argparse
import datetime
import json
import math
from pathlib import Path
import platform
import re
import resource
import sys
import tempfile

if __package__:
    from . import bench, report, restore_series as series
else:
    import bench
    import report
    import restore_series as series

NAMES = ["prior", "previous", "candidate"]
METRICS = dict(series.METRICS, cpu="Full process CPU time")
require = report.require


def schedule(index, runs):
    # Rotate the origin by round. Flip direction every three trials so each
    # complete block of six uses all permutations and every position twice.
    origin = bench.rotated(NAMES, index)
    trials = []
    for i in range(runs):
        a, b, c = bench.rotated(origin, i)
        trials.append([a, c, b] if (index + i // 3) % 2 else [a, b, c])
    return trials


def one_round(cfg, configs, index):
    trials = schedule(index, cfg.runs)
    row = dict(restore_order=trials, snapshots={}, host_before=bench.conditions(cfg.dir))
    with tempfile.TemporaryDirectory(dir=cfg.dir, prefix="rv-trio-") as tmp:
        images = row["snapshots"]
        cpu_us = {name: [] for name in NAMES}
        for name in trials[0]:
            image = images[name] = bench.snapshot(configs[name], bench.RV, Path(tmp) / name)
            image["restore_modes"] = []
        for trial in trials:
            for name in trial:
                image = images[name]
                # bench.restore waits for exactly one child, including all its threads.
                before = resource.getrusage(resource.RUSAGE_CHILDREN)
                mode = bench.restore(configs[name], bench.RV, Path(tmp) / name, image["restore_us"])
                after = resource.getrusage(resource.RUSAGE_CHILDREN)
                cpu = (after.ru_utime - before.ru_utime) + (after.ru_stime - before.ru_stime)
                cpu_us[name].append(round(cpu * 1e6))
                image["restore_modes"].append(mode)
        for name in NAMES:
            images[name]["restore_us"]["cpu"] = cpu_us[name]
    row["host_after"] = bench.conditions(cfg.dir)
    return row


def hashes(doc):
    return dict(prior=doc["prior_sha256"], previous=doc["previous_sha256"],
                candidate=doc["environment"]["binaries_sha256"]["tachyonvm"])


def summarize(doc):
    report.publication_group(doc)
    env, rows, runs = doc["environment"], doc["rounds"], doc["runs"]
    require(len(rows) == doc["requested_rounds"] > 0 and runs > 0, "Incomplete trio")
    binaries, assets = env["binaries_sha256"], env["assets_sha256"]
    require(set(binaries) == {"tachyonvm", "bloodvm", "firecracker"}
            and set(assets) == {"Image", "busy.cpio", "restored.cpio"}
            and all(re.fullmatch("[0-9a-f]{64}", h)
                    for h in (*hashes(doc).values(), *binaries.values(), *assets.values())),
            "Invalid SHA-256")
    require(len(set(hashes(doc).values())) == 3, "Expected three distinct builds")
    expected = [dict(credentials=env["credentials"], instances=len(rows) * (runs + 1))]
    require(doc["process_credentials"] == {name: expected for name in NAMES},
            "Monitor count or credentials changed")
    modes = set()
    for index, row in enumerate(rows):
        require(row["restore_order"] == schedule(index, runs) and set(row["snapshots"]) == set(NAMES),
                "Unexpected trial order or builds")
        for im in row["snapshots"].values():
            require(im["verified_idle_snapshot"] and im["allocated_bytes"] > 0
                    and all(len(im[key]) == 1 and math.isfinite(im[key][0]) and im[key][0] > 0
                            for key in ("snapshot_ms", "overwrite_ms")), "Incomplete or unverified snapshot")
            require(len(im["restore_modes"]) == runs, "Missing restore mode")
            modes.update(im["restore_modes"])
            t = im["restore_us"]
            require(set(t) == {*METRICS, "sleep_before_p"} and all(
                len(x) == runs and all(math.isfinite(v) and v > 0 for v in x) for x in t.values()),
                "Invalid or incomplete restore samples")
            for i in range(runs):
                overhead = t["launch_p"][i] - t["p"][i]
                require(t["answer"][i] <= t["p"][i] and overhead > 0 and
                        math.isclose(overhead, t["launch_answer"][i] - t["answer"][i], abs_tol=.001),
                        "Inconsistent launch timing")
    require(len(modes) == 1 and modes <= set(report.RESTORE), "Unknown or mixed restore modes")
    stats = {name: {} for name in NAMES}
    for name in NAMES:
        for key in METRICS:
            ms = [x / 1000 for r in rows for x in r["snapshots"][name]["restore_us"][key]]
            stats[name][key] = dict(median=series.median_high(ms), p95=report.p95(ms))
    return stats


def contrast(doc, baseline):
    """Apply the series bootstrap to matched rows, preserving its seed and ranks."""
    rows = []
    for row in doc["rounds"]:
        images = row["snapshots"]
        rows.append(dict(snapshots={bench.RV: images["candidate"], "prior": images[baseline]}))
    result = series.paired_differences(dict(runs=doc["runs"], rounds=rows), metrics=METRICS)
    result["contrast"] = f"candidate minus {baseline}"
    return result


def analyze(doc):
    stats = summarize(doc)
    return dict(doc, timings_ms=stats, paired_differences={name: contrast(doc, name) for name in NAMES[:2]})


def markdown(doc):
    env, rows, stats = doc["environment"], doc["rounds"], doc["timings_ms"]
    lines = ["# TachyonVM restore comparison", "",
             report.series_platform(env), "",
             f"Each build ran {len(rows)} rounds × {doc['runs']} fresh processes through p/s/w/f. "
             "Each round used one verified snapshot and overwrite per build. Trial order rotated "
             "without warmups or discards. Launch times exclude the measured wait before load. "
             "CPU time includes startup, guest execution, all threads and shutdown.", "",
             "Cells show upper median / nearest-rank p95 in milliseconds.", "",
             "| Measure | Prior | Previous | Candidate |", "|---|---:|---:|---:|"]
    for key, label in METRICS.items():
        cells = [f"{stats[n][key]['median']:.6f} / {stats[n][key]['p95']:.6f}" for n in NAMES]
        lines.append("| " + " | ".join([label, *cells]) + " |")
    lines += ["", f"All processes ran {report.privilege_note(env)}. "
              "Binary and guest hashes were checked after each round.", "",
              "| Build | Restore mode | SHA-256 |", "|---|---|---|"]
    for name, digest in hashes(doc).items():
        mode = rows[0]["snapshots"][name]["restore_modes"][0]
        lines.append(f"| {name.title()} | {mode} | `{digest}` |")
    lines += ["", "## Paired differences", "",
              "Negative differences favor the candidate. Each difference compares pooled statistics in milliseconds. "
              f"The paired bootstrap resampled matching trials within each round {series.RESAMPLES:,} times "
              f"(seed {series.BOOTSTRAP_SEED}). The pointwise 95% intervals use the 2.5th and 97.5th percentiles. "
              "An interval containing zero does not establish equivalence."]
    for baseline, result in doc["paired_differences"].items():
        lines += ["", f"### Candidate minus {baseline}", "",
                  "| Measure | Median difference | 95% CI | p95 difference | 95% CI |", "|---|---:|---:|---:|---:|"]
        for key, label in METRICS.items():
            cells = []
            for stat in ("median", "p95"):
                value = result["timings_ms"][key][stat]
                lo, hi = value["ci95"]
                cells.extend([f"{value['difference']:+.6f}", f"[{lo:+.6f}, {hi:+.6f}]"])
            lines.append("| " + " | ".join([label, *cells]) + " |")
    return "\n".join(lines) + "\n"


def collect(cfg):
    cfg.assets, cfg.dir = cfg.assets.resolve(), cfg.dir.resolve()
    paths = {name: getattr(cfg, name).resolve() for name in NAMES}
    cfg.tachyon = paths["candidate"]
    records = {name: [] for name in NAMES}
    configs = {name: argparse.Namespace(runs=1, assets=cfg.assets, tachyon=paths[name],
               process_credentials={bench.RV: records[name]}) for name in NAMES}
    doc = dict(started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
               environment=bench.environment(cfg), prior_sha256=bench.wire.digest(cfg.prior),
               previous_sha256=bench.wire.digest(cfg.previous), process_credentials=records,
               runs=cfg.runs, requested_rounds=cfg.rounds, rounds=[])
    require(len(set(hashes(doc).values())) == 3, "Expected three distinct builds")
    for i in range(cfg.rounds):
        print(f"Round {i+1}/{cfg.rounds}, {cfg.runs} full restores per build", file=sys.stderr, flush=True)
        doc["rounds"].append(one_round(cfg, configs, i))
        series.check_hashes(cfg, doc)
        require(bench.wire.digest(cfg.previous) == doc["previous_sha256"], "Previous binary changed")
        cfg.output.write_text(json.dumps(doc, indent=2, allow_nan=False) + "\n")
    return doc


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for flag in (*NAMES, "input", "output"):
        p.add_argument("--" + flag, type=Path)
    p.add_argument("--rounds", type=int, default=4)
    p.add_argument("--runs", type=int, default=30)
    p.add_argument("--assets", type=Path, default=bench.ROOT / ".assets/linux" / platform.machine())
    p.add_argument("--dir", type=Path, default=Path("/dev/shm"))
    cfg = p.parse_args(argv)
    builds = [getattr(cfg, name) for name in NAMES]
    if cfg.output:
        if cfg.output.suffix.lower() == ".md":
            p.error("--output takes a JSON path and also writes a sibling .md")
        cfg.output.parent.mkdir(parents=True, exist_ok=True)
    if cfg.input:
        if any(builds):
            p.error("--input requires no binaries")
        doc = json.loads(cfg.input.read_text())
    else:
        if not all(builds) or not cfg.output or min(cfg.runs, cfg.rounds) <= 0:
            p.error("provide all three binaries, --output and positive counts")
        doc = collect(cfg)
    result = analyze(doc)
    text = markdown(result)
    if cfg.output:
        cfg.output.write_text(json.dumps(result, indent=2, allow_nan=False) + "\n")
        cfg.output.with_suffix(".md").write_text(text)
    print(text, end="")


if __name__ == "__main__":
    main()
