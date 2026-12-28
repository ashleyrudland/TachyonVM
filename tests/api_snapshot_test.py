"""Exercise snapshot file operations and lifecycle failures without a hypervisor."""
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import firecracker as api


class Memory:
    """Stand in for the worker only. All metadata and file operations are real."""
    payload = b"snapshot A"

    def save(self, staging):
        image = staging / "image"
        image.write_bytes(self.payload)
        return image


class Snapshots(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.state = self.root / "state"
        self.image = self.root / "ram"
        self.files = dict(snapshot_path=str(self.state), mem_file_path=str(self.image))
        self.vm = api.Instance("source")
        self.vm.state, self.vm.worker = "Paused", Memory()

    def test_requires_pause_and_full(self):
        self.vm.state = "Running"
        with self.assertRaisesRegex(ValueError, "Pause"):
            self.vm.save(self.files)
        self.vm.state = "Paused"
        for bad in (dict(snapshot_type="Diff"), dict(sync_snapshot_files=1), dict(other=True)):
            with self.assertRaises(ValueError):
                self.vm.save(dict(self.files, **bad))
        self.assertEqual(list(self.root.iterdir()), [])

    def test_restore_and_overwrite(self):
        self.vm.boot = dict(kernel_image_path="missing-kernel", initrd_path=None, boot_args=None)
        self.vm.save(self.files)
        self.assertEqual(self.state.stat().st_mode & 0o777, 0o600)
        self.vm.worker.payload = b"snapshot B"
        self.vm.save(self.files)
        self.assertEqual(self.image.read_bytes(), b"snapshot B")
        for auto in (False, True):
            restored = api.Instance("target")
            with patch.object(api, "Worker") as worker:
                restored.load(dict(self.files, resume_vm=auto, enable_diff_snapshots=False))
                worker.assert_called_once_with(None, restored.stop, self.image, not auto, None, None, ram_mib=api.DEFAULTS["mem_size_mib"])
                self.assertEqual(restored.state, "Running" if auto else "Paused")
                config = restored.dispatch("GET", "/vm/config", {})
                self.assertEqual(config["boot-source"], self.vm.boot)
                self.assertIs(config["machine-config"]["smt"], False)
                self.assertEqual(config["machine-config"]["mem_backend"]["backend_type"], "File")

    def test_optional_device_snapshot_does_not_replace_a_good_pair(self):
        self.vm.save(self.files)
        original = self.state.read_bytes(), self.image.read_bytes()
        self.vm.devices.put("entropy", None, {}, 128)
        self.vm.worker.payload = b"unrestorable"
        with self.assertRaisesRegex(ValueError, "virtio devices"):
            self.vm.save(self.files)
        self.assertEqual((self.state.read_bytes(), self.image.read_bytes()), original)

    def test_mixed_pair_or_invalid_backend(self):
        self.vm.save(self.files)
        fresh = api.Instance("target")
        backend = dict(backend_type="File", backend_path=str(self.image))
        modern = dict(snapshot_path=str(self.state), mem_backend=backend)
        with patch.object(api, "Worker") as worker:
            for bad in (dict(self.files, mem_backend=backend), dict(modern, resume_vm=1),
                        dict(modern, mem_backend=dict(backend, backend_type="Uffd")),
                        dict(modern, network_overrides=[{}]), dict(modern, huge_pages="2M")):
                with self.assertRaises(ValueError):
                    fresh.load(bad)
            self.image.write_bytes(b"snapshot B")
            with self.assertRaisesRegex(ValueError, "do not match"):
                fresh.load(modern)
            self.state.write_bytes(b"\0" * (api.LIMIT + 1))
            with self.assertRaisesRegex(ValueError, "Invalid snapshot"):
                fresh.load(modern)
            self.assertEqual(fresh.state, "Not started")
            worker.assert_not_called()

    def test_failure_to_publish_state_preserves_both_old_files(self):
        self.vm.save(self.files)
        old = self.state.read_bytes(), self.image.read_bytes()
        self.vm.worker.payload = b"new checkpoint"
        replace = Path.replace

        def fail_state(src, dst):
            if Path(dst) == self.state:
                raise OSError("simulated state rename error")
            return replace(src, dst)

        with patch.object(Path, "replace", fail_state):
            with self.assertRaisesRegex(OSError, "simulated"):
                self.vm.save(self.files)
        self.assertEqual(old, (self.state.read_bytes(), self.image.read_bytes()))
        self.assertEqual(set(self.root.iterdir()), {self.image, self.state})

    def test_cannot_alias_destinations(self):
        self.image.write_bytes(b"original")
        for name in ("same", "symlink", "hardlink"):
            state = self.root / name
            if name == "same":
                state = self.image
            elif name == "symlink":
                state.symlink_to(self.image)
            else:
                os.link(self.image, state)
            with self.assertRaises(ValueError):
                self.vm.save(dict(self.files, snapshot_path=str(state)))
            self.assertEqual(self.image.read_bytes(), b"original")

    def test_private_metadata_and_cross_directory_rename(self):
        self.vm.boot = {"kernel_image_path": "kernel-name"}
        self.vm.mmds = {"private": "metadata-never-saved"}
        self.vm.logger = {"log_path": "local-log-name"}
        other = self.root / "other"
        other.mkdir()
        self.vm.save(dict(self.files, mem_file_path=str(other / "image")))
        self.assertEqual((other / "image").read_bytes(), self.vm.worker.payload)
        state = self.state.read_text()
        self.assertNotIn(str(self.root), state)
        self.assertEqual(json.loads(state)["boot-source"], self.vm.boot)
        self.assertNotIn("metadata-never-saved", state)
        self.assertNotIn("local-log-name", state)
        self.assertEqual(self.state.stat().st_mode & 0o777, 0o600)
        self.assertEqual(json.loads(state)["format"], api.FORMAT)

    def test_failed_worker_start_leaves_instance_fresh(self):
        self.vm.save(self.files)
        fresh = api.Instance("target")
        with patch.object(api, "Worker", side_effect=RuntimeError("bad image")):
            with self.assertRaisesRegex(RuntimeError, "bad image"):
                fresh.load(self.files)
        self.assertIsNone(fresh.worker)
        self.assertEqual(fresh.machine, api.DEFAULTS)
        self.assertEqual(fresh.state, "Not started")


if __name__ == "__main__":
    unittest.main()
