#!/usr/bin/env python3
"""Validate and summarize raw three-way HTTP trials without booting a guest."""
import argparse
from dataclasses import dataclass
import json
import math
from pathlib import Path
import re
from statistics import median_high

if __package__:
    from .report import RV, BV, FC, NAMES, p95, require
else:
    from report import RV, BV, FC, NAMES, p95, require

PREPARED = (RV + " prepared", BV + " prepared")
DIGESTS = ("tachyonvm-api", "tachyonvm-api-worker", "bloodvm", "firecracker",
           "Image", "restored.cpio", "busy.cpio")
LOAD = {"ready": "API socket ready", "answer": "Load acknowledgement", "p": "First guest reply",
        "launch_answer": "Launch to load acknowledgement", "launch_p": "Launch to first guest reply",
        "s": "800 scattered accesses", "w": "Write 16 MiB of used memory",
        "f": "Write 256 MiB of free memory", "cpu_ms": "Restore sequence CPU"}


def number(value):
    return type(value) in (int, float) and math.isfinite(value) and value > 0


def rotate(names, step):
    i = step % len(names)
    return list(names[i:] + names[:i])


def validate(doc):
    cfg = doc["config"]
    require(doc["schema"] == 1 and cfg["vcpus"] == 1 and cfg["mib"] == 512,
            "Unsupported HTTP trial configuration")
    require(all(type(cfg[k]) is int and cfg[k] >= 0 for k in
                ("idle_rounds", "live_rounds", "runs", "repeats")), "Invalid trial count")
    idle, busy, runs, repeats = (cfg[k] for k in ("idle_rounds", "live_rounds", "runs", "repeats"))
    rates, prepared = cfg["rates"], cfg["prepared"]
    require((idle or busy) and runs and repeats and rates, "No trials")
    require(re.fullmatch(r"[A-Za-z0-9._-]+", cfg["filesystem"]), "Invalid filesystem type")
    require(type(prepared) is bool and len(rates) == len(set(rates))
            and all(type(r) is int and r in (0, 5, -1) for r in rates), "Unexpected live modes")
    require(len(doc["idle"]) == idle and len(doc["live"]) == busy * len(rates), "Incomplete rounds")
    require(all(re.fullmatch("[a-f0-9]{64}", doc["sha256"][name]) for name in DIGESTS),
            "Missing or malformed SHA-256 digest")
    priv = doc["privileges"]
    require(priv["non_root"] is True and priv["effective_capabilities"] is False
            and priv["userfaultfd_access"] is False, "Expected an unprivileged benchmark")
    for name in (*NAMES, RV + " worker"):
        count = idle * (runs + 1) + busy * len(rates) * 2 * (2 if prepared and name != FC else 1)
        actual = priv["verified_processes"][name]
        require(type(actual) is int and actual == count, f"Missing privilege checks for {name}")

    for i, trial in enumerate(doc["idle"]):
        order = rotate(NAMES, i)
        require(trial["order"] == order and set(trial["monitors"]) == set(NAMES)
                and trial["restore_order"] == [rotate(order, j) for j in range(runs)],
                "Unexpected idle order")
        for result in trial["monitors"].values():
            require(result["allocated_bytes"] > 0 and len(result["restore"]) == runs,
                    "Incomplete snapshot or restore")
            for key in ("fresh_ms", "overwrite_ms"):
                require(len(result[key]) == runs and all(map(number, result[key])), "Invalid snapshot times")
            for row in result["restore"]:
                require(all(number(row[k]) for k in LOAD) and row["answer"] <= row["p"]
                        and row["launch_to_request"] >= row["ready"]
                        and all(math.isclose(row["launch_" + k], row["launch_to_request"] + row[k], abs_tol=1e-6)
                                for k in ("answer", "p")), "Inconsistent restore timings")

    modes = NAMES + PREPARED if prepared else NAMES
    for index, trial in enumerate(doc["live"]):
        i, j = divmod(index, len(rates))
        require(trial["rate"] == rates[j] and trial["order"] == rotate(modes, i + j)
                and set(trial["monitors"]) == set(modes), "Unexpected live order or workload")
        for name, result in trial["monitors"].items():
            require(len(result["saves"]) == repeats + 1 and result["allocated_bytes"] > 0
                    and number(result["probe_ms"]) and result["probe_ms"] >= 20,
                    "Incomplete busy guest saves or restore probe")
            for row in result["saves"]:
                gap, pause, elapsed = row["gap_ms"], row["paused_ms"], row["total_ms"]
                require(gap is None or (number(gap) and gap >= 0.5), "Invalid guest gap")
                require(number(pause) and number(elapsed) and pause <= elapsed
                        and (name in PREPARED or pause == elapsed), "Inconsistent save times")


@dataclass
class Row:
    label: str
    # Each column contains one sample per expected observation. A missing
    # serial report is explicitly null, and cannot be ranked as a zero.
    columns: list

    @property
    def p95s(self):
        return [None if None in samples else p95(samples) for samples in self.columns]

    @property
    def winner(self):
        times = self.p95s
        if None in times:
            return "Incomplete"
        best = min(times)
        return NAMES[times.index(best)] if times.count(best) == 1 else "Tie"

    def markdown(self):
        values = []
        for samples, tail in zip(self.columns, self.p95s):
            if tail is None:
                values.append(f"Missing ({len(samples) - samples.count(None)}/{len(samples)} reported)")
            else:
                values.append(f"{median_high(samples):.3f} / {tail:.3f}")
        return "| " + " | ".join([self.label, str(len(self.columns[0])), *values, self.winner]) + " |"

    def brief(self):
        times = self.p95s
        values = [f"{x:9.3f}" if x is not None else "  missing" for x in times]
        ratios = [f"{x/times[0]:6.3f}x" if x is not None and times[0] is not None else "      —"
                  for x in times[1:]]
        return f"{self.label:<34} " + " ".join([*values, *ratios, self.winner])


def groups(doc):
    """Keep the two-way prepared API out of the three-way Full totals."""
    if doc["idle"]:
        def idle(name):
            return (r["monitors"][name] for r in doc["idle"])

        rows = [Row(label, [[v for m in idle(n) for v in m[key]] for n in NAMES])
                for key, label in (("fresh_ms", "Fresh Full snapshot"), ("overwrite_ms", "Overwrite Full snapshot"))]
        for key, label in LOAD.items():
            rows.append(Row(label, [[r[key] for m in idle(n) for r in m["restore"]] for n in NAMES]))
        yield "Idle snapshots and fresh restores", rows[:-1]
        yield "Process CPU", rows[-1:]

    if not doc["live"]:
        return
    for names, title in ((NAMES, "Busy guest with Full snapshots"),
                         (PREPARED, "Busy guest with preparation and Diff")):
        if names == PREPARED and not doc["config"]["prepared"]:
            continue
        rows, windows = [], []
        for rate in doc["config"]["rates"]:
            workload = "Max" if rate == -1 else f"{rate} writes/ms"
            live = [trial["monitors"] for trial in doc["live"] if trial["rate"] == rate]
            for which, part in (("first", slice(0, 1)), ("repeat", slice(1, None))):
                for key, label in (("gap_ms", "guest gap"), ("total_ms", "elapsed")):
                    rows.append(Row(f"{workload}, {which} {label}",
                                    [[s[key] for m in live for s in m[n]["saves"][part]] for n in names]))
                if names == PREPARED:
                    windows.append(Row(f"{workload}, {which} pause to resume",
                                       [[s["paused_ms"] for m in live for s in m[n]["saves"][part]] for n in names]))
        yield title, rows
        if windows:
            yield "Prepared pause requests", windows


def score(rows):
    wins = sum(r.winner == RV for r in rows)
    missing = sum(r.winner == "Incomplete" for r in rows)
    return f"{wins}/{len(rows) - missing} complete p95 rows won, {missing} incomplete"


def render(doc, brief=False):
    validate(doc)
    cfg = doc["config"]
    sections = list(groups(doc))
    three = [r for title, rows in sections if title != "Process CPU" and len(rows[0].columns) == 3 for r in rows]
    two = [r for title, rows in sections if title.startswith("Busy") and len(rows[0].columns) == 2 for r in rows]
    lines = [] if brief else ["# Three-way HTTP benchmark on Linux KVM", ""]
    lines.append("TachyonVM against BloodVM and Firecracker — " + score(three) + ".")
    if two:
        lines.append("TachyonVM against BloodVM with preparation and Diff — " + score(two) + ".")
    if brief:
        lines.append("p95 ms. Ratios are competitor / TachyonVM. Higher than 1 favors TachyonVM.")
    else:
        count = sum(doc["privileges"]["verified_processes"].values())
        lines += ["", f"All monitors used the same x86-64 Linux KVM host, {cfg['filesystem']} storage, one vCPU, "
                  f"512 MiB and HTTP over Unix sockets. The controller and {count} monitor and worker processes "
                  "ran without root or effective capabilities. The harness checked for disabled "
                  "vm.unprivileged_userfaultfd and no access to /dev/userfaultfd.", "",
                  "Cells show the **upper median / nearest-rank p95 in milliseconds**. N is the number of "
                  "attempts per monitor. A win requires a strictly lower unrounded p95 than every other monitor "
                  "in that comparison. Incomplete rows, CPU time and the additional host pause window are unscored. "
                  "Several measures share a trial, so these counts describe the rows in this run.", ""]
        if any(len(r.columns[0]) < 20 for _, rows in sections for r in rows):
            lines += ["For rows with fewer than 20 samples the p95 equals the sample maximum.", ""]

    for title, rows in sections:
        names = NAMES[:len(rows[0].columns)]
        if brief:
            lines += ["", title, f"{'Measure':<34} " + " ".join(f"{n:>9}" for n in names) +
                      " " + " ".join(f"{n + '/T':>7}" for n in ("B", "F")[:len(names) - 1])]
            lines.extend(row.brief() for row in rows)
            continue
        lines += ["## " + title, ""]
        if title.startswith("Idle"):
            lines += [f"Each monitor ran {cfg['idle_rounds']} idle rounds with {cfg['runs']} saves of each kind "
                      "and as many fresh-process restores per round. The harness rotated the order. The load "
                      "clock starts just before the queued serial ping and HTTP load request, sent immediately "
                      "after connecting. Socket readiness means the client connected. The first guest reply "
                      "clock stops once the client has both the HTTP 204 and the guest's serial reply. Launch "
                      "rows include the entire interval from process creation. The three "
                      "memory operations are timed individually, with 5 ms between guest commands.", ""]
        elif title.startswith("Process"):
            lines += ["CPU milliseconds cover startup, the complete restore workload and shutdown, "
                      "including reaped worker processes. They exclude the client.", ""]
        elif len(names) == 3:
            lines += [f"Each write rate used {cfg['live_rounds']} fresh guests per mode. The guest fills 200 MiB "
                      "and writes within 64 MiB. Max means unlimited writes. First covers each guest’s first save. "
                      f"Repeat pools the next {cfg['repeats']} per guest. Elapsed time runs from pause request to "
                      "resume acknowledgement. The guest gap is the largest clock gap reported since the previous "
                      "serial drain through 100 ms after resume. This can include removing a prior image, which "
                      "is outside the elapsed timer. The guest reports only gaps of at least 0.500 ms. "
                      "A shorter gap or lost serial report leaves a missing sample. The harness checks a "
                      "restored guest separately after the timed saves.", ""]
        elif title.startswith("Prepared"):
            lines += ["The host clock runs from the pause request through the resume acknowledgement, excluding "
                      "preparation. This overlaps elapsed time. For Full saves this window equals elapsed time.", ""]
        else:
            lines += ["Firecracker lacks this preparation API. Elapsed time includes the running pre-copy, "
                      "pause, Diff completion and resume. Guest gaps use the same reporting threshold as Full.", ""]
        lines += ["| Measure | N | " + " | ".join(names) + " | Lowest p95 |",
                  "|---|---:|" + "---:|" * len(names) + "---|"]
        lines.extend(row.markdown() for row in rows)
        lines.append("")
    if not brief:
        lines += ["## Executables and guest assets", "", "| File | SHA-256 |", "|---|---|"]
        lines.extend(f"| {key} | {doc['sha256'][key]} |" for key in DIGESTS)
    return "\n".join(lines).rstrip() + "\n"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    outputs = parser.add_mutually_exclusive_group()
    outputs.add_argument("--output", type=Path)
    outputs.add_argument("--check", type=Path)
    outputs.add_argument("--brief", action="store_true")
    args = parser.parse_args(argv)
    try:
        report = render(json.loads(args.input.read_text()), args.brief)
        if args.check:
            require(args.check.read_text() == report, "Recorded report differs from the raw samples")
        elif args.output:
            require(args.output.resolve() != args.input.resolve(), "Refusing to replace raw samples")
            args.output.write_text(report)
        else:
            print(report, end="")
    except (ValueError, OSError, KeyError, TypeError) as err:
        parser.error(str(err))


if __name__ == "__main__":
    main()
