#!/usr/bin/env python3
"""Exercise the SSH runner locally. No SSH executable or network is used."""
import argparse
import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from linux import remote


class RemoteTests(unittest.TestCase):
    def test_archive_is_source_only(self):
        archive = io.BytesIO(remote.source_archive())
        with tarfile.open(fileobj=archive, mode="r:gz") as tar:
            self.assertEqual(tar.getnames(), list(remote.SOURCES))
            self.assertIn("linux/prior.py", tar.getnames())
            for script in ("restore_series", "restore_trio", "save_series", "gap_probe"):
                self.assertIn("linux/" + script + ".py", tar.getnames())
                self.assertIn("linux/" + script + "_test.py", tar.getnames())
            for member in tar:
                name = Path(member.name)
                self.assertFalse(name.is_absolute() or any(p.startswith(".") for p in name.parts))
                self.assertIn(name.parts[0], {"src", "linux", "Makefile", "tests", "scripts", "LICENSES"})
                self.assertTrue(member.isfile())
                self.assertEqual(bool(member.mode & 0o111), name.suffix == ".sh")
                self.assertNotIn(b"\r\n", tar.extractfile(member).read())

    def test_reject_untrusted_arguments(self):
        for transform, text in ((remote.host, "-Ffile"), (remote.host, "user@host;pwd"),
                                (remote.snapdir, "/tmp/$(pwd)"), (remote.snapdir, "/a/../b"),
                                (remote.snapdir, "relative"), (remote.positive, "0"),
                                (remote.positive, "2 RUNS=3")):
            with self.assertRaises(argparse.ArgumentTypeError):
                transform(text)

    def test_check_only_sends_single_script(self):
        with patch.object(remote.subprocess, "run") as ssh:
            remote.main(["user@example", "--check-only"])
            self.assertEqual(ssh.call_args.args[0][-2:], ["user@example", "python3 -"])
            self.assertEqual(ssh.call_args.kwargs["input"], remote.source("linux/check.py"))

    def test_result_links_and_paths_are_rejected(self):
        for name, kind in (("../results.json", tarfile.REGTYPE), ("results.json", tarfile.SYMTYPE)):
            stream = io.BytesIO()
            with tarfile.open(fileobj=stream, mode="w:") as tar:
                entry = tarfile.TarInfo(name)
                entry.type = kind
                tar.addfile(entry)
            with self.assertRaisesRegex(ValueError, "Unexpected result"):
                remote.collect(stream, Path("unused"))

    @unittest.skipUnless(os.name == "posix", "local SSH stand-in uses the Linux shell interface")
    def test_fake_ssh_success_failure_and_cleanup(self):
        # Emulate just the remote shell locally. Replace make and never invoke ssh.
        run = subprocess.run
        (remote.ROOT / "build").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=remote.ROOT / "build") as temp:
            home = Path(temp).resolve()
            config, output = home / "ssh config", home / "collected"
            config.write_text("Host bench-host\n")
            make = home / "make"
            make.write_text("""#!/bin/sh
set -eu
test "$*" = 'kvm-compare RUNS=2 ROUNDS=1 CHECKS=1 SNAPDIR=/dev/shm'
test -x linux/assets.sh && test -f linux/driver.mk && test -f scripts/baseline.py
test ! -f .git/config && test ! -e .assets && test ! -e build
if test -e "$HOME/fail"; then exit 27; fi
mkdir -p build/linux
echo '{"environment":{"backend":"KVM"},"rounds":[{"fixture":true}]}' > build/linux/results.json
echo 'Fixture report' > build/linux/summary.md
""")
            make.chmod(0o700)

            def local_ssh(argv, **kwargs):
                self.assertEqual(argv[0], "ssh")
                self.assertEqual(argv[-5:-1], ["-F", str(config), "--", "bench-host"])
                self.assertTrue(argv[-1].startswith("sh -c "))
                return run(["/bin/sh", "-c", argv[-1]], cwd=home,
                           env={"HOME": str(home), "PATH": f"{home}:/usr/bin:/bin"}, **kwargs)

            args = ["bench-host", "--runs", "2", "--rounds", "1", "--ssh-config", str(config),
                    "--output-dir", str(output)]
            with patch.object(remote.subprocess, "run", side_effect=local_ssh), \
                    contextlib.redirect_stdout(io.StringIO()):
                remote.main(args)
                self.assertEqual((output / "summary.md").read_text().strip(), "Fixture report")
                self.assertTrue(json.loads((output / "results.json").read_text())["rounds"][0]["fixture"])
                self.assertEqual(list(home.glob("tachyonvm.*")), [])
                (home / "fail").touch()
                with self.assertRaisesRegex(SystemExit, "status 27"):
                    remote.main(args)
                self.assertEqual(list(home.glob("tachyonvm.*")), [])
                self.assertEqual((output / "summary.md").read_text().strip(), "Fixture report")


if __name__ == "__main__":
    unittest.main()
