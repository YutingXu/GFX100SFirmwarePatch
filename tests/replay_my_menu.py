"""Old MY MENU entries of our rows, asked through stock's own menu functions on both packaged slots, and the rows that
left for good: SOFT SLEEP and AUTO SUBJECT.
SPDX-License-Identifier: GPL-2.0-only

A row the build leaves out is hidden (3) and opens nothing. So is the old entry of a row that is now a choice in one of
Fujifilm's own lists or in DRIVE: MY MENU offers that list instead. Every row the menu shows still answers as before, and a choice
in its list is stored and read back. LCD REFRESH reads as it was saved, and
without its group the row is hidden and stock's words stand at its three hooks. SOFT SLEEP reads 0 whatever is saved, and its list takes no choice. AUTO SUBJECT is refused in both subject
lists, never reaches stock's own save code and reads as stock's row when it is still saved. The other subjects are as before.
CARD_DIR is a patch.py output made with --keep-build.
"""
import argparse
import json
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from packer import menu_builder as menus  # noqa: E402
from tests.isp_guest import STOP, Guest, library  # noqa: E402

PRED, GATE, COMMIT, ITEMS, ROW = 0x02170F44, 0x0215B650, 0x0215DEBC, 0x009, 37
GET, STOCK_COMMIT, SLEEP, POWER = 0x021697E4, 0x0215DECC, 54, 0x12D   # SOFT SLEEP was value 0x24 of the power list
SAVED = 0x0089A25D                     # the saved byte of row 37; get(ROW) below checks the address
MAYBE = {8, 23, 24, 37}                # CLARITY SPEED, ES SHORT LAG, MJPEG / RAW MOVIE and LCD REFRESH, not in every build
LCD_HOOKS = (0x0228F8DC, 0x02389BE0, 0x0235CAC8)
SIMPLE = (35, 36, 38, 40, 41)          # rows whose choice is one saved byte



def sleep(g):
    """SOFT SLEEP: hidden in the power list, saved as 0, no choice is taken and a saved 1 reads as 0."""
    value, saved = g.sym.get("gfx_pro_native_menus_get_soft_sleep"), SAVED - ROW + SLEEP
    read = lambda: g.call(value) if value else 0               # nothing calls it, so the linker drops it
    assert g.call(PRED, POWER, 0x24) == 3 and g.r8(saved) == 0 and read() == 0
    assert all(g.call(PRED, POWER, v) == 0 for v in (0x20, 0x22, 0x23))
    for v in (0, 1):
        assert g.call(PRED, 0x7D5 + SLEEP, v) == 3 and not g.call(GATE, 1, 0x7D5 + SLEEP, v)
        g.run(COMMIT, STOP, (0x7D5 + SLEEP, v))
        assert g.r8(saved) == 0
    g.u8(saved, 1)
    assert read() == 0
    g.u8(saved, 0)


def subjects(g):
    """AUTO SUBJECT was value 0x21, saved as 1, with the icon group 0x810."""
    mode, saved, reached = g.sym["gfx_pro_native_menus_get_ai_subject_af"], None, []
    g.jump(STOCK_COMMIT, lambda *r: (reached.append(r[:2]), (STOP, 0))[1])
    on = g.sym["stock_menu_get"]
    g.put(on, bytes.fromhex("0000a0e31eff2fe1"))                 # stock FACE DETECTION is ON
    before = g.get(g.sym["g_pro_menu_state"], 512)
    g.run(COMMIT, STOP, (0x3FA, 0x25))
    changed = [i for i, (x, y) in enumerate(zip(before, g.get(g.sym["g_pro_menu_state"], 512))) if (x, y) == (0, 5)]
    assert len(changed) == 1, changed                            # the one byte that keeps the choice
    saved = g.sym["g_pro_menu_state"] + changed[0]
    for group in (0x3FA, 0x3FB):
        g.u8(saved, 0)
        stock = g.call(GET, group)
        assert stock in (0, 1), stock
        for v in range(7):
            g.u8(saved, v)
            real = v if 2 <= v <= 5 else 0
            assert g.call(mode) == real and g.call(GET, group) == (0x20 + v if real else stock), (hex(group), v)
        for was in (0, 1, 3):
            g.u8(saved, was)
            assert g.call(PRED, group, 0x21) == 3 and not any(g.call(GATE, m, group, 0x21) for m in (1, 2, 3))
            g.run(COMMIT, STOP, (group, 0x21))
            assert g.r8(saved) == was and not reached
        for v in range(2, 6):
            assert g.call(PRED, group, 0x20 + v) == 0 and g.call(GATE, 1, group, 0x20 + v) == 1
            g.run(COMMIT, STOP, (group, 0x20 + v))
            assert g.r8(saved) == v == g.call(mode) and not reached
        g.run(COMMIT, STOP, (group, 0))                          # stock's own row still goes to stock
        assert g.r8(saved) == 0 and reached == [(group, 0)], reached
        reached.clear()
    for k, v in enumerate((2, 4, 3, 5)):                         # icon lists: human, animal, bird, vehicle
        assert g.call(PRED, 0x828 + k, 0) == 0
        g.run(COMMIT, STOP, (0x828 + k, 0))
        assert g.call(mode) == v
    assert g.call(PRED, 0x810, 0) == 3 and not g.call(GATE, 1, 0x810, 0)
    g.run(COMMIT, STOP, (0x810, 0))
    assert g.call(mode) == 5 and not reached


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    groups = json.loads((a.card / "manifest.json").read_text())["features"]
    visible = menus.menu_policy(groups)[0]
    assert SLEEP not in visible, "this build still shows SOFT SLEEP"
    frames = {19}                      # refused before too, when the build has no such mode
    moved = {0, 9, 20, 23, 24, 36}  # in DRIVE, SHUTTER TYPE, FILE FORMAT and DARK MENU
    assert moved == set(menus.DRIVE_ROWS) | {9, 20, 23, 24} | ({36} & set(menus.JOINED_ROWS.values()))
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        stock = Guest(lib, ram, cfg, a.card, "a", False)
        for slot in "ab":
            g = Guest(lib, ram, cfg, a.card, slot)
            get = lambda i: g.call(g.sym["gfx_pro_native_menus_get_val"], i)
            get(0)
            answers = {i: g.call(PRED, ITEMS, menus.PRO_ITEM_VAL_BASE + i) & 0xFFFFFFFF for i in range(menus.PRO_DGRP_COUNT)}
            hidden = {i for i, v in answers.items() if v == 3}
            assert hidden - frames == {SLEEP} | moved | (MAYBE - visible) and not hidden & (visible - moved), (slot, answers)
            assert all(answers[i] == 0 for i in visible - moved), (slot, {i: answers[i] for i in visible - moved if answers[i]})
            for mode in (1, 2, 3):
                assert not g.call(GATE, mode, ITEMS, menus.PRO_ITEM_VAL_BASE + SLEEP)
                assert not g.call(GATE, mode, POWER, 0x24)
            for i in SIMPLE:
                assert i in visible and g.call(PRED, 0x7D5 + i, 1) == 0
                g.run(COMMIT, STOP, (0x7D5 + i, 1))
                assert get(i) == 1, (slot, i)
                g.run(COMMIT, STOP, (0x7D5 + i, 0))
                assert get(i) == 0, (slot, i)
            for saved in (1, 2, 0):
                g.u8(SAVED, saved)
                assert get(ROW) == saved
                if ROW not in visible:          # saved by another build: the row stays away and its list takes nothing
                    assert g.call(PRED, ITEMS, menus.PRO_ITEM_VAL_BASE + ROW) & 0xFFFFFFFF == 3
                    for v in (1, 2):
                        assert g.call(PRED, 0x7D5 + ROW, v) == 3 and not g.call(GATE, 1, 0x7D5 + ROW, v)
                        g.run(COMMIT, STOP, (0x7D5 + ROW, v))
                        assert g.r8(SAVED) == saved
            assert all((g.w32(at) == stock.w32(at)) == (ROW not in visible) for at in LCD_HOOKS), "LCD REFRESH: row and hooks disagree"
            sleep(g)
            subjects(g)
            print(f"slot {slot}: MY MENU hides rows {sorted(hidden)}, the {len(visible - moved)} shown rows answer as before, "
                  f"LCD REFRESH {'keeps its value' if ROW in visible else 'is out and a saved value does nothing'}, SOFT SLEEP and AUTO SUBJECT are out")


if __name__ == "__main__":
    main()
