"""LUTs, recipes and lens profiles from the card, in the packaged slots and the stock 2.13 loops.

  python3 tests/replay_card_load.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

The menu call must return without any card call or wait, and only a question of the UI task takes a finished file. The load-test task then reads with 0x53, the
FPU off and 3072 bytes of stack. The old look must stay until the file is complete, and in every case
where the card is late, silent or gone, or the camera leaves the shooting mode. A build --without card_files
gets its own check: nothing from the card can be chosen.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import json
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.card_files import MODE, NEXT_MODE, TICK, mount  # noqa: E402
from tests.isp_guest import STACK, Guest, library  # noqa: E402
from tests.replay_bank_look import MOVIE, NORMAL_DIAL, PHOTO, Camera  # noqa: E402

FILM, MOVIE_FILM, USER_CUBE, LUT, RECIPE, LENS = 0x451, 0x454, 0x23, 4, 5, 22
KEYS, MOVIE_KEY = 0x01CBF518, 1 << 26
ROW, OPEN = 0x7D5, 0x01B08A24                    # OPEN: a menu is on the screen
NO_CARD, NO_FILE, BAD_SIZE, BAD_FILE, CUT_OFF, IO_ERROR, BUSY, LOADING = range(0x81, 0x89)
OUT = 0x8020000
ROUTE, LOG, UI_STACK = 0x01C9843C, 27, 6144     # the interface task has 6,144 bytes of stack


def cube(size, order):
    """A LUT that only swaps channels, so any size gives the same table."""
    top, rows = size - 1, [f"LUT_3D_SIZE {size}\r\n"]
    for b in range(size):
        for g in range(size):
            for r in range(size):
                v = (r / top, g / top, b / top)
                rows.append("%.6f %.6f %.6f\r\n" % tuple(v[i] for i in order))
    return "".join(rows).encode()


def swap(table, order):
    """Largest difference of a table from the exact swap."""
    v, worst = struct.unpack("<16384H", table), 0
    for i in range(4096):
        at = (i & 15, i >> 4 & 15, i >> 8)
        worst = max(worst, *(abs(v[4 * i + c] - 273 * at[order[c]]) for c in range(3)), v[4 * i + 3])
    return worst


def run(lib, ram, cfgdata, card, slot):
    c = Camera(lib, ram, cfgdata, card, slot, True)
    g, files = c.g, mount(c.g)
    get, value, pointer = g.sym["gfx_pro_hook_menu_get"], g.sym["gfx_pro_native_menus_get_val"], g.sym["s_card_lut"]
    c.dial(NORMAL_DIAL, PHOTO)
    depth = []

    def shooting():
        g.u8(MODE, 3); g.u8(NEXT_MODE, 0); g.put(0x01CC6424, bytes(2)); g.u32(0x02F3BDEC, 0)

    def choose(row, v):
        calls = len(files.calls)
        g.put(STACK - UI_STACK, b"\xA5" * UI_STACK)
        g.run(0x0215DEBC, 0x7FF00000, (row if row in (FILM, MOVIE_FILM) else ROW + row, v))
        left = g.get(STACK - UI_STACK, UI_STACK)
        depth.append(UI_STACK - (len(left) - len(left.lstrip(b"\xA5"))))
        files.check()
        assert len(files.calls) == calls                    # nothing but a message

    def says(row):
        files.number_of_task(53)                            # this task asks too, and must not take a file
        g.call(get, ROW + row, OUT)
        files.number_of_task(1)
        return g.w32(OUT)

    def lut():
        at = g.w32(pointer)
        return g.get(at, 32768) if at else None

    shooting(); files.drives = "A"; files.map()
    # Nothing asked, and a message of stock's: the stock loop goes round as before.
    files.other = [0x18F0, 0x1901]
    assert files.load() and not files.calls and not files.other

    red, blue = (0, 1, 2), (2, 1, 0)
    files["A:\\LUTS\\USER.CUB"] = cube(33, blue)
    faults = []
    files._on(g.sym["gfx_pro_guard_record_fault"], lambda code, *_: faults.append(code))
    choose(LUT, 1)
    assert not faults                                       # asking for a file is no fault
    assert says(LUT) == LOADING and g.call(value, LUT) == 0 and lut() is None
    events = []

    def still_old():
        events.append(1)
        assert says(LUT) == LOADING and g.call(value, LUT) == 0 and lut() is None
    files.at_event = still_old
    stack = files.load()
    calls = len(files.calls)
    assert len(events) == 1
    assert says(LUT) == 1 and g.call(value, LUT) == 1 and swap(lut(), blue) <= 1
    assert files.ui_stack < UI_STACK // 2, files.ui_stack
    print(f"slot {slot}: 33-point LUT of {len(files['A:' + chr(92) + 'LUTS' + chr(92) + 'USER.CUB'])} bytes, {calls} card calls, {stack} of 3072 bytes of stack, {files.ui_stack} of {UI_STACK} in the UI task")

    # The film list, with the film in use before and after.
    files["A:\\LUTS\\USER.CUB"] = cube(16, red)
    c.choose(0x21); under = (c.look(), c.used()); old = lut()
    choose(FILM, USER_CUBE)
    files.at_event = lambda: events.append((c.look(), c.used()) == under and lut() == old)
    files.load(); files.at_event = lambda: None
    assert events[1:] == [True]
    assert c.look() == USER_CUBE and swap(lut(), red) <= 1
    taken = c.used()
    c.dial(NORMAL_DIAL, PHOTO); assert (c.look(), c.used()) == (USER_CUBE, taken)

    # Each reason, with the look kept.
    good, kept = files["A:\\LUTS\\USER.CUB"], lut()
    for data, why in ((good[:-56], CUT_OFF), (good[:-40], BAD_FILE), (b"", CUT_OFF), (cube(4, red), BAD_SIZE), (b"LUT_3D_SIZE 16\nx\n", BAD_FILE), (None, NO_FILE)):
        files.clear()
        if data is not None:
            files["A:\\LUTS\\USER.CUB"] = data
        c.choose(0x21)
        choose(LUT, 2); files.finish()
        assert says(LUT) == why and lut() == kept, (hex(says(LUT)), hex(why))
    files.drives = ""; files.map()
    choose(LUT, 2); files.finish()
    assert says(LUT) == NO_CARD
    files.drives = "A"; files.map()
    files["A:\\LUTS\\USER.CUB"] = good

    # Files that end exactly with a piece, so the last seek goes to the end.
    for pieces in (len(cube(16, red)) // 8192 + 1, len(cube(16, red)) // 8192 + 2):
        even = cube(16, red)
        assert len(even) <= pieces * 8192
        files["A:\\LUTS\\USER.CUB"] = even.ljust(pieces * 8192, b"\n")
        choose(LUT, 1); files.finish()
        assert says(LUT) == 1 and swap(lut(), red) <= 1 and files.at == pieces * 8192
    files["A:\\LUTS\\USER.CUB"] = good

    # Another feature of ours has a file open, or its call never got an answer.
    taken, stuck = g.sym["g_pro_card_taken"], g.sym["g_pro_card_stuck"]
    for word in (taken, stuck):
        c.choose(0x21); kept = lut()
        files.calls.clear(); g.u32(word, 1); choose(LUT, 2); files.finish(); g.u32(word, 0)
        assert says(LUT) == BUSY and not files.calls and lut() == kept
    choose(LUT, 2); files.finish(); assert says(LUT) == 2 and not g.w32(taken)
    # A read that fails is closed. After a close that fails the file may still be open, so nothing opens another one.
    for name, left in (("read", 0), ("close", 1)):
        c.choose(0x21); kept = lut()
        files.calls.clear(); files.fail = name; choose(LUT, 2); files.finish(); files.fail = None
        assert says(LUT) == IO_ERROR and files.calls == ["open", "read", "close"] and lut() == kept
        assert (g.w32(taken), g.w32(stuck)) == (left, left)
    choose(LUT, 2); files.finish(); assert says(LUT) == BUSY and len(files.calls) == 3
    g.u32(taken, 0); g.u32(stuck, 0)

    # Every event at every card call.
    def leave(address, v):
        return lambda: g.u8(address, v)

    def pull():
        files.drives, files.open = "", None
        files.map()
    events = {"power off": leave(MODE, 14), "going to sleep": leave(NEXT_MODE, 13), "Playback": leave(MODE, 4),
              "recording": lambda: g.put(0x01CC6424, b"\x08\x02"), "clip open": lambda: g.u32(0x02F3BDEC, 0x4000), "card pulled": pull}
    choose(LUT, 2); files.calls.clear(); files.finish()
    steps = len(files.calls)
    for name, event in events.items():
        for step in range(steps):
            c.choose(0x21); kept = lut()
            count = []

            def before(_what):
                count.append(1)
                if len(count) == step + 1:
                    event()
                elif len(count) > step + 1:
                    assert _what == "close" and name != "card pulled", (name, step, _what)
            choose(LUT, 2)
            files.before = before; files.finish(); files.before = lambda _: None
            files.drives = "A"; files.map()
            assert lut() == kept and says(LUT) in (BUSY, IO_ERROR, NO_FILE) and not files.open, (name, step, hex(says(LUT)))
            shooting()
    # An answer after 3.9 s is fine. One that never comes ends the job after 4 s and the next choice says BUSY.
    for step in range(steps):
        for wait, why in ((390, 2), (None, IO_ERROR)):
            c.choose(0x21); kept, count = lut(), []

            def delay(_):
                count.append(1)
                return wait if len(count) == step + 1 else 1
            start = files.now()
            choose(LUT, 2)
            files.delay = delay; files.finish(); files.delay = lambda _: 1
            assert says(LUT) == why, (step, wait, hex(says(LUT)))
            assert files.now() - start < 440 + steps, (step, wait, files.now() - start, steps)     # every other call takes 10 ms
            if wait is None:
                assert lut() == kept
                choose(LUT, 2); calls = len(files.calls); files.finish()
                assert says(LUT) == BUSY and len(files.calls) == calls and lut() == kept
                files.pending[0] = files.now(); files.load()  # it comes after all, and at most the close follows
                assert files.open is None and files.calls[calls:] in ([], ["close"])
                choose(LUT, 2); files.finish()
                assert says(LUT) == 2
    print(f"slot {slot}: {len(events)} events and lost answers at each of {steps} card calls kept the old look")

    # Photos are taken and saved: the look waits for the last one, and nothing is read meanwhile.
    shooting(); c.choose(0x21); kept, seen = lut(), []
    files["A:\\LUTS\\USER.CUB"] = cube(16, blue)

    def saving():
        seen.append(says(LUT) == LOADING and lut() == kept)
        files.free = len(seen) > 5
    choose(LUT, 2); files.at_event = saving; files.load(); files.at_event = lambda: None
    assert seen == [True] * 6 and says(LUT) == 2 and lut() != kept
    c.choose(0x21); files.free = False; files.calls.clear(); kept = lut()
    choose(LUT, 1); files.load()
    assert not files.calls and says(LUT) == BUSY and lut() == kept      # a minute later
    files.free = True

    # The dial or the movie switch turned during the load: neither position gets the look.
    files["A:\\LUTS\\USER.CUB"] = cube(16, red)
    keys = g.w32(KEYS)
    for name, turn in (("C1", lambda: c.dial(5, PHOTO)), ("A", lambda: c.dial(2, PHOTO)), ("movie", lambda: g.u32(KEYS, keys ^ MOVIE_KEY))):
        c.dial(NORMAL_DIAL, PHOTO); c.choose(0x21); shooting(); g.u8(MODE, 5)
        here, kept = (c.look(), c.used()), lut()
        choose(FILM, USER_CUBE); files.at_event = turn; files.load(); files.at_event = lambda: None
        assert lut() == kept and c.look() != USER_CUBE, name
        g.u32(KEYS, keys); c.dial(NORMAL_DIAL, PHOTO)
        assert (c.look(), c.used()) == here and lut() == kept, name

    # From the film list, while the menu is still open: it waits until the menu is closed, for hours if need be.
    c.dial(NORMAL_DIAL, PHOTO); c.choose(0x21); shooting(); g.u8(MODE, 5); g.u8(OPEN, 1); kept = lut()
    choose(FILM, USER_CUBE); files.load()
    assert files.due() and says(LUT) == LOADING and lut() == kept and c.look() != USER_CUBE
    g.u32(TICK, files.now() + 720000); files.ui(); assert files.due() and lut() == kept
    g.u8(OPEN, 0); files.ui(); assert not files.due() and c.look() == USER_CUBE and swap(lut(), red) <= 1
    # Playback opens when the file is complete. It is used after the return to Live View.
    c.choose(0x21); shooting(); kept = lut(); files["A:\\LUTS\\USER.CUB"] = cube(16, blue)
    choose(LUT, 1); files.at_event = lambda: g.u8(MODE, 4); files.load(); files.at_event = lambda: None
    assert files.due() and lut() == kept
    shooting(); files.ui(); assert not files.due() and says(LUT) == 1 and swap(lut(), blue) <= 1
    files["A:\\LUTS\\USER.CUB"] = cube(16, red)

    # The film list of movies.
    c.dial(NORMAL_DIAL, MOVIE); g.u32(KEYS, keys | MOVIE_KEY); c.choose(0x21, MOVIE_FILM); g.u8(MODE, 5); g.u8(NEXT_MODE, 0)
    choose(MOVIE_FILM, USER_CUBE); files.load()
    assert c.look() == USER_CUBE and swap(lut(), red) <= 1
    g.u32(KEYS, keys); c.dial(NORMAL_DIAL, PHOTO); shooting()

    # No free handle, and both places held by stock.
    for name, why in (("full", IO_ERROR), ("taken", BUSY)):
        setattr(files, name, 2); kept = lut()
        choose(LUT, 1); files.load(); setattr(files, name, 0)
        assert says(LUT) == why and lut() == kept and files.open is None
    choose(LUT, 1); files.load(); assert says(LUT) == 1
    print(f"slot {slot}: photos, dial, movie switch, movie films and no free file passed")

    # Three requests at once. A wrong text says so, and OFF needs no card.
    files["A:\\RECIPES\\RECIPE.TXT"] = b"WARMTH = -20\r\n"
    files["A:\\LENSES\\LENS1.TXT"] = b"LIGHT = 9\r\n"
    choose(LUT, 1); choose(RECIPE, 3); choose(LENS, 1)
    files.finish()
    assert (says(LUT), says(RECIPE), says(LENS)) == (1, 3, BAD_FILE)
    files["A:\\LENSES\\LENS1.TXT"] = b"LIGHT = 3\r\n"
    choose(LENS, 1); assert says(LENS) == LOADING
    choose(LENS, 0); assert says(LENS) == 0
    calls = len(files.calls); files.finish(); assert says(LENS) == 0 and len(files.calls) == calls
    choose(LENS, 1); files.finish(); assert says(LENS) == 1
    # Taken back while it is read: nothing is left to do.
    choose(RECIPE, 0)
    want = g.sym["s_ask"] + 60 + 4                          # the recipe's request: seq, want, done
    files.before = lambda name: g.u32(want, 0) if name == "read" else None
    choose(RECIPE, 3); files.finish(); files.before = lambda _: None; assert says(RECIPE) == 0 and not files.due()
    choose(RECIPE, 3); files.finish(); assert says(RECIPE) == 3; choose(RECIPE, 0)
    # The lens profile only on card B, where A has none.
    files.drives = "AB"; files.map(); choose(LENS, 0); del files["A:\\LENSES\\LENS1.TXT"]; files["B:\\LENSES\\LENS1.TXT"] = b"LIGHT = 2\r\n"
    files.calls.clear(); choose(LENS, 1); files.finish(); assert says(LENS) == 1 and files.calls == ["open", "open", "read", "close"], files.calls
    # The end of a file is only in the cache when stock reports the read. All of it has to arrive, over an earlier file.
    text = g.sym["s_text"] + 512
    for size in (10, 63, 64, 65, 500, 511):
        g.put(g.sym["s_piece"], b"TINT=99\n" * 1024); data = b"WARMTH=10\n" + b"#" * (size - 10)
        files["A:\\RECIPES\\RECIPE.TXT"] = data; files.saved = 0; choose(RECIPE, 0); choose(RECIPE, 3); files.finish()
        assert says(RECIPE) == 3 and g.get(text, size) == data and not files.lost and files.saved >= (size + 63) // 64, (size, files.saved)
    assert max(*depth, files.ui_stack) < UI_STACK // 2, (max(depth), files.ui_stack)
    print(f"slot {slot}: LUT, recipe and lens profile together passed. Of {UI_STACK} bytes of stack a menu choice used {max(depth)}, a file taken into use {files.ui_stack}")


def without(lib, ram, cfgdata, card, slot):
    """A build without the reader: every choice from the card is refused at once and never read as selected."""
    g = Guest(lib, ram, cfgdata, card, slot); files = mount(g)
    value, film, get = (g.sym[n] for n in ("gfx_pro_native_menus_get_val", "gfx_pro_native_menus_get_film_sim_pro", "gfx_pro_hook_menu_get"))
    g.call(value, 0); state = g.sym["g_pro_menu_state"]

    def choose(group, v): g.run(0x0215DEBC, 0x7FF00000, (group, v)); files.check()
    for look in (0x21, 0x22, 0x20):
        choose(FILM, look); now = g.call(film); assert now
        for group, v in ((FILM, USER_CUBE), (ROW + LUT, 1), (ROW + LUT, 2), (ROW + RECIPE, 3), (ROW + LENS, 1), (ROW + LOG, 7)):
            choose(group, v)
            assert not files.calls and not files.wakes and g.call(film) == now, (hex(look), hex(group), v)
        assert not any(g.call(value, r) for r in (LUT, RECIPE, LENS, LOG))
    # Saved by another build: DISP., BOTH and NATURAL COLOR read as OFF, a saved .cube film is no look.
    choose(FILM, 0)
    for saved, reads in ((0, 0), (1, 0), (2, 0), (3, 0)):
        g.u8(state + 20 + LUT, saved); assert g.call(value, LUT) == reads and g.call(film) == 0, saved
    g.u8(state + 20 + LUT, 0)
    # A .cube film kept in memory by an older slot is no look, so the log row does not name it.
    seen = {}
    for look in (0x21, 0, USER_CUBE):
        before = g.get(state, 512); choose(FILM, look if look != USER_CUBE else 0x21)
        if look == USER_CUBE:
            after = g.get(state, 512); at = [i for i in range(512) if after[i] == 0x21 != before[i]]
            assert len(at) == 1, at
            g.u8(state + at[0], USER_CUBE)
        g.u8(ROUTE, 1); g.u32(OUT, 0xFFFFFFFF); g.call(get, ROW + LOG, OUT); seen[look] = g.w32(OUT)
    assert seen[0] == seen[USER_CUBE] != seen[0x21] or seen[0] == 0xFFFFFFFF, seen
    print(f"slot {slot}: no card reader in this build, all its choices refused without a card call")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path); p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True); p.add_argument("--lib", type=Path, required=True)
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as work:
        lib = library(a.lib, work)
        for slot in "ab":
            (run if "card_files" in json.loads((a.card / "manifest.json").read_text())["features"] else without)(lib, a.stock_ram.read_bytes(), a.cfgdata.read_bytes(), a.card, slot)


if __name__ == "__main__":
    main()
