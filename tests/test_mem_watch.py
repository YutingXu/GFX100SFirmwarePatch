"""SPDX-License-Identifier: GPL-2.0-only. The memory counters stay out of public builds."""
import struct
import unittest
from unittest.mock import patch

import features
from patch import _enc_arm_branch, _encode_hooks, build_parser


class MemoryCounters(unittest.TestCase):
    def test_developer_builds_only(self):
        self.assertFalse(build_parser().parse_args([]).mem_watch)
        hooks = features.MEM_WATCH_HOOKS
        stock = (0x012b6094, 0x012b6884)      # the still pools' calls lie too close to a power path
        ram = bytearray(0x02300000)
        targets = {h.target: 0x898800+8*i for i, h in enumerate(hooks)}
        for h, to in zip(hooks, stock, strict=True):
            self.assertEqual(h.exp_orig, _enc_arm_branch(h.addr, to, link=True))
            struct.pack_into("<I", ram, h.addr, h.exp_orig)
        with patch.object(features, "HOOK_SPECS", ()), patch.object(features, "AF_OBSERVE_HOOKS", ()):
            def run(on, groups=("stills", "af_capture"), **kw):
                return _encode_hooks(ram, targets, groups, debug_gate=False, debug_gate_va=0, mem_watch=on, **kw)
            self.assertEqual(run(False), [])
            for kw in ({}, {"feature_tests": False}):
                with self.assertRaisesRegex(ValueError, "developer build"):
                    run(True, **kw)
            with self.assertRaisesRegex(ValueError, "developer build"):
                run(True, groups=("af_capture",), test_twin=True)
            self.assertEqual([e.addr if hasattr(e, "addr") else e.address for e in run(True, test_twin=True)], [h.addr for h in hooks])


if __name__ == "__main__":
    unittest.main()
