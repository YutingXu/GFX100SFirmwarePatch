# SPDX-License-Identifier: GPL-2.0-only
"""The address check lets the larger Full HD movie buffers through, word for word, and nothing that only looks like them."""
import struct
import unittest
from unittest.mock import patch

from packer import memory_areas as a, movie_buffers as m
from packer.hyb2_sd_pack import PatchWord


def movie_words():
    ram = bytearray(0x02740000)
    for mode, rows, base, size, n in ((0, m.FHD_ROWS, m.FHD_BASE, m.FHD_SIZE, 8), (3, m.UHD_ROWS, m.UHD_BASE, m.UHD_SIZE, 4)):
        struct.pack_into("<2I", ram, m.POOLS + mode * m.MODE_STEP + 8 * m.TYPE_CHUNK, 8, rows)
        for i in range(n):
            at = base + i * size
            struct.pack_into("<7I", ram, rows + m.ROW * i, 0, at, at, 0, at, 0, size)
    return [PatchWord(*w) for w in m.fhd_buffer_words(bytes(ram))]


def check(edits):
    with patch.object(a, "code_ranges", lambda elf: []):
        return a.check_fixed_addresses([], edits, None, None)


class MemoryAreas(unittest.TestCase):
    def test_the_real_words_pass(self):
        words = movie_words()
        self.assertEqual(len(words), 29)
        check(words)

    def test_look_alikes_stop_the_build(self):
        words = {w.name: w for w in movie_words()}
        row = lambda i, field: words[f"movie_fhd_buffer_{i}_{field}"]
        changed = lambda w, **k: PatchWord(k.get("name", w.name), k.get("address", w.address), w.old, k.get("new", w.new))
        cases = {
            "size in an address field": changed(row(1, "addr4"), new=m.UHD_SIZE),
            "address in the size field": changed(row(1, "size"), new=row(1, "addr4").new),
            "wrong copy at +8": changed(row(1, "addr8"), new=row(2, "addr8").new),
            "wrong copy at +16": changed(row(5, "addr16"), new=row(4, "addr16").new),
            "right value at another address": changed(row(1, "addr4"), address=row(1, "addr4").address + m.ROW),
            "a name that only starts the same": changed(row(1, "addr4"), name="movie_fhd_buffer_1_addr12"),
            "another word": changed(row(1, "addr4"), name="hook"),
        }
        for name, word in cases.items():
            with self.subTest(name), self.assertRaisesRegex(ValueError, "without an entry"):
                check([word])

    def test_our_block_never_overlaps_a_movie_buffer(self):
        a.check_areas()
        for at in (m.FHD_BASE - 0x1000, m.FHD_BASE + 3 * m.UHD_SIZE, m.UHD_BASE + 4 * m.UHD_SIZE - 0x1000):
            with self.subTest(hex(at)), patch.object(a, "AREAS", ((0x55, "test", at, 0x2000, 0),)):
                with self.assertRaisesRegex(ValueError, "overlaps"):
                    a.check_areas()


if __name__ == "__main__":
    unittest.main()
