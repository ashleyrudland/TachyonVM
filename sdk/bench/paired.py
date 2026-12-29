#!/usr/bin/env python3
"""Compare two built SDKs on the same host, including fresh controllers."""
import argparse
import json
import math
from pathlib import Path
import subprocess
import sys

DRIVER = Path(__file__).with_name("direct.mjs")
ARMS = ("previous", "current")


def collect(args, suite, image, mode, *, fresh, reverse=False):
    count = args.fresh_rounds if fresh else args.rounds
    order = ARMS[::-1] if reverse else ARMS
    rows = {name: [] for name in ARMS}
    metrics = None

    def run(names, rounds):
        nonlocal metrics
        command = ["node", str(DRIVER), "--modes", mode, "--suite", suite,
                   "--image", image, "--rounds", str(rounds)]
        for name in names:
            command.extend(("--sdk", f"{name}={getattr(args, name)}"))
        result = json.loads(subprocess.check_output(command))
        if (result["rounds"] != rounds or result["warmups"] or result["sdkImage"] != image
                or result["suite"] != suite or result["internet"] or result["cpus"] != 1
                or result["memoryMiB"] != 512 or (suite in ("full", "linux") and result["fileBytes"] != 512)):
            raise ValueError("Unexpected trial configuration")
        for name in names:
            samples = result["results"][name + "." + mode]["samples"]
            if len(samples) != rounds:
                raise ValueError("Incomplete trial")
            for sample in samples:
                if metrics is None:
                    metrics = list(sample)
                if list(sample) != metrics or not all(math.isfinite(v) and v > 0 for v in sample.values()):
                    raise ValueError("Invalid sample")
                rows[name].append([round(sample[k], 6) for k in metrics])

    if fresh:
        # Start each arm in a separate process so both include the first SDK call.
        for i in range(count):
            for name in order if i % 2 == 0 else order[::-1]:
                run([name], 1)
    else:
        # direct.mjs alternates the two arms within one process.
        run(order, count)
    return dict(metrics=metrics, **rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--previous", type=Path, required=True)
    parser.add_argument("--current", type=Path, default=Path.cwd())
    parser.add_argument("--rounds", type=int, default=160)
    parser.add_argument("--fresh-rounds", type=int, default=100)
    parser.add_argument("--repeat-startups", action="store_true",
                        help="Repeat the automatic Node shell workload and fresh controllers in reverse order")
    parser.add_argument("--repeat-base-cold", action="store_true",
                        help="Repeat the cold Linux base lifecycle in reverse order")
    parser.add_argument("--recheck-writes", action="store_true",
                        help="Use the release schedule with four cold base runs and two automatic start rechecks")
    parser.add_argument("--confirm-auto", action="store_true",
                        help="Independently repeat the two automatic shell workloads in four balanced blocks")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.confirm_auto and (args.recheck_writes or args.repeat_startups or args.repeat_base_cold):
        parser.error("Run --confirm-auto separately")
    if args.recheck_writes and (args.repeat_startups or args.repeat_base_cold):
        parser.error("Run --recheck-writes separately")
    if min(args.rounds, args.fresh_rounds) < 19:
        parser.error("Use at least 19 trials per series for exclusive p95")
    if args.previous.resolve() == args.current.resolve():
        parser.error("Select two separate built checkouts")
    if args.output.exists():
        parser.error("Choose a new output file")
    series = {}
    report = dict(unit="ms", warmups=0, fileBytes=512, guest=dict(vcpus=1, memoryMiB=512, internet=False),
                  rounds=args.rounds, freshRounds=args.fresh_rounds, repeated=[], series=series)
    temporary = args.output.with_suffix(args.output.suffix + ".partial")
    if temporary.exists():
        parser.error("A partial report exists. Choose a new output file")

    def compare(suite, image, mode, fresh=False, reverse=False):
        key = f"{image}-{suite}-{mode}" + ("-fresh" if fresh else "")
        print(f"Starting {key}" + (" repeat" if key in series else ""), file=sys.stderr, flush=True)
        group = collect(args, suite, image, mode, fresh=fresh, reverse=reverse)
        if key in series:
            if group["metrics"] != series[key]["metrics"]:
                raise ValueError("Repeated series has different metrics")
            for name in ARMS:
                series[key][name].extend(group[name])
            report["repeated"].append(key)
        else:
            series[key] = group
        # Preserve completed series if a later trial fails.
        temporary.write_text(json.dumps(report, separators=(",", ":")) + "\n")

    if args.confirm_auto:
        for reverse in (False, True, True, False):
            compare("exec", "base", "auto", reverse=reverse)
            compare("exec", "node", "auto", fresh=True, reverse=reverse)
        temporary.rename(args.output)
        return

    for mode in ("cold", "template"):
        compare("node", "node", mode)
        compare("full", "node", mode)
        compare("linux", "base", mode)
    for image in ("node", "base"):
        compare("exec", image, "auto")
    for reverse in ([False, True] if args.repeat_startups else [False]):
        if reverse:
            compare("exec", "node", "auto", reverse=True)
        for mode in ("cold", "auto"):
            for suite, image in (("node", "node"), ("exec", "base"), ("exec", "node")):
                compare(suite, image, mode, fresh=True, reverse=reverse)
    if args.repeat_base_cold or args.recheck_writes:
        compare("linux", "base", "cold", reverse=True)
    if args.recheck_writes:
        compare("exec", "base", "auto", reverse=True)
        compare("exec", "node", "auto", fresh=True, reverse=True)
        compare("linux", "base", "cold")
        compare("linux", "base", "cold", reverse=True)
    temporary.rename(args.output)


if __name__ == "__main__":
    main()
