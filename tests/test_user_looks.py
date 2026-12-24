"""Build-time CUBE and FLOG conversion checks. SPDX-License-Identifier: GPL-2.0-only"""

from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import Mock

from packer.menu_builder import MENU_ARENA_BASE, _arena_cube
from packer.user_looks import load_cube, load_flog, write_user_looks
from tools.gen_log_preset import pack_flog


def identity(n):
    return f"LUT_3D_SIZE {n}\n" + "".join(
        f"{r/(n-1)} {g/(n-1)} {b/(n-1)}\n"
        for b in range(n) for g in range(n) for r in range(n)
    )


def profile(kind, payload, peak=1.0):
    return pack_flog(kind, payload, (9, 18, 9), peak, 512, 0)


class UserLooks(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.cube = Path(work.name) / "look.cube"
        self.flog = Path(work.name) / "curve.flog"
        self.out = Path(work.name) / "data.c"

    def test_resampling_and_order(self):
        expected = [v for b in range(16) for g in range(16) for r in range(16)
                    for v in (273*r, 273*g, 273*b, 0)]
        for n in (2, 16, 17, 33):
            self.cube.write_text('\ufeffTITLE "Identity" # test\n' + identity(n), encoding="utf-8")
            self.assertEqual(load_cube(self.cube), expected)

    def test_input_domains(self):
        for header in ("DOMAIN_MIN -1 -1 -1\nDOMAIN_MAX 1 1 1\n", "LUT_3D_INPUT_RANGE -1 1\n"):
            self.cube.write_text(header + identity(2))
            nodes = load_cube(self.cube)
            self.assertEqual(nodes[:4], [2048, 2048, 2048, 0])
            self.assertEqual(nodes[-4:], [4095, 4095, 4095, 0])

    def test_bad_cube(self):
        for data in ("", "LUT_1D_SIZE 2", "LUT_3D_SIZE 66", identity(2) + "1 0 0",
                     identity(2)[:-15], "DOMAIN_MAX 1 0 1\n" + identity(2),
                     "LUT_3D_SIZE 2\n" + identity(2), identity(2) + "DOMAIN_MIN 0 0 0",
                     identity(2).replace("0.0", "nan", 1), identity(2).replace("0.0", "inf", 1)):
            self.cube.write_text(data)
            with self.assertRaises(ValueError):
                load_cube(self.cube)

    def test_flog(self):
        for blob in (profile(1, bytes(56)), profile(2, bytes(2048)), profile(3, b"\xff\x0f"*1024)):
            self.flog.write_bytes(blob)
            self.assertEqual(load_flog(self.flog), blob)

    def test_bad_flog(self):
        valid = profile(2, bytes(2048))
        for bad in (valid[:-1], valid + b"!", valid[:-1] + b"!", valid[:6] + b"!" + valid[7:],
                    profile(4, bytes(2048)), profile(2, bytes(56)), profile(1, bytes(56), float("nan")),
                    profile(1, struct.pack("<f", float("inf")) + bytes(52)),
                    profile(1, bytes(52) + struct.pack("<I", 3)), profile(2, b"\x00\x04"*1024),
                    profile(3, b"\x00\x10"*1024)):
            self.flog.write_bytes(bad)
            with self.assertRaises(ValueError):
                load_flog(self.flog)

    def test_emission(self):
        write_user_looks(self.out, None, None)
        empty = self.out.read_text()
        self.assertIn("g_pro_user_cube_present = 0;", empty)
        self.assertIn("g_pro_user_flog_size = 0;", empty)
        self.assertIn("g_pro_user_cube[1]", empty)
        write_user_looks(self.out, None, None, compact_empty=True)
        self.assertIn("g_pro_user_cube[1]", self.out.read_text())
        self.assertIn("g_pro_user_cube_present = 0;", self.out.read_text())
        self.assertNotIn(".pro_menu_tables", self.out.read_text())
        empty = self.out.read_text()
        self.cube.write_text(identity(2))
        self.flog.write_bytes(b"bad")
        with self.assertRaises(ValueError):
            write_user_looks(self.out, self.cube, self.flog)
        self.assertEqual(self.out.read_text(), empty)
        self.flog.write_bytes(profile(1, bytes(56)))
        write_user_looks(self.out, self.cube, self.flog, compact_empty=True)
        source = self.out.read_text()
        self.assertIn("g_pro_user_cube[16384]", source)
        self.assertIn("g_pro_user_cube_present = 1;", source)
        self.assertIn("g_pro_user_flog_size = 88;", source)
        self.assertIn("4095, 4095, 4095, 0", source)
        self.assertIn("70, 76, 79, 71, 1, 1", source)
        placement = '__attribute__((section(".pro_menu_tables")))\n'
        self.assertEqual(source.count(placement), 1)
        write_user_looks(self.out, self.cube, self.flog)
        self.assertEqual(source.replace(placement, ""), self.out.read_text())

    def test_shared_table_validation(self):
        # A legal RGB pair can have the same representation as 0x00e80000.
        nodes = struct.pack("<4H", 0, 232, 4095, 0) * 4096
        name = "g_pro_user_cube"
        va = MENU_ARENA_BASE + 64
        size = 64 + len(nodes)
        elf = Mock()
        elf.syms = {name: va, name+"_present": 0xE80000,
                    "tables": MENU_ARENA_BASE}
        elf.sym_sizes = {name: len(nodes), name+"_present": 4, "tables": 64}
        elf.read_u32.return_value = 0
        self.assertIsNone(_arena_cube(elf, size))
        elf.read_va.assert_not_called()
        elf.read_u32.return_value = 1
        elf.read_va.return_value = nodes
        self.assertEqual(_arena_cube(elf, size), (va, nodes))
        elf.read_va.assert_called_once_with(va, len(nodes))
        with self.assertRaises(ValueError):
            _arena_cube(elf, size-1)
        for addr in (va-1, MENU_ARENA_BASE, MENU_ARENA_BASE-64, 0xE80000):
            elf.syms[name] = addr
            with self.assertRaises(ValueError):
                _arena_cube(elf, size)
        elf.syms[name] = va
        for bad in (nodes[:-1], b"\x00\x10"+nodes[2:], nodes[:-1]+b"\x01"):
            elf.read_va.return_value = bad
            with self.assertRaises(ValueError):
                _arena_cube(elf, size)


if __name__ == "__main__":
    unittest.main()
