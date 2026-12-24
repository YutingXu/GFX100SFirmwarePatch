# SPDX-License-Identifier: GPL-2.0-only
"""The space table must match the real limits, and a full area must stop the build with useful words."""

from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

import features
from packer import build_payload, hyb2_sd_pack, space


class Space(unittest.TestCase):
    def test_sizes(self):
        a = {n: x.bytes for n, x in space.AREAS.items()}
        self.assertEqual({features.SLOT_CAP_BYTES, build_payload.SLOT_CAP_BYTES, hyb2_sd_pack.SLOT_MAX_BYTES}, {a["slot"]})
        self.assertEqual({features.ROOM_CAP_BYTES, build_payload.ROOM_CAP_BYTES, hyb2_sd_pack.ROOM_MAX_BYTES}, {a["room"]})
        self.assertEqual({features.ROOM_SHARED_BYTES, build_payload.ROOM_SHARED_BYTES, hyb2_sd_pack.ROOM_SHARED[1]}, {a["shared room"]})
        self.assertEqual(build_payload.MENU_ARENA_LIMIT - build_payload.MENU_ARENA_ADDR, a["menu tables"])
        self.assertEqual(build_payload.IMMUTABLE_LIMIT - build_payload.IMMUTABLE_ADDR, a["fixed code"])
        self.assertIn(f"ASSERT(. <= 0x{build_payload.SHARED_STATE_ADDR + a['shared state']:08x}",
                      build_payload._linker_script(build_payload.SLOT_A_BASE))

    def test_full(self):
        used = {n: x.bytes for n, x in space.AREAS.items()}
        rows = space.table(used, 1 << 20)
        self.assertTrue(all(r["low"] for r in rows if r["area"] != "boot file"))
        for name in used:
            with self.assertRaisesRegex(ValueError, f"The {name} is full by 1. .*To make space"):
                space.table({**used, name: used[name] + 1 + (name == "boot file") * (1 << 20)}, 1 << 20)
        with self.assertRaises(ValueError):
            space.table({"slot": 0}, 1)

    def test_link_errors(self):
        script = build_payload._linker_script(build_payload.SLOT_A_BASE, room=(features.ROOM_A_BASE, ("x.o",), ()))
        for text, name in space.LINK_ERRORS.items():
            line = next(l for l in script.splitlines() if "ASSERT" in l and text in l)
            self.assertTrue(space.explain(line).startswith(f"The {name} is full"), line)

    def test_code_goes_to_the_slot(self):
        self.assertFalse(set(features.TRIAL_SOURCES) & set(features.ROOM_SOURCES))


if __name__ == "__main__":
    unittest.main()
