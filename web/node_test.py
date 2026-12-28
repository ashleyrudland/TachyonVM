#!/usr/bin/env python3
"""Local live guest checks. Run make node-test on an Apple silicon Mac."""
import os
from pathlib import Path
import secrets
import tempfile
import unittest

from node_vm import GZIP, launch


class NodeIntegration(unittest.TestCase):
    def test_console(self):
        with launch(GZIP) as guest:
            guest.inspect()
            answer = guest.evaluate("console.log('Linux'); 6 * 7")
            self.assertEqual((answer["value"], answer["logs"]), (42, ["Linux"]))
            self.assertEqual(guest.evaluate("globalThis.n = 40")["value"], 40)
            self.assertEqual(guest.evaluate("globalThis.n += 2")["value"], 42)
            self.assertEqual(guest.evaluate("Promise.resolve(42)")["value"], 42)
            self.assertIn("SyntaxError", guest.evaluate("(()")["error"])
            self.assertIn("too large", guest.evaluate("'a'.repeat(5000)")["error"])
            with self.assertRaises(ValueError):
                guest.evaluate("x" * 5000)
            value = "abcde" * 300 + "🌍"
            self.assertEqual(guest.evaluate(repr(value))["value"], value)
            self.assertEqual(guest.evaluate("process.platform")["value"], "linux")

    def test_independent_restores(self):
        with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
            base = Path(tmp) / "base"
            private = "/tmp/js-" + secrets.token_hex(16)
            with launch() as vm:
                vm.snapshot(base)
            for _ in range(2):
                with launch(snapshot=base) as guest:
                    guest.inspect()
                    self.assertEqual(guest.evaluate("globalThis.n = (globalThis.n || 0) + 1")["value"], 1)
                    self.assertIs(guest.evaluate(f"require('fs').existsSync('{private}')")["value"], False)
                    guest.evaluate(f"require('fs').writeFileSync('{private}', 'private')")
                    self.assertEqual(guest.evaluate(f"require('fs').readFileSync('{private}', 'utf8')")["value"],
                                     "private")
                    self.assertFalse(Path(private).exists())
                    self.assertIn("EACCES", guest.evaluate("require('fs').writeFileSync('/app.js', 'x')")["error"])

    def test_timeout_tears_down_group(self):
        with launch() as guest:
            pid = guest.proc.pid
            with self.assertRaises(TimeoutError):
                guest.evaluate("for (;;) {}", timeout=.25)
        self.assertIsNotNone(guest.proc.returncode)
        with self.assertRaises(ProcessLookupError):
            os.killpg(pid, 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
