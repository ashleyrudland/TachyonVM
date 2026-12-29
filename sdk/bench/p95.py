#!/usr/bin/env python3
"""Show every p95 in a paired SDK archive, including slower operations."""
import argparse
import json
from pathlib import Path
import statistics


def p95(group, label, metric):
    index = group["metrics"].index(metric)
    samples = [row[index] for row in group[label]]
    return statistics.quantiles(samples, n=20, method="exclusive")[18]


def report(doc):
    faster = total = 0
    print(f"{'Suite':15} {'Operation':19} {'Previous':>10} {'Current':>10} {'Change (ms)':>12}")
    for name, group in doc["series"].items():
        if "previous" not in group:
            continue
        for key in group["metrics"]:
            before = p95(group, "previous", key)
            after = p95(group, "current", key)
            faster += after < before
            total += 1
            print(f"{name:15} {key:19} {before:10.3f} {after:10.3f} {after-before:+12.3f}")
    print(f"\nLower p95 in {faster} of {total} paired comparisons.")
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
    report(json.loads(parser.parse_args().archive.read_text()))
