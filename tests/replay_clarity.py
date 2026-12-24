"""Replay CLARITY SPEED on both packaged slots, with the stock 2.13 pool allocator and gates.

  python3 tests/replay_clarity.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

One photo goes through the stock memory table for stages 89 to 102. At each step the stock
"may the next shot start" function answers, with and without the option. Then two photos are put at
every pair of stages: no third shot may start until the first one's job is done. Locks and waits are
modelled. The allocator, its tables, both gates and the drive-mode test are stock code.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import ctypes as C
import hashlib
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library  # noqa: E402

CONTROL, PHOTO, CTX = 0x038E6D20, 0x1478, 0x8060000
PHOTOS, STRIDE = 0x8000000, 0x7680
SCHEDULED, DONE, EVENTS = 0xA8B4, 0xA8D4, 0xA8A8
REVIEW_READY = 199


class Camera:
    def __init__(self, g):
        self.g = g
        g.on(0x012B6834, lambda *_: 0)                      # take lock
        g.on(0x012B6884, lambda *_: 0)                      # release lock
        g.on(0x0119E224, lambda *_: 0)                      # debug print
        g.on(0x025B4614, lambda *_: 0)                      # card and drive busy
        g.on(0x022CBB24, lambda *_: 0)                      # special review modes
        g.on(0x022DA664, lambda *_: 1)                      # other stock limits say yes
        g.on(0x022C7D3C, lambda *_: self.drive)             # 0 = single, else continuous
        g.on(0x012DCA44, lambda *_: 0x1000000)              # room for the next compressed file
        g.on(0x022922F4, self.waited)                       # a worker would sleep here
        self.drive, self.waits = 0, 0
        g.u32(0x038EBD20 + 0x898, PHOTOS)

    def waited(self, *_):
        self.waits += 1
        self.g.lib.uc_emu_stop(self.g.uc)
        return 0

    def photo(self, n, clarity, single=True):
        g, at = self.g, PHOTOS + n * STRIDE
        g.put(at, bytes(STRIDE))
        g.call(0x022939E0, at + 0x2C, 4)                    # stock memory owner record, as at 0x022CB2BC
        assert g.w32(at + 0x2C) & 0xFFFF
        g.u8(at + 0x5E6A, clarity)
        flags = CONTROL + n * PHOTO
        for f in (SCHEDULED, DONE, EVENTS):
            g.put(flags + f, bytes(32))
        if clarity and single:
            self.flag(n, EVENTS, 25)
        ctx = CTX + n * 0x100
        g.put(ctx, bytes(0x100)); g.u32(ctx, at)
        return n

    def flag(self, n, base, bit):
        a = CONTROL + n * PHOTO + base + bit // 32 * 4
        self.g.u32(a, self.g.w32(a) | 1 << bit % 32)

    def stage(self, n, op, end): assert self.g.call(0x022F3EA0, CTX + n * 0x100, op, end) == 1
    def free(self): return self.g.call(0x0229347C, 83, 4, 0)
    def may_shoot(self, n): return self.g.call(0x022EBA20, n)


def timeline(c, drive, clarity=3, ahead=None):
    """Answers over one photo's life. `ahead` is an unfinished JPEG from the photo before."""
    c.drive = drive
    c.g.call(0x022912A4, 0)                                 # still pools, empty
    if ahead is not None:
        c.photo(ahead, clarity)
        for op in range(89, 103):
            c.stage(ahead, op, 0); c.stage(ahead, op, 2)
    n = c.photo(2, clarity, drive == 0)
    out = [("taken", c.free(), c.may_shoot(n))]
    if clarity:
        for op in range(89, 103):
            c.stage(n, op, 0)
            out.append((op, c.free(), c.may_shoot(n)))
            c.stage(n, op, 2)
        c.flag(n, DONE, REVIEW_READY)
        out.append(("review", c.free(), c.may_shoot(n)))
        for p in (n,) if ahead is None else (n, ahead):
            c.g.call(0x022F3E68, CTX + p * 0x100, 83, 20)   # JPEG made
        assert c.free() == 93 and not c.waits, "a block leaked, or a job had to wait"
    return out


def need(stage):
    """Free blocks AHEAD asks for: another job must not fit into what is missing."""
    return 50 if stage == "review" else 34 if stage < 97 else 31


def third_shot(new):
    """The newest photo is at stage `b`, the one before at `a`. May a third be taken?"""
    seen = {}
    for a in range(89, 103):
        for b in range(88, 103):                            # 88: the newest photo's job has not begun
            c = new()
            for n, last in ((1, a), (2, b)):
                c.photo(n, 3)
                for op in range(89, last + 1):
                    waits = c.waits
                    try: c.stage(n, op, 0)
                    except RuntimeError:
                        if c.waits == waits: raise
                        break                               # it sleeps until the first job is done
                    if op < last: c.stage(n, op, 2)
                else: continue
                break
            else:
                seen[a, b] = c.free(), c.may_shoot(2)
            c.g.lib.uc_close(c.g.uc)
    return seen


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    assert hashlib.sha256(ram).hexdigest() == "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    cases = [(drive, clarity, ahead) for drive in (0, 1) for clarity in (0, 3, 0xFB) for ahead in (None, 1)
             if clarity or ahead is None]
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        lib.uc_close.argtypes = [C.c_void_p]
        stock = Camera(Guest(lib, ram, cfg))
        want = [timeline(stock, *case) for case in cases]
        held = [s for s, _, y in want[cases.index((0, 3, None))] if not y]
        print("stock, single shot: no next shot during", *held)
        for slot in "ab":
            c = Camera(Guest(lib, ram, cfg, a.card, slot))
            val = c.g.sym["gfx_pro_native_menus_get_val"]
            c.g.call(val, 0)
            saved = c.g.sym["g_pro_menu_state"] + 20 + 8
            assert c.g.r8(saved) == 0, "the card must start with OFF"
            if c.g.get(0x022DD164, 4) == bytes.fromhex("30482de9"):
                assert c.g.get(0x022EBC30, 4) == bytes.fromhex("be9900eb")
                c.g.run(0x0215DEBC, 0x7FF00000, (0x7DD, 1))
                assert c.g.call(val, 8) == 0
                for old in (1, 2, 3):
                    c.g.u8(saved, old)
                    assert c.g.call(val, 8) == 0
                    assert [timeline(c, *case) for case in cases] == want
                print(f"slot {slot}: CLARITY SPEED is not in this build. Every saved value reads as OFF, both calls are stock.")
                continue
            for old in (1, 2):                              # FAST and AHEAD as older builds saved them
                c.g.u8(saved, old)
                assert c.g.call(val, 8) == 0, "a value kept from an older build must read as OFF"
                assert [timeline(c, *case) for case in cases] == want
            for v in (0, 1):
                c.g.run(0x0215DEBC, 0x7FF00000, (0x7DD, v))
                assert c.g.call(val, 8) == v
                got = [timeline(c, *case) for case in cases]
                if not v:
                    assert got == want, "OFF must not change the gates"
                    continue
                for case, new, old in zip(cases, got, want):
                    drive, clarity, ahead = case
                    assert all(y or not x for (*_, y), (*_, x) in zip(new, old)), "never stricter than stock"
                    if not clarity or drive:
                        assert new == old, "only single shots with Clarity may differ from stock"
                        continue
                    assert new[0] == old[0], "no early shot before this photo's own job has started"
                    assert all(y == (f >= need(s)) for s, f, y in new[1:-1])
                    assert new[-1][2] == 1
            assert any(y for s, _, y in got[cases.index((0, 3, None))] if s == 89), "no gain"

            def new():
                n = Camera(Guest(lib, ram, cfg, a.card, slot))
                n.g.call(0x022912A4, 0)
                n.g.call(val, 0)
                n.g.run(0x0215DEBC, 0x7FF00000, (0x7DD, 1))
                return n
            both = third_shot(new)
            assert len(both) > 100 and (89, 88) in both and not any(y for _, y in both.values()), "a third job could start"
            print(f"slot {slot}: Clarity gates passed. No third shot at {len(both)} pairs of stages;",
                  "a fixed limit of 31 blocks would allow it at", sum(f >= 31 for f, _ in both.values()))


if __name__ == "__main__":
    main()
