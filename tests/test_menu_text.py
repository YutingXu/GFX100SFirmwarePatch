"""Synthetic fixtures only. SPDX-License-Identifier: GPL-2.0-only"""
import struct
from types import SimpleNamespace
import unittest

from packer import menu_builder as mb
from tools.trace_menu_text import BANK_BASE, HEADER, diff, message, rows, trace, validate_style


class MenuText(unittest.TestCase):
    def test_preserve_line_metadata_glyphs_and_spaces(self):
        ram = bytearray(0x1e0020)
        struct.pack_into("<H", ram, 0x1e0000 + 10 + 8, 48)
        bank = bytearray(96)
        struct.pack_into("<HBBI", bank, 8, 340, 2, 0, BANK_BASE + 16)
        struct.pack_into("<IHHI", bank, 16, BANK_BASE + 40, 83, 100, 1)
        struct.pack_into("<IHHI", bank, 28, BANK_BASE + 64, 100, 100, 0)
        for offset, text in [(40, "\uf179TEST "), (64, "テスト")]:
            raw = text.encode("utf-16le")
            bank[offset:offset+len(raw)] = raw
        m = message(bank, ram, 1)
        self.assertEqual((m["width"], m["step"]), (340, 48))
        self.assertEqual(m["lines"], [
            dict(text="\uf179TEST ", x=83, y=100, attr=1),
            dict(text="テスト", x=100, y=100, attr=0)])
        for ptr in (BANK_BASE-4, BANK_BASE+41, BANK_BASE+94):
            struct.pack_into("<I", bank, 16, ptr)
            bank[-2:] = b"X\0"
            with self.assertRaises(ValueError):
                message(bank, ram, 1)

    def test_compare_by_item_value(self):
        a, b, c = (0, 0, (1,)), (1, 0, (2,)), (2, 0, (3,))
        changes = list(diff([a, b, c], [b, (0, 0, (4,)), c, (32, 0, (5,))]))
        self.assertEqual([r[1] for r in changes], ["moved", "changed", "stock", "added"])
        self.assertEqual(changes[1][-1], a)
        with self.assertRaises(ValueError):
            list(diff([a, b], [b]))
        with self.assertRaises(ValueError):
            list(diff([a], [a, a]))

    def test_field_budgets_and_localized_roles(self):
        metrics = dict(widths=[20]*95, limit=64)
        english = {"0x427": dict(width=120), "0x429": dict(width=340)}
        fields = {"1": dict(msg="0x427"), "2": dict(msg="0x429")}
        row = dict(state="added", value="0x20", fields={"1": dict(text="JPEG QUALITY")},
                   options=dict(rows=[dict(fields=fields)]))
        tables = [dict(name="iq", rows=[row])]
        validate_style(tables, english, metrics, {})
        for key, bad in [("1", dict(text="A"*10)), ("2", dict(text="A"*26)),
                         ("1", dict(text="TRAIL ")), ("2", dict(text="BAD\nLINE")),
                         ("1", dict(msg="0x429")), ("2", dict(msg="0x427"))]:
            with self.subTest(key=key, bad=bad):
                old, fields[key] = fields[key], bad
                with self.assertRaises(ValueError):
                    validate_style(tables, english, metrics, {})
                fields[key] = old

    def test_category_tile_and_duplicate_rates(self):
        def qrow(value, tile, category):
            return dict(value=value, state="added" if value else "stock",
                        fields={"0": dict(msg=category), "4": dict(icon=tile, size=[80, 48])})
        rows = [qrow(0, "stock", "0xd3f"), qrow(32, "500", "0xd3f")]
        tables = [dict(name="mov_bitrate_q", rows=rows)]
        icons = {"500", "600"}
        validate_style(tables, {}, {}, icons)
        for tile, category in [("stock", "0xd3f"), ("500", "0xd3f"), ("600", "0x82e")]:
            rows.append(qrow(33, tile, category))
            with self.assertRaises(ValueError):
                validate_style(tables, {}, {}, icons)
            rows.pop()
        # A stock tile may be shared only by a row whose own title names it.
        named = qrow(33, "stock", "0xd3f")
        named["fields"]["0"] = dict(text="DR800")
        metrics = dict(widths=[20]*95, limit=64)
        validate_style([dict(name="mov_bitrate_q", rows=rows + [named])], {}, metrics, icons)
        with self.assertRaises(ValueError):
            validate_style([dict(name="mov_bitrate_q", rows=rows + [named, named])], {}, metrics, icons)
        rates = [dict(value=3, state="stock", fields={"3": dict(msg="stock")}),
                 dict(value=35, state="added", fields={"3": dict(text="50Mbps")})]
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            validate_style([dict(name="mov_bitrate", rows=rates)],
                           {"stock": dict(lines=[dict(text="50Mbps")])}, {}, {})

    def test_choice_encoding(self):
        def decode(data):
            elf = SimpleNamespace(syms={"k_pro_opts": 0}, sym_sizes={"k_pro_opts": len(data)},
                                  read_va=lambda base, size: data, read_cstr=lambda p: str(p))
            return mb._read_choices(elf)
        text = struct.pack("<IIHH", 100, 200, 0, 0)
        local = struct.pack("<IIHH", 0, 0, 0x427, 0x429)
        self.assertEqual(decode(text + local), [("100", "200"), (0x427, 0x429)])
        with self.assertRaises(ValueError):
            decode(struct.pack("<IIHH", 100, 0, 0, 0x429))

    def test_only_linked_strings_and_sparse_options(self):
        base = mb.MENU_ARENA_BASE
        arena, ram = bytearray(1024), bytearray(256)
        elf = SimpleNamespace(syms={"g_menu_str_pool": base+900, "k_parent_specs": 0},
                              read_u32=lambda addr: 0)
        pool = b"TITLE\0OFF\0HIDDEN\0LAST\0"
        arena[900:900+len(pool)] = pool
        HEADER.pack_into(ram, 0, 0, 0, 9, 0, 8, 0, 0, 32, 96, 1)
        struct.pack_into("<I", ram, 32, mb.FUJI_MENU_SENTINEL_VAL)
        parent = HEADER.pack(0, 0, 9, 0, 8, 0, 0, base+32, base+96, 1)
        struct.pack_into("<3I", arena, 32, 0x304, base+256, mb.FUJI_MENU_SENTINEL_VAL)
        struct.pack_into("<II", arena, 96, 123, base+900)
        HEADER.pack_into(arena, 256, 0, 0, 0x7d9, 0, 8, 0, 0, base+320, base+400, 2)
        struct.pack_into("<5I", arena, 320, 0, 0, 3, 0, mb.FUJI_MENU_SENTINEL_VAL)
        struct.pack_into("<I", arena, 404, base+906)
        struct.pack_into("<I", arena, 452, base+917)
        menu = SimpleNamespace(menu_arena=arena, str_pool_used=len(pool), table_headers={"iq": parent})
        messages = set()
        result = trace(ram, elf, menu, messages)
        self.assertEqual(messages, {123})
        options = result[0]["rows"][0]["options"]["rows"]
        self.assertEqual([(r["value"], r["fields"]["1"]["text"]) for r in options],
                         [("0x0", "OFF"), ("0x3", "LAST")])
        with self.assertRaises(ValueError):
            rows(arena, parent, base+100)


if __name__ == "__main__":
    unittest.main()
