"""C1 to C6 each keep their own film of ours, by stock's own rules for a film. Stock 2.13 code, both slots.

  python3 tests/replay_bank_look.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Every step is also done with a stock film in a second guest. Where stock keeps, drops or copies its film,
ours must do the same. The film stored in the position never changes, and the stock film in use under each
look is the one the same choices give outside C1 to C6. SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library  # noqa: E402

DIAL, AUTO, MODE, FILM = 0x01CC0AA7, 0x01CC4315, 0x01C97EB8, 0x01C97EB8 + 0x79
SETTINGS, SIZE, WORKING, SAVED = 0x01C7339C, 0x4628, 0x38DB, 0x1F6F
STOP, NATURAL, REPRO, MARK = 0x7FF00000, 0x24, 0x25, 5
LOOKS = (0x20, 0x21, 0x22, NATURAL, REPRO)      # USER .CUBE needs a card, and then takes the same way
PHOTO, MOVIE = 33, 44
NO_RULE, LAST_BASE = 0x01CC0AAA, 0x0089A780
NORMAL_DIAL, LUT_ROW, LOG_ROW, GROUP, PIPELINE = 1, 4, 27, 0x7D5, 0x80C
NO_CARD, LOADING = 0x81, 0x88


class Camera:
    def __init__(self, lib, ram, cfgdata, card, slot, ours):
        self.g = g = Guest(lib, ram, cfgdata, card, slot, hooks=ours)
        self.ours, self.files = ours, None
        self.reads = ours and "s_due" in g.sym and not json.loads((card / "manifest.json").read_text())["user_cube"]
        if ours:
            g.call(g.sym["gfx_pro_native_menus_get_val"], 0)
            self.state = g.sym["g_pro_menu_state"]
        for bank in range(6):
            for at in (SAVED + bank * 1024, WORKING + bank * 592):
                g.u8(SETTINGS + at, 1)
        self.auto(1); self.dial(NORMAL_DIAL)
        self.choose(MARK); self.mark = self.used()          # how stock names this film once it is in use
        self.choose(1); assert self.used() != self.mark

    def auto(self, on): self.g.u8(AUTO, on)

    def dial(self, position, mode=PHOTO):
        """The part of a dial turn that takes the film of the new position into use."""
        self.g.u8(DIAL, position); self.g.u8(MODE, mode)
        self.g.run(0x0118B388, STOP, (mode,), 8_000_000)

    def choose(self, film, group=0x451):
        """Films in FILM SIMULATION, the two looks in COLOUR PIPELINE."""
        if film in (NATURAL, REPRO): group, film = PIPELINE, film - NATURAL + 1
        self.g.run(0x0215DEBC, STOP, (group, film), 40_000_000)

    def copy(self, source, to, kind, factory=0): self.g.run(0x01150454, STOP, (source, to, factory, kind), 40_000_000)
    def look(self): return self.g.r8(self.state + 77) if self.ours else self.used()
    def used(self): return self.g.r8(FILM)
    def stored(self, bank): return tuple(self.g.r8(SETTINGS + a + movie) for a in (SAVED + bank * 1024, WORKING + bank * 592) for movie in (0, 1))
    def row(self, menu, value):
        """A choice in one of our rows. A 3D LUT comes from the card: the loader's own task reads it, and the menu takes it when
        it asks for a value next. A kit with a table of its own (--cube) reads nothing."""
        if menu != LUT_ROW or not value or not self.reads: return self.ask(menu, value)
        if self.files is None: self.insert()
        self.ask(menu, value); assert self.says(menu) == LOADING, hex(self.says(menu))
        self.files.finish()

    def ask(self, menu, value):
        """The choice alone. The menu reads nothing itself."""
        calls = len(self.files.calls) if self.files is not None else 0
        self.g.call(self.g.sym["gfx_pro_hook_menu_commit"], GROUP + menu, value)
        if self.files is not None: self.files.check(); assert len(self.files.calls) == calls

    def insert(self, drives="A", files=None):
        """A card with these files, or with a 3D LUT. No drives: no card."""
        from tests.card_files import mount
        from tests.replay_card_load import cube
        if self.files is None: self.files = mount(self.g)
        self.files.clear(); self.files.drives = drives; self.files.map()
        self.files.update({"A:\\LUTS\\USER.CUB": cube(16, (2, 1, 0))} if files is None else files)

    def says(self, menu): return self.g.run(0x021697E4, STOP, (GROUP + menu,), 8_000_000)


def pair(us, stock, what):
    a, b = us.look() == NATURAL, stock.look() == stock.mark
    assert a == b, (what, hex(us.look()), stock.look())
    return a


def films(lib, ram, cfgdata, card, slot):
    """Every look over every start film: what is stored stays, what is used is what P gives."""
    n = {PHOTO: 0, MOVIE: 0}
    for own_bank in range(6):
        normal, bank = (Camera(lib, ram, cfgdata, card, slot, True) for _ in range(2))
        for mode, group, looks in ((PHOTO, 0x451, LOOKS), (MOVIE, 0x454, LOOKS[:3])):
            for auto in (1, 0):
                bank.auto(auto)
                for start in (0, 1, 3, 5):
                    other, there = (MOVIE, 0x454) if mode == PHOTO else (PHOTO, 0x451)
                    bank.dial(5 + own_bank, other); bank.choose(3, there); bank.dial(5 + own_bank, other); elsewhere = bank.used()
                    normal.dial(NORMAL_DIAL, mode); bank.dial(5 + own_bank, mode)
                    for x in (normal, bank): x.choose(start, group)
                    assert bank.g.call(0x01196DAC) == own_bank, "the dial stands on another position"
                    assert normal.used() == bank.used(), (mode, start)
                    own, plain = bank.stored(own_bank), bank.used()
                    for look in looks + looks[::-1]:
                        for x in (normal, bank): x.choose(look, group)
                        assert (bank.look(), bank.used()) == (look, normal.used()), (mode, start, hex(look), bank.used(), normal.used())
                        assert bank.stored(own_bank) == own, "a look changed the film stored in the position"
                        normal.dial(NORMAL_DIAL, mode); bank.dial(5 + own_bank, mode)
                        assert (bank.look(), bank.used()) == (look, normal.used()), (mode, start, hex(look), "after a dial turn")
                        under = bank.used()
                        bank.dial(5 + (own_bank + 1) % 6, mode); assert bank.look() == 0
                        bank.dial(5 + own_bank, mode); assert (bank.look(), bank.used()) == (look, under), (mode, bank.g.r8(AUTO), start, hex(look), hex(bank.look()), bank.used(), under, bank.stored(own_bank))
                        n[mode] += 1
                    # A look picked in one mode does not touch the other mode's film.
                    bank.dial(5 + own_bank, other); assert bank.used() == elsewhere, (mode, "other mode")
                    # A log curve on: the position's own film is back under it, now and not at the next dial turn.
                    bank.dial(5 + own_bank, mode)
                    bank.choose(looks[0], group); bank.row(LOG_ROW, 1); assert (bank.look(), bank.used()) == (0, plain)
                    bank.row(LOG_ROW, 0); assert (bank.look(), bank.used()) == (0, plain)
    print(f"slot {slot}: C1 to C6, {n[PHOTO]} choices in photo mode and {n[MOVIE]} in movie mode keep the stored film and use the film P uses")


def forced(lib, ram, cfgdata, card, slot):
    """Where stock forces a film (mode 32 while 0x01CC0AAA is 0, 0x0118AC24), it is also the one under a look of ours."""
    us, stock = (Camera(lib, ram, cfgdata, card, slot, x) for x in (True, False)); n = seen = 0
    for look in LOOKS:
        for start in (0, 1, 5):
            for position, next_to in ((5, 6), (NORMAL_DIAL, 2)):
                for rule_off in (0, 1):
                    for x in (us, stock): x.g.u8(NO_RULE, 1); x.dial(position); x.choose(start)
                    us.choose(look); base = us.g.r8(LAST_BASE); stock.choose(base)
                    assert us.used() == stock.used()
                    plain = stock.used()
                    for mode in (31, 32, 33, 34, 35, 36, MOVIE):
                        for x in (us, stock): x.g.u8(NO_RULE, rule_off); x.dial(next_to); x.dial(position, mode)
                        assert us.used() == stock.used(), f"slot {slot}: look {look:#x} over film {start}, dial {position}, mode {mode}, rule {'off' if rule_off else 'on'}: film {us.used()} in use, stock's {stock.used()}"
                        n += 1; seen += mode == 32 and not rule_off and stock.used() != plain
                    for x in (us, stock): x.g.u8(NO_RULE, 1); x.dial(position)
    assert seen, "stock never forced a film, so this proves nothing"
    print(f"slot {slot}: {n} mode changes use the film stock uses, {seen} of them with a film that stock forces")


def run(lib, ram, cfgdata, card, slot):
    forced(lib, ram, cfgdata, card, slot)
    films(lib, ram, cfgdata, card, slot)
    count = kept = 0
    for auto in (1, 0):
        us, stock = (Camera(lib, ram, cfgdata, card, slot, x) for x in (True, False))
        for x in (us, stock): x.auto(auto)
        both = lambda name, *a: [getattr(x, name)(*a) for x in (us, stock)]  # noqa: E731
        for bank in range(6):
            both("dial", 5 + bank)
            before = us.stored(bank)
            us.choose(NATURAL); stock.choose(MARK)
            assert pair(us, stock, ("chosen", auto, bank))
            assert us.stored(bank) == before, "NATURAL changed the film stored in the bank"
            for away in (NORMAL_DIAL, 5 + (bank + 1) % 6):
                both("dial", away); assert not pair(us, stock, ("away", auto, bank, away))
                both("dial", 5 + bank); assert pair(us, stock, ("back", auto, bank, away))
                count += 2
            # Stock puts the saved values back: 37. It saves the working values: 95. Factory values: 82.
            for kind, factory in ((37, 0), (95, 0), (37, 0)):
                both("copy", bank, bank, kind, factory); both("dial", 5 + bank)
                kept += pair(us, stock, ("copied", auto, bank, kind)); count += 1
            us.choose(NATURAL); stock.choose(MARK)
            other = (bank + 3) % 6
            both("copy", bank, other, 90, 0)
            both("dial", 5 + other); pair(us, stock, ("to another bank", auto, bank)); count += 1
            both("copy", other, other, 82, 1); both("dial", 5 + other)
            assert not pair(us, stock, ("factory", auto, other)); count += 1
            both("dial", 5 + bank); both("choose", 1)
            assert not pair(us, stock, ("stock film again", auto, bank)); count += 1
        # The switch itself: a choice made with it off, then the switch on, then a dial turn.
        for x in (us, stock): x.auto(0)
        both("dial", 5); us.choose(NATURAL); stock.choose(MARK)
        for x in (us, stock): x.auto(1)
        both("dial", 5); pair(us, stock, ("switched on", auto)); count += 1
    # Outside the custom positions the choice stays, and C1 does not see it.
    us = Camera(lib, ram, cfgdata, card, slot, True)
    us.choose(REPRO); us.dial(5); assert us.look() == 0; us.dial(NORMAL_DIAL); assert us.look() == REPRO
    # A log curve or 3D LUT is on everywhere. The LUT needs a kit with --cube or --sd-cube. The films of the banks rest and come back.
    for menu, value in ((LOG_ROW, 1), (LUT_ROW, 1)):
        if us.g.run(0x02170F44, STOP, (GROUP + menu, value), 8_000_000) == 3:
            assert menu == LUT_ROW; print("  NOT TESTED: 3D LUT, this kit has none"); continue
        us.dial(5); us.choose(NATURAL); us.dial(NORMAL_DIAL); us.row(menu, value)
        us.dial(5); assert us.look() == 0, menu
        us.row(menu, 0); assert us.look() == NATURAL, menu
        us.dial(NORMAL_DIAL)
        if menu == LUT_ROW and us.reads:        # without a card the films of all banks stay
            banks = lambda: [(us.dial(d), us.look(), us.used(), us.stored(max(d - 5, 0)))[1:] for d in (NORMAL_DIAL, *range(5, 11))]  # noqa: E731
            us.dial(6); us.choose(0x21); before = banks()
            for d in (NORMAL_DIAL, 5, 6):
                us.dial(d); us.insert(""); us.ask(LUT_ROW, value); us.files.finish()
                assert us.says(LUT_ROW) == NO_CARD and banks() == before, d
            us.insert(); us.dial(NORMAL_DIAL)
        elif menu == LUT_ROW: print(f"slot {slot}: NOT RUN, this kit reads no 3D LUT from the card: the banks without a card")
    # Power off and on: our numbers are gone and every bank shows the film stored in it.
    us.dial(5); us.choose(1); film = us.used(); us.choose(NATURAL)
    fresh = Camera(lib, ram, cfgdata, card, slot, True)
    fresh.g.put(SETTINGS, us.g.get(SETTINGS, SIZE)); fresh.dial(5)
    assert (fresh.look(), fresh.used(), fresh.stored(0)) == (0, film, us.stored(0))
    print(f"slot {slot}: {count} dial turns and copies follow stock's film, with automatic update on and off; {kept} copies kept the look")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("card", type=Path); p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True); p.add_argument("--lib", type=Path, required=True)
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as work:
        lib = library(a.lib, work)
        for slot in "ab":
            run(lib, a.stock_ram.read_bytes(), a.cfgdata.read_bytes(), a.card, slot)


if __name__ == "__main__":
    main()
