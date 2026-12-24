"""Synthetic fixtures only. SPDX-License-Identifier: GPL-2.0-only"""
from pathlib import Path
import tempfile
import unittest

from packer import ui_rules as ui


class UiRules(unittest.TestCase):
    def problems(self, name, text):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / name).write_text(text)
            return ui.source_problems(Path(tmp))

    def test_overlay_colours(self):
        name = "pro_osd_abgr_hook.c"
        body = "static void f(u32 *fb) {{\n    u32 c = {};\n}}\n"
        self.assertEqual(self.problems(name, body.format("abgr(255, 255, 255, 200)")), [])
        self.assertEqual(self.problems(name, body.format("UI_C_TEXT")), [])
        self.assertIn(f"{name}:2", self.problems(name, body.format("hud_abgr(50u, 225u, 255u, 9u)"))[0])
        self.assertEqual(self.problems(name, body.format("0; /* abgr(1, 2, 3, 4) */")), [])
        self.assertEqual(self.problems("pro_native_menus.c", body.format("abgr(1, 2, 3, 4)")), [])

    def test_colour_words_and_pictures(self):
        name = "pro_live_assist.c"
        self.assertEqual(self.problems(name, "static const u32 k_col[2] = { 0xFFFFFFFFu, 0x000000A6u };\n"), [])
        self.assertEqual(len(self.problems(name, "static const u32 k_col[1] = { 0x32E1FFFFu };\n")), 1)
        self.assertEqual(self.problems("pro_osd_abgr_hook.c",
            "static void osd_stamp_fsim_info_tile(u32 *fb,\n    u32 a) {\n    fb[0] = abgr(55, 55, 55, 255);\n}\n"), [])

    def test_letters(self):
        table = "static const u8 kMyFont[2][7] = {{0}};\n"
        self.assertEqual(len(self.problems("pro_new.c", table)), 1)
        self.assertEqual(self.problems("pro_font5x7.h", table), [])
        self.assertEqual(self.problems("pro_new.c", "static const u8 font_widths[95] = {0};\n"), [])

    def test_menu_text(self):
        widths = [20] * 95
        def tables(state, text, value="ON"):
            option = dict(fields={"1": dict(text=value), "2": dict(text="ON")})
            return [dict(name="iq", rows=[dict(state=state, value="0x20", fields={"1": dict(text=text)},
                                               options=dict(rows=[option]))])]
        self.assertEqual(ui.menu_problems(tables("added", "A" * 25), widths), [])
        self.assertEqual(len(ui.menu_problems(tables("added", "A" * 26), widths)), 1)
        self.assertEqual(len(ui.menu_problems(tables("added", "OK", "A" * 10), widths)), 1)
        self.assertEqual(ui.menu_problems(tables("stock", "A" * 60), widths), [])
        for bad in ("", " A", "A\n", "\u00c4"):
            self.assertIsNotNone(ui.text_problem(bad, 500, widths))
        self.assertEqual((ui.text_limit("raw_rec", "2"), ui.text_limit("mf_assist", "1"),
                          ui.text_limit("fs_fn", "1"), ui.text_limit("iq", "1", True)), (150, 150, 150, 180))


if __name__ == "__main__":
    unittest.main()
