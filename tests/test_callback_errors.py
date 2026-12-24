"""An assertion in an emulator callback has to fail the test. See tests/callback_errors.py.
SPDX-License-Identifier: GPL-2.0-only
"""
import ctypes as C
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tests import callback_errors  # noqa: E402

RETURN = 0xE12FFF1E.to_bytes(4, "little")
EMULATOR = "GFX_UNICORN_LIB" in os.environ and "GFX_STOCK_RAM" in os.environ


def wrong(*_):
    assert False, "callback"


class CallbackErrors(unittest.TestCase):
    def quiet(self):
        saved, sys.__unraisablehook__ = sys.__unraisablehook__, lambda info: None
        self.addCleanup(setattr, sys, "__unraisablehook__", saved)

    def test_kept_and_raised_once(self):
        self.quiet()
        C.CFUNCTYPE(None)(wrong)()
        with self.assertRaisesRegex(AssertionError, "callback"):
            callback_errors.raise_first()
        callback_errors.raise_first()

    def test_nobody_looks(self):
        code = "import ctypes\n{}\ndef wrong(): assert False\nctypes.CFUNCTYPE(None)(wrong)()\nprint('done')"
        for line, result in (("", 0), ("from tests import callback_errors", 1)):
            r = subprocess.run([sys.executable, "-B", "-c", code.format(line)], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual((r.returncode, r.stdout), (result, "done\n"), r.stderr)

    @unittest.skipUnless(EMULATOR, "needs GFX_UNICORN_LIB and GFX_STOCK_RAM")
    def test_both_guests(self):
        self.quiet()
        from tests.isp_guest import Guest, library
        sys.path.insert(0, str(ROOT / "tests"))
        import arm_guest
        with tempfile.TemporaryDirectory() as tmp:
            g = Guest(library(os.environ["GFX_UNICORN_LIB"], tmp), RETURN * 0x1000, b"")
            g.call(0x1000)
            g.on(0x1000, wrong)
            with self.assertRaisesRegex(AssertionError, "callback"):
                g.call(0x1000)
            e = arm_guest.E()
            e.w(0x7000000, RETURN)
            e.call(0x7000000)
            e.hook(wrong, 0x7000000, 0x7000000)
            with self.assertRaisesRegex(AssertionError, "callback"):
                e.call(0x7000000)


if __name__ == "__main__":
    unittest.main()
