#!/usr/bin/env python3
"""Sleep, power, battery and heat events in the COMBINED build, SPDX-License-Identifier: GPL-2.0-only

Runs the patched UI event call at 0x020ACB0C in both slots, with every new menu row off and then on, for
every event range the stock UI uses. At the entry of the sleep hook the event must be the one the stock
getter wrote. Before that point no memory outside the stack and the gate's own state may change.
Needs GFX_UNICORN_LIB, GFX_STOCK_RAM and a built card folder (argument 1).
"""
import struct
import sys

import arm_guest
import replay_shoot_gate as gate

EV, SITE = gate.EV, 0x020ACB0C
CRITICAL = (0x0006, 0x2004, 0xA00B, 0xA05D)        # power switch (two codes), battery end, heat limit
OWN = (0xAFF0, 0xAFF1, 0x8029)                     # the gate's own two events, and the lens answer it waits for
IDS = sorted({*range(0x0180), *range(0x2000, 0x2040), *range(0x3000, 0x3080), *range(0x8000, 0x8100),
              *range(0xA000, 0xA100), 0xA7FF, 0xAFEF, 0xAFF2, 0xFFFF})


def sweep(slot, on):
    c = gate.Cam(slot)
    e = c.e
    hook, state = c.sym["gfx_pro_soft_sleep_ui_event_hook"], c.sym["g_ss_state"]
    own = c.sym["g_shoot_gate"]
    entry, writes = [], []
    e.w32(hook, 0xE12FFF1E)
    e.hook(lambda *a: entry.append(e.r(EV, 12)), hook, hook)

    def wrote(_u, _t, addr, _n, _v, _d):
        if not (arm_guest.STACK - 0x4000 <= addr < arm_guest.STACK + 64 or own <= addr < own + 64):
            writes.append(addr)
    e.hook(wrote, kind=2048)
    if on:
        c.row(snap=3, bulb=2, ext=1, level=1, es=3, dual=2, psms=3)
        c.bulb()
        e.w32(0x018798E8, 60)

    def send(i, sub, mod):
        raw = struct.pack("<2IH2x", i, sub, mod)
        e.w(EV, raw)
        e.reg("sp", arm_guest.STACK)
        entry.clear()
        writes.clear()
        e.start(SITE, SITE + 4)
        return len(entry) == 1 and entry[0] == raw

    total = 0
    for awake in (0, 1, 2, 3):
        e.w32(state, awake)
        for i in IDS:
            if i in OWN or awake == 0 and i in (7, 8):
                continue
            for sub, mod in ((0, 0), (0, 0x800), (3, 0x400)):
                e.w(own, bytes(64))
                assert send(i, sub, mod), (slot, on, awake, hex(i), sub, hex(mod))
                assert i not in CRITICAL or not writes, (hex(i), [hex(w) for w in writes])
                total += 1
        # The same for the critical events while a bulb, a held shot or a snap focus is running.
        for phase, bulb in ((1, 0), (2, 0), (0, 1), (0, 2)):
            for i in CRITICAL:
                e.w(own, bytes(64))
                e.w(own + PHASE, bytes([phase]))
                e.w(own + BULB, bytes([bulb]))
                before = e.r(own, 64)
                assert send(i, 0, 0) and not writes and e.r(own, 64) == before, (awake, phase, bulb, hex(i))
                total += 1
    return total


HEADER = (gate.HERE / "payload/src/pro_shoot_gate.h").read_text()
FIELDS = HEADER[HEADER.index("typedef struct"):HEADER.index("} ShootGate;")]


def offset(name):
    """Offset of a byte field of ShootGate, from its declaration order."""
    import re
    at = 0
    for kind, names in re.findall(r"^\s*(uint(?:8|16|32)_t)\s+([^;]+);", FIELDS, re.M):
        size = int(re.search(r"\d+", kind).group()) // 8
        for n in names.split(","):
            m = re.match(r"\s*(\w+)(?:\[(\d+)\])?", n)
            at = (at + size - 1) // size * size
            if m.group(1) == name:
                return at
            at += size * int(m.group(2) or 1)
    raise KeyError(name)


PHASE, BULB = offset("phase"), offset("bulb")
if __name__ == "__main__":
    n = sum(sweep(slot, on) for slot in "ab" for on in (0, 1))
    print(f"PASS power events: {n} events unchanged at the sleep hook, slots A and B, rows off and on")
