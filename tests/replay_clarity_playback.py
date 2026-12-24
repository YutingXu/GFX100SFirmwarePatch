"""Playback must not open while a Clarity job runs (it can clear the memory the job uses).

  python3 tests/replay_clarity_playback.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Runs the stock scheduler with its tables, release step 141 and playback step 160 for a single shot with Clarity,
then the stock "leave shooting" handler 0x02227310 and its state machine. Other steps and the shot's own
state machine are modelled: it answers "busy", as it does while a shot is unfinished.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import ctypes
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import CODE_HOOK, CPSR, LR, PC, SP, STACK, STOP  # noqa: E402
from tests.replay_clarity import CONTROL, CTX, DONE, EVENTS, PHOTO, REVIEW_READY, Camera, Guest, library  # noqa: E402

ACTIONS, LIST, STATES = 0x0273AC50, CONTROL + 0xF8, 0x032B9828
FILES = {"RAW": {15}, "JPEG": {14}, "RAW + JPEG": {14, 15}}
REPLY = {103, 104, REVIEW_READY}
AFTER = {73, 74, 83, 84, 87, 88, 95, 96, 141, 160, 216}     # need the picture, or are what is asked


def bit(g, n, base, b): return g.w32(CONTROL + n * PHOTO + base + b // 32 * 4) >> b % 32 & 1


def shot(c, n, files, clarity=3, card=True, over=False):
    """Photo n with its job in stage 89, or over. `card`: the RAW file is already written."""
    c.photo(n, clarity)
    for f in {0, 6, 46} | FILES[files] | ({31} if clarity else {32}):
        c.flag(n, EVENTS, f)
    if clarity:
        for op in range(89, 103 if over else 90):
            c.stage(n, op, 0)
            if over: c.stage(n, op, 2)
    wait = AFTER | (set() if over or not clarity else REPLY) | (set() if card else {97, 98})
    for i in range(241):
        if i not in wait: c.flag(n, DONE, i)
    if not clarity:                                         # no job: the JPEG is on the card as well
        for i in (88, 96): c.flag(n, DONE, i)


def schedule(c, n):
    c.g.call(0x022D3FF4, n)                                 # builds the photo's list of steps
    c.g.call(0x022D4BA8, n)
    return bit(c.g, n, DONE, 141), bit(c.g, n, DONE, 160)


def camera(make):
    c = make(); g = c.g
    for a in (0x022C7E38, 0x022E4A60, 0x0229110C, 0x012E40F4): g.on(a, lambda *_: 0)
    for i in range(241):
        h = g.w32(ACTIONS + 24 * i + 20)
        if h and h not in (0x022EBA20, 0x022ECF94): g.on(h, lambda *_: 0)
    g.call(0x022912A4, 0)
    return c


def leave(c, photos, released, meanwhile=None):
    """Screen asks to leave shooting. "early" = without waiting for the recorder to close.

    `meanwhile` runs as another task would, just as the way out looks at its first photo."""
    g = c.g; started = []
    for i in range(129): g.u32(LIST + 8 * i, photos[i] if i < len(photos) else 0xFFFFFFFF)
    for a, v in ((0x02279E90, 1), (0x0228F4E4, 0), (0x02218A50, 0), (0x02270B90, 0), (0x0225EA88, 0)):
        g.on(a, lambda *_, v=v: v)
    g.on(0x0221CD50, lambda *_: started.append(g.r8(0x02D77FE0)) or 0)
    g.put(STATES + 2 * 5, (3).to_bytes(2, "little"))        # shooting stills
    g.put(STATES + 2 * 83, int(released).to_bytes(2, "little"))
    if meanwhile:
        at, waiting = 0x02312330, [1]                       # stock's bit test, first used for photo 1

        def pause(*_):
            if waiting: waiting.clear(); g.lib.uc_emu_stop(g.uc)
        cb, h = CODE_HOOK(pause), ctypes.c_size_t(); g.keep.append(cb)
        g.ok(g.lib.uc_hook_add(g.uc, ctypes.byref(h), 4, cb, None, at, at))
        try: g.run(0x02227310, STOP, (0,))
        except RuntimeError: assert g.reg(PC) == at
        assert not waiting
        regs = [(i, g.reg(i)) for i in (*range(66, 79), SP, LR, CPSR)]
        stack = g.get(STACK - 0x4000, 0x4000)
        meanwhile()
        g.put(STACK - 0x4000, stack)
        for i, v in regs: g.reg(i, v)
        g.ok(g.lib.uc_emu_start(g.uc, at, STOP, 0, 40_000_000))
        assert g.reg(PC) == STOP
    else:
        g.call(0x02227310, 0)
    return {(): "refused", (2,): "early"}[tuple(started)]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    for o in ("--stock-ram", "--cfgdata"): p.add_argument(o, type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)

        def maker(slot, ahead):
            def make():
                c = Camera(Guest(lib, ram, cfg, a.card, slot) if slot else Guest(lib, ram, cfg))
                if slot:
                    val = c.g.sym["gfx_pro_native_menus_get_val"]
                    c.g.call(val, 0)
                    c.g.run(0x0215DEBC, 0x7FF00000, (0x7DD, ahead))
                    assert c.g.call(val, 8) == ahead
                return c
            return make

        def answers(make):
            out = {}
            for files in FILES:
                for clarity, card, over in ((3, 0, 0), (3, 1, 0), (3, 1, 1), (0, 1, 1)):
                    c = camera(make)
                    shot(c, 2, files, clarity, card, over)
                    release, play = schedule(c, 2)
                    out[files, clarity, card, over] = release, play, leave(c, [2], release)
            return out
        stock = answers(maker(None, 0))
        for (_, clarity, _, over), (release, play, way) in stock.items():
            assert release == over and way == ("early" if over else "refused")
        assert stock["RAW", 3, 1, 1][1] and stock["JPEG", 0, 1, 1][1], "the control must open playback"
        for slot in "ab":
            assert answers(maker(slot, 0)) == stock, "OFF must be stock"
            got = answers(maker(slot, 1))
            for case, (release, play, way) in got.items():
                assert (play, way) == stock[case][1:], (slot, case, "playback differs from stock", got[case], stock[case])
            assert got["RAW", 3, 1, 0][0] == 1, "the next shot must still be early"
            # Two photos: the newest was released early, the older one's job is still open, and the other way round.
            c = camera(maker(slot, 1)); c.photo(1, 3); shot(c, 2, "RAW")
            assert schedule(c, 2) == (1, 0)
            shot_open = leave(c, [1, 2], 1)
            for i in REPLY: c.flag(2, DONE, i)
            c.flag(1, EVENTS, 31)                           # photo 1 asked for Clarity, no reply yet
            older_open = leave(c, [1, 2], 1)
            for i in REPLY: c.flag(1, DONE, i)
            assert (shot_open, older_open, leave(c, [1, 2], 1)) == ("refused", "refused", "early")
            assert schedule(c, 2) == (1, 1), "playback must be allowed once the job is over"
            # Photo 1 is over. While the way out checks it, photo 2 is let through early: it must not be forgotten.
            c = camera(maker(slot, 1)); shot(c, 1, "RAW")
            assert schedule(c, 1) == (1, 0)
            for op in range(89, 103):                       # its job runs to the end and gives its memory back
                if op > 89: c.stage(1, op, 0)
                c.stage(1, op, 2)
            c.g.call(0x022F3E68, CTX + 0x100, 83, 20)
            for i in REPLY: c.flag(1, DONE, i)
            shot(c, 2, "RAW"); seen = []
            leave(c, [1], 1, lambda: seen.append(schedule(c, 2)))
            seen.append(schedule(c, 2))
            assert seen == [(1, 0), (1, 0)], "playback was allowed with photo 2's job open"
            assert leave(c, [2], 1) == "refused", "the way out forgot photo 2's job"
            for i in REPLY: c.flag(2, DONE, i)
            assert schedule(c, 2) == (1, 1) and leave(c, [2], 1) == "early"
            print(f"slot {slot}: a shot let through while the way out reads the list is not forgotten")
            print(f"slot {slot}: next shot early, playback as stock in {len(got)} cases; refused while either of two jobs is open")


if __name__ == "__main__":
    main()
