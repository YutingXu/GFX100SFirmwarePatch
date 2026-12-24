"""LCD REFRESH, DISPLAY PROFILE and the menu touch gate against stock 2.13, on both ARM slots.

  python3 tests/replay_display.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock's rate chooser, request builder and timing code run with the hooks in place. The
camera parameters, which stock's service functions can write to flash, must stay as they were.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import json
import ctypes as C
import itertools
import random
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library  # noqa: E402

BUILD, SETTER, TIMING = 0x01250740, 0x012641AC, 0x0125ABD4
PICK, CLASS = 0x0228F8DC, 0x02389BE0                        # our two places: stock picks a rate, Live View reads it back
SHARED = 0x012509D8                                         # every display request passes here, also at switch-off
TAKE, READ, CHANGE, SET = 0x01250024, 0x02389BD0, 0x0250B068, 0x01253174
UI, PENDING = 0x01CBFC98, 0x01CBFC9B
STATE, REQ, CTX, REGS = 0x01A46180, 0x01A461BD, 0x01CB15DC, 0xFFFA9000
WANT = 0x032A08F5                                           # ten display parameters
STILLS = (0x84, 0x9C, 0xAA)                                 # screen codes of Live View in the stills position
PARAMS, PARAMS_SIZE = 0x04E08000, 0x72000
TOTAL = {2: (1200, 900), 11: (1125, 800), 1: (1155, 780)}   # pixels and lines at 54 MHz, by stock's index
LINE, LINE_SET, LINE_MAX = 0x0235CA4C, 0x0235CAC8, 704        # stock sets the display line, our place in it, our limit
LINE_REG = REGS + 0x28
SCREENS, CTX_HDMI = 0x018131A0, 0x01CB0A94                 # stock's three displays and their driver states, filled in when it starts
INDEX = {1: 11, 2: 1}                                       # option 60.00, option 59.94


def option(g, mode, ui=3, pending=0):
    g.u32(g.menu, 0x47465839)
    g.u8(g.menu + 20 + 37, mode)
    g.u8(UI, ui)
    g.u8(PENDING, pending)


def display(g, index, evf=0, other=0):
    """Stock's display state as it runs at that index."""
    state = bytearray(0xB0)
    state[0], state[9], state[0xB], state[0xD], state[0xF], state[0x10] = 1, other, 2, index, 1, 1
    state[0x13], state[0x18] = evf, 1
    g.put(STATE, state)


def panel(g, line=1):
    """The driver's state for the screen, with a line in place."""
    for i, ctx in enumerate((CTX, CTX, CTX_HDMI)):          # screen, viewfinder, HDMI
        assert g.r8(0x016D06E9 + 2 * i) == (ctx == CTX)     # stock's own list of controllers
        g.u32(SCREENS + 0x0C + 0x10 * i, ctx)
    g.u8(CTX, 1)
    g.u8(CTX + 0x40, 1)
    g.u32(CTX + 0x730, line)
    g.u32(LINE_REG, line)


def running(g, want):
    """Stock takes the parameters into its state, builds the request and works out the timing."""
    g.put(WANT, want)
    g.call(TAKE, STATE, WANT)
    g.put(REQ, bytes([0xEE]) * 0x2C)
    g.call(BUILD, STATE, 1, REQ)
    req = g.get(REQ, 0x2C)
    at_line = g.w32(LINE_REG)
    g.put(CTX, bytes(0xB48))
    panel(g, at_line)
    g.put(CTX + 0x54, req[0x10:0x1D])
    g.call(TIMING, CTX, REQ + 0x10)
    return req, tuple(struct.unpack("<H", g.get(CTX + at, 2))[0] & 0xFFF for at in (0x718, 0x724))


def refresh(g, stock):
    params, rows = g.get(PARAMS, PARAMS_SIZE), g.get(0x016D09CC, 80)
    assert g.w32(SHARED) == stock.w32(SHARED) == 0xE5D5300B     # no code of ours where switch-off passes
    panel(g)
    codes = {0, 1, 2, 3, 9, 0x82, 0x83, 0x84, 0x85, 0x86, 0x9B, 0x9C, 0x9D, 0x9E, 0xA9, 0xAA, 0xAB, 0xFF, 0x184, 0x8029}
    for code in sorted(codes):
        for index in range(20):
            for flag in (0, 1):
                for other in (0, 1, 3):
                    for x in (g, stock):
                        display(x, index, 0, other)
                    old = stock.call(PICK, code, 11, flag)
                    for mode in range(4):
                        option(g, mode)
                        ours = mode in INDEX and code in STILLS and not other and old in (1, 2, 11)
                        assert g.call(PICK, code, 11, flag) == (INDEX[mode] if ours else old), (hex(code), index, flag, other, mode)
    plain, keep = bytes([0, 2, 1, 0, 0, 2, 0, 0, 0, 0]), bytes([0, 2, 1, 0, 0, 5, 0, 0, 0, 0])
    for mode in (0, 1, 2):
        # Asleep or switching off, now or next: a running rate of ours stays, and none is started. Flag 1 is where
        # stock asks for 50 Hz.
        for index in (1, 2, 3, 4, 10, 11):
            for flag in (0, 1):
                for ui in range(16):
                    for pending in range(16):
                        for x in (g, stock):
                            display(x, index)
                            option(x, mode, ui, pending)
                        old, want = stock.call(PICK, 0xAA, 11, flag), INDEX.get(mode)
                        if ui in (13, 14, 15) or pending in (13, 14, 15):
                            expect = index if want and old in (1, 2, 11) and index in (11, want) else old
                        else:
                            expect = want if want and old in (1, 2, 11) else old
                        assert g.call(PICK, 0xAA, 11, flag) == expect, (mode, index, flag, ui, pending)
        option(g, mode)
        display(g, 1)
        first, total = running(g, plain[:5] + bytes([g.call(PICK, 0xAA, 11, 1)]) + plain[6:])
        assert total == TOTAL[INDEX.get(mode, 2)], (mode, total)
        # Every later request that keeps the rate (index 5), in any mode, also at switch-off: the running rate.
        before = g.get(CTX, 0xB48)
        for ui in range(16):
            option(g, mode, ui, 14)
            again, _ = running(g, keep)
            assert again == first, (mode, ui)
            g.call(SETTER, CTX, REQ + 0x10)
            assert g.get(CTX, 0xB48) == before              # stock's setter finds nothing to change
    assert g.get(PARAMS, PARAMS_SIZE) == params
    # A table that is not the 2.13 one: stock's choice.
    option(g, 1)
    display(g, 1)
    g.put(0x016D09CC + 44, bytes(4))
    assert g.call(PICK, 0xAA, 11, 1) == 2
    g.put(0x016D09CC, rows)
    # Before the menu state exists the option counts as STOCK.
    g.u32(g.menu, 0)
    assert g.call(g.sym["gfx_pro_native_menus_peek_lcd_refresh"]) == 0 and g.call(PICK, 0xAA, 11, 1) == 2


def total(g):
    return struct.unpack("<H", g.get(CTX + 0x724, 2))[0] & 0xFFF


def ask(g, line, on=1):
    """Stock's Live View sets a line, or takes it away again. What stands in the display then. Taking it away puts
    the line from the camera parameters there, without passing our cap: 0 in the CFGDATA this test was made with.
    Another body could hold another value. The gate still refuses a shorter picture above LINE_MAX."""
    g.call(LINE, on, line, 11, 0)
    assert g.w32(LINE_REG) == g.w32(CTX + 0x730)
    return g.w32(LINE_REG) & 0xFFF


def begin(g, index=2):
    """A camera that has just started: nothing chosen, the screen running at that index."""
    g.u8(g.sym["g_pro_lcd_armed"], 0)
    option(g, 0)
    display(g, 1 if index != 1 else 2)
    g.u32(LINE_REG, 1)
    running(g, bytes([0, 2, 1, 0, 0, index, 0, 0, 0, 0]))
    assert total(g) == TOTAL[index][1]


def lines(g, stock):
    """The line hook alone: nothing changes before the option was on, and only a set line is ever lowered."""
    regs = [g.w32(at) for at in (PICK, CLASS)]
    for index in (2, 11, 1):
        for on in (1, 0):
            for line in [*range(0, 1300, 7), 703, 704, 705, 779, 780, 781, 799, 800, 801, 809, 810, 899, 900, 4095]:
                begin(g, index)
                begin_stock(stock, index)
                want = ask(stock, line, on)
                assert ask(g, line, on) == want and g.get(CTX, 0xB48) == stock.get(CTX, 0xB48), (index, on, line)
                assert g.w32(LINE_REG) == stock.w32(LINE_REG) and g.get(g.sym["g_pro_lcd_armed"], 1) == b"\0"
                option(g, 1)
                got = ask(g, line, on)
                assert got == (min(line, LINE_MAX) if on else want) and got < TOTAL[index][1], (index, on, line, got)
                assert g.get(g.sym["g_pro_lcd_armed"], 1) == bytes([on])
                option(g, 0)
                assert ask(g, line, on) == got              # until the camera is started again, also back at STOCK
    # HDMI, the other display controller: the line stays stock's.
    begin(g)
    option(g, 1)
    for line in (1, 704, 705, 1100, 4095):
        assert g.call(g.sym["gfx_pro_lcd_line"], line, SCREENS + 0x20) == line
        assert g.call(g.sym["gfx_pro_lcd_line"], line, SCREENS) == min(line, LINE_MAX)
    assert regs == [g.w32(at) for at in (PICK, CLASS)]
    # A high line still stands in the display: no shorter picture, whatever else is right.
    for mode, index in INDEX.items():
        for ctx_line, reg_line in ((705, 1), (1, 705), (810, 810), (704, 704), (1, 1)):
            begin(g)
            option(g, mode)
            g.u32(CTX + 0x730, ctx_line)
            g.u32(LINE_REG, reg_line)
            assert g.call(PICK, 0xAA, 11, 1) == (index if max(ctx_line, reg_line) <= LINE_MAX else 2)
        begin(g)
        option(g, mode)
        g.u8(CTX + 0x40, 0)                                 # driver not running
        assert g.call(PICK, 0xAA, 11, 1) == 2
    begin(g)


def begin_stock(g, index):
    display(g, 1 if index != 1 else 2)
    g.u32(LINE_REG, 1)
    running(g, bytes([0, 2, 1, 0, 0, index, 0, 0, 0, 0]))


def orders(guest, syms):
    """Every order of up to five changes, then long random ones, with stock's code for the line, the choice of
    the rate and the timing. A rate that was picked arrives later, with other steps in between. After every step
    the line that stands in the display must exist in the picture that runs."""
    import itertools
    g = guest("a")
    other = guest("b")
    # Slot B's code next to slot A's in one camera cannot be loaded here, so a slot switch moves the whole camera
    # state to the other guest: display state, driver copy, register, option and the shared flag.
    moved = [(STATE, 0xB0), (CTX, 0xB48), (LINE_REG, 4), (UI, 4)]
    params = g.get(PARAMS, PARAMS_SIZE)
    steps = [("option", 0), ("option", 1), ("option", 2), ("line", 810), ("line", 1199), ("off", 0), ("open", 0), ("arrive", 0), ("slot", 0)]
    cam = {"at": g, "far": other, "wait": None}
    low = [4096]
    seen = [0, 0]

    def begin_all():
        cam["wait"], cam["stock"] = None, True
        for x in (g, other):
            begin(x)
        ask(cam["at"], 810)                                 # Live View is running at 50 Hz

    def do(what, value):
        x = cam["at"]
        if what == "option":
            option(x, value)
        elif what == "line":
            ask(x, value)
        elif what == "off":
            ask(x, 0, 0)
        elif what == "open":
            cam["wait"] = x.call(PICK, 0xAA, 11, 1)
        elif what == "play":
            cam["wait"] = None
            ask(x, 1)                                       # as stock does it: line 1 first, then 59.94 Hz
            running(x, bytes([0, 2, 1, 0, 0, 1, 0, 0, 0, 0]))
        elif what == "arrive" and cam["wait"] is not None:
            running(x, bytes([0, 2, 1, 0, 0, cam["wait"], 0, 0, 0, 0]))
            cam["wait"] = None
        elif what == "slot":
            y = cam["far"]
            for at, n in moved:
                y.put(at, x.get(at, n))
            for name, n in (("g_pro_menu_state", 20 + 64), ("g_pro_lcd_armed", 1)):
                y.put(y.sym[name], x.get(x.sym[name], n))
            cam["at"], cam["far"] = y, x
        x = cam["at"]
        line, lines_now = x.w32(LINE_REG) & 0xFFF, total(x)
        seen[lines_now != 900] += 1
        if what in ("line", "off"):
            cam["stock"] = what == "line" and not x.r8(x.sym["g_pro_lcd_armed"])
        # With the option never on, a line beyond 900 is stock's own affair, and only at 50 Hz.
        assert line < lines_now or (cam["stock"] and lines_now == 900), (what, value, line, lines_now)
        if lines_now != 900:
            low[0] = min(low[0], lines_now - line)
            assert line <= LINE_MAX
    for count in range(1, 6):
        for order in itertools.product(steps, repeat=count):
            if order[0][0] == "arrive":
                continue
            begin_all()
            for step in order:
                do(*step)
    rng = random.Random(60)
    for _ in range(40):
        begin_all()
        # Playback only once 60 Hz was on: before that a high line there is stock's own affair.
        do("option", rng.choice((1, 2)))
        do("line", 810)
        for _ in range(250):
            do(*rng.choice(steps + [("play", 0), ("line", rng.randrange(1, 4096)), ("line", 810), ("open", 0), ("arrive", 0)]))
    assert min(seen) > 1000 and low[0] >= 76, (seen, low)
    assert g.get(PARAMS, PARAMS_SIZE) == other.get(PARAMS, PARAMS_SIZE) == params
    print(f"steps checked: {seen[0]} at 50 Hz, {seen[1]} on a shorter picture; the line was always at least {low[0]} lines before the end")


def classes(g, stock):
    """Live View reads the rate back and compares it with the class it wants, which is 3 on this camera (6 and 2 at
    twice the frame rate, 7 over HDMI). It must never ask for the rate that runs already: stock would then not call
    back, and Live View would wait for good."""
    for other in range(4):
        for evf in range(3):
            for index in range(20):
                for x in (g, stock):
                    display(x, index, evf, other)
                    option(x, 0)
                told, as50 = stock.call(READ) & 0xFF, 0
                display(stock, 2, evf, other)
                as50 = stock.call(READ) & 0xFF
                for mode in range(4):
                    option(g, mode)
                    assert g.call(READ) & 0xFF == (as50 if mode and index == 11 and not other else told), (other, evf, index, mode)
                    assert g.get(STATE + 0xD, 1)[0] == index
    for mode in (0, 1, 2):
        for index in (1, 2, 3, 10, 11):
            for evf, wanted in ((0, 3), (0, 2), (2, 3), (2, 2)):
                for kind in (0, 1, 2, 5):
                    display(g, index, evf)
                    option(g, mode)
                    g.asked = []
                    g.call(CHANGE, kind, wanted, 1)
                    asked = g.asked
                    row = {2: (2, 2), 3: (2, 0)}[wanted]
                    assert len(asked) <= 1 and all(a[:2] == row and a[:2] != (index, evf) and a[2] == 0x025088A8 for a in asked)
                    assert mode or asked or wanted == (2 if evf == 2 else 3)
                    if mode and wanted == 3 and not evf:
                        assert bool(asked) == (index == 10), (mode, index)  # our rate stays
                    if not mode and wanted == 3 and not evf:
                        assert bool(asked) == (index in (10, 11)), index    # back at STOCK it returns to 50 Hz itself


def stand_ins(g):
    """What a change of the rate starts in stock."""
    g.on(SET, lambda rear, evf, done, _r3: g.asked.append((rear, evf, done)))
    g.on(0x023991C8, lambda kind, *_: kind)
    for at in (0x024FD8B8, 0x023629D8, 0x0250B010, 0x023894B4):
        g.on(at, lambda *_: 0)


PARTS = ((0x418, 0xA3C, 6), (0x448, 0xA6C, 18), (0x490, 0xAB4, 18))      # register, driver copy, words


def colour(guest, syms):
    """Profiles on and off across live slot switches and changes between screen and viewfinder."""
    rng = random.Random(213)

    def factory(real):
        """Three parts as stock leaves them. real: tables with stock's headers and rising knots."""
        out = [struct.pack("<6I", *(rng.randrange(4096) | rng.randrange(4096) << 16 for _ in range(6)))]
        for head in ((0x44556677, 0x11223344), (0x66665555, 0x66666666)):
            knots = sorted(rng.randrange(1024) for _ in range(32))
            out.append(struct.pack("<2I32H", *(g_heads[len(out) - 1] if real else head), *knots))
        return out

    def show(g, parts, regs=True, copy=True):
        for (reg, ctx, _), data in zip(PARTS, parts):
            if regs:
                g.put(REGS + reg, data)
            if copy:
                g.put(CTX + ctx, data)

    def regs(g): return [g.get(REGS + r, 4 * n) for r, _, n in PARTS]
    def copy(g): return [g.get(CTX + c, 4 * n) for _, c, n in PARTS]

    def fresh(slot):
        g = guest(slot)
        g.put(CTX, bytes(0xB48))
        g.u8(CTX, 1)
        g.u8(CTX + 0x40, 1)
        return g
    g_heads = [(0x44556677, 0x44), (0x66665555, 0x66)]                  # stock's segment widths
    for slot in "ab":                                                   # a profile bends the camera's own table, whatever is in it
        probe = fresh(slot)
        for bank, head in enumerate(g_heads):
            for case in range(40):
                knots = sorted(rng.randrange(1024) for _ in range(32))
                bad = case % 4
                table = list(head) if bad != 1 else [head[0] ^ 1, head[1]]
                if bad == 2: knots[9], knots[10] = max(knots[10], 1), 0  # falls
                if bad == 3: knots[31] = 1024                            # too large
                table = struct.pack("<2I32H", *table, *knots)
                for profile in range(7):
                    probe.put(0x460000, table)
                    probe.call(probe.sym["pro_color_build_lut_bank"], 0x460000, profile, bank, 0x460100)
                    got = probe.get(0x460100, len(table))
                    new = struct.unpack("<32H", got[8:])
                    if bad or profile in (0, 6): assert got == table, (slot, bank, case, profile)
                    else: assert got[:8] == table[:8] and got != table and list(new) == sorted(new) and new[31] < 1024
    for real in (False, True):
        for first, second in (("a", "b"), ("b", "a")):
            g = fresh(first)
            def use(slot, profile): return g.call(syms[slot]["pro_color_profile_apply"], profile)
            rear, finder = factory(real), factory(real)
            show(g, rear)
            assert use(first, 0) == 1 and regs(g) == rear          # OFF writes nothing
            for profile in range(1, 6):
                case = (real, first, profile)
                assert use(first, profile) == 1
                ours = regs(g)
                assert ours != rear and copy(g) == ours, case
                assert use(second, profile) == 1 and regs(g) == ours, case      # after a live switch
                assert use(second, 0) == 1 and regs(g) == copy(g) == rear, case
                assert use(first, profile) == 1 and regs(g) == ours, case
                # To the viewfinder, before stock has written its values: ours are never saved.
                assert use(second, profile) == 1 and use(second, 0) == 1 and regs(g) == rear, case
                assert use(first, profile) == 1
                show(g, finder, regs=False)                         # half done
                assert use(second, profile) == 0 and regs(g) == ours and copy(g) == finder, case
                assert use(second, 0) == 0 and regs(g) == ours and copy(g) == finder, case
                show(g, finder)
                assert use(second, profile) == 1 and regs(g) != finder, case
                assert use(first, 0) == 1 and regs(g) == copy(g) == finder, case
                # Stock's values come after the profile was turned on: OFF leaves them alone.
                assert use(first, profile) == 1
                show(g, rear)
                assert use(second, 0) == 1 and regs(g) == copy(g) == rear, case
                # Stock has loaded half of the registers from its new copy when we look.
                assert use(first, profile) == 1
                show(g, finder, regs=False)
                for (reg, _, n), data in zip(PARTS, finder):
                    g.put(REGS + reg, data[:2 * n])
                use(second, profile)
                show(g, finder, copy=False)
                assert use(second, 0) == 1 and regs(g) == copy(g) == finder, case
                show(g, rear)
                # Stock rewrites one part only.
                for part in range(3):
                    assert use(first, profile) == 1
                    reg, ctx, _ = PARTS[part]
                    g.put(REGS + reg, finder[part])
                    g.put(CTX + ctx, finder[part])
                    want = [finder[i] if i == part else rear[i] for i in range(3)]
                    assert use(second, 0) == 1 and regs(g) == copy(g) == want, (case, part)
                    show(g, rear)
            # Another slot at work: no waiting, nothing written.
            lock = g.call(syms[first]["pro_color_shared_lock"])
            assert lock == g.call(syms[second]["pro_color_shared_lock"])
            g.u8(lock, 1)
            assert use(second, 3) == 0 and regs(g) == rear
            g.u8(lock, 0)
            # Older code left a profile on without its originals. Nothing is saved or written until
            # stock has written its own values, part by part.
            g = fresh(first)
            show(g, rear)
            g.on(syms[first]["pro_color_shared_last"], lambda *_: 2)
            for step in range(3):
                assert use(first, 0) == 0 and use(first, 3) == 0
                reg, ctx, _ = PARTS[step]
                g.put(REGS + reg, finder[step])
                g.put(CTX + ctx, finder[step])
            assert use(first, 3) == 1 and regs(g) != finder
            assert use(first, 0) == 1 and regs(g) == copy(g) == finder


def commits(g):
    """Display commits: the profile stays on when stock loads its values again at the same size."""
    sync, prof = g.sym["pro_sync_display_color_profile"], g.sym["gfx_pro_native_menus_get_display_profile"]
    on = [0]
    g.on(prof, lambda *_: on[0])
    g.put(CTX, bytes(0xB48))
    g.u8(CTX, 1)
    g.u8(CTX + 0x40, 1)
    stock = [bytes((i * 7 + p * 31) & 0x3F for i in range(4 * n)) for p, (_, _, n) in enumerate(PARTS)]

    def load(data=stock):
        for (reg, ctx, _), d in zip(PARTS, data):
            g.put(CTX + ctx, d)
            g.put(REGS + reg, d)

    def show(): return [g.get(REGS + r, 4 * n) for r, _, n in PARTS]
    load()
    for size in ((1024, 768), (1280, 960)):
        for profile in range(1, 6):
            on[0] = profile
            for _ in range(4):
                g.call(sync, *size)
            ours = show()
            assert ours != stock, (size, profile)
            for wait in range(1, 33):
                g.call(sync, *size)
                assert show() == ours
            load()                                  # another rate or panel mode
            late = 0
            while show() != ours:
                g.call(sync, *size)
                late += 1
                assert late <= 16, (size, profile)
            on[0] = 0
            g.call(sync, *size)
            assert show() == stock, (size, profile)
            for _ in range(40):
                g.call(sync, *size)
            assert show() == stock


def gate(g):
    """The display block may only be read with the option on and a list open."""
    reads = []
    proto = C.CFUNCTYPE(None, C.c_void_p, C.c_int, C.c_uint64, C.c_int, C.c_int64, C.c_void_p)
    cb, h = proto(lambda *_: reads.append(1)), C.c_size_t()
    g.keep.append(cb)
    g.ok(g.lib.uc_hook_add(g.uc, C.byref(h), 1 << 10, cb, None, REGS, REGS + 0xFFF))
    table = 0x01A00000
    g.put(table, bytes(64))
    g.u32(0x01B07E7C, table)
    g.u8(0x018A404B, 0)
    for size, evf in ((1024 | 768 << 16, 0), (1280 | 960 << 16, 1)):
        g.u32(REGS + 0x54, size)
        for touch, menu, quick, screen in itertools.product((0, 1, 2), (0, 1), (0, 2), (0x400, 0x456, 0x42C)):    # a list, the Q menu, stock's FORMAT question
            g.touch = touch
            g.u8(0x01B08A24, menu)
            g.u8(table + 2, quick)
            g.u32(0x01CC6424, screen)
            del reads[:]
            got = g.call(g.sym["gfx_pro_hook_tp_gate"])
            asks = bool(touch and menu and not quick and screen == 0x400)
            assert got == (asks and not evf) and bool(reads) == asks, (evf, touch, menu, quick, screen)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("card", type=Path)
    ap.add_argument("--stock-ram", type=Path, required=True)
    ap.add_argument("--cfgdata", type=Path, required=True)
    ap.add_argument("--lib", type=Path, required=True)
    args = ap.parse_args()
    ram, cfgdata = args.stock_ram.read_bytes(), args.cfgdata.read_bytes()
    lcd = "lcd_refresh" in json.loads((args.card / "manifest.json").read_text())["features"]
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(args.lib, tmp)

        def guest(slot, hooks=True):
            g = Guest(lib, ram, cfgdata, args.card, slot, hooks)
            g.touch, g.menu = 0, g.sym["g_pro_menu_state"]
            g.on(g.sym["gfx_pro_native_menus_get_touch_menu"], lambda *_: g.touch)
            stand_ins(g)
            return g
        stock = guest("a", hooks=False)
        syms = {}
        for slot in "ab":
            g = guest(slot)
            assert all((g.w32(at) != stock.w32(at)) == lcd for at in (PICK, CLASS, LINE_SET)), "a refresh hook is missing or left over"
            syms[slot] = g.sym
            if lcd:
                refresh(g, stock)
                classes(g, stock)
                lines(g, stock)
            commits(g)
            gate(g)
            print(f"slot {slot}: no LCD REFRESH in this kit, stock's words at its hooks, profile and touch gate checked" if not lcd else
                  f"slot {slot}: 60.00 and 59.94 Hz when Live View opens, running rate kept when switching off, no needless change, parameters untouched, profile kept at the same size, touch gate")
        if lcd:
            orders(guest, syms)
            print("both slots: no missing line in any order of changes, live slot switch included, parameters untouched")
        colour(guest, syms)
        print("both slots: display profile originals right after slot and panel changes")


if __name__ == "__main__":
    main()
