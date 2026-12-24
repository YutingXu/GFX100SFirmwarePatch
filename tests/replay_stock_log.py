# SPDX-License-Identifier: GPL-2.0-only
"""Our log profiles against the camera's own F-Log and HLG, in both payload slots.

The HLG profile is a table on a film picture and rests on F-Log and HLG. The others replace F-Log's own matrix and curve
(replay_real_log.py), so here they must leave tag and table to stock everywhere.

GFX_UNICORN_LIB, GFX_STOCK_RAM and a built card folder (argument 1) are needed.
For each of the eight recording choices the stock code that writes a clip's colour tag and the
stock code that picks a film table run twice: in an untouched camera and with the mod.
"""
import json
import struct
import sys
from pathlib import Path
import replay_shoot_gate as G
from arm_guest import E, R

ROUTE, EE, EE_PTR, REQ, CTX, BLK, OUT = 0x01C9843C, 0x04E08000, 0x018C3CF0, 0x02A44824, 0x7A00000, 0x7B00000, 0x7C04000
KIND = (0, 1, 2, 1, 1, 0, 1, 2)                      # normal picture, F-Log, HLG
LOG, LUT, FILM, HLG_TAG = 27, 4, 0x0451, (9, 18, 9)

def prepare(e):
    R.update(cpacr=117, fpexc=4)                     # the camera runs with its vector unit on
    e.reg("cpacr", 0xF << 20); e.reg("fpexc", 1 << 30)
    e.w(EE, bytes(0x23000)); e.w32(EE_PTR, EE)
    e.w(EE + 0x22034, b"\1\1")                       # stock allows a film table on both outputs
    e.w(EE + 0x8EB3, struct.pack("<9H", *(1, 6, 6) * 3))
    e.w(EE + 0x8E86, bytes.fromhex("001006000803008401" "00c200004006002003009001" "00c800"))   # stock bit rates

    # The mod's faster reader does an unaligned load, which this bare CPU (no memory map) refuses.
    e.w32(0x0129D578, 0xE92D4830)

def tag(e, route, res):
    """What stock puts in the encoder request for this recording choice and frame size."""
    e.w(CTX, bytes(0xD000)); e.w(CTX + 0xCDA, bytes([route])); e.w(CTX + 0xC8C0, bytes([res]))
    e.w(CTX + 0xCDC, b"\3\0"); e.w32(CTX + 0x7670, BLK)
    e.w32(REQ + 0x24, 0, 0, 0); e.reg("sp", 0x7e00000)
    e.reg("r4", CTX); e.reg("r2", BLK)
    e.start(0x0233B438, 0x0233B4F8)
    return e.r32(REQ + 0x24, 3)

def table(e, mark, view, film):
    """Is a film table asked for, and which one."""
    e.w(BLK, bytes(0x400)); e.w(BLK + 0x142, bytes([mark])); e.w(BLK + 0x57, bytes([film]))
    on = e.call(0x02199994, BLK, view) & 0xFF
    e.w(OUT, b"\xEE\xEE"); e.call(0x0219907C, BLK, view, OUT, OUT + 1, count=80000000)
    return on, e.r(OUT, 2)

KIT = json.loads((Path(sys.argv[1]) / "manifest.json").read_text())
GROUPS, CUBE = KIT["features"], bool(KIT["user_cube"])     # a 3D LUT is built in
stock = E(); prepare(stock)
FILMS = (0, 1, 5, 0x12)
S_TAG = {(r, s): tag(stock, r, s) for r in range(8) for s in (7, 8)}
S_TAB = {(m, v, f): table(stock, m, v, f) for m in range(3) for v in (0, 1) for f in FILMS}
assert all(S_TAG[r, s] == (HLG_TAG if KIND[r] == 2 else (1, 6, 6)) for r, s in S_TAG), S_TAG

for slot in "ab":
    c = G.Cam(slot, False); e = c.e; y = c.sym; prepare(e)
    commit = lambda i, v: e.call(y["gfx_pro_hook_menu_commit"], 0x7D5 + i, v)
    val = lambda i: e.call(y["gfx_pro_native_menus_get_val"], i)
    def pred(group, v): e.call(y["gfx_pro_hook_menu_pred"], group, v, OUT); return e.r32(OUT)
    def shown(i): e.call(y["gfx_pro_hook_menu_get"], 0x7D5 + i, OUT); return e.r32(OUT)
    def gate(i, v): e.w32(OUT, 9); assert e.call(y["gfx_pro_hook_menu_gate"], 1, 0x7D5 + i, v, OUT); return e.r32(OUT)
    route = lambda r: e.w(ROUTE, bytes([r, 0]))
    val(0); route(0)
    for r, s in S_TAG: route(r); assert tag(e, r, s) == S_TAG[r, s], ("tag, no profile", r, s)
    for k in S_TAB: assert table(e, *k) == S_TAB[k], ("table, no profile", k)
    tags = set()
    for p in range(1, 7):
        real = p != 4
        route(0); commit(LOG, p); assert val(LOG) == p
        ours = tag(e, 0, 8); tags.add(ours)
        for r in (*range(8), 0, 5, 1, 0):            # F-Log is switched with no menu commit of ours
            route(r); blocked = KIND[r] != (1 if real else 0)
            for s in (7, 8):
                want = S_TAG[r, s] if blocked or real else ours
                assert tag(e, r, s) == want, ("tag", slot, p, r, s, tag(e, r, s), want)
            assert pred(9, 0x300 + LOG) == (KIND[r] == 2) and pred(0x7D5 + LOG, p) == blocked and not pred(0x7D5 + LOG, 0)
            assert shown(LOG) == ((0x7D, 0x7E, 0x7F)[KIND[r]] if blocked else p)
            assert val(LOG) == p                     # the owner's choice is kept
            for v in (0, 1):
                got = table(e, KIND[r], v, 1)
                assert (got == S_TAB[KIND[r], v, 1]) == (blocked or real), ("table", slot, p, r, v, got)
                if r in (3, 4): assert table(e, 0, v, 1) == S_TAB[0, v, 1]       # either output may be F-Log
        for r in (1, 0):                             # the menu's own question before it stores a choice
            route(r); assert gate(LOG, p) == (r == real) and gate(LOG, 0) == 1
        commit(LOG, 0); assert not val(LOG); route(0)
        assert tag(e, 0, 8) == S_TAG[0, 8]
    # The colour tag is part of the group cinema. A build without it shows no LOG row, and the tag stays stock's.
    assert len(tags) > 1 if "cinema" in GROUPS else tags == {S_TAG[0, 8]}, tags
    # A custom film stays off F-Log and HLG pictures, as stock films do. A LUT chosen in the LUT row still applies.
    film = lambda v: e.call(y["gfx_pro_hook_menu_commit"], FILM, v)
    looks = 0
    for f in range(0x20, 0x30):
        film(f)
        if table(e, 0, 0, 1) == S_TAB[0, 0, 1]: film(0); continue
        looks += 1
        for k in S_TAB:
            if k[0]: assert table(e, *k) == S_TAB[k], ("film on log", slot, f, k)
        film(0)
    commit(LUT, 2); chosen, lut = val(LUT), table(e, 1, 0, 1); commit(LUT, 0)
    assert looks and chosen == 2 * CUBE and (lut != S_TAB[1, 0, 1]) == CUBE
    print(f"slot {slot}: {looks} custom films keep off F-Log and HLG; "
          + ("a table from the LUT row still applies" if CUBE else "NOT TESTED: a table from the LUT row, this kit has none"))
    print(f"slot {slot}: with F-Log or HLG on, tag and table are stock for 6 profiles, 8 choices; the profile returns afterwards")
print("Stock F-Log and HLG are left alone.")
