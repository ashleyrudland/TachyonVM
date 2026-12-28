#!/usr/bin/env python3
"""Run with python3 -B linux/restore_trio_test.py. Requires no guest or KVM."""
from collections import Counter
from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
from itertools import permutations
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from linux import restore_trio as trio

bench = trio.bench


class TrioTests(unittest.TestCase):
    def setUp(self):
        # Keep the mock suite fast. The production CI uses the series default.
        resamples = patch.object(trio.series, "RESAMPLES", 200)
        resamples.start()
        self.addCleanup(resamples.stop)

    def exercise(self, *args, change=None):
        with tempfile.TemporaryDirectory() as tmp:
            root, output = Path(tmp).resolve(), Path(tmp) / "trio.json"
            assets = ("Image", "restored.cpio", "busy.cpio")
            builds = ["bloodvm", "firecracker", *trio.NAMES]
            for k in (*assets, *builds):
                (root / k).write_bytes(k.encode())
            creds = dict(euid=1001, cap_eff="0000000000000000", seccomp=0)
            env = dict(cpu="test", arch="x86_64", filesystem="tmpfs", kernel="test", credentials=creds,
                       binaries_sha256={k: bench.wire.digest(root / ("candidate" if k == "tachyonvm" else k))
                                        for k in ("tachyonvm", "bloodvm", "firecracker")},
                       assets_sha256={k: bench.wire.digest(root / k) for k in assets})
            self.snapshots, self.trials = [], []
            counts, usage = Counter(), SimpleNamespace(ru_utime=2, ru_stime=1)

            def observe(cfg, name, path):
                self.assertEqual(name, bench.RV)
                self.assertEqual(cfg.tachyon, root / path.name)
                bench.observe(cfg, name, 42)

            def snapshot(cfg, name, path):
                self.assertEqual(cfg.runs, 1)
                observe(cfg, name, path)
                self.snapshots.append(path.name)
                usage.ru_utime += 10  # Never charge snapshots to a restore.
                return dict(snapshot_ms=[1], overwrite_ms=[1], allocated_bytes=512,
                            verified_idle_snapshot=True,
                            restore_us={k: [] for k in (*trio.series.METRICS, "sleep_before_p")})

            def restore(cfg, name, path, timings, *, ping_only=False):
                self.assertFalse(ping_only)
                observe(cfg, name, path)
                self.trials.append(path.name)
                counts[path.name] += 1
                offset = trio.NAMES.index(path.name)
                for key in timings:
                    timings[key].append(counts[path.name] * 1000 + offset * 250 + 500 * key.startswith("launch"))
                usage.ru_utime += counts[path.name] / 1000
                usage.ru_stime += (3 - offset) / 1000
                if change:
                    (root / change).write_bytes(b"changed")
                return "kvm-lazy"

            def rusage(who):
                self.assertEqual(who, trio.resource.RUSAGE_CHILDREN)
                return deepcopy(usage)

            params = [arg for k in trio.NAMES for arg in ("--" + k, str(root / k))]
            params += ["--dir", tmp, "--assets", tmp, "--output", str(output), *args]
            with patch.object(bench, "environment", return_value=env), patch.object(bench, "conditions", return_value={}), \
                    patch.object(bench, "credentials", return_value=creds), patch.object(bench, "snapshot", snapshot), \
                    patch.object(bench, "restore", restore), patch.object(trio.resource, "getrusage", rusage), \
                    redirect_stdout(io.StringIO()) as out, redirect_stderr(io.StringIO()) as err:
                trio.main(params)
            doc = json.loads(output.read_text())
            self.assertEqual(err.getvalue().count("Round "), doc["requested_rounds"])
            self.assertEqual(output.with_suffix(".md").read_text(), out.getvalue())
            return doc

    def test_balanced_default_and_paired_cpu(self):
        doc = self.exercise()
        self.assertEqual(len(self.snapshots), 12)
        self.assertEqual(len(self.trials), 360)
        for i, row in enumerate(doc["rounds"]):
            order = row["restore_order"]
            self.assertEqual(self.snapshots[i*3:i*3+3], order[0])
            self.assertEqual(self.trials[i*90:i*90+90], [k for trial in order for k in trial])
            self.assertEqual(order[0][0], trio.NAMES[i % 3])
            self.assertEqual(Counter(map(tuple, order)), {p: 5 for p in permutations(trio.NAMES)})
        self.assertEqual(doc["timings_ms"]["candidate"]["p"], dict(median=61.5, p95=114.5))
        self.assertEqual(doc["timings_ms"]["candidate"]["cpu"], dict(median=62, p95=115))
        for name, cpu, wall in (("prior", -2, .5), ("previous", -1, .25)):
            d = doc["paired_differences"][name]
            self.assertEqual(d["contrast"], f"candidate minus {name}")
            for key, diff in (("cpu", cpu), ("f", wall)):
                for row in d["round_deltas_us"]:
                    self.assertEqual(row[key], [diff * 1000] * 30)
                for stat in ("median", "p95"):
                    self.assertEqual(d["timings_ms"][key][stat], dict(difference=diff, ci95=[diff, diff]))

    def test_round_stratification_and_offline_report(self):
        doc = self.exercise("--runs", "3", "--rounds", "2")
        for row, new, old in zip(doc["rounds"], (11000, 104000), (1000, 100000)):
            row["snapshots"]["candidate"]["restore_us"]["cpu"] = [new] * 3
            row["snapshots"]["prior"]["restore_us"]["cpu"] = [old] * 3
        # The upper median of trial deltas is 10, the difference of medians is 4.
        correct = trio.analyze(doc)
        paired = correct["paired_differences"]["prior"]
        for stat in ("median", "p95"):
            self.assertEqual(paired["timings_ms"]["cpu"][stat], dict(difference=4, ci95=[4, 4]))
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "input.json"
            original = json.dumps(doc)  # Derived fields are stale on purpose.
            src.write_text(original)
            with patch.object(bench, "environment", side_effect=AssertionError("live run")), \
                    patch.object(bench.wire, "digest", side_effect=AssertionError("binary access")), \
                    redirect_stdout(io.StringIO()) as out:
                trio.main(["--input", str(src)])
            self.assertEqual(out.getvalue(), trio.markdown(correct))
            self.assertEqual(src.read_text(), original)

    def test_reject_changed_files(self):
        for name in (*trio.NAMES, "restored.cpio", "firecracker"):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "changed"):
                self.exercise("--rounds", "1", "--runs", "1", change=name)

    def test_reject_bad_raw_data(self):
        original = self.exercise("--rounds", "2", "--runs", "3")
        for field in ("round", "order", "hash", "same", "count", "credentials", "snapshot", "verify",
                      "mode", "modes", "missing", "nan", "cpu", "launch"):
            doc = deepcopy(original)
            row = doc["rounds"][0]
            rec = doc["process_credentials"]["previous"][0]
            im = row["snapshots"]["candidate"]
            t = im["restore_us"]
            if field == "round": doc["rounds"].pop()
            if field == "order": row["restore_order"][0].reverse()
            if field == "hash": doc["previous_sha256"] = "invalid"
            if field == "same": doc["previous_sha256"] = doc["prior_sha256"]
            if field == "count": rec["instances"] -= 1
            if field == "credentials": rec["credentials"]["euid"] = 0
            if field == "snapshot": im["overwrite_ms"].pop()
            if field == "verify": im["verified_idle_snapshot"] = False
            if field == "mode": im["restore_modes"][0] = "eager"
            if field == "modes": im["restore_modes"].pop()
            if field == "missing": t["w"].pop()
            if field == "nan": t["f"][0] = float("nan")
            if field == "cpu": t["cpu"][1] = -100
            if field == "launch": t["launch_answer"][0] += 1
            with self.subTest(field=field), self.assertRaises(ValueError):
                trio.analyze(doc)


if __name__ == "__main__":
    unittest.main()
