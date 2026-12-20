# SPDX-License-Identifier: GPL-3.0-only
import random
import shutil
import unittest

from tools.af_cadence import Box, controller, shifter, simulate


@unittest.skipUnless(shutil.which("clang"), "requires Clang")
class Cadence(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.shift = staticmethod(shifter())
        cls.follow = staticmethod(controller())

    def test_translation_and_preserved_size(self):
        a = random.Random(18).randbytes(128*128)
        b = bytes(128*2+4) + a[:-(128*2+4)]
        box = Box(2048, 2048, 1300, 1700, 800)
        self.assertGreaterEqual(self.shift(a, b, box), 2)
        self.assertEqual(list(box), [2176, 2112, 1300, 1700, 800])

    def test_flat_invalid_and_border(self):
        uniform = bytes(128*128)
        for x in (-1, 0, 2048, 4095, 4096):
            box = Box(x, 2048, 900, 900, 900)
            self.assertEqual(self.shift(uniform, uniform, box), 0)
            self.assertEqual(box[0], x)

    def test_time_in_flight_counts_towards_expiry(self):
        box = (2048, 2048, 900, 900, 900)
        rows = [(box, bytes(128*128), [box])]*12
        result = simulate(rows, self.follow, self.shift, 4, 2)
        self.assertEqual(result["arrived"], 3)
        # Source frames 4 and 8 arrive at 6 and 10. Frame 9 is stale.
        self.assertEqual(result["displayed"], 5)
        self.assertEqual(result["fixed"], result["shifted"])
        self.assertEqual(result["attempts"], 7)
        self.assertEqual(simulate(rows, self.follow, self.shift, 1, 5)["displayed"], 0)

    def test_loss_clears_display(self):
        box = (2048, 2048, 900, 900, 900)
        rows = [(box, bytes(128*128), [box] if i < 2 else []) for i in range(4)]
        result = simulate(rows, self.follow, self.shift, 1, 1)
        self.assertEqual(result["displayed"], 1)
        self.assertEqual(result["accepted"], 0)
