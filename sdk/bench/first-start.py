#!/usr/bin/env python3
"""Measure the first SDK call in a fresh Node.js process and an empty store."""
import argparse
import json
import math
from pathlib import Path
import statistics
import subprocess
import sys

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--sdk", type=Path, default=Path.cwd())
parser.add_argument("--rounds", type=int, default=100)
parser.add_argument("--suite", choices=("exec", "node"), default="exec",
                    help="Check shell execution or run JavaScript as the first command")
parser.add_argument("--image", help="TachyonVM guest (defaults to base for exec, node for JavaScript)")
parser.add_argument("--limit-ms", type=float,
                    help="Limit both p95s for start (exec) or startup through the JavaScript reply (node)")
args = parser.parse_args()
image = args.image or ("base" if args.suite == "exec" else "node")
if args.rounds < 19:
    parser.error("Use at least 19 trials for exclusive p95")
if args.limit_ms is not None and not (0 < args.limit_ms < math.inf):
    parser.error("Use a finite positive limit")
driver = Path(__file__).with_name("direct.mjs")
results = {mode: [] for mode in ("cold", "auto")}
for i in range(args.rounds):
    print(f"Round {i + 1}/{args.rounds}", file=sys.stderr)
    for mode in (("auto", "cold") if i % 2 else ("cold", "auto")):
        command = ["node", str(driver), "--sdk", f"current={args.sdk.resolve()}",
                   "--modes", mode, "--suite", args.suite, "--image", image, "--rounds", "1"]
        run = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if run.returncode:
            sys.exit(run.stderr or "Node.js benchmark failed")
        sample, = json.loads(run.stdout)["results"]["current." + mode]["samples"]
        results[mode].append(sample)


def stats(samples, key):
    values = [sample[key] for sample in samples]
    return {"median": statistics.median(values),
            "p95": statistics.quantiles(values, n=20, method="exclusive")[18]}


report = {mode: {"samples": samples, "summary": {k: stats(samples, k) for k in samples[0]}}
          for mode, samples in results.items()}
print(json.dumps({"unit": "ms", "rounds": args.rounds, "sdkImage": image, "results": report}, indent=2))
if args.limit_ms is not None:
    metric = "startToNode" if args.suite == "node" else "start"
    for mode, data in report.items():
        if data["summary"][metric]["p95"] >= args.limit_ms:
            sys.exit(f"{mode} {metric} p95 must be below {args.limit_ms:g} ms")
