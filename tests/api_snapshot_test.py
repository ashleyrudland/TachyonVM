"""Exercise the native HTTP server's checkpoint files with a stub vCPU worker."""
from contextlib import ExitStack
import json
import os
from pathlib import Path
import tempfile
import unittest

from api_stub import server


class Snapshots(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.root = Path(stack.enter_context(tempfile.TemporaryDirectory(dir="/tmp", prefix="api-save-")))
        self.out = self.root / "snapshots"
        self.out.mkdir()
        self.state = self.out / "state"
        self.image = self.out / "ram"
        self.files = dict(snapshot_path=str(self.state), mem_file_path=str(self.image))
        self.kernel = self.root / "Image"
        self.kernel.write_bytes(b"test kernel")
        self.vm = stack.enter_context(server(self.root / "source.sock"))
        self.vm.request("PUT", "/boot-source", {"kernel_image_path": str(self.kernel)})
        self.boot = self.vm.request("GET", "/vm/config")["boot-source"]

    def start(self, paused=True):
        self.vm.request("PUT", "/actions", {"action_type": "InstanceStart"})
        if paused:
            self.vm.request("PATCH", "/vm", {"state": "Paused"})

    def save(self, status=204, **changes):
        return self.vm.request("PUT", "/snapshot/create", dict(self.files, **changes), status)

    def pair(self):
        return self.state.read_bytes(), self.image.read_bytes()

    def test_requires_pause_and_full(self):
        self.start(paused=False)
        self.assertIn("Pause", self.save(400)["fault_message"])
        self.vm.request("PATCH", "/vm", {"state": "Paused"})
        for bad in (dict(snapshot_type="Diff"), dict(sync_snapshot_files=1), dict(other=True)):
            with self.subTest(bad=bad):
                self.save(400, **bad)
        self.assertEqual(list(self.out.iterdir()), [])

    def test_restore_and_overwrite(self):
        self.vm.request("PUT", "/machine-config", {"vcpu_count": 2, "mem_size_mib": 256})
        self.start()
        self.save()
        first = self.pair()
        self.vm.payload = b"snapshot B"
        self.save(sync_snapshot_files=False)
        self.assertNotEqual(self.state.read_bytes(), first[0])
        self.assertNotEqual(self.image.read_bytes(), first[1])
        self.assertEqual(self.image.read_bytes(), self.vm.payload)
        self.assertEqual(self.state.stat().st_mode & 0o777, 0o600)
        self.kernel.unlink()  # A restored VM does not need the original boot files.
        for auto in (False, True):
            with self.subTest(auto=auto), server(self.root / "target.sock") as vm:
                vm.request("PUT", "/snapshot/load", dict(self.files, resume_vm=auto, enable_diff_snapshots=False))
                self.assertEqual(vm.launch["op"], "L" if auto else "H")
                self.assertEqual(vm.launch["restored"], self.vm.payload)
                self.assertEqual((vm.launch["ram_mib"], vm.launch["cpus"]), (256, 2))
                self.assertEqual(vm.request("GET", "/")["state"], "Running" if auto else "Paused")
                config = vm.request("GET", "/vm/config")
                self.assertEqual(config["boot-source"], self.boot)
                self.assertIs(config["machine-config"]["smt"], False)
                self.assertEqual(config["machine-config"]["mem_backend"]["backend_type"], "File")

    def test_missing_device_state_does_not_replace_a_good_pair(self):
        self.vm.request("PUT", "/entropy", {})
        self.start()
        self.save()
        original = self.pair()
        self.vm.payload = b"unrestorable"
        self.vm.device_state = b""
        self.assertIn("Incomplete", self.save(400)["fault_message"])
        self.assertEqual(self.pair(), original)
        with server(self.root / "target.sock") as vm:
            vm.request("PUT", "/snapshot/load", self.files)
            self.assertEqual(vm.launch["restored"], original[1])
            self.assertTrue(vm.launch["state"])
            self.assertTrue(original[0].endswith(vm.launch["state"]))

    def test_mixed_pair_or_invalid_backend(self):
        self.start()
        self.save()
        state, image = self.pair()
        backend = dict(backend_type="File", backend_path=str(self.image))
        modern = dict(snapshot_path=str(self.state), mem_backend=backend)
        with server(self.root / "target.sock") as vm:
            for bad in (dict(self.files, mem_backend=backend), dict(modern, resume_vm=1),
                        dict(modern, mem_backend=dict(backend, backend_type="Uffd")),
                        dict(modern, network_overrides=[{}]), dict(modern, huge_pages="2M")):
                with self.subTest(bad=bad):
                    vm.request("PUT", "/snapshot/load", bad, 400)
            self.image.write_bytes(bytes([image[0] ^ 1]) + image[1:])
            error = vm.request("PUT", "/snapshot/load", modern, 400)
            self.assertIn("do not match", error["fault_message"])
            self.image.write_bytes(image)
            for bad in (b"", b"\0" * 4, b"\xff" * 4, state[:-1], state + b"extra"):
                self.state.write_bytes(bad)
                vm.request("PUT", "/snapshot/load", modern, 400)
            self.assertEqual(vm.request("GET", "/")["state"], "Not started")
            self.assertIsNone(vm.launch)
            self.state.write_bytes(state)
            vm.request("PUT", "/snapshot/load", modern)
            self.assertEqual(vm.launch["restored"], image)

    def test_failure_to_publish_state_preserves_both_old_files(self):
        self.start()
        self.save()
        old = self.pair()
        self.vm.payload = b"new checkpoint"
        # Unlink the open metadata staging file on 'S'. Its writes succeed,
        # then the second rename fails after the RAM image has been replaced.
        self.vm.unlink_staging = self.out
        error = self.save(400)
        self.assertIn("publish snapshot metadata", error["fault_message"])
        self.assertEqual(self.pair(), old)
        self.assertEqual(set(self.out.iterdir()), {self.image, self.state})
        self.image.unlink()
        self.state.unlink()
        self.save(400)
        self.assertEqual(list(self.out.iterdir()), [])

    def test_cannot_alias_destinations(self):
        self.start()
        alias = self.root / "alias"
        alias.symlink_to(self.out)
        self.save(400, snapshot_path=str(alias / self.image.name))
        self.assertFalse(self.image.exists())
        self.image.write_bytes(b"original")
        for name in ("same", "symlink", "hardlink"):
            state = self.out / name
            if name == "same":
                state = self.image
            elif name == "symlink":
                state.symlink_to(self.image)
            else:
                os.link(self.image, state)
            self.save(400, snapshot_path=str(state))
            self.assertEqual(self.image.read_bytes(), b"original")

    def test_case_insensitive_destinations_before_creation(self):
        if not (self.root / "IMAGE").exists():
            self.skipTest("Case-sensitive volume")
        self.start()
        self.save(400, snapshot_path=str(self.out / "RAM"))
        self.assertEqual(list(self.out.iterdir()), [])

    def test_destination_cannot_replace_guest_disk(self):
        disk = self.root / "disk"
        disk.write_bytes(b"d" * 512)
        os.link(disk, self.image)
        self.vm.request("PUT", "/drives/data", dict(drive_id="data", path_on_host=str(disk),
                                                   is_root_device=False))
        self.start()
        self.save(400)
        self.assertTrue(self.image.samefile(disk))
        self.assertFalse(self.state.exists())

    def test_private_metadata_and_cross_directory_rename(self):
        self.vm.request("PUT", "/mmds", {"private": "metadata-never-saved"})
        self.vm.request("PUT", "/logger", {"log_path": str(self.root / "local-log-name")})
        self.start()
        other = self.root / "other"
        other.mkdir()
        self.save(mem_file_path=str(other / "image"))
        self.assertEqual((other / "image").read_bytes(), self.vm.payload)
        state = self.state.read_bytes()
        end = 4 + int.from_bytes(state[:4], "little")
        doc = json.loads(state[4:end])
        self.assertEqual(doc["boot-source"], self.boot)
        self.assertNotIn(bytes(self.out), state)
        self.assertNotIn(b"metadata-never-saved", state)
        self.assertNotIn(b"local-log-name", state)
        self.assertEqual(self.state.stat().st_mode & 0o777, 0o600)
        self.assertTrue(doc["format"].startswith("TachyonVM-2/"))
        self.assertEqual(state[end:], self.vm.payload)

    def test_failed_worker_start_leaves_instance_fresh(self):
        self.start()
        self.save()
        with server(self.root / "target.sock") as vm:
            before = vm.request("GET", "/vm/config")
            vm.fail_start = True
            vm.request("PUT", "/snapshot/load", self.files, 400)
            self.assertEqual(vm.request("GET", "/vm/config"), before)
            self.assertEqual(vm.request("GET", "/")["state"], "Not started")
            vm.fail_start = False
            vm.request("PUT", "/snapshot/load", self.files)
            self.assertEqual(vm.request("GET", "/")["state"], "Paused")


if __name__ == "__main__":
    unittest.main()
