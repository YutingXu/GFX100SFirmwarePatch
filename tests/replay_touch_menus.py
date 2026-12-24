#!/usr/bin/env python3
"""Touch in the menus, both payload slots against stock 2.13 code. SPDX-License-Identifier: GPL-2.0-only

The two hooks run from their real call sites, and stock's own menu commands move the cursor. Only drawing is left out.
replay_touch_menus.py CARD. With the option off every event and the touch task's answer are stock's.
Needs GFX_UNICORN_LIB and GFX_STOCK_RAM.
"""
import random
import struct
import sys
from pathlib import Path

import arm_guest
import replay_shoot_gate as gate

RECV, GATE, TP = 0x020ACA9C, 0x0124DFD8, 0x018A4048
OPEN, CTX, SCR, UI, EN, TICK = 0x01B08A24, 0x01B07E7C, 0x01CC6424, 0x01CBFC98, 0x018A404B, 0x0005C104
STATE = 0x02D6A89C                                           # SET UP: 2 its first page, 3 a plain list, 10 FORMAT's question, 61 RESET's
REQ, EVP = 0x7C10000, 0x7C10040
ROOT, PAGE, POPUP, USER, SLOTS = 0x01555040, 0x0153BA48, 0x01550330, 0x017DC984, 0x01572020
FILM = 0x0153A8C8
QUICK, BUTTONS, LEVER = 0x01550590, 0x017DCDCC, 0x01531368
SETUP = 0x017DFC64
MY_PAGES = 0x017DC6C4, 0x017DC6A4                            # MY MENU, stills and movie: number 0x62 and 0x69
LISTS = (0x400, 0x407, 0x410, 0x411, 0x412, 0x413, 0x447, 0x448, 0x45E)
UNTOUCH, PRESS, LONG, TAP, TWICE, DRAG, FLICK, LONGFLICK = range(0xB00C, 0xB014)
TOUCH = range(0xB00C, 0xB017)
POWER = (0x0006, 0x2004, 0xA00B, 0xA05D, 0xA002)

PASSES = 0x8044, 0x8046, 0x8029, 0x8053             # what stock sends for its own drawing while a list or SET UP opens
NEW_VALUE = 0x8045, 0xA0BC                              # after a new value, before stock takes OK. They end every other wait
ENDS = (6, 0x2004, 0xA00B, 0xA05D, 0xA002, 0xA004, 0x3000, 0x80E, 0x2032,      # the nine of review 3
        *POWER, 0xA005, 0xA0C0, 9, 62, 0xA, 0xB, 0xD, 0xE, 0xF, 0x80D, 0x2005, 0x2006, 0x3001, 0xA02D)
KEYS = 1, 9, 58, 60, 62, 64
WAIT, P2 = 0x012B6EE8, 56 + 77 * 2 + 38
EVERY = (*range(0x100), *range(0x2000, 0x2040), *range(0x8000, 0x8060), *range(0xA000, 0xA100), *range(0xAF00, 0xB00C),
         *range(0xB017, 0xB030), 0xFFFF, 0xFFFFFFFF)


class Cam:
    def __init__(s, card, slot):
        gate.CARD, gate.BUILD = Path(card), Path(card) / "_build"
        s.c = gate.Cam(slot)
        s.e = e = s.c.e
        s.sym = s.c.sym
        e.stub(0x021F856C)                                   # stock's queue read: the event is there already
        s.quiet = 0xE30C3104, 0xE3403005, 0xE5930000, 0xE2800002, 0xE5830000, 0xE3E00031, 0xE12FFF1E
        e.w32(WAIT, *s.quiet)                                # the same read with a limit: 20 ms go by and nothing came
        for a in (0x0215BC60, 0x01022530, 0x01022C60, 0x01022C90, 0x02170F44):
            e.stub(a)
        e.w32(REQ, 0, EVP, EVP + 4, EVP + 12)                # event, sub event with flags behind it, payload
        for t in (ROOT, *(e.r32(e.r32(ROOT + 0x14) + 8 * k + 4) for k in range(7)), POPUP, USER, SLOTS, QUICK, BUTTONS, LEVER, SETUP):
            e.w(t, arm_guest.IMG[t:t + 32])                  # stock's own rows: ours are filled in at start-up
        s.live = s.sym["g_pro_touch_ui_live"]
        s.elf = (gate.BUILD / f"gfx100s_pro_slot_{slot}.elf").read_bytes()
        s.values, s.stored, s.keys, s.sent = False, 0, 0, []
        s.writes, s.cmds, s.id = [], [], 0
        s.lines = {}                                         # lists of MY MENU, which stock fills in at run time

        def wrote(_u, _t, a, _n, _v, _d):
            if not arm_guest.STACK - 0x4000 <= a < arm_guest.STACK + 64:
                s.writes.append(a)
        e.hook(wrote, kind=2048)
        e.hook(lambda *a: s.cmds.append((e.reg("r0"), e.reg("r2"))), 0x01F35148, 0x01F35148)
        s.fingers(0)

    def option(s, v):
        s.e.w(s.c.tab + 46, bytes([v]))

    def tick(s, n):
        s.e.w32(TICK, s.e.r32(TICK) + n)

    def menu(s, tbl, scr, ui=3, row=0, state=None, setup=None):
        e = s.e
        e.w32(STATE, (2 if scr == 0x407 else 3) if setup is None else setup)
        if tbl:
            t = tbl
            while t:                                         # stock's own rows here too, up to the root
                e.w(t, s.lines.get(t, arm_guest.IMG[t:t + 32]))
                t = e.r32(t + 0x10)
            ents, k = e.r32(tbl + 0x14), 0
            while e.r32(ents + 8 * k) != 0x7FFFFFFE:
                k += 1
            st = bytes(state or bytes(k))[:k]
            pos = sum(x != 3 for x in st[:row])
            e.w32(CTX, tbl)
            e.w32(CTX + 8, row, pos, sum(x != 3 for x in st), max(0, pos - 7), k)
            e.w(CTX + 0x20, st)
            e.w(CTX + 0xB78, bytes(48))                      # where BACK leads: the parent
        up = e.r32(tbl + 0x10) if tbl else 0                 # a list of values: over a page and with the page's number
        s.values = bool(up and e.r32(up + 0x10)) and (up in MY_PAGES or e.r32(up) & 0xFFFF == e.r32(tbl) & 0xFFFF)
        s.stored = row
        e.w(OPEN, bytes([bool(tbl)]))
        e.w(SCR, struct.pack("<H", scr))
        e.w(UI, bytes([ui]))

    def row(s):
        return s.e.r32(CTX + 8)

    def fingers(s, a, b=0):
        s.e.w(TP + 0x32, bytes([a]))
        s.e.w(TP + 0x3E, bytes([b]))
        s.e.w(TP + 0x2C, bytes([0x80 if a else 0]))

    def gate(s):
        s.e.reg("r4", TP)
        s.e.reg("sp", arm_guest.STACK)
        s.e.start(GATE, GATE + 4)
        return s.e.reg("r3")

    def down(s, second=False, x=500, y=300):
        """A finger goes down: stock's driver numbers it, then the gate hook runs at its real place."""
        s.id += 1
        s.e.w(TP + (0x3A if second else 0x2E), struct.pack("<2H", x, y))
        s.e.w32(TP + (0x40 if second else 0x34), s.id)
        s.fingers(*((2, 1) if second else (1, 0)))
        r = s.gate()
        s.fingers(2, 2 if second else 0)
        return s.id, r

    def send(s, ev, i=0, x=0, y=0, sx=0, sy=0, at=RECV, sub=0, flag=0):
        s.e.w32(EVP, ev, sub, flag, i, x, y, sx, sy, 0)
        s.writes.clear()
        s.cmds.clear()
        if at == RECV:
            s.e.reg("r0", REQ)
            s.e.reg("sp", arm_guest.STACK)
            s.e.start(at, at + 4)
        else:
            s.e.call(at, REQ)
        r = s.e.r32(EVP)
        s.after = []
        if ev in TOUCH and r in KEYS:                        # a key is let go at once, before anything else
            keep = s.writes[:], s.cmds[:], s.e.r(EVP, 64)
            assert s.read(at) == r | 0x800, hex(r)
            s.writes, s.cmds = keep[:2]
            s.e.w(EVP, keep[2])
        if ev in TOUCH and r in (58, 62) and s.values:       # stock handles the key: one row, and it stores that value
            writes, cmds = s.writes[:], s.cmds[:]
            s.e.call(0x01F35148, 4 if r == 62 else 5, s.e.r32(s.e.r32(CTX)) & 0xFFFF, 1, 0)
            s.stored, s.writes, s.cmds, s.keys = s.row(), writes, cmds, s.keys + 1
            s.after = s.follow() if at == RECV else []
            r = s.after[0] if s.after else 0
        assert not s.values or s.row() == s.stored, "a row is marked and its value not stored"
        return r

    def follow(s, at=RECV, most=9, sets=(1, 64)):
        """Stock asks for its next event. What comes from us before the one that waits there."""
        got, keep = [], (s.writes[:], s.cmds[:])
        while len(got) < most and (r := s.read(at)) != 0x2004:
            assert r in KEYS and s.read(at) == r | 0x800, hex(r)
            got.append(r)
            if r in sets:           # it closes the list, and nothing follows any more
                o = s.e.r(OPEN, 1)
                s.e.w(OPEN, b"\0")
                assert s.read(at) == 0x2004
                s.e.w(OPEN, o)
                break
        s.writes, s.cmds = keep
        return got

    def read(s, at=RECV):
        """One read of the queue, in which 0x2004 waits."""
        s.e.w32(EVP, 0x2004, 7, 8, 1, 2, 3, 4, 5, 6)
        if at == RECV:
            s.e.reg("r0", REQ)
            s.e.reg("sp", arm_guest.STACK)
            s.e.start(RECV, RECV + 4)
        else:
            s.e.call(at, REQ)
        r = s.e.r32(EVP)
        if r == 0x2004:
            assert s.e.r32(EVP, 9) == (0x2004, 7, 8, 1, 2, 3, 4, 5, 6)
            return r
        assert s.e.r32(EVP, 9) == (r, 0, 0, 0, 0, 0, 0, 0, 0), "a key of ours is an empty event with a number"
        return r

    def panel(s, down, x, y, ticks=1):
        """One reading of the touch panel through stock's own driver, our gate and stock's own gesture code. What it sends."""
        e = s.e
        if not s.sent:
            e.w32(0x018C3CF0, 0x7D00000)
            e.w32(0x012B7254, 0xE30C1104, 0xE3401005, 0xE5911000, 0xE3A0200A, 0xE0010192, 0xE5801000, 0xE12FFF1E)  # the clock in ms
            for a in (0x012B8F14, 0x012B8F60):
                e.stub(a)
            e.w(0x012CB064, bytes.fromhex("1eff2fe1"))
            e.flush()
            e.hook(lambda *a: s.sent.append(e.r32(e.reg("r0"))), 0x012CB064, 0x012CB064)
            s.sent.append(0)
        s.tick(ticks)
        n = len(s.sent)
        old = e.r8(TP + 0x2C) & 0x80
        e.w(TP + 0x32, bytes([(2 if old else 1) if down else (3 if old else 0)]))
        if down and not old:
            s.id += 1
            e.w32(TP + 0x34, s.id)
        e.w(TP + 0x2C, bytes([0x80 if down else 0]) + bytes(1) + struct.pack("<HH", x, y))
        if down or old:                                      # the panel reports a finger, and once that it has gone
            e.reg("r4", TP)
            e.reg("r11", arm_guest.STACK - 0x100)
            e.reg("sp", arm_guest.STACK - 0x200)
            e.start(GATE, 0x0124E240)
        e.call(0x0124FD44)                                   # stock's timer
        return s.sent[n:]

    def tap(s, x, y, ev=TAP):
        i, _ = s.down(x=x, y=y)
        s.fingers(0)
        return s.send(ev, i, x, y)


SCREENS = [(0, 0x100, 3), (0, 0x456, 3), (PAGE, 0x400, 3), (POPUP, 0x400, 3), (SETUP, 0x407, 5), (USER, 0x45E, 5), (BUTTONS, 0x448, 5),
           (SLOTS, 0x42C, 5), (0, 0x407, 5), (0, 0x112, 3), (0, 0x200, 4), (PAGE, 0x456, 3)]


def others(c):
    """Every event that is not a touch leaves unchanged, writes nothing and runs the same few instructions."""
    pcs, paths, n = [], set(), 0
    hook, tramp, follow = c.sym["gfx_pro_hook_touch_ui_recv"], c.sym["gfx_pro_tramp_touch_ui_recv"], c.sym["gfx_pro_touch_ui_next"]
    end = min(a for a in c.sym.values() if a > follow + 0x100)
    c.e.hook(lambda _u, a, *_: pcs.append(a), 0x00800000, 0x00FFFFFF)
    for mode in (0, 1, 2):
        c.option(mode)
        for screen in SCREENS:
            c.menu(*screen)
            c.down()
            before = c.e.r(c.live, 32)
            for ev in EVERY if mode == 1 and screen[0] == PAGE else (*POWER, 1, 9, 58, 62, 0xB00B, 0xB017):
                pcs.clear()
                assert c.send(ev, 5, 700, 300, 1, 2, sub=0x123, flag=0x800) == ev
                assert c.e.r32(EVP + 4, 8) == (0x123, 0x800, 5, 700, 300, 1, 2, 0)
                assert not c.writes and not c.cmds and c.e.r(c.live, 32) == before, hex(ev)
                # the two words that lead to the running slot, the trampoline, the first lines of the hook
                assert all(hook <= p < hook + 0x80 or tramp <= p < tramp + 0x54 or follow <= p < end for p in pcs[2:]), (hex(ev), [hex(p) for p in pcs[2:] if not (hook <= p < hook + 0x80 or tramp <= p < tramp + 0x54 or follow <= p < end)], hex(hook), hex(tramp), hex(follow))
                paths.add(tuple(pcs))
                n += 1
    longest = max(map(len, paths))
    assert longest <= 55 and len(paths) <= 2, (longest, len(paths))    # below and above the touch events
    return n, longest


def stock_when_off(c):
    """Option off: every touch event goes on as it came, nothing is written, and the touch task gets stock's own byte."""
    n = 0
    c.option(0)
    for screen in SCREENS:
        for en in (0, 1, 2):
            for ev in TOUCH:
                c.menu(*screen)
                c.e.w(EN, bytes([en]))
                before = c.e.r(c.live, 32)
                _, g = c.down()
                c.fingers(0)
                assert g == en
                assert c.send(ev, 1, 700, 300, 400, 300, sub=5, flag=6) == ev
                assert c.e.r32(EVP, 8) == (ev, 5, 6, 1, 700, 300, 400, 300)
                assert not c.writes and not c.cmds and c.e.r(c.live, 32) == before
                n += 1
    c.e.w(EN, b"\1")
    return n


def rules(c):
    e = c.e
    row = lambda k: 96 + 77 * k + 38
    e.w(EN, b"\1")
    c.option(1)
    e.w32(TICK, 1000)
    c.menu(PAGE, 0x400)
    assert c.tap(500, row(5)) == 0 and c.row() == 5 and c.cmds == [(4, 5)]      # a row: one command
    assert c.tap(500, row(5)) == 1 and c.row() == 5                             # again: OK
    c.tick(50)
    c.menu(PAGE, 0x400)
    assert c.tap(500, row(5), TWICE) == 1 and c.row() == 5
    c.tick(50)
    c.menu(PAGE, 0x400, state=[0, 0, 2, 3, 0] + [0] * 60)
    assert c.tap(500, row(2)) == 0 and c.row() == 0 and not c.cmds              # greyed
    assert c.tap(500, row(3)) == 0 and c.row() == 4 and c.cmds == [(4, 2)]      # below a greyed and a hidden one
    c.menu(PAGE, 0x400, row=10)
    assert c.tap(500, row(0)) == 0 and c.row() == 8                             # second page
    # A slow drag of four rows, up and down again. Stock gives the point of the event before, not the first one
    c.menu(PAGE, 0x400)
    i, _ = c.down()
    path = [*range(640, 330, -10), *range(330, 650, 10)]
    for was, y in zip([640, *path], path):
        assert c.send(DRAG, i, 500, y, 500, was) == 0 and abs(640 - y - 77 * c.row()) < 52, (y, c.row())
    assert c.send(UNTOUCH, i, 500, 640) == 0 and c.row() == 0
    # Every list of values, in the photo, movie and SET UP pages and in MY MENU: a tap on a value marks it with stock's
    # own key and sets it with stock's own OK. A tap beside the list is BACK. FORMAT and RESET only close.
    seen, chosen, closed, wheels = set(), 0, 0, 0
    mine = [t for t in range(0x01500000, 0x01590000, 4) if arm_guest.IMG[t + 16:t + 20] == struct.pack("<I", 0x0151F210)
            and arm_guest.IMG[t + 2] in (0, 3, 8) and struct.unpack_from("<I", arm_guest.IMG, t)[0] >> 16 in (0, 3, 8)
            and 0x5D <= struct.unpack_from("<H", arm_guest.IMG, t)[0] <= 0x68 and 0x01500000 < struct.unpack_from("<I", arm_guest.IMG, t + 20)[0] < 0x01590000]
    # Stock copies the head of such a list into the line's own list, below MY MENU's page (seen in the full emulator)
    lines = {}
    for page in MY_PAGES:
        first = struct.unpack_from("<I", arm_guest.IMG, struct.unpack_from("<I", arm_guest.IMG, page + 0x14)[0] + 4)[0]
        assert struct.unpack_from("<I", arm_guest.IMG, first + 0x10)[0] == page, hex(first)
        lines[page] = first, [bytes(arm_guest.IMG[t:t + 0x10]) + struct.pack("<I", page) + bytes(arm_guest.IMG[t + 0x14:t + 32]) for t in mine]
    places = [(lst, 0x400, None) for lst in mine] + [(first, 0x400, head) for first, heads in lines.values() for head in heads]
    for page, scr in ((PAGE, 0x400), (0x01537B58, 0x400), (0x015537B8, 0x400), (0x015373B0, 0x400), (0x015180E0, 0x400), (0x0151A098, 0x400),
                      (0x01517E20, 0x400), (0x01517B28, 0x400), (0x0151A420, 0x400),
                      (USER, 0x45E), (BUTTONS, 0x45E), (0x017DFA9C, 0x45E), (0x017DFC44, 0x45E), (0x017DF494, 0x45E), (0x017DF20C, 0x45E)):
        at = struct.unpack_from("<I", arm_guest.IMG, page + 0x14)[0]
        while struct.unpack_from("<I", arm_guest.IMG, at)[0] != 0x7FFFFFFE:
            lst, at = struct.unpack_from("<I", arm_guest.IMG, at + 4)[0], at + 8
            if lst and struct.unpack_from("<I", arm_guest.IMG, lst + 0x10)[0] == page:
                places.append((lst, scr, None))
    for lst, scr, head in places:
        if (lst, head) in seen:
            continue
        seen.add((lst, head))
        c.lines = {lst: head} if head else {}
        head = head or arm_guest.IMG[lst:lst + 32]
        ident, item = struct.unpack_from("<I", head)[0], struct.unpack_from("<H", head, 4)[0]
        kind, parent, ents = ident >> 16 & 0xFF, *struct.unpack_from("<2I", head, 0x10)
        over = parent in (0x0151F210, *MY_PAGES) or ident & 0xFFFF == struct.unpack_from("<H", arm_guest.IMG, parent)[0]
        n = 0
        while ents and struct.unpack_from("<I", arm_guest.IMG, ents + 8 * n)[0] != 0x7FFFFFFE:
            n += 1
        if not over or not n or kind not in (0, 3, 8):
            continue
        ui = 3 if scr == 0x400 else 5
        def fresh(**kw):
            c.tick(50)
            c.menu(lst, scr, ui=ui, **kw)
            c.values, c.stored = True, c.row()
        starts, sets = item in (0x12B, 0x15E), 64 if item in (0x3D7, 0x3D8) else 1        # WHITE BALANCE: LEFT sets, OK is its shift
        for x, y in ((40, 200), (40, 450)) if kind == 3 else ((200, 300), (40, 450), (600, 730), (390, 60)):
            for ev in (TAP, UNTOUCH, TWICE):
                fresh()
                assert c.tap(x, y, ev) == 9 and c.row() == 0 and not c.cmds, (hex(lst), x, y)
                closed += 1
        for k in range(min(n, 5 if kind == 3 else 8)):
            y = 384 + 80 * k if kind == 3 else 56 + 77 * (k + max(0, 8 - n) // 2) + 38
            for ev in (TAP, UNTOUCH, TWICE):
                fresh()
                r = c.tap(790, y, ev)
                if starts:
                    assert not r and c.row() == 0 and not c.cmds, hex(lst)
                else:
                    assert r == sets and c.row() == k and c.after == ([sets] if k else []) and c.follow() == [], (hex(lst), k, r, c.row(), c.after)
                    chosen += 1
            if k and not starts:                             # greyed: nothing
                fresh(state=[0] * k + [2] + [0] * n)
                assert not c.tap(790, y) and c.row() == 0 and not c.cmds
        if not starts and n > 1:                             # the list or its cursor changes before OK: no OK
            for change in ("row", "list", "closed", "late"):
                fresh()
                i, _ = c.down()
                c.fingers(0)
                follow, c.follow = c.follow, lambda: []
                c.send(TAP, i, 790, 464 if kind == 3 else 56 + 77 * (1 + max(0, 8 - n) // 2) + 38)
                c.follow = follow
                if change == "row":
                    if n < 3:
                        continue
                    e.w32(CTX + 8, 2)
                elif change == "list":
                    c.menu(PAGE, 0x400)
                elif change == "late":
                    c.tick(101)
                else:
                    c.menu(0, 0x100)
                assert c.follow() == [] and c.follow() == [], change
        wheels += kind == 3
    c.lines = {}
    assert len(seen) > 150 and chosen > 1500 and closed > 1000 and wheels > 7, (len(seen), chosen, closed, wheels)
    c.counts = (len(seen), chosen, closed)
    # TOUCH IN MENUS chooses OFF by touch: the value counts from the key on, and OK still follows
    c.menu(POPUP, 0x400, row=3)
    c.tick(50)
    i, _ = c.down()
    c.fingers(0)
    follow, c.follow = c.follow, lambda: []
    c.send(TAP, i, 700, 56 + 77 * 2 + 38)
    c.follow = follow
    c.option(0)
    assert c.row() == 2 and c.follow() == [1]
    c.option(1)
    # The wheel of FILM SIMULATION: the film in use at 384, the others 80 px apart
    for y, k in ((464, 1), (544, 2), (704, 4), (384, 0)):
        c.tick(50)
        c.menu(FILM, 0x400)
        assert c.tap(790, y) == 1 and c.row() == k, (y, c.row())
        c.menu(FILM, 0x400, row=5)
        c.tick(50)
        assert c.tap(790, 768 - y) == 1 and c.row() == 5 - k, (y, c.row())
    for x, y, key in ((500, 384, 1), (100, 384, 9), (500, 464, 0), (200, 300, 0), (790, 304, 0), (790, 424, 0)):
        c.tick(50)
        c.menu(FILM, 0x400)
        assert c.tap(x, y) == key and c.row() == 0 and not c.cmds, (x, y)
    c.tick(50)
    c.menu(FILM, 0x400)
    i, _ = c.down()
    for y in range(690, 290, -10):
        assert c.send(DRAG, i, 790, y, 790, y + 10) == 0 and abs(700 - y - 80 * c.row()) < 53, (y, c.row())
    assert c.send(UNTOUCH, i, 790, 300) == 0 and c.row() == 5
    # SET UP: a page with rows from the top, a short page and a short list of values with rows in the middle
    for tbl, scr, x, row0, n in ((BUTTONS, 0x448, 300, 96, 8), (QUICK, 0x45E, 300, 96 + 2 * 77, 4), (LEVER, 0x448, 600, 56 + 2 * 77, 3),
                                 (SETUP, 0x407, 500, 96, 7)):
        for k in range(-2, n + 2):
            y = row0 + 77 * k + 38
            if not 100 < y < 680:
                continue
            c.tick(50)
            c.menu(tbl, scr, 5, row=n - 1)
            r = c.tap(x, y)
            assert (r, c.row()) == ((1, k) if k == n - 1 or tbl == LEVER and 0 <= k < n else (0, k) if 0 <= k < n else (0, n - 1)), (hex(tbl), k, r, c.row())
        # Every other state of SET UP is a question or a screen of its own, also while the old screen number still stands
        plain = 2 if scr == 0x407 else 3
        for state in range(120):
            c.tick(50)
            c.menu(tbl, scr, 5)
            i, _ = c.down()
            c.menu(tbl, scr, 5, setup=state)
            for ev in TOUCH:
                r = c.send(ev, i, x, row0 + 38, 100, row0 + 38)
                assert state == plain or not r and not c.cmds and c.row() == 0, (state, hex(ev))
            j, _ = c.down()
            assert state == plain or not any(c.send(ev, j, x, row0 + 38, 100, row0 + 38) or c.cmds for ev in TOUCH)
    # The thumb stays down as one touch, the finger pinches again and again
    for scr, begun in ((0x100, 0), (0x400, PAGE)):
        c.tick(50)
        c.menu(begun, scr)
        thumb, _ = c.down()
        for _ in range(5):
            finger, _ = c.down(second=True)
            for ev in TOUCH:
                if ev != UNTOUCH:
                    assert c.send(ev, thumb, 300, 300, 300, 300) in ((0,) if begun else (ev,)), hex(ev)
                    assert c.send(ev, finger, 300, 300, 300, 300) == (0 if begun else ev)
            c.fingers(2)
        assert c.send(UNTOUCH, thumb, 300, 300) == (0 if begun else UNTOUCH)
    # One swipe is one BACK, whatever closes, and the rest of it stays away from Live View
    for page, after in (((PAGE, 0x400, 3), (0, 0x100, 3)), ((POPUP, 0x400, 3), (PAGE, 0x400, 3)),
                        ((USER, 0x45E, 5), (PAGE, 0x407, 5))):
        c.tick(50)
        c.menu(*page)
        i, _ = c.down()
        got = []
        for x in range(320, 1000, 20):
            got.append(c.send(DRAG, i, x, 300, max(300, x - 20), 300))
            if got[-1] == 9:
                c.menu(*after)
        got += [c.send(ev, i, 990, 300, 300, 300) for ev in (LONGFLICK, FLICK, UNTOUCH, TAP)]
        assert got.count(9) == 1 and got.count(0) == len(got) - got.count(9), got
    # A quick second tap after the one that closes the menu, then an ordinary one
    c.tick(50)
    c.menu(PAGE, 0x400)
    assert c.tap(830, 740) == 9
    c.menu(0, 0x100)
    for wait in (0, 5, 24):
        c.tick(wait)
        assert c.tap(600, 300) == 0
    c.tick(1)
    assert c.tap(600, 300) == TAP
    for ev in TOUCH:
        # Down in the menu, a key closes it, up in Live View. The same for the TAP that stock sends 0.3 s late
        c.tick(50)
        c.menu(PAGE, 0x400)
        i, _ = c.down()
        c.menu(0, 0x100)
        assert c.send(ev, i, 600, 300, 600, 300) == 0, hex(ev)
        # Down in Live View, then the menu opens: only the lift goes on, and nothing happens in the menu
        c.tick(50)
        i, _ = c.down()
        assert c.send(ev, i, 600, 300, 600, 300) == ev
        c.menu(PAGE, 0x400)
        assert c.send(ev, i, 600, 300, 100, 300) == (ev if ev == UNTOUCH else 0) and not c.cmds and c.row() == 0
    # Questions leave the list open behind them. No touch answers, whether it began on the list or on the question
    for behind, scr in ((SLOTS, 0x42C), (USER, 0x42E), (USER, 0x494), (PAGE, 0x43F)):
        for ev in TOUCH:
            for x, y in ((560, 110), (560, 187), (780, 272), (780, 340), (780, 740), (20, 300)):
                c.tick(50)
                c.menu(behind, 0x45E, 5)
                i, _ = c.down()
                c.menu(behind, scr, 5)
                j, _ = c.down()
                assert not c.send(ev, i, x, y, 100, y) and not c.cmds
                assert not c.send(ev, j, x, y, 100, y) and not c.cmds
                c.menu(behind, 0x45E, 5)
                assert not c.send(ev, j, x, y, 100, y) and not c.cmds
    # A second tap within 0.25 s of the one that opened a list does nothing there
    c.tick(50)
    c.menu(USER, 0x45E, 5)
    assert c.tap(560, 130) == 1
    c.menu(SLOTS, 0x45E, 5)
    c.tick(24)
    assert c.tap(300, 325) == 0
    c.tick(1)
    assert c.tap(300, 325) == 9                              # beside the list
    c.tick(50)
    c.menu(SLOTS, 0x45E, 5)
    assert c.tap(600, 325) == 0 and c.row() == 0 and not c.cmds     # FORMAT: its rows take a key
    # Stock TOUCH SCREEN SETTING off: the panel works only while a list is drawn, and Live View gets nothing
    e.w(EN, b"\0")
    c.tick(50)
    for tbl, scr, ui in SCREENS:
        c.menu(tbl, scr, ui)
        assert c.down()[1] == int(bool(tbl) and scr in LISTS), hex(scr)
    c.menu(0, 0x100)
    assert not any(c.tap(600, 300, ev) for ev in TOUCH if ev != UNTOUCH)
    e.w(EN, b"\1")
    # The eye at the finder: touches in a menu do nothing
    e.w32(0xFFFA9054, 960 << 16 | 1280)
    c.menu(PAGE, 0x400)
    assert c.tap(500, row(3)) == 0 and not c.cmds
    e.w32(0xFFFA9054, 0)


def stock_gestures(c, on):
    """What stock's gesture code sends, tick by tick, for the same fingers in Live View, in playback and in a menu."""
    e, got = c.e, {}
    c.option(on)
    e.w(EN, b"\1")
    for name, scr, tbl, ui in (("live view", 0x100, 0, 3), ("playback", 0x200, 0, 4), ("q menu", 0x456, 0, 3), ("menu", 0x400, PAGE, 3), ("values", 0x400, POPUP, 3)):
        for what, plan in (("tap", ((1, 0), (10, 1), (60, 0))), ("two taps", ((1, 0), (10, 1), (12, 0), (10, 1), (60, 0))),
                           ("slow tap", ((1, 0), (50, 1), (60, 0))), ("held", ((1, 0), (120, 1), (60, 0)))):
            c.tick(100)
            c.menu(tbl, scr, ui)
            e.call(0x0124FC70)
            c.panel(0, 600, 300)
            t, out = 0, []
            for n, down in plan:
                for _ in range(n):
                    t += 1
                    out += [(t, ev) for ev in c.panel(down, 600, 300)]
            got[name, what] = out
    c.option(1)
    return got


def back_to_live_view(c):
    """A finger goes down in a menu and lifts in Live View: stock's full wait, also for the first tap after it."""
    e = c.e
    c.option(1)
    for page in ((PAGE, 0x400), (POPUP, 0x400), (USER, 0x45E, 5)):
        e.call(0x0124FC70)
        c.tick(100)
        c.menu(*page)
        c.panel(0, 600, 300)
        for _ in range(5):
            assert not c.panel(1, 600, 300)
        c.menu(0, 0x100)                                     # a key, or a half press, closes the menu
        for _ in range(5):
            assert not c.panel(1, 600, 300)
        for again in range(2):
            t = 0
            while not (got := c.panel(0, 600, 300)):
                t += 1
                assert e.r32(0x018A4120) == 300 and t < 60, (t, e.r32(0x018A4120))
            assert got == [TAP] and t == 30, (got, t)
            c.tick(100)
            for _ in range(0 if again else 10):
                assert not c.panel(1, 600, 300)


def busy(c):
    """Stock is still at work: one more event of its own, and nothing of ours with it."""
    c.e.w32(0x03362048, 0x8046, 7, *[0] * 12)
    c.e.w32(WAIT, 0xE3A00000, 0xE12FFF1E)
    c.e.flush()
    c.cmds.clear()
    c.e.reg("r0", REQ)
    c.e.reg("sp", arm_guest.STACK)
    c.e.start(RECV, RECV + 4)
    assert c.e.r32(EVP) == 0x8046 and not c.cmds
    c.e.w32(WAIT, *c.quiet)
    c.e.flush()


def stock_first(c):
    """While OK waits, every event of stock's comes first and unchanged. OK follows only after a drawing or a touch, never after any other."""
    c.option(1)
    n = 0
    for ev in (*PASSES, *NEW_VALUE, *ENDS):
        c.tick(50)
        c.menu(POPUP, 0x400)
        i, _ = c.down(x=700, y=P2)
        c.fingers(0)
        follow, c.follow = c.follow, lambda *_: []
        c.send(TAP, i, 700, P2)
        c.follow = follow
        assert c.row() == 2, c.row()
        count = c.e.r32(0x019F975C)
        c.e.w32(0x03362048, ev, 0x5001, *range(100, 112))
        c.e.w32(WAIT, 0xE3A00000, 0xE12FFF1E)                # an event is there
        c.e.flush()
        for _ in range(3 if ev in (*PASSES, *NEW_VALUE) else 1):
            c.e.w32(EVP, *[0xDEAD] * 16)
            c.e.reg("r0", REQ)
            c.e.reg("sp", arm_guest.STACK)
            c.e.start(RECV, RECV + 4)
            assert c.e.reg("r0") == 0 and c.e.r32(EVP, 2) == (ev, 0x5001) and c.e.r32(EVP + 12, 12) == tuple(range(100, 112)), hex(ev)
            n += 1
        assert c.e.r32(0x019F975C) - count == (3 if ev == 0x8044 else 0)
        c.e.w32(WAIT, *c.quiet)
        c.e.flush()
        assert c.follow() == ([1] if ev in (*PASSES, *NEW_VALUE) else []) and c.follow() == [], hex(ev)
    c.tick(50)                                               # every other number there is, 64 ends the list by itself
    for ev in (*EVERY, *range(0x400, 0x500), *range(0x800, 0x900), *range(0xC00, 0xD00), *range(0x3000, 0x3010), *range(0x8060, 0x8100)):
        if ev in (*PASSES, *NEW_VALUE):
            continue
        c.tick(50)
        c.menu(POPUP, 0x400)
        i, _ = c.down(x=700, y=P2)
        c.fingers(0)
        follow, c.follow = c.follow, lambda *_: []
        c.send(TAP, i, 700, P2)
        c.follow = follow
        c.e.w32(0x03362048, ev, 0, *[0] * 12)
        c.e.w32(WAIT, 0xE3A00000, 0xE12FFF1E)
        c.e.flush()
        c.e.reg("r0", REQ)
        c.e.reg("sp", arm_guest.STACK)
        c.e.start(RECV, RECV + 4)
        assert c.e.r32(EVP) == ev, hex(ev)
        c.e.w32(WAIT, *c.quiet)
        c.e.flush()
        assert c.follow() == [], hex(ev)
        n += 1
    return n


def stock_is_busy(c):
    """Stock ignores keys for a moment after a new film. The arrow comes again until the cursor has moved, OK until the
    list has closed. Another row, another list or a second gone by, and nothing comes."""
    n = 0
    c.option(1)
    for down_lost in range(4):
        for ok_lost in range(4):
            c.tick(50)
            c.menu(FILM, 0x400)
            i, _ = c.down(x=790, y=464)
            c.fingers(0)
            c.values = False                                 # nobody handles the keys: they are lost
            assert c.send(TAP, i, 790, 464) == 62
            keys, start = [62], c.e.r32(TICK)
            while len(keys) < 1 + down_lost:
                assert c.read() == 62 and c.read() == 62 | 0x800
                keys.append(62)
            c.e.call(0x01F35148, 4, c.e.r32(FILM) & 0xFFFF, 1, 0)      # this one was taken
            for _ in range(1 + ok_lost):
                assert c.row() == 1 and c.read() == 1 and c.read() == 0x801
            assert c.e.r32(TICK) - start <= 8 * (down_lost + ok_lost + 2)
            c.menu(PAGE, 0x400, row=3)                       # and this OK closed the list
            assert c.read() == 0x2004 and c.read() == 0x2004 and c.row() == 3
            n += 1
    c.menu(FILM, 0x400)                                      # nobody ever answers: it ends after a second
    c.tick(50)
    i, _ = c.down(x=790, y=464)
    c.fingers(0)
    c.values = False
    c.send(TAP, i, 790, 464)
    start, k = c.e.r32(TICK), 0
    while c.read() != 0x2004:
        k += 1
    assert 18 <= c.e.r32(TICK) - start < 40 and k == 8, (c.e.r32(TICK) - start, k)      # four times, with the letting go
    # Movie mode: stock's events never stop. OK comes after 30 ms all the same
    c.tick(50)
    c.menu(POPUP, 0x400)
    i, _ = c.down(x=700, y=P2)
    c.fingers(0)
    follow, c.follow = c.follow, lambda *_: []
    c.send(TAP, i, 700, P2)
    c.follow = follow
    c.e.w32(0x03362048, 0x8046, 7, *[0] * 12)
    c.e.w32(WAIT, *c.quiet[:3], 0xE2800001, 0xE5830000, 0xE3A00000, 0xE12FFF1E)       # 10 ms later there is an event
    c.e.flush()
    got = []
    for _ in range(6):
        c.e.reg("r0", REQ)
        c.e.reg("sp", arm_guest.STACK)
        c.e.start(RECV, RECV + 4)
        got.append(c.e.r32(EVP))
    assert got[:5] == [0x8046] * 3 + [1, 0x801], [hex(x) for x in got]
    c.e.w32(WAIT, *c.quiet)
    c.e.flush()
    # DISPLAY CUSTOM SETTING: one tap ticks a box, once, and the list stays
    for k in range(8):
        c.tick(50)
        c.menu(0x01536D88, 0x146, ui=5, setup=46)
        assert c.tap(500, 96 + 77 * k + 38) == 1 and c.row() == k and c.follow() == [], k
    return n


def cards(c):
    """A tap waits for its OK on a film. Stock's own code (0x023469B0) stores a card's new status and says 0x8045: the tap is
    over. The same 0x8045 for the number of photos left, status unchanged: OK follows."""
    rec, posted, n = REQ + 0x800, [], 0
    c.option(1)
    c.e.w32(0x02A44A04, rec)
    c.e.stub(0x0234698C)                                     # its way to the mailbox
    c.e.hook(lambda *_: posted.append(c.e.reg("r0")), 0x0234698C, 0x0234698C)

    def status(slot, code):
        posted.clear()
        c.e.call(0x023469B0, 0x41 + slot, code)
        assert posted == [0x8045], (slot, code, posted)

    def photos(slot):
        c.e.w32(rec + 0x50 * slot, c.e.r32(rec + 0x50 * slot) + 1)

    cases = [(status, slot, code, False) for slot in (0, 1) for code in (0, 1, 3)]                 # gone, not ready, failed
    cases += [(lambda k, a: c.e.w(rec + a, b"\x07"), 0, a, False) for a in (0x40, 0x43, 0x90, 0x93)]  # each byte alone
    cases += [(lambda k, _: photos(k), slot, 0, True) for slot in (0, 1)] + [(lambda *_: None, 0, 0, True)]
    for change, a, b, goes_on in cases:
        for late in (0, 1):                                  # before stock took the arrow, or after
            c.e.w(rec, bytes(0xA0))
            for slot in (0, 1):
                c.e.w(rec + 0x50 * slot + 0x40, b"\x04\0\0\x01")                                # a good card
            c.tick(50)
            c.menu(FILM, 0x400)
            i, _ = c.down(x=790, y=464)
            c.fingers(0)
            c.values = False
            assert c.send(TAP, i, 790, 464) == 62
            if late:
                c.e.call(0x01F35148, 4, c.e.r32(FILM) & 0xFFFF, 1, 0)
            change(a, b)
            c.e.w32(0x03362048, 0x8045, 0, *[0] * 12)
            c.e.w32(WAIT, 0xE3A00000, 0xE12FFF1E)
            c.e.flush()
            c.e.reg("r0", REQ)
            c.e.reg("sp", arm_guest.STACK)
            c.e.start(RECV, RECV + 4)
            assert c.e.r32(EVP) == 0x8045                    # stock gets it in any case
            c.e.w32(WAIT, *c.quiet)
            c.e.flush()
            if not late:
                c.e.call(0x01F35148, 4, c.e.r32(FILM) & 0xFFFF, 1, 0)
            assert c.row() == 1
            got = [c.read() for _ in range(6)]
            assert got[:2] == [1, 0x801] if goes_on else got == [0x2004] * 6, (a, b, late, [hex(x) for x in got])
            n += 1
    c.e.w32(0x02A44A04, 0)
    return n


def columns(c):
    """RAW RECORDING, MOVIE MODE, GRAIN EFFECT and CLARITY: only stock's keys. Edges of the screen: nothing, in every list."""
    c.option(1)
    n = 0

    def menu(*a, **kw):
        c.menu(*a, **kw)
        c.values = False                                     # the keys themselves are looked at here

    for lst, scr, mid, col, other in ((0x015533D8, 0x46A, 320, 300, 850), (0x01535E00, 0x496, 384, 270, 0)):
        for x, y, want in ((500, 738, 1), (850, 738, 9), (40, 400, 9), (col, mid, 0), (col, 640, 0)) if other else ((330, 738, 1), (640, 738, 9), (40, 400, 9), (col, mid, 0)):
            c.tick(50)
            menu(lst, scr)
            assert c.tap(x, y) == want and not c.cmds and c.follow() == [], (hex(lst), x, y)
            n += 1
        for y, want in ((mid - 77, 58), (mid + 77, 62)):
            c.tick(50)
            menu(lst, scr, row=1)
            assert c.tap(col, y) == want and c.follow() == [], (hex(lst), y)
            n += 1
        if other:                                            # the column beside: one key to it. Two values away: two keys, never an OK
            c.tick(50)
            menu(lst, scr)
            assert c.tap(other, mid) == 60 and c.follow() == []
            c.tick(50)
            menu(lst, scr)
            assert c.tap(col, mid + 154) == 62 and c.follow() == [62]
            n += 2
    # The tabs with stock's real states: SET UP is hidden (3) in the list of tabs and still has its symbol, MY MENU is empty
    real = [0, 0, 0, 0, 3, 2, 3]
    print("   lines in MY MENU of this memory image:", c.e.call(0x01F3596C, 0x3A9))
    for level, lines in ((0, 0), (1, 0), (0, 3), (1, 3)):
        c.e.w32(0x01F3596C, 0xE3A00000 | lines, 0xE12FFF1E)
        c.e.flush()
        for tab, want in ((4, 62), (5, 62 if lines else 0), (0, 0)):
            c.tick(50)
            menu(*((0x01555040, 0x400) if level == 0 else (PAGE, 0x400)), **(dict(state=real) if level == 0 else {}))
            assert c.tap(60, 96 + 86 * tab + 43) == want, (level, tab)
            assert [x for x, _ in c.cmds] == ([23] * level + [4] if want else []), (level, tab, lines, c.cmds)
            if tab == 5 and want:
                busy(c)                                      # nothing more before stock has moved the cursor
            if tab == 5 and want:                            # SET UP stands now: one more key to MY MENU
                c.menu(0x01555040, 0x407, ui=5, row=4, state=[3, 3, 3, 3, 0, 3, 3])
                assert c.follow() == [62] and c.follow() == []
                c.menu(0x01555040, 0x400, row=5, state=[0, 0, 0, 0, 3, 0, 3])
                assert c.follow() == [] and c.row() == 5
            n += 1
        for tab, key, beside in ((0, 58, 3), (3, 58, 3), (5, 62 if lines else 0, 5)):       # and out of SET UP again
            for inside in (0, 1):
                c.tick(50)
                menu(*((SETUP, 0x407, 5) if inside else (0x01555040, 0x407, 5)), **({} if inside else dict(row=4, state=[3, 3, 3, 3, 0, 3, 3])))
                assert c.tap(60, 96 + 86 * tab + 43) == key, (tab, lines, inside)
                if key:
                    if abs(tab - 4) > 1:
                        busy(c)
                    c.menu(0x01555040, 0x400, row=beside, state=real[:5] + [0 if lines else 2, 3])
                    assert c.follow() == [] and c.row() == tab, (tab, c.row())
                n += 1
    # GRAIN EFFECT draws nothing beyond its first and last value, so a touch there is on nothing
    for row, y, want in ((0, 426 - 77, 0), (0, 426 + 77, 62), (2, 426 + 77, 0), (2, 426 - 77, 58)):
        c.tick(50)
        menu(0x0153AC60, 0x497, row=row)
        assert c.tap(300, y) == want and c.follow() == [], (row, y)
        n += 1
    # Values on a page of their own: SHUTTER TYPE and AF-C CUSTOM SETTINGS, whose six numbers stand in the middle at the right
    for lst, scr, x, first in ((0x01554840, 0x469, 500, 0), (0x01532898, 0x463, 960, 1)):
        for k in range(5):
            c.tick(50)
            c.menu(lst, scr, row=0 if k else 1)
            c.values = True                                  # the harness lets stock handle the key
            assert c.tap(x, 96 + 77 * (k + first) + 38) == 1 and c.row() == k and c.follow() == [], (hex(lst), k)
        for px, py, want in ((40, 300, 9), (x, 730, 0), (840, 738, first), (600, 640, 0)):
            c.tick(50)
            c.menu(lst, scr)
            assert c.tap(px, py) == want and c.row() == 0, (hex(lst), px, py)
        n += 9
    # Pages of five with words below them, which do nothing: SHUTTER TYPE and F-LOG/HLG/RAW RECORDING
    for lst, scr, row, y, to in ((0x01554840, 0x469, 5, 0, 5), (0x01554840, 0x469, 0, 5, 0), (0x01554840, 0x469, 0, 7, 0),
                                 (0x01537670, 0x460, 0, 3, 3), (0x01537670, 0x460, 0, 5, 0), (0x01537670, 0x460, 6, 0, 5),
                                 (0x01537670, 0x460, 6, 4, 9), (0x01537670, 0x460, 6, 6, 6), (0x01537670, 0x460, 0, 4, 0)):
        c.tick(50)
        c.menu(lst, scr, row=row, state=[0] * 6 if scr == 0x469 else [0, 0, 0, 0, 2, 0, 0, 2, 0, 0, 2])
        c.values = True
        c.tap(500, 96 + 77 * y + 38)
        assert c.row() == to and c.follow() == [], (hex(lst), row, y, c.row())
        n += 1
    # Greyed the other way: state 1, where the arrow keys may stand. FILE FORMAT with MJPEG and RAW, and a page's row
    for lst, scr, x, r in ((0x0154EFF8, 0x460, 500, 3), (0x0154EFF8, 0x460, 500, 4), (PAGE, 0x400, 500, 4)):
        for at in (1, r):                                    # from another row, and with the cursor on it
            c.tick(50)
            c.menu(lst, scr, row=at, state=[0, 0, 0, 1, 1] + [0] * (60 if lst == PAGE else 0))
            assert c.tap(x, 96 + 77 * r + 38) == 0 and c.row() == at and c.follow() == [], (hex(lst), r, at)
            n += 1
    # What an Fn button does: pages of eight, first and later ones. A tap sets it as every value
    for row, y, to in ((0, 1, 1), (0, 7, 7), (1, 0, 0), (17, 7, 23), (23, 0, 16)):
        c.tick(50)
        c.menu(0x01573210, 0x444, ui=5, setup=52, row=row)
        c.values = True
        assert c.tap(500, 96 + 77 * y + 38) == 1 and c.row() == to and c.follow() == [], (row, y, c.row())
        n += 1
    # The Fn buttons: rows at the right below a line with no button, and the picture beside them does nothing
    for x, y, r, to in ((900, 2, 0, 2), (900, 1, 1, 1), (900, 0, 0, 1), (400, 2, 0, 1), (40, 2, 9, 1)):
        c.tick(50)
        c.menu(0x01573578, 0x443, ui=5, row=1, state=[2] + [0] * 7 + [2] + [0] * 5)
        assert c.tap(x, 96 + 77 * y + 38) == (1 if x == 900 and y == 1 else 9 if x == 40 else 0) and c.row() == to, (x, y, c.row())
        n += 1
    # WHITE BALANCE: the words in its last line are SET (LEFT) and SHIFT (OK)
    for x, want in ((240, 64), (540, 1)):
        c.tick(50)
        c.menu(0x01558AC8, 0x400)
        assert c.tap(x, 738) == want
    for tbl, scr in ((PAGE, 0x400), (POPUP, 0x400), (FILM, 0x400), (0x015533D8, 0x46A)):
        for x, y in ((3, 300), (1020, 300), (500, 2), (500, 765)):
            c.tick(50)
            c.menu(tbl, scr)
            assert c.tap(x, y) == 0 and c.row() == 0 and not c.cmds, (hex(tbl), x, y)
            n += 1
    c.tick(50)
    c.menu(PAGE, 0x400)
    i, _ = c.down(second=True)                               # a second finger
    c.fingers(0, 0)
    assert c.send(TAP, i, 500, 300) == 0 and c.row() == 0
    return n + 1


def storm(c, other, steps, seed):
    """Random fingers, keys, screens and lost events. Either slot may handle an event."""
    rnd = random.Random(seed)
    e = c.e
    e.w(EN, b"\1")
    c.option(1)
    e.w32(TICK, 1000)
    now, quiet_at = SCREENS[0], 0
    c.menu(*now)
    owner, acted, pressed, passed = {}, set(), 0, 0
    for _ in range(steps):
        k = rnd.random()
        menu = bool(now[0]) and now[1] != 0x456 or now[1] in (0x407, 0x112)
        if k < .15:                                          # a key opens, closes or changes the screen
            now = rnd.choice(SCREENS)
            c.menu(*now)
        elif k < .25:
            c.tick(rnd.choice((1, 5, 24, 25, 29, 30, 31, 200)))
        elif k < .5 or not owner:
            i, _ = c.down()
            owner[i] = 0 if not menu else now[0] if now[0] and now[1] in LISTS else 1
            if e.r32(TICK) - quiet_at < (25 if now[0] and now[1] in LISTS else 30):
                owner[i] = 1
        else:
            i, ev = rnd.choice([j for j in owner if j > c.id - 2]), rnd.choice(TOUCH)
            c.fingers(rnd.choice((0, 0, 2)))
            at, keys = rnd.choice((RECV, other)), c.keys
            r = c.send(ev, i, rnd.randrange(1024), rnd.randrange(768), rnd.randrange(1024), rnd.randrange(768), at=at)
            then = c.follow(at)
            assert not then or then == [1] and owner[i] == now[0] and c.keys == keys + 1, (then, now, hex(r))    # OK only after a key of ours
            if owner[i] == 0:
                assert r == (ev if not menu or ev == UNTOUCH else 0) and not c.cmds, (now, hex(ev), hex(r))
                passed += r == ev
            else:
                assert r in (0, 1, 9, 58, 62), hex(r)        # never a touch for stock
                if owner[i] != now[0] or now[1] not in LISTS or i in acted:
                    assert r == 0 and not c.cmds, (owner[i], now, hex(ev))
                if r or then:
                    acted.add(i)
                    quiet_at = e.r32(TICK) if r in (1, 9) or 1 in then else quiet_at      # a tab only shows another page
                    pressed += 1
            if now[0]:
                now = (e.r32(CTX), *now[1:])                 # a tap on a tab shows another page
                assert e.r8(CTX + 0x20 + c.row()) <= 1
    return pressed, passed


def never(c):
    """FORMAT, RESET and what hangs below them, put on every screen touch knows, in every state: at most BACK, never a move."""
    n, below = 0, 0x03300000
    c.option(1)
    for lst in (0x01572020, 0x0157C388):
        for tbl in (lst, below):
            for scr in sorted({*LISTS, 0x140, 0x13F, 0x146, 0x462, 0x45C, 0x45D, 0x443, 0x444, 0x45E, 0x460, 0x463, 0x469, 0x46A, 0x491, 0x496, 0x497}):
                for kind in (None, 0, 2, 3, 4, 5, 8, 10):
                    for ui, state in ((5, 2), (5, 3), (5, 4), (5, 5), (5, 8), (3, 3), (4, 3)):
                        c.tick(50)
                        if tbl == below:                     # a made-up list under it
                            c.menu(lst, scr, ui, setup=state)
                            c.e.w(below, c.e.r(lst, 32))
                            c.e.w32(below + 4, 0x7FFF)
                            c.e.w32(below + 0x10, lst)
                            c.e.w32(CTX, below)
                        else:
                            c.menu(lst, scr, ui, setup=state)
                        if kind is not None:
                            c.e.w(tbl + 2, bytes([kind]))
                        c.values = False
                        for x, y in ((700, 364), (500, 134), (500, 211), (560, 738), (850, 738)):
                            c.tick(50)
                            for ev in (TAP, TWICE):
                                i, _ = c.down(x=x, y=y)
                                c.fingers(0)
                                k = c.send(ev, i, x, y)
                                if k in (TAP, TWICE):        # not ours: a screen of stock's own
                                    continue
                                assert k in (0, 9) and c.follow() == [] and not c.cmds and c.row() == 0, (hex(tbl), hex(scr), kind, ui, state, x, y, k, c.cmds)
                                n += 1
                        c.e.w(lst, arm_guest.IMG[lst:lst + 32])
    return n


def opening(c):
    """A tap while SET UP is still opening waits for it, five seconds at most. A key, a drag or another screen ends it."""
    wait, n, inside = [None], 0, [0x407]
    NEXT = next(v for k, v in c.sym.items() if k.startswith("g_pro_touch_next"))

    def there(*_):
        if wait[0] is not None and c.e.r32(TICK) >= wait[0]:
            c.e.w(OPEN, b"\1")
            c.e.w(SCR, struct.pack("<H", inside[0]))
            c.e.w(UI, bytes([6 if c.e.r8(UI) == 6 else 5]))
            if c.e.r8(0x01CC4317):
                c.e.w32(STATE, 2)
                c.e.w32(CTX, ROOT)
                c.e.w32(CTX + 8, 4)
            wait[0] = None

    c.e.hook(there, WAIT, WAIT)

    def start(after, scr=0x400, ui=5):
        c.tick(1200)
        c.menu(SETUP, 0x407, ui)
        c.values = False
        c.e.w(OPEN, b"\0")
        c.e.w(SCR, struct.pack("<H", scr))
        wait[0] = None if after is None else c.e.r32(TICK) + after

    y = lambda r: 96 + 77 * r + 38
    for scr, ui in ((0x400, 5), (0, 5), (0x403, 6)):
        for ev in (TAP, UNTOUCH, TWICE):
            for after in (5, 150, 360, 480):
                for r, want in ((2, []), (0, [1])):
                    start(after, scr, ui)
                    assert c.tap(500, y(r), ev) == 0 and c.row() == 0 and not c.cmds
                    assert c.follow() == want and c.row() == r, (hex(scr), hex(ev), after, r, c.row())
                    n += 1
    for tbl, scr in ((USER, 0x45E), (BUTTONS, 0x448)):       # MENU/OK leads back into a list of SET UP: a row is marked, nothing is opened
        for r in (0, 2):
            start(100)
            c.menu(tbl, scr, 5)
            c.values = False
            c.e.w(OPEN, b"\0")
            c.e.w(SCR, bytes(2))
            inside[0] = scr
            assert c.tap(500, y(r)) == 0 and c.follow() == [] and c.row() == r, (hex(tbl), r, c.row())
            n += 1
    start(100)
    c.menu(USER, 0x45E, 5)
    c.values = False
    c.e.w(OPEN, b"\0")
    c.e.w(SCR, bytes(2))
    inside[0] = 0x45E
    assert c.tap(850, 738) == 0 and c.follow() == [], "BACK of a list that was not seen"
    inside[0] = 0x407
    start(100)
    c.tap(500, y(2)), c.tap(500, y(3))                       # two taps: the last one counts
    assert c.follow() == [] and c.row() == 3
    start(None)
    c.tap(500, y(2))                                         # SET UP never came
    assert c.follow() == []
    c.menu(SETUP, 0x407, 5)
    assert c.follow() == [] and c.row() == 0, "a tap that is five seconds old does nothing"
    for ev in (PRESS, LONG, DRAG, FLICK, LONGFLICK):
        start(100)
        c.tap(500, y(2), ev)
        assert c.follow() == [] and c.row() == 0, hex(ev)
        n += 1
    c.tick(1200)                                             # EDIT/CHECK to a tab above SET UP: closed at first, and the mode still says photo menu
    c.e.w(0x01CC4317, b"\1")
    c.menu(0x014FC740, 0x400)
    c.values = False
    assert c.tap(60, 96 + 86 * 2 + 43) == 58
    c.e.w32(CTX, ROOT)
    c.e.w32(CTX + 8, 6)
    c.e.w(OPEN, b"\0")
    wait[0] = c.e.r32(TICK) + 150
    c.cmds.clear()
    assert c.read() == 58, "the way goes on past SET UP"
    c.e.w(0x01CC4317, b"\0")
    c.tick(1200)
    start(100, 0x455)                                        # another screen is there: not ours
    c.tap(500, y(2))
    c.menu(SETUP, 0x407, 5)
    assert c.follow() == [] and c.row() == 0
    start(None)                                              # a key after the tap: the key comes, the tap is forgotten
    c.tap(500, y(2))
    c.e.w32(0x03362048, 62, 0, *[0] * 12)
    c.e.w32(WAIT, 0xE3A00000, 0xE12FFF1E)
    c.e.flush()
    c.e.reg("r0", REQ)
    c.e.reg("sp", arm_guest.STACK)
    c.e.start(RECV, RECV + 4)
    assert c.e.r32(EVP) == 62
    c.e.w32(WAIT, *c.quiet)
    c.e.flush()
    c.menu(SETUP, 0x407, 5)
    assert c.follow() == [] and c.row() == 0
    for route in (0, 1):                                     # neither a waiting tap nor the way to a tab outlives such an event
        for ev in (*ENDS, *NEW_VALUE, 0x8029, 0x8044, 0x8046, 0x8053):
            if ev == 0xA005 and route:
                continue
            start(None)
            if route:
                c.menu(SETUP, 0x407, 5)
                c.values = False
                follow, c.follow = c.follow, lambda *_: []
                assert c.tap(60, 96 + 86 + 43) == 58
                c.follow = follow
                c.e.w32(CTX, ROOT)
                c.e.w32(CTX + 8, 4)
                c.e.w(OPEN, b"\0")
                c.cmds.clear()
            else:
                c.tap(500, y(2))
            c.e.w32(0x03362048, ev, 0, *[0] * 12)
            c.e.w32(WAIT, 0xE3A00000, 0xE12FFF1E)
            c.e.flush()
            for _ in range(2):
                c.e.reg("r0", REQ)
                c.e.reg("sp", arm_guest.STACK)
                c.e.start(RECV, RECV + 4)
                if c.e.r32(EVP) == ev:
                    break
            assert c.e.r32(EVP) == ev, hex(ev)
            alive = c.e.r32(NEXT)
            assert bool(alive) == (ev in PASSES), (route, hex(ev), hex(alive))
            c.e.w32(WAIT, *c.quiet)
            c.e.flush()
            if not route:
                c.menu(SETUP, 0x407, 5)
                assert c.follow() == [] and c.row() == (2 if ev in PASSES else 0), hex(ev)
            n += 1
    return n + 5


def settings_of_settings(c):
    """MY MENU SETTING, EDIT/SAVE CUSTOM SETTING and EDIT QUICK MENU. Their keys are looked at one by one."""
    n, y = 0, lambda r: 96 + 77 * r + 38

    def menu(*a, **kw):
        c.tick(50)
        c.menu(*a, **kw)
        c.values = False

    column, first, chosen, remove = 0x0157AC08, 0x0157A6F8, 0x017DE8CC, 0x017DE2F4
    lines = [0, 0, 0] + [3] * 13
    for level, k, cmds, key in ((0, 1, [], 62), (0, 4, [(4, 3)], 62), (1, 3, [(23, 0x1D), (4, 2)], 62), (1, 0, [], 0), (1, 5, [], 0)):
        menu(first if level else column, 0x462, ui=5, setup=4)
        assert c.tap(60, 96 + 86 * k + 43) == key and [tuple(x) for x in c.cmds] == cmds and c.follow() == [], (level, k, c.cmds)
        n += 1
    for x, yy, want, row in ((500, y(3), 0, 3), (500, y(0), 1, 0), (560, 738, 1, 0), (830, 738, 9, 0)):
        menu(first, 0x462, ui=5, setup=4)
        assert c.tap(x, yy) == want and c.row() == row and c.follow() == [], (x, yy)
        n += 1
    for state in (5, 7):                                     # each key carries the line one place: only keys, never a command, never an OK after them
        for at, to, want in ((0, 2, [62, 62]), (2, 0, [58, 58]), (1, 2, [62]), (1, 1, [1]), (0, 3, [])):
            menu(chosen, 0x462, ui=5, setup=state, row=at, state=lines)
            k = c.tap(500, y(to))
            assert ([k] if k else []) + c.follow() == want and not c.cmds, (state, at, to)
            n += 1
        menu(chosen, 0x462, ui=5, setup=state, state=lines)
        assert c.tap(830, 738) == 1
        menu(chosen, 0x462, ui=5, setup=state, state=lines)
        assert c.tap(40, 300) == 9
        n += 2
    for tbl, state in ((chosen, 6), (remove, 8)):
        for yy, want, row in ((y(2), 0, 2), (y(0), 1, 0), (y(3), 0, 0)):
            menu(tbl, 0x462, ui=5, setup=state, state=lines)
            assert c.tap(500, yy) == want and c.row() == row and c.follow() == []
            n += 1
    ask = struct.unpack_from("<I", arm_guest.IMG, struct.unpack_from("<I", arm_guest.IMG, remove + 0x14)[0] + 4)[0]
    for x, yy, want in ((700, 326, 0), (700, 402, 0), (200, 300, 9)):       # REMOVE and CANCEL take keys only
        menu(ask, 0x462, ui=5, setup=8)
        c.e.w32(CTX + 0x10, 2, 0, 2)                         # its two lines are only there on the camera
        c.e.w(CTX + 0x20, bytes(2))
        assert c.tap(x, yy) == want and c.row() == 0 and c.follow() == []
        n += 1
    for state in (3, 9, 61):                                 # the same screen in any other state: nothing
        menu(first, 0x462, ui=5, setup=state)
        assert c.tap(500, y(0)) in (0, TAP) and not c.cmds
        n += 1
    for tbl, scr, r in ((0x015365A0, 0x140, 1), (0x01500A20, 0x13F, 0)):        # C1 to C6, and what to do with one: mark, then open
        menu(tbl, scr)
        assert c.tap(500, y(r + 1)) == 0 and c.row() == 1 and c.tap(500, y(r + 1)) == 1
        menu(tbl, scr)
        assert c.tap(40, 300) == 9
        n += 2
    menu(0x01500A20, 0x138)                                  # SAVE OK? No touch answers it
    assert not [k for k in range(0, 768, 40) if c.tap(520, k) not in (0, TAP)] and not c.cmds
    for size, tbl, cell in ((16, 0x01552C18, (0, 256, 78, 153)), (12, 0x01552840, (0, 256, 94, 192)), (8, 0x01552F68, (0, 256, 159, 224)), (4, 0x01552D50, (97, 415, 131, 254))):
        w = 2 if size == 4 else 4
        for a in range(1, size):
            for b in range(size):
                menu(tbl, 0x45C, ui=5, setup=106, row=a, state=[2] + [0] * (size - 1))
                k = c.tap(cell[0] + cell[1] * (b % w) + cell[1] // 2, cell[2] + cell[3] * (b // w) + cell[3] // 2)
                keys, at = ([k] if k else []) + c.follow(sets=(1,)), a
                for x in keys[:0 if a == b else None]:
                    at += {58: -w, 62: w, 60: 1, 64: -1}[x]
                    assert 0 < at < size, (size, a, b, keys)
                assert (at == b or b == 0) and (a != b or keys == [1]) and (b or not keys) and not c.cmds, (size, a, b, keys)
                n += 1
    c.e.w(0x01CC4317, b"\1")                                 # a custom setting is edited: its own tab stands where MY MENU is
    page = 0x014FC740
    for k, want, cmds in ((5, 0, 0), (4, 58, 1), (2, 58, 1)):
        menu(page, 0x400)
        assert c.tap(60, 96 + 86 * k + 43) == want and len(c.cmds) == cmds, (k, c.cmds)
        n += 1
    c.tick(520)                                              # the way to tab 2 is given up after five seconds, as long as SET UP may take
    menu(SETUP, 0x407, 5)
    k = c.tap(60, 96 + 86 * 5 + 43), c.cmds[:], c.follow()
    assert (k[0], k[2]) == (62, []), k
    c.e.w(0x01CC4317, b"\0")
    return n + 1


def playback(c):
    """The playback menu: its rows, its two tabs, its lists of values. Lists that do something to pictures take keys only."""
    root, page, setup, n = 0x01526010, 0x01526030, 0x017DFCA4, 0

    def menu(tbl, scr=0x403, ui=4, **kw):
        c.tick(50)
        c.menu(tbl, scr, ui=ui, **kw)

    for row, state, want, to in ((3, [], 0, 3), (0, [], 1, 0), (1, [0, 2], 0, 0), (2, [0, 1, 1], 0, 0)):      # mark, open, greyed
        menu(page, state=state + [0] * (18 - len(state)))
        assert c.tap(500, 96 + 77 * row + 38) == want and c.row() == to and c.follow() == [], (row, c.row())
        n += 1
    menu(page)
    c.values = False
    assert c.tap(850, 738) == 9 and c.follow() == []         # BACK in the last line
    for inside in (0, 1):                                    # playback to SET UP, and back again
        menu(page if inside else root, state=[] if inside else [0, 3])
        c.values = False
        assert c.tap(60, 96 + 86 + 43) == 62 and c.follow() == [], inside
        menu(setup if inside else root, 0x407, 6, setup=2, state=[] if inside else [3, 0], row=0 if inside else 1)
        c.values = False
        assert c.tap(60, 96 + 43) == 58 and c.follow() == [], inside
        menu(setup if inside else root, 0x407, 6, setup=2, state=[] if inside else [3, 0], row=0 if inside else 1)
        assert c.tap(60, 96 + 2 * 86 + 43) == 0 and c.follow() == []      # there is no third tab
        n += 3
    for lst, acts in ((0x0151F9C0, 0), (0x01525A00, 0), (0x0151F7F8, 0), (0x0151FAF8, 1), (0x01525768, 1), (0x0151FF50, 1), (0x01525918, 1), (0x0151F8F8, 1)):
        ents, k = struct.unpack_from("<I", arm_guest.IMG, lst + 0x14)[0], 0
        while struct.unpack_from("<I", arm_guest.IMG, ents + 8 * k)[0] != 0x7FFFFFFE:
            k += 1
        for r in range(k):
            for ev in (TAP, UNTOUCH, TWICE):
                menu(lst)
                c.values = True
                got = c.tap(700, 56 + 77 * (r + (8 - k) // 2) + 38, ev)
                assert (got, c.row(), c.follow()) == ((0, 0, []) if acts else (1, r, [])), (hex(lst), r, ev, got, c.row())
                n += 1
        for ev in (TAP, UNTOUCH, TWICE):
            menu(lst)
            c.values = True
            assert c.tap(200, 300, ev) == 9 and c.row() == 0, hex(lst)
            n += 1
    menu(BUTTONS, 0x448, 6)                                  # SET UP's lists hang below playback's SET UP while that is open
    c.e.w32(BUTTONS + 0x10, setup)
    assert c.tap(500, 96 + 77 * 3 + 38) == 0 and c.row() == 3
    menu(BUTTONS, 0x448, 6)
    c.e.w32(BUTTONS + 0x10, setup)
    assert c.tap(40, 300) == 9
    for scr in (0x300, 0x301, 0x4AA):                        # anything else of playback: not ours
        menu(0x01525648, scr)
        assert c.tap(500, 300) in (0, TAP) and not c.cmds and c.follow() == []
        n += 1
    return n


if __name__ == "__main__":
    for slot in "ab":
        c = Cam(sys.argv[1], slot)
        sym = gate.read_elf_syms(gate.BUILD / f"gfx100s_pro_slot_{'b' if slot == 'a' else 'a'}.elf")
        assert sym["g_pro_touch_ui_live"] == c.live
        n, longest = others(c)
        print(f"PASS slot {slot}: {n} other events unchanged, nothing written, {longest} instructions, power-off among them")
        c = Cam(sys.argv[1], slot)
        print(f"PASS slot {slot}: option off: {stock_when_off(c)} touch events go on unchanged, nothing written, stock's own enable byte")
        c = Cam(sys.argv[1], slot)
        off, on = stock_gestures(c, 0), stock_gestures(c, 1)
        for k, v in on.items():
            print("  ", *k, "option on:", [(t, hex(ev)) for t, ev in v], "" if v == off[k] else f"off: {[(t, hex(ev)) for t, ev in off[k]]}")
            assert k[0] in ("menu", "values") or v == off[k] and off[k], k
        assert on["live view", "tap"] == [(41, TAP)] or on["live view", "tap"][-1][1] == TAP
        assert on["menu", "tap"][-1] == (12, TAP) and [ev for _, ev in on["menu", "two taps"]] == [TAP, TAP], on
        back_to_live_view(c)
        print(f"PASS slot {slot}: down in a menu and up in Live View: stock's full 300 ms, and again for the first tap there")
        print(f"PASS slot {slot}: stock's gesture code, taps are sent as the finger lifts in a menu, and as always everywhere else")
        c = Cam(sys.argv[1], slot)
        rules(c)
        print(f"PASS slot {slot}: every rule. {c.counts[0]} lists seen, {c.counts[1]} values set by a tap, {c.counts[2]} taps beside a list")
        c = Cam(sys.argv[1], slot)
        c.e.w32(sym["gfx_pro_native_menus_get_val"], 0xE59FC004, 0xE7DC0000, 0xE12FFF1E, c.c.tab)
        print(f"PASS slot {slot}: {stock_first(c)} events of stock's came before an OK that waited")
        print(f"PASS slot {slot}: {stock_is_busy(c)} ways in which stock lost our keys, all sent again")
        print(f"PASS slot {slot}: {cards(c)} times 0x8045 while a film waited for OK: a card's status changed, or only the photos left")
        print(f"PASS slot {slot}: {columns(c)} touches on columns, sliders, screen edges and with a second finger")
        print(f"PASS slot {slot}: {never(c)} taps on FORMAT and RESET on every screen")
        print(f"PASS slot {slot}: {opening(c)} touches while SET UP was opening")
        print(f"PASS slot {slot}: {settings_of_settings(c)} touches in MY MENU SETTING, the custom settings and EDIT QUICK MENU")
        print(f"PASS slot {slot}: {playback(c)} touches in the playback menu")
        pressed, passed = storm(c, sym["gfx_pro_tramp_touch_ui_recv"], 60000, 7)
        assert pressed > 200 and passed > 200, (pressed, passed)
        print(f"PASS slot {slot}: random events, {pressed} keys pressed by touch, {passed} events left to Live View")
