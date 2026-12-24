# SPDX-License-Identifier: GPL-2.0-only
"""The build must stop when our code points at memory stock uses while shooting."""
import struct
import unittest

from packer.hyb2_sd_pack import OverlayRegion, PatchWord
from packer.memory_guard import check_busy_memory

MOVT_R3 = 0xE3443050  # movt r3, #0x4050


class MemoryGuard(unittest.TestCase):
    def check(self, *words, edit=0):
        data = struct.pack(f"<{len(words)}I", *words)
        return check_busy_memory([OverlayRegion("slot", 0xE80000, data)], [PatchWord("w", 0x01000000, 0, edit)])

    def test_other_memory_passes(self):
        self.assertIn("0x40500000", self.check(0x404FFFFF, 0x40510000, 0xE3443051, 0xE3443040))

    def test_busy_memory_stops_the_build(self):
        for words, edit in (((0x40500000,), 0), ((0x4050FFFC,), 0), ((MOVT_R3,), 0), ((0,), 0x40500040), ((1, 2, 0x13443050), 0)):
            with self.assertRaisesRegex(ValueError, "camera is using"):
                self.check(*words, edit=edit)


if __name__ == "__main__":
    unittest.main()
