"""Extra room: packing, independent replay and rejects. SPDX-License-Identifier: GPL-2.0-only"""
from hashlib import sha256
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import features
from packer import build_payload as bp
from packer import hyb2_sd_pack as hyb
import verify


def digest(data):
    return sha256(data).hexdigest()


class Room(unittest.TestCase):
    slot_a = bytes(range(256)) * 8
    slot_b = bytes(8) + slot_a[8:]
    room_a = bytes(range(1, 65)) * 16
    room_b = room_a[:100] + b"BBBB" + room_a[104:]

    def payload(self, *, rooms=None, quick=True, extra=0, slot_b=None):
        regions = [hyb.OverlayRegion("a", hyb.SLOT_A_BASE, self.slot_a),
                   hyb.OverlayRegion("b", hyb.SLOT_B_BASE, self.slot_b if slot_b is None else slot_b)]
        for base, data in zip(hyb.ROOM_BASES, rooms if rooms is not None else (self.room_a, self.room_b)):
            if data:
                regions.append(hyb.OverlayRegion("room", base, data))
        if extra:
            regions.append(hyb.OverlayRegion("arena", 0x860000, bytes(extra)))
        with patch.multiple(hyb, ID_CHECK_1_ADDR=0, ID_CHECK_2_ADDR=64,
                            ID_CHECK_1_SHA256=digest(bytes(36)), ID_CHECK_2_SHA256=digest(bytes(180))):
            return hyb._build_payload(bytes(256), hyb.ModOverlay(regions, []), quick_boot=quick)

    def test_same_map_everywhere(self):
        self.assertEqual((features.ROOM_A_BASE, features.ROOM_B_BASE), hyb.ROOM_BASES)
        self.assertEqual((bp.ROOM_A_BASE, bp.ROOM_B_BASE), verify.ROOM_BASES)
        self.assertEqual(hyb.ROOM_BASES, verify.ROOM_BASES)
        self.assertEqual({features.ROOM_CAP_BYTES, bp.ROOM_CAP_BYTES, hyb.ROOM_MAX_BYTES}, {verify.ROOM_CAP_BYTES})
        shared = (features.ROOM_SHARED_BASE, features.ROOM_SHARED_BYTES)
        self.assertEqual(shared, (bp.ROOM_SHARED_BASE, bp.ROOM_SHARED_BYTES))
        self.assertEqual(shared, hyb.ROOM_SHARED)
        self.assertEqual(shared, verify.ROOM_SHARED)
        header = (Path(features.__file__).parent / "payload/src/pro_room.h").read_text()
        for name, value in (("A_BASE", hyb.ROOM_BASES[0]), ("B_BASE", hyb.ROOM_BASES[1]),
                            ("CAP_BYTES", hyb.ROOM_MAX_BYTES), ("SHARED_BASE", shared[0]),
                            ("SHARED_BYTES", shared[1])):
            line = next(s for s in header.splitlines() if s.startswith(f"#define PRO_ROOM_{name} "))
            self.assertEqual(int(line.split()[2].rstrip("u"), 16), value)

    def test_no_room_leaves_no_trace(self):
        raw = self.payload(rooms=(b"", b""))
        self.assertEqual(raw[0x50:0x60], bytes(16))
        self.assertEqual(verify.hyb2_images(raw), (self.slot_a, self.slot_b, b"", b""))
        self.assertNotIn("room", bp._linker_script(hyb.SLOT_A_BASE))

    def test_replay(self):
        want = (self.slot_a, self.slot_b, self.room_a, self.room_b)
        for quick in (False, True):
            self.assertEqual(verify.hyb2_images(self.payload(quick=quick)), want)
        other = self.room_b + bytes(range(64))
        self.assertEqual(verify.hyb2_images(self.payload(rooms=(self.room_a, other)))[3], other)

    def test_slot_b_moves_to_the_copy_list_when_metadata_is_full(self):
        raw = self.payload()
        meta = struct.unpack_from("<I", raw, 12)[0]
        # The arena fits, but not together with the slot B run.
        full = self.payload(extra=hyb.HYBRID_META_MAX_BYTES - meta)
        h = struct.unpack_from("<24I", full)
        self.assertEqual(h[6], h[8])
        self.assertEqual(h[5], 1)
        self.assertEqual(h[21], struct.unpack_from("<24I", raw)[21] + 1)
        self.assertEqual(verify.hyb2_images(full), (self.slot_a, self.slot_b, self.room_a, self.room_b))

    def test_reject(self):
        for rooms in ((self.room_a, b""), (b"", self.room_b), (bytes(0x40004), bytes(0x40004))):
            with self.assertRaises(ValueError):
                self.payload(rooms=rooms)
        raw = self.payload()
        h = struct.unpack_from("<24I", raw)
        copy, check, tail = h[20], h[22], h[19] + 8
        room = struct.unpack_from("<I", raw, copy)[0]
        for off, value in ((0x50, 0), (0x54, 1), (0x54, h[21] - 1), (0x58, 0), (0x5C, 0), (0x5C, 1),
                           (copy, h[6]), (copy, h[20]), (copy + 4, hyb.ROOM_BASES[0] - 4),
                           (copy + 4, 0x00CA0000), (copy + 8, 0), (copy + 8, len(self.room_a) + 4),
                           (copy + 8, len(self.room_a) - 4), (copy + 12 + 4, hyb.ROOM_BASES[0]),
                           (check, hyb.SLOT_A_BASE), (check + 4, 0x40004), (check + 8, 1), (check + 12, 1),
                           (room, 0x12345678)):
            with self.subTest(offset=off, value=value), self.assertRaises(ValueError):
                bad = bytearray(raw)
                struct.pack_into("<I", bad, off, value)
                verify.hyb2_images(bad)
        for i in range(h[18]):
            address, size = struct.unpack_from("<2I", raw, h[19] + 8 * i)
            if address in (0x00F00000, hyb.ROOM_BASES[0] + len(self.room_a), hyb.ROOM_BASES[1] + len(self.room_b)):
                with self.subTest(zero=hex(address)), self.assertRaises(ValueError):
                    bad = bytearray(raw)
                    struct.pack_into("<I", bad, h[19] + 8 * i + 4, size - 4)
                    verify.hyb2_images(bad)

    def test_sections(self):
        """Whole files and single objects land where pro_room.h says, in both slots."""
        try:
            tc = bp.discover_toolchain()
        except RuntimeError as exc:
            self.skipTest(str(exc))
        source = '''#include <stdint.h>
#include "pro_room.h"
extern uint32_t OTHER(uint32_t);
%s uint32_t NAME(uint32_t n) { static uint32_t s; const char *t = "text of NAME"; return s += OTHER(n) + t[n %% 9]; }
'''
        with TemporaryDirectory() as tmp:
            work = Path(tmp)
            extra = ("PRO_ROOM_BSS uint8_t one[100]; PRO_ROOM_DATA uint32_t two = 2;\n"
                     "PRO_ROOM_SCRATCH uint8_t three[1000]; PRO_ROOM_CODE void four(void) { two += one[3]; }\n")
            parts = {"unified_slot": (source % "").replace("NAME", "in_slot").replace("OTHER", "in_room") + extra,
                     "unified_room": (source % "").replace("NAME", "in_room").replace("OTHER", "in_slot")
                     + "PRO_ROOM_SCRATCH uint8_t five[1000];\n"}
            objects = []
            for stem, text in parts.items():
                (work / f"{stem}.c").write_text(text)
                objects.append(work / f"{stem}.o")
                subprocess.run([tc.clang, "--target=armv7-none-eabi", "-mcpu=cortex-a7", "-mfpu=vfpv4-d16",
                                "-mfloat-abi=softfp", "-marm", "-Os", "-ffreestanding", "-ffunction-sections",
                                "-fdata-sections", "-DPRO_ROOM=1", "-I", bp.DEFAULT_PAYLOAD_SRC_DIR, "-c",
                                work / f"{stem}.c", "-o", objects[-1]], check=True)
            flavor = ["-flavor", "gnu"] if Path(tc.lld).name.startswith("rust-lld") else []
            for slot, room in zip((hyb.SLOT_A_BASE, hyb.SLOT_B_BASE), hyb.ROOM_BASES):
                script = bp._linker_script(slot, room=(room, ["unified_room.o"]))
                # The fixed-size sections of the full payload are absent here.
                script = "\n".join(s for s in script.splitlines() if "ASSERT(SIZEOF(.pro_" not in s)
                (work / "t.ld").write_text(script)
                subprocess.run([tc.lld, *flavor, "-T", work / "t.ld", "-e", "in_slot", "--gc-sections",
                                *(a for n in ("one", "two", "three", "four", "five") for a in ("-u", n)),
                                *objects, "-o", work / "t.elf"], check=True)
                syms = bp.read_elf_syms(work / "t.elf")
                self.assertTrue(slot <= syms["in_slot"] < slot + hyb.SLOT_MAX_BYTES)
                for name in ("in_room", "one", "two", "four"):
                    self.assertTrue(room <= syms[name] < room + hyb.ROOM_MAX_BYTES, name)
                for name in ("three", "five"):
                    self.assertTrue(0xF00000 <= syms[name] < 0xF20000, name)
                self.assertGreaterEqual(abs(syms["three"] - syms["five"]), 1000)


if __name__ == "__main__":
    unittest.main()
