"""Offline HTTP comparison checks. No KVM, cloud account or guest images needed."""
from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import tempfile
import unittest

if __package__:
    from . import http_report as report
else:
    import http_report as report


def trial(idle=2, live=2, runs=2, prepared=True):
    names = list(report.NAMES)
    modes = names + (list(report.PREPARED) if prepared else [])
    rates = [-1, 0]
    data = dict(schema=1, config=dict(idle_rounds=idle, live_rounds=live, runs=runs, prepared=prepared,
                                      rates=rates, repeats=2, vcpus=1, mib=512, filesystem="tmpfs"),
                sha256={key: "b" * 64 for key in report.DIGESTS}, idle=[], live=[],
                privileges=dict(non_root=True, userfaultfd_access=False, effective_capabilities=False,
                                verified_processes={}))
    for name in names + ["TachyonVM worker"]:
        vm_count = 2 if prepared and name != "Firecracker" else 1
        data["privileges"]["verified_processes"][name] = idle * (runs + 1) + live * 4 * vm_count
    for i in range(idle):
        order = names[i:] + names[:i]
        monitors = {}
        for scale, name in enumerate(names, 1):
            sample = dict(ready=scale, launch_to_request=scale, answer=scale, p=2 * scale, launch_answer=2 * scale,
                          launch_p=3 * scale, s=scale, w=scale, f=scale, cpu_ms=4 * scale)
            monitors[name] = dict(fresh_ms=[scale] * runs, overwrite_ms=[scale] * runs,
                                  allocated_bytes=8192, restore=[sample.copy() for _ in range(runs)])
        data["idle"].append(dict(order=order, monitors=monitors,
                                 restore_order=[order[j % 3:] + order[:j % 3] for j in range(runs)]))
    for i in range(live):
        for j, rate in enumerate(rates):
            monitors = {}
            for scale, name in enumerate(modes, 1):
                saves = [dict(gap_ms=scale, paused_ms=scale, total_ms=scale * (5 if name.endswith("prepared") else 1))
                         for _ in range(3)]
                monitors[name] = dict(allocated_bytes=8192, saves=saves, probe_ms=25)
            order = modes[i+j:] + modes[:i+j]
            data["live"].append(dict(order=order, rate=rate, monitors=monitors))
    return data


class HttpReportTests(unittest.TestCase):
    def test_pooled_rank_and_win_count(self):
        data = trial(runs=10)
        for i, result in enumerate(data["idle"]):
            result["monitors"]["TachyonVM"]["fresh_ms"] = list(range(1 + i * 10, 11 + i * 10))
        doc = report.render(data)
        self.assertIn("Fresh Full snapshot | 20 | 11.000 / 19.000", doc)
        self.assertIn("17/18 complete p95 rows won, 0 incomplete", doc)
        self.assertIn("8/8 complete p95 rows won, 0 incomplete", doc)
        self.assertIn("Max, repeat guest gap | 4 |", doc)
        self.assertIn("Prepared pause requests", doc)
        self.assertIn("2.000x", report.render(data, brief=True))

    def test_missing_gaps_do_not_count_as_wins(self):
        data = trial()
        for name in ("BloodVM", "TachyonVM prepared"):
            data["live"][0]["monitors"][name]["saves"][1]["gap_ms"] = None
        doc = report.render(data)
        self.assertEqual(doc.count("Missing (3/4 reported)"), 2)
        self.assertIn("17/17 complete p95 rows won, 1 incomplete", doc)
        self.assertIn("7/7 complete p95 rows won, 1 incomplete", doc)
        self.assertIn("missing", report.render(data, brief=True))
        for entry in data["live"]:
            for name in report.NAMES:
                for save in entry["monitors"][name]["saves"]:
                    save["gap_ms"] = None
        self.assertIn("14/14 complete p95 rows won, 4 incomplete", report.render(data))

    def test_unrounded_ranks_and_ties(self):
        row = report.Row("Latency", [[1.000002], [1.000001], [1.000003]])
        self.assertEqual(row.winner, "BloodVM")
        row.columns[0][0] = 1.000001
        self.assertEqual(row.winner, "Tie")
        self.assertEqual(report.score([row]), "0/1 complete p95 rows won, 0 incomplete")

    def test_subsets(self):
        idle = report.render(trial(live=0))
        self.assertIn("10/10 complete p95", idle)
        self.assertNotIn("Busy guest", idle)
        busy = report.render(trial(idle=0, prepared=False))
        self.assertIn("8/8 complete p95", busy)
        self.assertNotIn("Process CPU", busy)
        self.assertNotIn("with preparation and Diff", busy)

    def test_reject_bad_measurements_and_counts(self):
        for case in ("credentials", "privileged", "hash", "order", "count", "launch", "negative", "nan",
                     "zero", "gap", "repeat", "probe", "duration", "missing", "permission"):
            with self.subTest(case=case), self.assertRaises(ValueError):
                d = trial()
                result = d["idle"][0]["monitors"]["TachyonVM"]
                live = d["live"][0]["monitors"]["BloodVM"]
                if case == "credentials":
                    d["privileges"]["verified_processes"]["TachyonVM worker"] -= 1
                elif case == "privileged":
                    d["privileges"]["effective_capabilities"] = True
                elif case == "permission":
                    d["privileges"]["userfaultfd_access"] = True
                elif case == "hash":
                    d["sha256"]["Image"] = "invalid"
                elif case == "order":
                    d["idle"][0]["restore_order"].reverse()
                elif case == "count":
                    result["fresh_ms"].pop()
                elif case == "launch":
                    result["restore"][0]["launch_p"] += 1
                elif case == "negative":
                    result["restore"][0]["cpu_ms"] = -1
                elif case == "nan":
                    result["overwrite_ms"][0] = float("nan")
                elif case == "zero":
                    live["saves"][0]["gap_ms"] = 0
                elif case == "gap":
                    live["saves"][0]["gap_ms"] = 0.499
                elif case == "repeat":
                    live["saves"].pop()
                elif case == "probe":
                    live["probe_ms"] = 1
                elif case == "duration":
                    live["saves"][0]["total_ms"] = 1
                elif case == "missing":
                    d["live"].pop()
                report.render(d)

    def test_render_and_check(self):
        with tempfile.TemporaryDirectory() as tmp:
            src, dst = Path(tmp) / "input.json", Path(tmp) / "report.md"
            src.write_text(json.dumps(trial()))
            report.main([str(src), "--output", str(dst)])
            report.main([str(src), "--check", str(dst)])
            with redirect_stdout(io.StringIO()) as output:
                report.main([str(src)])
            self.assertEqual(output.getvalue(), dst.read_text())
            dst.write_text("stale report")
            with self.assertRaises(SystemExit), redirect_stderr(io.StringIO()):
                report.main([str(src), "--check", str(dst)])
            with self.assertRaises(SystemExit), redirect_stderr(io.StringIO()):
                report.main([str(src), "--output", str(src)])


if __name__ == "__main__":
    unittest.main()
