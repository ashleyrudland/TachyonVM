#!/usr/bin/env python3
"""Alternate two background-mirror builds on the same Linux KVM host.

python3 -B linux/save_series.py --prior prev/tachyonvm --candidate build/linux/tachyonvm --rounds 8 --runs 9 --checks 2 --output build/linux/saves.json

Use 20 or more rounds to obtain a p95 for the first and second saves of each guest.
Recompute from raw samples offline. Omit --output to print only.
python3 -B linux/save_series.py --input build/linux/saves.json --intervals --output build/linux/recomputed.json
"""
import argparse
import datetime
import json
import math
import os
from pathlib import Path
import platform
import random
from statistics import median, median_high
import sys
import tempfile

if __package__:
    from . import bench, report, restore_series
else:
    import bench
    import report
    import restore_series

NAMES = ["prior", "candidate"]
WORK = ["idle", *report.RATES]
require = report.require
BOOTSTRAP_SEED = restore_series.BOOTSTRAP_SEED
RESAMPLES = restore_series.RESAMPLES


def schedule(i, rate=None):
    # Within each pair of rounds, keep workload order and reverse each build pair.
    # Filtering preserves the same first build for this rate as the full suite.
    return [[job, bench.rotated(NAMES, i + WORK.index(job))] for job in bench.rotated(WORK, i // 2)
            if rate is None or job == str(rate)]


def live_rates(doc):
    if "rate" not in doc:
        return report.RATES
    require(type(doc["rate"]) is int and doc["rate"] in bench.RATES, "Invalid live rate")
    return (str(doc["rate"]),)


def one_round(cfg, configs, i):
    row = dict(order=schedule(i, cfg.rate), host_before=bench.conditions(cfg.dir), idle={}, live={})
    for job, order in row["order"]:
        samples = row["idle"] if job == "idle" else row["live"].setdefault(job, {})
        for name in order:
            with tempfile.TemporaryDirectory(dir=cfg.dir, prefix="rv-save-") as tmp:
                args = configs[name], bench.RV, Path(tmp) / "memory"
                samples[name] = bench.snapshot(*args) if job == "idle" else bench.live(*args, int(job))
    row["host_after"] = bench.conditions(cfg.dir)
    return row


def measurements(doc):
    """Keep every guest's repeated timings together, in original round order."""
    rows, runs = doc["rounds"], doc["runs"]
    if "rate" not in doc:
        for key, label in report.SAVES:
            yield "Idle · " + label, [[r["idle"][name][key] for r in rows] for name in NAMES], runs, False
    for rate in live_rates(doc):
        prefix = ("Unlimited" if rate == "-1" else rate + " writes/ms") + " · "
        groups = [[r["live"][rate][name] for r in rows] for name in NAMES]
        for label, key, count, gap in (("First elapsed", "first_total_ms", 1, False),
                                       ("Second elapsed", "second_total_ms", 1, False),
                                       ("Repeat elapsed", "total_ms", runs, False),
                                       ("First pause", "first_gap_ms", 1, True),
                                       ("Repeat pause", "gap_ms", runs, True),
                                       ("Without snapshot", "quiet_gap_ms", 1, True)):
            if key == "second_total_ms":
                batches = [[s["total_ms"][:1] for s in group] for group in groups]
            else:
                batches = [[s[key] if isinstance(s[key], list) else [s[key]] for s in group] for group in groups]
            yield prefix + label, batches, count, gap


def summarize(doc):
    report.publication_group(doc)
    rows, runs, checks = doc["rounds"], doc["runs"], doc["checks"]
    require(len(rows) == doc["requested_rounds"] > 0 and min(runs, checks) > 0, "Incomplete series")
    require(doc["live_preparation"] == "background", "Different live preparation")
    rates = live_rates(doc)
    idle = "rate" not in doc
    expected = len(rows) * (int(idle) + 2 * len(rates))
    for i, row in enumerate(rows):
        require(row["order"] == schedule(i, doc.get("rate")), "Unexpected benchmark order")
        require(set(row["idle"]) == (set(NAMES) if idle else set()) and set(row["live"]) == set(rates)
                and all(set(pair) == set(NAMES) for pair in row["live"].values()), "Unexpected workload or build")
    modes = set()
    for name in NAMES:
        records = doc["process_credentials"][name]
        require(records == [dict(credentials=doc["environment"]["credentials"], instances=expected)],
                "Monitor count or credentials")
        for row in rows:
            if idle:
                require(row["idle"][name]["verified_idle_snapshot"], "Idle verification failed")
            for rate in rates:
                live = row["live"][rate][name]
                report.validate_probes(live)
                modes.add(live["restore_mode"])
                changed = live["changed_4k_pages"]
                require(len(changed) == checks and all(0 <= x <= bench.MEMORY // 4096 for x in changed)
                        and (rate == "0" or any(changed)), "Live verification failed")
    require(len(modes) == 1 and modes <= set(report.RESTORE), "Unknown or mixed restore modes")
    stats = {}

    for label, groups, count, gap in measurements(doc):
        result, by_round = {}, []
        for name, batches in zip(NAMES, groups):
            pool = [x for batch in batches for x in batch]
            require(all(len(b) == count for b in batches) and
                    all(report.valid_gap(x) if gap else math.isfinite(x) and x > 0 for x in pool),
                    f"Invalid {name} samples for {label}")
            missing = pool.count(0)
            result[name] = dict(n=len(pool), censored=missing, median=None if missing else median_high(pool),
                                p95=None if missing or len(pool) < 20 else report.p95(pool))
            by_round.append([median_high(b) for b in batches])
        if not any(result[name]["censored"] for name in NAMES):
            delta = [b - a for a, b in zip(*by_round)]
            result.update(paired_delta=median(delta), faster_rounds=sum(x < 0 for x in delta))
        stats[label] = result
    return stats


def paired_differences(doc, stats):
    """Paired cluster bootstrap. Draw whole rounds, including all saves from both guests."""
    rounds = len(doc["rounds"])
    require(rounds >= 2, "Intervals require at least two matched rounds")
    rng = random.Random(BOOTSTRAP_SEED)
    draws = [[rng.randrange(rounds) for _ in range(rounds)] for _ in range(RESAMPLES)]
    results = {}
    for label, (prior, candidate), _, _ in measurements(doc):
        old, new = (stats[label][k] for k in NAMES)
        if old["censored"] or new["censored"]:
            continue
        n = old["n"]
        ranks = {"median": n // 2}
        if old["p95"] is not None:
            ranks["p95"] = (95 * n + 99) // 100 - 1
        estimates = {stat: [] for stat in ranks}
        for indices in draws:
            a = sorted(x for i in indices for x in prior[i])
            b = sorted(x for i in indices for x in candidate[i])
            for stat, rank in ranks.items():
                estimates[stat].append(b[rank] - a[rank])
        results[label] = {}
        for stat, values in estimates.items():
            values.sort()
            ci = [values[(q * RESAMPLES + 39) // 40 - 1] for q in (1, 39)]
            results[label][stat] = dict(difference=new[stat] - old[stat], ci95=ci)
    return dict(contrast="candidate minus prior", method="paired percentile bootstrap of whole rounds",
                seed=BOOTSTRAP_SEED, resamples=RESAMPLES, timings_ms=results)


def analyze(doc, intervals=None):
    """Recompute derived fields from the raw measurements, including on offline reads."""
    result = dict(doc, timings_ms=summarize(doc))
    if intervals is None:
        intervals = "paired_differences" in doc
    if intervals:
        result["paired_differences"] = paired_differences(doc, result["timings_ms"])
    else:
        result.pop("paired_differences", None)
    return result


def markdown(doc):
    env, n = doc["environment"], len(doc["rounds"])
    title = "# Paired snapshot timings" + (" · live only" if "rate" in doc else "")
    lines = [title, "",
             report.series_platform(env, arch=False), "",
             f"{n} rounds × {doc['runs']} repeats per build, plus one first save per live guest. "
             "Second elapsed uses the first repeat of each guest. Repeat includes the second save. "
             "Each workload uses adjacent fresh guests with alternating build order. Both builds use "
             "background preparation. Live timings exclude preparation before the request. "
             f"Each live guest had {doc['checks']} extra memory checks and a fresh restore with two clock probes.", "",
             "Timings are in milliseconds. Pooled upper medians and nearest-rank p95 use all trials. "
             "A p95 needs at least 20 trials. A missing gap can mean less than 0.500 ms or lost serial output. "
             "Missing counts are prior / candidate. Incomplete pause distributions have no estimate. "
             "Paired Δ is the median of candidate minus prior round medians. Negative favors the candidate.", "",
             "| Measure | N each | Missing | Prior median | Prior p95 | Candidate median | Candidate p95 | Paired Δ | Faster rounds |",
             "|---|---:|---:|---:|---:|---:|---:|---:|---:|"]
    for label, s in doc["timings_ms"].items():
        a, b = s["prior"], s["candidate"]
        values = [a["median"], a["p95"], b["median"], b["p95"], s.get("paired_delta")]
        cells = ["—" if x is None else f"{x:.6f}" for x in values]
        faster = f"{s['faster_rounds']}/{n}" if "faster_rounds" in s else "—"
        lines.append(f"| {label} | {a['n']} | {a['censored']} / {b['censored']} | " +
                     " | ".join(cells) + f" | {faster} |")
    lines += ["", f"Prior SHA-256 `{doc['prior_sha256']}`", "",
              f"Candidate SHA-256 `{env['binaries_sha256']['tachyonvm']}`"]
    if "paired_differences" in doc:
        paired = doc["paired_differences"]
        lines += ["", "## Paired differences between pooled statistics", "",
                  "Each difference is the candidate's pooled statistic minus the prior build's in milliseconds. "
                  "Negative values favor the candidate. Only complete rows appear here.", "",
                  f"The bootstrap drew {n} matched rounds with replacement {paired['resamples']:,} times "
                  f"(seed {paired['seed']}). Each draw kept both builds and all repeats of each guest together. "
                  "Pointwise 95% confidence intervals use the 2.5th and 97.5th percentiles of the differences. "
                  "Estimates can be imprecise with few rounds. An interval containing zero does not establish equivalence.", "",
                  "| Measure | Median difference | 95% CI | p95 difference | 95% CI |",
                  "|---|---:|---:|---:|---:|"]
        for label, estimates in paired["timings_ms"].items():
            cells = []
            for stat in ("median", "p95"):
                if stat not in estimates:
                    cells.extend(["—", "—"])
                    continue
                x = estimates[stat]
                lo, hi = x["ci95"]
                cells.extend([f"{x['difference']:+.6f}", f"[{lo:+.6f}, {hi:+.6f}]"])
            lines.append("| " + " | ".join([label, *cells]) + " |")
    return "\n".join(lines) + "\n"


def render(doc, intervals=None):
    return markdown(analyze(doc, intervals))


def publish(doc, output, intervals):
    result = analyze(doc, intervals)
    text = markdown(result)
    if output:
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(json.dumps(result, indent=2, allow_nan=False) + "\n")
        output.with_suffix(".md").write_text(text)
    print(text, end="")


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--input", "--render", type=Path, help="recompute offline from a saved series JSON")
    p.add_argument("--intervals", action=argparse.BooleanOptionalAction, help="bootstrap paired differences across rounds")
    for name in ("prior", "candidate", "output"):
        p.add_argument("--" + name, type=Path)
    p.add_argument("--dir", type=Path, default=Path("/dev/shm"))
    p.add_argument("--assets", type=Path, default=bench.ROOT / ".assets/linux" / platform.machine())
    p.add_argument("--rounds", type=int, default=8)
    p.add_argument("--runs", type=int, default=9)
    p.add_argument("--checks", type=int, default=2)
    p.add_argument("--rate", type=int, choices=bench.RATES,
                   help="run just this live write rate, skipping idle boots and all other rates")
    cfg = p.parse_args(argv)
    if cfg.output and cfg.output.suffix != ".json":
        p.error("--output must be a .json path. A sibling .md file is written automatically")
    if cfg.input:
        if cfg.prior or cfg.candidate or cfg.rate is not None:
            p.error("offline rendering uses the builds and workloads recorded in the input")
        return publish(json.loads(cfg.input.read_text()), cfg.output, cfg.intervals)
    if not (cfg.prior and cfg.candidate and cfg.output):
        p.error("a live run needs --prior, --candidate and --output")
    if min(cfg.rounds, cfg.runs, cfg.checks) < 1 or (cfg.intervals and cfg.rounds < 2):
        p.error("Use positive counts and at least two rounds for intervals")
    cfg.dir, cfg.assets = cfg.dir.resolve(), cfg.assets.resolve()
    cfg.prior, cfg.candidate = cfg.prior.resolve(), cfg.candidate.resolve()
    cfg.tachyon = cfg.candidate
    env, sha = bench.environment(cfg), bench.wire.digest(cfg.prior)
    if (env["arch"] != "x86_64" or "TACHYON_ON_DEMAND" in os.environ or
            report.ON_DEMAND_SHA in (sha, env["binaries_sha256"]["tachyonvm"])):
        p.error("This series requires two x86-64 builds using background preparation")
    records = {name: [] for name in NAMES}
    doc = dict(started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
               environment=env, prior_sha256=sha, process_credentials=records, live_preparation="background",
               requested_rounds=cfg.rounds, runs=cfg.runs, checks=cfg.checks, rounds=[])
    if cfg.rate is not None:
        doc["rate"] = cfg.rate
    configs = {k: argparse.Namespace(runs=cfg.runs, checks=cfg.checks, assets=cfg.assets,
                                     tachyon=getattr(cfg, k), process_credentials={bench.RV: records[k]})
               for k in NAMES}
    cfg.output.parent.mkdir(parents=True, exist_ok=True)
    for i in range(cfg.rounds):
        print(f"Round {i+1}/{cfg.rounds}", file=sys.stderr, flush=True)
        doc["rounds"].append(one_round(cfg, configs, i))
        restore_series.check_hashes(cfg, doc)
        cfg.output.write_text(json.dumps(doc, indent=2, allow_nan=False) + "\n")
    publish(doc, cfg.output, cfg.intervals)


if __name__ == "__main__":
    main()
