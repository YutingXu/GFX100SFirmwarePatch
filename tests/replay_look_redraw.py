"""Live View gets a new picture whenever the look in effect changes, and not otherwise. Stock 2.13 code, both slots.

  python3 tests/replay_look_redraw.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock skips a film that Live View already has (0x023785B0). Ours sit on stock film 0 or 1, so leaving one for exactly
that film changes nothing for stock. In movie mode stock's list only stores the film. It is in use once stock takes its
settings into use, so each step does that too. SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import library  # noqa: E402
from tests.replay_bank_look import DIAL, GROUP, LAST_BASE, LOG_ROW, LUT_ROW, MODE, MOVIE, NORMAL_DIAL, PHOTO, STOP, Camera  # noqa: E402

FLAGS, SUB, LV, REC, SETTER, PIPELINE_ROW, RECIPE_ROW = 0x02DA3E50, 0x0354CB08, 0x0343EF5C, 0x8320000, 0x023785B0, 55, 5
FILMS, NATURALS, STARTS = (0x20, 0x21, 0x22), (0x24, 0x25), (0, 1, 5)
MONO = {PHOTO: (0x452, 0x453), MOVIE: (0x456, 0x457)}


def settle(x):
    if x.g.r8(MODE) == MOVIE: x.dial(x.g.r8(DIAL), MOVIE)


def step(x, change):
    """One menu choice, then the film as Live View receives it. True when a new picture was asked for."""
    g = x.g
    settle(x)
    g.u8(LV + 0x88, x.used()); g.u8(FLAGS + 0xE, 0x10); g.u8(SUB + 2, 1); g.u8(FLAGS + 2, 0); g.u8(FLAGS + 3, 0)
    change(); settle(x)
    g.u8(REC + 0x88, x.used()); g.call(SETTER, REC, 1)
    asked = g.r8(FLAGS + 3) >> 2 & 1, g.r8(FLAGS + 2) >> 1 & 1
    assert asked[0] == asked[1], asked
    return bool(asked[0])


def look(x): return tuple(x.g.r8(x.state + at) for at in (77, 20 + LUT_ROW, 20 + LOG_ROW))


def run(lib, ram, cfgdata, card, slot):
    us, stock = (Camera(lib, ram, cfgdata, card, slot, ours) for ours in (True, False))
    pipeline = "pro_bank_pipeline" in us.g.sym
    n, quiet, missing, lut = 0, 0, {}, 0
    def expect(what, change, want=True):
        nonlocal n
        n += 1
        if step(us, change) != want:
            missing[what] = missing.get(what, 0) + 1
    for mode, group in ((PHOTO, 0x451), (MOVIE, 0x454)):
        stock.dial(NORMAL_DIAL, mode); stock.choose(0, group)
        for film, want in ((5, True), (5, False), (0, True)):
            assert step(stock, lambda: stock.choose(film, group)) == want, "the test sees stock's own redraw"
    for dial in (NORMAL_DIAL, 5):                               # P, C1
        for mode, group in ((PHOTO, 0x451), (MOVIE, 0x454)):
            for x in (us, stock): x.dial(dial, mode)
            film = lambda v, x=us: x.choose(v, group)  # noqa: E731
            ways = [(f"film {v:#x}", lambda v=v: film(v), None) for v in FILMS]
            if mode == PHOTO and not pipeline:
                ways += [(f"film {v:#x}", lambda v=v: film(v), None) for v in NATURALS]
            if mode == PHOTO and pipeline:
                ways += [(f"pipeline {v}", lambda v=v: us.row(PIPELINE_ROW, v), lambda: us.row(PIPELINE_ROW, 0)) for v in (1, 2)]
            ways += [(f"log {v}", lambda v=v: us.row(LOG_ROW, v), lambda: us.row(LOG_ROW, 0)) for v in (1, 2)]
            if us.g.run(0x02170F44, STOP, (GROUP + LUT_ROW, 1), 8_000_000) != 3:
                ways += [("3D LUT", lambda: us.row(LUT_ROW, 1), lambda: us.row(LUT_ROW, 0))]
            for start in STARTS:
                for name, on, off in ways:
                    film(start); assert look(us) == (0, 0, 0)
                    us.row(LUT_ROW, 0); on()
                    assert look(us) != (0, 0, 0), name
                    lut += name == "3D LUT"
                    film(start); expect((name, "on"), on)
                    if look(us)[0] not in NATURALS:             # those may ask once more, which is harmless
                        expect((name, "chosen again"), on, look(us)[0] in FILMS or name == "3D LUT" and us.reads)     # stock's film changes under these, and the file is read again
                    under = us.g.r8(LAST_BASE)
                    leave = [(f"stock film {t}{' (the one below)' if t == under else ''}", lambda t=t: film(t)) for t in STARTS]
                    leave += [(f"black and white {b:#x}", lambda b=b: us.choose(0, b)) for b in MONO[mode]]
                    leave += [("OFF", off)] if off else []
                    for how, away in leave:
                        film(start); on(); assert look(us) != (0, 0, 0)
                        expect((name, "to " + how), away)
                        assert look(us) == (0, 0, 0), (name, how, look(us))
                    for other, over, _ in ways:                 # from one look to another
                        if other != name:
                            film(start); on(); was = look(us)
                            expect((name, "to " + other), over)
                            assert look(us) != was
                film(start)
                for value in (1, 2, 1, 0, 2, 0):                # recipes stand beside a look: on, from one to another, off
                    expect((f"recipe {value}", "over film", start), lambda value=value: us.row(RECIPE_ROW, value))
                    assert us.g.r8(us.state + 20 + RECIPE_ROW) == value and not step(us, lambda value=value: us.row(RECIPE_ROW, value))
                film(start); stock.choose(start, group); assert us.used() == stock.used()
                for change in (lambda: film(start), lambda: us.row(31, 1), lambda: us.row(31, 0), lambda: us.choose(1, 0x469)):
                    assert not step(us, change), "a choice that changes no look asked for a picture"; quiet += 1
    for what, times in missing.items():
        print(f"slot {slot}: MISSING OR EXTRA {what} x{times}")
    print(f"slot {slot}: {n} changes, {quiet} choices without one, 3D LUT {'tested' if lut else 'NOT TESTED, not offered here'}, "
          f"COLOUR PIPELINE {'tested' if pipeline else 'not in this build'}")
    return not missing


def main():
    p = argparse.ArgumentParser()
    p.add_argument("card", type=Path)
    for name in ("--stock-ram", "--cfgdata", "--lib"):
        p.add_argument(name, type=Path, required=True)
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as work:
        lib = library(a.lib, work)
        good = [run(lib, a.stock_ram.read_bytes(), a.cfgdata.read_bytes(), a.card, slot) for slot in "ab"]
    assert all(good), "FAIL"
    print("PASS")


if __name__ == "__main__":
    main()
