#!/usr/bin/env python3
"""End-to-end process launch to a verified guest JS result on Apple silicon."""
import argparse
from hashlib import sha256
import json
import math
from pathlib import Path
from statistics import median
import tempfile
from node_vm import API, KERNEL, IMAGE, GZIP, ROOT, CLOCK, launch, ms

MODES = ("uncompressed", "gzip", "snapshot")
SOURCE = "6 * 7"


def verify(result):
    if result.get("value") != 42 or result.get("logs") != [] or "error" in result:
        raise RuntimeError("Incorrect JavaScript result")


def run(count):
    files = [KERNEL, IMAGE, GZIP, API, API.with_name("tachyonvm-api-worker"), API.with_name("rv-store-api")]
    sizes = {p.name: p.stat().st_size for p in files}
    hashes = {p.name: sha256(p.read_bytes()).hexdigest() for p in files}
    trials = []
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="tvm-node-") as tmp:
        base = Path(tmp) / "base"
        # Snapshot before evaluating any input, including diagnostic probes.
        with launch() as vm:
            info = vm.info
            start = CLOCK()
            vm.snapshot(base)
            save_ms = ms(start)
        sizes["snapshot"] = base.stat().st_size
        sizes["state"] = Path(str(base) + ".state").stat().st_size
        for i in range(count):
            for j in range(len(MODES)):
                mode = MODES[(i + j) % len(MODES)]
                with launch(GZIP if mode == "gzip" else IMAGE, base if mode == "snapshot" else None) as vm:
                    first = vm.evaluate(SOURCE)
                    verify(first)
                    second = vm.evaluate(SOURCE)
                    verify(second)
                    # The same isolation checks follow every measured pair,
                    # outside the clocks. No retries or rejected samples.
                    checks = vm.inspect()
                    if vm.info and vm.info != info:
                        raise RuntimeError("Runtime changed during benchmark")
                    trials.append(dict(mode=mode, **vm.timings, first_result_ms=first["from_launch_ms"],
                                       first_request_ms=first["roundtrip_ms"], warm_ms=second["roundtrip_ms"]))
            if (i + 1) % 5 == 0:
                print(f"{i+1}/{count} rounds complete", flush=True)
    return dict(runtime=info, vcpus=1, ram_mib=512, expression=SOURCE, result=42, bytes=sizes, sha256=hashes,
                setup_save_ms=save_ms, isolation=checks, verified_guests=len(trials), trials=trials)


def summarize(report):
    summary = {}
    for mode in MODES:
        rows = [t for t in report["trials"] if t["mode"] == mode]
        summary[mode] = {}
        for field in rows[0].keys() - {"mode"}:
            values = sorted(r[field] for r in rows)
            summary[mode][field] = {"median": median(values), "p95": values[math.ceil(.95 * len(rows))-1]}
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runs", type=int, default=30)
    parser.add_argument("--output", type=Path, default=ROOT / "build/node/timings.json")
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("Choose a positive number of rounds")
    report = run(args.runs)
    report["ms"] = summarize(report)
    args.output.write_text(json.dumps(report, indent=2, sort_keys=True, allow_nan=False) + "\n")
    print(json.dumps({k: v for k, v in report.items() if k not in ("trials", "sha256")}, indent=2))


if __name__ == "__main__":
    main()
