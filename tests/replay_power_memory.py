#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Power, battery, heat, sleep and Playback events never touch large memory.

Runs the patched UI event call at 0x020ACB0C in both slots, for every choice of LIVE GND and of the other menu
rows, for every stock mode on the way down, and with a photo's own blocks still in stock's table. From the event
until the call returns, before and after the sleep hook, not one stock instruction runs and nothing is written.
So there is no memory call and no lock. Stock's settings refresh 0x01195BA0 (for the ES FAST pre-shot row) also
counts as an error on these events. It must come once, at the next ordinary event.
replay_power_events.py compares the event itself.
Needs GFX_UNICORN_LIB, GFX_STOCK_RAM and a built card folder (argument 1).
"""
import json
import struct
import sys

import arm_guest
import replay_shoot_gate as gate

EV, SITE = gate.EV, 0x020ACB0C
EVENTS = {"power switch": 0x0006, "power switch 2": 0x2004, "battery end": 0xA00B, "heat limit": 0xA05D,
          "auto power off": 0xA002, "sleep": 0xA004, "STUDIO timer": 0xA02D, "Playback": 0x3000}
TABLE, ROWS_USED, WINDOWS = 0x0399FBD0, 0x039A6D3C, 0x034E1768
MODE, NEXT_MODE, FLAGS = 0x01CBFC98, 0x01CBFC9B, 0x01CBF518
TAG = 0x0123
ORDINARY = 0x8053


class Watch:
    def __init__(s, slot):
        s.c = gate.Cam(slot)
        e = s.e = s.c.e
        regions = json.loads((gate.CARD / "manifest.json").read_text())["regions"]
        s.ours = [(int(r["address"], 16), int(r["address"], 16) + r["size"]) for r in regions]
        s.ours += [(0x00DA0000, 0x00E20000)]
        s.sleep = s.c.sym["gfx_pro_soft_sleep_ui_event_hook"]
        s.stock, s.writes, s.entry = [], [], []
        e.call(s.c.sym["gfx_pro_soft_sleep_get_state"])   # sets itself up once, long before any event on the camera
        e.w32(s.sleep, 0xE12FFF1E)                      # the sleep step itself belongs to its own tests
        # One call per block of code. arm_guest's own hook() has the wrong signature for this kind.
        s.keep, h = arm_guest.CB(s.block), arm_guest.C.c_size_t()
        e.ck(arm_guest.L.uc_hook_add(e.u, arm_guest.C.byref(h), arm_guest.C.c_int(8), s.keep, None,
                                     arm_guest.C.c_uint64(1), arm_guest.C.c_uint64(0)))
        e.hook(s.wrote, kind=2048)
        e.hook(lambda *a: s.entry.append(e.r(EV, 12)), s.sleep, s.sleep)

    def block(s, _u, at, _n, _d):
        if at not in (SITE, SITE + 4) and not any(a <= at < b for a, b in s.ours):
            s.stock.append(at)

    def wrote(s, _u, _t, at, _n, _v, _d):
        if not arm_guest.STACK - 0x4000 <= at < arm_guest.STACK + 64:
            s.writes.append(at)

    def photo(s, blocks):
        """What stock's table holds while photos are taken, developed or saved."""
        e = s.e
        e.w(TABLE, bytes(8 * 56))
        for n, (cls, kind, at, size) in enumerate(blocks):
            e.w32(TABLE + 56 * n, (TAG + n // 3) | cls << 16 | kind << 24, 0, 0, 0, at, 0, 0, 0, size)
        e.w32(ROWS_USED, len(blocks))
        e.w(WINDOWS, bytes([2]))

    def send(s, event, sub=0, mod=0):
        raw = struct.pack("<2IH2x", event, sub, mod)
        s.e.w(EV, raw)
        s.e.reg("sp", arm_guest.STACK)
        for x in (s.stock, s.writes, s.entry):
            x.clear()
        s.e.start(SITE, SITE + 4)
        return s.entry == [raw] and not s.stock and not s.writes


RAW, JPEG, OURS = (0x1B, 1, 0x3A000000, 8921 * 23616), (0x2B, 0x22, 0xEA000000, 80 << 20), (0x2B, 0x5F, 0x2A69C000, 16 << 20)
PHASES = {"at rest": (), "first photo": (RAW,), "between two photos": (RAW, JPEG), "HDR JPEG at work": (RAW, JPEG, OURS),
          "saving, next photo waits": (RAW, JPEG, OURS, RAW, JPEG)}


def sweep(slot):
    w, total = Watch(slot), 0
    e, choose = w.e, w.c.sym["pro_mf_select"]
    for mode, option in [(0, 0)] + [(gnd(), n) for n in range(1, 6)]:
        e.call(choose, mode, option)
        for rows in range(4):
            e.w(w.c.tab, bytes([rows]) * 256)
            for phase, blocks in PHASES.items():
                w.photo(blocks)
                for now, then, flags in ((3, 0, 0), (3, 13, 0), (3, 14, 0), (3, 15, 0), (13, 0, 0), (14, 0, 0), (15, 0, 0), (3, 1, 0x04000000)):
                    e.w(MODE, bytes([now])); e.w(NEXT_MODE, bytes([then])); e.w32(FLAGS, flags)
                    for name, event in EVENTS.items():
                        for sub, mod in ((0, 0), (0, 0x800)):
                            assert w.send(event, sub, mod), (slot, mode, option, rows, phase, now, then, name,
                                                             [hex(a) for a in w.stock[:4]], [hex(a) for a in w.writes[:4]])
                            total += 1
    return total


def gnd():
    """PRO_MF_GND, from the header."""
    text = (gate.HERE / "payload/src/pro_multiframe.h").read_text()
    names = [n.split("=")[0].strip() for n in text[text.index("PRO_MF_OFF"):].split("}")[0].split(",")]
    return names.index("PRO_MF_GND")


def refresh(slot):
    """The pre-shot row changes, and the first event after it is one of ours: the refresh comes later, and once."""
    total = 0
    for name, event in EVENTS.items():
        for then in (0, 13, 14, 15, 1):
            w = Watch(slot)
            w.photo(())
            w.e.w(MODE, b"\3"); w.e.w(NEXT_MODE, b"\0"); w.e.w32(FLAGS, 0)
            w.send(ORDINARY)
            w.c.log.clear()
            w.c.row(es=3)
            w.e.w(NEXT_MODE, bytes([then]))
            quiet = w.send(event)
            assert not w.c.log, (slot, name, then, "settings refresh 0x01195BA0 on the event itself")
            assert quiet, (slot, name, then)
            w.send(ORDINARY)
            assert not (then and w.c.log), (slot, name, then, "refresh while stock changes the mode")
            w.e.w(NEXT_MODE, b"\0")
            w.send(ORDINARY)
            w.send(ORDINARY)
            assert w.c.log == ["refresh"], (slot, name, then, w.c.log)
            total += 1
    return total


def controls():
    """A lock, a memory call and a write on the same path must be seen, or the sweep proves nothing."""
    for name, code in (("memory call", (0xE59FF000, 0, 0x0229347C)), ("lock", (0xE59FF000, 0, 0x012B6834)),
                       ("write", (0xE59F0004, 0xE5800000, 0xE12FFF1E, TABLE))):
        w = Watch("a")
        w.e.w32(0x0229347C, 0xE12FFF1E)
        w.e.w32(0x012B6834, 0xE12FFF1E)
        w.e.w32(w.c.sym["pro_mf_ui"], *code)
        for event in (0x2004, 0xA004):
            assert not w.send(event) and (w.writes if name == "write" else w.stock), (name, hex(event))


if __name__ == "__main__":
    n = sum(refresh(slot) + sweep(slot) for slot in "ab")
    controls()
    print(f"PASS power memory: {n} events, not one stock instruction and no write of ours, slots A and B, 3 controls seen. "
          "The settings refresh waits for the next ordinary event")
