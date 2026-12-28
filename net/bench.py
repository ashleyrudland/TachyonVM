#!/usr/bin/env python3
"""Run the upstream ping test through an isolated macOS kernel ICMP relay."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import statistics
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--output", type=Path, default=ROOT / "build/net.json")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("rounds must be positive")
    rows = []
    for _ in range(args.rounds):
        log = subprocess.check_output(["build/rv-net"], cwd=ROOT, timeout=10, text=True)
        samples = re.search(r"io net-ping us ([0-9.]+) ([0-9.]+)", log)
        replies = re.search(r"kernel replies (\d+)", log)
        if not samples or not replies or not int(replies[1]) or "guest complete" not in log:
            raise RuntimeError(log)
        rows.append(dict(median_us=float(samples[1]), p95_us=float(samples[2]),
                         kernel_replies=int(replies[1])))
    data = dict(backend="Apple HVF", vcpus=1, mib=512,
                path="Linux virtio-net to macOS ICMP datagram socket over 127.0.0.1",
                median_us=statistics.median(r["median_us"] for r in rows),
                p95_us=statistics.median(r["p95_us"] for r in rows),
                replies=sum(r["kernel_replies"] for r in rows), boots=rows,
                sha256={p: hashlib.sha256((ROOT / p).read_bytes()).hexdigest()
                        for p in ("build/rv-net", ".assets/net.cpio", ".assets/io.c")})
    args.output.write_text(json.dumps(data, indent=2) + "\n")
    print(f"{data['median_us']} us median, {data['replies']} ICMP replies")


if __name__ == "__main__":
    main()
