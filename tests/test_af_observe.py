# SPDX-License-Identifier: GPL-2.0-only
"""Stock opcode and opt-in boundaries for 2.13 AF result diagnostics."""
import struct
import unittest
from unittest.mock import patch

import features
from patch import _encode_hooks, _enc_arm_branch, build_parser


class ObserveAF(unittest.TestCase):
    def test_optional_calls(self):
        self.assertFalse(build_parser().parse_args(["--feature-tests"]).af_observe)
        hooks = features.AF_OBSERVE_HOOKS
        stock = (0x02266af8, 0x02259c9c, 0x0225e11c)
        ram = bytearray(max(h.addr for h in hooks) + 4)
        targets = {}
        for i, (h, dst) in enumerate(zip(hooks, stock, strict=True)):
            self.assertEqual(h.exp_orig, _enc_arm_branch(h.addr, dst, link=True))
            struct.pack_into("<I", ram, h.addr, h.exp_orig)
            targets[h.target] = 0x898ac0+32*i
        with patch.object(features, "HOOK_SPECS", ()):
            def run(enable, trials=True, groups=("af_capture",)):
                return _encode_hooks(ram, targets, groups, debug_gate=False,
                                     debug_gate_va=0, feature_tests=trials, af_observe=enable)
            self.assertEqual(run(False), [])
            self.assertEqual(run(False, False), [])
            with self.assertRaisesRegex(ValueError, "AF observation"):
                run(True, False)
            with self.assertRaisesRegex(ValueError, "AF observation"):
                run(True, True, ())
            for h, edit in zip(hooks, run(True), strict=True):
                self.assertEqual(edit.new, _enc_arm_branch(h.addr, targets[h.target], link=True))
                ram[h.addr] ^= 1
                with self.assertRaisesRegex(ValueError, "Stock opcode mismatch"):
                    run(True)
                ram[h.addr] ^= 1


if __name__ == "__main__":
    unittest.main()
