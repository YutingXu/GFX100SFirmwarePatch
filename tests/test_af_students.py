# SPDX-License-Identifier: GPL-3.0-only
import ctypes as ct
import importlib.util
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


class PackedKernelTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("clang"), "requires Clang")
    def test_packed_requantization(self):
        # Exercise the fallback too, including bias overflow, negative products,
        # small shifts, saturation and half-way rounding.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = Path(__file__).resolve().parents[1]/"payload/src"
            wrapper = root/"check.c"
            wrapper.write_text("""
#include "pro_subject_cnn.c"
int check(int a, int b, int m, unsigned char s, unsigned relu) {
    return requant_i32_to_i8(a,b,m,s,relu);
}
""")
            lib = root/"check.so"
            subprocess.run(["clang", "-std=c11", "-shared", "-fPIC", "-O3",
                            "-DGFX_SUBJECT_SPECIALIST_BENCH", "-DGFX_SUBJECT_PACKED_BENCH",
                            "-I", src, wrapper, "-o", lib], check=True)
            check = ct.CDLL(str(lib)).check
            check.argtypes = [ct.c_int32]*3+[ct.c_ubyte, ct.c_uint]
            check.restype = ct.c_int
            rng = random.Random(792)
            for shift in [*range(32), 255]:
                scale = 1 << (31+min(30, shift))
                for relu in (0, 1):
                    cases = [(1, 2**31-1, 2**30), (-1, -2**31, -2**31),
                             (0, 1 << min(30, shift), 2**30), (0, 0, 0)]
                    for _ in range(80):
                        cases.append((rng.randint(-1048576, 1048576),
                                      rng.randint(-32768, 32767), rng.randint(-2**31, 2**31-1)))
                    for a, b, m in cases:
                        prod = (a+b)*m
                        q = (abs(prod)+scale//2)//scale
                        wanted = max(0 if relu else -128, min(127, -q if prod < 0 else q))
                        self.assertEqual(check(a, b, m, shift, relu), wanted)


@unittest.skipUnless(sys.version_info >= (3, 10) and all(importlib.util.find_spec(k)
                     for k in ("PIL", "numpy", "onnx", "onnxruntime")), "optional ONNX tools")
class StudentTests(unittest.TestCase):
    def test_calibration_counts_unique_images_and_targets(self):
        from tools.af_scale_fit import select
        from tools.eval_af_students import choose_floor
        neg = [[500]+[0]*99, [400]+[0]*99]
        floors, alarms = select([[300, 0], [300, 200]], neg)
        self.assertEqual(alarms, 1)
        self.assertLessEqual(floors[1], .20)
        self.assertEqual(choose_floor([250, 260]+[0]*98), (.26, 1))
        with self.assertRaises(ValueError):
            choose_floor([])

    def test_every_class_changes_but_box_filters_stay_frozen(self):
        import numpy as np
        import onnx
        from onnx import helper, numpy_helper
        from PIL import Image
        from tools.bird_student import transfer
        for mode, count in (("animal", 9), ("vehicle", 4), ("bird", 1)):
            tensors = []
            for i in range(4):
                for key, dims in (("weight", (2, 1, 1)), ("bias", ())):
                    tensors.append(numpy_helper.from_array(np.zeros((count+32, *dims), "f"),
                                                           f"head.gfl_cls.{i}.{key}"))
            student = helper.make_model(helper.make_graph([], "test", [], [], initializer=tensors))
            helper.set_model_props(student, {"subject": mode})
            logits = np.zeros((1, count+32, 2, 2), "f")
            teacher = logits.copy()
            teacher[:, :count] = np.linspace(.1, 1, count)[None, :, None, None]
            features = np.ones((1, 2, 2, 2), "f")
            with tempfile.TemporaryDirectory() as tmp, patch("tools.bird_student.session") as build:
                photo = Path(tmp)/"one.png"
                Image.new("RGB", (4, 4)).save(photo)
                build.side_effect = [lambda _: [teacher]*4, lambda _: [logits]*4+[features]*4]
                counts = transfer(student, student, [photo], mode)
            self.assertEqual(counts, [[4]*count]*4)
            for tensor in student.graph.initializer:
                a = numpy_helper.to_array(tensor)
                self.assertTrue(np.all(a[:count] > 0))
                self.assertTrue(np.all(np.diff(a[:count], axis=0) > 0))
                self.assertFalse(a[count:].any())

    def test_mode_specific_ticket_and_crop(self):
        import numpy as np
        from PIL import Image
        from tools.run_af_stream import engine, replay
        from tools.bird_refine import local_search
        sizes = []
        def detect(frame):
            sizes.append(frame.size)
            # Same full-frame rectangle under both coordinate systems.
            box = (36, 36, 24, 24) if frame.width == 128 else (24, 24, 48, 48)
            return [(990, box)]
        clip = [((2048, 2048, 1024, 1024, 990), np.zeros((128, 128), "uint8"),
                 Image.new("RGB", (128, 128)))]*9
        for mode in (4, 5):
            sizes.clear()
            with tempfile.TemporaryDirectory() as tmp:
                step, size = engine(Path(tmp))
                results, events, _, _ = replay(None, "test", detect, step, size, 2,
                    mode=mode, clip=clip, cropper=local_search, full_until_lock=True, adaptive=True)
            self.assertEqual(sizes, [(128, 128), (128, 128), (64, 64)])
            self.assertEqual(results["matches"], 4)
            self.assertEqual(int.from_bytes(events[0][0][4:8], "little"), mode)
