#!/usr/bin/env python3
"""Compare a prior TachyonVM-only run with the TachyonVM slice of a KVM comparison."""
import argparse
import json
import math
from pathlib import Path
import re
from statistics import median_high

if __package__:
    from . import report
else:
    import report

RV, require = report.RV, report.require


def validate(doc, prior):
    env, rounds = doc["environment"], doc["rounds"]
    require(doc["schema"] == 2, "Expected schema 2")
    require(doc.get("requested_rounds", len(rounds)) == len(rounds), "Unfinished benchmark")
    require(all(type(doc[k]) is int and doc[k] > 0 for k in ("runs", "checks")), "Invalid counts")
    require(re.fullmatch("[0-9a-f]{64}", env["binaries_sha256"]["tachyonvm"]), "Invalid binary hash")
    require(set(env["assets_sha256"]) == {"Image", "busy.cpio", "restored.cpio"} and
            all(re.fullmatch("[0-9a-f]{64}", x) for x in env["assets_sha256"].values()), "Invalid guest hashes")
    if prior:
        require(doc["scope"] == "prior-tachyonvm-only" and
                all(set(r["snapshots"]) == {RV} and all(set(v) == {RV} for v in r["live"].values())
                    for r in rounds), "Prior data must contain only TachyonVM")
        # Scope the existing schema, timing, credential, RAM and clock checks to one monitor.
        names, modes = report.NAMES, report.MODES
        try:
            report.NAMES = report.MODES = (RV,)
            report.validate(doc, env)
        finally:
            report.NAMES, report.MODES = names, modes
    else:
        report.validate(doc, env)
    records = doc["process_credentials"][RV]
    require(all(r["credentials"] == env["credentials"] and type(r["instances"]) is int
                and r["instances"] > 0 for r in records), "Unexpected TachyonVM credentials")
    loads, restore = [], set()
    for r in rounds:
        require(set(r["live"]) == set(report.RATES), "Different write rates")
        restore.update(r["snapshots"][RV]["restore_modes"])
        restore.update(r["live"][rate][RV]["restore_mode"] for rate in report.RATES)
        if "publication_group" not in env:
            loads.extend(r[k]["load_average"][0] for k in ("host_before", "host_after"))
    require(all(math.isfinite(x) and x >= 0 for x in loads), "Invalid host load")
    require(len(restore) == 1, "Mixed restore modes")
    return restore.pop(), (f"{min(loads):.2f}–{max(loads):.2f}" if loads else None)


def snapshot_times(doc, name):
    """Yield all timed save and restore operations in milliseconds."""
    snapshots = [r["snapshots"][name] for r in doc["rounds"]]
    for key, label in report.SAVES:
        yield label, [x for s in snapshots for x in s[key]]
    for key, label in report.COMMANDS:
        yield label, [x / 1000 for s in snapshots for x in s["restore_us"][key]]


def metrics(doc):
    """Yield pooled raw samples. Keep each round's first and second save identifiable."""
    for label, times in snapshot_times(doc, RV):
        yield label, times, median_high
        yield label + " p95", times, report.p95
    for rate in report.RATES:
        live = [r["live"][rate][RV] for r in doc["rounds"]]
        title = ("Unlimited" if rate == "-1" else rate + " writes/ms") + " · "
        first = [s["first_gap_ms"] for s in live]
        later = [x for s in live for x in s["gap_ms"]]
        elapsed = [x for s in live for x in s["total_ms"]]
        yield title + "First elapsed", [s["first_total_ms"] for s in live], median_high
        yield title + "Second elapsed", [s["total_ms"][0] for s in live], median_high
        yield title + "Repeat elapsed", elapsed, median_high
        yield title + "Repeat elapsed p95", elapsed, report.p95
        yield title + "First pause median", first, median_high
        yield title + "Repeat pause median", later, median_high
        yield title + "Repeat pause p95", later, report.p95
        yield title + "Worst first pause", first, max
        yield title + "Worst repeat pause", later, max
        yield title + "Worst overall pause", first + later, max


def allocations(doc):
    rounds = doc["rounds"]
    for key, title in (("fresh_allocated_bytes", "New snapshot"), ("allocated_bytes", "Overwrite")):
        yield title, [r["snapshots"][RV][key] for r in rounds]
    for rate in report.RATES:
        title = "Unlimited" if rate == "-1" else rate + " writes/ms"
        yield title, [r["live"][rate][RV]["allocated_bytes"] for r in rounds]


def timing_targets(doc):
    """Keep absolute and competitor targets separate from the prior-build verdict."""
    rounds = doc["rounds"]
    lines = ["## Competitor and pause targets", "",
             "| Snapshot and restore p95 (ms) | TachyonVM | BloodVM | Firecracker | Faster than both |",
             "| --- | ---: | ---: | ---: | --- |"]
    for row in zip(*(snapshot_times(doc, name) for name in report.NAMES)):
        label = row[0][0]
        values = [report.p95(xs) for _, xs in row]
        cells = " | ".join(f"{v:.3f}" for v in values)
        verdict = "PASS" if values[0] < min(values[1:]) else "FAIL"
        lines.append(f"| {label} | {cells} | {verdict} |")
    lines += ["", "| Maximum writes | Below 2 ms | Median (ms) | Worst (ms) | Every pause below 2 ms |",
              "| --- | ---: | ---: | ---: | --- |"]
    live = [r["live"]["-1"][RV] for r in rounds]
    for label, samples in (("First", [s["first_gap_ms"] for s in live]),
                           ("Repeat", [v for s in live for v in s["gap_ms"]])):
        count = sum(0 < x < 2 for x in samples)
        verdict = "FAIL" if max(samples) >= 2 else ("PASS" if all(samples) else "INCOMPLETE")
        cells = f"{median_high(samples):.3f} | {max(samples):.3f}" if all(samples) else "— | —"
        lines.append(f"| {label} | {count}/{len(samples)} | {cells} | {verdict} |")
    return lines + ["", "## Comparison with the previous executable", ""]


def render(prior, candidate):
    """Return Markdown and whether every comparison was complete and no worse."""
    old_mode, old_load = validate(prior, True)
    new_mode, new_load = validate(candidate, False)
    require(old_mode == new_mode, "Different restore modes")
    docs = prior, candidate
    env, other = (d["environment"] for d in docs)
    changed = sorted(k for k in (set(env) | set(other)) - {"versions", "binaries_sha256"}
                     if k not in env or k not in other or env[k] != other[k])
    require(not changed, "Different host, guest or benchmark conditions: " + ", ".join(changed))
    rounds, runs, checks = len(prior["rounds"]), prior["runs"], prior["checks"]
    require((rounds, runs, checks) == (len(candidate["rounds"]), candidate["runs"], candidate["checks"]),
            "Different rounds, runs or verification counts")
    hashes = [d["environment"]["binaries_sha256"]["tachyonvm"] for d in docs]
    preparation = [report.live_preparation(d) for d in docs]
    n = runs * rounds
    if "publication_group" in env:
        intro = ("The archived runs share a publication group, guest hashes and recorded privilege status. "
                 "Host configuration and load averages were omitted.")
        table = ["| Run | Live preparation | TachyonVM SHA-256 |", "| --- | --- | --- |",
                 *[f"| {name} | {mode or 'Unrecorded'} | `{sha}` |"
                   for name, mode, sha in zip(("Prior", "Candidate"), preparation, hashes)]]
    else:
        credentials, uffd = env["credentials"], env["userfaultfd"]
        intro = (f"Host affinity `{env['cpu_affinity']}`, {env['host_mem_kib'] / 2**20:.2f} GiB RAM, "
                 f"{env['host_page_bytes'] // 1024} KiB pages, THP `{env['thp']}`. "
                 f"Effective UID {credentials['euid']}, CapEff `{credentials['cap_eff']}`, "
                 f"unprivileged userfaultfd sysctl `{uffd['unprivileged_sysctl']}`, "
                 f"device read/write access `{uffd['readable'] and uffd['writable']}`.\n\n"
                 "Recorded host settings, credentials and guest hashes matched.")
        table = ["| Run | Started (UTC) | One-minute load range | Live preparation | TachyonVM SHA-256 |",
                 "| --- | --- | ---: | --- | --- |",
                 *[f"| {name} | {d['started_utc']} | {load} | {mode or 'Unrecorded'} | `{sha}` |"
                   for name, d, load, mode, sha in zip(("Prior", "Candidate"), docs, (old_load, new_load),
                                                       preparation, hashes)]]
    lines = [
        "# TachyonVM regression check", "",
        f"{report.platform_label(env)} · {report.RESTORE[old_mode]} restore", "",
        f"{intro} The prior binary ran alone. "
        "The candidate ran in the rotating three-monitor suite. These are separate runs, and host load can vary.", "",
        *table, "",
        f"Each binary completed {rounds} rounds × {runs} trials, plus one first live save per rate per round. "
        f"Each passed {rounds} idle and {3 * rounds * checks} live memory checks and both clock probes per busy restore. "
        "Rows show upper medians in milliseconds unless marked otherwise. "
        f"Nearest-rank p95 uses sample {(95 * n + 99) // 100} of {n}. "
        "Repeat includes the second save. Worst overall includes the first. "
        "Incomplete pause cells show the received/expected count. Medians and maxima use reported gaps. "
        "A pause p95 requires every report. "
        "The three-way table ranks missing reports first to match upstream. Neither report uses "
        "incomplete samples to declare a win. "
        "A missing report can mean a gap below 0.500 ms or a lost serial line.", "",
    ]
    if "background" in preparation:
        lines += ["Background preparation starts at guest readiness. The first elapsed time excludes "
                  "work completed before the request. On-demand preparation starts at the first live "
                  "save request. Measure these costs with `preparation.py` and `ondemand.py`.", ""]
    if hashes[0] == hashes[1]:
        lines += ["**Both runs used the same binary.**", ""]
    lines += timing_targets(candidate)
    lines += ["| Measure | Samples each | Prior | Candidate | Change | Result |",
              "| --- | ---: | ---: | ---: | ---: | --- |"]
    count = failures = incomplete = 0
    for (label, a, aggregate), (_, b, _) in zip(metrics(prior), metrics(candidate)):
        require(len(a) == len(b) > 0, "Unequal sample counts")
        values, cells = [], []
        for samples in (a, b):
            valid = [x for x in samples if x]
            complete = len(valid) == len(samples)
            value = aggregate(valid) if valid and (complete or aggregate is not report.p95) else None
            cell = "Unreported" if value is None else f"{value:.6f}"
            if not complete:
                cell += f" ({len(valid)}/{len(samples)})"
                value = None
            values.append(value)
            cells.append(cell)
        before, after = values
        if None in values:
            result, delta = "INCOMPLETE", "—"
            incomplete += 1
        else:
            result = "FAIL" if after > before else "PASS"
            failures += after > before
            delta = f"{(after - before) / before * 100:+.3f}%"
        count += 1
        lines.append(f"| {label} | {len(a)} | {cells[0]} | {cells[1]} | {delta} | {result} |")
    passed = failures == incomplete == 0
    lines += ["", f"**{'PASS' if passed else 'FAIL'}** · {count - failures - incomplete} no worse, "
              f"{failures} regression{'s' if failures != 1 else ''}, {incomplete} incomplete. "
              "Every timing must be complete and no higher "
              "than the prior value. No tolerance or significance threshold is applied.", "",
              "## Allocated storage", "",
              "Upper median of allocated bytes across rounds. Storage is excluded from the timing verdict.", "",
              "| Snapshot | Samples each | Prior | Candidate | Change (bytes) |",
              "| --- | ---: | ---: | ---: | ---: |"]
    for (label, a), (_, b) in zip(allocations(prior), allocations(candidate)):
        require(all(type(x) is int and x > 0 for x in a + b), "Invalid allocation")
        before, after = median_high(a), median_high(b)
        lines.append(f"| {label} | {rounds} | {before} | {after} | {after - before:+d} |")
    lines.append("")
    return "\n".join(lines), passed


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prior", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--output", type=Path, help="write Markdown here instead of stdout")
    args = parser.parse_args(argv)
    try:
        text, passed = render(*(json.loads(p.read_text()) for p in (args.prior, args.candidate)))
        if args.output:
            args.output.write_text(text)
        else:
            print(text, end="")
        return 0 if passed else 1
    except (KeyError, ValueError, TypeError, IndexError, OSError, OverflowError, AttributeError) as e:
        parser.error(f"Invalid or incompatible results: {e}")


if __name__ == "__main__":
    raise SystemExit(main())
