#!/usr/bin/env python3
"""Mock-only tests for gap_probe.py. No guest compilation or KVM access."""
from contextlib import redirect_stderr
import io
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

if __package__:
    from . import gap_probe as probe
else:
    import gap_probe as probe

bench = probe.bench


class ProbeTests(unittest.TestCase):
    def run_probe(self, *args, error=None):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d).resolve()
            for k in ("prior", "candidate", "bloodvm", "firecracker", "Image", "restored.cpio", "busy.cpio"):
                (root / k).write_bytes(k.encode())
            creds = dict(euid=1001, cap_eff="0000", seccomp=0)
            out = root / "result.json"
            calls = []

            def build(path):
                (path / "Image").symlink_to(root / "Image")
                (path / "probe.c").write_bytes(b"100 us")
                (path / "busy.cpio").write_bytes(b"diagnostic")

            def live(cfg, mode, path, rate):
                self.assertEqual((rate, cfg.runs, cfg.checks), (0, 9, 2))
                self.assertEqual((cfg.assets / "busy.cpio").read_bytes(), b"diagnostic")
                if mode != bench.RV:
                    binary = "firecracker" if mode == bench.FC else "bloodvm"
                    self.assertEqual((cfg.assets / binary).resolve(), root / binary)
                calls.append(cfg.tachyon.name if mode == bench.RV else mode)
                for _ in range(1 if error == "credential" else 2):
                    bench.observe(cfg, bench.BV if mode == bench.PREPARED else mode, 42)
                if error == "binary":
                    (root / "prior").write_bytes(b"changed")
                controls = [dict(target_ms=t, held_ms=t, elapsed_ms=t + 1, gaps_ms=[0.104, t], matched_ms=t)
                            for t in (25, 55)]
                if error == "clock":
                    controls[1]["matched_ms"] = 23
                return dict(first_gap_ms=0.125, gap_ms=[0.1] * 8 + [0 if error == "missing" else 2],
                            first_total_ms=14, total_ms=[11] * 9, quiet_gap_ms=0,
                            changed_4k_pages=[0, 2] if mode in (bench.RV, bench.PREPARED) else [],
                            probe_source="last_timed_save", probe_ms=55, clock_probes=controls,
                            restore_mode="kvm-lazy" if mode == bench.RV else "file")

            usage = iter(SimpleNamespace(ru_utime=i, ru_stime=i / 4) for i in range(100))
            with patch.object(probe, "GUEST", root), patch.object(probe, "make_probe", build), \
                    patch.object(probe.platform, "system", return_value="Linux"), \
                    patch.object(probe.platform, "machine", return_value="x86_64"), \
                    patch.object(bench, "credentials", return_value=creds), patch.object(bench, "live", live), \
                    patch.object(bench, "environment", return_value={"credentials": creds}), \
                    patch.object(probe.resource, "getrusage", side_effect=usage), redirect_stderr(io.StringIO()):
                probe.main(["--prior", str(root / "prior"), "--candidate", str(root / "candidate"),
                            "--dir", d, "--output", str(out), *args])
            self.assertEqual((root / "busy.cpio").read_bytes(), b"busy.cpio")
            data = json.loads(out.read_text())
            self.assertEqual(calls, [key for order in data["orders"] for key in order])
            return data

    def test_balanced_all_monitors(self):
        data = self.run_probe("--all-monitors")
        names = {"prior", "candidate", bench.BV, bench.PREPARED, bench.FC}
        self.assertEqual(len(data["rounds"]), 5)
        for column in zip(*data["orders"]):
            self.assertEqual(set(column), names)
        hashes = data["binaries_sha256"]
        self.assertEqual(hashes[bench.BV], hashes[bench.PREPARED])
        self.assertEqual(len(set(hashes.values())), 4)
        for name in names:
            self.assertEqual(data["process_credentials"][name][0]["instances"], 10)
            s = data["statistics"][name]
            self.assertEqual((s["first_count"], s["repeat_count"], s["verified_restores"]), (5, 45, 5))
            self.assertEqual((s["first_p95_ms"], s["repeat_p95_ms"], s["repeat_median_ms"]), (0.125, 2, 0.1))
            self.assertEqual(s["cpu_s"], 6.25)
            self.assertEqual(data["rounds"][0][name]["clock_probes"][0]["gaps_ms"], [0.104, 25])

    def test_default_and_missing_pause(self):
        data = self.run_probe(error="missing")
        self.assertEqual(len(data["rounds"]), 3)
        self.assertEqual(set(data["statistics"]), {"prior", "candidate"})
        s = data["statistics"]["candidate"]
        self.assertEqual((s["first_max_ms"], s["repeat_missing"]), (0.125, 3))
        for k in ("repeat_max_ms", "repeat_p95_ms", "repeat_median_ms", "worst_observed_ms"):
            self.assertIsNone(s[k])

    def test_invalid_run(self):
        for error in ("credential", "clock", "binary"):
            with self.subTest(error=error), self.assertRaises(ValueError):
                self.run_probe("--all-monitors", "--rounds", "1", error=error)


if __name__ == "__main__":
    unittest.main()
