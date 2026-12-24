"""NATURAL and NATURAL REPRO always sit on the standard film (0), and a new choice always reaches Live View. Stock 2.13 code.

  python3 tests/replay_look_base.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

In a RAW conversion the film chosen in its own list wins: a stock film, NATURAL or NATURAL REPRO.
A photo's record gets its film at 0x02313E90 (any shot), 0x022DA39C (later bracket frames) or 0x02324064 (RAW conversion),
its settings block from 0x021A67CC. Live View uses 0x0236A440, 0x0236ABC8 and 0x0236DA84. SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import ctypes as C
import json
import random
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import CODE_HOOK, Guest, library, PC  # noqa: E402

BLOCK, JOB, OUT, SIZE, LIVE = 0x8300000, 0x8310000, 0x8100000, 0x19CC, 0x02D6CD18
INFO, LV, FILM, MOVIE = 0x01C97EB8, 0x0343EF5C, 0x01C97EB8 + 0x79, 0x0343EF85
FLAGS, SUB, STOP = 0x02DA3E50, 0x0354CB08, 0x7FF00000
NATURAL, REPRO, ALL = 0x24, 0x25, range(22)


def job(r, film):
    b = bytearray(r.randrange(3) for _ in range(0x200))
    b[8] = film
    struct.pack_into("<3H", b, 0x102, *(r.randrange(200, 1500) for _ in range(3)))     # green, red, blue
    return bytes(b)


def still(g, data):
    g.put(0x7FFF0000, bytes(0x8000)); g.put(BLOCK, b"\xA5" * 0x314); g.put(JOB, data)
    g.call(0x021A67CC, BLOCK, JOB)
    block = g.get(BLOCK, 0x314)
    g.call(0x021A4298, BLOCK, 4)                               # the stages of a still JPEG
    g.put(OUT, b"\xA5" * SIZE)
    g.call(0x0218D9A8, OUT, BLOCK)
    return block, g.get(OUT, SIZE)


def live(g, entry, film, gains):
    """One Live View settings build. Returns the block at the end, or where the builder first left for the hardware."""
    g.put(0x7FFF0000, bytes(0x8000)); g.put(LIVE, bytes(0x314))
    g.put(0x0328AC90 + 0x958, struct.pack("<3H", *gains)); g.u8(LV + 0x88, film)
    sp = 0x7FFF8000 - 64
    g.put(sp, struct.pack("<16I", 0, LV if entry == 0x0236ABC8 else 0, *[0] * 14))
    g.reg(12, sp); g.reg(10, STOP); g.reg(3, 0x13)
    for i, v in enumerate((0, LV, 0, 0)):
        g.reg(66 + i, v)
    end = 0x0236AA78 if entry == 0x0236A440 else STOP
    err = g.lib.uc_emu_start(g.uc, entry, end, 0, 40_000_000)
    assert not err and g.reg(PC) == end, (hex(entry), err, hex(g.reg(PC)))
    return g.get(LIVE, 0x314)


def run(lib, ram, cfgdata, card, slot):
    s, g = Guest(lib, ram, cfgdata), Guest(lib, ram, cfgdata, card, slot)
    g.call(g.sym["gfx_pro_native_menus_get_val"], 0)
    mode = g.sym["g_pro_menu_state"] + 77
    for x in (s, g): x.u8(INFO, 33)                         # a photo mode, in which stock takes the film into use
    # Films in FILM SIMULATION, the two looks in COLOUR PIPELINE.
    menu = lambda v, at=g: at.run(0x0215DEBC, STOP, (0x451, v) if v < NATURAL else (0x80C, v - NATURAL + 1), 40_000_000)  # noqa: E731

    # 1. The menu: film 0 below, whatever was there, and Live View is asked for a new picture each time.
    def asked():
        got = g.r8(FLAGS + 3) >> 2 & 1, g.r8(FLAGS + 2) >> 1 & 1
        g.u8(FLAGS + 3, 0); g.u8(FLAGS + 2, 0)
        return got
    g.u8(FLAGS + 0xE, 0x10); g.u8(SUB + 2, 1); asked()
    for film in ALL:
        for look in (NATURAL, REPRO, NATURAL):
            menu(film) if look == NATURAL and g.r8(mode) == 0 else None
            asked(); menu(look)
            assert (g.r8(mode), g.r8(FILM)) == (look, 0), (film, look, g.r8(mode), g.r8(FILM))
            assert asked() == (1, 1), (film, look)
        g.u8(LV + 0x88, 0); s.u8(FILM, 0); menu(film); menu(film, s)           # some rows open a list of filters
        assert (g.r8(mode), g.r8(FILM)) == (0, s.r8(FILM)) and asked() == (1, 1), film
    # Live View itself: stock skips a film it already has, which is why a look must ask by itself.
    rec = 0x8320000
    for have, new, want in ((0, 0, (0, 0)), (5, 0, (1, 1)), (0, 1, (1, 1))):
        g.u8(LV + 0x88, have); g.u8(rec + 0x88, new); asked(); g.call(0x023785B0, rec, 1)
        assert asked() == want and g.r8(LV + 0x88) == new
    # Not showing Live View: stock's own test leaves the first flag alone.
    g.u8(FLAGS + 0xE, 0); menu(NATURAL); assert asked()[0] == 0; g.u8(FLAGS + 0xE, 0x10)
    menu(0)

    # The film in the photo's record: single shot, custom setting, first and later bracket frame, RAW conversion.
    rec, src, shot = 0x8330000, 0x8340000, {}
    for x in (s, g):
        x.on(0x0134C9E4, lambda *_: shot["film"]); x.on(0x012E0E90, lambda film, *_: film)
    def record(x, start, end, **regs):
        x.reg(3, 0x13); x.reg(12, 0x7FFF7F00); x.reg(10, 0x1234)
        for i in range(13):
            x.reg(66 + i, regs.get(f"r{i}", 0x100 + i))
        err = x.lib.uc_emu_start(x.uc, start, end, 0, 10000)
        assert not err and x.reg(PC) == end
        # r12 is free at all three places: a call, the return, and no use before the next call.
        return x.r8(rec + 0x8E0), [x.reg(66 + i) for i in range(4, 12)], x.reg(12), x.get(rec, 0x1000), x.reg(10)
    def routes(x, film):
        shot["film"] = film; out = []
        for drive in (0, 6):                                    # 6 = film bracket, whose first film is in the record
            x.put(rec, bytes(0x1000)); x.u8(rec + 0x8C8, drive); x.u8(rec + 0x936, film)
            x.put(src, bytes(64)); out.append(record(x, 0x02313E7C, 0x02313E94, r4=rec, r11=src)[:4])
        x.put(rec, bytes(0x1000)); x.u8(rec + 0x937, film)
        out.append(record(x, 0x022DA394, 0x022DA38C, r5=rec, r7=2))
        x.put(rec, bytes(0x1000)); x.put(src, bytes(64)); x.u8(src + 5, film)
        return out + [record(x, 0x02324060, 0x0232406C, r4=rec, r5=src)]
    for film in ALL:
        for look in (0, NATURAL, REPRO):
            g.u8(mode, look); got = routes(g, film)
            assert [o[0] for o in got] == [0 if look else film] * 3 + [film], (film, look)     # RAW conversion: as chosen
            assert look or got == routes(s, film), film
        assert got[0][1:3] == routes(s, 0)[0][1:3]
    g.u8(mode, 0)
    print(f"slot {slot}: menu, single shot, bracket name film 0 under a look, RAW conversion the chosen film")

    # 2. Photos. Off: every film as stock. On: every film gives the same block and parameters as film 0.
    r, n = random.Random(8), 0
    for k in range(3):
        base = job(r, 0)
        for film in ALL:
            j = base[:8] + bytes([film]) + base[9:]
            g.u8(mode, 0); assert still(s, j) == still(g, j), (k, film); n += 1
    looks = {}
    for look in (NATURAL, REPRO):
        for k in range(3):
            base = job(r, 0); g.u8(mode, look); ref = still(g, base)
            assert ref[0] == still(s, base)[0], "the block under a look is stock film 0's"
            looks.setdefault(k, []).append(ref[1])
            for film in ALL:
                assert still(g, base[:8] + bytes([film]) + base[9:]) == ref, (look, film); n += 1
            g.u8(mode, 0)
            for film in ALL:                                    # and a stock film afterwards is stock again
                j = base[:8] + bytes([film]) + base[9:]
                assert still(g, j) == still(s, j), film; n += 1
    chroma = lambda o: struct.unpack_from("<4h", o[1], 0x2E8)  # noqa: E731
    g.u8(mode, 0)
    standard, other = (chroma(still(g, base[:8] + bytes([film]) + base[9:])) for film in (0, 1))
    assert standard == chroma(ref) != other and any(standard), (standard, other)   # the test sees the matrix it is about
    print(f"slot {slot}: {n} photo builds, 22 films, chroma matrix under both looks {standard}, film 1 would give {other}")

    # A RAW conversion, from the photo's record through stock's whole builder. The chosen film wins, the next photo has the look.
    rec, n = 0x8350000, 0
    def photo(x, film, kind, look, fill):
        x.put(rec, fill[:0x7680]); x.u8(rec + 0x28, kind); x.u8(rec + 0x8E0, film); x.u8(rec + 0x8CC, 1)
        x.put(0x7FFF0000, bytes(0x8000))
        old = x.r8(BLOCK + 0x142); x.put(BLOCK, bytes(0x314)); x.u8(BLOCK + 0x142, old)      # the last photo's mark stays
        if x is g:
            x.u8(mode, look)
        x.u32(0x7FFF7F00, 0); x.run(0x022B1868, STOP, (rec, BLOCK, JOB, 4, 0), 8_000_000)
        mark = x.r8(BLOCK + 0x142); block = x.get(BLOCK, 0x314)
        x.call(0x021A4298, BLOCK, 4); x.put(OUT, b"\xA5" * SIZE); x.call(0x0218D9A8, OUT, BLOCK)
        table = x.call(0x02199994, BLOCK, 0)
        return mark, block[:0x142] + block[0x143:], x.get(OUT, SIZE), table
    for k in range(2):
        fill = bytes(0x7680) if not k else bytes(r.randrange(2) for _ in range(0x7680))
        g.put(BLOCK, bytes(0x314)); s.put(BLOCK, bytes(0x314))
        for look in (NATURAL, REPRO):
            ref = photo(g, 0, 2, look, fill)
            assert ref[0] == 0 and ref[3] == 1 and ref[2] != photo(s, 0, 2, 0, fill)[2]
            for film in ALL:
                stock = photo(s, film, 6, 0, fill); got = photo(g, film, 6, look, fill)
                assert got[0] == 0x80 and got[1:] == stock[1:], (k, look, film)
                assert photo(g, 0, 2, look, fill) == ref, (k, look, film); n += 1       # same buffer again
                assert photo(g, film, 6, 0, fill) == stock, (k, look, film)              # no look: untouched
    g.u8(mode, 0)
    print(f"slot {slot}: {n} RAW conversions under a look equal stock's in the chosen film")

    # The RAW CONVERSION list itself (group 0x6A5): choose, let stock write the settings, convert, and shoot again.
    CHOICE, GROUP, SETTINGS, PTR = 0x01A45D44, 0x6A5, 0x03B9CAB4, 0x8360000
    CUBE, LOG, rec2, n = mode - 53, mode - 30, 0x8370000, 0
    for x in (s, g):
        x.put(CHOICE, bytes(48)); x.u32(0x03B7B3A4, CHOICE)
    def ask(x, fn, *args):
        x.run(fn, STOP, args, 8_000_000); return x.reg(66)
    def choose(x, value):
        """The row shown afterwards, and the settings Playback hands to the converter."""
        ask(x, 0x0213ED60, GROUP, value); shown = ask(x, 0x021697E4, GROUP)
        x.run(0x04361DC0, STOP, (), 8_000_000); return shown, x.get(SETTINGS, 36)
    gate = lambda value: [ask(g, 0x0215B650, m, GROUP, value) for m in (1, 2, 3)]  # noqa: E731
    films = []
    for value in range(19):
        want = choose(s, value); films.append(want[1][5])
        assert gate(value) == [0, 0, 1] and want[0] == value and choose(g, value) == want, value
    plain = choose(s, 0)[1]
    for value in (NATURAL, REPRO):
        choose(g, 3); saved = g.get(0x01C70000, 0x60000)
        assert gate(value) == [0, 0, 1] and ask(g, 0x02170F44, GROUP, value) == 0
        assert choose(g, value) == (value, plain), hex(value)       # shown as chosen, the standard film for stock
        g.run(0x0215DEBC, STOP, (GROUP, value), 8_000_000)
        assert g.get(0x01C70000, 0x60000) == saved and g.r8(CHOICE + 9) == value   # no saved setting is touched
    def lut(x):
        x.call(0x0219907C, BLOCK, 0, PTR, PTR + 1); off, ident = x.get(PTR, 2)
        assert not off and x.call(0x011D5E14) > ident and x.call(0x011D5DD0, PTR + 4, ident) == 1
        return x.get(x.w32(PTR + 4), 32768)
    def convert(value, look, fill, at=SETTINGS):
        g.u8(mode, look); film = choose(g, value)[1][5]
        g.put(rec2, bytes(0x1000)); g.put(at, g.get(SETTINGS, 36))
        g.reg(3, 0x13); g.reg(12, 0x7FFF7F00); g.reg(66 + 4, rec2); g.reg(66 + 5, at)
        assert not g.lib.uc_emu_start(g.uc, 0x02324060, 0x0232406C, 0, 10000) and g.r8(rec2 + 0x8E0) == film
        return photo(g, film, 6, look, fill)
    def converted(film, fill, out):
        """A photo's parameters as a conversion has them. Stock itself takes a few bytes from another place there."""
        one, two = photo(s, film, 2, 0, fill)[2], photo(s, film, 6, 0, fill)[2]
        own = [i for i in range(SIZE) if one[i] != two[i]]
        assert len(own) < 32 and all(out[i] == one[i] for i in own), own[:8]      # and no look touches those
        out = bytearray(out)
        for i in own:
            out[i] = two[i]
        return bytes(out)
    for k in range(2):
        fill = bytearray(bytes(0x7680) if not k else bytes(r.randrange(2) for _ in range(0x7680))); fill[0x8E0] = 0
        shot, stock = {}, photo(s, 0, 6, 0, fill)
        for look in (NATURAL, REPRO):
            shot[look] = photo(g, 0, 2, look, fill)[2], lut(g)      # what a photo taken with the look gets
        for look, other in ((0, 0), (NATURAL, 0), (REPRO, 0), (0x20, 0), (0, CUBE), (0, LOG)):
            for value in (NATURAL, REPRO):
                if other:
                    g.u8(other, 3)                                  # NATURAL COLOR table, or a log curve, for shooting
                got = convert(value, look, fill); lattice = lut(g)
                assert got[0] == {NATURAL: 0x81, REPRO: 0x82}[value] and got[1] == stock[1] and got[3] == 1
                assert (got[2], lattice) == (converted(0, fill, shot[value][0]), shot[value][1]), (look, other, value); n += 1
                if other:
                    g.u8(other, 0)
                if look == 0x20:
                    continue
                # X RAW STUDIO brings its own settings: a stock film. So does the next conversion to a stock film.
                for row, at in ((value, 0x8380000), (3, SETTINGS)):
                    want = photo(s, films[3] if row == 3 else 0, 6, 0, fill)
                    got = convert(row, look, fill, at)
                    assert got[0] == (0x80 if look else 0) and got[1:] == want[1:], (look, row, hex(at)); n += 1
                convert(value, look, fill)                          # and shooting goes on with its own choice
                if look:
                    assert (photo(g, 0, 2, look, fill)[2], lut(g)) == shot[look]
                else:
                    assert photo(g, 5, 2, 0, fill) == photo(s, 5, 2, 0, fill)
    print(f"slot {slot}: 19 stock rows as stock, NATURAL and NATURAL REPRO chosen in the RAW CONVERSION list, {n} conversions")

    # A recipe and D RANGE PRIORITY's extra levels (area) act on a conversion as on a photo. Neither acts on F-Log or HLG.
    RECIPE, AREA, n, acts = mode - 52, mode + 3, 0, set()
    for k in range(3):
        fill = bytearray(bytes(0x7680) if not k else bytes(r.randrange(2) for _ in range(0x7680))); fill[0x8E0] = 0
        plain = {}
        for recipe, area in ((0, 0), (1, 0), (2, 0), (0, 0x20), (0, 0x21), (2, 0x21)):
            g.u8(RECIPE, recipe); g.u8(AREA, area); key = recipe, area
            for look in (NATURAL, REPRO):
                taken = photo(g, 0, 2, look, fill)[2], lut(g); taken = converted(0, fill, taken[0]), taken[1]
                for shooting in (0, NATURAL, REPRO):
                    got = convert(look, shooting, fill)
                    assert (got[2], lut(g)) == taken, (k, key, hex(look), shooting); n += 1
                acts |= {(look, key)} if taken[0] != plain.setdefault(look, taken[0]) else set()
            want = converted(films[3], fill, photo(g, films[3], 2, 0, fill)[2])
            for shooting in (0, NATURAL, REPRO):
                assert convert(3, shooting, fill)[2] == want, (k, key, "stock film", shooting); n += 1
            acts |= {(3, key)} if want != plain.setdefault(3, want) else set()
    # Recipes act in every build with looks. The extra levels are in the menu, and act, only with the group picture.
    groups = json.loads((card / "manifest.json").read_text())["features"]
    keys = [(1, 0), (2, 0), (2, 0x21)] + ([(0, 0x20), (0, 0x21)] if "picture" in groups else [])
    assert acts == {(row, key) for row in (3, NATURAL, REPRO) for key in keys}, sorted(acts)
    g.u8(RECIPE, 0); g.u8(AREA, 0)
    print(f"slot {slot}: {n} conversions with recipes and D RANGE PRIORITY equal a photo with the same settings")

    # Two photos at once: a conversion and a photo from shooting. Stop either one anywhere, run the other from start to end, go on.
    # Stock alone goes first, as the control: whatever stock itself mixes up is not ours, and must not become more.
    for name in ("alloc", "save", "restore"):
        getattr(lib, f"uc_context_{name}").argtypes = [C.c_void_p, C.c_void_p]
    lib.uc_free.argtypes = [C.c_void_p]
    WORK, SHARED_JOB = 0x0290D2E0, 0x02A1DDA8          # stock's one working table for stills, and its one job structure
    class Task:
        def __init__(self, x, base, stack, kind, film, name=False, shared=False):
            self.x, self.stack, self.kind, self.film, self.name, self.shared = x, stack, kind, film, name, shared
            self.rec, self.block, self.job, self.out, self.ptr = (base + i * 0x10000 for i in range(5))
            self.job = SHARED_JOB if shared else self.job
        def steps(self):
            x = self.x
            x.put(self.rec, fill); x.u8(self.rec + 0x28, self.kind); x.u8(self.rec + 0x8E0, self.film); x.u8(self.rec + 0x8CC, 1)
            x.put(self.block, bytes(0x314)); x.put(self.out, b"\xA5" * SIZE)
            x.put(self.stack - 0x8000, bytes(0x8000)); x.put(self.ptr, bytes(16))
            if not self.shared:
                x.put(self.job, bytes(0x400))
            calls = [(0x022B1868, STOP, (self.rec, self.block, self.job, 4)), (0x021A4298, STOP, (self.block, 4)),
                     (0x0218D9A8, STOP, (self.out, self.block)), (0x0219907C, STOP, (self.block, 0, self.ptr, self.ptr + 1)),
                     (0x02199994, STOP, (self.block, 0))]
            return ([(0x02324060, 0x0232406C, None)] if self.name else []) + calls[:3 if self.shared else 5]
        def go(self, step, count=0):
            """Start one step. Stops after `count` instructions, or at its end when 0. True when it has ended."""
            x, (pc, until, args) = self.x, step
            x.reg(3, 0x13)
            for i in range(13):
                x.reg(66 + i, args[i] if args and i < len(args) else 0)
            x.reg(12, self.stack - 256); x.reg(10, STOP)
            if args is None:
                x.reg(66 + 4, self.rec); x.reg(66 + 5, SETTINGS)
            x.ok(lib.uc_emu_start(x.uc, pc, until, 0, count or 8_000_000)); return x.reg(PC) == until
        def result(self):
            x = self.x; out = x.get(self.out, SIZE)
            if self.shared:                             # what the picture processor is pointed at
                at = struct.unpack_from("<I", out, TABLE_AT)[0]
                assert at in (0, WORK), hex(at)
                return x.get(self.block, 0x314), out, x.get(WORK, 32768) if at else None
            off, ident = x.get(self.ptr, 2)
            table = x.get(x.w32(self.ptr + 8), 32768) if not off and x.call(0x011D5DD0, self.ptr + 8, ident) else None
            return x.get(self.block, 0x314), out, off, table
        def alone(self):
            for step in self.steps():
                assert self.go(step)
            return self.result()
        def lengths(self):
            """More than the instructions of each step, by less than twice."""
            out = []
            for step in self.steps():
                high = 2
                while not self.go(step, high):
                    high *= 2
                out.append(high)
            return out
    def together(outer, inner, at, count):
        """`outer` stops in step `at` after `count` instructions while `inner` runs. None when the step was shorter."""
        x, ctx = outer.x, C.c_void_p()
        for i, step in enumerate(outer.steps()):
            if i != at:
                assert outer.go(step); continue
            if outer.go(step, count):
                return None
            where = x.reg(PC); x.ok(lib.uc_context_alloc(x.uc, C.byref(ctx))); x.ok(lib.uc_context_save(x.uc, ctx))
            between = inner.alone()
            x.ok(lib.uc_context_restore(x.uc, ctx)); lib.uc_free(ctx); assert x.reg(PC) == where
            x.ok(lib.uc_emu_start(x.uc, where, step[1], 0, 8_000_000)); assert x.reg(PC) == step[1]
        return outer.result(), between
    def overlaps(x, value, film, k, shared, tries=12):
        """Counts, and for each result that differs: what, which photo was held, in which step, whose result."""
        pair = (Task(x, 0x8500000, 0x7FFF8000, 6, choose(x, value)[1][5], True, shared), Task(x, 0x8600000, 0x7FFC0000, 2, film, False, shared))
        alone, count, bad = [t.alone() for t in pair], 0, {}
        assert alone == [t.alone() for t in pair]
        for a, b in ((0, 1), (1, 0)):
            for at, length in enumerate(pair[a].lengths()):
                for _ in range(tries):
                    got = together(pair[a], pair[b], at, r.randrange(1, length + 1))
                    if got is None:
                        continue
                    count += 1
                    for t, have in ((a, got[0]), (b, got[1])):
                        for part, (one, two) in enumerate(zip(have, alone[t])):
                            if one != two:
                                key = ("block", "stages", "working table" if shared else "bypass", "table")[part], a, hex(pair[a].steps()[at][0]), t
                                bad[key] = bad.get(key, 0) + 1
        return count, bad, alone
    def with_table(x, film):
        for step in (t := Task(x, 0x8500000, 0x7FFF8000, 2, film)).steps():
            assert t.go(step)
        return struct.unpack_from("<I", x.get(t.out, SIZE), TABLE_AT)[0]
    # Where the parameters point at the working table: the one word a look with a table adds.
    fill = bytes(0x7680); g.u8(mode, NATURAL); t = Task(g, 0x8500000, 0x7FFF8000, 2, 0); seen = t.alone()[1]
    TABLE_AT = seen.index(struct.pack("<I", WORK)); assert not TABLE_AT & 3
    g.u8(mode, 0); tables = [film for film in ALL if with_table(s, film)]
    print(f"slot {slot}: stock films with a table of their own: {tables}")
    # Rows of the conversion list whose film has a table, and shooting films with and without one: stock can mix two tables too.
    rows = [value for value in range(19) if films[value] in tables]; shots = tables[0], tables[-1], 0
    row = next(value for value in rows if films[value] not in shots); assert 0 not in tables and with_table(s, films[row])
    def exposed(x, film, value=None):
        """Instructions from stock's copy into the working table (it ends at 0x021995E0) to the end of the stage builder."""
        t = Task(x, 0x8500000, 0x7FFF8000, 2 if value is None else 6, film if value is None else choose(x, value)[1][5], value is not None, True)
        def rest(count):
            *before, last = t.steps()
            for step in before:
                assert t.go(step)
            # A hook, since an end address inside a block that has already run is passed over.
            reached = []
            def arrive(_uc, _pc, _size, _data):
                if not reached:
                    reached.append(1); lib.uc_emu_stop(x.uc)
            cb, h = CODE_HOOK(arrive), C.c_size_t(); x.keep.append(cb)
            x.ok(lib.uc_hook_add(x.uc, C.byref(h), 4, cb, None, 0x021995E0, 0x021995E0))
            t.go(last)
            assert reached and x.reg(PC) == 0x021995E0, hex(x.reg(PC))
            x.ok(lib.uc_emu_start(x.uc, 0x021995E0, STOP, 0, count)); return x.reg(PC) == STOP
        low, high = 0, 1
        while not rest(high):
            low, high = high, high * 2
        while high - low > 1:
            half = (low + high) // 2
            low, high = (low, half) if rest(half) else (half, high)
        return high
    fill = bytes(0x7680); g.u8(mode, 0)
    window = {"stock photo": exposed(s, tables[0]), "stock conversion": exposed(s, 0, row), "photo": exposed(g, tables[0]), "conversion": exposed(g, 0, row),
              "NATURAL conversion": exposed(g, 0, NATURAL), "NATURAL REPRO conversion": exposed(g, 0, REPRO)}
    print(f"slot {slot}: instructions of the stage builder after the working table is filled: {window}")
    for shared in (False, True):
        kinds = {}
        for x, looks, values in ((s, (0,), (0, 3, row)), (g, (0, NATURAL, REPRO), (0, 3, row, NATURAL, REPRO))):
            total, bad = 0, {}
            for look in looks:
                for value in values:
                    for film in shots:
                        for k in range(2):
                            fill = bytes(r.randrange(2) for _ in range(0x7680))
                            if x is g:
                                g.u8(mode, look)
                            n, new, alone = overlaps(x, value, film, k, shared)
                            assert value < NATURAL or alone[0][-1] is not None
                            total += n
                            for key, times in new.items():
                                bad[key] = bad.get(key, 0) + times
            kinds[x is g] = bad
            print(f"slot {slot}: {'stock job and working table' if shared else 'own job'}, {'this build' if x is g else 'stock alone'}: {total} "
                  f"overlaps of a conversion and a photo from shooting, both orders, differences {bad or 'none'}")
        assert shared or not kinds[True], "photos with their own job must not reach each other"
        assert set(kinds[True]) <= set(kinds[False]), "this build mixes up something that stock keeps apart"
    g.u8(mode, 0); g.put(CHOICE, bytes(48)); convert(0, 0, bytes(0x7680))

    # 3. Live View, all three builders. The same, and movies stay stock.
    n = 0
    for entry in (0x0236A440, 0x0236ABC8, 0x0236DA84):
        for gains in ((512, 700, 800), (512, 1000, 560)):
            for look, movie in ((0, 0), (NATURAL, 0), (REPRO, 0), (NATURAL, 1)):
                for x in (s, g):
                    x.u8(MOVIE, movie)
                g.u8(mode, look)
                for film in ALL:
                    a = live(s, entry, 0 if look and not movie else film, gains)
                    b = live(g, entry, film, gains)
                    d = [hex(i) for i in range(0x314) if a[i] != b[i]]
                    assert not d, (hex(entry), look, movie, film, d[:9]); n += 1
    for x in (s, g):
        x.u8(MOVIE, 0)
    print(f"slot {slot}: {n} Live View builds")

    # 4. The table follows the exact balance and is rebuilt once it has moved 64 of 1024.
    g.u8(mode, NATURAL)
    state = lambda: g.w32(g.sym["g_fsim_pro_state_mode"])  # noqa: E731
    alpha = g.sym["pro_natcolor_wb_alpha_q10"]
    g.put(BLOCK, bytes(0x400)); built, builds, seen = None, 0, 0
    path = [*range(500, 1500, 7), *range(1500, 500, -7)] + [700 + r.randrange(-20, 21) for _ in range(200)]
    for red in path:
        g.put(BLOCK + 0x13C, struct.pack("<3H", 512, red, 900)); now = g.call(alpha, BLOCK)
        old = state(); assert g.call(0x02199994, BLOCK, 0) == 1; new = state()
        want = built is None or abs(now - built) >= 64
        assert (new != old) == want or built is None, (now, built)
        if want:
            built = now; builds += 1
            if builds % 8 == 1:                                 # the table on show equals one built for this balance
                g.call(g.sym["pro_natcolor_build_unity_lut"], 0x8400000, 0, built)
                g.u32(0x8410000, 0); assert g.call(0x011D5DD0, 0x8410000, 4) == 1
                assert g.get(g.w32(0x8410000), 32768) == g.get(0x8400000, 32768); seen += 1
        assert (new >> 16, new >> 4 & 15, new & 15) == (built, 6, 1)
    # Another task is rebuilding: keep the table of this look, never fall back for one picture.
    lock = g.sym["g_fsim_pro_lock"]
    g.put(BLOCK + 0x13C, struct.pack("<3H", 512, 900 if built < 500 else 400, 900)); g.u32(lock, 1)
    old = state(); assert g.call(0x02199994, BLOCK, 0) == 1 and state() == old
    g.u8(mode, REPRO); assert g.call(0x02199994, BLOCK, 0) == 0; g.u32(lock, 0)
    print(f"slot {slot}: {len(path)} balances, {builds} tables, {seen} compared")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("card", type=Path)
    for name in ("--stock-ram", "--cfgdata", "--lib"):
        p.add_argument(name, type=Path, required=True)
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as work:
        lib = library(a.lib, work)
        for slot in "ab":
            run(lib, a.stock_ram.read_bytes(), a.cfgdata.read_bytes(), a.card, slot)
    print("PASS")


if __name__ == "__main__":
    main()
