# SPDX-License-Identifier: GPL-3.0-only
import ctypes as ct
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from tools.gf50_replay import BLOCKS, inspect
from tools.bench_af_motor import HARNESS
from tools.bird_refine import local_search


class MotorTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("clang"), "requires host Clang")
    def test_motor(self):
        src = Path(__file__).resolve().parents[1]/"payload/src"
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/"motor"
            subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-I", src, src/"pro_af_motor.c", src/"pro_af_follow.c",
                            Path(__file__).with_suffix(".c"), "-o", exe], check=True)
            subprocess.run([exe], check=True)

    @unittest.skipUnless(shutil.which("clang"), "requires host Clang")
    def test_motor_traces(self):
        here = Path(__file__).resolve().parent
        src = here.parent/"payload/src"
        cases = json.loads((here/"fixtures/af_motor.json").read_text())["simulation"]
        self.assertEqual(len(cases), 6)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path/"trial.c").write_text(HARNESS)
            subprocess.run(["clang", "-std=c11", "-O2", "-shared", "-fPIC", "-I", src,
                            src/"pro_af_motor.c", src/"pro_af_follow.c", path/"trial.c",
                            "-o", path/"trial.so"], check=True)
            replay = ct.CDLL(str(path/"trial.so")).replay_motor
            replay.argtypes = [ct.c_void_p]*3 + [ct.c_uint]*2
            replay.restype = None
            for trial in cases:
                trace = trial["trace"]
                self.assertEqual(len(trace), 56)
                keys = ("ms", "position", "target", "ready", "visible")
                events = (ct.c_int32*280)(*(row[k] for row in trace for k in keys))
                goals = (ct.c_int32*112)()
                replay((ct.c_int32*27)(), events, goals, 56, trial["lead_ms"])
                self.assertEqual(list(goals), [r[k] for r in trace for k in ("action", "goal")])

    @unittest.skipUnless(shutil.which("clang"), "requires host Clang")
    def test_adaptive_sweep(self):
        from tools.af_motor_sweep import sweep
        report = sweep()
        self.assertFalse(report["arm_verified"])
        self.assertFalse(report["motor_calibrated"])
        self.assertEqual(report["frames"], 10368)
        self.assertEqual(len(report["trials"]), 108)
        scores = report["summary"]
        self.assertEqual(scores["steady"]["adaptive"], scores["steady"]["fixed"])
        for name in ("hold", "reversals"):
            self.assertLess(scores[name]["adaptive"], scores[name]["fixed"])
        self.assertTrue(all(row["peak"] <= 4000 for row in report["trials"]))

    def test_snapshot_consistency_and_privacy(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            data = {key: bytearray(n) for key, n in BLOCKS.items()}
            identity, optics = data["identity_128b"], data["opt_05528000"]
            identity[:6] = optics[11:17] = data["fbw_05548000"][:6] = b"LR110A"
            identity[8:16] = optics[:8] = b"FSSNW010"
            identity[16:34] = optics[58:76] = b"GF50mmF3.5 R LM WR"
            identity[80:88] = optics[20:28] = b"REDACTED"
            meta = {}
            for key, raw in data.items():
                (root/f"gf50_lens_{key}.bin").write_bytes(raw)
                meta["lens_"+key] = {"size": len(raw), "non_zero": sum(map(bool, raw))}
            (root/"gf50_f35_live_dump.json").write_text(json.dumps(meta))
            report = inspect(root)
            self.assertEqual(report["bytes"], 32992)
            self.assertFalse(report["motor_calibrated"])
            self.assertNotIn("REDACTED", json.dumps(report))
            optics[20] = 88
            (root/"gf50_lens_opt_05528000.bin").write_bytes(optics)
            with self.assertRaises(ValueError):
                inspect(root)
            (root/"gf50_lens_telemetry_86b.bin").write_bytes(bytes(86))
            with self.assertRaises(ValueError):
                inspect(root)

    def test_corner_crop_projection(self):
        class Frame:
            size = (640, 480)

            def crop(self, box):
                return box
        def detector(box):
            self.assertEqual(box, (320, 0, 640, 240))
            return [(801, (0, 0, 96, 96))]
        self.assertEqual(local_search(detector, (.99, .01))(Frame()), [(801, (48, 0, 48, 48))])
