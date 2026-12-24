"""Offline 2.13 eye hook and host regression tests. SPDX-License-Identifier: GPL-2.0-only"""
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import features
from patch import _encode_hooks, _enc_arm_branch, build_parser

ROOT = Path(__file__).resolve().parents[1]


class EyeHooks(unittest.TestCase):
    def test_options_and_stock_guards(self):
        args = build_parser().parse_args([])
        self.assertFalse(args.eye_retry)
        self.assertEqual(args.eye_window, 40)
        target = 0x008982F0
        ram = bytearray(0x025A8E3C)
        struct.pack_into("<I", ram, 0x025A8E38, _enc_arm_branch(0x025A8E38, 0x025A7A4C, link=True))
        struct.pack_into("<I", ram, 0x025A7A90, 0xE3A03028)

        def encode(retry=False, window=40, enabled=("af_capture",)):
            return _encode_hooks(ram, {"gfx_eye_pair_retry": target}, list(enabled),
                                 debug_gate=False, debug_gate_va=0,
                                 eye_retry=retry, eye_window=window)

        with patch.object(features, "HOOK_SPECS", ()):
            self.assertEqual(encode(), [])
            self.assertEqual(encode(True)[0].new, _enc_arm_branch(0x025A8E38, target, link=True))
            self.assertEqual(encode(False, 36)[0].new, 0xE3A03024)
            self.assertEqual(len(encode(True, 36)), 2)
            for options in [(True, 40, ()), (False, 36, ()), (False, 32)]:
                with self.assertRaises(ValueError):
                    encode(*options)
            for address in (0x025A8E38, 0x025A7A90):
                ram[address] ^= 1
                with self.assertRaisesRegex(ValueError, "Stock opcode mismatch"):
                    encode(True, 36)
                ram[address] ^= 1

    @unittest.skipUnless(shutil.which("clang"), "host Clang unavailable")
    def test_host_eye_search(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name, source in (("eye5_picker", "pro_stock_cdaf_eye5_neon"),
                                 ("eye_retry", "pro_eye_retry"), ("af_options", "pro_af_options")):
                with self.subTest(name=name):
                    exe = Path(tmp) / name
                    subprocess.run(["clang", "-DGFX_HOST_BUILD", "-O1", "-g",
                                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                                    "-Ipayload/src", f"tests/test_{name}.c",
                                    f"payload/src/{source}.c", "-o", exe], cwd=ROOT, check=True)
                    subprocess.run([exe], check=True)
