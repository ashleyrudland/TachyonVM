"""Exercise the 19 Firecracker device operations without a VM or a host TAP."""
from contextlib import ExitStack
import json
from pathlib import Path
import sys
import tempfile
import time
import unittest

from api_stub import server


MAX_DEVICES = 16


class DeviceRequests(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.root = Path(stack.enter_context(tempfile.TemporaryDirectory(dir="/tmp", prefix="api-board-")))
        self.disk = self.file("disk", 4096)
        self.vm = stack.enter_context(server(self.root / "api.sock"))
        self.request("PUT", "/machine-config", vcpu_count=1, mem_size_mib=256)

    def file(self, name, size):
        path = self.root / name
        with path.open("xb") as stream:
            stream.truncate(size)
        return str(path)

    def request(self, method, route, **body):
        return self.vm.request(method, route, None if method == "GET" else body)

    def config(self):
        return self.request("GET", "/vm/config")

    def reject(self, method, route, **body):
        # GET the complete configuration again, including nested rate limits.
        before = self.config()
        self.vm.request(method, route, None if method == "GET" else body, 400)
        self.assertEqual(self.config(), before)

    def command(self, *args):
        self.assertTrue(self.vm.commands, "Expected a worker device command")
        self.assertEqual(self.vm.commands[-1], [str(arg) for arg in args])

    def start(self, boot_args="console=ttyS0"):
        self.request("PUT", "/boot-source", kernel_image_path=self.file("Image", 64),
                     boot_args=boot_args)
        self.request("PUT", "/actions", action_type="InstanceStart")
        self.assertEqual(self.request("GET", "/")["state"], "Running")
        launch = self.vm.launch
        self.assertEqual((launch["op"], launch["cpus"], launch["ram_mib"]), ("B", 1, 256))
        return launch["args"], launch["board"]

    def test_disk_root_options_precede_init_arguments(self):
        self.request("PUT", "/drives/root", drive_id="root", path_on_host=self.disk,
                     is_root_device=True, is_read_only=True)
        args, _ = self.start("console=ttyS0 -- app --flag")
        self.assertEqual(args, "console=ttyS0 root=/dev/vda ro -- app --flag")

    def check_serial(self, data):
        serial = self.vm.root / "serial"
        until = time.monotonic() + 5
        while not serial.exists() or serial.stat().st_size < len(data):
            if time.monotonic() >= until:
                self.fail("Serial input stalled")
            time.sleep(0.01)
        self.assertEqual(serial.read_bytes(), data)
        return (self.vm.root / "batches").read_text().splitlines()

    @unittest.skipUnless(sys.platform == "linux", "Wide UART batches use the KVM worker")
    def test_serial_file_write_fits_one_batch(self):
        self.start()
        # A v2 file write with a 512-byte payload, path and offset.
        frame = (535).to_bytes(2, "little") + b"\x01W/tmp/bench.bin\0" + bytes(4) + bytes(range(256)) * 2
        self.vm.stdin.write(frame)
        self.vm.stdin.flush()
        self.assertEqual(self.check_serial(frame), ["W 535 535"])
        self.assertEqual(self.request("GET", "/")["state"], "Running")

    def test_serial_backpressure_and_pause(self):
        self.vm.serial_backpressure = True
        self.start()
        self.request("PATCH", "/vm", state="Paused")
        # Include every byte, even NUL and worker opcodes. On Linux fill
        # the entire input window in one atomic pipe write.
        data = bytes(range(256)) * 16 if sys.platform == "linux" else bytes(range(256)) * 2 + b"Q"
        self.vm.stdin.write(data)
        self.vm.stdin.flush()
        serial = self.vm.root / "serial"
        time.sleep(0.05)
        self.assertFalse(serial.exists())
        self.request("PATCH", "/vm", state="Resumed")
        batches = self.check_serial(data)
        if sys.platform == "linux":
            self.assertEqual(batches, ["W 4096 0", "W 4096 4092", "A 4 3", "T 1 1"])
        else:
            self.assertGreater(len(batches), 1)
        self.assertEqual(self.request("GET", "/")["state"], "Running")

    def test_block_root_order_limits_and_live_replacement(self):
        data = dict(drive_id="data", is_root_device=False, path_on_host=self.disk)
        self.request("PUT", "/drives/data", **data)
        base = self.config()["drives"][0]
        self.assertEqual((base["cache_type"], base["io_engine"], base["blk_size"]), ("Unsafe", "Sync", 512))
        self.assertIs(base["is_read_only"], False)
        self.reject("PATCH", "/drives/data", drive_id="data", path_on_host=self.disk)
        link = self.root / "link"
        link.symlink_to(self.disk)
        for change in (dict(drive_id="other"), dict(is_root_device=1), dict(io_engine="Async"),
                       dict(num_queues=2), dict(discard=True), dict(path_on_host=str(link)),
                       dict(path_on_host=self.file("partial", 511)), dict(cache_type="Bad"),
                       dict(path_on_host=self.file("line\nbreak", 512)), dict(extra=True)):
            with self.subTest(change=change):
                self.reject("PUT", "/drives/data", **{**data, **change})
        self.reject("PUT", "/drives/bad/id", **data)
        self.reject("PUT", "/drives/", **data)
        self.request("PUT", "/drives/root", drive_id="root", is_root_device=True, is_read_only=True,
                     path_on_host=self.file("root", 512), partuuid="a1-b2", cache_type="Writeback")
        self.reject("PUT", "/pmem/p", id="p", path_on_host=self.file("pmem", 2 << 20), root_device=True)
        bw = {"size": 8192, "refill_time": 100, "one_time_burst": 64}
        self.request("PUT", "/drives/data", **data, rate_limiter={"bandwidth": bw})
        args, board = self.start()
        self.assertEqual(args, "console=ttyS0 root=PARTUUID=a1-b2 ro")
        self.assertEqual([row[1] for row in board], ["root", "data"])
        self.assertEqual(board[0][3:5], ["1", "1"])
        self.assertEqual(board[1][5:], ["8192", "100", "64", "0", "0", "0"])
        self.reject("PUT", "/drives/data", **data)
        self.reject("PATCH", "/drives/data", drive_id="data")
        self.reject("PATCH", "/drives/data", drive_id="data", rate_limiter={"ops": {"size": 2}})
        self.assertEqual(self.vm.commands, [])
        replacement = self.file("replacement", 8192)
        body = dict(drive_id="data", path_on_host=replacement,
                    rate_limiter={"ops": {"size": 10, "refill_time": 500}})
        with self.vm.device_failure():
            self.reject("PATCH", "/drives/data", **body)
            self.assertEqual(len(self.vm.commands), 1)
        self.request("PATCH", "/drives/data", **body)
        self.assertEqual(len(self.vm.commands), 2)
        self.command("disk", "data", Path(replacement), 8192, 100, 64, 10, 500, 0)
        changed = self.config()["drives"][1]
        self.assertEqual(changed["path_on_host"], replacement)
        self.assertEqual(changed["rate_limiter"], {"bandwidth": bw, **body["rate_limiter"]})
        self.reject("DELETE", "/drives/data")

    def test_pmem_entropy_and_vsock(self):
        image = self.file("persistent", 2 << 20)
        self.request("PUT", "/pmem/p", id="p", root_device=True, path_on_host=image)
        self.reject("PUT", "/pmem/p", id="p", path_on_host=self.disk)
        self.reject("PUT", "/pmem/p", id="wrong", path_on_host=image)
        self.reject("PUT", "/pmem/p", id="p", path_on_host=image, rate_limiter={})
        self.reject("PUT", "/drives/d", drive_id="d", is_root_device=True, path_on_host=self.disk)
        self.request("PUT", "/entropy")
        self.assertEqual(self.config()["entropy"], {"rate_limiter": None})
        for bucket in ({"size": 1}, {"size": -1, "refill_time": 1}, {"size": 1, "refill_time": 0},
                       {"size": True, "refill_time": 1}, {"size": 1, "refill_time": 1, "unknown": 0}):
            self.reject("PUT", "/entropy", rate_limiter={"ops": bucket})
        self.request("PUT", "/entropy", rate_limiter={"ops": {"size": 7, "refill_time": 10}})
        uds = str(self.root / "stream")
        self.request("PUT", "/vsock", guest_cid=7, uds_path=uds)
        for change in (dict(guest_cid=2), dict(guest_cid=0xffffffff), dict(guest_cid=True),
                       dict(uds_path=image), dict(uds_path=uds + "x"*105), dict(vsock_id=4)):
            self.reject("PUT", "/vsock", **{"guest_cid": 7, "uds_path": uds, **change})
        self.assertFalse(Path(uds).exists())
        args, board = self.start()
        self.assertEqual(args, "console=ttyS0 root=/dev/pmem0 rw")
        self.assertEqual(board, [["pmem", "p", image, "0"],
                                 ["rng", "", "0", "0", "0", "7", "10", "0"],
                                 ["vsock", "", "7", uds]])
        self.reject("PATCH", "/pmem/p", id="p", rate_limiter={})
        self.reject("PUT", "/entropy")

    def test_balloon_configuration_statistics_and_hinting(self):
        self.reject("GET", "/balloon")
        self.request("PUT", "/balloon", amount_mib=192, deflate_on_oom=True)
        self.assertEqual(self.request("GET", "/balloon"), dict(amount_mib=192, deflate_on_oom=True,
                         stats_polling_interval_s=0, free_page_hinting=False, free_page_reporting=False))
        self.reject("PATCH", "/machine-config", mem_size_mib=128)
        self.reject("PATCH", "/balloon", amount_mib=10)
        self.reject("GET", "/balloon/statistics")
        for change in (dict(amount_mib=257), dict(amount_mib=True), dict(deflate_on_oom=1),
                       dict(stats_polling_interval_s=65536), dict(free_page_hinting="yes")):
            self.reject("PUT", "/balloon", **{"amount_mib": 32, "deflate_on_oom": False, **change})
        self.request("PUT", "/balloon", amount_mib=0, deflate_on_oom=False, stats_polling_interval_s=1,
                     free_page_hinting=True, free_page_reporting=True)
        self.assertEqual(self.start()[1], [["balloon", "", "0", "1", "0", "1", "1"]])
        self.reject("PATCH", "/balloon", amount_mib=-1)
        self.reject("PATCH", "/balloon/hinting/start", acknowledge_on_stop=1)
        self.assertEqual(self.vm.commands, [])
        with self.vm.device_failure():
            self.reject("PATCH", "/balloon", amount_mib=8)
            self.reject("PATCH", "/balloon/statistics", stats_polling_interval_s=2)
        self.request("PATCH", "/balloon", amount_mib=8)
        self.command("balloon", 8)
        self.request("PATCH", "/balloon/statistics", stats_polling_interval_s=2)
        self.command("interval", 2)
        saved = self.request("GET", "/balloon")
        self.assertEqual((saved["amount_mib"], saved["stats_polling_interval_s"]), (8, 2))
        self.vm.reply(2048, 1025, 2, 0xffffffff, (1 << 4) | (1 << 15), *range(16))
        self.assertEqual(self.request("GET", "/balloon/statistics"),
                         dict(target_pages=2048, actual_pages=1025, target_mib=8, actual_mib=4,
                              free_memory=4, direct_reclaim=15))
        self.request("PATCH", "/balloon/hinting/start")
        self.command("start", 1)
        self.assertEqual(self.request("GET", "/balloon/hinting/status"), {"host_cmd": 2})
        self.vm.reply(2048, 1025, 2, 0, (1 << 4) | (1 << 15), *range(16))
        self.assertEqual(self.request("GET", "/balloon/hinting/status"), {"host_cmd": 2, "guest_cmd": 0})
        self.request("PATCH", "/balloon/hinting/stop")
        self.command("stop")
        self.request("PATCH", "/balloon/hinting/start", acknowledge_on_stop=False)
        self.command("start", 0)

    def test_hotplug_size_and_worker_report_are_distinct(self):
        self.request("PUT", "/hotplug/memory", total_size_mib=512)
        self.reject("GET", "/hotplug/memory")
        self.reject("PATCH", "/hotplug/memory", requested_size_mib=4)
        for change in (dict(total_size_mib=0), dict(total_size_mib=257), dict(block_size_mib=3),
                       dict(slot_size_mib=64), dict(block_size_mib=256), dict(unknown=3)):
            self.reject("PUT", "/hotplug/memory", **{"total_size_mib": 512, **change})
        self.assertEqual(self.start()[1], [["memory", "", "512", "2", "128"]])
        for value in (-2, 3, 514, False):
            self.reject("PATCH", "/hotplug/memory", requested_size_mib=value)
        self.assertEqual(self.vm.commands, [])
        self.request("PATCH", "/hotplug/memory", requested_size_mib=256)
        self.command("memory", 256)
        self.vm.reply(128, 256)
        self.assertEqual(self.request("GET", "/hotplug/memory"),
                         dict(total_size_mib=512, slot_size_mib=128, block_size_mib=2,
                              plugged_size_mib=128, requested_size_mib=256))
        self.request("PATCH", "/hotplug/memory", requested_size_mib=0)
        self.command("memory", 0)

    def test_network_and_metadata(self):
        nic = dict(iface_id="eth0", host_dev_name="tap0", guest_mac="02:00:00:00:aa:01")
        if sys.platform != "linux":
            self.reject("PUT", "/network-interfaces/eth0", **nic)
            self.skipTest("TAP configuration requires Linux")
        self.request("PUT", "/network-interfaces/eth0", **nic)
        for change in (dict(mtu=67), dict(guest_mac="01:00:00:00:00:01"), dict(host_dev_name="x/y"),
                       dict(iface_id="different"), dict(rx_rate_limiter={"ops": {"size": 2}})):
            self.reject("PUT", "/network-interfaces/eth0", **{**nic, **change})
        self.reject("PUT", "/network-interfaces/eth1", iface_id="eth1", host_dev_name="tap0")
        self.reject("PUT", "/network-interfaces/eth1", iface_id="eth1", host_dev_name="tap1",
                    guest_mac=nic["guest_mac"].upper())
        self.request("PUT", "/mmds/config", network_interfaces=["eth0"])
        self.assertEqual(self.config()["mmds-config"], dict(version="V1", network_interfaces=["eth0"],
                         ipv4_address="169.254.169.254", imds_compat=False, disable_host_get=False))
        self.request("PUT", "/network-interfaces/eth0", **nic)
        self.assertIsNone(self.config()["mmds-config"])
        self.request("PUT", "/mmds/config", network_interfaces=["eth0"], version="V2",
                     imds_compat=True, disable_host_get=True)
        for change in (dict(network_interfaces=[]), dict(network_interfaces=["eth0", "eth0"]),
                       dict(network_interfaces=["missing"]), dict(version="V3"),
                       dict(ipv4_address="10.0.0.1"), dict(ipv4_address="169.254.255.1")):
            self.reject("PUT", "/mmds/config", **{"network_interfaces": ["eth0"], **change})
        self.request("PUT", "/mmds", text="safe\nwith\x1fseparators")
        self.vm.request("GET", "/mmds", status=405)
        _, board = self.start()
        self.assertEqual(len(board), 1)
        row = board[0]
        self.assertEqual(row[:5], ["net", "eth0", "tap0", nic["guest_mac"], "0"])
        self.assertEqual(row[17:20], ["169.254.169.254", "1", "1"])
        self.assertEqual(json.loads(row[20]), {"text": "safe\nwith\x1fseparators"})
        self.reject("PATCH", "/network-interfaces/eth0", iface_id="eth0", host_dev_name="tap1")
        update = dict(iface_id="eth0", tx_rate_limiter={"bandwidth": {"size": 1000, "refill_time": 500}})
        with self.vm.device_failure():
            self.reject("PATCH", "/network-interfaces/eth0", **update)
        self.request("PATCH", "/network-interfaces/eth0", **update)
        self.assertEqual(len(self.vm.commands), 2)
        self.command("net", "eth0", 0, 0, 0, 0, 0, 0, 1000, 500, 0, 0, 0, 0)
        self.assertEqual(self.config()["network-interfaces"], [{**nic, **update}])

    @unittest.skipUnless(sys.platform == "linux", "TAP configuration requires Linux")
    def test_live_metadata_is_published_once_for_all_interfaces(self):
        for i in range(2):
            self.request("PUT", f"/network-interfaces/eth{i}",
                         iface_id=f"eth{i}", host_dev_name=f"tap{i}")
        self.request("PUT", "/mmds/config", network_interfaces=["eth1", "eth0"])
        self.assertEqual(self.config()["mmds-config"]["network_interfaces"], ["eth0", "eth1"])
        self.request("PUT", "/mmds", old=1, keep=True)
        self.start()
        deep = {}
        for _ in range(130):
            deep = {"item": deep}
        self.reject("PUT", "/mmds", data=deep)
        self.assertEqual(self.vm.commands, [])
        with self.vm.device_failure():
            self.reject("PATCH", "/mmds", old=None, new=2)
            self.assertEqual(len(self.vm.commands), 1)
        self.assertEqual(self.request("GET", "/mmds"), {"old": 1, "keep": True})
        self.request("PATCH", "/mmds", old=None, new=2)
        self.assertEqual(len(self.vm.commands), 2)
        name, payload = self.vm.commands[-1]
        self.assertEqual(name, "mmds")
        self.assertEqual(json.loads(payload), {"new": 2, "keep": True})
        self.assertEqual(self.request("GET", "/mmds"), json.loads(payload))

    def test_device_limit_allows_replacement(self):
        for i in range(MAX_DEVICES):
            self.request("PUT", f"/drives/d{i}", drive_id=f"d{i}", is_root_device=False, path_on_host=self.disk)
        self.reject("PUT", "/entropy")
        self.request("PUT", "/drives/d0", drive_id="d0", is_root_device=True, path_on_host=self.disk)
        self.assertEqual(len(self.config()["drives"]), MAX_DEVICES)
        self.assertTrue(self.config()["drives"][0]["is_root_device"])


if __name__ == "__main__":
    unittest.main()
