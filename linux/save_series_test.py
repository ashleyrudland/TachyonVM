#!/usr/bin/env python3
"""Host-independent tests for save_series.py. Run with python3 -B linux/save_series_test.py."""
from collections import Counter
from contextlib import redirect_stderr, redirect_stdout
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

if __package__:
    from . import save_series as series
else:
    import save_series as series

bench = series.bench


class SaveSeriesTests(unittest.TestCase):
    def exercise(self, rounds=3, runs=9, rate=None, intervals=False):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d).resolve()
            for name in ("prior", "candidate", "bloodvm", "firecracker", "Image", "busy.cpio", "restored.cpio"):
                (root / name).write_bytes(name.encode())
            env = dict(cpu="test", arch="x86_64", kernel="test", filesystem="tmpfs", credentials={"euid": 101},
                       binaries_sha256={k: bench.wire.digest(root / ("candidate" if k == "tachyonvm" else k))
                                        for k in ("tachyonvm", "bloodvm", "firecracker")},
                       assets_sha256={k: bench.wire.digest(root / k) for k in ("Image", "busy.cpio", "restored.cpio")})
            calls = []

            def observe(cfg, name, job):
                self.assertEqual((cfg.runs, cfg.checks, name), (runs, 2, bench.RV))
                calls.append([job, cfg.tachyon.name])
                for _ in range(1 if job == "idle" else 2):
                    bench.observe(cfg, name, 42)
                return 1 if cfg.tachyon == root / "candidate" else 2

            def snapshot(cfg, name, path):
                t = observe(cfg, name, "idle")
                return dict(verified_idle_snapshot=True, snapshot_ms=[t] * runs, overwrite_ms=[3] * runs)

            def live(cfg, name, path, rate):
                t = observe(cfg, name, str(rate))
                pulses = [dict(target_ms=v, held_ms=v, elapsed_ms=v+1, gaps_ms=[v], matched_ms=v) for v in (25, 55)]
                return dict(first_gap_ms=t, first_total_ms=30, gap_ms=[t if rate else 0] * runs,
                            total_ms=list(range(t, t + runs)), quiet_gap_ms=0, changed_4k_pages=[2, 3],
                            restore_mode="kvm-lazy", probe_source="last_timed_save", probe_ms=55, clock_probes=pulses)

            raw = root / "series.json"
            args = ["--prior", str(root / "prior"), "--candidate", str(root / "candidate"), "--assets", d,
                    "--dir", d, "--output", str(raw), "--rounds", str(rounds), "--runs", str(runs)]
            if rate is not None:
                args.extend(["--rate", str(rate)])
            if intervals:
                args.append("--intervals")
            out = io.StringIO()
            with patch.object(bench, "environment", return_value=env), patch.object(bench, "conditions", return_value={}), \
                    patch.object(bench, "credentials", return_value=env["credentials"]), patch.dict(os.environ, {}, clear=True), \
                    patch.object(bench, "snapshot", snapshot), patch.object(bench, "live", live), \
                    redirect_stdout(out), redirect_stderr(io.StringIO()):
                series.main(args)
            self.assertEqual(calls, [[job, name] for i in range(rounds) for job, order in series.schedule(i)
                                     if rate is None or job == str(rate) for name in order])
            self.assertEqual(raw.with_suffix(".md").read_text(), out.getvalue())
            return json.loads(raw.read_text())

    def test_balance(self):
        for n in range(1, 18):
            orders = [series.schedule(i) for i in range(n)]
            for job in series.WORK:
                first = Counter(names[0] for row in orders for k, names in row if k == job)
                self.assertLessEqual(abs(first["prior"] - first["candidate"]), 1)
                if n == 8:
                    self.assertEqual([sum(row[i][0] == job for row in orders) for i in range(4)], [2] * 4)

    def test_counts_and_distributions(self):
        doc = self.exercise()
        self.assertNotIn("rate", doc)
        stats = doc["timings_ms"]
        self.assertEqual(stats, series.summarize(doc))
        self.assertEqual(stats["Idle · New snapshot"]["faster_rounds"], 3)
        self.assertEqual(stats["Idle · Overwrite"]["faster_rounds"], 0)
        self.assertEqual(stats["Unlimited · Second elapsed"]["candidate"], dict(n=3, censored=0, median=1, p95=None))
        self.assertEqual(stats["Unlimited · Repeat elapsed"]["candidate"], dict(n=27, censored=0, median=5, p95=9))
        self.assertEqual(stats["Unlimited · Repeat elapsed"]["paired_delta"], -1)
        self.assertIsNone(stats["5 writes/ms · First pause"]["prior"]["p95"])
        self.assertEqual(stats["0 writes/ms · Repeat pause"]["prior"], dict(n=27, censored=27, median=None, p95=None))
        doc["rounds"][0]["live"]["5"]["prior"]["gap_ms"][0] = 0
        s = series.summarize(doc)["5 writes/ms · Repeat pause"]
        self.assertEqual(s["prior"], dict(n=27, censored=1, median=None, p95=None))
        self.assertEqual(s["candidate"]["p95"], 1)
        self.assertNotIn("paired_delta", s)

    def test_single_live_rate_with_intervals(self):
        for rate in (5, 0, -1):
            with self.subTest(rate=rate), patch.object(series, "RESAMPLES", 100):
                doc = self.exercise(rounds=4, runs=5, rate=rate, intervals=True)
                self.assertEqual(doc["rate"], rate)
                for name in series.NAMES:
                    self.assertEqual(doc["process_credentials"][name][0]["instances"], 8)
                for i, row in enumerate(doc["rounds"]):
                    self.assertEqual(row["idle"], {})
                    self.assertEqual(set(row["live"]), {str(rate)})
                    self.assertEqual(row["order"], [p for p in series.schedule(i) if p[0] == str(rate)])
                    if i:
                        self.assertEqual(row["order"][0][1], doc["rounds"][i-1]["order"][0][1][::-1])
                prefix = ("Unlimited" if rate == -1 else f"{rate} writes/ms") + " · "
                self.assertEqual(len(doc["timings_ms"]), 6)
                self.assertTrue(all(label.startswith(prefix) for label in doc["timings_ms"]))
                repeat = prefix + "Repeat elapsed"
                self.assertEqual(doc["timings_ms"][repeat]["prior"]["n"], 20)
                paired = doc["paired_differences"]["timings_ms"]
                self.assertEqual(paired[repeat]["p95"], dict(difference=-1, ci95=[-1, -1]))
                self.assertEqual(series.analyze(doc), doc)
                self.assertNotIn("Idle ·", series.render(doc))
                records = doc["process_credentials"]["prior"][0]
                with patch.dict(records, instances=28), self.assertRaisesRegex(ValueError, "Monitor count"):
                    series.summarize(doc)
                row = doc["rounds"][1]
                with patch.dict(row, order=doc["rounds"][0]["order"]), self.assertRaisesRegex(ValueError, "order"):
                    series.summarize(doc)
                with patch.dict(row["live"], {"extra": {}}), self.assertRaisesRegex(ValueError, "workload"):
                    series.summarize(doc)
                row["live"][str(rate)]["candidate"]["total_ms"].pop()
                with self.assertRaisesRegex(ValueError, "Invalid candidate samples"):
                    series.summarize(doc)

    def test_paired_bootstrap_draws_whole_guests(self):
        doc = self.exercise(rounds=2, runs=10)
        for i, r in enumerate(doc["rounds"]):
            live = r["live"]["5"]
            live["prior"]["total_ms"] = [1 + 100 * i] * 10
            live["candidate"]["total_ms"] = [2 + 109 * i] * 10
        with patch.object(series, "paired_differences", side_effect=AssertionError):
            self.assertEqual(series.summarize(doc)["5 writes/ms · Repeat elapsed"]["paired_delta"], 5.5)
        result = series.analyze(doc, intervals=True)
        estimates = result["paired_differences"]["timings_ms"]
        self.assertNotIn("0 writes/ms · Repeat pause", estimates)
        self.assertNotIn("p95", estimates["5 writes/ms · Second elapsed"])
        self.assertEqual(estimates["Idle · New snapshot"]["median"], dict(difference=-1, ci95=[-1, -1]))
        # Repeated draws of round 1 give a difference of 1, round 2 gives 10.
        # Drawing individual saves would almost never pick ten low p95 values.
        for stat in ("median", "p95"):
            self.assertEqual(estimates["5 writes/ms · Repeat elapsed"][stat], dict(difference=10, ci95=[1, 10]))
        self.assertEqual(series.analyze(doc, intervals=True), result)
        self.assertNotIn("paired_differences", series.analyze(result, intervals=False))
        with self.assertRaisesRegex(ValueError, "two matched rounds"):
            series.analyze(self.exercise(rounds=1), intervals=True)

    def test_offline_render_recomputes_summaries(self):
        doc = self.exercise()
        doc.update(timings_ms={}, paired_differences={"stale": True})
        with tempfile.TemporaryDirectory() as folder, patch.object(bench, "environment", side_effect=AssertionError), \
                patch.object(bench, "live", side_effect=AssertionError), patch.object(series, "RESAMPLES", 100):
            src, dst = [Path(folder) / x for x in ("input.json", "output.json")]
            src.write_text(json.dumps(doc))
            out = io.StringIO()
            with redirect_stdout(out):
                series.main(["--input", str(src), "--intervals", "--output", str(dst)])
            result = json.loads(dst.read_text())
            self.assertEqual(result["rounds"], doc["rounds"])
            self.assertEqual(result["timings_ms"], series.summarize(doc))
            self.assertEqual(result["paired_differences"]["resamples"], 100)
            self.assertEqual(out.getvalue(), series.render(result))
            self.assertEqual(out.getvalue(), dst.with_suffix(".md").read_text())
            self.assertIn("Second elapsed", out.getvalue())
            self.assertIn("95% CI", out.getvalue())
            self.assertEqual(json.loads(src.read_text()), doc)
            display = io.StringIO()
            with redirect_stdout(display):
                series.main(["--input", str(dst), "--no-intervals"])
            self.assertNotIn("95% CI", display.getvalue())
            self.assertEqual(json.loads(dst.read_text()), result)

    def test_first_p95_and_validation(self):
        doc = self.exercise(rounds=20, runs=1)
        self.assertEqual(doc["timings_ms"]["Unlimited · First elapsed"]["prior"]["p95"], 30)
        live = doc["rounds"][0]["live"]["5"]["prior"]
        for key, bad in (("gap_ms", [0.2]), ("total_ms", []), ("first_total_ms", float("nan")),
                         ("changed_4k_pages", [0, 0]), ("restore_mode", "eager"), ("clock_probes", [])):
            with self.subTest(key=key), patch.dict(live, {key: bad}), self.assertRaises(ValueError):
                series.summarize(doc)
        doc["rounds"].pop()
        with self.assertRaisesRegex(ValueError, "Incomplete"):
            series.summarize(doc)


if __name__ == "__main__":
    unittest.main()
