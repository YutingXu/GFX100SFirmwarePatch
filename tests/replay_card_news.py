#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""What CUSTOM 3D LUT and the log row say about a file from the card while something else is on.

  python3 tests/replay_card_news.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

LOADING, then the reason for 20 s, then again what is on. A good file or another choice leaves no old message."""
import argparse
import sys
import tempfile
from hashlib import sha256
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.card_files import TICK  # noqa: E402
from tests.isp_guest import library  # noqa: E402
from tests.replay_real_log import param  # noqa: E402
from tests.replay_bank_look import GROUP, LOG_ROW, LUT_ROW, NATURAL, NORMAL_DIAL  # noqa: E402
from tests.replay_colour_pipeline import Menu, label, menu_tables  # noqa: E402

ROUTE, CARD_LOG, OLD = 0x01C9843C, 7, 2100          # F-Log is on when this is 0; 21 s in ticks of 10 ms


def run(lib, ram, cfgdata, card, arena, slot):
    us = Menu(lib, ram, cfgdata, card, slot, True); g = us.g; g.put(*arena); us.insert(); files = us.files; n = 0
    good = {LUT_ROW: dict(files), LOG_ROW: {"A:\\LOG\\MINE.FLOG": param("openlog-12")}}
    path = {LUT_ROW: "A:\\LUTS\\USER.CUB", LOG_ROW: "A:\\LOG\\MINE.FLOG"}
    value = lambda row: g.call(g.sym["gfx_pro_native_menus_get_val"], row)  # noqa: E731
    on = lambda: (value(LUT_ROW), value(LOG_ROW), us.look(), us.used())  # noqa: E731
    words = lambda row: label(g, arena, row, us.says(row))  # noqa: E731
    later = lambda: g.u32(TICK, files.now() + OLD)  # noqa: E731

    def before(what):
        g.u8(ROUTE, 0); us.dial(NORMAL_DIAL); us.ask(LUT_ROW, 0); us.ask(LOG_ROW, 0); us.choose(3); us.insert()
        if what == "LOG": us.ask(LOG_ROW, 1)
        elif what == "LUT": us.row(LUT_ROW, 1)
        elif what: us.choose(what)
        return on()
    for row, choices, whats in ((LUT_ROW, (1, 2), {"LOG": "LOG ON"}), (LOG_ROW, (CARD_LOG,), {"LUT": "LOOK", 0x21: "LOOK", NATURAL: "LOOK"})):
        for what, plain in whats.items():
            for choice in choices:
                for drives, data, why in (("", None, "NO CARD"), ("A", None, "NO FILE"), ("A", b"LUT_3D_SIZE 16\nx\n" if row == LUT_ROW else b"x" * 100, "BAD FILE")):
                    was = before(what); assert words(row) == plain, (row, what, words(row))
                    us.insert(drives, {path[row]: data} if data else {})
                    us.ask(row, choice); said = [words(row)]; files.finish(); said.append(words(row)); assert on() == was
                    later(); said.append(words(row))
                    assert said == ["LOADING", why, plain] and on() == was, (row, what, choice, said)
                    # Refused, then another choice elsewhere: its own words at once, not the old reason.
                    us.ask(row, choice); files.finish(); assert words(row) == why
                    us.choose(0x22); us.ask(LUT_ROW if row == LOG_ROW else LOG_ROW, 0)
                    assert us.says(row) == 0 if row == LUT_ROW else words(row) == "LOOK", (row, what, choice, hex(us.says(row)))
                    # Then a good file: LOADING, the file is on, and nothing is left of the old reason.
                    before(what); us.insert(drives, {path[row]: data} if data else {}); us.ask(row, choice); files.finish(); assert words(row) == why
                    us.insert("A", good[row]); us.ask(row, choice); assert words(row) == "LOADING"
                    files.finish(); assert us.says(row) == value(row) == choice, (row, what, choice, hex(us.says(row)))
                    later(); assert us.says(row) == choice; n += 1
    print(f"slot {slot}: {n} files refused with something else on: LOADING, the reason, then what is on. A good file or another choice leaves no old reason", flush=True)


def main():
    p = argparse.ArgumentParser(); p.add_argument("card", type=Path)
    for name in ("--stock-ram", "--cfgdata", "--lib"): p.add_argument(name, type=Path, required=True)
    a = p.parse_args(); ram = a.stock_ram.read_bytes()
    print("kit", *(sha256((a.card / f).read_bytes()).hexdigest()[:16] for f in ("ffboot.bin", "ffinit.bin")), flush=True)
    with tempfile.TemporaryDirectory() as work:
        lib = library(a.lib, work)
        for slot in "ab":
            run(lib, ram, a.cfgdata.read_bytes(), a.card, menu_tables(ram, a.card), slot)


if __name__ == "__main__":
    main()
