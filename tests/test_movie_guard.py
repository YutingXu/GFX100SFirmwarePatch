# SPDX-License-Identifier: GPL-2.0-only
"""The build must stop when the 500, 600 and 720 Mb/s rows lose a buffer limit. Small made-up slots, no firmware needed."""
import struct
import unittest
from pathlib import Path

import features
from packer import movie_buffers as m, movie_guard as g
from packer.hyb2_sd_pack import OverlayRegion, PatchWord

A, B, POOL_ROWS = 0x00900000, 0x00A00000, 0x02730000
NUMBERS = (m.POOLS, 0x93240, 3)
NAMES = ("rate", "cap4k", "capfhd", "copy", "tier", "other", g.RATE_LIMIT, g.COPY_LIMIT, g.NUMBERS)


def branch(at: int, to: int) -> int:
    return 0xEB000000 | (to - at - 8) >> 2 & 0xFFFFFF


def build(*, calls=None, sites=None, numbers=NUMBERS, fhd=71360512, uhd=135557120, only=None):
    """RAM, regions, edits and symbols of a good build, with the named parts changed (in one slot if asked)."""
    calls = {"rate": "tier", "cap4k": "tier", "capfhd": "tier", "copy": g.COPY_LIMIT, "tier": g.RATE_LIMIT, **(calls or {})}
    good = {"rate": "tier", "cap4k": "tier", "capfhd": "tier", "copy": g.COPY_LIMIT, "tier": g.RATE_LIMIT}
    ram = bytearray(0x02740000)
    for mode in (*g.FHD_MODES, *g.UHD_MODES):
        rows = POOL_ROWS + mode * 48
        struct.pack_into("<2I", ram, g.POOLS + mode * g.MODE_STEP + 8 * g.TYPE_CHUNK, 1, rows)
        size, at = (fhd, m.FHD_BASE) if mode in g.FHD_MODES else (uhd, m.UHD_BASE)
        struct.pack_into("<7I", ram, rows, 0, at, at, 0, at, 0, size)
    regions, syms = [], {}
    table = bytearray(0xC00)
    for name, base in (("A", A), ("B", B)):
        s = {n: base + 32 * i for i, n in enumerate(NAMES)}
        code = bytearray(struct.pack("<I", 0xE12FFF1E) * (8 * len(NAMES)))
        for src, dst in (calls if only in (None, name) else good).items():
            if dst:
                struct.pack_into("<I", code, s[src] - base + 4, branch(s[src] + 4, s[dst]))
        struct.pack_into("<3I", code, s[g.NUMBERS] - base, *numbers)
        for i, n in ((0, "rate"), (1, "capfhd"), (2, "copy"), (240, "cap4k")):
            struct.pack_into("<I", table, (0 if name == "A" else 0x400) + 4 * i, s[n])
        regions.append(OverlayRegion(name, base, bytes(code)))
        syms[name] = s
    regions.append(OverlayRegion("entries", g.ENTRIES["A"], bytes(table)))
    stubs = {0x0233D678: g.STUBS, 0x0233B63C: g.STUBS + 8, g.COPY_SITE: g.STUBS + 16, 0x0233B60C: g.STUBS_FULL}
    edits = [PatchWord("hook", a, 0, branch(a, v)) for a, v in stubs.items() if sites is None or a in sites]
    return bytes(ram), regions, edits, syms["A"], syms["B"]


class MovieGuardTests(unittest.TestCase):
    def test_numbers_match_the_source(self):
        text = Path(features.__file__).parent / "payload/src/pro_movie_limit.c"
        self.assertIn("{0x%08xu, 0x%xu, %du}" % NUMBERS, text.read_text())
        for size, top in ((71360512, 500000000), (135557120, 720000000)):
            for bps in g.RATES:
                self.assertEqual(g.allowed(bps, size, *NUMBERS[1:]), bps <= top)
                self.assertTrue(bps > top or g.largest_second(bps) <= size)

    def test_good_build(self):
        self.assertIn("up to 500 Mb/s in Full HD and 720 in 4K", g.check_movie_limits(*build()))
        self.assertIn("up to 720 Mb/s in Full HD", g.check_movie_limits(*build(fhd=m.UHD_SIZE)))

    def test_build_without_the_rows(self):
        ram, regions, _, a, b = build()
        self.assertIn("no 500", g.check_movie_limits(ram, regions, [], a, b))

    def test_each_missing_part_stops_the_build(self):
        sites = {*g.RATE_SITES, g.COPY_SITE}
        cases = {f"no hook 0x{s:08X}": ({"sites": sites - {s}}, f"0x{s:08X}") for s in sites}
        for slot in ("A", "B"):
            for hook, what in (("rate", "encoder target"), ("cap4k", "4K frame cap"), ("capfhd", "Full HD frame cap"),
                               ("copy", "end check")):
                for dst in (None, "other"):
                    cases[f"{slot} {hook} to {dst}"] = ({"calls": {hook: dst}, "only": slot}, f"slot {slot}: the .*{what}")
            cases[f"{slot} tier"] = ({"calls": {"tier": None}, "only": slot}, f"slot {slot}: the encoder target")
        for n in ((m.POOLS + 8, 0x93240, 3), (m.POOLS, 0, 3), (m.POOLS, 0x93240, 4), (m.POOLS, 0x93240, 31)):
            cases[f"numbers {n}"] = ({"numbers": n}, "wrong limit numbers")
        cases["smaller Full HD buffer"] = ({"fhd": 60000000}, "Full HD at 500")
        cases["smaller 4K buffer"] = ({"uhd": 90000000}, "4K at 720")
        cases["buffer beyond the movie memory"] = ({"fhd": 0x30000000}, "outside the memory")
        for name, (change, message) in cases.items():
            with self.subTest(name), self.assertRaisesRegex(ValueError, message):
                g.check_movie_limits(*build(**change))

    def test_larger_full_hd_buffers(self):
        """The words on a copy of the stock rows: eight separate buffers, and every wrong table stops the build."""
        ram = bytearray(0x02740000)
        for mode, rows, base, size in ((0, m.FHD_ROWS, m.FHD_BASE, m.FHD_SIZE), (3, m.UHD_ROWS, m.UHD_BASE, m.UHD_SIZE)):
            struct.pack_into("<2I", ram, m.POOLS + mode * m.MODE_STEP + 8 * m.TYPE_CHUNK, 8, rows)
            for i in range(8 if mode == 0 else 4):
                at = base + i * size
                struct.pack_into("<7I", ram, rows + m.ROW * i, 0, at, at, 0, at, 0, size)
        words = m.fhd_buffer_words(bytes(ram))
        self.assertEqual(len(words), 29)
        good = bytearray(ram)
        for _, addr, old, new in words:
            self.assertEqual(struct.unpack_from("<I", good, addr)[0], old)
            struct.pack_into("<I", good, addr, new)
        spans = m.check_layout(bytes(good))
        self.assertEqual([e - s for s, e in spans], [m.UHD_SIZE] * 8)
        self.assertTrue(all(any(a <= s and e <= b for a, b in g.FHD_MEMORY) for s, e in spans))
        struct.pack_into("<I", good, m.FHD_ROWS + m.ROW + 4, m.FHD_BASE + m.FHD_SIZE)     # one address left at its stock value
        with self.assertRaisesRegex(ValueError, "overlap"):
            m.check_layout(bytes(good))
        ram[m.FHD_ROWS + 24] ^= 1
        with self.assertRaisesRegex(ValueError, "unexpected buffer 0"):
            m.fhd_buffer_words(bytes(ram))

    def test_rows_without_any_hook(self):
        ram, regions, _, a, b = build()
        rows = [PatchWord("menu_tbl_mov_bitrate_entries", 0x100, 0, 1)]
        with self.assertRaisesRegex(ValueError, "no hook at 0x0233DFF4"):
            g.check_movie_limits(ram, regions, rows, a, b)

    def test_limits_come_with_the_rows_in_every_selection(self):
        """The hook list itself: no profile, and no group left out, separates the rate hook from the end check."""
        at = {h.addr: h for h in features.HOOK_SPECS}
        for profile in features.PROFILES:
            for drop in (None, *features.FEATURES):
                if drop and features.FEATURES[drop].required or drop == "messages" and "clarity_ahead" in features.PROFILES[profile]:
                    continue                    # that one is refused, see test_wiring
                groups = set(features.resolve_features(profile, without=[drop] if drop else None))
                on = {a for a in (*g.RATE_SITES, g.COPY_SITE) if features.hook_allowed_for_features(at[a], groups)}
                self.assertIn(len(on), (0, 4), (profile, drop))
                self.assertEqual(bool(on), "cinema" in groups, (profile, drop))


if __name__ == "__main__":
    unittest.main()
