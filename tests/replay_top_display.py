# SPDX-License-Identifier: GPL-2.0-only
"""The COLOR field of the top display names the film in use. Stock 2.13 code, both payload slots.

  python3 tests/replay_top_display.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN [--picture OUT.png]

Every film is stored by stock's own menu code, for photos and movies, and taken into use by stock's own loader.
Then the hook in front of the flush draws, and the text it draws is compared. Nothing is sent to the display.
"""
import argparse
import ctypes as C
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import CODE_HOOK, STOP, library  # noqa: E402
from tests.replay_menu_cancel import DOWN, FIRST, IQ, UI, Menu, tables  # noqa: E402

MOVIE = 0x0343EF85                                       # 1 while stock's movie mode is on
FB, WIDTH, HEIGHT, FLUSH, WIDGETS, SCENE, IN_USE = 0x0187AFB4, 304, 230, 0x0124C9F4, 0x03A35F20, 0x03AB7F1C, UI + 0x79
# menu value: text. A number is where another list of stock's has the same name, not where the code reads.
# The filters of the two black and white films are lists of their own: four letters and the filter.
PLAIN = {0: 0x025CB6A0, 3: 0x0146B3EC, 1: 0x0146B400, 0xE: 0x025CB7CC, 0xD: "PRO HI", 0xC: "PRO ST", 0xF: "C NEG", 0x10: "N NEG",
         0x11: 0x025CB814, 0x12: 0x025CB828, 5: 0x025CB6F0}
BW = {0x14: 0x025CB844, 0x16: (0x025CB844, "+Y"), 0x15: (0x025CB844, "+R"), 0x17: (0x025CB844, "+G")}
MONO = {8: "MONO", 0xA: "MONO+Y", 9: "MONO+R", 0xB: "MONO+G"}
OURS = {0x20: "RA", 0x21: "FC", 0x22: "W+"}
PIPELINE = {1: "NA", 2: "NR"}                            # COLOUR PIPELINE, photos only
MODES = {33: ((0x153A8C8, 0x451, PLAIN), (0x1539EB8, 0x452, BW), (0x153A558, 0x453, MONO)),
         44: ((0x153A888, 0x454, PLAIN), (0x1539E98, 0x456, BW), (0x153A538, 0x457, MONO))}


class Top(Menu):
    def start(self):
        g = self.g
        g.put(WIDGETS, b"\xFF" * (128 * 204)); g.put(WIDGETS, bytes(204)); g.put(WIDGETS + 8, b"\x99\x00"); g.u8(WIDGETS + 0x5C, 5)
        g.put(SCENE, struct.pack("<H", 54)); g.put(FB, bytes(38 * HEIGHT))
        self.sent, self.pills = 0, []

        def flushed(*_): self.sent += 1

        def pill(*_):                                    # only looks: the function runs as it is
            x, y, _, text = (g.reg(n) for n in range(66, 70))
            self.pills.append((x, y, g.get(text, 8).split(b"\0")[0].decode()))
            if (x, y) == (248, 110): self.field, self.raw, self.written = text, g.get(text, 8), list(self.writes)
        g.on(FLUSH, flushed)
        cb, h = CODE_HOOK(pill), C.c_size_t(); g.keep.append(cb); at = g.sym["tlcd_pill"]
        g.ok(g.lib.uc_hook_add(g.uc, C.byref(h), 4, cb, None, at, at))
        # What is written to the stack after the heading of the field, up to the drawing of the name: that is the name.
        def heading(*_): self.writes = []
        cb, h = CODE_HOOK(heading), C.c_size_t(); g.keep.append(cb); at = g.sym["tlcd_s1"]
        g.ok(g.lib.uc_hook_add(g.uc, C.byref(h), 4, cb, None, at, at))
        cb, h = C.CFUNCTYPE(None, C.c_void_p, C.c_int, C.c_uint64, C.c_int, C.c_int64, C.c_void_p)(
            lambda _u, _k, at, size, value, _d: self.writes.append((at, size, value))), C.c_size_t(); g.keep.append(cb)
        g.ok(g.lib.uc_hook_add(g.uc, C.byref(h), 1 << 11, cb, None, 1, 0))
        self.writes = []
        self.draw()                                      # the first call sets up the module, still off
        assert not self.pills and g.get(FB, 38 * HEIGHT) == bytes(38 * HEIGHT), "drawn while the option is off"
        g.put(g.sym["g_toplcd_cfg"], bytes([1, 1, 1, 0, 1, 0, 0]))       # LEVEL: the column at the right and the level box
        g.put(g.sym["g_toplcd_telem"], struct.pack("<2B5h", 78, 0, 41, 33, 12, -4, 0))

    def draw(self):
        self.sent, self.pills = 0, []
        self.g.run(self.g.sym["gfx_pro_toplcd_flush_hook"], STOP, (0,), 4_000_000)
        assert self.sent == 1, "stock's flush must follow exactly once"
        return [t for x, y, t in self.pills if (x, y) == (248, 110)]

    def choose(self, mode, table, group, value):
        self.at(table, DOWN); self.store(group, value); self.g.run(0x0118B388, STOP, (mode,), 8_000_000)

    def rows(self):
        """The picture as you see it on the camera, which keeps it upside down."""
        b = self.g.get(FB, 38 * HEIGHT)
        return [[b[(HEIGHT - 1 - y) * 38 + (WIDTH - 1 - x >> 3)] >> (7 - (WIDTH - 1 - x & 7)) & 1 for x in range(WIDTH)] for y in range(HEIGHT)]


def save(rows, path, zoom=3):
    import zlib
    raw = b"".join((b"\0" + bytes(255 * v for v in row for _ in range(zoom))) * zoom for row in rows)
    part = lambda k, d: struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d))
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">2I5B", len(rows[0]) * zoom, len(rows) * zoom, 8, 0, 0, 0, 0)) +
                           part(b"IDAT", zlib.compress(raw)) + part(b"IEND", b""))


def check(m, picture):
    g, seen, pictures, by_number = m.g, 0, [], {}
    m.start()

    def name(at):
        text = g.get(at, 6).split(b"\0")[0].split(b"_")[0].decode(); assert len(text) > 2 and text.isalpha() and text.isupper(), text
        return text
    vivid = name(PLAIN[3])

    def expect(text, what):
        nonlocal seen
        text = name(text) if type(text) is int else name(text[0])[:4] + text[1] if type(text) is tuple else text
        got = m.draw()
        assert got == [text], (what, "expected", text, "drawn", got)
        if what[0] in MODES and type(what[1]) is str and what[1].startswith("0x"):
            assert by_number.setdefault(g.get(IN_USE, 1)[0], text) == text
        seen += 1
    for mode, lists in MODES.items():
        m.mode(mode); g.u8(MOVIE, mode == 44); film = lists[0]
        for table, group, names in lists:
            for value, text in names.items():
                m.choose(mode, table, group, value); expect(text, (mode, hex(group), hex(value)))
                if picture and mode == 33 and value in (0, 3, 0xD, 0x15, 0xF, 0x12): pictures.append(m.rows())
        # Ours come first, also on another stock film.
        for value, text in OURS.items():
            m.choose(mode, film[0], film[1], 3)
            m.choose(mode, film[0], film[1], value); expect(text, (mode, "ours", hex(value)))
        m.choose(mode, film[0], film[1], 3); expect(vivid, (mode, "stock again"))
        for value, text in PIPELINE.items():
            m.at(IQ, DOWN); m.store(FIRST + 55, value); m.g.run(0x0118B388, STOP, (mode,), 8_000_000)
            expect(text if mode == 33 else vivid, (mode, "pipeline", value))
        m.store(FIRST + 55, 0); m.g.run(0x0118B388, STOP, (mode,), 8_000_000); expect(vivid, (mode, "pipeline off"))
        # A log curve and a 3D LUT are used in place of the film, and named in place of it.
        state, cube = m.state + 20, m.g.run(m.g.sym["gfx_pro_hwlut_cube_supported"], STOP, (), 1_000_000)
        for option, value, text in ((27, 1, "ACES"), (27, 4, "HLG"), (4, 1, "MON" if cube else vivid)):
            g.u8(state + option, value); expect(text, (mode, option, value)); g.u8(state + option, 0)
        # A number stock does not use for a film.
        for number in (2, 4, 6, 22, 255):
            g.u8(IN_USE, number); expect("--", ("number", number))
    # Every number, also those outside stock's list: the text ends inside its field and nothing is written behind it.
    assert sorted(by_number) == [n for n in range(22) if n not in (2, 4, 6)], sorted(by_number)
    for number in range(256):
        g.u8(IN_USE, number); text = by_number.get(number, "--"); expect(text, ("every number", number))
        # The field has 16 bytes. Its letters are single bytes; whole words around it are the callers' own.
        name_at = [(at - m.field, size, value) for at, size, value in m.written if 0 <= at - m.field < 16 or size == 1 and -32 <= at - m.field < 48]
        assert m.raw.startswith(text.encode() + b"\0") and len(text) <= 6, (number, text)
        assert name_at and all(0 <= at and at + size <= 7 for at, size, _ in name_at), (number, "written outside the field", name_at)
    if picture:
        save([sum((p[y] + [1] * 6 for p in row), []) for i in (0, 3) for row in [pictures[i:i + 3]] for y in range(HEIGHT)], picture, 1)
    return seen


def main():
    p = argparse.ArgumentParser()
    p.add_argument("card", type=Path); p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True); p.add_argument("--lib", type=Path, required=True); p.add_argument("--picture")
    a = p.parse_args(); ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    with tempfile.TemporaryDirectory() as work:
        lib, regions = library(a.lib, work), tables(ram, a.card)
        for slot in "ab":
            print(f"slot {slot}: {check(Top(lib, ram, cfg, a.card, slot, regions), a.picture if slot == 'a' else None)} names right", flush=True)


if __name__ == "__main__":
    main()
