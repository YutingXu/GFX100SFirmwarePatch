# SPDX-License-Identifier: GPL-3.0-only
import ctypes as ct
from pathlib import Path
import random
import shutil
import struct
import subprocess
import tempfile
import unittest

from tools.af_curve_quality import aggregate, examples, measure
from tools.af_task_audit import App, signed


class MeasurementTests(unittest.TestCase):
    def test_ambiguous_curves(self):
        sample = {k: measure(v) for k, v in examples().items()}
        self.assertEqual(sample["clean"]["first_minimum"], 4)
        self.assertEqual(sample["clean"]["agreeing_rows"], 3)
        self.assertIsNone(sample["edge"]["second_difference"])
        self.assertEqual(sample["flat"]["span"], 0)
        self.assertEqual(sample["repeated"]["first_minimum"], 2)
        self.assertEqual(sample["repeated"]["distant_margin"], 0)
        self.assertTrue(sample["repeated"]["tied"])
        self.assertEqual(sample["split"]["first_minimum"], 4)
        self.assertEqual(sample["split"]["agreeing_rows"], 0)

    def test_invalid_costs(self):
        for bad in ([], [[0]*4], [[1]*103], [[0]*5]*9, [[1]*5, [1]*6],
                    [[-1]*5], [[False]*5], [[1.0]*5], [[2**32]*5]):
            with self.assertRaises(ValueError):
                measure(bad)

    @unittest.skipUnless(shutil.which("clang"), "requires Clang")
    def test_existing_c_helpers(self):
        source = Path(__file__).resolve().parents[1]/"payload/src/pro_stock_3a_pdaf_neon.c"
        with tempfile.TemporaryDirectory() as tmp:
            lib = Path(tmp)/"curve.so"
            subprocess.run(["clang", "-std=c11", "-O2", "-shared", "-fPIC",
                            "-DGFX_3A_HOST_TEST", source, "-o", lib], check=True)
            dll = ct.CDLL(str(lib))
            accum = dll.gfx_pdaf_curve_accum_div_neon
            argmin = dll.gfx_pdaf_curve_argmin_neon
            u32 = ct.c_uint32
            ptr = ct.POINTER(u32)
            accum.argtypes = (ptr, ct.POINTER(ct.c_uint8), u32, u32, ptr)
            accum.restype = None
            argmin.argtypes = (ptr, u32, ptr)
            argmin.restype = u32
            rng = random.Random(0x213)
            for count in range(1, 9):
                for bins in (5, 7, 32, 101, 102):
                    for maximum in (7, 0xffffffff):
                        rows = [[rng.randint(0, maximum) for _ in range(bins)]
                                for _ in range(count)]
                        rows[0][0] = maximum
                        ids = (ct.c_uint8*count)(*reversed(range(count)))
                        raw = (u32*(102*count))()
                        for i, row in enumerate(rows):
                            raw[102*i:102*i+bins] = row
                        values = (u32*bins)()
                        accum(raw, ids, count, bins, values)
                        self.assertEqual(list(values), aggregate(rows))
                        low = u32()
                        idx = argmin(values, bins, ct.byref(low))
                        self.assertEqual(idx, measure(rows)["first_minimum"])
                        self.assertEqual(low.value, min(values))

    def test_synthetic_task_lookup(self):
        # Small synthetic switch with one conditional jump to an address pair.
        d = bytearray(256)
        struct.pack_into("<3Q", d, 8, 4096, len(d), 4160)
        struct.pack_into("<4I", d, 64, 0x7100001f | 21 << 10, 0x54000020,
                         0x90000000, 0x91000000 | 200 << 10)
        d[200:209] = b"TSK_TEST\0"
        app = App(d)
        self.assertEqual(app.task("TSK_TEST"), 21)
        self.assertEqual(signed(0x3ffffff, 26), -1)
        with self.assertRaises(ValueError):
            app.task("TSK_ABSENT")
        with self.assertRaises(ValueError):
            App(d[:-1])
        with self.assertRaises(ValueError):
            app.call(64, app)
