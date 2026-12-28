"""Offline tests for the common HTTP timing boundaries and credential checks."""
import contextlib
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, call, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from linux import http_bench as http


def unpack(packet):
    headers, body = packet.split(b"\r\n\r\n")
    return headers.split(b" HTTP")[0].decode(), json.loads(body)


class HttpBenchmarkTests(unittest.TestCase):
    def test_full_uses_same_boot_and_save_requests(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            cfg = SimpleNamespace(assets=root, runs=2)
            path = root / "ram"
            expected = None
            for name in http.NAMES:
                requests, existence = [], []

                def record(packet):
                    route, body = unpack(packet)
                    requests.append((route, body))
                    if route == "PUT /snapshot/create":
                        self.assertEqual(body["snapshot_type"], "Full")
                        files = http.pair(path)
                        existence.append(tuple(p.exists() for p in files))
                        for file in files:
                            file.write_bytes(b"checkpoint")

                vm = SimpleNamespace(call=record, serial=lambda *_: b"\x01")
                with patch.object(http, "launch", return_value=contextlib.nullcontext(vm)):
                    samples = http.snapshot(cfg, name, path)
                self.assertEqual(len(samples["fresh_ms"]), 2)
                self.assertEqual(len(samples["overwrite_ms"]), 2)
                self.assertEqual(existence, [(False, False), (True, True)] * 2)
                if expected is None:
                    expected = requests
                self.assertEqual(requests, expected)
                self.assertEqual(requests[0][1], dict(vcpu_count=1, mem_size_mib=512, track_dirty_pages=False))
                self.assertEqual(requests[3], ("PATCH /vm", {"state": "Paused"}))

    def test_preparation_uses_same_path_and_preserves_missing_gap(self):
        vm = Mock()
        vm.gap.return_value = 0
        with tempfile.TemporaryDirectory() as folder:
            image = Path(folder) / "ram"
            image.touch()
            with patch.object(http, "clock", side_effect=[0, 5_000_000, 6_000_000]):
                result = http.save_live(vm, image, True)
            self.assertFalse(image.exists())
            self.assertEqual(result, dict(total_ms=6, paused_ms=1, gap_ms=None))
            packets = [unpack(c.args[0]) for c in vm.call.call_args_list]
            self.assertEqual(packets[0], ("PUT /snapshot/prepare", {"mem_file_path": str(image)}))
            self.assertEqual(packets[1], ("PATCH /vm", {"state": "Paused"}))
            self.assertEqual(packets[2], ("PUT /snapshot/create", dict(
                snapshot_type="Diff", mem_file_path=str(image), snapshot_path=str(image) + ".state")))
            self.assertEqual(packets[3], ("PATCH /vm", {"state": "Resumed"}))
            vm.reset_mock()
            vm.gap.return_value = 1.25
            with patch.object(http, "clock", side_effect=[0, 2_000_000]):
                result = http.save_live(vm, image, False)
            self.assertEqual(result, dict(total_ms=2, paused_ms=2, gap_ms=1.25))
            self.assertEqual([unpack(c.args[0])[0] for c in vm.call.call_args_list],
                             ["PATCH /vm", "PUT /snapshot/create", "PATCH /vm"])

    def test_restore_clocks_and_cpu_cover_all_children(self):
        events = []

        @contextlib.contextmanager
        def launch(*_):
            events.append("launch")
            vm = Mock(ready_ms=4, launched_ns=-5_000_000)
            vm.proc.stdin.write.side_effect = lambda op: events.append(op)
            vm.call.side_effect = lambda packet: events.append(unpack(packet)[0])
            vm.serial.side_effect = lambda: (events.append("ack"), b"\x01")[1]
            yield vm
            events.append("reap")

        def usage():
            events.append("usage")
            return 100 if "reap" not in events else 125

        marks = (0, 2, 5, 10, 17, 40, 48, 80, 108)
        with patch.object(http, "launch", launch), patch.object(http, "cpu_ms", usage), \
                patch.object(http, "clock", side_effect=[m * 1_000_000 for m in marks]), \
                patch.object(http.time, "sleep", side_effect=lambda _: events.append("sleep")) as sleep:
            data = http.restore(None, http.RV, Path("ram"))
        self.assertEqual(data, dict(ready=4, answer=2, p=5, launch_to_request=5, launch_answer=7, launch_p=10,
                                    s=7, w=8, f=28, cpu_ms=25))
        self.assertEqual(sleep.call_args_list, [call(0.005)] * 3)
        self.assertEqual(events, ["usage", "launch", b"p", "PUT /snapshot/load", "ack",
                                  "sleep", b"s", "ack", "sleep", b"w", "ack",
                                  "sleep", b"f", "ack", "reap", "usage"])

    def test_missing_and_duplicate_replies_fail(self):
        for reply in (b"", b"\x01\x01", b"unrelated output"):
            with self.assertRaises(RuntimeError):
                http.ack(SimpleNamespace(serial=lambda: reply))

    def test_rotation_visits_each_position(self):
        cfg = SimpleNamespace(rates=[-1], prepared=True)
        with patch.object(http, "live", return_value={}), patch("builtins.print"):
            orders = [http.live_round(cfg, i, 0)["order"] for i in range(5)]
        for position in zip(*orders):
            self.assertEqual(set(position), {*http.NAMES, *http.PREPARED})
        self.assertNotIn("Firecracker prepared", orders[0])

    def test_reject_root_different_uid_and_effective_capabilities(self):
        with patch.object(http.os, "geteuid", return_value=1000):
            for uid, caps in ((0, "0"), (1001, "0"), (1000, "000000000000000a")):
                with patch.object(http.bench, "credentials", return_value=dict(euid=uid, cap_eff=caps)), \
                        self.assertRaises(RuntimeError):
                    http.check_identity()

    def test_check_worker_and_controller(self):
        cfg = SimpleNamespace(counts={http.RV: 0, "TachyonVM worker": 0})
        with patch.object(http, "check_identity") as check, patch.object(Path, "read_text", return_value="123 "):
            http.observe(cfg, http.RV, 120)
            self.assertEqual(check.call_args_list, [call(120), call(123)])
            self.assertEqual(list(cfg.counts.values()), [1, 1])
        with patch.object(http, "check_identity"), patch.object(Path, "read_text", return_value=""), \
                self.assertRaises(RuntimeError):
            http.observe(cfg, http.RV, 120)

    def test_unknown_or_enabled_userfaultfd_fails_closed(self):
        with patch.object(http, "check_identity"):
            for setting in (None, 1):
                with patch.object(http.bench, "userfaultfd", return_value=dict(
                        readable=False, writable=False, unprivileged_sysctl=setting)), \
                        self.assertRaises(RuntimeError):
                    http.check_permissions()


if __name__ == "__main__":
    unittest.main()
