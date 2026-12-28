#!/usr/bin/env python3
"""Pool comparable runs. Follow upstream's upper median for censored gaps."""
from pathlib import Path
import json
from statistics import median_high as med
import sys


def main(paths):
    if not paths:
        sys.exit("Usage: python3 scripts/report.py results/round-*.json")
    rounds = [json.loads(Path(p).read_text()) for p in paths]
    env = rounds[0]
    published = "publication_group" in env
    identity = ("publication_group",) if published else ("cpu", "macos")
    for r in rounds:
        if ("publication_group" in r) != published:
            sys.exit("Cannot pool published and local runs")
        for key in identity:
            if not isinstance(r.get(key), str) or not r[key].strip():
                sys.exit(f"Missing or invalid {key}")
        for key in (*identity, "backend", "mib", "vcpus", "bloodvm_revision",
                    "assets_sha256", "binaries_sha256"):
            if key not in r or r[key] != env[key]:
                sys.exit(f"Cannot pool runs with different {key}")
        if set(r["results"]) != {"TachyonVM", "BloodVM"}:
            sys.exit("Expected paired data. Run bench.py with --compare.")

    rv, bv = ([r["results"][name] for r in rounds] for name in ("TachyonVM", "BloodVM"))
    runs = sum(r["runs"] for r in rounds)
    print("# TachyonVM benchmark results\n")
    host = "" if published else f"{env['cpu']} • macOS {env['macos']} • "
    print(f"{host}{env['backend']} • {env['mib']} MiB • {env['vcpus']} vCPU\n")
    print(f"Each monitor ran {len(rounds)} rounds. The tables show medians across {runs} "
          "samples per monitor, except for first pauses and sizes, which use one sample per "
          "round. Lower is better.\n")
    print("## Snapshot and restore\n")
    print("| Measure | TachyonVM | BloodVM | BloodVM ÷ TachyonVM |")
    print("| --- | ---: | ---: | ---: |")

    def row(label, sample, unit="ms"):
        a, b = [med([x for item in data for x in sample(item)]) for data in (rv, bv)]
        print(f"| {label} | {a:.2f} {unit} | {b:.2f} {unit} | {b / a:.2f}× |")

    row("Full snapshot to a new file", lambda x: x["snapshot_ms"])
    row("Overwrite an existing file", lambda x: x["overwrite_ms"])
    row("New file allocation", lambda x: [x["fresh_allocated_bytes"] / 2**20], "MiB")
    row("Allocation after overwrite", lambda x: [x["allocated_bytes"] / 2**20], "MiB")
    for key, text in [("answer", "Load acknowledgement"), ("p", "Load to first guest reply"),
                      ("s", "800 scattered accesses"), ("w", "Write 16 MiB of old memory"),
                      ("f", "First write to 256 MiB of free memory")]:
        row(text, lambda x: [us / 1e3 for us in x["restore_us"][key]])
    print("\nThe load acknowledgement precedes the guest reply. The two times overlap. "
          "Allocation uses the final fresh and overwritten memory files in each round. "
          "TachyonVM includes CPU and device state in the same file. BloodVM has a separate "
          f"state file of about {med([x['state_bytes'] for x in bv])/1024:.0f} KiB, excluded here.\n")
    print("## Busy Linux guest\n")
    print("Each cell shows TachyonVM followed by BloodVM, in milliseconds. Both guests filled "
          "200 MiB and wrote to a 64 MiB window. The guest only reports gaps of at least "
          "0.5 ms. A zero in the raw data means no gap reached that threshold.\n")
    print("| Writes per ms | First pause | Later pause | Worst later pause | Later total time |")
    print("| --- | ---: | ---: | ---: | ---: |")

    def gap(v):
        return f"{v:.3f}" if v else "&lt;0.500"

    for key, name in (("0", "0"), ("5", "5"), ("-1", "Maximum")):
        cells = []
        for data in (rv, bv):
            raw = [r["live"][key] for r in data]
            gaps = [g for r in raw for g in r["gap_ms"]]
            cells.append([gap(med([r["first_gap_ms"] for r in raw])), gap(med(gaps)), gap(max(gaps)),
                          f"{med([t for r in raw for t in r['total_ms']]):.2f}"])
        print("| " + name + " | " + " | ".join(f"{a} / {b}" for a, b in zip(*cells)) + " |")

    live = [item for r in rv for item in r["live"].values()]
    checked = sum(item["verified_snapshots"] for item in live)
    if not all(r["verified_idle_snapshot"] for r in rv) or not all(item["resumed"] for item in live):
        sys.exit("Missing verification")
    changed = sum(sum(item["changed_4k_pages"]) for item in live)
    print("\nTachyonVM uses copy-on-write during the live save. BloodVM uses its macOS "
          "Full path. Its KVM-only prepare mode is unavailable here. Total time includes "
          "the file write and sync, which can continue after the guest resumes.\n")
    print("## Verification\n")
    print(f"All {checked} additional live snapshots and {len(rv)} paused snapshots matched "
          f"the full 512 MiB of RAM and the captured CPU and device bytes. The live checks "
          f"counted {changed:,} changed 4 KiB pages across the running originals. "
          f"All {len(live)} busy guest restore probes resumed and reported an induced pause.\n")
    print("The [method and limits](../README.md) explain how these runs differ from the "
          "published KVM measurements.\n")
    print("Raw samples and binary hashes are in " + ", ".join(
        f"[round {i}]({Path(p).name})" for i, p in enumerate(paths, 1)) + ".")


if __name__ == "__main__":
    main(sys.argv[1:])
