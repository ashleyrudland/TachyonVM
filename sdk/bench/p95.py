#!/usr/bin/env python3
"""Show every p95 in a paired SDK or API archive, including slower operations."""
import argparse
import json
import math
from pathlib import Path
import random
import statistics


def quantile(samples, nearest=False):
    if nearest:
        return sorted(samples)[math.ceil(len(samples) * 0.95) - 1]
    return statistics.quantiles(samples, n=20, method="exclusive")[18]


def p95(group, label, metric, nearest=False):
    index = group["metrics"].index(metric)
    samples = [row[index] for row in group[label]]
    return quantile(samples, nearest)


def interval(group, metric, nearest=False, draws=4000):
    """Pointwise 95% bootstrap interval for the change, preserving whole pairs."""
    index = group["metrics"].index(metric)
    old, new = ([row[index] for row in group[key]] for key in ("previous", "current"))
    if len(old) != len(new):
        raise ValueError("Unpaired samples")
    rng = random.Random(4908)
    changes = []
    for _ in range(draws):
        indices = rng.choices(range(len(old)), k=len(old))
        a, b = (quantile([arm[i] for i in indices], nearest) for arm in (old, new))
        changes.append(b - a)
    bounds = statistics.quantiles(changes, n=40)
    return bounds[0], bounds[-1]


def report(doc, intervals=False):
    faster = total = 0
    nearest = "series" not in doc
    if nearest:
        # tests/api_timing.py emits rows as dictionaries and uses nearest rank.
        keys = list(doc["previous"][0])
        group = {arm: [[row[key] for key in keys] for row in doc[arm]] for arm in ("previous", "current")}
        doc = {"series": {"http": dict(metrics=keys, **group)}}
    width = max(15, *map(len, doc["series"]))
    print(f"{'Suite':{width}} {'Operation':19} {'Previous':>10} {'Current':>10} {'Change (ms)':>12}"
          + ("   95% interval (ms)" if intervals else ""))
    for name, group in doc["series"].items():
        if "previous" not in group:
            continue
        for key in group["metrics"]:
            before = p95(group, "previous", key, nearest)
            after = p95(group, "current", key, nearest)
            faster += after < before
            total += 1
            bounds = "   [{:+.3f}, {:+.3f}]".format(*interval(group, key, nearest)) if intervals else ""
            print(f"{name:{width}} {key:19} {before:10.3f} {after:10.3f} {after-before:+12.3f}{bounds}")
    print(f"\nLower p95 in {faster} of {total} paired comparisons.")
    if "first" in doc["series"] or "node-first" in doc["series"]:
        print("Fresh controller with an empty store (ms)")
    for name, key in (("first", "startToFirst"), ("node-first", "startToNode")):
        if name in doc["series"]:
            group = doc["series"][name]
            for mode in ("cold", "auto"):
                print(f"{mode:15} {key:19} {p95(group, mode, key):10.3f}")


if __name__ == "__main__":
    default = Path(__file__).resolve().parents[2] / "results/linux/sdk-javascript.json"
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path, default=default, nargs="?")
    parser.add_argument("--intervals", action="store_true", help="Show paired bootstrap intervals")
    args = parser.parse_args()
    report(json.loads(args.archive.read_text()), args.intervals)
