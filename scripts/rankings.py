#!/usr/bin/env python3
"""Regenerate the ranked README tables from the published KVM trials."""
import argparse
import json
import math
from pathlib import Path
from statistics import median, median_high, quantiles
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from linux import http_report, report

START = "<!-- rankings:start -->"
END = "<!-- rankings:end -->"
HTTP_START, HTTP_END = "<!-- http:start -->", "<!-- http:end -->"
FC_START, FC_END = "<!-- firecracker:start -->", "<!-- firecracker:end -->"
BOX_START, BOX_END = "<!-- bloodbox:start -->", "<!-- bloodbox:end -->"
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
        if cells and not missing and (len(ranked) == 1 or ranked[0][0] < ranked[1][0]):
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


def bloodbox_rankings(doc):
    metrics = ["start", "first", "startToFirst", "repeat", "shell", "external", "delete"]
    if (doc["unit"] != "ms" or doc["metrics"] != metrics or
            doc["rounds"] != {"cold": [30], "template": [30, 60]}):
        raise ValueError("Unexpected Bloodbox benchmark format or trial counts")
    labels = ["Start", "First `echo hi`", "Start through first reply", "Second `echo hi`",
              "Shell arithmetic", "`uname -s`", "Delete"]
    lines = [BOX_START]
    for mode, title in (("cold", "Fresh boot"), ("template", "Prepared start")):
        count = sum(doc["rounds"][mode])
        columns = []
        for variant in ("Blood", "Rust"):
            for product in ("tachyon", "bloodbox"):
                rows = doc[variant][mode][product]
                if len(rows) != count or any(
                        len(row) != len(metrics) or not all(math.isfinite(x) and x > 0 for x in row)
                        or row[2] < row[0] + row[1] for row in rows):
                    raise ValueError(f"Invalid {variant} / {mode} samples for {product}")
                columns.append(list(zip(*rows)))

        def chart(stat, aggregate, indices):
            lines.extend([f"| {title} · {stat} (ms) | TachyonVM vs Bloodbox (Blood) | TachyonVM vs Bloodbox (Rust) |",
                          "|---|---:|---:|"])
            for i in indices:
                a, b, c, d = (aggregate(col[i]) for col in columns)
                lines.append(f"| {labels[i]} | **{a:.2f}** vs {b:.2f} | **{c:.2f}** vs {d:.2f} |")

        # Use Bloodbox's exclusive percentile on individual trials, including
        # the measured end-to-end interval. Do not add or average percentiles.
        def tail(values):
            return quantiles(values, n=20, method="exclusive")[18]

        chart("p95", tail, range(4))
        lines.extend(["", f"<details><summary>{title} · all medians and remaining p95s ({count} trials)</summary>", ""])
        chart("Median", median, range(len(metrics)))
        lines.append("")
        chart("p95", tail, range(4, len(metrics)))
        lines.extend(["", "</details>", ""])
    return "\n".join([*lines, BOX_END])


def firecracker_summary(doc):
    """Keep the headline and every speedup tied to the same HTTP trials."""
    http_report.validate(doc)
    idle, _, full, *_ = (rows for _, rows in http_report.groups(doc))
    timings = {row.label: dict(zip(report.NAMES, row.p95s)) for row in idle + full}
    metrics = [
        ("Fresh Full snapshot", "Create a full snapshot of an idle VM"),
        ("Overwrite Full snapshot", "Overwrite an existing full snapshot"),
        ("Max, first elapsed", "First snapshot of a busy VM at maximum writes"),
        ("Load acknowledgement", "Acknowledge a snapshot load"),
        ("Launch to load acknowledgement", "Process launch to load acknowledgement"),
        ("First guest reply", "Restore through the first guest reply"),
        ("Write 16 MiB of used memory", "Rewrite 16 MiB of used memory after restore"),
        ("Write 256 MiB of free memory", "Write 256 MiB of free memory after restore"),
    ]
    table = []
    for key, name in metrics:
        rv, fc = (timings[key][monitor] for monitor in (report.RV, report.FC))
        def cell(value, other):
            label = f"{value:,.2f} ms"
            return f"**{label}**" if value < other else label
        table.append(f"| {name} | {cell(fc, rv)} | {cell(rv, fc)} | {fc / rv:.2f}× |")
    first = timings["Fresh Full snapshot"]
    factor = first[report.FC] / first[report.RV]
    return "\n".join([
        FC_START, f"## Snapshot an idle VM {factor:.1f}× faster than Firecracker", "",
        "| Operation · p95 | Firecracker | TachyonVM | Speedup |", "|---|---:|---:|---:|",
        *table, "", FC_END,
    ])


def http_rankings(doc, repeat, release):
    http_report.validate(doc)
    http_report.validate(repeat)
    http_report.validate(release)
    release_idle, release_cpu, release_busy = (rows for _, rows in http_report.groups(release))
    cfg = doc["config"]
    idle, cpu, full, diff, windows = (rows for _, rows in http_report.groups(doc))
    common = idle + full
    repeat_idle, repeat_cpu = (rows for _, rows in http_report.groups(repeat))
    reply = next(row for row in idle if row.label == "First guest reply")
    ranked = sorted(zip(reply.p95s, report.NAMES))

    def chart(title, rows):
        n = len(rows[0].columns)
        entries = ((r.label, dict(zip(report.NAMES, r.columns)), report.p95) for r in rows)
        return table(title, entries, n)

    def summary(rows, *, compact=False):
        missing = sum(row.winner == "Incomplete" for row in rows)
        wins = sum(row.winner == report.RV for row in rows)
        if compact:
            return f"{wins}/{len(rows) - missing} p95 wins"
        note = f" ({missing} additional rows had missing samples)" if missing else ""
        return f"**{wins} of {len(rows)-missing} complete p95 timings**{note}"

    values = ", ".join(f"**{name} {value:.2f} ms**" for value, name in ranked)
    n = cfg["idle_rounds"] * cfg["runs"]
    return "\n".join([
        HTTP_START,
        "Each row ranks TachyonVM v0.1.0, BloodVM v0.1.0 and Firecracker v1.19.0 by p95 in milliseconds. "
        "CPU time is shown separately from the latency score.", "",
        chart("Release · snapshots and restores", release_idle + release_cpu), "",
        "At maximum writes, elapsed time covers pause, save and resume. The guest gap is the longest "
        "interruption measured inside the VM.", "",
        chart("Release · busy guest", release_busy), "",
        "### Same-host HTTP comparison", "",
        "<details><summary>Earlier builds with three write rates, live pre-copy and Diff snapshots</summary>", "",
        f"Time from load request to first guest reply at p95, fastest first — {values}.", "",
        f"TachyonVM led on {summary(common)} across all three monitors. Each used the same x86-64 "
        f"Linux KVM host, one vCPU, 512 MiB of guest RAM, warm tmpfs storage and the Firecracker HTTP API over a Unix socket. "
        f"The controller launched a new process for each of {n} restores per monitor and sent the load request "
        "immediately after connecting. The monitors ran without root, effective Linux capabilities or userfaultfd access.", "",
        "Each row is sorted from fastest to slowest in milliseconds. The p95 is the time at or below which "
        "95% of the trials finished. CPU time includes helper threads and shutdown. It is excluded from the latency score.", "",
        chart("Snapshots and restores · p95", idle + cpu), "",
        f"Each write rate used {cfg['live_rounds']} fresh guests per mode. Full snapshot elapsed time includes "
        "pause, save and resume. The guest gap is the largest interruption reported by the guest clock. At 20 samples, p95 is the second-largest observation.", "",
        chart("Full snapshots · p95", full), "",
        f"<details><summary>Live pre-copy and Diff snapshots against BloodVM · {summary(diff, compact=True)}</summary>", "",
        f"TachyonVM led on {summary(diff)} in this separate comparison. Firecracker has no snapshot "
        "preparation endpoint. Elapsed time includes the running memory copy. The host pause window "
        "begins after that copy and is shown as a separate diagnostic. A dash indicates an incomplete row.", "",
        chart("Prepared snapshots · p95", diff), "", chart("Host pause window · p95", windows),
        "", "</details>", "",
        f"<details><summary>Repeat run after improving standby worker cleanup · {summary(repeat_idle, compact=True)}</summary>", "",
        f"TachyonVM led on {summary(repeat_idle)} in a second set of {n} fresh restores per monitor. "
        "The server at `1ab98b4` reaps a failed standby worker before configuration. The KVM worker, "
        "other monitors and guest binaries were unchanged. This repeat covers idle snapshots and "
        "restores only. Its samples are separate from the original run.", "",
        chart("Repeat run · p95", repeat_idle + repeat_cpu), "",
        "[Repeat report](results/linux/http-repeat.md) · [Repeat samples](results/linux/http-repeat.json)",
        "", "</details>", "",
        "[Medians, p95s and executable hashes](results/linux/http.md) · [Raw samples](results/linux/http.json) · "
        "[Reproduce on x86 KVM](linux/README.md#compare-all-three-http-apis)", "",
        "The comparison uses TachyonVM `e7e6ada`, [BloodVM 0.1.0](https://github.com/Deepam02/bloodvm/releases/tag/v0.1.0) "
        "and [Firecracker 1.19.0](https://github.com/firecracker-microvm/firecracker/releases/tag/v1.19.0). "
        "These timings describe local microVM operations. Hosted sandbox provisioning also includes scheduling, "
        "networking and application startup.", "", "</details>", HTTP_END])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write", action="store_true", help="replace only the ranked tables in README.md")
    args = parser.parse_args()
    path = ROOT / "README.md"
    text = path.read_text()
    start = text.index(START)
    end = text.index(END, start) + len(END)
    updated = text[:start] + render() + text[end:]
    start = updated.index(FC_START)
    end = updated.index(FC_END, start) + len(FC_END)
    release = read("http-release")
    updated = updated[:start] + firecracker_summary(release) + updated[end:]
    start = updated.index(HTTP_START)
    end = updated.index(HTTP_END, start) + len(HTTP_END)
    updated = updated[:start] + http_rankings(read("http"), read("http-repeat"), release) + updated[end:]
    start = updated.index(BOX_START)
    end = updated.index(BOX_END, start) + len(BOX_END)
    updated = updated[:start] + bloodbox_rankings(read("bloodbox")) + updated[end:]
    if args.write:
        path.write_text(updated)
    elif updated != text:
        sys.exit("Stale tables. Run python3 -B scripts/rankings.py --write")
    else:
        print("Rankings agree with the archived trials.")
