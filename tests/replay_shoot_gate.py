# SPDX-License-Identifier: GPL-2.0-only
"""Replay the shutter-button features in both payload slots against stock 2.13 code.

GFX_UNICORN_LIB, GFX_STOCK_RAM and a built card folder (argument 1) are needed.
The hook runs from its real call site. Only the lens, timer and queue ends of
the stock services are replaced, so each case sees what the camera would send.
"""
import json, struct, sys
from pathlib import Path
import arm_guest
from arm_guest import E

CARD = Path(sys.argv[1]); BUILD = CARD / "_build"
HERE = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(HERE))
from packer.build_payload import read_elf_syms

EV, IN = 0x01CB6B70, 0x01C97EB8
DIST, PULSE = 0x01C5EE88, 0x01C58D74
RC, TID, DOF = 0x7C00000, 0x7C01000, 0x7C02000
S1, S2, REL = 7, 8, 0x800
ROWS = dict(snap=13, ext=15, bulb=16, es=17, level=21, dual=14, psms=18)

class Cam:
    def __init__(s, slot, fake_menu=True):
        e = s.e = E(); s.slot = slot
        for a in range(0xF8000000, 0x100000000, 0x1000000):      # device registers read as 0
            e.ck(arm_guest.L.uc_mem_map(e.u, arm_guest.C.c_uint64(a), arm_guest.C.c_size_t(0x1000000), 3))
        man = json.loads((CARD / "manifest.json").read_text())
        for r in man["regions"]:
            f = BUILD / r["file"]
            if not f.exists(): f = CARD / r["file"]
            if f.exists(): e.w(int(r["address"], 16), f.read_bytes())
            else: assert "arena" in r["file"] or "shared" in r["file"], r["file"]
        for n, a in (("a", 0x00DA0000), ("b", 0x00DE0000)):      # extra code room, when built with it
            f = BUILD / f"gfx100s_pro_room_{n}.bin"
            if f.exists(): e.w(a, f.read_bytes())
        for w in man["words"]:
            a = int(w["address"], 16)
            if a < 0x466c000:
                assert e.r32(a) == int(w["old"], 16), w
                e.w32(a, int(w["new"], 16))
        s.sym = read_elf_syms(BUILD / f"gfx100s_pro_slot_{slot}.elf")
        e.w32(0x00898FF8, 0x00899000 if slot == "a" else 0x00899400)
        s.q, s.timers, s.seen, s.snaps, s.kills, s.now, s.nid = [], {}, [], [], [], 0, 5
        s.exposing_after = None; s.shots = 0; s.log = []
        e.w32(TID, s.nid)
        e.stub(0x20AC5F8); e.hook(s.on_stock, 0x20AC5F8, 0x20AC5F8)
        e.stub(0x12CB064); e.hook(s.on_post, 0x12CB064, 0x12CB064)
        # str of the next timer id through r3, return 0
        e.w32(0x1296C04, 0xE59FC008, 0xE59CC000, 0xE583C000, 0xEA000001, TID, RC + 4, 0xE51F000C, 0xE5900000, 0xE12FFF1E)
        e.hook(s.on_timer, 0x1296C04, 0x1296C04)
        e.stub(0x1296E74); e.hook(s.on_kill, 0x1296E74, 0x1296E74)
        e.w32(0x21F6BF0, 0xE59F0004, 0xE5900000, 0xE12FFF1E, RC); e.hook(s.on_snap, 0x21F6BF0, 0x21F6BF0)
        e.stub(0x13320E4, 1); e.stub(0x115966C, 0)
        e.stub(0x1195BA0); e.hook(lambda *a: s.log.append("refresh"), 0x1195BA0, 0x1195BA0)
        # near, far through r0, r1
        e.w32(0x21F7578, 0xE59FC010, 0xE1DC20B0, 0xE1C020B0, 0xE1DC20B2, 0xE1C120B0, 0xEA000000, DOF, 0xE3A00000, 0xE12FFF1E)
        e.w(IN, bytes(0x600)); e.w(IN, bytes([36])); e.w(IN + 0x6A, b"\0"); e.w32(IN + 0x84, 50)
        e.w(0x01CBFC98, b"\3"); e.w32(0x01CBF518, 0); e.w(0x01CC6424, b"\0\0"); e.w(0x01CC27BC, b"\0")
        e.w32(0x018798E8, 0)
        d = [max(1, 45 + i * i // 2) for i in range(100)] + [0xFFFF]
        p = [3000 - 30 * i for i in range(101)]
        e.w(DIST, struct.pack("<101H", *d)); e.w(PULSE, struct.pack("<101h", *p))
        s.d, s.p = d, p
        e.w(s.sym["g_shoot_gate"], bytes(64))
        s.vals = {}; g = s.sym["gfx_pro_native_menus_get_val"]
        s.tab = 0x7C03000; e.w(s.tab, bytes(256))
        # ldr r12,=tab; ldrb r0,[r12,r0]; bx lr
        if fake_menu: e.w32(g, 0xE59FC004, 0xE7DC0000, 0xE12FFF1E, s.tab)
    def row(s, **k):
        for n, v in k.items(): s.e.w(s.tab + ROWS[n], bytes([v]))
    def bulb(s): s.e.w32(IN + 0x84, 0xFFFFFFFF)
    def on_stock(s, u, a, n, d):
        i, sub = s.e.r32(EV, 2); m = struct.unpack("<H", s.e.r(EV + 8, 2))[0]
        s.seen.append((i, sub, m))
        if i == S2 and m == 0: s.shots += 1
        if i == S2 and m == 0 and s.e.r32(IN + 0x84) == 0xFFFFFFFF and s.exposing_after is None:
            s.start_t = s.now; s.e.w(0x01CC27BC, b"\1")
        if i == S2 and m == REL and s.e.r8(0x01CC27BC):
            s.e.w(0x01CC27BC, b"\0"); s.dur = s.now - s.start_t
    def on_post(s, u, a, n, d): s.q.append(tuple(s.e.r32(s.e.reg("r0"), 2)))
    def on_timer(s, u, a, n, d):
        s.nid += 1; s.e.w32(TID, s.nid)     # the guest stub reads it next
        s.timers[s.nid] = [s.now + s.e.reg("r0"), s.e.reg("r0"), s.e.reg("r1"), s.e.reg("r2")]
    def on_kill(s, u, a, n, d): s.kills.append(s.e.reg("r0")); s.timers.pop(s.e.reg("r0"), None)
    def on_snap(s, u, a, n, d): s.snaps.append(struct.unpack("<iI", s.e.r(s.e.reg("r0"), 8)))
    def event(s, i, sub=0, m=0):
        # What the stock getter leaves in the buffer for this queue entry.
        if i < 0x6000: m |= i & 0xC00; i &= ~0xC00; s.e.w(EV + 8, struct.pack("<H", m))
        s.e.w32(EV, i, sub); s.e.reg("sp", arm_guest.STACK)
        s.e.start(0x20ACB0C, 0x20ACB10); return s.seen[-1]
    def drain(s):
        out = []
        while s.q: out.append(s.event(*s.q.pop(0)))
        return out
    def key(s, i, up=0):
        """A real press joins the queue behind whatever is already there."""
        s.q.append((i | (REL if up else 0), 0)); return s.drain()
    def run(s, ms):
        end = s.now + ms
        while True:
            t = sorted((v[0], k) for k, v in s.timers.items())
            if not t or t[0][0] > end: break
            s.now, k = t[0]; v = s.timers[k]
            if v[2] == 1: v[0] += v[1]
            else: del s.timers[k]
            s.e.call(v[3], k); s.drain()
        s.now = end
    def real(s): return [(i, m) for i, _, m in s.seen if i]
    def clear(s): s.seen.clear()

DN1, DN2, UP1, UP2 = (S1, 0), (S2, 0), (S1, REL), (S2, REL)
def click(c):
    c.key(S1); c.key(S2); c.key(S2, 1); c.key(S1, 1)

def off(c):
    regs = []
    click(c); c.event(0x8053, 7); c.event(0x8029, 0x02030000); c.event(S2, 0x110, REL)
    assert c.seen == [(7,0,0),(8,0,0),(8,0,REL),(7,0,REL),(0x8053,7,REL),(0x8029,0x02030000,REL),(8,0x110,REL)], c.seen
    c.bulb(); c.clear(); click(c); assert c.real() == [DN1, DN2, UP2, UP1]
    assert not c.timers and not c.snaps and not c.log and not c.nid != 5

def snap(c):
    for row, cm in ((1,100),(2,150),(3,200),(4,250),(5,300),(6,500)):
        c.row(snap=row); c.clear(); c.snaps.clear()
        c.key(S1); assert not c.real()
        pos, cid = c.snaps[-1]
        want = next(j for j in range(101) if c.d[j] >= cm)
        assert cid == 0x02077EA1 and c.p[want] <= pos <= c.p[want-1], (cm, pos)
        c.key(S2); assert not c.real()
        c.q.append((0x8029, cid)); c.drain(); assert c.real() == [DN1, DN2], c.seen
        c.key(S2, 1); c.key(S1, 1); assert c.real() == [DN1, DN2, UP2, UP1]
        assert not c.timers
    c.clear(); click(c); assert not c.real()             # quick full press while moving
    c.q.append((0x8029, cid)); c.drain(); assert c.real() == [DN1, DN2, UP2, UP1]
    c.clear(); c.key(S1); c.key(S1, 1); assert not c.real(); c.q.append((0x8029, cid)); c.drain(); assert not c.real()
    c.clear(); c.key(S1); c.run(3000); assert c.real() == [DN1]; c.key(S1, 1)   # no answer from the lens
    c.clear(); c.key(S1); c.q += [(0x8029, cid), (S2, 0)]; c.drain(); assert c.real() == [DN1, DN2], c.real()
    c.key(S2, 1); c.key(S1, 1)
    c.e.w32(RC, 1); c.clear(); click(c); assert c.real() == [DN1, DN2, UP2, UP1] and not c.timers
    c.e.w32(RC, 0); n = len(c.snaps)
    c.e.w(IN + 0x6A, b"\1"); c.clear(); click(c); assert c.real() == [DN1, DN2, UP2, UP1] and len(c.snaps) == n
    c.e.w(IN + 0x6A, b"\0"); c.e.w(DIST, bytes(202)); c.clear(); click(c); assert len(c.real()) == 4 and len(c.snaps) == n

def hyper(c):
    c.row(snap=7); near, far = 400, 1200                 # 2/(1/400-1/1200) = 1200
    c.e.w(DOF, struct.pack("<HH", near, far)); c.key(S1); pos = c.snaps[-1][0]
    j = next(j for j in range(101) if c.d[j] >= 1200); assert c.p[j] <= pos <= c.p[j-1], pos
    c.q.append((0x8029, 0x02077EA1)); c.drain(); c.key(S1, 1)
    c.e.w(DOF, struct.pack("<HH", 500, 0xFFFF)); c.key(S1); pos = c.snaps[-1][0]
    j = next(j for j in range(101) if c.d[j] >= 1000); assert c.p[j] <= pos <= c.p[j-1], pos
    c.q.append((0x8029, 0x02077EA1)); c.drain(); c.key(S1, 1)
    c.e.w(DOF, bytes(4)); c.clear(); n = len(c.snaps); click(c); assert len(c.snaps) == n and len(c.real()) == 4

def bulb(c):
    for k, tab in (("bulb", (30, 60, 120, 300, 900, 1800)), ("ext", (1200, 2400, 3600))):
        for i, sec in enumerate(tab):
            c.row(bulb=0, ext=0); c.row(**{k: i + 1}); c.bulb(); c.clear()
            click(c); assert c.real() == [DN1, DN2], c.real()
            c.run(sec * 1000 - 1); assert c.real() == [DN1, DN2]
            c.run(5); assert c.real() == [DN1, DN2, UP2, UP1] and c.dur == sec * 1000, (sec, c.dur)
            assert not c.timers
    c.row(ext=0, bulb=2); c.clear(); click(c); c.run(9000)                 # second full press ends it
    c.key(S1); c.key(S2); assert c.real()[:4] == [DN1, DN2, UP2, UP1] and c.dur == 9000; c.key(S2, 1); c.key(S1, 1)
    assert not c.timers
    c.clear(); c.key(S1); c.key(S2); c.run(60001); assert c.real() == [DN1, DN2, UP2] and c.dur == 60000  # still held
    c.key(S2, 1); c.key(S1, 1); assert not c.timers
    c.exposing_after = 1; c.clear(); click(c); c.run(4001)                 # stock refused the shot
    assert c.real() == [DN1, DN2, UP2, UP1] and not c.timers; c.exposing_after = None
    c.clear(); click(c); c.run(10000); c.e.w(0x01CC27BC, b"\0"); c.key(S1)  # ended by stock (card, battery)
    assert c.real() == [DN1, DN2, UP2, UP1, DN1] and not c.timers, c.real(); c.key(S1, 1)
    c.e.w32(IN + 0x84, 50); c.clear(); click(c); assert c.real() == [DN1, DN2, UP2, UP1] and not c.timers
    c.bulb(); c.e.w32(IN + 4, 1); c.clear(); click(c); assert len(c.real()) == 4 and not c.timers
    c.e.w32(IN + 4, 0); c.e.w32(0x01CBF518, 0x04000000); c.clear(); click(c); assert len(c.real()) == 4 and not c.timers
    c.e.w32(0x01CBF518, 0); c.e.w32(RC + 4, 1); c.clear(); click(c); assert len(c.real()) == 4   # no timer free

def level(c):
    for r, lim in ((1, 10), (2, 15), (3, 20)):
        for base in (0, 900, 1800, 2700, 3600):
            for d in (-lim, lim):
                v = base + d
                if not 0 <= v <= 3600: continue
                c.row(level=r); c.e.w32(0x018798E8, v); c.clear(); click(c); assert len(c.real()) == 4, v
    c.e.w32(0x018798E8, 60); c.clear(); c.key(S1); c.key(S2); c.run(500); assert c.real() == [DN1]
    c.e.w32(0x018798E8, 5); c.run(51); assert c.real() == [DN1, DN2] and not c.timers
    c.key(S2, 1); c.key(S1, 1)
    c.e.w32(0x018798E8, 60); c.clear(); c.key(S1); c.key(S2); c.run(3001); assert c.real() == [DN1, DN2]; c.key(S2, 1); c.key(S1, 1)
    c.clear(); click(c); assert c.real() == [DN1, UP1] and not c.timers, c.real()   # let go first
    c.e.w32(0x018798E8, 0xFFFFFFFF); c.clear(); click(c); assert len(c.real()) == 4   # no reading
    c.row(bulb=1); c.bulb(); c.e.w32(0x018798E8, 60); c.clear(); c.key(S1); c.key(S2); c.run(200)
    c.e.w32(0x018798E8, 0); c.run(50); c.key(S2, 1); c.key(S1, 1); c.run(30001); assert c.real() == [DN1, DN2, UP2, UP1] and c.dur == 30000

def preshot(c):
    e = c.e; got = []
    e.w32(0x11718D0, 0xE12FFF1E); e.hook(lambda *a: got.append(e.reg("r0")), 0x11718D0, 0x11718D0)
    def setter(v):
        e.reg("r0", v); e.reg("sp", arm_guest.STACK); e.start(0x117FC60, 0x117FC64); return got.pop()
    for es, want in ((0, 0), (1, 0), (2, 1), (3, 1)):
        c.row(es=es)
        for mode in (33, 34, 35, 36): e.w(IN, bytes([mode])); assert setter(0) == want and setter(1) == 1
        for mode in (31, 44): e.w(IN, bytes([mode])); assert setter(0) == 0, mode
    e.w(IN, bytes([36])); c.row(es=0); c.event(0x8053); assert not c.log
    c.row(es=2); c.event(0x8053); c.event(0x8053); assert c.log == ["refresh"]
    c.row(es=0); c.event(0x8053); c.event(0x8053); assert c.log == ["refresh"] * 2
    # Stock drive decision: CH + pre-shoot + electronic shutter gives the pre-shoot drive.
    # Same decision with the flag off stays at normal CH.

def fast(c):
    e = c.e; ctx, flag = 0x7C04000, 0x7C05000
    def req(ctx_, r1=0):
        e.w(flag, b"\7"); r = e.call(0x239BB00, ctx_, r1, flag); return r, e.r8(flag)
    e.w(ctx, bytes(64)); e.stub(0x1328D8C, 0)
    ref = E(); ref.w(ctx, bytes(64)); ref.stub(0x1328D8C, 0)
    def stock(ctx_, r1=0): ref.w(flag, b"\7"); r = ref.call(0x239BB00, ctx_, r1, flag); return r, ref.r8(flag)
    for es in range(4):
        for shut in (0, 1, 2):
            for drive in (0, 1, 2):
                for a in ((0, 0), (ctx, 0), (ctx, 1)):
                    c.row(es=es); e.w(IN + 4, bytes([drive])); e.w(IN + 0x8A, bytes([shut]))
                    want = stock(*a)
                    if es in (1, 3) and shut == 1 and drive and want[0] == 21 and a[1] == 0: want = (41, 0)
                    assert req(*a) == want, (es, shut, drive, a)
    e.w(ctx + 0x14, b"\1"); ref.w(ctx + 0x14, b"\1"); c.row(es=1); e.w(IN + 4, b"\1"); e.w(IN + 0x8A, b"\1")
    assert req(ctx) == stock(ctx) and req(ctx)[0] == 1        # 16-bit stays 16-bit

def regs(c):
    """The request trampoline must keep r4-r11 and the stack."""
    e = c.e; e.stub(0x1328D8C, 0); e.w(0x7C04000, bytes(64))
    for i in range(4, 12): e.reg("r%d" % i, 0x1000 + i)
    e.call(0x239BB00, 0x7C04000, 0, 0x7C05000)
    assert all(e.reg("r%d" % i) == 0x1000 + i for i in range(4, 12)) and e.reg("sp") == arm_guest.STACK

def menu(c):
    """Every option goes through the hooked stock commit and comes back from the real reader."""
    c = Cam(c.slot, False); e = c.e; val = c.sym["gfx_pro_native_menus_get_val"]
    for row, opts in ((13, 8), (15, 4), (16, 7), (17, 4), (21, 4), (14, 3), (18, 5)):
        assert e.call(val, row) == 0, row                      # default OFF
        for v in (*range(opts - 1, -1, -1), opts - 1, 0):
            e.call(0x0215DEBC, 0x7D5 + row, v); assert e.call(val, row) == v, (row, v)
    e.call(0x0215DEBC, 0x7D5 + 16, 1); c.bulb(); click(c); c.run(30001)
    assert c.real() == [DN1, DN2, UP2, UP1] and c.dur == 30000

def sleep_pass(c):
    """Events the gate leaves alone reach the sleep hook as the getter wrote them."""
    e = c.e; got = []; h = c.sym["gfx_pro_soft_sleep_ui_event_hook"]; state = c.sym["g_ss_state"]
    def ev(): return (*e.r32(EV, 2), struct.unpack("<H", e.r(EV + 8, 2))[0])
    e.w32(h, 0xE12FFF1E)                                     # the real sleep code is not under test
    e.hook(lambda *a: got.append(ev()), h, h)
    def send(i, sub=0, m=0):
        e.w32(EV, i, sub); e.w(EV + 8, struct.pack("<H", m)); e.reg("sp", arm_guest.STACK); got.clear()
        for n in range(4, 12): e.reg("r%d" % n, 0x2000 + n)
        e.start(0x20ACB0C, 0x20ACB10)
        assert len(got) == 1 and e.reg("sp") == arm_guest.STACK, got
        assert all(e.reg("r%d" % n) == 0x2000 + n for n in range(4, 12))
        assert ev() == got[0]; return got[0]
    critical = [(6, 0, 0), (6, 0, REL), (0x2004, 0, 0), (0xA00B, 0, 0), (0xA05D, 3, 0)]
    other = [(0, 0, 0), (1, 0, 0), (9, 0, REL), (0x1F, 0, 0), (0x2C, 0, 0x400), (0x3000, 0, 0), (0xA002, 0, 0),
             (0xA02D, 5, REL), (0x8029, 0x02030000, 0), (0x8053, 0xFFFFFFFF, 0x1234), (S1, 0x110, 0), (S2, 0x1B0, REL)]
    keys = [(S1, 0, 0), (S2, 0, 0), (S2, 0, REL), (S1, 0, REL)]
    for v in critical + other + keys: assert send(*v) == v, v           # every row OFF
    assert not c.log and not c.timers and not c.snaps
    c.row(snap=3, bulb=2, ext=1, level=1, es=3); c.bulb(); c.e.w32(0x018798E8, 60)
    for v in critical: assert send(*v) == v, v
    assert not c.log and not c.timers
    for v in other: assert send(*v) == v, v                             # every row ON
    assert c.log == ["refresh"] and not c.timers and not c.snaps
    for st in (1, 2, 3):                                                # any state but awake
        e.w32(state, st)
        for v in critical + other + keys: assert send(*v) == v, (st, v)
    assert c.log == ["refresh"] and not c.timers and not c.snaps
    e.w32(state, 0); assert send(S1)[0] == 0 and len(c.snaps) == 1       # awake again: consumed

CASES = (menu, off, sleep_pass, snap, hyper, bulb, level, preshot, fast, regs)
if __name__ == "__main__":
    bad = 0
    for slot in "ab":
        for f in CASES:
            try: f(Cam(slot)); print(f"slot {slot} {f.__name__}: pass")
            except Exception as x:
                bad += 1; print(f"slot {slot} {f.__name__}: FAIL {type(x).__name__} {x} line {x.__traceback__.tb_next.tb_lineno if x.__traceback__.tb_next else 0}")
    sys.exit(bool(bad))
