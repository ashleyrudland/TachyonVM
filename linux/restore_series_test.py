#!/usr/bin/env python3
"""Run with python3 -B linux/restore_series_test.py. No VM or KVM device required."""
from collections import Counter
from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from linux import bench, restore_series as series


class SeriesTests(unittest.TestCase):
    def exercise(self, args=(), change=None):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            output = root / "series.json"
            for k in ("candidate", "prior", "bloodvm", "firecracker", "Image", "busy.cpio", "restored.cpio"):
                (root / k).write_bytes(k.encode())
            creds = dict(euid=1001, cap_eff="0000000000000000", seccomp=0)
            env = dict(cpu="test", arch="x86_64", kernel="test", filesystem="tmpfs",
                       credentials=creds, binaries_sha256={
                           k: bench.wire.digest(root / ("candidate" if k == "tachyonvm" else k))
                           for k in ("tachyonvm", "bloodvm", "firecracker")},
                       assets_sha256={k: bench.wire.digest(root / k) for k in ("Image", "busy.cpio", "restored.cpio")})
            self.boots, self.restores = [], []
            counts = Counter()

            def observe(cfg, name, path):
                self.assertEqual(name, series.monitor(path.name))
                if name == bench.RV:
                    self.assertEqual(cfg.tachyon, root / ("prior" if path.name == "prior" else "candidate"))
                with patch.object(bench, "credentials", return_value=dict(creds, seccomp=0 if name == bench.RV else 2)):
                    bench.observe(cfg, name, 42)

            def snapshot(cfg, name, path):
                self.assertEqual(cfg.runs, 1)
                observe(cfg, name, path)
                self.boots.append(path.name)
                return dict(verified_idle_snapshot=name == bench.RV, logical_bytes=bench.MEMORY,
                            allocated_bytes=512, state_bytes=128,
                            restore_us={k: [] for k in (*series.METRICS, "sleep_before_p")})

            def restore(cfg, name, path, times, *, ping_only=False):
                self.assertFalse(ping_only)
                self.restores.append(path.name)
                observe(cfg, name, path)
                counts[path.name] += 1
                for key in times:
                    times[key].append(counts[path.name] * 1000 + (500 if key.startswith("launch") else 0))
                if change:
                    (root / change).write_bytes(b"changed")
                return "kvm-lazy" if name == bench.RV else None

            params = ["--prior", str(root / "prior"), "--candidate", str(root / "candidate"),
                      "--dir", tmp, "--assets", tmp, "--output", str(output), *args]
            err, out = io.StringIO(), io.StringIO()
            with patch.object(bench, "environment", return_value=env), patch.object(bench, "conditions", return_value={}), \
                    patch.object(bench, "snapshot", snapshot), patch.object(bench, "restore", restore), \
                    redirect_stdout(out), redirect_stderr(err):
                series.main(params)
            self.assertEqual(output.with_suffix(".md").read_text(), out.getvalue())
            doc = json.loads(output.read_text())
            self.assertEqual(err.getvalue().count("Round "), doc["requested_rounds"])
            return doc

    def test_default_series(self):
        doc = self.exercise()
        self.assertEqual(Counter(self.boots), {name: 4 for name in series.NAMES})
        self.assertEqual(len(self.restores), 480)
        for i in range(4):
            self.assertEqual(Counter(self.restores[i::4]), {k: 30 for k in series.NAMES})
        for name in series.NAMES:
            self.assertEqual(doc["process_credentials"][name][0]["instances"], 124)
            self.assertEqual(doc["timings_ms"][name]["f"], dict(median=61, p95=114))
            self.assertEqual(doc["timings_ms"][name]["launch_p"], dict(median=61.5, p95=114.5))
        paired = doc["paired_differences"]
        self.assertEqual(len(paired["round_deltas_us"]), 4)
        for key in series.METRICS:
            for row in paired["round_deltas_us"]:
                self.assertEqual(row[key], [0] * 30)
            for stat in ("median", "p95"):
                self.assertEqual(paired["timings_ms"][key][stat], dict(difference=0, ci95=[0, 0]))

    def test_custom_run_count(self):
        doc = self.exercise(["--runs", "9", "--rounds", "3"])
        self.assertEqual(len(self.restores), 108)
        self.assertEqual(doc["timings_ms"]["prior"]["s"], dict(median=14, p95=26))
        self.assertEqual(doc["timings_ms"], series.summarize(doc))

    def test_round_stratification_and_difference_of_statistics(self):
        doc = self.exercise(["--runs", "3", "--rounds", "2"])
        for row, new, old in zip(doc["rounds"], (11000, 104000), (1000, 100000)):
            row["snapshots"][bench.RV]["restore_us"]["s"] = [new] * 3
            row["snapshots"]["prior"]["restore_us"]["s"] = [old] * 3
        paired = series.analyze(doc)["paired_differences"]
        self.assertEqual([row["s"] for row in paired["round_deltas_us"]], [[10000] * 3, [4000] * 3])
        # The pooled medians differ by 4 ms. The median of trial differences
        # would instead be 10 ms. Each resample must preserve both round sizes.
        for stat in ("median", "p95"):
            self.assertEqual(paired["timings_ms"]["s"][stat], dict(difference=4, ci95=[4, 4]))

    def test_offline_recompute_preserves_verdict_and_raw_trials(self):
        doc = self.exercise(["--runs", "5", "--rounds", "2"])
        del doc["paired_differences"]  # Previously saved series.
        doc["verdict"] = "FAIL"
        doc["rounds"][0]["snapshots"][bench.RV]["restore_us"]["f"][0] = 14000
        with tempfile.TemporaryDirectory() as tmp:
            source, output = Path(tmp) / "input.json", Path(tmp) / "updated.json"
            original = json.dumps(doc)
            source.write_text(original)
            with patch.object(bench, "environment", side_effect=AssertionError("live run")), \
                    patch.object(bench.wire, "digest", side_effect=AssertionError("local binary access")), \
                    redirect_stdout(io.StringIO()) as first:
                series.main(["--input", str(source), "--output", str(output)])
            data = json.loads(output.read_text())
            self.assertEqual(data["verdict"], "FAIL")
            self.assertEqual(data["rounds"], doc["rounds"])
            self.assertEqual(source.read_text(), original)
            self.assertEqual(first.getvalue(), output.with_suffix(".md").read_text())
            self.assertIn("does not establish equivalence", first.getvalue())
            paired = data["paired_differences"]
            self.assertEqual(paired["round_deltas_us"][0]["f"], [13000, 0, 0, 0, 0])
            self.assertEqual(paired["timings_ms"]["f"]["p95"]["difference"], 4)
            # With ten trials p95 is the maximum. A delta above 6 ms needs
            # all five round-two draws below 8 ms, probability (2/5)^5.
            self.assertEqual(paired["timings_ms"]["f"]["p95"]["ci95"], [0, 6])
            with redirect_stdout(io.StringIO()) as second:
                series.main(["--render", str(output)])
            self.assertEqual(first.getvalue(), second.getvalue())

    def test_reject_changed_files(self):
        for name in ("prior", "candidate", "firecracker", "restored.cpio"):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "changed"):
                self.exercise(["--runs", "1", "--rounds", "1"], change=name)

    def test_reject_bad_data(self):
        original = self.exercise(["--runs", "2", "--rounds", "2"])
        for field in ("round", "rotation", "count", "credentials", "hash", "verify", "mode",
                      "partial", "nan", "zero", "launch", "cpu"):
            data = deepcopy(original)
            row = data["rounds"][0]
            rec = data["process_credentials"]["prior"][0]
            rv = row["snapshots"][bench.RV]
            t = rv["restore_us"]
            if field == "round": data["rounds"].pop()
            if field == "rotation": row["restore_order"][1].reverse()
            if field == "count": rec["instances"] -= 1
            if field == "credentials": rec["credentials"]["euid"] = 0
            if field == "hash": data["prior_sha256"] = "bad"
            if field == "verify": rv["verified_idle_snapshot"] = False
            if field == "mode": rv["restore_modes"][0] = "eager"
            if field == "partial": t["w"].pop()
            if field == "nan": t["s"][0] = float("nan")
            if field == "zero": t["f"][0] = 0
            if field == "launch": t["launch_p"][0] += 10
            if field == "cpu": rv["restore_cpu_ms"][0] = -1
            with self.subTest(field=field), self.assertRaises(ValueError):
                series.render(data)


if __name__ == "__main__":
    unittest.main()
