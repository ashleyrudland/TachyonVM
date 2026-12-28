#!/usr/bin/env python3
"""Host-independent protocol and reporting tests. No KVM access or guest boot."""
import contextlib
from copy import deepcopy
import json
from pathlib import Path
import socket
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from linux import bench, report


def unpack(packet):
    header, body = packet.split(b"\r\n\r\n")
    assert b"Content-Length: " + str(len(body)).encode() in header
    return header.split(b" HTTP/")[0].decode(), json.loads(body)


class ControllerTests(unittest.TestCase):
    def test_reply_at_serial_eof(self):
        api, peer = socket.socketpair()
        out, guest = socket.socketpair()
        with api, peer, out, guest:
            vm = bench.Pipe(SimpleNamespace(stdout=out), api)
            peer.sendall(b"K")
            guest.shutdown(socket.SHUT_WR)
            vm.ack()
            with self.assertRaisesRegex(RuntimeError, "monitor exited"):
                vm.ack()

    def test_nearest_rank_p95(self):
        for n, expected in ((1, 1), (19, 19), (20, 19), (21, 20), (27, 26), (40, 38)):
            self.assertEqual(report.p95(list(range(n, 0, -1))), expected)

    def test_preparation_finishes_with_diff_into_same_file(self):
        requests = []
        vm = SimpleNamespace(call=lambda packet: requests.append(unpack(packet)))
        with tempfile.TemporaryDirectory() as d:
            file = Path(d) / "memory"
            file.touch()
            bench.take(vm, bench.PREPARED, file)
            self.assertFalse(file.exists())
            self.assertEqual(requests, [
                ("PUT /snapshot/prepare", {"mem_file_path": str(file)}),
                ("PATCH /vm", {"state": "Paused"}),
                ("PUT /snapshot/create", {"snapshot_type": "Diff", "snapshot_path": str(file) + ".state",
                                          "mem_file_path": str(file)}),
                ("PATCH /vm", {"state": "Resumed"}),
            ])
            for name in (bench.FC, bench.BV):
                requests.clear()
                bench.take(vm, name, file)
                self.assertEqual([x[0] for x in requests], ["PATCH /vm", "PUT /snapshot/create", "PATCH /vm"])
                self.assertEqual(requests[1][1]["snapshot_type"], "Full")
            _, load = unpack(bench.load_packet(file))
            self.assertTrue(load["resume_vm"])
            self.assertEqual(load["mem_backend"], {"backend_path": str(file), "backend_type": "File"})

    def test_live_directory_and_legacy_file(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "memory"
            path.write_bytes(b"legacy")
            self.assertEqual(bench.live_image(path), path.stat().st_blocks * 512)
            bench.live_image(path, remove=True)
            self.assertFalse(path.exists())
            path.mkdir()
            for name in ("0", "1", "2", "header"):
                (path / name).write_bytes(name.encode() * 4096)
            allocated = (path.stat().st_blocks + sum(x.stat().st_blocks for x in path.iterdir())) * 512
            self.assertEqual(bench.live_image(path), allocated)
            timed = path.rename(path.with_name("timed"))
            self.assertEqual(bench.live_image(timed), allocated)
            commands = []
            vm = SimpleNamespace(command=lambda op: commands.append((op, timed.exists())))
            bench.take(vm, bench.RV, timed)
            self.assertEqual(commands, [(b"C", False)])

    def test_reject_unexpected_directory_members_before_unlink(self):
        with tempfile.TemporaryDirectory() as d:
            base = Path(d)
            path = base / "memory"
            path.mkdir()
            for name in ("0", "1", "2"):
                (path / name).write_bytes(b"data")
            outside = base / "outside"
            outside.write_bytes(b"untouched")
            header = path / "header"
            link = base / "link"
            link.symlink_to(path, target_is_directory=True)
            for target in (link, path):
                with self.assertRaises(RuntimeError):
                    bench.live_image(target, remove=True)
            header.symlink_to(outside)
            with self.assertRaises(RuntimeError):
                bench.live_image(path, remove=True)
            header.unlink()
            header.mkdir()
            with self.assertRaises(RuntimeError):
                bench.live_image(path, remove=True)
            header.rmdir()
            header.write_bytes(b"header")
            (path / "unexpected").touch()
            with self.assertRaises(RuntimeError):
                bench.live_image(path, remove=True)
            self.assertEqual(sorted(p.name for p in path.iterdir()), ["0", "1", "2", "header", "unexpected"])
            self.assertEqual(outside.read_bytes(), b"untouched")

    def test_live_restore_uses_last_timed_directory_across_multiple_checks(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "memory"
            saved = []
            def command(op):
                if op in (b"C", b"V"):
                    path.mkdir()
                    saved.append(op)
                    for name in ("0", "1", "2", "header"):
                        (path / name).write_bytes(op + bytes([len(saved)]))
                if op == b"L":
                    self.assertEqual((path.parent / "timed/header").read_bytes(), b"C\x02")
            vm = SimpleNamespace(command=command, gap=lambda t: 0,
                                 read_ack=lambda n: b"F" if n == 1 else (1).to_bytes(4, "little"))
            cfg = SimpleNamespace(runs=1, checks=2)
            with patch.object(bench, "launch", return_value=contextlib.nullcontext(vm)), \
                    patch.object(bench, "clock_probes", return_value=[{"matched_ms": 55}]):
                result = bench.live(cfg, bench.RV, path, 5)
            self.assertEqual(saved, [b"C", b"C", b"V", b"V"])
            self.assertEqual(result["allocated_bytes"], bench.live_image(path.parent / "timed"))

    def test_eager_guest_reply_and_split_gap(self):
        api, peer = socket.socketpair()
        out, guest = socket.socketpair()
        with api, peer, out, guest:
            vm = bench.Monitor(SimpleNamespace(stdout=out), api)
            guest.sendall(b"\x01")
            peer.sendall(b"HTTP/1.1 204\r\n\r\n")
            vm.call(bench.wire.PAUSE)
            self.assertEqual(vm.serial(), b"\x01")
            guest.sendall(b"gap 600\r\ngap 12")
            self.assertEqual(vm.gap(0.01), 0.6)
            guest.sendall(b"345\n")
            self.assertEqual(vm.gap(0.01), 12.345)
            peer.sendall(b"HTTP/1.1 400 \r\n\r\n")
            with self.assertRaisesRegex(RuntimeError, "400"):
                vm.call(bench.wire.PAUSE)

    def test_check_catches_corruption_in_last_page_and_bad_lengths(self):
        with tempfile.TemporaryDirectory() as directory:
            before, diff, full = [Path(directory) / n for n in ("before", "diff", "full")]
            size = bench.MIB + 4096
            before.write_bytes(bytes(size))
            content = b"x" + bytes(size - 2) + b"y"
            full.write_bytes(content)
            diff.write_bytes(content)
            self.assertEqual(bench.compare_memory(before, diff, full, size), 2)
            diff.write_bytes(content[:-1] + b"z")
            with self.assertRaisesRegex(RuntimeError, "differs"):
                bench.compare_memory(before, diff, full, size)
            diff.write_bytes(content[:-1])
            with self.assertRaisesRegex(RuntimeError, "incomplete"):
                bench.compare_memory(before, diff, full, size)

    def test_restore_command_sequence(self):
        calls = []
        vm = SimpleNamespace(command=calls.append, serial=lambda: calls.append("reply"),
                             read_ack=lambda n: b"F", launched_ns=bench.CLOCK() - 3_000_000)
        timings = {k: [] for k in ("answer", "p", "s", "w", "f", "launch_answer", "launch_p", "sleep_before_p")}
        with patch.object(bench, "launch", return_value=contextlib.nullcontext(vm)):
            self.assertEqual(bench.restore(None, bench.RV, Path("memory"), timings), "kvm-lazy")
        self.assertEqual(calls, [b"B", "reply", b"s", "reply", b"w", "reply", b"f", "reply", b"M"])
        self.assertTrue(all(len(values) == 1 for values in timings.values()))
        self.assertAlmostEqual(timings["launch_p"][0] - timings["p"][0],
                               timings["launch_answer"][0] - timings["answer"][0])
        self.assertGreaterEqual(timings["launch_p"][0] - timings["p"][0], 3000)
        self.assertGreaterEqual(timings["sleep_before_p"][0], 4900)
        calls.clear()
        with patch.object(bench, "launch", return_value=contextlib.nullcontext(vm)):
            bench.restore(None, bench.RV, Path("memory"), timings, ping_only=True)
        self.assertEqual(calls, [b"B", "reply", b"M"])
        self.assertEqual(len(timings["p"]), 2)
        self.assertEqual(len(timings["f"]), 1)

    def test_restore_modes_and_unknown_byte(self):
        for byte, mode in ((b"F", "kvm-lazy"), (b"E", "eager"), (b"D", "demand")):
            calls = []
            vm = SimpleNamespace(command=calls.append, read_ack=lambda n: byte)
            self.assertEqual(bench.restore_mode(vm), mode)
            self.assertEqual(calls, [b"M"])
        vm.read_ack = lambda n: b"?"
        with self.assertRaisesRegex(RuntimeError, "unexpected restore mode"):
            bench.restore_mode(vm)

    def test_probe_loss_never_retries_a_save(self):
        # The first short pulse has unrelated scheduler noise. The second
        # short pulse and the following long pulse have matching guest gaps.
        commands = []
        messages = iter([b"gap 90000\n", b"gap 25000\r\n", b"gap 55000\n"])
        vm = SimpleNamespace(command=commands.append, gap=lambda seconds: 0,
                             serial=lambda t: next(messages) if t == 0.3 else b"")
        fake = iter(v * 1_000_000 for ms in (25, 25, 55) for v in (0, 0, 1, ms, ms + 1))
        with patch.object(bench, "CLOCK", side_effect=fake), patch.object(bench.time, "sleep"):
            probes = bench.clock_probes(vm, bench.RV)
        self.assertEqual(commands, [b"P", b"U"] * 3)
        self.assertEqual([p["matched_ms"] for p in probes], [None, 25, 55])
        trial = dict(probe_source="last_timed_save", probe_ms=55, clock_probes=probes)
        report.validate_probes(trial)
        probes[-1]["gaps_ms"] = [4]
        with self.assertRaisesRegex(ValueError, "does not match"):
            report.validate_probes(trial)

    def current_report(self):
        # Tiny independent fixture, separate from measured results.
        env = dict(cpu="fixture", arch="test", kernel="test", filesystem="test", backend="KVM",
                   vcpus=1, mib=512, thp="unknown", versions={"bloodvm": "test", "firecracker": "test"},
                   credentials=dict(euid=1000, cap_eff="0000"), host_logical_cpus=4, host_mem_kib=16777216,
                   host_page_bytes=4096, userfaultfd=dict(present=False, unprivileged_sysctl=0))
        records = {name: [dict(instances=14 if name == bench.BV else 8, credentials=env["credentials"])]
                   for name in report.NAMES}
        trial = dict(snapshot_ms=[1], overwrite_ms=[1], allocated_bytes=512, fresh_allocated_bytes=512,
                     state_allocated_bytes=0, verified_idle_snapshot=True, restore_modes=["kvm-lazy"],
                     restore_us=dict(answer=[1], p=[2], s=[3], w=[4], f=[5], launch_answer=[6],
                                     launch_p=[7], sleep_before_p=[5000]))
        pulses = [dict(target_ms=t, held_ms=t, elapsed_ms=t+1, gaps_ms=[t], matched_ms=t) for t in (25, 55)]
        busy = dict(changed_4k_pages=[1], probe_ms=55, gap_ms=[0], total_ms=[2],
                    first_gap_ms=0, first_total_ms=2, quiet_gap_ms=0,
                    probe_source="last_timed_save", clock_probes=pulses)
        data = dict(snapshots={n: trial for n in report.NAMES},
                    live={r: {n: dict(busy, restore_mode="kvm-lazy" if n == bench.RV else "file")
                              for n in report.MODES} for r in report.RATES},
                    host_before=dict(load_average=[0.3]), host_after=dict(load_average=[0.45]))
        return dict(schema=2, environment=env, process_credentials=records, runs=1, checks=1, rounds=[data])

    def test_archived_report_requires_a_single_group(self):
        raw = self.current_report()
        text = report.render([raw], score=True)
        env = raw["environment"]
        for k in ("cpu", "arch", "kernel", "thp", "host_mem_kib", "host_logical_cpus",
                  "host_page_bytes", "userfaultfd"):
            del env[k]
        raw["publication_group"] = env["publication_group"] = "archive"
        env["userfaultfd_access"] = False
        env["credentials"].clear()  # Shared by the synthetic process records.
        env["credentials"].update(non_root=True, effective_capabilities=False)
        del raw["rounds"][0]["host_before"], raw["rounds"][0]["host_after"]
        published = report.render([raw], score=True)
        self.assertEqual(text.split("## Full snapshot")[1], published.split("## Full snapshot")[1])
        self.assertIn("without root or effective capabilities", published)
        self.assertNotIn("effective UID", published)
        other = deepcopy(raw)
        other["publication_group"] = other["environment"]["publication_group"] = "other"
        with self.assertRaises(ValueError):
            report.render([raw, other])

    def test_current_report_and_credential_validation(self):
        raw = self.current_report()
        records = raw["process_credentials"]
        trial = raw["rounds"][0]["snapshots"][bench.RV]
        text = report.render([raw])
        for expected in ("KVM lazy", "Unreported", "without root", "Process launch to guest reply"):
            self.assertIn(expected, text)
        self.assertIn("| Load acknowledgement p95 | 0.001 ms | 0.001 ms | 0.001 ms |", text)
        self.assertIn("| Process launch to load acknowledgement p95 | 0.006 ms | 0.006 ms | 0.006 ms |", text)
        for label, ms in (("New snapshot", 1), ("Overwrite", 1), ("Load to guest reply", 0.002),
                          ("Process launch to guest reply", 0.007), ("800 scattered accesses", 0.003),
                          ("Write 16 MiB of old memory", 0.004), ("First write to 256 MiB of free memory", 0.005)):
            self.assertIn(f"| {label} p95 | {ms:.3f} ms |", text)
        self.assertNotIn("First pause p95", text)
        self.assertNotIn("First elapsed p95", text)
        self.assertNotIn("Second elapsed p95", text)
        background = dict(raw, live_preparation="background")
        demand = dict(raw, live_preparation="on-demand")
        self.assertIn("excludes earlier background work", report.render([background]))
        self.assertIn("on the first live save request", report.render([demand]))
        with self.assertRaisesRegex(ValueError, "preparation modes"):
            report.render([background, demand])
        records[bench.FC][0]["instances"] = 7
        with self.assertRaisesRegex(ValueError, "Missing Firecracker credentials"):
            report.render([raw])
        records[bench.FC][0]["instances"] = 8
        trial["restore_us"]["launch_answer"] = [3]
        with self.assertRaisesRegex(ValueError, "Inconsistent process launch"):
            report.render([raw])

    def test_score_requires_complete_data_and_strict_unrounded_lead(self):
        raw = self.current_report()
        row = raw["rounds"][0]
        # The idle fixture initially shares one record across all three monitors.
        trial = row["snapshots"][bench.RV] = deepcopy(row["snapshots"][bench.RV])
        trial["snapshot_ms"] = [0.99999]  # A win even though it prints as 1.000.
        for live in row["live"]["5"].values():
            live.update(first_gap_ms=5, gap_ms=[6], first_total_ms=5, total_ms=[10])
        row["live"]["5"][bench.RV].update(first_gap_ms=1, gap_ms=[2], first_total_ms=4)
        row["live"]["5"][report.PREPARED].update(first_gap_ms=0, first_total_ms=3)
        # Two idle wins, plus repeat median, p95 and maximum. No credit for
        # tied elapsed times, missing first/overall pauses or losing to prepared.
        text = report.render([raw], score=True)
        self.assertIn("| All | 5 | 30 | 12 | 16.7% |", text)
        self.assertIn("| Maximum | 1 | 1 | 5 | 100.0% |", text)
        self.assertNotIn("## Timing score", report.render([raw]))

    def test_first_and_second_live_percentiles_use_rounds(self):
        raw = self.current_report()
        raw["checks"] = 2
        raw["rounds"] = [deepcopy(raw["rounds"][0]) for _ in range(20)]
        for i, row in enumerate(raw["rounds"], 1):
            for modes in row["live"].values():
                for live in modes.values():
                    live.update(first_gap_ms=i, first_total_ms=i+10, gap_ms=[i+1],
                                total_ms=[i+100], changed_4k_pages=[1, 2])
        for records in raw["process_credentials"].values():
            records[0]["instances"] *= 20
        text = report.render([raw])
        self.assertIn("rank 19 of 20 rounds", text)
        self.assertIn("second and later elapsed use the same samples", text)
        self.assertIn("600 monitor processes", text)
        self.assertIn("All 240 busy guests", text)
        for rate in ("0", "5", "Unlimited"):
            for label, value in (("First pause", 19), ("First elapsed", 29), ("Second elapsed", 119),
                                 ("Later elapsed", 119), ("Later pause", 20)):
                self.assertIn(f"| {rate} | {label} p95 | {value}.000 |", text)
        raw["rounds"][0]["live"]["5"][bench.RV]["first_gap_ms"] = 0
        text = report.render([raw])
        self.assertIn("| 5 | First pause p95 | Unreported (19/20) | 19.000 | 19.000 | 19.000 | Incomplete |", text)
        self.assertIn("| 5 | First elapsed p95 | 29.000 |", text)

        # With two repeats, the second save and pooled repeat distributions diverge.
        raw["runs"] = 2
        for row in raw["rounds"]:
            trial = row["snapshots"][bench.RV]  # All monitors share the tiny fixture's idle record.
            for array in (trial["snapshot_ms"], trial["overwrite_ms"], trial["restore_modes"],
                          *trial["restore_us"].values()):
                array.append(array[0])
            for modes in row["live"].values():
                for live in modes.values():
                    live["gap_ms"].append(2)
                    live["total_ms"].append(500)
        for records in raw["process_credentials"].values():
            records[0]["instances"] += 20
        text = report.render([raw])
        self.assertIn("| 0 | Second elapsed p95 | 119.000 |", text)
        self.assertIn("| 0 | Later elapsed p95 | 500.000 |", text)
        self.assertNotIn("same samples", text)
        raw["rounds"].pop()
        for records in raw["process_credentials"].values():
            records[0]["instances"] = records[0]["instances"] // 20 * 19
        text = report.render([raw])
        for label in ("First pause", "First elapsed", "Second elapsed"):
            self.assertNotIn(label + " p95", text)
        self.assertIn("Later elapsed p95", text)

    def test_report_rejects_failed_probes_and_mismatched_hosts(self):
        # Synthetic input for formatting and validation only.
        idle = dict(snapshot_ms=[1], overwrite_ms=[1], allocated_bytes=512, fresh_allocated_bytes=512,
                    state_allocated_bytes=0, verified_idle_snapshot=True,
                    restore_us={key: [1] for key in ("answer", "p", "s", "w", "f")})
        busy = dict(changed_4k_pages=[1], probe_ms=25, gap_ms=[0], total_ms=[2],
                    first_gap_ms=0, first_total_ms=2, quiet_gap_ms=0)
        data = dict(snapshots={name: idle for name in report.NAMES},
                    live={rate: {mode: busy for mode in report.MODES} for rate in report.RATES})
        env = dict(cpu="fixture", arch="test", kernel="test", filesystem="test", backend="KVM",
                   vcpus=1, mib=512, thp="unknown", versions={"bloodvm": "test", "firecracker": "test"})
        raw = dict(environment=env, runs=1, checks=1, rounds=[data])
        self.assertIn("&lt;0.500", report.render([raw]))
        old = deepcopy(raw)
        old["publication_group"] = old["environment"]["publication_group"] = "legacy"
        for key in ("cpu", "arch", "kernel", "thp"):
            del old["environment"][key]
        archived = report.render([old])
        self.assertNotIn("without root", archived)
        self.assertNotIn("Userfaultfd was", archived)
        with self.assertRaisesRegex(ValueError, "userfaultfd"):
            report.render([dict(old, schema=2)])
        # Distinguish the second save from the later-sample median.
        raw["runs"] = 3
        idle["snapshot_ms"] = idle["overwrite_ms"] = [1] * 3
        idle["restore_us"] = {key: [1] * 3 for key in idle["restore_us"]}
        busy["gap_ms"], busy["total_ms"] = [0] * 3, [8, 6, 7]
        text = report.render([raw])
        self.assertIn("| 0 | Second elapsed | 8.000 |", text)
        self.assertIn("| 0 | Later elapsed | 7.000 |", text)
        self.assertIn("| 0 | Later pause | Unreported (0/3) |", text)
        busy["first_gap_ms"], busy["gap_ms"] = 12, [0, 3, 6]
        text = report.render([raw])
        self.assertIn("| 0 | First pause | 12.000 |", text)
        self.assertIn("| 0 | Later pause | 3.000 (2/3) |", text)
        self.assertIn("| 0 | Later pause p95 | Unreported (2/3) |", text)
        self.assertIn("| 0 | Later elapsed p95 | 8.000 |", text)
        self.assertIn("| 0 | Worst later pause | 6.000 (2/3) |", text)
        self.assertIn("| 0 | Worst overall pause | 12.000 (3/4) |", text)
        busy["gap_ms"] = [1, 3, 6]
        self.assertIn("| 0 | Later pause p95 | 6.000 |", report.render([raw]))
        with self.assertRaisesRegex(ValueError, "differ"):
            report.render([raw, dict(raw, environment=dict(env, arch="different"))])
        busy["probe_ms"] = 0
        with self.assertRaisesRegex(ValueError, "probe"):
            report.render([raw])


if __name__ == "__main__":
    unittest.main()
