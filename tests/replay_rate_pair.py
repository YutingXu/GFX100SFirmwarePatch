# SPDX-License-Identifier: GPL-2.0-only
"""The movie rate, which stock keeps twice. Stock 2.13 code with stock's own store, both payload slots.

  python3 tests/replay_rate_pair.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN [--slot a]

Menu groups 0x408 and 0x409, settings bytes +0x6E and +0x6F. On a camera, 23 Dec 2026: 4K 16:9 at 29.97p, cursor over
3840 x 2880 to 2880 x 2160, OK. The bytes were 4 and 1, and the clip could not be ended.
  walks   from every stock size and rate over the 4:3 rows, left by another row, by BACK, or by a stock size: both bytes and
          both groups are the pair that belongs there, never one of each
  clip    stock's own two tests, 0x02333650 (last picture of the clip) and 0x02333154 (last picture of a one-second buffer),
          picture by picture: with 4 and 1 the clip can end inside a buffer, which is what stock then waits for; with equal
          rates and with every high-speed pair it cannot
No clip is recorded here: the emulated camera has no H.265 recording."""
import argparse
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests import replay_menu_cancel as rm  # noqa: E402
from tests.isp_guest import STOP, library  # noqa: E402
from tests.kit_table import open_rows  # noqa: E402
from tests.replay_movie_choice import LISTS, RATE, RATES, SIZE, SIZES, UI, Movie, kept_rate  # noqa: E402

PLAY, READ, VALUE = 0x409, 0x01021470, 0x01023538
HS_ROWS = 0x015875F8
REC, INNER = 0x04C00000, 0x04C10000                # a recorder and the block it points to, free memory of this guest
LAST_PICTURE, BUFFER_FULL, PICTURES = 0x02333650, 0x02333154, 0x0233CECC


class Pair(Movie):
    def both(self):
        """The two bytes, then what stock remembers in the two groups."""
        return (self.g.r8(UI + 0x6E), self.g.r8(UI + 0x6F)), tuple(self.g.run(READ, STOP, (k, 0), 2_000_000) for k in (RATE, PLAY))

    def high_speed(self):
        """Every pair of rates that stock's high-speed list can set, as settings bytes."""
        rows = [self.g.get(HS_ROWS + 3 * i, 3) for i in range(12)]
        turn = lambda group, v: self.g.run(VALUE, STOP, (group, v, 1, 3), 2_000_000) & 255
        return sorted({(turn(0x414, a), turn(0x415, b)) for on, a, b in rows if on == 1 and a >= 2})


def walks(m, gates):
    wrong, count = [], 0

    def check(what, pair, kept):
        nonlocal count
        count += 1; got = m.both()
        if got != (pair, kept): wrong.append(f"{what}: bytes {got[0]} groups {got[1]}, wanted {pair} {kept}")

    starts = [(s, r) for s in (0, 1, 2, 3) for r in range(6) if s >= 2 or r < 4]
    m.start(0, 0); low = m.both()[1]                    # the groups have a numbering of their own: 50p is 5 there, 59.94p is 6
    for size, rate in starts:
        name = f"{SIZES[size]} {RATES[rate]}"
        m.start(size, rate); pair, kept = m.both(); count += 1
        if pair != (rate + 1,) * 2 or kept[0] != kept[1]: wrong.append(f"{name}: stock itself gives {pair} {kept}")
        for first in gates:
            # The camera's walk: open the size list, over one 4:3 row to the other, on to the rate list, OK. The cursor stays on its rate.
            for then in [v for v in gates if v != first]:
                m.start(size, rate); m.at(LISTS[SIZE], rm.RIGHT); m.ask(SIZE); m.store(SIZE, size)
                m.choose(SIZE, first); m.choose(SIZE, then)
                shown = kept_rate(then, rate)
                want = (shown + 1,) * 2
                stored = low if then == 0x20 and shown != rate else kept          # 3840 x 2880 has put 23.98p in its place
                m.at(LISTS[RATE], rm.RIGHT); m.ask(RATE)
                check(f"{name}, over {SIZES[first]} to {SIZES[then]}", want, stored)
                for last in (0, 1, 2, 3):
                    m.start(size, rate); m.choose(SIZE, first); m.choose(SIZE, then); m.choose(SIZE, last)
                    now = rate if last >= 2 else {4: 2, 5: 3}.get(rate, rate)
                    check(f"{name}, over {SIZES[first]} and {SIZES[then]} to {SIZES[last]}", (now + 1,) * 2, kept)
            for last in (0, 1, 2, 3):
                m.start(size, rate); m.choose(SIZE, first); m.choose(SIZE, last)
                now = rate if last >= 2 else {4: 2, 5: 3}.get(rate, rate)
                check(f"{name}, over {SIZES[first]} to {SIZES[last]}", (now + 1,) * 2, kept)
            # BACK. Stock takes its own two groups and bytes back, ours has to remember the same pair for the next step.
            m.start(size, rate); m.at(rm.MOVIE_SET, rm.OK); m.ask(SIZE); was = m.stock()
            for row in (first, *[v for v in gates if v != first]): m.choose(SIZE, row)
            m.stock_back(was); m.at(rm.MOVIE_SET, rm.BACK); m.ask(0x404); check(f"{name}, {SIZES[first]} marked, BACK", pair, kept)
            m.start(size, rate); m.choose(SIZE, first); m.at(rm.MOVIE_SET, rm.OK); m.ask(SIZE); was, on = m.stock(), m.both()
            m.choose(SIZE, 2); m.stock_back(was); m.at(rm.MOVIE_SET, rm.BACK); m.ask(0x404); check(f"{name}, {SIZES[first]}, Full HD marked, BACK", *on)
            m.choose(SIZE, 2); check(f"{name}, {SIZES[first]}, Full HD marked, BACK, then Full HD", (rate + 1,) * 2, kept)
    return wrong, count


def clip(m):
    """Stock's own code, picture by picture. 0x7A00 is the picture in the clip, 0x7A0C in the file, +0xAC4 of the inner block where a stop
    asked the clip to end. Nothing of ours runs."""
    wrong, count, g = [], 0, m.g
    g.put(REC, bytes(0x8000)); g.put(INNER, bytes(0x1000)); g.u32(REC + 0x7670, INNER)

    def ends(rec, play, stop):
        g.u8(REC + 0x8E2, rec); g.u8(REC + 0x8E3, play); g.u32(INNER + 0xAC4, stop)
        for n in range(stop + 200):
            g.u32(REC + 0x7A00, n); g.u32(REC + 0x7A0C, n)
            if g.run(LAST_PICTURE, STOP, (REC,), 1000) & 255: return n + 1, g.run(BUFFER_FULL, STOP, (REC,), 1000) & 255
        raise AssertionError("the clip never ends")
    # The camera's clip: 330 pictures, 330 = 13 x 24 + 18.
    for (rec, play), want in (((4, 1), (330, 0)), ((4, 4), (330, 1)), ((1, 1), (336, 1))):
        got = ends(rec, play, 330); count += 1
        if got != want: wrong.append(f"stop at picture 330 with {rec} and {play}: {got}, wanted {want}")
    # Which pairs can end inside a buffer at all, over 24 seconds of stops.
    hang = {}
    for pair in [(a, b) for a in range(1, 7) for b in range(1, 7)] + m.high_speed():
        one = g.run(PICTURES, STOP, (pair[0],), 100)
        hang[pair] = sum(not ends(*pair, one * s)[1] for s in range(1, 25)); count += 1
    for (a, b), n in hang.items():
        if n and (a == b or a > 6): wrong.append(f"a pair stock makes itself can hang: {a} {b}")
    assert hang[4, 1] == 18, hang[4, 1]                                           # 29.97 with 23.98: only every 4th second ends well
    return wrong, count, sorted(k for k, n in hang.items() if n)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("card", type=Path); p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True); p.add_argument("--lib", type=Path, required=True)
    p.add_argument("--slot", default="ab")
    a = p.parse_args(); ram, cfg, bad = a.stock_ram.read_bytes(), a.cfgdata.read_bytes(), 0
    rows = open_rows(a.card); gates = [v for v in (0x20, 0x21) if v in rows]
    with tempfile.TemporaryDirectory() as work:
        lib, regions = library(a.lib, work), rm.tables(ram, a.card)
        for slot in a.slot:
            m = Pair(lib, ram, cfg, a.card, slot, regions)
            wrong, count = walks(m, gates)
            last, k, hang = clip(m); wrong += last
            want = 20 * (1 + len(gates) * (4 + 3) + (10 if len(gates) == 2 else 0)), 3 + 36 + len(m.high_speed())
            if (count, k) != want: wrong.append(f"ran {count, k}, expected {want}")
            for w in wrong[:40]: print(f"slot {slot} WRONG {w}")
            print(f"slot {slot}: {count} walks, {k} clip ends, {len(wrong)} wrong. High speed {m.high_speed()}. "
                  f"Pairs that can end inside a buffer: {hang}", flush=True)
            bad += len(wrong)
    print("PASS" if not bad else f"FAIL {bad}")
    sys.exit(bad != 0)


if __name__ == "__main__":
    main()
