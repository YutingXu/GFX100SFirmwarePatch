"""JPEG hook routing and private profile copies. SPDX-License-Identifier: GPL-2.0-only"""
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import features
from patch import _enc_arm_branch, _encode_hooks


class JpegProfiles(unittest.TestCase):
    def test_still_branch(self):
        hook = next(h for h in features.HOOK_SPECS if h.name == "jpeg_rc_param_get")
        self.assertEqual((hook.addr, hook.is_bl, hook.target),
                         (0x0229CF8C, True, "gfx_pro_tramp_jpeg_rc_param_get"))
        self.assertFalse(any(h.addr == 0x0233C4E0 for h in features.HOOK_SPECS))
        ram = bytearray(hook.addr+4)
        struct.pack_into("<I", ram, hook.addr, _enc_arm_branch(hook.addr, 0x02322148, link=True))
        target = features.TRAMP_ADDR + 8*features.AAPCS_SYM_ORDER.index(hook.target)

        def encode(*enabled):
            return _encode_hooks(ram, {hook.target: target}, list(enabled), debug_gate=False,
                                 debug_gate_va=0)

        with patch.object(features, "HOOK_SPECS", (hook,)):
            self.assertEqual(encode(), [])
            self.assertEqual(encode("stills")[0].new, _enc_arm_branch(hook.addr, target, link=True))
            ram[hook.addr] ^= 1
            with self.assertRaisesRegex(ValueError, "Stock opcode mismatch"):
                encode("stills")

    @unittest.skipUnless(shutil.which("clang"), "host Clang unavailable")
    def test_private_profiles(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "profiles"
            subprocess.run(["clang", "-std=c11", "-O1", "-Ipayload/src",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "tests/test_jpeg_profiles.c", "-o", exe],
                           cwd=Path(__file__).resolve().parents[1], check=True)
            subprocess.run([exe], check=True)
