#!/usr/bin/env python3
"""Rotate four monitors through full, fresh-process PSWF restores.

Run from the repository root on a Linux KVM host with the guest assets and
upstream binaries installed. The output is raw JSON and a sibling Markdown file.

python3 -B linux/restore_series.py --prior prev/tachyonvm --candidate build/linux/tachyonvm --runs 30 --rounds 4 --dir /dev/shm --output build/linux/series.json

Recompute statistics from saved raw samples offline. Omit --output to print only.
python3 -B linux/restore_series.py --input build/linux/series.json --output build/linux/recomputed.json
"""
import argparse
import datetime
import json
import math
from pathlib import Path
import platform
import random
import re
import resource
from statistics import median_high
import sys
import tempfile

if __package__:
    from . import bench, report
else:
    import bench
    import report

NAMES = [bench.RV, bench.BV, "prior", bench.FC]
METRICS = {"answer": "Load acknowledgement", "p": "Load to guest reply",
           "launch_answer": "Launch to acknowledgement", "launch_p": "Launch to reply",
           "s": "800 scattered accesses", "w": "Write 16 MiB of old memory",
           "f": "First write to 256 MiB of free memory"}
require = report.require
BOOTSTRAP_SEED = 20261228
RESAMPLES = 5000


def monitor(name):
    return bench.RV if name == "prior" else name


def check_hashes(cfg, data):
    env = data["environment"]
    files = {"tachyonvm": cfg.candidate, "bloodvm": cfg.assets / "bloodvm",
             "firecracker": cfg.assets / "firecracker"}
    require({k: bench.wire.digest(p) for k, p in files.items()} == env["binaries_sha256"]
            and bench.wire.digest(cfg.prior) == data["prior_sha256"], "Monitor binary changed")
    require({k: bench.wire.digest(cfg.assets / k) for k in ("Image", "busy.cpio", "restored.cpio")}
            == env["assets_sha256"], "Guest assets changed")


def one_round(cfg, configs, index):
    order = bench.rotated(NAMES, index)
    trials = [bench.rotated(order, i) for i in range(cfg.runs)]
    before = bench.conditions(cfg.dir)
    with tempfile.TemporaryDirectory(dir=cfg.dir, prefix="rv-series-") as tmp:
        images = {}
        for name in order:
            images[name] = bench.snapshot(configs[name], monitor(name), Path(tmp) / name)
            images[name]["restore_modes"] = []
            images[name]["restore_cpu_ms"] = []
        for trial in trials:
            for name in trial:
                image = images[name]
                before_cpu = resource.getrusage(resource.RUSAGE_CHILDREN)
                mode = bench.restore(configs[name], monitor(name), Path(tmp) / name, image["restore_us"])
                after_cpu = resource.getrusage(resource.RUSAGE_CHILDREN)
                image["restore_cpu_ms"].append(1000 * ((after_cpu.ru_utime - before_cpu.ru_utime) +
                                                     (after_cpu.ru_stime - before_cpu.ru_stime)))
                image["restore_modes"].append("file" if mode is None else mode)
    return dict(starting_order=order, restore_order=trials, snapshots=images,
                host_before=before, host_after=bench.conditions(cfg.dir))


def summarize(data):
    """Check every sample before pooling the raw microseconds across rounds."""
    group = report.publication_group(data)
    env, runs, rounds = data["environment"], data["runs"], data["rounds"]
    require(runs > 0 and len(rounds) == data["requested_rounds"] > 0, "Incomplete restore series")
    require(set(env["binaries_sha256"]) == {"tachyonvm", "bloodvm", "firecracker"}
            and set(env["assets_sha256"]) == {"Image", "busy.cpio", "restored.cpio"}
            and all(re.fullmatch("[0-9a-f]{64}", h) for h in
                    [data["prior_sha256"], *env["binaries_sha256"].values(), *env["assets_sha256"].values()]),
            "Missing or malformed SHA-256")
    for i, row in enumerate(rounds):
        order = bench.rotated(NAMES, i)
        require(row["starting_order"] == order and set(row["snapshots"]) == set(NAMES)
                and row["restore_order"] == [bench.rotated(order, j) for j in range(runs)],
                "Incomplete or unexpected monitor rotation")
    summary = {}
    for name in NAMES:
        records = data["process_credentials"][name]
        expected = len(rounds) * (runs + 1)  # One snapshot process, then one per restore.
        require(len(records) == 1 and records[0]["instances"] == expected, f"{name}: process count or credentials")
        cred = records[0]["credentials"]
        # Upstream monitors can enable their own seccomp filters.
        fields = ("non_root", "effective_capabilities") if group else ("euid", "cap_eff")
        require(all(cred[k] == env["credentials"][k] for k in fields)
                and (monitor(name) != bench.RV or cred == env["credentials"]), f"{name}: credential mismatch")
        images = [row["snapshots"][name] for row in rounds]
        modes = {mode for im in images for mode in im["restore_modes"]}
        allowed = set(report.RESTORE) if monitor(name) == bench.RV else {"file"}
        require(len(modes) == 1 and modes <= allowed, f"{name}: unexpected or mixed restore modes")
        for im in images:
            if "restore_cpu_ms" in im:
                require(len(im["restore_cpu_ms"]) == runs and
                        all(math.isfinite(x) and x >= 0 for x in im["restore_cpu_ms"]),
                        f"{name}: invalid CPU time")
            require(len(im["restore_modes"]) == runs and im["allocated_bytes"] > 0
                    and (im["verified_idle_snapshot"] if monitor(name) == bench.RV
                         else im["logical_bytes"] == bench.MEMORY and im["state_bytes"] > 0),
                    f"{name}: incomplete snapshot or restore")
            times = im["restore_us"]
            for key in (*METRICS, "sleep_before_p"):
                require(len(times[key]) == runs and all(math.isfinite(v) and v > 0 for v in times[key]),
                        f"{name}: invalid {key} samples")
            for i in range(runs):
                overhead = times["launch_p"][i] - times["p"][i]
                require(times["answer"][i] <= times["p"][i] and overhead > 0 and
                        math.isclose(overhead, times["launch_answer"][i] - times["answer"][i], abs_tol=.001),
                        f"{name}: inconsistent launch timing")
        summary[name] = {}
        for key in METRICS:
            ms = [v / 1000 for im in images for v in im["restore_us"][key]]
            summary[name][key] = dict(median=median_high(ms), p95=report.p95(ms))
    return summary


def paired_differences(data, metrics=METRICS):
    """Bootstrap differences of pooled statistics, keeping each trial pair intact."""
    runs = data["runs"]
    n = runs * len(data["rounds"])
    ranks = {"median": n // 2, "p95": (95 * n + 99) // 100 - 1}
    deltas, values = [], {key: ([], []) for key in metrics}
    for row in data["rounds"]:
        images = row["snapshots"]
        candidate, prior = (images[name]["restore_us"] for name in (bench.RV, "prior"))
        deltas.append({key: [a - b for a, b in zip(candidate[key], prior[key])] for key in values})
        for key, (a, b) in values.items():
            a.extend(candidate[key])
            b.extend(prior[key])

    rng = random.Random(BOOTSTRAP_SEED)
    draws = {key: {stat: [] for stat in ranks} for key in values}
    for _ in range(RESAMPLES):
        # Each round contributes its original number of trials. Reuse the
        # same indices for both monitors and all metrics in a restore.
        indices = [base + rng.randrange(runs) for base in range(0, n, runs) for _ in range(runs)]
        for key, (a, b) in values.items():
            left, right = sorted(a[i] for i in indices), sorted(b[i] for i in indices)
            for stat, rank in ranks.items():
                draws[key][stat].append((left[rank] - right[rank]) / 1000)

    results = {}
    for key, (a, b) in values.items():
        left, right = sorted(a), sorted(b)
        results[key] = {}
        for stat, rank in ranks.items():
            estimates = sorted(draws[key][stat])
            # Nearest ranks at 2.5% and 97.5%.
            ci = [estimates[(q * RESAMPLES + 39) // 40 - 1] for q in (1, 39)]
            results[key][stat] = dict(difference=(left[rank] - right[rank]) / 1000, ci95=ci)
    return dict(contrast="candidate minus prior", method="paired percentile bootstrap within each round",
                seed=BOOTSTRAP_SEED, resamples=RESAMPLES, round_deltas_us=deltas, timings_ms=results)


def analyze(data):
    # Rebuild derived fields from the raw samples even if saved results have them.
    return dict(data, timings_ms=summarize(data), paired_differences=paired_differences(data))


def markdown(data):
    stats = data["timings_ms"]
    env = data["environment"]
    n = data["runs"] * len(data["rounds"])
    lines = ["# Full guest restore series", "",
             report.series_platform(env),
             "", f"Each monitor ran {len(data['rounds'])} rounds × {data['runs']} fresh restores. "
             "Each round used one fresh snapshot and overwrite per monitor. The starting order rotated "
             "each round and trial. All restores ran the full p/s/w/f sequence without warmups or discards.",
             "", f"Cells show upper median / nearest-rank p95 in milliseconds over {n} samples "
             f"(p95 rank {(95 * n + 99) // 100}). Launch times exclude the measured wait before the load request.",
             "", "| Measure | Candidate | BloodVM | Prior | Firecracker |", "|---|---:|---:|---:|---:|"]
    for key, label in METRICS.items():
        cells = [f"{stats[name][key]['median']:.6f} / {stats[name][key]['p95']:.6f}" for name in NAMES]
        lines.append("| " + " | ".join([label, *cells]) + " |")
    if all("restore_cpu_ms" in r["snapshots"][name] for r in data["rounds"] for name in NAMES):
        cells = []
        for name in NAMES:
            values = [x for r in data["rounds"] for x in r["snapshots"][name]["restore_cpu_ms"]]
            cells.append(f"{median_high(values):.3f} / {report.p95(values):.3f}")
        lines += ["", "Child CPU time includes process startup, guest execution, all worker threads and shutdown. "
                  "It is measured separately from wall latency.", "",
                  "| CPU ms, median / p95 | Candidate | BloodVM | Prior | Firecracker |",
                  "|---|---:|---:|---:|---:|", "| Full restore sequence | " + " | ".join(cells) + " |"]
    hashes = env["binaries_sha256"]
    lines += ["", f"All {len(NAMES) * (n + len(data['rounds']))} monitor processes ran "
              f"{report.privilege_note(env)}. "
              "Binary and guest hashes were checked after every round.",
              "", "| Monitor | Restore mode | SHA-256 |", "|---|---|---|"]
    for name, sha in zip(NAMES, (hashes["tachyonvm"], hashes["bloodvm"], data["prior_sha256"], hashes["firecracker"])):
        mode = data["rounds"][0]["snapshots"][name]["restore_modes"][0]
        lines.append(f"| {'Candidate' if name == bench.RV else name} | {mode} | `{sha}` |")
    paired = data["paired_differences"]
    lines += ["", "## Paired differences between candidate and prior", "",
              "Differences subtract the prior build's pooled statistic from the candidate's, in milliseconds. "
              "Negative values favor the candidate. The JSON preserves each individual trial difference in microseconds.",
              "", f"The paired bootstrap resampled matching trial indices with replacement within each round "
              f"{paired['resamples']:,} times (seed {paired['seed']}). Each draw kept all rounds at their original sizes "
              "and recomputed both builds' upper medians and p95s. The pointwise 95% confidence intervals use the "
              "2.5th and 97.5th percentiles of the differences. They describe variation within these rounds. "
              "An interval containing zero does not establish equivalence. This diagnostic leaves the comparison verdict unchanged.",
              "", "| Measure | Median difference | 95% CI | p95 difference | 95% CI |",
              "|---|---:|---:|---:|---:|"]
    for key, label in METRICS.items():
        cells = []
        for stat in ("median", "p95"):
            result = paired["timings_ms"][key][stat]
            lo, hi = result["ci95"]
            cells.extend([f"{result['difference']:+.6f}", f"[{lo:+.6f}, {hi:+.6f}]"])
        lines.append("| " + " | ".join([label, *cells]) + " |")
    return "\n".join(lines) + "\n"


def render(data):
    return markdown(analyze(data))


def publish(data, output):
    result = analyze(data)
    text = markdown(result)
    if output:
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(json.dumps(result, indent=2, allow_nan=False) + "\n")
        output.with_suffix(".md").write_text(text)
    print(text, end="")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--input", "--render", type=Path, help="recompute offline from saved series JSON")
    for flag in ("prior", "candidate", "output"):
        parser.add_argument("--" + flag, type=Path)
    parser.add_argument("--dir", type=Path, default=Path("/dev/shm"))
    parser.add_argument("--assets", type=Path, default=bench.ROOT / ".assets/linux" / platform.machine())
    parser.add_argument("--runs", type=int, default=30)
    parser.add_argument("--rounds", type=int, default=4)
    cfg = parser.parse_args(argv)
    if cfg.output and cfg.output.suffix.lower() == ".md":
        parser.error("--output is the JSON path. A sibling .md file is written automatically")
    if cfg.input:
        if cfg.prior or cfg.candidate:
            parser.error("offline rendering uses only --input and optional --output")
        return publish(json.loads(cfg.input.read_text()), cfg.output)
    if not (cfg.prior and cfg.candidate and cfg.output):
        parser.error("a live run needs --prior, --candidate and --output")
    if min(cfg.runs, cfg.rounds) < 1:
        parser.error("runs and rounds must be positive")
    cfg.dir, cfg.assets = cfg.dir.resolve(), cfg.assets.resolve()
    cfg.prior, cfg.candidate = cfg.prior.resolve(), cfg.candidate.resolve()
    cfg.tachyon = cfg.candidate
    records = {name: [] for name in NAMES}
    data = dict(started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                environment=bench.environment(cfg), prior_sha256=bench.wire.digest(cfg.prior),
                process_credentials=records, runs=cfg.runs, requested_rounds=cfg.rounds, rounds=[])
    # Both TachyonVM binaries use the same protocol key. Keep observations separate.
    configs = {name: argparse.Namespace(runs=1, assets=cfg.assets,
               tachyon=cfg.prior if name == "prior" else cfg.candidate,
               process_credentials={monitor(name): records[name]}) for name in NAMES}
    cfg.output.parent.mkdir(parents=True, exist_ok=True)
    for i in range(cfg.rounds):
        print(f"Round {i + 1}/{cfg.rounds}, {cfg.runs} full restores per monitor", file=sys.stderr, flush=True)
        data["rounds"].append(one_round(cfg, configs, i))
        check_hashes(cfg, data)
        cfg.output.write_text(json.dumps(data, indent=2, allow_nan=False) + "\n")
    publish(data, cfg.output)


if __name__ == "__main__":
    main()
