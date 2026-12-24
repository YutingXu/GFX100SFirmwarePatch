"""Synthetic GFX100S HYB2 boot regressions. SPDX-License-Identifier: GPL-2.0-only"""
from hashlib import sha256
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
import zlib

from packer import hyb2_sd_pack as hyb
from packer.build_payload import discover_toolchain
from patch import _build_image, build_parser
import verify


def digest(data):
    return sha256(data).hexdigest()


class QuickBoot(unittest.TestCase):
    a = bytes(range(256))
    b = bytes(4) + a[4:16] + bytes(4) + a[20:-4] + bytes(4)

    def payload(self, a, b, *, quick=True, extra=0):
        ram = bytes(256)
        regions = [
            hyb.OverlayRegion("a", hyb.SLOT_A_BASE, a),
            hyb.OverlayRegion("b", hyb.SLOT_B_BASE, b),
        ]
        if extra:
            regions.append(hyb.OverlayRegion("arena", 0x860000, bytes(extra)))
        with patch.multiple(hyb, ID_CHECK_1_ADDR=0, ID_CHECK_2_ADDR=64,
                            ID_CHECK_1_SHA256=digest(bytes(36)), ID_CHECK_2_SHA256=digest(bytes(180))):
            return hyb._build_payload(ram, hyb.ModOverlay(regions, []), quick_boot=quick)

    def test_default_and_trace_are_independent(self):
        parser = build_parser()
        for args in ([], ["--boot-trace"], ["--no-quick-boot"], ["--boot-trace", "--no-quick-boot"], ["--quick-boot"]):
            opts = parser.parse_args(args)
            self.assertEqual(opts.quick_boot, "--no-quick-boot" not in args)
            self.assertEqual(opts.boot_trace, "--boot-trace" in args)
            self.assertEqual(opts.read_mode, "fast")

    def test_sparse_and_identical_slots(self):
        normal = self.payload(self.a, self.b, quick=False)
        compact = self.payload(self.a, self.b)
        hdr = struct.unpack_from("<20I", compact)
        self.assertEqual(hdr[6], hdr[8])
        self.assertEqual(hdr[5], 2)  # First two words share a 12-byte gap.
        self.assertEqual(len(normal) - len(compact), 256 - (2 * 12 + 20 + 4))
        self.assertEqual(hdr[2], zlib.crc32(compact[12:]))
        for data in (normal, compact):
            self.assertEqual(verify.hyb2_slots(data), (self.a, self.b))
        identical = self.payload(self.a, self.a)
        self.assertEqual(len(normal) - len(identical), len(self.a))
        self.assertEqual(verify.hyb2_slots(identical), (self.a, self.a))

    def test_fallback_to_separate_sources(self):
        meta_size = struct.unpack_from("<I", self.payload(self.a, self.b, quick=False), 12)[0]
        full = hyb.HYBRID_META_MAX_BYTES - meta_size - 12
        for b, extra in ((self.b, full), (bytes(256), 0), (self.b[:-4], 0), (b"", 0)):
            payload = self.payload(self.a, b, extra=extra)
            self.assertEqual(payload, self.payload(self.a, b, quick=False, extra=extra))
            self.assertEqual(verify.hyb2_slots(payload), (self.a, b))

    def test_reject_invalid_slot_runs(self):
        raw = self.payload(self.a, self.b)
        h = struct.unpack_from("<20I", raw)
        for off, value in ((h[17], hyb.SLOT_A_BASE), (h[17], hyb.SLOT_B_BASE - 4),
                           (h[17] + 4, len(self.b) + 4), (h[17] + 8, h[3]),
                           (h[17] + 12, hyb.SLOT_B_BASE), (0x24, len(self.b) - 4)):
            with self.subTest(offset=off, value=value), self.assertRaises(ValueError):
                corrupt = bytearray(raw)
                struct.pack_into("<I", corrupt, off, value)
                verify.hyb2_slots(corrupt)

    def test_independent_pair_and_slot_checks(self):
        raw = self.payload(self.a, self.b)
        ids = (("one", 0, 36, digest(bytes(36))), ("two", 64, 180, digest(bytes(180))))
        manifest = {"flash_writes": 0, "regions": [
            {"address": hex(base), "size": len(slot), "sha256": digest(slot)}
            for base, slot in ((hyb.SLOT_A_BASE, self.a), (hyb.SLOT_B_BASE, self.b))
        ]}
        with TemporaryDirectory() as tmp, patch.object(verify, "ID_CHECKS", ids):
            path = Path(tmp)
            boot = bytes(verify.HYB2_OFFSET) + raw
            init = bytearray(0x4800)
            struct.pack_into("<II", init, 0x4784, len(boot), zlib.crc32(boot))
            (path / "ffinit.bin").write_bytes(init)
            (path / "ffboot.bin").write_bytes(boot)
            (path / "manifest.json").write_text(json.dumps(manifest))
            self.assertEqual(verify.verify_card_dir(path)[0], [])
            manifest["regions"][1]["sha256"] = digest(self.a)
            (path / "manifest.json").write_text(json.dumps(manifest))
            self.assertIn("Reconstructed slot", verify.verify_card_dir(path)[0][0])
            (path / "ffboot.bin").write_bytes(bytes([1]) + boot[1:])
            self.assertIn("different ffboot.bin", verify.verify_card_dir(path)[0][0])

    def test_slicing_tables_match_ieee(self):
        t = struct.unpack("<1024I", hyb._slicing_tables())
        data = bytes(range(256)) * 10
        crc = 0xffffffff
        for i in range(0, len(data), 4):
            word = crc ^ struct.unpack_from("<I", data, i)[0]
            crc = (t[768 + (word & 255)] ^ t[512 + ((word >> 8) & 255)]
                   ^ t[256 + ((word >> 16) & 255)] ^ t[word >> 24])
            self.assertEqual(crc ^ 0xffffffff, zlib.crc32(data[:i + 4]))

    def test_helper_placement(self):
        try:
            discover_toolchain()
        except RuntimeError as exc:
            self.skipTest(str(exc))
        base = hyb.HYBRID_STUB_BASE
        for quick, trace in ((True, False), (False, True), (True, True)):
            loader = bytearray(verify.HYB2_OFFSET)
            struct.pack_into("<448I", loader, base, *hyb.HYBRID_STUB_WORDS)
            original = bytes(loader)
            hyb._install_boot_helpers(loader, quick, trace, None)
            self.assertEqual(len(loader), len(original))
            self.assertEqual(loader[:base], original[:base])
            self.assertEqual(loader[base+0x100:base+0x400], original[base+0x100:base+0x400])
            self.assertEqual(loader[base+0x5f0:base+0x624], original[base+0x5f0:base+0x624])
            self.assertEqual(loader[0x21000:0x22000], hyb._slicing_tables() if quick else bytes(4096))
            for offset in (0x004, 0x0b8, 0x418, 0x598, 0x4c8, 0x624, 0x678):
                at = base + offset
                enabled = trace if offset in (0x004, 0x0b8, 0x418, 0x598) else quick
                if enabled:
                    op = 0xea if offset in (0x598, 0x624, 0x678) else 0xeb
                    dest = hyb._decode_branch(loader, at, op)
                    self.assertTrue(0x20700 <= dest < 0x21000)
                else:
                    self.assertEqual(loader[at:at+4], original[at:at+4])

    def test_instruction_cache_option(self):
        self.assertTrue(build_parser().parse_args([]).loader_icache)
        self.assertFalse(build_parser().parse_args(["--no-loader-icache"]).loader_icache)
        try:
            discover_toolchain()
        except RuntimeError as exc:
            self.skipTest(str(exc))
        base = hyb.HYBRID_STUB_BASE
        def built(**k):
            loader = bytearray(verify.HYB2_OFFSET)
            struct.pack_into("<448I", loader, base, *hyb.HYBRID_STUB_WORDS)
            hyb._install_boot_helpers(loader, k.pop("quick", False), k.pop("trace", False), None, **k)
            return loader
        for k in ({}, {"quick": True}, {"room": True}, {"quick": True, "trace": True, "room": True}):
            off, on = built(**k), built(**k, loader_icache=True)
            changed = {i for i in range(0, 448 * 4, 4) if off[base+i:base+i+4] != on[base+i:base+i+4]}
            moved = {0x4c8, 0x624, 0x678, 0x004, 0x0b8, 0x418, 0x598, 0x0bc, 0x4a8, 0x580}
            self.assertEqual(changed - moved, {0x00c, 0x0c0, 0x41c, 0x584})
            self.assertEqual(off[base+0x100:base+0x400], on[base+0x100:base+0x400])

    def test_start_marks_are_for_the_test_twin(self):
        parser = build_parser()
        self.assertFalse(parser.parse_args([]).start_marks)
        for args in (["--start-marks"], ["--start-marks", "--debug-gate"], ["--start-marks", "--test-twin", "--boot-trace"]):
            with self.subTest(args=args), self.assertRaisesRegex(ValueError, "start-marks"):
                _build_image(parser.parse_args(["--input", "none", "--output", "none", *args]))
        try:
            discover_toolchain()
        except RuntimeError as exc:
            self.skipTest(str(exc))
        base = hyb.HYBRID_STUB_BASE
        def built(**k):
            loader = bytearray(verify.HYB2_OFFSET)
            struct.pack_into("<448I", loader, base, *hyb.HYBRID_STUB_WORDS)
            hyb._install_boot_helpers(loader, True, False, None, True, True, **k)
            return loader
        off, on = built(), built(start_marks=True)
        self.assertNotIn(b"BTM1", off)
        self.assertIn(b"BTM1", on)
        places = {0x004, 0x044, 0x0b8, 0x0c4, 0x418, 0x4ac, 0x598}
        changed = {i for i in range(0, 448 * 4, 4) if off[base+i:base+i+4] != on[base+i:base+i+4]}
        moved = {0x4c8, 0x624, 0x678, 0x0bc, 0x4a8, 0x580, 0x00c, 0x0c0, 0x41c, 0x584}
        self.assertEqual(changed - moved, places)


if __name__ == "__main__":
    unittest.main()
