# SPDX-License-Identifier: GPL-2.0-only
"""Choosing a movie size, rate and MJPEG in the menu, with stock's own store. Stock 2.13 code, both payload slots.

  python3 tests/replay_movie_choice.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN [--table] [--slot a]

Every cursor step asks the gate and stores its row, as recorded in the running menu. Nothing writes the settings block
but stock: it keeps the rate as the list value + 1 (0x0115C0A0), and a test that writes the byte itself cannot see
a mix-up of the two. From every stock size and rate, by every size and rate of ours:
  the menu names what was chosen, the camera's block selects the table that belongs to it, and a rate a size does not
  have changes nothing. The record check compares the same two blocks."""
import argparse
import re
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests import replay_menu_cancel as rm  # noqa: E402
from tests.kit_table import open_rows  # noqa: E402
from tests.isp_guest import STOP, library  # noqa: E402

SIZE, RATE, FORMAT, FOLD, UI, RUN, OURS = 0x406, 0x408, 0x40D, 0x60, rm.UI, 0x02D64EC0, 0x89E100
PRED, STUB = 0x02170F44, rm.STUB + 4     # STUB + 4 is bx lr
BITS = 0x40B
LISTS = {SIZE: 0x0154F510, RATE: 0x0154F2F8, BITS: 0x0154F150, FORMAT: 0x0154EFF8}
SIZES = {0: "UHD 16:9", 1: "4K 17:9", 2: "FHD 16:9", 3: "FHD 17:9", 0x21: "2880 x 2160", 0x20: "3840 x 2880"}
RATES = {0: "23.98", 1: "24", 2: "25", 3: "29.97", 4: "50", 5: "59.94", 0x20: "75"}
KINDS = {0: "stock", 1: "2880 x 2160", 2: "75p", 3: "3840 x 2880"}
HEADER = (Path(__file__).resolve().parents[1] / "payload/src/pro_gate_table.h").read_text()
UHD_RATES, FULL_RATES = (tuple(range(int(re.search(n + r" = (\d)", HEADER)[1]) + 1)) for n in ("PRO_GATE_43_LAST", "PRO_GATE_FULL_LAST"))


class Movie(rm.Menu):
    r_mode = 0

    def start(self, size, rate):
        """A stock setting, with nothing of ours chosen."""
        if self.r_mode != 44: self.mode(44); self.r_mode = 44
        self.shown = []
        self.g.put(OURS, bytes(4))
        if self.formats(): self.at(LISTS[FORMAT], rm.OK); self.store(FORMAT, 1)      # a stock format turns MJPEG and RAW off
        self.at(LISTS[SIZE], rm.OK); self.store(SIZE, size); self.at(LISTS[RATE], rm.OK); self.store(RATE, rate)
        self.g.put(OURS, bytes(4))
        assert self.says() == (size, rate), ("stock start", SIZES[size], RATES[rate], self.says())

    def formats(self):
        """Our choices in FILE FORMAT, as settings: 7 is MJPEG, 8 and up RAW."""
        at, i, found = self.g.w32(LISTS[FORMAT] + 20), 0, []
        while (v := self.g.w32(at + 8 * i)) < 0x1000: i += 1; found += [v - FOLD] * (v > FOLD)
        return found

    def open_row(self, group, value): return self.can(group, value)

    def choose(self, group, value):
        """The cursor lands on the row. A row that is not open is passed over."""
        self.at(LISTS[group], rm.DOWN)
        if not self.can(group, value): return False
        self.store(group, value)
        return True

    def says(self): return self.ask(SIZE), self.ask(RATE)

    def table(self):
        """What the running camera loads: stock copies the menu block to its own."""
        self.g.put(RUN, self.g.get(UI, 0x5D8))
        got = [self.g.run(self.g.sym["pro_gate_selected"], STOP, (b,), 100_000) for b in (UI, RUN)]
        assert got[0] == got[1]
        return got[0]


def kept_rate(row, rate):
    """The rate of a 4:3 row chosen from this one. 2880 x 2160 takes the one stock shows for UHD: 25p for 50p, 29.97p for 59.94p."""
    if row == 0x20: return rate if rate in FULL_RATES else FULL_RATES[0]
    return {4: 2, 5: 3}.get(rate, rate)


def expect(size, rate):
    if size == 0x21: return 1 if rate in UHD_RATES else None
    if size == 0x20: return 3 if rate in FULL_RATES else None
    return 2 if rate == 0x20 else 0


def run(m, gates, fast, mjpeg):
    wrong, count = [], 0

    def check(what, size, rate, kind):
        nonlocal count
        got = (*m.says(), m.table()); count += 1
        two = m.g.r8(UI + 0x6E), m.g.r8(UI + 0x6F)             # stock's two rates. See tests/replay_rate_pair.py
        if two[0] != two[1]: wrong.append(f"{what}: stock's two rates are {two}")
        if got != (size, rate, kind):
            wrong.append("%s: menu says %s %s, table %s" % (what, SIZES.get(got[0], got[0]), RATES.get(got[1], got[1]), KINDS.get(got[2], got[2])))

    starts = [(s, r) for s in (0, 1, 2, 3) for r in range(6) if s >= 2 or r < 4]
    m.stored = {}
    for size, rate in starts:
        m.start(size, rate); m.stored[rate] = m.g.r8(UI + 0x6E)
        check(f"{SIZES[size]} {RATES[rate]}", size, rate, 0)
    # From every stock setting to a size of ours, then every rate.
    for row in gates:
        allowed = FULL_RATES if row == 0x20 else UHD_RATES
        for size, rate in starts:
            m.start(size, rate); name = f"{SIZES[size]} {RATES[rate]}, {SIZES[row]}"
            assert m.choose(SIZE, row), name
            kept = kept_rate(row, rate)
            check(name, row, kept, expect(row, kept))
            for new in range(6):
                m.start(size, rate); m.choose(SIZE, row); took = m.choose(RATE, new)
                if took != (new in allowed): wrong.append(f"{name}: row {RATES[new]} is {'open' if took else 'closed'}")
                now = new if new in allowed else kept
                check(f"{name}, {RATES[new]}", row, now, expect(row, now))
        # The cursor passes every rate, both ways round, as from 29.97 up to 23.98 on the camera.
        for walk in ((2, 1, 0), (0x20, 5, 4, 3, 2, 1, 0), (4, 5, 0x20, 0), (0, 1), (2, 3), (4, 3, 2)):
            for size, rate in starts:
                m.start(size, rate); m.choose(SIZE, row); now = m.says()[1]; m_rate = kept_rate(row, rate)
                if now != m_rate: wrong.append(f"{SIZES[size]} {RATES[rate]}, {SIZES[row]}: rate {now}")
                now = m_rate
                for new in walk:
                    m.choose(RATE, new); now = new if new in allowed else now
                check(f"{SIZES[size]} {RATES[rate]}, {SIZES[row]}, rates {[RATES[x] for x in walk]}", row, now, expect(row, now))
        # One row of ours and back again: stock's own rate is as it was.
        for size, rate in starts:
            m.start(size, rate); m.choose(SIZE, row); m.choose(SIZE, size); check(f"{SIZES[size]} {RATES[rate]}, {SIZES[row]} and back", size, rate, 0)
        # And away from it again: every stock size, with every rate free.
        for size in (0, 1, 2, 3):
            m.start(0, 0); m.choose(SIZE, row); m.choose(SIZE, size); check(f"{SIZES[row]} 23.98, back to {SIZES[size]}", size, 0, 0)
            for new in range(6 if size >= 2 else 4):
                if not m.choose(RATE, new): wrong.append(f"after {SIZES[row]}, {SIZES[size]}: {RATES[new]} is closed")
                check(f"after {SIZES[row]}, {SIZES[size]}, {RATES[new]}", size, new, 0)
    # BACK in the size and the rate list brings the old choice back, with its table.
    for row in gates:
        allowed = FULL_RATES if row == 0x20 else UHD_RATES
        for rate in allowed:
            for group, new in ((SIZE, 0), (SIZE, 2), (RATE, allowed[0] if rate else allowed[-1])):
                m.start(0, rate); m.choose(SIZE, row); m.at(rm.MOVIE_SET, rm.OK); m.ask(group)
                was = m.stock(); m.choose(group, new); m.stock_back(was); m.at(rm.MOVIE_SET, rm.BACK); m.ask(0x404)
                check(f"{SIZES[row]} {RATES[rate]}, {(SIZES if group == SIZE else RATES)[new]}, BACK", row, rate, expect(row, rate))
    if fast:
        for rate in range(6):
            m.start(2, rate); was = m.stock(); m.at(rm.MOVIE_SET, rm.OK); m.ask(RATE)
            assert m.choose(RATE, 0x20); check(f"FHD 16:9 {RATES[rate]}, 75", 2, 0x20, 2)
            if m.g.r8(UI + 0x6E) != m.stored[5]: wrong.append(f"FHD {RATES[rate]}, 75: stock's rate is {m.g.r8(UI + 0x6E)}, not that of 59.94")
            m.stock_back(was); m.at(rm.MOVIE_SET, rm.BACK); m.ask(0x404); check(f"FHD 16:9 {RATES[rate]}, 75, BACK", 2, rate, 0)
            for new in range(6):
                m.start(2, rate); m.choose(RATE, 0x20); m.choose(RATE, new); check(f"FHD 16:9 {RATES[rate]}, 75, {RATES[new]}", 2, new, 0)
            for row in gates:
                m.start(2, rate); m.choose(RATE, 0x20); m.choose(SIZE, row); now = 0 if row == 0x20 else UHD_RATES[-1]
                check(f"FHD 16:9 75, {SIZES[row]}", row, now, expect(row, now))
            m.start(2, rate); m.choose(RATE, 0x20); m.at(rm.MOVIE_SET, rm.OK); m.ask(RATE)
            was = m.stock(); m.choose(RATE, 0); m.stock_back(was); m.at(rm.MOVIE_SET, rm.BACK); m.ask(0x404)
            check(f"FHD 16:9 75, 23.98, BACK (from {RATES[rate]})", 2, 0x20, 2)
        for size in (0, 1, 3):
            m.start(size, 1)
            if m.choose(RATE, 0x20): wrong.append(f"{SIZES[size]}: 75p is open")
    if mjpeg:
        for size, rate in starts:
            m.start(size, rate); m.at(LISTS[FORMAT], rm.DOWN); count += 1
            if m.can(FORMAT, FOLD + 7) != (size == 2 and rate <= 3): wrong.append(f"MJPEG in {SIZES[size]} {RATES[rate]}: {'open' if m.can(FORMAT, FOLD + 7) else 'closed'}")
    return wrong, count


def opened_again(m, fast, modes):
    """Stock stores the size in use once more when the size list opens (seen with real keys). 75p, MJPEG and RAW have to
    stay then, and go when the size changes, also if it comes back."""
    wrong, count, seen = [], 0, set()
    mode = lambda: m.g.r8(m.state + 20 + rm.RECORD)
    for size, rate in [(s, r) for s in (0, 1, 2, 3) for r in range(6) if s >= 2 or r < 4]:
        for group, row in [(RATE, 0x20)] * fast + [(FORMAT, FOLD + v) for v in modes]:
            def begin():
                m.start(size, rate)
                if group == RATE: return m.choose(RATE, row)
                m.at(LISTS[FORMAT], rm.DOWN)
                return m.can(FORMAT, row) and (m.store(FORMAT, row) or 1)
            now = lambda: (*m.says(), m.table(), mode())
            if not begin(): continue
            was, name = now(), f"{SIZES[size]} {RATES[rate]}, {group:#x} row {row:#x}"; seen.add((group, row)); count += 3
            if (was[1] if group == RATE else was[3] + FOLD) != row: wrong.append(f"{name}: not chosen {was}")
            m.at(LISTS[SIZE], 0x3C); m.ask(SIZE); m.store(SIZE, size)
            if now() != was: wrong.append(f"{name}: {was} is {now()} after the size list opened")
            m.choose(SIZE, (size + 2) % 4); m.choose(SIZE, size)
            if m.says()[1] == 0x20 or m.table() or mode(): wrong.append(f"{name}: still {now()} after another size and back")
            begin(); m.choose(SIZE, size ^ 1)
            if m.says()[1] == 0x20 or m.table() or mode(): wrong.append(f"{name}: still {now()} in {SIZES[size ^ 1]}")
    assert len(seen) == fast + len(modes), ("never chosen", seen)
    return wrong, count


def closed(m, rows):
    """Rows of ours this kit does not open: hidden, refused, and a value of theirs left in memory is stock's own choice."""
    wrong, count, g = [], 0, m.g; asked = []
    g.jump(0x020BD550, lambda *_: (asked.append(1), (STUB, 0))[1])
    for size, rate in [(s, r) for s in (0, 1, 2, 3) for r in range(6) if s >= 2 or r < 4]:
        name = f"{SIZES[size]} {RATES[rate]}"
        for group, row in rows:
            m.start(size, rate); m.at(LISTS[group], rm.DOWN); count += 1
            pred = g.run(PRED, STOP, (group, row), 8_000_000)
            if pred != 3: wrong.append(f"{name}: row {row:#x} of {group:#x} is not hidden ({pred})")
            if any(g.run(rm.GATE, STOP, (k, group, row), 8_000_000) for k in (1, 2, 3)): wrong.append(f"{name}: row {row:#x} is open")
            m.store(group, row)
            if (*m.says(), m.table()) != (size, rate, 0) or g.get(OURS, 4)[1:3] != bytes(2): wrong.append(f"{name}: row {row:#x} was stored")
        for left in (bytes((row, 0) if group == SIZE else (0, row)) for group, row in rows):
            m.start(size, rate); g.put(OURS + 1, left); count += 1
            if (*m.says(), m.table()) != (size, rate, 0): wrong.append(f"{name}, {left.hex()} left in memory: {m.says()} table {m.table()}")
            for new in range(4):
                if not m.choose(RATE, new): wrong.append(f"{name}, {left.hex()} left: {RATES[new]} is closed")
            for new in (1, 2, 0):
                m.choose(SIZE, new)
                if m.says()[0] != new or m.table(): wrong.append(f"{name}, {left.hex()} left: {SIZES[new]} cannot be chosen")
            if g.get(OURS, 4)[1:3] != bytes(2): wrong.append(f"{name}: {left.hex()} still there after a choice")
    if asked: wrong.append(f"{len(asked)} live view restarts of ours")
    return wrong, count


def answers(m):
    """Our movie rows answer the gate as the stock row they stand on. Stock waits for the live view restart it asks for
    after 1 for mode 3, and only that makes RIGHT and OK work when the list opens on the row in use."""
    wrong, count, g = [], 0, m.g
    for size, rate in ((0, 0), (0, 3), (1, 1), (2, 3), (2, 5), (3, 5)):
        m.start(size, rate)
        for group, base in ((SIZE, 0), (RATE, 5), (BITS, 0)):
            m.at(LISTS[group], rm.DOWN)
            for row in [v for v in rm.values(m, LISTS[group], group) if v >= 0x20]:
                got, want = ([g.run(rm.GATE, STOP, (k, group, v), 8_000_000) for k in (1, 2, 3)] for v in (row, base)); count += 1
                if got != want: wrong.append(f"{SIZES[size]} {RATES[rate]}: row {row:#x} of {group:#x} answers {got}, stock {want}")
    return wrong, count


def combos(m, gates, fast):
    """Every size with every rate, chosen from UHD 29.97."""
    out = []
    for size in (0, 1, 2, 3, *gates):
        line = []
        for rate in (0, 1, 2, 3, 4, 5, *((0x20,) if fast else ())):
            m.start(0, 3); m.choose(SIZE, size); took = m.choose(RATE, rate)
            if size < 2 and 3 < rate < 6:              # stock's own matter, and this guest lacks what closes the row
                line.append("stock"); continue
            line.append("yes" if took and m.says() == (size, rate) and m.table() == expect(size, rate) else "-" if not took else "WRONG")
        out.append("%-12s %s" % (SIZES[size], " ".join("%-6s" % x for x in line)))
    return ["%-12s %s" % ("", " ".join("%-6s" % x for x in RATES.values())), *out]


def expected(rows, kit):
    """How many choices the parts above have to make, from the kit's groups alone. A part that drops cases does not reach it."""
    gates, fast, shut = len(rows & {0x20, 0x21}), 75 in rows, 3 - len(rows)
    n = 20 + sum(20 * 7 + 20 * 6 + 20 + 24 + 3 * len(r) for row, r in ((0x20, FULL_RATES), (0x21, UHD_RATES)) if row in rows)     # run()
    n += 6 * (9 + gates) * fast + 20 * ("mjpeg" in kit)
    n += 40 * shut                                                                                                          # closed()
    n += (6 * gates + 2 * fast + 3 * 5 + 3 * (5 if "movie_buffers" in kit else 3)) * bool(rows)                                                                # answers()
    return n + 18 * fast + 12 * ("mjpeg" in kit) + 3 * 11 * ("movie_raw" in kit)                                                 # opened_again()


def main():
    p = argparse.ArgumentParser()
    p.add_argument("card", type=Path); p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True); p.add_argument("--lib", type=Path, required=True)
    p.add_argument("--table", action="store_true"); p.add_argument("--slot", default="ab")
    a = p.parse_args(); ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes(); bad = 0
    import json
    kit = set(json.loads((a.card / "manifest.json").read_text())["features"])
    rows = open_rows(a.card); gates = [v for v in (0x21, 0x20) if v in rows]
    want, ran = expected(rows, kit) * len(a.slot), 0
    shut = [(group, row) for group, row, key in ((SIZE, 0x20, 0x20), (SIZE, 0x21, 0x21), (RATE, 0x20, 75)) if key not in rows]
    with tempfile.TemporaryDirectory() as work:
        lib, regions = library(a.lib, work), rm.tables(ram, a.card)
        for slot in a.slot:
            m = Movie(lib, ram, cfg, a.card, slot, regions)
            if a.table:
                print(f"slot {slot}"); print("\n".join(combos(m, gates, 75 in rows))); continue
            assert bool(m.formats()) == bool(kit & {"mjpeg", "movie_raw"}), "MJPEG and RAW in FILE FORMAT"
            wrong, count = run(m, gates, 75 in rows, "mjpeg" in kit)
            modes = [7] * ("mjpeg" in kit) + [8, 9, 10] * ("movie_raw" in kit)
            for more in ([lambda: answers(m)] if rows else []) + ([lambda: closed(m, shut)] if shut else []) + (
                    [lambda: opened_again(m, 75 in rows, modes)] if 75 in rows or modes else []):
                wrong, count = (a + b for a, b in zip((wrong, count), more()))
            for w in wrong[:12]: print(f"slot {slot} WRONG {w}")
            print(f"slot {slot}: {count} choices, {len(wrong)} wrong. Stock stores {[m.stored[r] for r in range(6)]} for the rates 0 to 5", flush=True)
            bad += len(wrong); ran += count
    if a.table: return
    print(f"expected {want}, run {ran}", flush=True)
    if bad or ran != want: sys.exit(1)


if __name__ == "__main__":
    main()
