#!/usr/bin/env python3
"""Run with python3 -B tests/api_test.py. Uses the CLI and Unix sockets, no guest or VM."""
import http.client
import json
import os
from pathlib import Path
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
API = ROOT / ("build/linux" if sys.platform == "linux" else "build") / "tachyonvm-api"


class SdkBootTests(unittest.TestCase):
    def test_sdk_boot_with_optional_read_only_image(self):
        with tempfile.TemporaryDirectory(dir="/tmp", prefix="sdk-boot-") as tmp:
            root = Path(tmp)
            # The stub records the effective board and exits at the boot command.
            binary = root / API.name
            binary.symlink_to(API)
            worker = root / "tachyonvm-api-worker"
            worker.write_bytes((ROOT / "tests/api_stub.py").read_bytes())
            worker.chmod(0o700)
            (root / "options").write_text(json.dumps({"fail_start": True}))
            image = root / "image"
            with image.open("xb") as stream:
                stream.truncate(2 << 20)
            medium = dict(id="tools_7", path_on_host=str(image), read_only=True, root_device=False)
            boot = dict(kernel_image_path=str(image), initrd_path=str(image), boot_args="console=null")
            for extra in ({}, {"pmem": []}, {"pmem": [medium]}):
                with self.subTest(extra=extra):
                    board = {"machine-config": dict(vcpu_count=2, mem_size_mib=256),
                             "boot-source": boot, **extra}
                    env = dict(os.environ, TACHYON_NO_STANDBY="1", TACHYON_SDK_BOOT=json.dumps(board))
                    launch = root / "launch"
                    launch.unlink(missing_ok=True)
                    result = subprocess.run([binary, "--api-sock", root / "api.sock", "--sdk-boot"],
                                            env=env, stdin=subprocess.DEVNULL, capture_output=True,
                                            text=True, timeout=5)
                    self.assertTrue(launch.exists(), result.stderr)
                    record = json.loads(launch.read_text())
                    self.assertEqual((record["op"], record["cpus"], record["ram_mib"]), ("B", 2, 256))
                    expected = [["pmem", "tools_7", str(image), "1"]] if extra.get("pmem") else []
                    self.assertEqual(record["board"], expected)

    def test_rejects_invalid_boards_before_opening_guest_files(self):
        with tempfile.TemporaryDirectory(dir="/tmp", prefix="sdk-boot-") as tmp:
            sock = Path(tmp) / "api.sock"
            args = [API, "--api-sock", sock, "--sdk-boot"]
            # Any attempt to open a boot file first would give a different error.
            missing = str(Path(tmp) / "absent")
            medium = dict(id="tools_7", path_on_host=missing, read_only=True, root_device=False)
            boot = dict(kernel_image_path=missing, initrd_path=missing, boot_args="console=null")
            board = {"machine-config": dict(vcpu_count=1, mem_size_mib=512),
                     "boot-source": boot, "pmem": [medium]}
            for payload, expected in [
                (None, "Expected SDK configuration"),
                (" " * 51201, "Expected SDK configuration"),
                (json.dumps({**board, "network-interfaces": []}), "Unsupported field"),
                (json.dumps({**board, "mmds-config": {}}), "Unsupported field"),
                (json.dumps({**board, "drives": []}), "Unsupported field"),
                (json.dumps({**board, "pmem": None}), "Expected at most one SDK image"),
                (json.dumps({**board, "pmem": [medium, medium]}), "Expected at most one SDK image"),
                (json.dumps({**board, "pmem": [dict(medium, id="../bad")]}), "Invalid device ID"),
                (json.dumps({**board, "pmem": [dict(medium, id="")]}), "Invalid device ID"),
                (json.dumps({**board, "pmem": [dict(medium, read_only=False)]}), "read-only non-root"),
                (json.dumps({**board, "pmem": [dict(medium, root_device=True)]}), "read-only non-root"),
                (json.dumps({**board, "boot-source": dict(boot, initrd_path=None)}), "Missing SDK guest image"),
                (json.dumps(board), "Missing or empty boot file"),
            ]:
                with self.subTest(expected=expected):
                    env = {**os.environ, "TACHYON_NO_STANDBY": "1"}
                    env.pop("TACHYON_SDK_BOOT", None)
                    if payload is not None:
                        env["TACHYON_SDK_BOOT"] = payload
                    result = subprocess.run(args, cwd=ROOT, env=env, stdin=subprocess.DEVNULL,
                                            capture_output=True, text=True, timeout=5)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(expected, result.stderr)
                    self.assertEqual(result.stdout, "")
                    self.assertFalse(os.path.lexists(sock))


class ApiTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(dir="/tmp", prefix="api-test-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.path = self.root / "api.sock"
        self.args = [API, "--api-sock", self.path, "--id", "demo"]
        self.proc = subprocess.Popen(self.args, cwd=ROOT, stdin=subprocess.DEVNULL,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.replaced = False
        self.addCleanup(self.stop)
        self.sock = self.connect()
        self.addCleanup(self.sock.close)

    def stop(self):
        self.proc.terminate()
        try:
            out, err = self.proc.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.communicate()
            raise
        self.assertEqual(self.proc.returncode, 0, err)
        self.assertEqual(out, b"", "HTTP activity leaked to the guest console")
        self.assertNotIn(b"Traceback", err)
        if self.replaced:
            self.assertEqual(self.path.read_bytes(), b"keep")
        else:
            self.assertFalse(os.path.lexists(self.path), "API socket leaked after SIGTERM")

    def connect(self):
        deadline = time.monotonic() + 5
        while True:
            sock = socket.socket(socket.AF_UNIX)
            sock.settimeout(5)
            try:
                sock.connect(str(self.path))
                return sock
            except (FileNotFoundError, ConnectionRefusedError):
                sock.close()
                if self.proc.poll() is not None or time.monotonic() >= deadline:
                    self.fail("API server did not start")
                time.sleep(0.01)

    @unittest.skipUnless(sys.platform == "linux" and os.uname().machine == "x86_64"
                         and os.access("/dev/kvm", os.R_OK | os.W_OK)
                         and API.with_name("tachyonvm-api-worker").exists()
                         and "TACHYON_NO_STANDBY" not in os.environ, "x86 KVM worker required")
    def test_standby_exit_before_configuration(self):
        children = Path(f"/proc/{self.proc.pid}/task/{self.proc.pid}/children")
        deadline = time.monotonic() + 5
        while not (pids := children.read_text().split()) and time.monotonic() < deadline:
            time.sleep(.01)
        self.assertEqual(len(pids), 1)
        os.kill(int(pids[0]), signal.SIGKILL)
        while children.read_text().strip() and time.monotonic() < deadline:
            time.sleep(.01)
        self.assertFalse(children.read_text().strip(), "Failed standby was not reaped")
        self.sock.sendall(b"GET / HTTP/1.1\r\nHost: localhost\r\n\r\n")
        self.assertEqual(self.response(self.sock, 200)["state"], "Not started")

    def response(self, sock, status):
        with http.client.HTTPResponse(sock) as response:
            response.begin()
            data = response.read()
            self.assertEqual(response.version, 11)
            self.assertEqual(response.status, status, data[:500])
            if status == 204:
                self.assertEqual(data, b"")
                return
            self.assertEqual(response.headers.get_content_type(), "application/json")
            self.assertEqual(int(response.getheader("Content-Length")), len(data))
            doc = json.loads(data)
            if status >= 400:
                self.assertIsInstance(doc["fault_message"], str)
                self.assertTrue(doc["fault_message"].strip())
            return doc

    def request(self, method, route, body=b"", status=None):
        # Keep using the same socket, even after errors. No HTTP auto-reconnect.
        if not isinstance(body, bytes):
            body = json.dumps(body).encode()
        headers = (f"{method} {route} HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\n"
                   f"Content-Length: {len(body)}\r\n\r\n")
        self.sock.sendall(headers.encode() + body)
        return self.response(self.sock, status or (200 if method == "GET" else 204))

    def test_identity_and_transactional_configuration(self):
        info = self.request("GET", "/")
        self.assertEqual((info["id"], info["state"]), ("demo", "Not started"))
        self.assertEqual(info["app_name"], "TachyonVM")
        self.assertTrue(info["vmm_version"].endswith("-tachyonvm"))
        self.assertEqual(self.request("GET", "/version")["firecracker_version"], "1.19.0")
        self.request("PUT", "/actions", {"action_type": "InstanceStart"}, 400)
        self.request("PATCH", "/vm", {"state": "Paused"}, 400)
        self.request("PUT", "/machine-config", {"vcpu_count": 1, "mem_size_mib": 512})
        self.request("PATCH", "/machine-config", {"track_dirty_pages": True})
        config = self.request("GET", "/machine-config")
        self.assertIs(config["track_dirty_pages"], True)
        self.assertEqual((config["vcpu_count"], config["mem_size_mib"]), (1, 512))
        for patch in ({"vcpu_count": 9}, {"vcpu_count": True}, {"mem_size_mib": 63},
                      {"mem_size_mib": 512.0}, {"smt": True}, {"huge_pages": "2M"},
                      {"track_dirty_pages": 1}, {"unknown": 1}):
            with self.subTest(patch=patch):
                self.request("PATCH", "/machine-config", {"track_dirty_pages": False, **patch}, 400)
                self.assertEqual(self.request("GET", "/machine-config"), config)
        self.request("PUT", "/machine-config", {"vcpu_count": 1}, 400)
        kernel, initrd = self.root / "Image", self.root / "initrd"
        kernel.write_bytes(b"kernel")
        initrd.write_bytes(b"initrd")
        boot = dict(kernel_image_path=str(kernel), initrd_path=str(initrd), boot_args="console=ttyS0")
        self.request("PUT", "/boot-source", boot)
        for change in ({"boot_args": "x" * 2048}, {"boot_args": "x\0y"}, {"kernel_image_path": str(self.root)},
                       {"initrd_path": str(self.root / "missing")}):
            self.request("PUT", "/boot-source", {**boot, **change}, 400)
        saved = self.request("GET", "/vm/config")
        self.assertEqual(saved["machine-config"], config)
        self.assertEqual(saved["boot-source"], boot)
        self.assertEqual(self.request("GET", "/")["state"], "Not started")

    def test_machine_limit_boundaries(self):
        for cpus, ram in ((1, 64), (8, 512)):
            self.request("PUT", "/machine-config", {"vcpu_count": cpus, "mem_size_mib": ram})
        before = self.request("GET", "/machine-config")
        self.assertEqual((before["vcpu_count"], before["mem_size_mib"]), (8, 512))
        for cpus, ram in ((0, 512), (9, 512), (8, 513), (1, 63)):
            self.request("PUT", "/machine-config", {"vcpu_count": cpus, "mem_size_mib": ram}, 400)
            self.assertEqual(self.request("GET", "/machine-config"), before)
        self.request("PUT", "/hotplug/memory", {"total_size_mib": 2048})
        self.request("PUT", "/hotplug/memory", {"total_size_mib": 2176}, 400)
        self.assertEqual(self.request("GET", "/vm/config")["memory-hotplug"]["total_size_mib"], 2048)

    def test_invalid_json_does_not_mutate_or_break_keepalive(self):
        self.request("PUT", "/mmds", {"key": "original"})
        for body in (b"", b"{", b"[]", b"null", b'{"x":"\xff"}', b'{"x":NaN}', b'{"x":Infinity}',
                     b'{"x":1,"x":2}', b'{"obj":{"k":1,"k":2}}', b"{}{}", br'{"x":"\ud800"}'):
            with self.subTest(body=body):
                self.request("PUT", "/mmds", body, 400)
                self.assertEqual(self.request("GET", "/mmds"), {"key": "original"})
        self.request("GET", "/", {}, 400)
        self.request("POST", "/machine-config", {}, 400)
        self.assertEqual(self.request("GET", "/")["id"], "demo")

    def test_bad_framing_closes_only_the_bad_connection(self):
        for header, status in (("Content-Length: -1", 400), ("Content-Length: 51201", 413),
                               ("Content-Length: 1\r\nContent-Length: 1", 400), ("Transfer-Encoding: chunked", 400)):
            with self.subTest(header=header), self.connect() as sock:
                sock.sendall(f"PUT /mmds HTTP/1.1\r\nHost: localhost\r\n{header}\r\n\r\n".encode())
                self.response(sock, status)
                self.assertEqual(sock.recv(1), b"")
        self.assertEqual(self.request("GET", "/mmds"), {})

    def test_mmds_nested_merge_and_limit(self):
        self.request("PATCH", "/mmds", {"new": 1}, 400)
        self.request("PUT", "/mmds", {"tags": {"keep": 1, "drop": 2}, "list": [1, 2], "remove": 3})
        self.request("PATCH", "/mmds", {"tags": {"drop": None, "new": 4}, "list": [9], "remove": None})
        self.assertEqual(self.request("GET", "/mmds"), {"tags": {"keep": 1, "new": 4}, "list": [9]})
        first = {"a": "a" * 26000}
        self.request("PUT", "/mmds", first)
        self.request("PATCH", "/mmds", {"b": "b" * 26000}, 400)
        self.assertEqual(self.request("GET", "/mmds"), first)

    def test_unsupported_devices_and_snapshot_options(self):
        for route in ("/drives/root", "/network-interfaces/eth0", "/vsock", "/balloon"):
            self.request("PUT", route, {}, 400)
        state, memory = self.root / "state", self.root / "ram"
        self.request("PUT", "/snapshot/create", dict(snapshot_type="Full", snapshot_path=str(state),
                                                     mem_file_path=str(memory)), 400)
        self.assertFalse(state.exists() or memory.exists())
        # A rejected configuration must still leave the instance eligible to load.
        self.request("PATCH", "/machine-config", {"track_dirty_pages": True, "vcpu_count": 9}, 400)
        self.assertIs(self.request("GET", "/machine-config")["track_dirty_pages"], False)
        state.write_bytes(b"{}")
        memory.write_bytes(b"not a guest")
        backend = dict(backend_type="File", backend_path=str(memory))
        load = dict(snapshot_path=str(state), mem_backend=backend)
        # Match the validation reason so a bad fixture alone cannot pass these checks.
        for patch, reason in ((dict(mem_file_path=str(memory)), "exactly one"),
                              (dict(mem_backend=dict(backend, backend_type="Uffd")), "File"),
                              (dict(enable_diff_snapshots=True, track_dirty_pages=False), "dirty"),
                              (dict(resume_vm=1), "boolean"), (dict(clock_realtime=True), "clock"),
                              (dict(huge_pages="2M"), "huge pages"),
                              (dict(drive_overrides=[{}]), "overrides"),
                              (dict(network_overrides=[{}]), "overrides"),
                              (dict(pmem_overrides=[{}]), "overrides")):
            with self.subTest(patch=patch):
                err = self.request("PUT", "/snapshot/load", {**load, **patch}, 400)
                self.assertIn(reason, err["fault_message"])
        self.request("PUT", "/snapshot/load", load, 400)
        self.assertEqual(self.request("GET", "/")["state"], "Not started")
        self.request("PATCH", "/machine-config", {"track_dirty_pages": True})
        error = self.request("PUT", "/snapshot/load", load, 400)
        self.assertIn("fresh instance", error["fault_message"])

    def test_logger_and_metrics(self):
        log, metrics = self.root / "log", self.root / "metrics"
        flush = {"action_type": "FlushMetrics"}
        self.request("PUT", "/actions", flush, 400)
        logger = dict(log_path=str(log), level="Info", show_level=True, show_log_origin=True)
        self.request("PUT", "/logger", logger)
        self.request("PUT", "/logger", dict(logger, level="Unknown"), 400)
        config = dict(metrics_path=str(metrics), emit_id=True, properties={"run": "smoke"})
        self.request("PUT", "/metrics", dict(config, properties={"run": 1}), 400)
        self.request("PUT", "/metrics", config)
        self.request("PUT", "/metrics", config, 400)
        saved = self.request("GET", "/vm/config")
        self.assertEqual((saved["logger"], saved["metrics"]), (None, None))
        # Both upstream monitors reject FlushMetrics before InstanceStart.
        self.request("PUT", "/actions", flush, 400)
        self.assertEqual(metrics.read_bytes(), b"")
        self.assertIn("Info tachyonvm-api GET /vm/config 200", log.read_text())
        self.assertIn("Error tachyonvm-api PUT /actions 400", log.read_text())

    def test_socket_ownership_and_non_clobber(self):
        self.request("GET", "/")
        original = self.path.lstat()
        self.assertTrue(stat.S_ISSOCK(original.st_mode))
        self.assertEqual(original.st_mode & 0o077, 0)
        for replace in (False, True):
            if replace:
                self.path.unlink()
                self.path.write_bytes(b"keep")
                self.replaced = True
            other = subprocess.run(self.args, cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, timeout=5)
            self.assertNotEqual(other.returncode, 0)
            if replace:
                self.assertEqual(self.path.read_bytes(), b"keep")
            else:
                self.assertTrue(os.path.samestat(original, self.path.lstat()))
            self.assertEqual(self.request("GET", "/")["id"], "demo")
        # Cleanup checks that the first server also preserves the replacement.


if __name__ == "__main__":
    unittest.main()
