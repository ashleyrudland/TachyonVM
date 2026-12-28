#!/usr/bin/env python3
"""Synthetic same-host regression checks. No VM, network or benchmark files needed."""
import contextlib
from copy import deepcopy
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

if __package__:
    from . import prior, regression
else:
    import prior
    import regression

report = regression.report
RV = report.RV


def fixture(prior):
    names = modes = (RV,)
    if not prior:
        names, modes = report.NAMES, report.MODES
    creds = dict(euid=1001, cap_eff="0000", seccomp=0)
    env = dict(backend="KVM", cpu="test", arch="x86_64", kernel="test", filesystem="tmpfs",
               vcpus=1, mib=512, credentials=creds, versions={} if prior else {"bloodvm": "v0.1.0"},
               thp="madvise", cpu_affinity=[0, 1], host_mem_kib=8000000, host_page_bytes=4096,
               userfaultfd=dict(unprivileged_sysctl=0, readable=False, writable=False),
               assets_sha256={k: "a" * 64 for k in ("Image", "busy.cpio", "restored.cpio")},
               binaries_sha256={"tachyonvm": ("b" if prior else "c") * 64})
    records = {n: [dict(credentials=creds, instances=46 if n == report.BV else 34)] for n in names}
    raw = dict(schema=2, environment=env, started_utc="2026-12-27T12:00:00Z", process_credentials=records,
               runs=10, checks=1, rounds=[])
    if prior:
        raw.update(scope="prior-tachyonvm-only", requested_rounds=2)
    for i in range(2):
        answers = [1000 * (x + i * 10) for x in range(1, 11)]
        timings = dict(answer=answers, p=[22000] * 10, launch_answer=[x + 500 for x in answers],
                       launch_p=[22500] * 10, s=[100] * 10, w=[200] * 10, f=[300] * 10, sleep_before_p=[5000] * 10)
        idle = dict(snapshot_ms=[1] * 10, overwrite_ms=[2] * 10, allocated_bytes=4096, fresh_allocated_bytes=4096,
                    restore_us=timings, verified_idle_snapshot=True, restore_modes=["kvm-lazy"] * 10)
        pulses = [dict(target_ms=t, held_ms=t, elapsed_ms=t+1, gaps_ms=[t], matched_ms=t) for t in (25, 55)]
        busy = dict(changed_4k_pages=[5], first_gap_ms=8+i, gap_ms=[6] + [1] * 9, first_total_ms=30+i,
                    total_ms=[20+i] + [10] * 9, quiet_gap_ms=0, allocated_bytes=8192, probe_ms=55,
                    probe_source="last_timed_save", clock_probes=pulses)
        raw["rounds"].append(dict(snapshots={n: deepcopy(idle) for n in names},
                                  live={rate: {n: dict(deepcopy(busy), restore_mode="kvm-lazy" if n == RV else "file")
                                               for n in modes} for rate in report.RATES},
                                  host_before={"load_average": [0.1]}, host_after={"load_average": [0.3]}))
    return raw


def archive(doc, group="archive-a"):
    doc = deepcopy(doc)
    del doc["started_utc"]
    env = doc["environment"]
    for key in ("cpu", "arch", "kernel", "thp", "cpu_affinity", "host_mem_kib", "host_page_bytes", "userfaultfd"):
        del env[key]
    doc["publication_group"] = env["publication_group"] = group
    env["userfaultfd_access"] = False
    env["credentials"] = dict(non_root=True, effective_capabilities=False)
    for records in doc["process_credentials"].values():
        for entry in records:
            entry["credentials"] = env["credentials"].copy()
    for row in doc["rounds"]:
        del row["host_before"], row["host_after"]
    return doc


class RegressionTests(unittest.TestCase):
    def setUp(self):
        self.prior, self.new = fixture(True), fixture(False)

    def test_archive_preserves_sample_tables_and_verdict(self):
        self.new["rounds"][0]["snapshots"][RV]["restore_us"]["w"][:2] = [600, 600]
        full, verdict = regression.render(self.prior, self.new)
        self.assertFalse(verdict)
        old, new = archive(self.prior), archive(self.new)
        text, ok = regression.render(old, new)
        self.assertEqual(ok, verdict)
        self.assertEqual(text.split("## Competitor")[1], full.split("## Competitor")[1])
        self.assertIn("publication group", text)
        self.assertNotIn("Host affinity", text)
        self.assertNotIn("Started (UTC)", text)
        new["rounds"][0]["snapshots"][RV]["restore_us"]["p"].pop()
        with self.assertRaises(ValueError):
            regression.render(old, new)

    def test_archive_group_and_credentials_are_required(self):
        new = archive(self.new)
        for old in (self.prior, archive(self.prior, "other"), archive(self.prior, " ")):
            with self.assertRaises(ValueError):
                regression.render(old, new)
        for field, value in (("publication_group", "unrelated"), ("userfaultfd_access", True),
                             ("userfaultfd_access", 0), ("filesystem", "ext4")):
            old = archive(self.prior)
            old["environment"][field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                regression.render(old, new)
        for change in (dict(non_root=False), dict(non_root=1), dict(effective_capabilities=0),
                       dict(effective_capabilities=True), dict(euid=1001)):
            old = archive(self.prior)
            old["process_credentials"][RV][0]["credentials"].update(change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                regression.render(old, new)
        del new["publication_group"]
        with self.assertRaises(ValueError):
            report.publication_group(new)

    def test_ties_pooled_upper_median_p95_counts_and_distinct_saves(self):
        text, ok = regression.render(self.prior, self.new)
        self.assertTrue(ok)
        for row in ("Load acknowledgement | 20 | 11.000000", "Load acknowledgement p95 | 20 | 19.000000",
                    "New snapshot p95 | 20 | 1.000000", "Overwrite p95 | 20 | 2.000000",
                    "Launch to load acknowledgement p95 | 20 | 19.500000",
                    "Load to guest reply p95 | 20 | 22.000000", "Launch to guest reply p95 | 20 | 22.500000",
                    "800 scattered accesses p95 | 20 | 0.100000", "Write 16 MiB of old memory p95 | 20 | 0.200000",
                    "First write to 256 MiB of free memory p95 | 20 | 0.300000",
                    "0 writes/ms · First elapsed | 2 | 31.000000", "5 writes/ms · Second elapsed | 2 | 21.000000",
                    "Unlimited · Repeat elapsed | 20 | 10.000000", "Worst first pause | 2 | 9.000000",
                    "Unlimited · Repeat elapsed p95 | 20 | 20.000000", "Repeat pause p95 | 20 | 6.000000",
                    "Worst repeat pause | 20 | 6.000000", "Worst overall pause | 22 | 9.000000",
                    "**PASS** · 48 no worse"):
            self.assertIn(row, text)
        for label in ("First elapsed", "Second elapsed", "First pause"):
            self.assertNotIn(label + " p95", text)

    def test_prior_release_pins_and_preparation_metadata(self):
        with patch.dict(os.environ, {}, clear=True):
            self.assertEqual(prior.preparation(report.ON_DEMAND_SHA), "on-demand")
            self.assertEqual(prior.preparation(prior.MIRROR_SHA), "background")
            os.environ["TACHYON_ON_DEMAND"] = ""
            self.assertEqual(prior.preparation(prior.MIRROR_SHA), "on-demand")
            with self.assertRaisesRegex(SystemExit, "Wrong prior"):
                prior.preparation("0" * 64)
        self.new["live_preparation"] = "background"
        self.prior["environment"]["binaries_sha256"]["tachyonvm"] = report.ON_DEMAND_SHA
        text, _ = regression.render(self.prior, self.new)
        self.assertIn(f"| on-demand | `{report.ON_DEMAND_SHA}`", text)
        self.prior["live_preparation"] = "background"
        with self.assertRaisesRegex(ValueError, "Incorrect preparation"):
            regression.render(self.prior, self.new)
        self.prior["environment"]["binaries_sha256"]["tachyonvm"] = prior.MIRROR_SHA
        text, _ = regression.render(self.prior, self.new)
        self.assertEqual(text.count("| background |"), 2)
        self.assertNotIn("preceding release starts", text)

    def test_one_nanosecond_slower_p95_alone_fails(self):
        t = self.new["rounds"][1]["snapshots"][RV]["restore_us"]
        for k in ("launch_answer", "launch_p"):
            t[k][-2] += 0.001
        text, ok = regression.render(self.prior, self.new)
        self.assertFalse(ok)
        self.assertIn("19.500000 | 19.500001 | +0.000% | FAIL", text)
        self.assertIn("**FAIL** · 47 no worse, 1 regression,", text)

    def test_slow_guest_reply_and_memory_tail_are_visible(self):
        times = self.new["rounds"][1]["snapshots"][RV]["restore_us"]
        for key in ("p", "launch_p", "f"):
            times[key][-2:] = [v + 1000 for v in times[key][-2:]]
        text, ok = regression.render(self.prior, self.new)
        self.assertFalse(ok)
        self.assertIn("| Load to guest reply | 23.000 | 22.000 | 22.000 | FAIL |", text)
        self.assertIn("First write to 256 MiB of free memory p95 | 20 | 0.300000 | 1.300000", text)
        self.assertIn("**FAIL** · 45 no worse, 3 regressions,", text)

    def test_lost_pause_is_incomplete_and_not_zero(self):
        for r in self.new["rounds"]:
            r["live"]["5"][RV]["gap_ms"] = [0] * 10
        text, ok = regression.render(self.prior, self.new)
        self.assertFalse(ok)
        self.assertIn("Unreported (0/20) | — | INCOMPLETE", text)
        self.assertIn("9.000000 (2/22)", text)
        self.assertIn("4 incomplete", text)
        self.new["rounds"][0]["live"]["5"][RV]["gap_ms"][0] = 0.55
        text, ok = regression.render(self.prior, self.new)
        self.assertFalse(ok)
        self.assertIn("Repeat pause p95 | 20 | 6.000000 | Unreported (1/20) | — | INCOMPLETE", text)
        self.assertIn("Repeat pause median | 20 | 1.000000 | 0.550000 (1/20)", text)

    def test_timing_targets_require_strict_improvement_and_complete_pauses(self):
        for r in self.new["rounds"]:
            r["live"]["-1"][RV].update(first_gap_ms=1.1, gap_ms=[1.2] * 10)
        text = "\n".join(regression.timing_targets(self.new))
        self.assertIn("19.000 | 19.000 | 19.000 | FAIL", text)
        self.assertIn("First | 2/2 | 1.100 | 1.100 | PASS", text)
        self.assertIn("Repeat | 20/20 | 1.200 | 1.200 | PASS", text)
        self.new["rounds"][0]["live"]["-1"][RV].update(first_gap_ms=0, gap_ms=[2.0] + [1.2] * 9)
        text = "\n".join(regression.timing_targets(self.new))
        self.assertIn("First | 1/2 | — | — | INCOMPLETE", text)
        self.assertIn("Repeat | 19/20 | 1.200 | 2.000 | FAIL", text)

    def test_larger_allocations_are_disclosed_separately(self):
        self.new["rounds"][0]["live"]["0"][RV]["allocated_bytes"] += 4096
        text, ok = regression.render(self.prior, self.new)
        self.assertTrue(ok)
        self.assertIn("| 0 writes/ms | 2 | 8192 | 12288 | +4096 |", text)

    def test_malformed_or_incomparable_data(self):
        for change in (lambda p: p.update(requested_rounds=3),
                       lambda p: p["environment"].update(filesystem="ext4"),
                       lambda p: p["environment"]["assets_sha256"].update(Image="d" * 64),
                       lambda p: p["rounds"][0]["snapshots"][RV]["snapshot_ms"].pop(),
                       lambda p: p["rounds"][0]["snapshots"][RV].update(verified_idle_snapshot=False),
                       lambda p: p["rounds"][0]["live"]["5"][RV].update(restore_mode="eager"),
                       lambda p: p["rounds"][0]["live"]["0"][RV].update(clock_probes=[]),
                       lambda p: p["process_credentials"][RV][0].update(instances=1)):
            prior = deepcopy(self.prior)
            change(prior)
            with self.assertRaises(ValueError):
                regression.render(prior, self.new)
            self.assertEqual(len(report.NAMES), 3)
        del self.new["rounds"][0]["snapshots"][report.FC]
        with self.assertRaises(KeyError):
            regression.render(self.prior, self.new)

    def test_cli_exit_status_and_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            old, new, md = [Path(tmp) / name for name in ("old.json", "new.json", "comparison.md")]
            old.write_text(json.dumps(self.prior))
            new.write_text(json.dumps(self.new))
            args = [str(old), str(new), "--output", str(md)]
            self.assertEqual(regression.main(args), 0)
            self.new["rounds"][0]["live"]["0"][RV]["first_gap_ms"] = 15
            new.write_text(json.dumps(self.new))
            self.assertEqual(regression.main(args), 1)
            self.assertIn("**FAIL**", md.read_text())
            new.write_text("{}")
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as caught:
                regression.main(args)
            self.assertEqual(caught.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
