# SPDX-License-Identifier: GPL-2.0-only
"""BACK in a list brings back what was set when the list was opened. Stock 2.13 code, both payload slots.

  python3 tests/replay_menu_cancel.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

The order of the calls is the one recorded in the running menu: a step asks the gate and stores the row, BACK
stores nothing, stock takes its own value back, and the next question comes from another list with event 9.
For every list of ours, the stock lists with rows of ours, and every start value:
  BACK               every byte this module keeps is as it was when the list was opened, except the counters,
                     and so are the rows of the page that are grey: the camera asks for them first, before any value
  OK, LEFT, RIGHT, a closed menu, another task, a change from outside: the choice stays, now and at the next visit
  a list on an Fn key: stock's own code closes it (0x0215BC60), and BACK brings back stock's value and ours together
  the Q menu: stock's own code for BACK (0x02153ED0) brings back stock's value and ours together, no other way out does
"""
import argparse
from hashlib import sha256
import json
import re
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from packer import menu_builder as mb  # noqa: E402
from tests.kit_table import open_rows  # noqa: E402
from tests.card_files import CLIPS, MODE, NEXT_MODE, SCREEN, mount  # noqa: E402
from tests.replay_card_load import cube  # noqa: E402
from tests.replay_real_log import param  # noqa: E402
from tests.isp_guest import STACK, STOP, Guest, library, zero_sections  # noqa: E402

ROW, LIST, OPEN, EVENT, UI, SETTINGS, SIZE = 0x02170F44, 0x01B07E7C, 0x01B08A24, 0x01CB6B70, 0x01C97EB8, 0x01C7339C, 0x9000
STORE, ASK, GATE, DIAL, STUB = 0x0215DEBC, 0x021697E4, 0x0215B650, 0x01CC0AA7, STOP + 0x200
DOWN, OK, BACK, LEFT, RIGHT, FN, UI_STACK = 0x3E, 1, 9, 0x40, 0x3C, 0x21, 6144
IQ, SHOOTING, MOVIE_SET = 0x0153BA48, 0x015537B8, 0x0151A098
LIVE_VIEW, REDRAW = 0x0354CB0A, 0x02DA3E52          # 1 = running; bit 1 = stock draws a new picture
LOOKS = 4, 5, 27, 57                           # CUSTOM 3D LUT, CUSTOM RECIPES, OPENLOG / HLG, and the film mode (COLOUR PIPELINE)
OTHERS = range(0x811, 0x820), range(0x828, 0x82C)       # playback tests, icons of SUBJECT DETECTION: no lists of settings
SOFT_SLEEP, FIRST, COUNT, M5994, M2997 = 54, 0x7D5, 56, 6, 4       # the rates as stock stores them: list value + 1
# list, group, photo or movie mode
STOCK = {"DYNAMIC RANGE, MY MENU": (0x01537140, 0x469, 33), "D RANGE PRIORITY, MY MENU": (0x01558C40, 0x473, 33),
         "SMOOTH SKIN, MY MENU": (0x01554980, 0xFF, 33), "DYNAMIC RANGE": (0x01537120, 0x469, 33), "D RANGE PRIORITY": (0x01558C20, 0x473, 33),
         "SMOOTH SKIN": (0x01554960, 0xFF, 33), "RAW RECORDING": (0x015533D8, 0x5E5, 33),
         "MOVIE SIZE": (0x0154F510, 0x406, 44), "MOVIE RATE": (0x0154F2F8, 0x408, 44),
         "MOVIE BIT RATE": (0x0154F150, 0x40B, 44),
         "SUBJECT DETECTION": (0x01533060, 0x3FA, 33), "SUBJECT DETECTION, MY MENU": (0x01533080, 0x3FA, 33),
         "MOVIE SUBJECT": (0x01533020, 0x3FB, 44), "MOVIE SUBJECT, MY MENU": (0x01533040, 0x3FB, 44),
         "MF ASSIST": (0x0154ED08, 0x55A, 33), "MF ASSIST, MY MENU": (0x0154ED28, 0x55A, 33),
         "MOVIE MF ASSIST": (0x0154E790, 0x55B, 44), "MOVIE MF ASSIST, MY MENU": (0x0154E7B0, 0x55B, 44),
         "SHUTTER TYPE": (0x01554840, 0x5E1, 33), "SHUTTER TYPE, MY MENU": (0x01554860, 0x5E1, 33),
         "FILE FORMAT": (0x0154EFF8, 0x40D, 44), "FILE FORMAT, MY MENU": (0x0154F018, 0x40D, 44)}
# DRIVE on its button and in the menu: the list, its bars in the order of the list, the list above. Values of ours: 0x600 + for the list itself.
DRIVE = {0x015012C8: 0, 0x014FB668: 0x014FC740}
DRIVE_GROUP, OURS = 0x608, {0: 0x20, 9: 7, 20: 10}                # setting: its value in the Drive list
MOVIE_FLAG = 0x0343EF85                                                      # 1 while the camera is set to movies
SERIES = {0: 1, 9: 2, 20: 4}                                               # setting: mode of pro_ser_select()
BARS = {9: 0x609, 20: 0x5E0}                                               # HDR MERGE and STAR TRAILS stand on stock's bars
SUBJECTS, EYES = {0x3FA: 0x01533060, 0x3FB: 0x01533020}, {0x3FE: 0x015335C8, 0x3FF: 0x015335A8}
STOCK_GROUPS = {group for _, group, _ in STOCK.values()}
FULL = {"menus", "hwlut", "picture", "stills", "cinema", "movie_table", "open_gate"}
FN_LIST, Q_LIST = {0x469: 0x0150D5E8, 0x473: 0x015130C0, 0xFF: 0x01511FE0}, {0x469: 0x01528488, 0x473: 0x0152F978, 0xFF: 0x0152E9B8}
Q_MOVIE = {"MOVIE SIZE": 0x0152C628, "MOVIE RATE": 0x0152C4F0, "MOVIE BIT RATE": 0x0152C348}
IQ_LIST = {0x469: 0x01537120, 0x473: 0x01558C20, 0xFF: 0x01554960}
# With 4:3 and Full HD 75p taken out, exactly these two stock lists have no row of ours.
RECORD = 24                                    # RECORD MODE, with the RAW rows in kits that have them
CLOSED = re.search(r"define PRO_GATE_43_CLOSED (\d)", (Path(__file__).resolve().parents[1] / "payload/src/pro_gate_table.h").read_text())[1] == "1"
AF_OPTIONS = 5                                             # one more each with PEOPLE FINDER and SECOND LOOK, set by Menu from the kit
STOCK_ONLY = ["MOVIE SIZE", "MOVIE RATE"] if CLOSED else []
NO_DR800 = ["DYNAMIC RANGE, MY MENU", "DYNAMIC RANGE"]       # and these two in a kit without the group dr800


def tables(ram, card):
    """The two menu regions the packer writes. The build folder does not keep them, so make them again and compare."""
    man = json.loads((card / "manifest.json").read_text())
    v = mb.build_menu_arena(ram, card / "_build/gfx100s_pro_menu_source.elf", mb.MENU_ARENA_SIZE,
                            mb.SHARED_STATE_LIMIT - mb.SHARED_STATE_BASE, enabled_features=set(man["features"]),
                            has_cube=bool(man["user_cube"] or man["sd_cube"]), has_flog=bool(man["user_flog"]),
                            feature_tests=bool(man.get("feature_tests")))
    out = []
    for r in man["regions"]:
        d = {"gfx100s_pro_menu_arena.bin": v.menu_arena, "gfx100s_pro_shared_state.bin": v.shared_state}.get(r["file"])
        if d:
            d = (d + bytes(r["size"]))[:r["size"]]
            assert sha256(d).hexdigest() == r["sha256"], r["file"]
            out.append((int(r["address"], 16), d))
    assert len(out) == 2
    return out


class Menu:
    def __init__(self, lib, ram, cfg, card, slot, regions):
        global AF_OPTIONS
        AF_OPTIONS = 5 + sum(n in json.loads((card / "manifest.json").read_text())["features"] for n in ("people", "second_look"))
        self.g = g = Guest(lib, ram, cfg, card, slot)
        for at, data in regions: g.put(at, data)
        self.files, self.route, self.wait = mount(g), 0, False
        self.files.update({"A:\\RECIPES\\RECIPE.TXT": b"WARMTH=10\n", "A:\\LENSES\\LENS1.TXT": b"LIGHT=2\n",
                           "A:\\LENSES\\LENS2.TXT": b"LIGHT=-3\nRED1=4\n", "A:\\LENSES\\LENS3.TXT": b"DISTORTION=20\n",
                           "A:\\LUTS\\USER.CUB": cube(16, (2, 1, 0)), "A:\\LOG\\MINE.FLOG": param("openlog-12")})
        g.put(STUB, struct.pack("<2I", 0xEE0D0F30, 0xE12FFF1E))      # number of the running task
        self.task(1)
        g.u8(MODE, 5); g.u8(NEXT_MODE, 0); g.put(SCREEN, bytes(2)); g.u32(CLIPS, 0)       # a menu over Live View
        g.call(g.sym["gfx_pro_native_menus_get_val"], 0)
        self.state = g.sym["g_pro_menu_state"]
        # The packer writes our lists. Find each by its group and a row array in the same memory.
        room, self.own = g.get(0x860000, 0x3F000), {}
        for at in range(0, len(room) - 32, 4):
            _, kind, group, _, page, _, parent, rows, *_ = struct.unpack_from("<4H6I", room, at)
            if (FIRST <= group < FIRST + COUNT or 0x820 <= group < 0x820 + AF_OPTIONS) and kind in (0, 8) and page in (7, 8) and \
                    0x860000 <= rows < 0x89F000 and 0x01000000 <= parent < 0x04000000:
                self.own.setdefault(group, 0x860000 + at)
            elif group >= FIRST and kind in (0, 8, 13) and page in (7, 8) and 0x860000 <= rows < 0x89F000 and \
                    0x01000000 <= parent < 0x04000000:
                assert any(group in r for r in OTHERS) or group - FIRST in OURS, ("a list this test does not know", hex(group), hex(0x860000 + at))
        # Only lists that a menu row of this kit opens.
        words = set(struct.unpack("<%dI" % (len(room) // 4), room))
        self.unused = sorted(k for k, at in self.own.items() if at not in words)
        self.own = {k: at for k, at in self.own.items() if at in words}
        self.af = g.sym["g_pro_af_option"]
        for bank in range(6):
            for at in (0x1F6F + bank * 1024, 0x38DB + bank * 592):
                g.u8(SETTINGS + at, 1); g.u8(SETTINGS + at + 1, 1)
        self.depth, self.left, self.closing = 0, {}, [0, 0, 0, 0]
        self.spans = list(zero_sections(card / "_build" / f"gfx100s_pro_slot_{slot}.elf")) + [(0x880000, 0x10000), (0x89A000, 0x5000)]
        self.mode(33, 1)

    def task(self, n): self.g.call(STUB, n)

    def mode(self, mode, position=1, full_hd=0):
        g = self.g
        g.u8(OPEN, 0); g.u8(DIAL, position); g.u8(UI, mode); g.run(0x0118B388, STOP, (mode,), 8_000_000)
        # Stock works these out anew after each store: ISO 800 for DR800, size and rate for the movie rows.
        # 23.98p (stored as 1) is the one rate every size of ours can have.
        self.shown = [(0x78, 20)] + ([(0x6C, 7 if full_hd else 8), (0x70, 2), (0x6E, full_hd or 1)] if mode == 44 else [])
        self.show()

    def show(self):
        for at, v in self.shown: self.g.u8(UI + at, v)
        self.g.u8(0x01C9843C, self.route)     # F-Log off for the HLG profile, on for the others

    def at(self, table, event, is_open=1):
        self.g.u32(LIST, table); self.g.u32(EVENT, event); self.g.u8(OPEN, is_open)

    def grey(self):
        """FILM SIMULATION and all rows of ours on the pages: 0 = can be chosen, 1 or 2 = grey, 3 = hidden."""
        film = self.ask(9, 0x24)
        self.show()                           # what BACK brought back made stock code run, and only here does that turn F-Log on
        return [film] + [self.ask(9, v) for v in range(0x300, 0x300 + COUNT)]

    def ask(self, group, row=None):
        g = self.g; g.put(STACK - UI_STACK, b"\xA5" * UI_STACK)
        r = g.run(ASK, STOP, (group,), 20_000_000) if row is None else g.run(ROW, STOP, (group, row), 20_000_000)
        left = g.get(STACK - UI_STACK, UI_STACK); self.depth = max(self.depth, UI_STACK - (len(left) - len(left.lstrip(b"\xA5"))))
        return r

    def close(self, page, key, group, who=0):
        """Stock's own way out of a list on a key. Keeps the stack used, 0 = with our part, 1 = stock alone."""
        g = self.g; g.put(STACK - UI_STACK, b"\xA5" * UI_STACK)
        g.run(0x0215BC60, STOP, (2, page, key, group), 80_000_000)
        left = g.get(STACK - UI_STACK, UI_STACK); self.closing[who] = max(self.closing[who], len(left.lstrip(b"\xA5")))

    def can(self, group, value): return self.g.run(GATE, STOP, (1, group, value), 8_000_000) == 1

    def store(self, group, value): self.g.run(STORE, STOP, (group, value), 20_000_000)

    def step(self, table, group, value, event=DOWN):
        """What the menu does when the cursor lands on a row."""
        self.at(table, event)
        self.show()
        if not self.can(group, value): return 0
        self.store(group, value); self.show()
        if self.files.wakes and not self.wait: self.files.load(); self.show()         # read while the list is open, used once it is left
        return 1

    def ours(self):
        """Every byte of the module's own memory that a choice may change, by name."""
        g = self.g
        out = {"state": g.get(self.state + 20, 64), "movie": g.get(0x89E100, 4), "af": g.get(self.af, AF_OPTIONS)}
        for name in ("chosen", "s_lens", "s_saved", "s_working", "s_shown", "s_card_lut", "s_chosen", "s_drive_last"):         # s_chosen: LIVE ND and the other merges of saved photos
            if name in g.sym: out[name] = g.get(g.sym[name], {"s_lens": 0, "s_card_lut": 0, "s_saved": 7, "s_working": 7, "chosen": 4, "s_chosen": 4, "s_drive_last": 3}.get(name, 1))
        if "s_lens_now" in g.sym: out["lens"] = g.get(g.w32(g.sym["s_lens_now"]), 10)
        table = g.w32(g.sym["s_card_lut"]) if "s_card_lut" in g.sym else 0
        # A table is only used while its choice is set.
        out["lut"] = g.get(table, 32768) if table and out["state"][4] in (1, 2) else b""
        curve = g.w32(g.sym["g_fsim_staged_sd_log"]) if "g_fsim_staged_sd_log" in g.sym else 0
        out["log"] = g.get(curve, 48) if curve and out["state"][27] == 7 else b""
        recipe = g.w32(g.sym["s_card_now"]) if "s_card_now" in g.sym else 0
        out["recipe"] = g.get(recipe, 6) if recipe and out["state"][5] == 3 else b""
        return out

    def memory(self):
        """All written memory of this slot. What BACK leaves different must be a counter or a cache."""
        return [(at, self.g.get(at, n)) for at, n in self.spans]

    def compare(self, was, what):
        for (lo, now), (_, old) in zip(self.memory(), was):
            for i in range(0, len(now), 4) if now != old else ():
                if now[i:i + 4] != old[i:i + 4]:
                    at = lo + i
                    base, name = max((v, k) for k, v in self.g.sym.items() if v <= at and k[0] != "$")
                    self.left.setdefault("%s+%#x" % (name, at - base), (hex(at), old[i:i + 4].hex(), now[i:i + 4].hex()) + what)

    def pending(self): return bool(self.files.due())

    def stock(self): return self.g.get(SETTINGS, SIZE), self.g.get(UI, 0x100)

    def stock_back(self, was):
        """Stock takes its own values back before it asks us anything."""
        self.g.put(SETTINGS, was[0]); self.g.put(UI, was[1])


# Counters, the recipe last read from the card (used only while CARD is chosen), the audio filter's change counter, and the
# look from before NATURAL (read only while NATURAL is on, and set again each time it goes on).
# The card loader's own memory: requests, results, buffers. What counts of it is in ours().
LOADER = ("s_ask", "s_number", "s_using", "s_reason", "s_due", "s_asked", "s_io", "s_job", "s_size", "s_text", "s_path", "s_cube", "s_piece", "s_entry",
          "s_lut_a", "s_lut_b", "s_card_lut", "s_lens", "s_lens_now", "s_file", "s_sd_log", "g_pro_card_taken", "work.a", "read_any.luts", "read_any.logs")
MAY_DIFFER = (*LOADER, "g_pro_menu_state+0x8", "g_pro_menu_state+0xc", "g_pro_menu_state+0x10", "s_card", "s_card_ok", "g_pro_audio_live_telem", "s_before")


def differ(a, b): return {k: (a[k].hex(), b[k].hex()) for k in a if a[k] != b[k]}


def leave(m, how, was, group, parent):
    if how == "BACK":
        m.stock_back(was); m.at(parent, BACK)
    elif how == "OK": m.at(parent, OK)
    elif how == "LEFT": m.at(parent, LEFT)
    elif how == "RIGHT": m.at(parent, RIGHT)
    elif how == "closed": m.g.u32(EVENT, 0x8029); m.g.u8(OPEN, 0)
    grey = m.grey() if how == "BACK" else None
    m.early = m.ours()                        # SCREEN SET-UP asks for no value in the menu task: all has to be done by now
    m.ask(group)
    return grey


def values(m, table, group):
    """The rows of the list as the camera shows them, without those that cannot be chosen now."""
    m.at(table, DOWN); m.show()
    at, rows = m.g.w32(table + 20), []
    while len(rows) < 40 and m.g.w32(at + 8 * len(rows)) < 0x1000: rows.append(m.g.w32(at + 8 * len(rows)))
    return [v for v in rows if m.can(group, v)]


def lists(m):
    for i in range(COUNT):
        if i != SOFT_SLEEP and FIRST + i in m.own: yield "own %d" % i, m.own[FIRST + i], FIRST + i, 33 if not 24 <= i <= 30 else 44
    for i in range(AF_OPTIONS):
        if 0x820 + i in m.own: yield "AF option %d" % i, m.own[0x820 + i], 0x820 + i, 33
    for name, (table, group, mode) in STOCK.items(): yield name, table, group, mode


def faces_on(m, table, group):
    """Our rows in SUBJECT DETECTION can only be chosen while the camera's own face detection is on."""
    if group in SUBJECTS: m.at(table, OK); m.store(group, 0)


def visit(m, name, table, group, usable, start, how, parent, counts, note=""):
    """Open the list with `start` set, pass every row and stop on another one, leave."""
    m.at(parent, OK); m.ask(group)
    faces_on(m, table, group)
    m.step(table, group, start, OK); m.at(parent, OK); m.ask(group)
    before, was, memory, grey = m.ours(), m.stock(), m.memory(), m.grey()
    for v in usable + usable[::-1]:
        counts["steps"] += m.step(table, group, v)
    m.step(table, group, next(v for v in usable[::-1] if v != start))
    after, last = m.ours(), m.pending()
    m.g.u8(LIVE_VIEW, 1); m.g.u8(REDRAW, 0)
    rows = leave(m, how, was, group, parent)
    assert not m.pending(), (name, how, "a file still waits")
    if last and how != "BACK":                                          # the row in use now is the one whose file was read
        after = m.ours()
        assert after["state"][group - FIRST] == next(v for v in usable[::-1] if v != start), (name, how)
    if how == "BACK":
        assert m.early == before, (name, hex(start), note, "not back before the page asks for a value", differ(before, m.early))
        assert rows == grey, (name, hex(start), note, "rows grey before and after BACK", grey, rows)
        m.at(m.g.w32(parent + 16) or SHOOTING, LEFT); m.ask(group); m.at(parent, RIGHT)
        assert m.grey() == rows, (name, hex(start), note, "rows grey after BACK and after opening the page again")
        look = any(before["state"][i] != after["state"][i] for i in LOOKS)
        assert bool(m.g.r8(REDRAW) & 2) == look, (name, hex(start), note, "new Live View picture", not look)
        counts["pictures"] += look
    now, want = m.ours(), before if how == "BACK" else after
    assert now == want, (name, hex(start), how, note, differ(want, now))
    if how == "BACK": m.compare(memory, (name, hex(start), note))
    # The next BACK, without a change, must not bring anything back.
    m.at(table, OK); m.ask(group); leave(m, "BACK", m.stock(), group, parent)
    assert m.ours() == now, (name, hex(start), how, note, "changed at the next visit", differ(now, m.ours()))
    counts["BACK" if how == "BACK" else "kept"] += 1
    return after != before


def walk(m):
    """Every list, every start value."""
    counts, same = dict.fromkeys(("lists", "steps", "BACK", "kept", "pictures", "stock only"), 0), []
    m.stock_only = []
    for name, table, group, mode in list(lists(m)):
        m.mode(mode, full_hd={0x408: M5994, 0x40D: M2997}.get(group, 0))
        kind, found = struct.unpack("<2H", m.g.get(table + 2, 4))
        assert kind not in (2, 3) and found == group, (name, "unexpected list", kind, hex(found))
        parent = m.g.w32(table + 16) or (MOVIE_SET if mode == 44 else IQ)
        faces_on(m, table, group)
        usable = values(m, table, group)
        if group in STOCK_GROUPS and max(usable, default=0) < 0x20:
            counts["stock only"] += 1                                 # this kit adds no row to the stock list
            m.stock_only.append(name)
            continue
        if len(usable) < 2:
            same.append(name)
            continue
        counts["lists"] += 1
        moved = 0
        for n, start in enumerate(usable):
            for how in ("BACK", "OK", "LEFT", "RIGHT", "closed") if n in (0, len(usable) - 1) else ("BACK",):
                moved |= visit(m, name, table, group, usable, start, how, parent, counts)
        if not moved: same.append(name)
        m.at(parent, OK); m.ask(group); m.step(table, group, usable[0], OK); m.at(parent, OK); m.ask(group)
    return counts, same


def fn_lists(m):
    """Lists on an Fn key, opened and closed by stock's own code. Returns how many ways out passed."""
    g, n = m.g, 0
    LEAVE, TAKE_BACK, KEEP = 0x0215BC60, (0x22, 0x24), (0x23, 0x25)

    def stock_value(group): return g.get(SETTINGS + {0x469: 0x340, 0x473: 0x342, 0xFF: 0x350}[group], 1)

    for group, table in FN_LIST.items():
        page, kind, _, disp = struct.unpack("<HBBH", g.get(table, 6))
        assert kind == 3 and disp == group, hex(table)
        m.mode(33); usable = values(m, table, group)
        assert len(usable) > 1 and (max(usable) >= 0x20) == (group != 0x469 or m.dr800), (hex(group), usable)
        for start in usable:
            for key in TAKE_BACK + KEEP + ("half press", "other task", "changed outside"):
                m.at(IQ, OK); m.ask(group); m.step(IQ_LIST[group], group, start, OK); m.at(IQ, OK); m.ask(group)
                g.u8(OPEN, 0); m.ask(group)
                m.at(table, FN); g.run(LEAVE, STOP, (1, page, 0, group), 40_000_000)      # opens: stock keeps its settings
                m.step(table, group, start, 0xA034)                                    # and stores the present value once
                before, was = m.ours(), stock_value(group)
                for v in usable + [next(v for v in usable[::-1] if v != start)]: m.step(table, group, v)
                after, now = m.ours(), stock_value(group)
                assert (after, now) != (before, was), (hex(group), start)
                if key == "changed outside": g.u8(m.state + 20 + 41, 2); after = m.ours()
                m.at(table, BACK if key in TAKE_BACK or key in ("other task", "changed outside") else 0x15)
                if key == "other task": m.task(65)
                if key != "half press": m.close(page, key if type(key) is int else 0x22, group, type(key) is not int)
                g.u8(OPEN, 0); g.u32(EVENT, 0xA037); m.task(65); m.ask(group); m.task(1); g.u32(EVENT, 0x8029); m.can(group, start)
                back = key in TAKE_BACK
                assert m.ours() == (before if back else after), (hex(group), hex(start), key, differ(before if back else after, m.ours()))
                if type(key) is int:
                    assert stock_value(group) == (was if back else now), ("stock's own value", hex(group), hex(start), key)
                g.u8(m.state + 20 + 41, 0); n += 1
        # Confirmed and opened again at once, with no question while it was closed: BACK goes to the confirmed value.
        for key in KEEP + ("half press",):
            for first, second in ((usable[-1], usable[0]), (usable[0], usable[-1])):
                m.at(IQ, OK); m.ask(group); m.step(IQ_LIST[group], group, second, OK); m.at(IQ, OK); m.ask(group)
                m.at(table, FN); g.run(LEAVE, STOP, (1, page, 0, group), 40_000_000); m.step(table, group, first)
                want, was = m.ours(), stock_value(group)
                if type(key) is int: m.close(page, key, group)
                m.at(table, FN); g.run(LEAVE, STOP, (1, page, 0, group), 40_000_000); m.step(table, group, second)
                assert (m.ours(), stock_value(group)) != (want, was)
                m.at(table, BACK); m.close(page, 0x22, group)
                assert m.ours() == want and stock_value(group) == was, ("opened again", hex(group), key, differ(want, m.ours()))
                n += 1
        m.at(IQ, OK); m.ask(group); m.step(IQ_LIST[group], group, usable[0], OK); m.at(IQ, OK); m.ask(group)
    return n


def q_lists(m):
    """Value lists of the Q menu, opened and left by stock's own code, as recorded with real keys: the tiles open the list with
    way 0x16, BACK leaves it with way 0x17 and key 0x22, OK with key 0x25. Key 0x24 was only read: stock treats it as 0x22. A half press or Q closes all of it. Returns how many ways out passed."""
    g, n, TILES, PAGE, WAYS = m.g, 0, 0x01527398, 4, 0x0215BC60
    lists = {STOCK[name][1]: (at, 44) for name, at in Q_MOVIE.items() if name not in m.stock_only}
    lists.update({group: (at, 33) for group, at in Q_LIST.items() if group != 0x469 or m.dr800})
    assert set(lists) >= {0x40B, 0x473, 0xFF}, lists

    KEYS = {"OK": (OK, 0x25), "key 0x24": (BACK, 0x24)}
    CLOSING = {"half press": 0x25, "all closed by BACK": 0x22}

    def way(how, key, group):
        g.put(STACK - UI_STACK, b"\xA5" * UI_STACK); g.run(WAYS, STOP, (how, PAGE, key, group), 80_000_000)
        left = g.get(STACK - UI_STACK, UI_STACK); m.closing[2 + (how == 0x17 and key != 0x25)] = max(m.closing[2 + (how == 0x17 and key != 0x25)], len(left.lstrip(b"\xA5")))

    def tiles(event): m.at(TILES, event); m.ask(9); m.ask(0x469)
    def opened(table, group, event=0xB010):
        """Stock saves its settings, and the list becomes the open one. The present row is stored again."""
        tiles(event); m.at(table, event); way(0x16, 0x25, group)

    def settings(): return g.get(SETTINGS, 0x1000), g.get(UI, 0x74), g.r8(UI + 0x587)
    for group, (table, mode) in lists.items():
        assert struct.unpack("<HBBH", g.get(table, 6)) == (PAGE, 2, 0, group) and g.w32(table + 16) == TILES, hex(table)
        m.mode(mode, 1, M5994 if group == 0x408 else 0)           # our rate is a row for Full HD at 59.94p
        rows = values(m, table, group); ours = [v for v in rows if v >= 0x20]
        assert ours and len(rows) > len(ours), (hex(group), rows)
        for start in rows:
            for step in (DOWN, RIGHT, LEFT, 0xB010):
                for how in ("BACK", "key 0x24", "OK", "half press", "all closed by BACK", "changed outside", "other task"):
                    if start != rows[0] and (step != DOWN or how not in ("BACK", "OK")): continue
                    if step != DOWN and how not in ("BACK", "OK"): continue
                    opened(table, group); m.step(table, group, start, step); tiles(OK)
                    opened(table, group); before, was = m.ours(), settings()
                    for v in rows + [next(v for v in rows[::-1] if v != start)]: assert m.step(table, group, v, step), (hex(group), hex(v))
                    if how == "changed outside": g.u8(m.state + 20 + 41, 2)
                    after, now = m.ours(), settings(); assert (after, now) != (before, was)
                    if how in CLOSING:
                        g.run(WAYS, STOP, (2, PAGE, CLOSING[how], group), 80_000_000); g.u8(OPEN, 0)
                        assert settings() == now, ("stock's own value", hex(group), hex(start), how)      # so ours stays too
                    else:
                        # Stock makes the tiles the open list first. Then it takes its settings back, or not.
                        m.at(TILES, KEYS.get(how, (BACK, 0))[0])
                        if how == "other task": m.task(65)
                        way(0x17, KEYS.get(how, (0, 0x22))[1], group)
                        if how == "other task": m.task(1)
                    if how in ("BACK", "key 0x24"): assert settings() == was, ("stock's own value", hex(group), hex(start))
                    want = before if how in ("BACK", "key 0x24") else after
                    assert m.ours() == want, (hex(group), hex(start), hex(step), how, "at once", differ(want, m.ours()))
                    assert g.w32(g.sym["s_copy_valid"]) == 0 or how in ("OK", "other task"), (how, "a copy is left")
                    if how in CLOSING: m.at(TILES, 0x8029, 0); m.ask(9)
                    tiles(BACK); assert m.ours() == want, (hex(group), hex(start), how, "after the next question")
                    assert g.w32(g.sym["s_copy_valid"]) == 0 and g.w32(g.sym["s_store_depth"]) == 0, (how, "a copy is left")
                    g.u8(m.state + 20 + 41, 0); n += 1
        opened(table, group); m.step(table, group, rows[0]); tiles(OK)
    m.mode(33)
    return n


def two_columns_closed(m, size, bits, sizes):
    """No size of ours in this build: a stock size in the first column, our bit rates in the second. Returns how many passed."""
    g, n, shown = m.g, 0, m.shown

    def same(want, what):
        nonlocal n
        assert m.ours() == want, (what, differ(want, m.ours()))
        n += 1

    def pick(table, group, value, event=DOWN):
        """As step(), but stock's own code says which size is shown afterwards."""
        m.at(table, event); assert m.can(group, value), (hex(group), hex(value)); m.store(group, value)
        if group == size[1]:
            m.shown = [(0x78, 20), (0x6C, g.r8(UI + 0x6C)), (0x70, g.r8(UI + 0x70)), (0x6E, 1)]
        m.show()

    def screen(): return g.r8(UI + 0x6C), g.r8(UI + 0x70)

    rates = [v for v in values(m, *bits) if v >= 0x20]
    assert sizes == [0, 1, 2, 3] and rates == [0x20, 0x21, 0x22, 0x23, 0x24], (sizes, rates)
    for first in sizes:
        for second in (v for v in sizes if v != first):
            for start in (0, rates[0], rates[-1]):
                m.at(MOVIE_SET, OK); m.ask(size[1]); pick(*size, first, OK); pick(*bits, start, OK); m.at(MOVIE_SET, OK); m.ask(size[1])
                before, old = m.ours(), screen()
                pick(*size, second); assert screen() != old; same(before, ("a stock size changes nothing of ours", first, second))
                new, was = screen(), m.stock()
                m.at(size[0], RIGHT); m.ask(0x404); m.at(bits[0], RIGHT); m.ask(bits[1])
                for v in rates:
                    pick(*bits, v); assert (m.ours() != before) == (v != start), ("bit rate", hex(v))
                pick(*bits, next(v for v in rates if v != start)); assert m.ours() != before
                m.stock_back(was); m.at(size[0], BACK); m.ask(0x404)
                same(before, ("stock size, RIGHT, bit rate, BACK", first, second, hex(start))); assert screen() == new, "size after BACK"
                m.at(MOVIE_SET, BACK); m.ask(size[1]); same(before, ("BACK once more", first, second, hex(start)))
    # 600 Mb/s back to stock's rate, and stock comes back with a size that has no room for it: nothing at all is brought back.
    # Both cancel_value_ok() and cancel_movie_ok() check that. Either one is enough, so this only fails without both.
    pick(*size, 0, OK); m.at(MOVIE_SET, OK); m.ask(size[1])
    for v in (0x21, 0x22):
        pick(*bits, v, OK); m.at(size[0], OK); m.ask(0x404); had, was = m.ours(), m.stock()
        pick(*bits, 0); after = m.ours(); assert after != had
        m.stock_back(was); g.u8(UI + 0x6C, 5); assert not m.can(bits[1], v)
        m.at(size[0], BACK); m.ask(0x404); same(after, ("refused as a whole", hex(v))); m.show()
    pick(*bits, 0, OK); m.at(MOVIE_SET, OK); m.ask(size[1]); m.shown = shown; m.mode(33)

    # While the old choice is put back, stock code may store something itself, here for a list above that is ours too.
    # That store must not start a copy of its own. No size of ours, so it is the new Live View picture after COLOUR PIPELINE.
    table, group, above, picture = m.own[FIRST + 55], FIRST + 55, FIRST + 41, 0x023785DC
    g.put(STUB + 0x40, struct.pack("<11I", 0xE92D4010, 0xE59F0018, 0xE3A01000, 0xE59FC014, 0xE12FFF3C, 0xE8BD4010,
                                   g.w32(picture), 0xE51FF004, picture + 4, above, STORE))
    assert g.w32(picture) == 0xE92D4800, "the first word moves to the stub, so it must be this PUSH"
    called, storing = [], []
    def new_picture(*_):
        called.append(len(storing)); return STUB + (0x40 if storing and storing.pop() else 0x58), 0
    g.jump(picture, new_picture)
    for start, look in ((0, 1), (0, 2), (1, 0), (2, 0), (1, 2), (2, 1)):
        m.at(IQ, OK); m.ask(group); m.step(table, group, start, OK); m.at(IQ, OK); m.ask(group)
        before, was = m.ours(), m.stock()
        m.step(table, group, look); assert m.ours() != before
        g.u8(LIVE_VIEW, 1); g.u8(REDRAW, 0); del called[:]; storing.append(1)
        m.stock_back(was); m.at(m.own[above], BACK); m.ask(above); same(before, ("a store during BACK", start, look))
        assert called[0] == 1 and not storing, ("the store during BACK did not run", called)
        assert g.r8(REDRAW) & 2, "no new Live View picture"
        assert g.w32(g.sym["s_copy_valid"]) == 0 and g.w32(g.sym["s_store_depth"]) == 0, "a store during BACK left a copy"
    m.at(IQ, OK); m.ask(group); m.step(table, group, 0, OK); m.at(IQ, OK); m.ask(group); m.mode(44)
    return n


def special(m):
    """The cases recorded or agreed besides the plain walk. Returns how many passed."""
    g, n = m.g, 0
    lut, log = m.own[FIRST + 4], m.own[FIRST + 27]

    def same(want, what):
        nonlocal n
        assert m.ours() == want, (what, differ(want, m.ours()))
        n += 1

    def fresh(table, group, start):
        m.at(IQ, OK); m.ask(group); m.step(table, group, start, OK); m.at(IQ, OK); m.ask(group)
        return m.ours(), m.stock()

    # A look, a 3D LUT and a log curve replace each other, in every position, and the film in use comes back too.
    for position in (1, 5, 6, 10):
        for film in (0, 0x20, 0x21, 0x24):
            for table, group in ((lut, FIRST + 4), (log, FIRST + 27)):
                m.mode(33, position); m.at(0x01557A40, OK); m.store(0x451, film)
                usable = values(m, table, group)
                if group == FIRST + 4 and len(usable) < 2: continue     # no 3D LUT in this kit
                used = g.r8(UI + 0x79)
                before, was = fresh(table, group, 0)
                for v in usable + [usable[-1]]: m.step(table, group, v)
                changed = m.ours() != before; assert changed or m.pending(), (position, hex(film), group, usable)
                g.u8(LIVE_VIEW, 1); g.u8(REDRAW, 0)
                leave(m, "BACK", was, group, IQ)
                assert bool(g.r8(REDRAW) & 2) == changed, ("no new Live View picture", position, hex(film), group)
                same(before, ("look", position, hex(film), group))
                assert g.r8(UI + 0x79) == used, ("film in use", position, hex(film), group, used, g.r8(UI + 0x79))
                m.at(IQ, OK); m.store(0x451, 0)
    m.mode(33)

    # What is grey on the page after BACK: COLOUR PIPELINE greys FILM SIMULATION, SHUTTER ANGLE greys SYNCHRO SCAN.
    for k, mode, row, on in ((55, 33, 0, 2), (28, 44, 30, 1)):
        m.mode(mode); page = IQ if mode == 33 else MOVIE_SET
        for start, look in ((0, 1), (0, 2), (1, 0), (2, 0), (1, 2)):
            m.at(page, OK); m.ask(FIRST + k); m.step(m.own[FIRST + k], FIRST + k, start, OK); m.at(page, OK); m.ask(FIRST + k)
            before, was, grey = m.ours(), m.stock(), m.grey()
            assert grey[row] == (on if start else 0), ("grey row", k, start, grey)
            assert m.step(m.own[FIRST + k], FIRST + k, look)
            assert leave(m, "BACK", was, FIRST + k, page) == grey, ("rows grey before and after BACK", k, start, look)
            same(before, ("rows grey", k, start, look))
            m.at(SHOOTING, LEFT); m.ask(FIRST + k); m.at(page, RIGHT)
            assert m.grey() == grey, ("rows grey after opening the page again", k, start, look)
        m.at(page, OK); m.step(m.own[FIRST + k], FIRST + k, 0, OK); m.at(page, OK); m.ask(FIRST + k)
    m.mode(33)
    table, group = STOCK["DYNAMIC RANGE" if m.dr800 else "D RANGE PRIORITY"][:2]

    # The log profiles, with F-Log on. BACK reads no file: the card is out.
    m.mode(44); m.route = 1; m.show()
    if values(m, log, FIRST + 27) != [0]:
        assert values(m, log, FIRST + 27) == [0, 1, 2, 3, 5, 6, 7]
        for start in (0, 1, 2, 3, 5, 6, 7):
            before, was = fresh(log, FIRST + 27, start); assert before["state"][27] == start
            for v in (2, 7, 6, 0) if start != 0 else (2, 7, 6): m.step(log, FIRST + 27, v)
            m.files.drives = ""; m.files.map(); calls = len(m.files.calls)
            g.u8(LIVE_VIEW, 1); g.u8(REDRAW, 0)
            leave(m, "BACK", was, FIRST + 27, IQ); m.files.finish(); same(before, ("log profile", start))
            assert g.r8(REDRAW) & 2, ("log profile", start, "no new Live View picture")
            assert len(m.files.calls) == calls; m.files.drives = "AB"; m.files.map()
        m.step(log, FIRST + 27, 0, OK)
    m.route = 0; m.mode(33)

    # A table that is part of the kit goes before the one on the card: it is there at once, and no file is read.
    if m.built_in:
        assert values(m, lut, FIRST + 4) == [0, 1, 2]
        for start in (0, 1, 2):
            for v in (1, 2, 0):
                for how in ("BACK", "OK", "LEFT", "RIGHT", "closed"):
                    before, was = fresh(lut, FIRST + 4, start); calls = len(m.files.calls)
                    m.step(lut, FIRST + 4, v); assert not m.pending() and m.ours()["state"][4] == v, ("built-in table", start, v)
                    leave(m, how, was, FIRST + 4, IQ)
                    if how == "BACK": same(before, ("built-in table", start, v))
                    assert m.ours()["state"][4] == (start if how == "BACK" else v) and not m.pending(), ("built-in table", start, v, how)
                    assert len(m.files.calls) == calls, ("a file was read beside the built-in table", start, v, how)
        m.at(IQ, OK); m.ask(FIRST + 4); m.step(lut, FIRST + 4, 0, OK); m.at(IQ, OK); m.ask(FIRST + 4)
    # A table from the card: BACK while the file is read, or when it is ready, and BACK to a table that was in use.
    elif 1 in values(m, lut, FIRST + 4):
        for start in (0, 1):
            for late in (0, 1):
                before, was = fresh(lut, FIRST + 4, start)
                m.step(lut, FIRST + 4, 0); m.wait = late; m.step(lut, FIRST + 4, 2); assert m.pending() != late
                leave(m, "BACK", was, FIRST + 4, IQ); m.wait = False
                if late: m.files.load()
                assert not m.pending(); same(before, ("BACK during the load", start, late))
        # Confirmed with OK, and ready while another list is open: the file waits, and BACK still cancels there.
        fresh(table, group, 1); fresh(lut, FIRST + 4, 0); m.wait = True; m.step(lut, FIRST + 4, 2); m.at(IQ, OK); m.ask(FIRST + 4)
        before, was = m.ours(), m.stock(); m.wait = False; m.step(table, group, 0x20); m.files.load(); m.step(table, group, 0x21)
        m.ask(group); assert m.pending() and m.ours()["state"][4] == 0
        leave(m, "BACK", was, group, IQ); now = m.ours(); assert not m.pending() and now["state"][4] == 2 and now["lut"]
        g.u8(m.state + 20 + 4, 0); same({**before, "lut": b""}, "BACK in the next list, then the file"); g.u8(m.state + 20 + 4, 2)
        # OK on a file, and the same list again before it is ready. Stock finds no marked row and stores the first one, OFF.
        for ready, event, how in ((r, e, h) for r in (0, 1) for e in (OK, RIGHT) for h in ("OK", "BACK", "closed")):
            m.at(IQ, OK); m.ask(FIRST + 4); m.step(lut, FIRST + 4, 0, OK); m.at(IQ, OK); m.ask(FIRST + 4)
            m.wait = True; m.step(lut, FIRST + 4, 2); m.at(IQ, OK); m.ask(FIRST + 4)
            m.at(lut, event); m.store(FIRST + 4, 0); m.wait = False; was = m.stock()
            if ready: m.files.load(); assert m.pending() and m.ours()["state"][4] == 0
            leave(m, how, was, FIRST + 4, IQ)
            if not ready: m.files.load()
            assert not m.pending() and m.ours()["state"][4] == 2, ("opened before the file was ready", ready, event, how)
        # Opened with the file in use: nothing is read, and it stays.
        m.at(IQ, OK); m.ask(FIRST + 4); now, calls = m.ours(), len(m.files.calls)
        m.step(lut, FIRST + 4, 2, OK); leave(m, "OK", m.stock(), FIRST + 4, IQ); same(now, "opened and left"); assert len(m.files.calls) == calls
        # The same list as if it were on an Fn key: stock's own code closes it while the file is read, or when it is ready.
        kind = g.r8(lut + 2); g.u8(lut + 2, 3)
        for start in (0, 2):
            for late in (0, 1):
                for key in (0x22, 0x23):
                    fresh(lut, FIRST + 4, start); m.files.load(); g.u8(OPEN, 0); m.ask(FIRST + 4)
                    m.at(lut, FN); g.run(0x0215BC60, STOP, (1, 8, 0, FIRST + 4), 40_000_000); m.step(lut, FIRST + 4, start, OK)
                    before = m.ours(); assert before["state"][4] == start
                    m.step(lut, FIRST + 4, 0); m.wait = late; m.step(lut, FIRST + 4, 2)
                    m.at(lut, BACK if key == 0x22 else LEFT); m.close(8, key, FIRST + 4); m.wait = False
                    if late: m.files.load()
                    g.u8(OPEN, 0); m.ask(FIRST + 4); assert not m.pending(), ("a file still waits", start, late, key)
                    if key == 0x22: same(before, ("BACK in a list on an Fn key, file", start, late))
                    else: assert m.ours()["state"][4] == 2, ("kept in a list on an Fn key, file", start, late)
        g.u8(lut + 2, kind); fresh(lut, FIRST + 4, 0)
        # A file that was on its way before the list was opened still comes after another choice and BACK.
        m.step(lut, FIRST + 4, 0, OK); m.at(IQ, OK); m.ask(FIRST + 4)
        m.wait = True; m.step(lut, FIRST + 4, 2); m.at(IQ, OK); m.ask(FIRST + 4)
        m.at(lut, OK); m.store(FIRST + 4, 0); was = m.stock(); m.step(lut, FIRST + 4, 0); m.wait = False
        leave(m, "BACK", was, FIRST + 4, IQ); m.files.load(); assert m.ours()["state"][4] == 2 and not m.pending()
        m.at(IQ, OK); m.ask(FIRST + 4); m.step(lut, FIRST + 4, 0, OK)

    # The file changed on the card since it was chosen. BACK brings back what was in use, not the new file, and reads
    # nothing. OK takes the new one, also on the same row.
    files = m.files
    for path, new, row, picks, mode in (("A:\\LUTS\\USER.CUB", cube(16, (1, 0, 2)), 4, (1, 2), 33), ("A:\\LOG\\MINE.FLOG", param("openlog-14"), 27, (7, 7), 44),
                                         ("A:\\RECIPES\\RECIPE.TXT", b"WARMTH=-40\n", 5, (3, 3), 33)):
        one, grp = m.own.get(FIRST + row), FIRST + row
        m.mode(mode); m.route = int(row == 27); m.show()
        if not one or picks[0] not in values(m, one, grp) or (row == 4 and m.built_in): continue
        for start in (picks[0], 0):
            for how in ("BACK", "OK"):
                old = files[path]; before, was = fresh(one, grp, start); files[path] = new
                for v in (0, picks[1], 0, picks[0], picks[1]): m.step(one, grp, v)
                opens = files.calls.count("open"); assert m.pending()
                leave(m, how, was, grp, IQ); assert not m.pending() and files.calls.count("open") == opens
                if how == "BACK": same(before, ("a new file", path, start, how))
                else: assert m.ours() != before and m.ours()["state"][row] == picks[1]
                files[path] = old; m.at(IQ, OK); m.ask(grp); m.step(one, grp, 0, OK); m.at(IQ, OK); m.ask(grp)
        m.step(one, grp, 0, OK)
    m.route = 0; m.mode(33)

    # Another task never takes, never brings back. Task 0 is an interrupt.
    for other in (65, 53, 0):
        before, was = fresh(table, group, 1); m.step(table, group, 0x20); after = m.ours()
        m.task(other); leave(m, "BACK", was, group, IQ); same(after, ("question from task", other))
        m.task(1); m.ask(group); same(before, "then from the menu task")
        before, was = fresh(table, group, 1); m.task(other); m.step(table, group, 0x20); after = m.ours()
        m.task(1); leave(m, "BACK", was, group, IQ); same(after, ("store from task", other))
        # The closed menu counts from any task. The next visit starts anew, also without another list between.
        before, was = fresh(table, group, 1); m.step(table, group, 0x20); after = m.ours()
        m.task(other); m.at(table, 0x8029, 0); m.ask(0x399); m.task(1); m.at(table, FN)
        m.step(table, group, 0x20); leave(m, "BACK", m.stock(), group, IQ); same(after, ("closed, seen by task", other))

    # A tap or a drag stores every row on its way, all in one event of the touch screen.
    two = STOCK["D RANGE PRIORITY"][:2]
    for event in (0xB00F, 0xB010, 0xB011):
        before, was = fresh(*two, 0)
        for v in (0x20, 0x21): assert m.step(*two, v, event)
        leave(m, "BACK", was, two[1], IQ); same(before, ("a tap over two rows, event", event))
        before, was = fresh(*two, 0)
        for v in (0x20, 0x21): m.step(*two, v, event)
        after = m.ours(); leave(m, "OK", was, two[1], IQ); same(after, ("a tap, then OK, event", event))

    # A film of ours, then a 3D LUT, the dial goes from C1 to C3, BACK: nothing is brought back, and no film is written.
    m.mode(33, 5); m.at(0x01557A40, OK); m.store(0x451, 0x20); m.at(IQ, OK); m.ask(0x451)
    curve = (lut, FIRST + 4) if len(values(m, lut, FIRST + 4)) > 1 else (log, FIRST + 27)
    m.step(*curve, values(m, *curve)[-1]); after = m.ours()
    g.u8(DIAL, 7); m.at(IQ, BACK); all_settings = g.get(SETTINGS, SIZE); m.ask(0x451)
    same(after, "dial turned"); assert g.get(SETTINGS, SIZE) == all_settings, "a stock setting was written"
    m.mode(33); m.at(0x01557A40, OK); m.store(0x451, 0)

    # SUBJECT DETECTION and the eye list behind FACE ON, for photos and movies.
    for (group, table), (eye, eyes), mode in zip(SUBJECTS.items(), EYES.items(), (33, 44)):
        m.mode(mode); faces_on(m, table, group); m.step(table, group, 0x23, OK); m.at(IQ, OK); m.ask(group)
        bird = m.ours()
        m.step(table, group, 0); none = m.ours(); assert none != bird
        m.at(eyes, RIGHT); m.ask(eye); inside = m.stock()                        # RIGHT keeps FACE ON
        for v in (0, 1, 2): m.step(eyes, eye, v)
        leave(m, "BACK", inside, eye, table); same(none, ("eye list, then BACK", hex(group)))
        leave(m, "BACK", inside, group, IQ); same(none, ("BACK once more", hex(group)))
        m.step(table, group, 0x23, OK); m.at(table, OK); m.ask(group); was = m.stock()
        m.step(eyes, eye, 0); assert m.ours() != bird
        leave(m, "BACK", was, eye, table); same(bird, ("BIRD before the eye list", hex(eye)))
        m.at(IQ, OK); m.ask(group); m.step(table, group, 1); leave(m, "BACK", was, group, IQ); same(bird, ("BIRD, FACE OFF, BACK", hex(group)))
        m.step(table, group, 0, OK); m.at(IQ, OK); m.ask(group)
    m.mode(33)

    # Something else changed after the last step, or before the next one: that change stays.
    fresh(table, group, 1); m.step(table, group, 0x20); g.u8(m.state + 20 + 41, 2); after = m.ours()
    leave(m, "BACK", m.stock(), group, IQ); same(after, "outside change at the end")
    fresh(table, group, 1); m.step(table, group, 0x20); g.u8(m.state + 20 + 41, 3); middle = m.ours()
    was = m.stock(); m.step(table, group, 1); leave(m, "BACK", was, group, IQ); same(middle, "outside change between two steps")
    g.u8(m.state + 20 + 41, 0)

    # Any other event at the first question.
    for event in (0, 0x21, 0x3A, 0x3E, 0x8029, 0x8046, 0xA034, 0x809):
        before, was = fresh(table, group, 1); m.step(table, group, 0x20); after = m.ours()
        m.stock_back(was); m.at(IQ, event); m.ask(group); same(after, ("event", hex(event)))

    # OK and at once BACK in the list above.
    before, was = fresh(table, group, 1); m.step(table, group, 0x20); after = m.ours()
    m.at(IQ, OK); m.ask(0x451); g.u32(EVENT, BACK); m.ask(0x451); same(after, "OK, then BACK")

    # Q menu: a question from another list brings nothing back, not even with event 9. Only stock's own code does, see q_lists().
    for lists_ in (Q_LIST,):
        for group_, table_ in lists_.items():
            assert g.r8(table_ + 2) == 2, hex(table_)
            if group_ == 0x469 and not m.dr800: continue      # no row of ours in it
            m.at(IQ, OK); m.ask(group_); m.step(table_, group_, 0, OK); m.at(IQ, OK); m.ask(group_); was = m.stock()
            assert m.step(table_, group_, 0x20); after = m.ours()
            leave(m, "BACK", was, group_, IQ); same(after, ("not from the menu", hex(table_)))

    # Two columns: RIGHT confirms the first one, BACK in the second only takes back the second.
    m.mode(44); size, bits = (STOCK[k][:2] for k in ("MOVIE SIZE", "MOVIE BIT RATE"))
    rows = values(m, *size); ours = [v for v in rows if v >= 0x20]
    assert bool(ours) != CLOSED, ("sizes of ours", ours)
    if CLOSED: n += two_columns_closed(m, size, bits, rows)
    else:
        m.at(MOVIE_SET, OK); m.ask(size[1]); m.step(*size, 0, OK); m.at(MOVIE_SET, OK); m.ask(size[1])
        before, was = m.ours(), m.stock()
        m.step(*size, ours[0]); kept, was = m.ours(), m.stock(); assert kept != before
        m.at(0x0154F530, RIGHT); m.ask(0x404); m.at(bits[0], RIGHT); m.ask(bits[1])
        m.step(*bits, 0x23); assert m.ours() != kept
        m.stock_back(was); m.at(0x0154F530, BACK); m.ask(0x404); same(kept, "size, RIGHT, bit rate, BACK")
        # BACK must not send the size itself: stock does, see movie_sizes().
        called = []
        def size_table(*_):
            called.append(g.r8(UI + 0x6C)); return STUB + 0x60, 0
        g.put(STUB + 0x60, struct.pack("<I", 0xE12FFF1E)); g.jump(0x020BD550, size_table)
        # From 59.94p to a size that is slower: stock's size and rate are its own again, and so is ours.
        shown, m.shown = m.shown, [(0x78, 20)]
        m.at(MOVIE_SET, OK); m.ask(size[1]); m.step(*size, 0, OK); m.at(MOVIE_SET, OK); m.ask(size[1])
        g.u8(UI + 0x6C, 8); g.u8(UI + 0x70, 2); g.u8(UI + 0x6E, M5994)
        before, was = m.ours(), m.stock()
        for v in ours:
            m.step(*size, v); assert m.ours() != before, ("59.94p", hex(v))
        assert g.r8(UI + 0x6E) != M5994, "the rate did not change"
        m.stock_back(was); m.at(0x0154F530, BACK); m.ask(0x404); same(before, "59.94p, a slower size, BACK")
        assert (g.r8(UI + 0x6C), g.r8(UI + 0x70), g.r8(UI + 0x6E)) == (8, 2, M5994), "size and rate after BACK"
        m.shown = shown; m.show()
        m.at(MOVIE_SET, OK); m.ask(size[1]); m.step(*size, ours[0], OK); m.at(MOVIE_SET, OK); m.ask(size[1])
        m.step(*bits, 0, OK); m.at(MOVIE_SET, OK); m.ask(size[1]); kept = m.ours()
        # Ours to stock and BACK, with stock's own size back.
        was = m.stock(); m.step(*size, 0); del called[:]
        m.stock_back(was); m.at(0x0154F530, BACK); m.ask(0x404); same(kept, "own size again")
        assert not called, ("our code sent the size", called)
        # Stock comes back with a size on which our row cannot be: nothing at all is brought back.
        m.step(*size, 0); after = m.ours(); m.stock_back(was); g.u8(UI + 0x6C, 7)
        m.at(0x0154F530, BACK); m.ask(0x404); same(after, "refused as a whole")
    m.mode(33)

    # A stored value this build does not have stays away, and so does everything else of that visit.
    v = m.own.get(FIRST + 49)
    if v:
        m.at(IQ, OK); m.ask(FIRST + 49); g.u8(m.state + 20 + 49, 7); m.step(v, FIRST + 49, 1); after = m.ours()
        leave(m, "BACK", m.stock(), FIRST + 49, IQ); same(after, "a value from another build")
        g.u8(m.state + 20 + 49, 0)
    return n


def drive(m):
    """DRIVE on its button and in the menu. Every step to a mode and a value, then BACK or OK. One of our modes at a time, stock's own
    drive below it is the one it works with, and BACK after any number of steps goes to what was set before. Returns the ways out."""
    g, n = m.g, 0
    def below():
        """The drive stock has, as a stock key handler hears it with the menu closed."""
        is_open = g.r8(OPEN); g.u8(OPEN, 0); v = m.ask(DRIVE_GROUP); g.u8(OPEN, is_open); return v

    m.mode(33)
    if "pro_ser_mode" in g.sym and "s_chosen" in g.sym: m.series = lambda: tuple(g.get(g.sym["s_chosen"], 2))[::-1]

    def bars(top):
        """The list above, then every bar of it: (table, group, value)."""
        rows, at, props = [], g.w32(top + 20), g.w32(top + 24)
        while g.w32(at + 8 * len(rows)) < 0x1000 : rows.append((g.w32(at + 8 * len(rows)), g.w32(at + 8 * len(rows) + 4)))
        assert len(rows) <= 10, "stock draws no Drive list of more than ten rows"
        out = []
        for value, bar in rows:
            if not bar: continue
            group, more = struct.unpack("<H", g.get(bar + 4, 2))[0], []
            assert g.w32(bar + 16) == top, (hex(bar), "the list above it")
            while g.w32(g.w32(bar + 20) + 8 * len(more)) < 0x1000: more.append(g.w32(g.w32(bar + 20) + 8 * len(more)))
            assert len(more) <= 7 or group == FIRST + 1, (hex(group), "stock draws no bar of more than seven")
            out.append((bar, group, [v for v in more if m.can(group, v)]))
        return out

    for top, above in DRIVE.items():
        found = bars(top); steps = [(t, k, v) for t, k, values_ in found for v in values_]
        mine = [(t, k, v, menu, v - (0x60 if menu in BARS else 0)) for t, k, v in steps for menu in OURS
                if k == BARS.get(menu, FIRST + menu) and v < 0x40 + 0x40 * (menu in BARS) and (menu not in BARS or v > 0x60)]
        assert {x[3] for x in mine} == {i for i in OURS if i in m.shown_rows}, ("our modes", mine)
        for start in [steps[0]] + [[x[:3] for x in mine if x[3] == menu][-1] for menu in OURS if menu in m.shown_rows]:
            for how in ("BACK", "OK"):
                g.u8(OPEN, 0); m.ask(DRIVE_GROUP); m.at(*((above, OK) if above else (top, FN)))
                if above: m.ask(DRIVE_GROUP)
                m.step(*start, OK); g.u8(OPEN, 0); m.ask(DRIVE_GROUP)                          # set and closed
                if above: m.at(above, OK); m.ask(DRIVE_GROUP)
                else: m.at(top, FN); g.run(0x0215BC60, STOP, (1, 3, 0, DRIVE_GROUP), 40_000_000)
                held = below(); before, was = m.ours(), m.stock()
                for t, k, v in steps + steps[::-1]:
                    m.at(top, DOWN); m.ask(DRIVE_GROUP); assert m.step(t, k, v), (hex(k), hex(v))
                    on = {i: g.r8(m.state + 20 + i) for i in OURS}
                    want = next(((x[3], x[4]) for x in mine if x[:3] == (t, k, v)), None)
                    assert {i: x for i, x in on.items() if x} == ({want[0]: want[1]} if want else {}), (hex(k), hex(v), on)
                    if hasattr(m, "series"): assert m.series() == (SERIES[want[0]], want[1]) if want else m.series()[0] == 0, ("what the shutter does", want, m.series())
                    if want:
                        assert m.ask(k) == v and m.ask(DRIVE_GROUP) == OURS[want[0]], ("read back", want, m.ask(k), m.ask(DRIVE_GROUP))
                m.step(*next(x for x in steps[::-1] if x != start)); after = m.ours()
                if above:
                    if how == "BACK": m.stock_back(was)
                    m.at(above, BACK if how == "BACK" else OK); m.ask(DRIVE_GROUP)
                else:
                    m.at(found[-1][0], BACK if how == "BACK" else OK); m.close(3, 0x22 if how == "BACK" else 0x25, found[-1][1]); g.u8(OPEN, 0); m.ask(DRIVE_GROUP)
                want = before if how == "BACK" else after
                assert m.ours() == want, ("DRIVE", hex(top), [hex(x) for x in start], how, differ(want, m.ours()))
                if how == "BACK": assert below() == held, ("stock's drive after BACK", hex(top), below(), held)
                n += 1
        g.u8(OPEN, 0); m.ask(DRIVE_GROUP); m.at(top, FN); m.step(*steps[0]); g.u8(OPEN, 0); m.ask(DRIVE_GROUP)
        assert not any(g.r8(m.state + 20 + i) for i in OURS)
    # For movies DRIVE has none of our modes, and a mode that is on for photos is not told to it.
    m.at(DRIVE_TOP := 0x015012C8, FN); m.step(*mine[0][:3]); m.mode(44); g.u8(MOVIE_FLAG, 1); m.at(DRIVE_TOP, FN)
    for *_, menu, _ in mine:
        assert m.g.run(ROW, STOP, (DRIVE_GROUP, OURS[menu]) if menu not in BARS else (BARS[menu], 0x62), 20_000_000) == 3, menu
    g.u8(MOVIE_FLAG, 0)
    m.mode(33); m.at(DRIVE_TOP, FN); m.step(*steps[0]); m.mode(33)
    return n


def movie_sizes(m):
    """Every movie size and rate, every other row of the two lists, then BACK: settings, stock's block and our bytes as before."""
    if not m.rows: return 0
    g, n, sent = m.g, 0, []
    m.mode(44); shown, m.shown = m.shown, [(0x78, 20)]            # size, shape and rate come from stock's own code here
    size, rate = STOCK["MOVIE SIZE"][:2], STOCK["MOVIE RATE"][:2]
    block = lambda: tuple(g.r8(UI + o) for o in (0x6C, 0x70, 0x6E))
    def send(*_):
        """Stock's request for the size. One more from us during BACK leaves the page empty or the wrong size on the screen (seen with real keys)."""
        sent.append(block()); return STUB + 0x60, 0
    g.put(STUB + 0x60, struct.pack("<I", 0xE12FFF1E)); g.jump(0x020BD550, send)
    def begin(first, speed, record=0):
        m.at(MOVIE_SET, OK); m.ask(size[1])
        for table, group, v in ((*size, 0), (*rate, 0), (*size, first), (*rate, speed)):
            if not m.step(table, group, v, OK): return 0
        if record: g.u8(m.state + 20 + RECORD, record)
        m.at(MOVIE_SET, OK); m.ask(size[1]); return 1
    raw = [v for v in (8, 9, 10) if m.can(FIRST + RECORD, v) or m.g.run(ROW, STOP, (FIRST + RECORD, v), 8_000_000) == 0]
    sizes, rates = values(m, *size), []
    for first in sizes:
        for speed in (0x20, 5, 4, 3, 2, 1, 0):
            if not begin(first, speed): continue
            rates.append((first, speed))
            for record in [0] + [r for r in raw if first == 0 and speed < (3 if r == 8 else 4)]:
                if record: assert begin(first, speed, record)
                before, was, there = m.ours(), m.stock(), block()                 # the same again after every BACK, so once is enough
                for table, group in (size, rate):
                    for v in values(m, table, group):
                        if not m.step(table, group, v): continue
                        m.at(table, DOWN); m.can(group, v); del sent[:]
                        m.stock_back(was); m.at(MOVIE_SET, BACK); m.ask(group)
                        what = (hex(first), speed, hex(group), hex(v), record)
                        assert m.ours() == before, ("our values after BACK", what)
                        assert m.stock() == was and block() == there, ("stock's size after BACK", what, block(), there)
                        # Stock's next questions, 0x0214DF8C. With an answer other than 0 it posts 0x739, which sends size and rate and draws the page.
                        row = first if group == size[1] else speed
                        assert any(g.run(GATE, STOP, (mode, group, row), 8_000_000) for mode in (3, 2, 1)), ("stock would not send the row in use", what)
                        assert g.run(GATE, STOP, (3, 0x739, 0), 8_000_000) == 1, ("stock would not send", what)
                        assert not sent, ("our code sent the size", what, sent)
                        n += 1
    starts, opened = {a for a, _ in rates}, m.rows & {0x20, 0x21}
    assert starts == {0, 1, 2, 3} | opened, ("sizes to start from", rates)
    assert ((2, 0x20) in rates) == (75 in m.rows), ("75p to start from", rates)
    m.sizes_raw = bool(raw); begin(0, 0); m.shown = shown; m.mode(33)
    return n


def expected_sizes(rows, kit):
    """How many BACKs movie_sizes() has to make: from every size with every rate it has, every row of both lists."""
    if not rows: return 0
    rates = {0: 6, 1: 6, 2: 6 + (75 in rows), 3: 6, **{k: v for k, v in ((0x21, 4), (0x20, 2)) if k in rows}}
    return sum(r * (len(rates) + r) for r in rates.values()) + 11 * (len(rates) + rates[0]) * ("movie_raw" in kit)     # RAW 4K at 3 rates, 2.3K and 3K at 4


def expected_others(rows, kit):
    """How many cases special(), fn_lists() and q_lists() have to pass, from the kit's groups alone, so that a part left out or shortened does not reach it.
    The lists' lengths are the kit's own rows: DYNAMIC RANGE 4 and DR800, D RANGE PRIORITY 6, SMOOTH SKIN 4, bit rates 4 and ours."""
    have, card, dr800 = set(kit["features"]), kit["user_cube"] or kit["sd_cube"], "dr800" in kit["features"]
    special = keys = tiles = 0
    if FULL <= have:
        special = 16 * (1 + bool(card)) + 10 + 7                                    # films with looks and logs, grey rows, log profiles
        special += (9 if kit["user_cube"] else 10 + 2 if card else 0) + 2 + 2       # 3D LUT with its file changed, then the log's and the recipe's file
        special += 12 + 6 + 1 + 8 + 2 + 8 + 1 + 2 + dr800 + 1                   # tasks, taps, dial, subjects, outside, events, OK, Q questions, another build
        special += 4 if rows & {0x20, 0x21} else 3 * 4 * 3 * 3 + 2 + 6              # two columns
        lists = [6, 4, 4 + (5 if "movie_buffers" in have else 3)] + [5] * dr800 + [4 + len(rows & {0x20, 0x21})] * bool(rows & {0x20, 0x21}) + [7] * (75 in rows)
        tiles = sum(2 * n + 11 for n in lists)
    if "picture" in have: keys = sum(7 * n + 6 for n in (6, 4, 4 + dr800))
    return special, keys, tiles


def main():
    global CLOSED, STOCK_ONLY
    p = argparse.ArgumentParser()
    p.add_argument("card", type=Path); p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True); p.add_argument("--lib", type=Path, required=True)
    a = p.parse_args(); ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    rows = open_rows(a.card); CLOSED = not rows & {0x20, 0x21}      # the kit's groups decide, not the source
    STOCK_ONLY = ["MOVIE SIZE"] * CLOSED + ["MOVIE RATE"] * (75 not in rows)
    with tempfile.TemporaryDirectory() as work:
        lib, regions = library(a.lib, work), tables(ram, a.card)
        kit = json.loads((a.card / "manifest.json").read_text())
        full = FULL <= set(kit["features"])
        want = ran = 0
        for slot in "ab":
            m = Menu(lib, ram, cfg, a.card, slot, regions)
            m.built_in, m.dr800, m.rows = bool(kit["user_cube"]), "dr800" in kit["features"], rows
            counts, same = walk(m)
            # Without --cube and --sd-cube the 3D LUT list has only OFF.
            alone = ["own 4"] if FIRST + 4 in m.own and not (kit["user_cube"] or kit["sd_cube"]) else []
            assert same == alone, ("lists in which nothing of ours changed", same)
            assert counts["lists"] == len(m.own) - (SOFT_SLEEP + FIRST in m.own) + len(STOCK) - counts["stock only"] - len(alone), counts
            assert not full or m.stock_only == ([] if m.dr800 else NO_DR800) + STOCK_ONLY, ("lists without a row of ours", m.stock_only, counts)
            passed = special(m) if full else 0
            cases = f"{passed} special cases" if full else "special cases not run (they need the full profile)"
            sizes, m.shown_rows = movie_sizes(m), mb.menu_policy(kit["features"])[0]
            ways = drive(m)
            keys = fn_lists(m) if "picture" in kit["features"] else 0
            tiles = q_lists(m) if full else 0
            wrong = {k: v for k, v in m.left.items() if k not in MAY_DIFFER and k.split("+")[0] not in MAY_DIFFER}
            assert not wrong, ("left different after BACK", wrong)
            lists = len(m.own) - (SOFT_SLEEP + FIRST in m.own) + len(STOCK) - len(m.stock_only) - len(alone)
            others = expected_others(rows, kit); assert (passed, keys, tiles) == others, ("special cases, Fn ways, Q ways", (passed, keys, tiles), "expected", others)
            want += lists + expected_sizes(rows, kit["features"]) + sum(others); ran += counts["lists"] + sizes + passed + keys + tiles
            print(f"slot {slot}: {counts['lists']} lists with rows of ours, {counts['stock only']} without, {counts['steps']} rows passed, {counts['BACK']} times BACK brought "
                  f"everything back, {counts['kept']} times another way out kept the choice, {keys} ways out of lists on an Fn key, {tiles} of lists in the Q menu, {cases}, {ways} ways out of DRIVE, {sizes} times BACK from another movie size or rate, {counts['pictures']} new Live View pictures, "
                  f"{m.depth} bytes of stack at most, closing a list on an Fn key {m.closing[0]} (stock alone {m.closing[1]})", flush=True)
        print(f"expected {want}, run {ran} lists, movie sizes, special cases, Fn ways and Q ways", flush=True)
        assert ran == want, "cases left out"


if __name__ == "__main__":
    main()
