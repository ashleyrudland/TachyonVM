#!/usr/bin/env python3
"""Validate and summarize comparable Linux/KVM benchmark rounds."""
import argparse
from collections import Counter
import json
import math
from pathlib import Path
from statistics import median_high as median

RV, BV, FC = "TachyonVM", "BloodVM", "Firecracker"
PREPARED = "BloodVM prepared"
NAMES = (RV, BV, FC)
MODES = (RV, PREPARED, BV, FC)
RATES = ("0", "5", "-1")
RESTORE = {"kvm-lazy": "KVM lazy", "demand": "userfaultfd demand", "eager": "eager"}
SAVES = (("snapshot_ms", "New snapshot"), ("overwrite_ms", "Overwrite"))
COMMANDS = (("answer", "Load acknowledgement"), ("p", "Load to guest reply"),
            ("launch_answer", "Launch to load acknowledgement"), ("launch_p", "Launch to guest reply"),
            ("s", "800 scattered accesses"), ("w", "Write 16 MiB of old memory"),
            ("f", "First write to 256 MiB of free memory"))
# This executable predates the live_preparation metadata and could only copy on request.
ON_DEMAND_SHA = "d5f2db00f86670603830bf1334e706f844fd0e7852201b03efbbc376cf09e83b"


def live_preparation(doc):
    mode = doc.get("live_preparation")
    if doc["environment"].get("binaries_sha256", {}).get("tachyonvm") == ON_DEMAND_SHA:
        require(mode in (None, "on-demand"), "Incorrect preparation for the on-demand release")
        return "on-demand"
    require(mode in (None, "background", "on-demand", "fork"), "Unknown live preparation")
    return mode


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def publication_group(doc, *, legacy=False):
    """Only explicitly grouped archives may omit the original host records."""
    env = doc.get("environment", {})
    if "publication_group" not in doc:
        require("publication_group" not in env and "userfaultfd_access" not in env
                and "non_root" not in env.get("credentials", {}), "Missing publication group")
        return None
    group = doc["publication_group"]
    require(isinstance(group, str) and group.strip(), "Invalid publication group")
    contexts = []
    if "environment" in doc:
        require(env.get("publication_group") == group, "Mismatched publication group")
        # Schema 1 comparisons predate credential and userfaultfd records.
        if legacy and "credentials" not in env and "process_credentials" not in doc:
            return group
        require(type(env.get("userfaultfd_access")) is bool, "Missing userfaultfd access status")
        contexts.append(env.get("credentials", {}))
    records = doc.get("process_credentials")
    require(records and all(records.values()), "Missing published process credentials")
    for entries in records.values():
        for entry in entries:
            require(type(entry["instances"]) is int and entry["instances"] > 0, "Invalid process count")
            contexts.append(entry["credentials"])
    require(all(set(c) == {"non_root", "effective_capabilities"} and c["non_root"] is True
                and c["effective_capabilities"] is False for c in contexts),
            "Unexpected published credentials")
    return group


def series_platform(env, *, arch=True):
    if "publication_group" in env:
        return f"Linux KVM · {env['filesystem']} · 1 vCPU · 512 MiB · anonymized host"
    machine = f"{env['arch']} · " if arch else ""
    return f"{env['cpu']} · Linux {env['kernel']} · {machine}{env['filesystem']} · 1 vCPU · 512 MiB"


def privilege_note(env):
    if "publication_group" in env:
        return "without root or effective capabilities"
    cred = env["credentials"]
    return f"with effective UID {cred['euid']} and CapEff `{cred['cap_eff']}`"


def platform_label(env):
    host = ("Linux KVM" if "publication_group" in env else
            f"{env['cpu']} · {env['arch']} · Linux {env['kernel']}")
    return f"{host} · {env['filesystem']} · {env['vcpus']} vCPU · {env['mib']} MiB"


def p95(samples):
    """Nearest rank, with one-based rank ceil(0.95 * n)."""
    return sorted(samples)[(95 * len(samples) + 99) // 100 - 1]


def valid_gap(x):
    # The guest reports integer microseconds, and only at or above 500 us.
    return math.isfinite(x) and (x == 0 or x >= 0.5)


def validate_probes(live):
    require(live["probe_source"] == "last_timed_save", "Expected a restore of the timed save")
    attempts = live["clock_probes"]
    target, tries = 25, 0
    for item in attempts:
        tries += 1
        held, elapsed = item["held_ms"], item["elapsed_ms"]
        require(target and tries <= 3 and item["target_ms"] == target
                and target - 0.5 <= held <= elapsed and math.isfinite(elapsed), "Invalid pause probe window")
        require(all(g >= 0.5 and math.isfinite(g) for g in item["gaps_ms"]), "Invalid guest gap")
        match = next((g for g in item["gaps_ms"] if held - 5 <= g <= elapsed + 20), None)
        require(match == item["matched_ms"], "Guest clock probe does not match host pause")
        if match is not None:
            target, tries = (55 if target == 25 else None), 0
    require(target is None and live["probe_ms"] == attempts[-1]["matched_ms"],
            "Incomplete guest clock probes")


def validate(report, environment):
    publication_group(report, legacy=report.get("schema", 1) == 1)
    require(report["environment"] == environment, "Host, binaries, filesystem or guests differ")
    require(environment["backend"] == "KVM", "Expected KVM data")
    runs, checks = report["runs"], report["checks"]
    require(runs > 0 and checks > 0 and report["rounds"], "No trials or verification checks")
    current = report.get("schema", 1) >= 2
    if current:
        for name in NAMES:
            # Idle boot + N restores, and two boots per rate and live mode.
            expected = len(report["rounds"]) * (runs + 1 + (12 if name == BV else 6))
            records = report["process_credentials"][name]
            require(sum(r["instances"] for r in records) == expected, f"Missing {name} credentials")

    def samples(t, gap=False):
        require(len(t) == runs and all(valid_gap(x) if gap else math.isfinite(x) and x > 0 for x in t),
                "Invalid timing samples")

    for data in report["rounds"]:
        for name in NAMES:
            result = data["snapshots"][name]
            samples(result["snapshot_ms"])
            samples(result["overwrite_ms"])
            require(result["allocated_bytes"] > 0 and result["fresh_allocated_bytes"] > 0,
                    "Empty snapshot")
            t = result["restore_us"]
            for key in ("answer", "p", "s", "w", "f"):
                samples(t[key])
            if current:
                for key in ("launch_answer", "launch_p", "sleep_before_p"):
                    samples(t[key])
                for i in range(runs):
                    overhead = t["launch_answer"][i] - t["answer"][i]
                    require(t["answer"][i] <= t["p"][i] and overhead > 0
                            and math.isclose(overhead, t["launch_p"][i] - t["p"][i], abs_tol=0.001),
                            "Inconsistent process launch timing")
        rv = data["snapshots"][RV]
        require(rv["verified_idle_snapshot"], "Missing idle RAM verification")
        if current or "restore_modes" in rv:
            require(len(rv["restore_modes"]) == runs and all(m in RESTORE for m in rv["restore_modes"]),
                    "Missing or invalid restore mode")
        for rate in RATES:
            for mode in MODES:
                live = data["live"][rate][mode]
                samples(live["gap_ms"], gap=True)
                samples(live["total_ms"])
                require(valid_gap(live["first_gap_ms"]) and valid_gap(live["quiet_gap_ms"])
                        and math.isfinite(live["first_total_ms"]) and live["first_total_ms"] > 0,
                        "Invalid first or quiet timing")
                if current:
                    validate_probes(live)
                    require(live["restore_mode"] in (RESTORE if mode == RV else ("file",)),
                            "Unknown busy restore mode")
                else:
                    require(live["probe_ms"] >= 20, "Missing guest clock probe")
                if mode in (RV, PREPARED):
                    counts = live["changed_4k_pages"]
                    require(len(counts) == checks and all(0 <= x <= 512 * 256 for x in counts),
                            "Missing live snapshot verification")
                    require(rate == "0" or any(counts), "No changes in busy guest validation")


def host_notes(reports, rounds, env):
    if "credentials" not in env:
        return []
    records = [record for r in reports for name in NAMES for record in r["process_credentials"][name]]
    if "publication_group" in env:
        access = "available" if env["userfaultfd_access"] else "unavailable"
        return [f"The archive records the controller and {sum(x['instances'] for x in records)} "
                f"monitor processes running {privilege_note(env)}. Userfaultfd was {access}. "
                "Host configuration and load averages were omitted.", ""]
    contexts = [env["credentials"]] + [x["credentials"] for x in records]
    uids = ", ".join(map(str, sorted({c["euid"] for c in contexts})))
    caps = ", ".join(sorted({c["cap_eff"] for c in contexts}))
    ordinary = all(c["euid"] != 0 and int(c["cap_eff"], 16) == 0 for c in contexts)
    node = env["userfaultfd"]
    device = "absent"
    if node["present"]:
        acl = {True: "present", False: "absent", None: "unknown"}[node["access_acl"]]
        rw = ("r" if node["readable"] else "-") + ("w" if node["writable"] else "-")
        device = f"mode {node['mode']}, access ACL {acl}, effective access `{rw}`"
    conditions = [r[k] for r in rounds for k in ("host_before", "host_after")]
    loads = [c["load_average"][0] for c in conditions]
    return [
        f"The controller and {sum(x['instances'] for x in records)} monitor processes "
        f"{'ran without root or effective capabilities' if ordinary else 'included privileged execution'} "
        f"(effective UID {uids}, CapEff `{caps}`). The controller saw "
        f"`/dev/userfaultfd` {device} and `vm.unprivileged_userfaultfd` "
        f"set to `{node['unprivileged_sysctl'] if node['unprivileged_sysctl'] is not None else 'unknown'}`.", "",
        f"The host provided {env['host_logical_cpus']} logical CPUs, "
        f"{env['host_mem_kib'] / 2**20:.2f} GiB of RAM and {env['host_page_bytes'] // 1024} KiB pages. "
        f"One-minute load averages at round boundaries ranged from {min(loads):.2f} to {max(loads):.2f}.", "",
    ]


def timing_score(rows):
    """Score the actual timing rows before rounding, including both live BloodVM modes."""
    lines = ["## Timing score", "",
             "Each timing row counts once. A win requires a strictly lower unrounded time than "
             "every alternative, including both BloodVM modes for live saves. Ties count against "
             "the win rate. A missing sample in any column excludes that row. Storage sizes and "
             "no-snapshot controls are outside the score. With one repeat per guest, second and "
             "later elapsed count only once. Several rows summarize the same trials.", "",
             "| Statistic | Wins | Complete rows | Incomplete rows | Win rate |",
             "| --- | ---: | ---: | ---: | ---: |"]
    for label, stat in (("Upper median", median), ("p95", p95), ("Maximum", max), ("All", None)):
        group = [values for fn, values in rows if stat is None or fn is stat]
        complete = [v for v in group if None not in v]
        wins = sum(v[0] < min(v[1:]) for v in complete)
        rate = f"{wins / len(complete):.1%}" if complete else "—"
        lines.append(f"| {label} | {wins} | {len(complete)} | {len(group)-len(complete)} | {rate} |")
    return lines + [""]


def render(reports, *, score=False):
    env = reports[0]["environment"]
    preparation = live_preparation(reports[0])
    require(all(live_preparation(r) == preparation for r in reports),
            "Keep live preparation modes in separate reports")
    for report in reports:
        validate(report, env)
    rounds = [r for doc in reports for r in doc["rounds"]]
    runs = sum(len(r["rounds"]) * r["runs"] for r in reports)
    current = reports[0].get("schema", 1) >= 2
    modes = Counter(m for r in rounds for m in r["snapshots"][RV].get("restore_modes", []))
    require(len(modes) <= 1, "Keep different restore modes in separate reports")
    rounds_label = "round" if len(rounds) == 1 else "rounds"
    sample_label = "sample" if runs == 1 else "samples"
    live_tail_note = ""
    if len(rounds) >= 20:
        rank = (95 * len(rounds) + 99) // 100
        live_tail_note = f"First and second live save p95s use rank {rank} of {len(rounds)} rounds. "
        if runs == len(rounds):
            live_tail_note += "With one repeat per guest, second and later elapsed use the same samples. "
    archived = "publication_group" in env
    lines = [
        "# Linux KVM snapshot comparison", "",
        platform_label(env), "",
        f"{env['versions']['bloodvm']} · {env['versions']['firecracker']}", "",
        *host_notes(reports, rounds, env),
        ("" if archived else f"Transparent huge pages were set to `{env['thp']}`. ") +
        "Each monitor used the same guest "
        f"images for {len(rounds)} {rounds_label} and {runs} timed {sample_label} per workload. "
        "Tables use the upper median unless marked p95 or worst. The p95 rows use nearest rank "
        f"({(95 * runs + 99) // 100} of {runs} pooled samples per monitor). "
        "First and second live saves and allocations have one sample per round. "
        f"{live_tail_note}Lower is better for times and sizes.", "",
        (f"TachyonVM used {RESTORE[next(iter(modes))]} restore. " if modes else "") +
        ("" if archived else "All monitors shared the same host CPU pool. ") +
        "Timings include the controller round trip.", "",
        "## Full snapshot and restore", "",
        "| Measure | TachyonVM | BloodVM | Firecracker | BloodVM ÷ TachyonVM | Firecracker ÷ TachyonVM |",
        "| --- | ---: | ---: | ---: | ---: | ---: |",
    ]
    losses = {BV: [], FC: []}
    timings = []

    def row(label, sample, divisor=1, unit="ms", aggregate=median):
        values = [aggregate([x for r in rounds for x in sample(r["snapshots"][name])]) / divisor
                  for name in NAMES]
        if unit == "ms":
            timings.append((aggregate, values))
        cells = [f"{x:.3f} {unit}" for x in values] + [f"{x / values[0]:.2f}×" for x in values[1:]]
        lines.append(f"| {label} | " + " | ".join(cells) + " |")
        for name, other in zip(NAMES[1:], values[1:]):
            if other < values[0]:
                losses[name].append(label[0].lower() + label[1:])

    for key, label in SAVES:
        row(label, lambda s: s[key])
        row(label + " p95", lambda s: s[key], aggregate=p95)
    row("Fresh allocation", lambda s: [s["fresh_allocated_bytes"]], 2**20, "MiB")
    row("Allocation after overwrite", lambda s: [s["allocated_bytes"]], 2**20, "MiB")
    row("Overwrite including separate state", lambda s: [s["allocated_bytes"] + s["state_allocated_bytes"]],
        2**20, "MiB")
    for key, label in COMMANDS:
        if key.startswith("launch_"):
            if not current:
                continue
            label = "Process " + label.lower()
        row(label, lambda s: s["restore_us"][key], 1000)
        row(label + " p95", lambda s: s["restore_us"][key], 1000, aggregate=p95)

    lines.extend(["", "Allocation uses filesystem blocks. BloodVM and Firecracker keep CPU and "
                  "device state separately. Every restore starts a fresh process with a warm file cache. "
                  "The acknowledgement and guest response overlap. The controller waits 5 ms before "
                  "each guest command.", ""])
    if current:
        lines.extend(["The load rows start at the restore request. The process launch rows start "
                      "immediately before launching the monitor, include connection and initialization, "
                      "and subtract only the measured sleep before the first command.", ""])
    for name, items in losses.items():
        if items:
            lines.extend([f"{name} had lower values for " + ", ".join(items) + ".", ""])

    lines.extend(["## Busy guest", "",
                  "The guest fills 200 MiB and writes within 64 MiB. It reports clock gaps of at least "
                  "0.500 ms. An unreported gap could be &lt;0.500 ms or its serial line could be lost. "
                  "The raw zero is a missing-report marker. Counts in parentheses show received samples "
                  "out of all trials when coverage is incomplete. A pause p95 requires every report. "
                  "First pause covers the first save per "
                  "round. Later pauses exclude that save. Worst overall includes every save. "
                  "Elapsed time includes finishing the save. Second elapsed "
                  "uses the second save of each round. Later elapsed includes every save after the first. All times are "
                  "in milliseconds.", "",
                  "| Writes/ms | Measure | TachyonVM | BloodVM prepared | BloodVM Full | Firecracker Full | Lower than TachyonVM |",
                  "| ---: | --- | ---: | ---: | ---: | ---: | --- |"])
    for rate in RATES:
        label = "Unlimited" if rate == "-1" else rate
        for key, title, aggregate in (
                ("first_gap_ms", "First pause", median), ("first_gap_ms", "First pause p95", p95),
                ("gap_ms", "Later pause", median), ("gap_ms", "Later pause p95", p95),
                ("gap_ms", "Worst later pause", max), ("all_gaps", "Worst overall pause", max),
                ("first_total_ms", "First elapsed", median), ("first_total_ms", "First elapsed p95", p95),
                ("second_total_ms", "Second elapsed", median), ("second_total_ms", "Second elapsed p95", p95),
                ("total_ms", "Later elapsed", median), ("total_ms", "Later elapsed p95", p95),
                ("quiet_gap_ms", "Without snapshot", median)):
            if aggregate is p95 and key in ("first_gap_ms", "first_total_ms", "second_total_ms") and len(rounds) < 20:
                continue
            cells, values = [], []
            for mode in MODES:
                pool = []
                for r in rounds:
                    live = r["live"][rate][mode]
                    if key == "all_gaps":
                        x = [live["first_gap_ms"], *live["gap_ms"]]
                    elif key == "second_total_ms":
                        x = live["total_ms"][0]
                    else:
                        x = live[key]
                    pool.extend(x if isinstance(x, list) else [x])
                missing = pool.count(0)
                value = None if missing and aggregate is p95 else aggregate(pool)
                cell = f"{value:.3f}" if value else "Unreported"
                if missing:
                    cell += f" ({len(pool)-missing}/{len(pool)})"
                cells.append(cell)
                values.append(None if missing else value)
            # A guest with one repeat has identical second and later elapsed samples.
            if key != "quiet_gap_ms" and not (key == "second_total_ms" and runs == len(rounds)):
                timings.append((aggregate, values))
            faster = [name for name, v in zip(("Prepared", "Full", "Firecracker"), values[1:])
                      if v is not None and values[0] is not None and v < values[0]]
            comparison = ", ".join(faster) or "—"
            if None in values:
                comparison = "Incomplete"
            lines.append(f"| {label} | {title} | " + " | ".join(cells) + f" | {comparison} |")

    if score:
        position = lines.index("## Full snapshot and restore")
        lines[position:position] = timing_score(timings)
    if preparation == "background":
        lines.extend(["", "TachyonVM starts a RAM mirror and caches block layouts after the guest ready "
                      "signal. The first elapsed time starts at the save request and excludes earlier "
                      "background work. Each save writes, syncs and publishes a full independent checkpoint."])
    elif preparation == "on-demand":
        lines.extend(["", "TachyonVM starts copying RAM on the first live save request."])
    lines.extend(["", "BloodVM prepared copies memory while the guest runs and finishes with a "
                  "differential save to the same file. The Full modes pause for the entire save. "
                  "Comparisons with missing reports are marked incomplete. The upper median ranks "
                  "missing reports first, as in the upstream benchmark. TachyonVM uses a control pipe. "
                  "The other monitors use HTTP over Unix sockets.", "", "## Verification", ""])
    for mode in (RV, PREPARED):
        counts = [n for r in rounds for rate in RATES for n in r["live"][rate][mode]["changed_4k_pages"]]
        lines.append(f"- {mode} passed {len(counts)} full-memory checks. The running guests changed "
                     f"{sum(counts):,} 4 KiB pages across these checks.")
    noun = "checkpoint" if len(rounds) == 1 else "checkpoints"
    probes = [r["live"][rate][mode] for r in rounds for rate in RATES for mode in MODES]
    lines.append(f"- {len(rounds)} paused TachyonVM {noun} passed verification.")
    if current:
        busy_modes = Counter(r["live"][rate][RV]["restore_mode"] for r in rounds for rate in RATES)
        lines.append("- TachyonVM busy restores used " +
                     ", ".join(f"{RESTORE[m]} ({n})" for m, n in busy_modes.items()) + ".")
        lines.append(f"- All {len(probes)} busy guests restored the last timed save in a fresh process "
                     "and reported both independent control pauses of 25 and 55 ms.")
        retries = sum(len(x["clock_probes"]) - 2 for x in probes)
    else:
        lines.append(f"- All {len(probes)} restored busy guests reported a deliberately induced pause.")
        retries = sum(len(x.get("probe_attempts_ms", [x["probe_ms"]])) - 1 for x in probes)
    retry_label = "attempt" if retries == 1 else "attempts"
    lines.append(f"- The untimed pause probes needed {retries} additional {retry_label}. "
                 "Timed samples were never retried.")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="+", type=Path, help="raw JSON from linux/bench.py")
    parser.add_argument("--output", type=Path, help="write Markdown here instead of stdout")
    parser.add_argument("--score", action="store_true", help="include the head-to-head timing score")
    args = parser.parse_args()
    try:
        text = render([json.loads(p.read_text()) for p in args.files], score=args.score)
    except (KeyError, ValueError, TypeError, OSError, IndexError) as e:
        parser.error(f"Invalid or incompatible results: {e}")
    if args.output:
        args.output.write_text(text)
    else:
        print(text, end="")


if __name__ == "__main__":
    main()
