#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""COLOUR PIPELINE: STOCK, NATURAL and NATURAL REPRO beside the film lists. The kit's own menu tables and stock 2.13 code.

The row sits under FILM SIMULATION. It changes one value, the one the film lists used, and never the stored film. While a look
is on, FILM SIMULATION and the settings of black-and-white films are greyed, and STOCK brings back the film from before."""
from __future__ import annotations

import argparse
import ctypes as C
import json
import struct
import sys
import tempfile
from hashlib import sha256
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from packer import menu_builder as mb  # noqa: E402
from tests.isp_guest import library  # noqa: E402
from tests import replay_menu_cancel as cancel  # noqa: E402
from tests.replay_bank_look import (FILM, GROUP, LOG_ROW, LUT_ROW, MOVIE, NATURAL, NORMAL_DIAL, PHOTO,  # noqa: E402
                                    PIPELINE, REPRO, SETTINGS, SIZE, STOP, Camera)
from tests.replay_card_load import BAD_FILE, LOADING, NO_CARD, NO_FILE  # noqa: E402

IQ, END = 0x0153BA48, 0x7FFFFFFE
FILM_LISTS = {"menu": 0x0153A8C8, "MY MENU": 0x0153A8E8, "Fn": 0x0150F970, "Q": 0x0152A138}
FILM_ROW, MOVIE_FILM_ROW, MONO_ROW, COLOR_ROW, OURS = 0x24, 0x25, 0x26, 0x4, 0x337
MOVIE_FLAG = 0x0343EF85


def menu_tables(ram, card):
    """The build does not keep the menu tables as a file. Built again, and the same as in the kit by its hash."""
    m = json.loads((card / "manifest.json").read_text())
    data = mb.build_menu_arena(ram, card / "_build/gfx100s_pro_menu_source.elf", mb.MENU_ARENA_SIZE,
                               mb.SHARED_STATE_LIMIT - mb.SHARED_STATE_BASE, enabled_features=set(m["features"]),
                               has_cube=bool(m["user_cube"] or m["sd_cube"]), has_flog=bool(m["user_flog"]),
                               feature_tests=bool(m.get("feature_tests"))).menu_arena
    region = next(r for r in m["regions"] if r["file"] == "gfx100s_pro_menu_arena.bin")
    data = data[:region["size"]]
    assert sha256(data).hexdigest() == region["sha256"]
    return int(region["address"], 16), data


def rows(g, table):
    """(value, child table, words) of each row, as the camera reads them."""
    entries, props = struct.unpack("<2I", g.get(table + 20, 8)); out = []
    while g.w32(entries + 8 * len(out)) != END:
        i = len(out)
        out.append((g.w32(entries + 8 * i), g.w32(entries + 8 * i + 4), struct.unpack("<12I", g.get(props + 48 * i, 48))))
    return out


def text(g, at):
    return g.get(at, 64).split(b"\0", 1)[0].decode()


class Menu(Camera):
    def pred(self, group, value): return self.g.run(0x02170F44, STOP, (group, value), 8_000_000)
    def gate(self, mode, group, value): return self.g.run(0x0215B650, STOP, (mode, group, value), 8_000_000)
    def shows(self, group): return self.g.run(0x021697E4, STOP, (group,), 8_000_000)
    def all_stored(self):
        """All settings the camera stores, not only the film."""
        return self.g.get(SETTINGS, SIZE)


def tables(us, stock):
    g = us.g
    ours, theirs = rows(g, IQ), rows(stock.g, IQ)
    at = [r[0] for r in ours].index(OURS)
    assert ours[at - 1][0] == FILM_ROW and ours[at - 1] in theirs, "not under FILM SIMULATION"
    title = ours[0][2][0]
    assert all(r[2][0] == title for r in ours), "a page can start with the title of another tab"
    assert [r for r in ours if not 0x300 <= r[0] < 0x380] == [(v, c, (title, *w[1:])) for v, c, w in theirs], "a stock row changed"
    header = g.get(ours[at][1], 32)
    assert struct.unpack_from("<3H", header) == (93, 0, PIPELINE) and text(g, ours[at][2][1]) == "COLOUR PIPELINE"
    assert ours[at][2][0] == ours[at - 1][2][0], "another page title than the rows beside it"
    assert [(v, c, text(g, w[1]), text(g, w[2])) for v, c, w in rows(g, ours[at][1])] == [
        (0, 0, "STOCK", "STOCK"), (1, 0, "NATURAL", "NATURAL"), (2, 0, "REPRO", "NATURAL REPRO")]
    return at


def lists(us):
    """What each film list offers, by the camera's own question for each row."""
    offered = {}
    for name, table in FILM_LISTS.items():
        found = {v: us.pred(0x451, v) for v, _, _ in rows(us.g, table)}
        assert found[NATURAL] == found[REPRO] == 3, (name, "NATURAL is in the list")
        assert all(not us.gate(1, 0x451, v) for v in (NATURAL, REPRO)), name
        offered[name] = [v for v, p in found.items() if p == 0]
        assert {0x20, 0x21, 0x22} <= set(offered[name]), name
    return offered


CUBE = "A:\\LUTS\\USER.CUB"


def aside(us, choice):
    """The menu's own task makes a choice while the loader waits for the card."""
    g, files, at = us.g, us.files, C.c_void_p()
    g.ok(g.lib.uc_context_alloc(g.uc, C.byref(at))); g.ok(g.lib.uc_context_save(g.uc, at))
    files.task = False; files.number_of_task(1); g.reg(4, 1 << 30); choice()
    files.task = True; g.ok(g.lib.uc_context_restore(g.uc, at)); g.ok(g.lib.uc_context_free(at))


def label(g, arena, row, value):
    """The words for a value, from the list the packer made for the row."""
    base, room = arena; found = set()
    for at in range(0, len(room) - 32, 4):
        head = struct.unpack_from("<3H", room, at)
        if head[2] == GROUP + row and base <= struct.unpack_from("<I", room, at + 20)[0] < base + len(room):
            found |= {text(g, w[1]) for v, _, w in rows(g, base + at) if v == value}
    assert len(found) == 1, (row, hex(value), found)
    return found.pop()


def loading(lib, ram, cfgdata, card, arena, slot):
    """What the user sees while a 3D LUT is read or when it cannot be, and what another choice does meanwhile."""
    us = Menu(lib, ram, cfgdata, card, slot, True); g = us.g; g.put(*arena); us.insert(); files = us.files
    lut, says = (lambda: g.call(g.sym["gfx_pro_native_menus_get_val"], LUT_ROW)), (lambda: us.says(LUT_ROW))  # noqa: E731
    pick = lambda v: g.run(0x0215DEBC, STOP, (PIPELINE, v), 40_000_000)  # noqa: E731
    log = lambda: g.call(g.sym["gfx_pro_native_menus_get_val"], LOG_ROW)  # noqa: E731
    everything = lambda: (lut(), log(), us.look(), us.used(), us.all_stored(), us.shows(PIPELINE), us.shows(0x451))  # noqa: E731
    n, bad = 0, {}

    def start(position, film, on):
        """on: "STOCK", "NATURAL", "REPRO", a log curve, or a 3D LUT read before (MONITOR)."""
        us.dial(position); us.row(LUT_ROW, 0); us.row(LOG_ROW, 0); pick(0); us.choose(film); us.insert()
        if on in ("NATURAL", "REPRO"): pick(1 + (on == "REPRO"))
        elif on == "LOG": us.row(LOG_ROW, 1); assert log() == 1
        elif on == "LUT": us.row(LUT_ROW, 1); assert lut() == 1
        return everything()
    # Another choice after the file was asked for, at its first read, and when it is complete but not in use yet.
    for position, film in ((NORMAL_DIAL, 3), (7, 0x21)):
        for on in ("STOCK", "NATURAL", "LOG", "LUT"):
            for value in (1, 2):
                for other in (1, 2, 0):
                    for when in ("asked", "read", "ready"):
                        before = start(position, film, on); done = []
                        us.ask(LUT_ROW, value); assert everything() == before
                        if when == "asked": pick(other)
                        elif when == "read":
                            def meanwhile(name):
                                if name == "read" and not done: done.append(1); aside(us, lambda: pick(other))
                            files.before = meanwhile
                        else: files.at_event = lambda: done or (done.append(1), pick(other))
                        files.finish(); files.before = lambda _: None; files.at_event = lambda: None
                        assert when == "asked" or done
                        files.finish(); assert not files.due()
                        got = lut(), log(), us.look(), us.shows(PIPELINE), says()
                        # NATURAL and REPRO are the newer choice. STOCK is none against a 3D LUT, as when the table is on already.
                        want = (0, 0, NATURAL + other - 1, other, 0) if other else (value, 0, 0, 0, value)
                        if got != want: bad.setdefault(("another choice", on, other, when), (got, want))
                        n += 1
    print(f"slot {slot}: {n} times another choice while a 3D LUT is read. Not as meant: {bad}", flush=True)
    # No card, no file, a bad file: the row says so, and everything is as before.
    refused = 0
    for position, film in ((NORMAL_DIAL, 3), (7, 0x21)):
        for on in ("STOCK", "NATURAL", "REPRO", "LOG", "LUT"):
            for value in (1, 2):
                for drives, data, why, word in (("", None, NO_CARD, "NO CARD"), ("A", None, NO_FILE, "NO FILE"), ("A", b"LUT_3D_SIZE 16\nx\n", BAD_FILE, "BAD FILE")):
                    before = start(position, film, on); us.insert(drives, {CUBE: data} if data else {})
                    us.ask(LUT_ROW, value); said = says(); assert everything() == before
                    since = files.now(); files.finish(); assert files.now() - since < 100 and not files.due(), "it waits"
                    said = said, says()
                    # With a log curve on, the row's words are checked in replay_card_news.py.
                    if on == "LOG": pass
                    elif said != (LOADING, why): bad.setdefault(("row", on, value, word), [label(g, arena, LUT_ROW, v) if v > 2 else v for v in said])
                    else: assert (label(g, arena, LUT_ROW, LOADING), label(g, arena, LUT_ROW, why)) == ("LOADING", word)
                    assert everything() == before, (position, hex(film), value, on, word); refused += 1
    print(f"slot {slot}: {refused} times no usable file: the look, the film and the log curve stayed", flush=True)
    assert not bad, (slot, bad)


def run(lib, ram, cfgdata, card, arena, slot, cube):
    stock = Menu(lib, ram, cfgdata, card, slot, False)
    us = Menu(lib, ram, cfgdata, card, slot, True); g = us.g
    for x in (us, stock): x.g.put(*arena)
    at, offered = tables(us, stock), lists(us)
    n = 0
    for auto in (1, 0):
        us.auto(auto)
        for position in (NORMAL_DIAL, 5, 7, 10):
            us.dial(position)
            for film in (0, 1, 3, 5, 10, 12, 0x20, 0x21, 0x22):
                us.choose(film)
                before = us.look(), us.used(), us.all_stored(), us.shows(0x451)
                plain = [us.pred(9, r) for r in (FILM_ROW, MONO_ROW, COLOR_ROW)]
                assert us.shows(PIPELINE) == 0 and plain[0] == 0
                for value, look in ((1, NATURAL), (2, REPRO), (1, NATURAL)):
                    us.g.run(0x0215DEBC, STOP, (PIPELINE, value), 40_000_000)
                    assert (us.look(), us.shows(PIPELINE), us.shows(0x451)) == (look, value, look)
                    assert us.used() == 0, (film, "the look stands on film", us.used())
                    assert us.all_stored() == before[2], (film, "the stored film changed")
                    # Greyed as stock greys DYNAMIC RANGE: the film row, every film in it, and what only black-and-white films use. The way back is open.
                    assert us.pred(9, FILM_ROW) == us.pred(9, MONO_ROW) == 2 and us.pred(9, COLOR_ROW) == 0
                    for v, _, _ in rows(g, FILM_LISTS["menu"]):
                        assert us.pred(0x451, v) == (3 if v >= NATURAL else 2) and not us.gate(1, 0x451, v), hex(v)
                    assert us.pred(0x452, 0) == us.pred(0x453, 0) == 2
                    assert us.pred(9, OURS) == 0 and all(us.pred(PIPELINE, v) == 0 for v in range(3)) and us.pred(PIPELINE, 3) == 3
                    assert all((us.gate(1, PIPELINE, v), us.gate(2, PIPELINE, v)) == (1, 0) for v in range(3))
                    # A dial turn away and back.
                    away = 6 if position != 6 else 5
                    us.dial(away); assert us.look() == 0; us.dial(position); assert (us.look(), us.used()) == (look, 0)
                    # Movies: the look rests, the film row of movies is as before.
                    for x in (us, stock): x.g.u8(MOVIE_FLAG, 1); x.dial(position, MOVIE)
                    asks = [(9, FILM_ROW), (9, MOVIE_FILM_ROW), *((0x454, v) for v in range(20))]
                    assert [us.pred(*q) for q in asks] == [stock.pred(*q) for q in asks]
                    assert us.pred(0x454, NATURAL) == 3 and us.used() == stock.used()
                    for x in (us, stock): x.g.u8(MOVIE_FLAG, 0); x.dial(position, PHOTO)
                    assert (us.look(), us.used()) == (look, 0)
                    n += 1
                us.g.run(0x0215DEBC, STOP, (PIPELINE, 0), 40_000_000)
                assert (us.look(), us.used(), us.all_stored(), us.shows(0x451)) == before, (auto, position, hex(film), "STOCK")
                assert [us.pred(9, r) for r in (FILM_ROW, MONO_ROW, COLOR_ROW)] == plain
                us.dial(position); assert (us.look(), us.used(), us.all_stored()) == before[:3]
    us.auto(1); us.dial(NORMAL_DIAL)
    # The value cannot be reached through the film lists any more.
    us.choose(3); before = us.look(), us.used(), us.all_stored()
    for v in (NATURAL, REPRO): g.run(0x0215DEBC, STOP, (0x451, v), 40_000_000)
    assert (us.look(), us.used(), us.all_stored()) == before
    # The entries this kit offers: a 3D LUT only with --cube or --sd-cube.
    curves = [(menu, v) for menu, last in ((LUT_ROW, 2), (LOG_ROW, 2)) for v in range(1, last + 1) if us.pred(GROUP + menu, v) != 3]
    assert {menu for menu, _ in curves} == ({LUT_ROW, LOG_ROW} if cube else {LOG_ROW}), curves
    # STOCK while STOCK is on leaves the table and the log curve alone. A look replaces both.
    for menu, value in curves:
        read = lambda m=menu: us.g.call(g.sym["gfx_pro_native_menus_get_val"], m)  # noqa: E731
        us.row(menu, value); assert read() == value
        g.run(0x0215DEBC, STOP, (PIPELINE, 0), 40_000_000); assert read() == value
        us.choose(NATURAL); assert (read(), us.look(), us.used()) == (0, NATURAL, 0)
        us.row(menu, value); assert (read(), us.look(), us.used()) == (value, 0, before[1]), "the film from before is not back"
        us.row(menu, 0)
    # A 3D LUT or log curve replaces the film of the position it is chosen in. In the others our film and NATURAL rest.
    # There STOCK still brings back the film from before, also when NATURAL is chosen a second time, and STOCK chosen
    # while NATURAL rests ends it.
    pick = lambda v: g.run(0x0215DEBC, STOP, (PIPELINE, v), 40_000_000)  # noqa: E731
    lost = []
    for auto in (1, 0):
        us.auto(auto)
        for position, other in ((NORMAL_DIAL, 6), (7, NORMAL_DIAL), (7, 6)):
            for film in (3, 0x20, 0x22):
                for menu, value in curves:
                    for way in ("film rests", "NATURAL rests", "STOCK while NATURAL rests"):
                        us.dial(position); pick(0); us.choose(film); before = us.look(), us.used(), us.all_stored()
                        if way != "film rests": pick(1)
                        us.dial(other); us.row(menu, value); us.dial(position); assert us.look() == 0
                        if way != "STOCK while NATURAL rests": pick(2); assert us.look() == REPRO
                        pick(0); us.row(menu, 0); us.dial(other); us.dial(position)
                        if (us.look(), us.used(), us.all_stored()) != before: lost.append((auto, position, hex(film), menu, way, hex(us.look())))
    assert not lost, (len(lost), lost)
    us.auto(1); us.dial(NORMAL_DIAL)
    # A look kept in memory from an older version shows here, and STOCK leads back to the stored film.
    for position in (NORMAL_DIAL, 7):
        for value, look in ((1, NATURAL), (2, REPRO)):
            old = Menu(lib, ram, cfgdata, card, slot, True); old.dial(position); old.choose(3); film = old.used()
            fresh = Menu(lib, ram, cfgdata, card, slot, True); fresh.dial(position); fresh.choose(3)
            for name in ("s_ready", "s_bank", "s_shown"): fresh.g.u8(fresh.g.sym[name], 6 if name == "s_bank" else 0)
            for name in ("s_saved", "s_working"): fresh.g.put(fresh.g.sym[name], bytes(7))
            fresh.g.u8(fresh.state + 77, look)
            assert fresh.shows(PIPELINE) == value and fresh.pred(9, FILM_ROW) == 2
            fresh.g.run(0x0215DEBC, STOP, (PIPELINE, 0), 40_000_000)
            assert (fresh.look(), fresh.used(), fresh.shows(0x451)) == (0, film, 3), (position, fresh.look(), fresh.used())
    films = ", ".join(f"{k} {len(v)}" for k, v in offered.items())
    print(f"slot {slot}: row {at + 1} of I.Q., films offered: {films}. {n} choices keep the stored film, grey the film rows and lead back. {len(lost)} lost under {curves}", flush=True)


def back(lib, ram, cfgdata, card, slot):
    """BACK brings back the look, the film in use and all settings, and STOCK then still knows the film from before."""
    m = cancel.Menu(lib, ram, cfgdata, card, slot, cancel.tables(ram, card)); g, table = m.g, m.own[PIPELINE]
    look = lambda: g.r8(m.state + 77)  # noqa: E731
    everything = lambda: (m.ours(), g.r8(FILM), g.get(SETTINGS, SIZE))  # noqa: E731
    n = 0
    for position in (1, 7):
        for film in (1, 5, 10, 0x20, 0x22):
            for start in range(3):
                for path in ((1,), (0, 1), (1, 0), (2, 1, 0, 1)):
                    for how in ("BACK", "OK"):
                        m.mode(PHOTO, position); m.at(IQ, cancel.OK); g.u8(cancel.OPEN, 0)
                        m.store(PIPELINE, 0); m.store(0x451, film); m.store(PIPELINE, start)
                        m.at(IQ, cancel.OK); m.ask(PIPELINE); before = everything()
                        for value in path: assert m.step(table, PIPELINE, value)
                        chosen = look()
                        m.at(IQ, getattr(cancel, how)); m.ask(PIPELINE)
                        if how == "OK":
                            assert look() == chosen; continue
                        assert everything() == before, (position, hex(film), start, path)
                        m.store(PIPELINE, 0); assert look() == (film if film >= 0x20 else 0) and (film >= 0x20 or g.r8(FILM))
                        n += 1
    print(f"slot {slot}: BACK brought everything back {n} times", flush=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("card", type=Path); p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True); p.add_argument("--lib", type=Path, required=True)
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as work:
        lib = library(a.lib, work)
        ram = a.stock_ram.read_bytes()
        kit = json.loads((a.card / "manifest.json").read_text()); cube = bool(kit["user_cube"] or kit["sd_cube"])
        reads = "card_files" in kit["features"] and cube and not kit["user_cube"]
        for slot in "ab":
            if reads: loading(lib, ram, a.cfgdata.read_bytes(), a.card, menu_tables(ram, a.card), slot)
            else: print(f"slot {slot}: NOT RUN, this kit reads no 3D LUT from the card: another choice during the read, and no usable file", flush=True)
            run(lib, ram, a.cfgdata.read_bytes(), a.card, menu_tables(ram, a.card), slot, cube)
            back(lib, ram, a.cfgdata.read_bytes(), a.card, slot)


if __name__ == "__main__":
    main()
