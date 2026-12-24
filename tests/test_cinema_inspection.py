# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the clip inspector without a camera or external media."""
from pathlib import Path
import hashlib
import json
import struct
import tempfile
import unittest

try:
    import numpy as np
except ImportError:
    np = None

if np is not None:
    from tools.check_cinema import (color_checks, encoder_readback, frame_stats, inspect, luma_summary,
                                    parse_sps, recorded_context, route1_observation, row_runs)


@unittest.skipIf(np is None, "requires numpy")
class CinemaInspectorTests(unittest.TestCase):
    def sps(self, triplet):
        fields = dict(pic_width_in_luma_samples=3840, pic_height_in_luma_samples=2160,
                      bit_depth_luma_minus8=2, bit_depth_chroma_minus8=2,
                      video_full_range_flag=1, colour_description_present_flag=int(triplet is not None))
        if triplet is not None:
            fields.update(zip(("colour_primaries","transfer_characteristics","matrix_coefficients"),triplet))
        return "\n".join(f"{i}   {key}   {x:b} = {x}" for i,(key,x) in enumerate(fields.items()))

    def test_hlg_signaling(self):
        sps = parse_sps(self.sps([9,18,9]))
        self.assertEqual((sps["luma_depth"], sps["chroma_depth"]), (10,10))
        self.assertTrue(all(color_checks([9,18,9], sps, "hlg").values()))
        self.assertFalse(all(color_checks([9,2,9], sps, "log14").values()))
        self.assertFalse(all(color_checks([9,18,9], sps, "log12").values()))

    def test_absent_signal_stays_absent(self):
        sps = parse_sps(self.sps(None))
        self.assertIsNone(sps["vui"])
        for profile in ("aces", "log15"):
            self.assertTrue(all(color_checks([2,2,2], sps, profile).values()))
        for profile in ("hlg", "param", "log12", "log14"):
            self.assertFalse(all(color_checks([2,2,2], sps, profile).values()))
        self.assertFalse(all(color_checks([9,18,9], sps, "hlg").values()))

    def test_missing_or_conflicting_header(self):
        for trace in (self.sps([1,2]), self.sps([9,2,9])+"\n"+self.sps([9,18,9]),
                      self.sps([9,2,9])+"\n"+self.sps(None)):
            with self.assertRaises(ValueError):
                parse_sps(trace)

    def test_runs_include_last_row(self):
        self.assertEqual(row_runs(np.zeros(4, dtype=bool))["longest"],0)
        self.assertEqual(row_runs(np.array([True,False,True,True]))["longest"],2)

    def test_full_clip_luma_percentiles_and_ceiling(self):
        hist = np.bincount([0, 920, 921, 1023], minlength=1024)
        self.assertEqual(luma_summary(hist), dict(samples=4, minimum=0, maximum=1023,
                         mean=716.0, p50=920, p95=1023, p99=1023,
                         codes_921_to_1023=2, code_1023=1))
        # More pixels than a 32-bit total can represent, with p99 on the lower code.
        hist = np.zeros(1024, dtype=np.int64)
        hist[[600, 1000]] = [4_950_000_000, 50_000_000]
        self.assertEqual(luma_summary(hist)["p99"], 600)
        for invalid in (np.zeros(1024), np.zeros(1025), -hist):
            with self.assertRaises(ValueError):
                luma_summary(invalid)

    def test_external_evidence_checks_supplied_extracts(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            source = b"original"
            movie = "clip.MOV"
            (d/(movie+".header")).write_bytes(source)
            record = dict(file=movie+".header", length=len(source), offset=0,
                          sha256=hashlib.sha256(source).hexdigest())
            clip = dict(name=movie, bytes=100, stable=True, parts=[record])
            (d/"manifest.json").write_text(json.dumps(dict(complete=True, clip=clip)))
            with self.assertRaisesRegex(ValueError, "Supplied header differs"):
                recorded_context(d, movie, "hlg", 100, None, 12, [40], {"header": b"modified"})

    def test_encoder_readback_is_distinct_from_achieved_rate(self):
        video = dict(width=4096, hvcc_level_idc=183, video_mbps=50.2777)
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self.assertIsNone(encoder_readback(d, {}, video, 50))
            manifest = dict(requested_mbps=50, requested_width=4096, receipts=[])
            def record(name, addr, data):
                p = d / (name+".bin")
                p.write_bytes(data)
                return dict(name=name, file=p.name, address=hex(addr), length=len(data),
                            sha256=hashlib.sha256(data).hexdigest())
            def rate(bps):
                return struct.pack("<5I", 0x1df851, 3, bps, 1, 6250000)
            for label in ("rec1", "rec2"):
                manifest["receipts"].append(record(label+"_br", 0x89e100, bytes([35, 0, 0, 0])))
                manifest["receipts"].append(record(label+"_rate_control", 0x2a4482c, rate(50000000)))
            r = encoder_readback(d, manifest, video, 50)
            self.assertEqual((r["reads"], r["target_bps"], r["peak_bits"]), (2, 50000000, 6250000))
            with self.assertRaisesRegex(ValueError, "Nominal"):
                encoder_readback(d, manifest, video, 75)
            with self.assertRaisesRegex(ValueError, "HEVC"):
                encoder_readback(d, manifest, dict(video, hvcc_level_idc=153), 50)
            changed = record("rec2_rate_control", 0x2a4482c, rate(75000000))
            with self.assertRaisesRegex(ValueError, "digest"):
                encoder_readback(d, manifest, video, 50)
            manifest["receipts"][-1] = changed
            with self.assertRaisesRegex(ValueError, "Encoder target"):
                encoder_readback(d, manifest, video, 50)
            manifest["receipts"].pop()
            with self.assertRaisesRegex(ValueError, "Missing"):
                encoder_readback(d, manifest, video, 50)

    def test_route_one_requires_two_readers_and_fresh_matches(self):
        with self.assertRaisesRegex(ValueError, "requires --evidence"):
            inspect(Path("clip.MOV"), "route1", 3840)
        snap = dict(status="observed", bucket="off", menu_pair=[1, 0])
        off = dict(menu_pair_valid=True, menu_pair=[1, 0], samples=51, unmatched=2)
        watch = dict(status="observed", version=3, buckets=dict(off=off))
        movie = dict(source_snapshot=snap, raw_watch=watch)
        previous = route1_observation(movie, (0, 0))
        self.assertEqual(previous, (51, 2))
        with self.assertRaisesRegex(ValueError, "advancing"):
            route1_observation(movie, previous)
        off.update(samples=52, unmatched=3)
        with self.assertRaisesRegex(ValueError, "matching notice"):
            route1_observation(movie, previous)
        off.update(samples=62, unmatched=2)
        self.assertEqual(route1_observation(movie, previous), (62, 2))
        snap["menu_pair"] = [0, 0]
        with self.assertRaisesRegex(ValueError, "route differs"):
            route1_observation(movie, previous)
        snap["menu_pair"] = [1, 0]
        watch["version"] = 2
        with self.assertRaisesRegex(ValueError, "V3"):
            route1_observation(movie, previous)

    def test_distinguish_flat_and_repeated_bands(self):
        plane = np.arange(64*128, dtype="<u2").reshape(64,128) % 1024
        def check(y):
            return frame_stats(y.tobytes() + bytes(64*128),128,64)
        self.assertFalse(check(plane)["inspect_bands"])
        flat = plane.copy()
        flat[-16:] = np.arange(16)[:,None]
        self.assertEqual(check(flat)["flat_luma"]["longest"],16)
        repeated = plane.copy()
        repeated[:17] = repeated[0]
        result = check(repeated)
        self.assertTrue(result["inspect_bands"])
        self.assertEqual(result["exact_repeated_rows"]["longest"],16)
        self.assertEqual(result["flat_luma"]["longest"],0)
        with self.assertRaises(ValueError):
            frame_stats(bytes(1),128,64)

