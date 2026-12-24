#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""A choice that needs a file from the card, and the file is not there: what was on when the list was opened stays on.

  python3 tests/replay_card_missing.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

The cursor passes the other rows on its way and stock stores each of them, so the last one passed must not stay either."""
import argparse
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import library  # noqa: E402
from tests.replay_menu_cancel import FIRST, IQ, OK, Menu, differ, tables, values  # noqa: E402

NO_FILE, CUBE, FILM, MOVIE_FILM = 0x82, 0x23, 0x451, 0x454
LISTS = {FILM: 0x0153A8C8, MOVIE_FILM: 0x0153A888}
ROWS = {"CUSTOM 3D LUT": (4, (1, 2), 33), "CUSTOM RECIPES": (5, (3,), 33), "LOG": (27, (7,), 44)}


def run(m, slot):
    n = 0
    for name, (row, needs, mode) in ROWS.items():
        group = FIRST + row; table = m.own.get(group); m.mode(mode)
        have = values(m, table, group) if table else []
        for file_row in (v for v in needs if v in have):
            for start in [v for v in have if v not in needs]:
                for ready in (0, 1):
                    m.at(IQ, OK); m.ask(group); m.step(table, group, start, OK); m.at(IQ, OK); m.ask(group); before = m.ours()
                    assert before["state"][row] == start
                    files = dict(m.files); m.files.clear()
                    m.at(table, OK); m.store(group, start)                                  # stock opens the list on the row in use
                    for v in have:
                        if v not in needs: m.step(table, group, v)
                    m.wait = not ready; m.step(table, group, file_row); m.step(table, group, file_row, OK); m.wait = False
                    if not ready: assert m.ours() == before, (name, file_row, start, "while it is read", differ(before, m.ours())); m.files.load()
                    m.at(IQ, OK); said = m.ask(group)
                    assert m.ours() == before, (name, file_row, start, ready, differ(before, m.ours()))
                    assert said == NO_FILE, (name, file_row, start, hex(said))
                    if start: m.at(table, OK); assert m.ask(group) == start, (name, file_row, start, "the list opens on the choice that is on")
                    # Another row can be chosen, and the file once it is there.
                    m.files.update(files); m.step(table, group, file_row); m.at(IQ, OK); m.ask(group)
                    assert m.ours()["state"][row] == file_row, (name, "with its file")
                    m.at(IQ, OK); m.ask(group); m.step(table, group, 0, OK); m.at(IQ, OK); m.ask(group); assert m.ours()["state"][row] == 0; n += 1
    # USER .CUBE in the film lists. Stock stores each film on the way itself: its own value has to come back as well.
    for group, mode in ((FILM, 33), (MOVIE_FILM, 44)):
        m.mode(mode); m.at(IQ, OK); m.ask(group); table = LISTS[group]; have = values(m, table, group); films = [v for v in have if v != CUBE]
        assert CUBE in have and len(films) > 8, (hex(group), have)
        for start in (films[0], films[1], films[4], films[-1], films[-2]):
            for ready in (0, 1):
                m.at(IQ, OK); m.ask(group); m.step(table, group, start, OK); m.at(IQ, OK); assert m.ask(group) == start; before, was = m.ours(), m.stock()
                files = dict(m.files); m.files.clear(); m.at(table, OK); m.store(group, start)
                for v in films: m.step(table, group, v)
                m.wait = not ready; m.step(table, group, CUBE); assert m.ask(group) == start, "stepped on"
                m.step(table, group, CUBE, OK); m.wait = False
                if not ready: m.files.load()
                m.at(IQ, OK); said = m.ask(group)
                # A film of ours stands on stock film 0 or 1, and each store changes to the other one, also when stock opens the list.
                now, ours = m.ours(), start >= 0x20
                for d in (before, now) if ours else ():
                    for name in ("s_working", "s_saved", "s_shown"): d[name] = bytes(x & ~0x40 for x in d[name])
                assert said == start and now == before, (hex(group), start, ready, hex(said), differ(before, now))
                assert ours or all(x[:0x4955] == y[:0x4955] for x, y in zip(m.stock(), was)), [hex(i) for x, y in zip(m.stock(), was) for i in range(len(x)) if x[i] != y[i]][:20]
                m.files.update(files); m.step(table, group, CUBE, OK); m.at(IQ, OK, 0)     # used once the menu is closed
                m.ask(group); m.ask(group); assert m.ask(group) == CUBE, ("with its file", hex(m.ask(group))); n += 1
    print(f"slot {slot}: {n} times a file was missing: the choice from before stayed, the row said so, and the file worked later", flush=True)
    assert n


if __name__ == "__main__":
    p = argparse.ArgumentParser(); p.add_argument("card", type=Path)
    for name in ("--stock-ram", "--cfgdata", "--lib"): p.add_argument(name, type=Path, required=True)
    a = p.parse_args(); ram = a.stock_ram.read_bytes()
    with tempfile.TemporaryDirectory() as work:
        lib, regions = library(a.lib, work), tables(ram, a.card)
        for slot in "ab": run(Menu(lib, ram, a.cfgdata.read_bytes(), a.card, slot, regions), slot)
