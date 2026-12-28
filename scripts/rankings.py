#!/usr/bin/env python3
"""Regenerate the ranked README tables from the published KVM trials."""
import argparse
import json
from pathlib import Path
from statistics import median_high
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from linux import report

START = "<!-- rankings:start -->"
END = "<!-- rankings:end -->"
LABELS = {
    "answer": "Load acknowledgement", "p": "First guest reply",
    "launch_answer": "Launch to acknowledgement", "launch_p": "Launch to reply",
    "s": "800 scattered accesses", "w": "Overwrite 16 MiB", "f": "First write to 256 MiB",
}
ORDER = ("Fastest", "Second", "Third", "Fourth")


def read(name):
    return json.loads((ROOT / "results/linux" / (name + ".json")).read_text())


def table(title, rows, count=3):
    lines = ["| " + " | ".join((title, *ORDER[:count])) + " |", "|---" + "|---:" * count + "|"]
    for label, samples, aggregate in rows:
        ranked, missing = [], []
        for name, values in samples.items():
            if not values or not all(values):
                missing.append(name)
            else:
                ranked.append((aggregate(values), name))
        # A missing gap report says nothing about how this monitor would rank.
        # Leave those cells unranked and never interpret a missing sample as zero.
        ranked.sort()
        cells = [f"{name} {value:,.3f}" for value, name in ranked]
        if cells and not missing:
            cells[0] = "**" + cells[0] + "**"
        cells.extend(f"{name} —" for name in missing)
        lines.append("| " + " | ".join([label, *cells]) + " |")
    return "\n".join(lines)


def idle(doc, stat, *, extended=False):
    images = {n: [r["snapshots"][n] for r in doc["rounds"]] for n in report.NAMES}
    if not extended:
        for key, label in report.SAVES:
            yield label, {n: [x for im in group for x in im[key]] for n, group in images.items()}, stat
    for key, label in LABELS.items():
        yield label, {n: [x / 1000 for im in group for x in im["restore_us"][key]]
                      for n, group in images.items()}, stat
    if extended:
        yield "Total process CPU", {n: [x for im in group for x in im["restore_cpu_ms"]]
                                    for n, group in images.items()}, stat


def live(doc, rate):
    records = {("BloodVM Full" if n == report.BV else n): [r["live"][rate][n] for r in doc["rounds"]]
               for n in report.MODES}
    repeat = "Second" if doc["runs"] == 1 else "Repeat"
    for label, key in (("First save", "first_total_ms"), (repeat + " save", "total_ms"),
                       ("First pause", "first_gap_ms"), (repeat + " pause", "gap_ms")):
        first = key.startswith("first_")
        samples = {n: [v for r in group for v in ([r[key]] if first else r[key])]
                   for n, group in records.items()}
        yield label + " median", samples, median_high
        if not first or len(doc["rounds"]) >= 20:
            yield label + " p95", samples, report.p95
        if key == "total_ms" and repeat == "Repeat":
            yield "Second save median", {n: [r[key][0] for r in group] for n, group in records.items()}, median_high
        if key == "gap_ms":
            yield "Worst " + repeat.lower() + " pause", samples, max
            yield "Worst pause overall", {n: v + [r["first_gap_ms"] for r in records[n]]
                                          for n, v in samples.items()}, max


def render():
    series, main, first = (read(name) for name in ("series", "results", "first"))
    if not (series["environment"] == main["environment"] == first["environment"]):
        raise ValueError("Mismatched monitors or workloads")
    lines = [START, "### Restore times in milliseconds", "",
             "Each row runs from fastest to slowest. The p95 is the time at or below which 95% of trials finished. "
             "CPU time adds up work across all threads.", "",
             table("120 restores · p95", idle(series, report.p95, extended=True)), "",
             "<details><summary>All 120-restore medians</summary>", "",
             table("120 restores · median", idle(series, median_high, extended=True)), "", "</details>", ""]
    for label, doc, link in (("27-trial snapshot and restore suite", main, "summary"),
                             ("20-round fresh-guest test", first, "first")):
        lines += [f"<details><summary>{label} · snapshots, restores and live pauses</summary>", "",
                  f"[Full report](results/linux/{link}.md) · All times in milliseconds. "
                  "Live saves include both BloodVM modes. A dash means some pause reports were missing. "
                  "Only the complete measurements in those rows are sorted, and the row is excluded from the score.", ""]
        for stat, name in ((report.p95, "p95"), (median_high, "Median")):
            lines += [table(name, idle(doc, stat)), ""]
        for rate, name in zip(report.RATES, ("No writes", "Five writes/ms", "Maximum writes")):
            lines += [table(name, live(doc, rate), 4), ""]
        lines += ["</details>", ""]
    return "\n".join([*lines, END])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write", action="store_true", help="replace only the ranked tables in README.md")
    args = parser.parse_args()
    path = ROOT / "README.md"
    text = path.read_text()
    start = text.index(START)
    end = text.index(END, start) + len(END)
    updated = text[:start] + render() + text[end:]
    if args.write:
        path.write_text(updated)
    elif updated != text:
        sys.exit("Stale tables. Run python3 -B scripts/rankings.py --write")
    else:
        print("Rankings agree with the archived trials.")
