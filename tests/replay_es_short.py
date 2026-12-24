"""ES SHORT LAG through stock's own exposure code, both slots.
SPDX-License-Identifier: GPL-2.0-only

GFX_UNICORN_LIB, GFX_STOCK_RAM, a built card folder (argument 1) and --cfgdata (the camera's settings table) are needed.
A photo runs from the call site in the set-up of a single photo (0x024E3EE8) through stock's exposure (0x024E2EEC) and
sensor set-up (0x02508D64, as from 0x024E99DC), then at the start of the frame (0x024ED4FC) and before the readout
(0x024EDB1C). The lengths, the exposure, the shutter line and what is written to the timing unit are stock's. A second guest without any hook says what stock does. Not shown here: when the timing
unit takes a new length, and what the sensor does with it.
"""
import argparse, struct, sys
ap = argparse.ArgumentParser(); ap.add_argument("card"); ap.add_argument("--cfgdata", required=True); args = ap.parse_args()
sys.argv = [sys.argv[0], args.card]
import arm_guest
import replay_shoot_gate as gate

CFG = open(args.cfgdata, "rb").read()
A, B, ST, REC, TABLE, ROW = 0x02AB1318, 0x02AB1920, 0x0337A4E0, 0x02FEE698, 0x10000000, 23
OUT, FRAMES, ARGS, LINE = 0x7C10000, 0x7C10100, 0x7C10200, 0x02FED698 + 0x8A4
KEYS = range(0x3258, 0x3260)
LENS, AV = 0x01A3C1B0, 12                                             # what the lens reported, an aperture
u16 = lambda b, o=0: struct.unpack_from("<H", b, o)[0]


class Shot:
    def __init__(s, slot, hooks=True):
        if hooks:
            s.cam = gate.Cam(slot, False); e = s.e = s.cam.e
            # The faster getters of another group read a whole number at an odd address, which this guest refuses
            # (no memory translation). Stock's own getters are used here instead.
            for a in (0x129D568, 0x129D578, 0x129D5C4): e.w(a, arm_guest.IMG[a:a + 8])
        else:
            e = s.e = arm_guest.E()
            for a in range(0xF8000000, 0x100000000, 0x1000000):
                e.ck(arm_guest.L.uc_mem_map(e.u, arm_guest.C.c_uint64(a), arm_guest.C.c_size_t(0x1000000), 3))
        s.hooks = hooks
        e.ck(arm_guest.L.uc_mem_map(e.u, arm_guest.C.c_uint64(TABLE), arm_guest.C.c_size_t(0x800000), 3))
        e.w(TABLE, CFG); e.w32(0x018C3CF0, TABLE)
        s.regs, s.readers = {}, set()
        e.hook(lambda *a: s.regs.__setitem__(e.reg("r0"), e.reg("r1")), 0x5AF90, 0x5AF90)
        for a in (0x129D2D8, 0x129D568, 0x129D578, 0x129D5A0, 0x129D5C4, 0x129D5E8, 0x129D5FC, 0x250A2FC):
            e.hook(lambda u, at, *_: s.readers.add((at, e.reg("lr"))) if e.reg("r0") in KEYS else None, a, a)
        e.stub(0x12E4138); e.stub(0x2362CCC); e.stub(0x24FC10C); e.stub(0x24F718C)    # the last two: serial line to the sensor
        e.w(ST + 1, b"\x02")

    def option(s, n):
        if not s.hooks: return
        get = s.cam.sym["gfx_pro_native_menus_get_val"]; s.e.call(get, ROW)      # the first read sets the state up
        s.e.w(s.cam.sym["g_pro_menu_state"] + 20 + ROW, bytes([n])); assert s.e.call(get, ROW) == n

    def armed(s): return s.e.r32(s.cam.sym["g_pro_es_short"]) if s.hooks and "g_pro_es_short" in s.cam.sym else 0

    def lens(s, av, moving=0): s.e.w(LENS + 0xA0, bytes([av])); s.e.w(LENS + 0xAA, bytes([moving]))

    def record(s, seq, tv, bits=16, shutter=1, **change):
        """The bytes seen on a camera for a single photo. shutter: 0 MS, 3 EFCS, 1 ES. The lens is at its aperture."""
        s.lens(AV)
        e = s.e; e.w(seq, bytes(0x608)); size = 1 if bits == 16 else 21
        for o, v in {0x10C: 46, 0x10D: 0, 0x110: size, 0x186: 6, 0x198: shutter, 0x1A3: 1, 0x1B0: 1, 0x1B6: int(shutter == 1),
                     0x25C: int(shutter == 1), 0x1BE: 2, 0x2A9: 1, 0x10F: AV}.items(): e.w(seq + o, bytes([v]))
        e.w32(seq + 0x134, 0xEF)
        for o in (0x92, 0x176, 0x1F8, 0x1FA): e.w(seq + o, struct.pack("<h", tv))
        for k, v in change.items(): e.w(seq + int(k[1:], 16), bytes([v]))

    def state(s):
        """frames, extra frames, length of the first frame, shutter line"""
        e = s.e; return (e.r32(FRAMES), e.r32(ST + 0x15C), e.r32(ST + 0x1E0), e.r32(ST + 0x164))

    def sensor(s, req, tv):
        """Mode, then exposure. Returns the length in the timing unit's two registers and the shutter line for the sensor."""
        e = s.e; e.call(0x2508CE8, 0, req, tv); s.regs.clear()
        e.w(OUT + 0x80, struct.pack("<BBhBxxx", req, 10, tv, 0)); e.w32(OUT + 0x90, 0)
        e.call(0x2508D64, OUT + 0x80, OUT + 0x90, 0, 0, count=5000000)
        return tuple(s.regs.get(a, 0) & 0xFFFF for a in (0xFFF6C194, 0xFFF6C1A4)) + (e.r32(LINE + 8) << 8 | e.r32(LINE),)

    def setup(s, first=True):
        """Sequence A: 0x024E3EE8 and its call, then the exposure for the record."""
        e = s.e; e.w32(ARGS, 0); e.w32(FRAMES, 0)
        if first: e.run(0x24E3EE8, 0x24E3EF4)
        e.call(0x24E2EEC, 0, OUT, FRAMES, ARGS, 0); req = e.r8(OUT + 9)
        return (req, *s.state())

    def frame_starts(s):
        """The call at the first sync of the frame. Returns the length written to the timing unit."""
        e = s.e; s.regs.clear(); e.reg("sp", arm_guest.STACK); e.reg("r5", 0); e.start(0x24ED4FC, 0x24ED508)
        return u16(e.r(REC + 0x3E, 2)), s.regs.get(0xFFF6C194, 0) & 0xFFFF, s.regs.get(0xFFF6C1A4, 0) & 0xFFFF

    def readout(s, req):
        """Through the call at 0x024EDB20. Only the job lists around stock's timing set-up are left out."""
        e = s.e; s.regs.clear()
        for a in (0x24F5A88, 0x235E930, 0x24F3734, 0x24FCAD0): e.stub(a)
        e.reg("sp", arm_guest.STACK); e.start(0x24EDB1C, 0x2508CE8); seen = s.armed()
        e.call(0x2508CE8, 0, req, 0); got = u16(e.r(REC + 0x3E, 2)), s.regs.get(0xFFF6C1A4, 0) & 0xFFFF
        if "pro_es_short_read" in (s.cam.sym if s.hooks else ()):
            old = e.r(0x24E7C74, 8); e.stub(0x24E7C74); e.reg("sp", arm_guest.STACK); e.start(0x24EDB1C, 0x24EDB24); e.w(0x24E7C74, old)
        return got, seen

    def told(s, seq, tv):
        """What the picture processing is told (0x024F59D0): length of the first frame and shutter line."""
        e = s.e; e.w(OUT + 0xA0, bytes(0x40)); e.call(0x24F59D0, 0, tv, OUT + 0xA0, seq); return e.r32(OUT + 0xAC), e.r32(OUT + 0xA0)

    def begin(s, seq):
        """Start of a series, from the call in 0x024F542C to the instruction after it."""
        e = s.e; e.reg("sp", arm_guest.STACK); e.reg("r0", 0); e.reg("r1", 0); e.reg("r4", seq); e.start(0x24F5540, 0x24F5544)
        assert e.reg("r0") == 0

    def lengths(s, req, tv, flag):
        """0x0250D8D8 for any request, as every part of stock asks for it."""
        e = s.e; e.w(ST + 0x1DC, bytes([flag, 1])); e.w32(ST + 0x1E0, 0, 0, 0); e.w32(ARGS, *[0] * 8); e.w(ST + 2, bytes([req]))
        e.call(0x250D8D8, tv, req, ARGS, ARGS + 4, ARGS + 8, ARGS + 12, ARGS + 16, ARGS + 20, count=300000)
        return e.r32(ARGS, 8), e.r32(ST + 0x1E0, 3)


SHORT = {16: (9, 610, 2948, 1), 14: (29, 1332, 1352, 21)}
TVS = (580, 591, 600, 700, 845, 900, 1000, 1132, 1199)
FAST = (1200, 1232, 1300, 1400)                                       # stock uses requests 8 and 28 there


def photo(on, stock, bits):
    """The photo itself. The exposure must be the one of stock to the step of the shutter line."""
    req, lines, clocks, ro = SHORT[bits]; ms = lambda n: n * clocks / 72e3
    for tv in TVS:
        stock.record(A, tv, bits); on.record(A, tv, bits); off = stock.setup(); got = on.setup()
        assert off[:4] == (req, 1, 0, 8900), off
        assert got[:4] == (req, 1, 0, lines), f"{bits} bit, {tv}: first frame {got[3]} lines, not {lines}"
        assert off[3] - 2 * off[4] == got[3] - 2 * got[4], (tv, off, got)
        x, y = stock.sensor(req, tv), on.sensor(req, tv)              # length and shutter line reach the hardware together
        assert x == (8900, 8900, off[4]) and y == (lines, lines, got[4]), (x, y, off, got)
        assert on.frame_starts() == (8900, 8900, 8900)                # stock's full length again
        on.e.w(A + 0x4D3, bytes([req])); stock.e.w(A + 0x4D3, bytes([req]))
        x, y = stock.told(A, tv), on.told(A, tv); assert x == (8900, off[4]) and y == (lines, got[4]), (x, y)
        (rec, hw), seen = on.readout(ro); assert (rec, hw, seen, on.armed()) == (8900, 8900, 1, 0), (rec, hw, seen)
        if tv in (591, 1199): print(f"  {bits} bit, value {tv}: exposure {ms(got[3] - 2 * got[4]):.2f} ms, frame {ms(off[3]):.1f} -> {ms(got[3]):.1f} ms")


def same(on, stock, what, seq=A, tv=900, bits=16, **k):
    """With the option ON, a photo that is not meant gets exactly what stock gives."""
    stock.record(seq, tv, bits, **k); on.record(seq, tv, bits, **k); a, b = stock.setup(), on.setup()
    assert a == b and not on.armed(), (what, a, b)


def others(on, stock):
    for drive in range(1, 0x20): same(on, stock, f"drive {drive:#x}", x10d=drive)
    same(on, stock, "MS", shutter=0); same(on, stock, "MS 14", bits=14, shutter=0)
    for name, k in dict(slow=dict(tv=579), slower=dict(tv=300), bulb=dict(tv=-700), crop=dict(x110=41), shift=dict(x1a7=1),
                        special=dict(x19d=1), black=dict(x135=0x10), black2=dict(x135=0x20), flag=dict(x25c=0)).items(): same(on, stock, name, **k)
    for tv in FAST:
        for bits in (16, 14): same(on, stock, "1/4000 and faster", tv=tv, bits=bits)
    # EFCS: stock's exposure needs its curtain tables, so only the decision is asked
    for bits in (16, 14):
        on.record(A, 900, bits, shutter=3); on.e.run(0x24E3EE8, 0x24E3EF4); assert not on.armed()


def aperture(on, stock):
    """The short frame only when the lens has reported the photo's aperture. And what stock itself does before a photo."""
    on.record(A, 900); limit = on.e.call(0x132D3A0); assert AV < limit
    for bits in (16, 14):
        for want in (1, 2, AV, limit - 1, limit, limit + 3):
            for have in (0, want - 1, want, want + 1):
                for moving in (0, 1):
                    got = []
                    for s in (stock, on): s.record(A, 900, bits, x10f=want); s.lens(have, moving); got.append(s.setup())
                    # Stock compares the converted value below its limit and the plain one from there.
                    said = on.e.call(0x135D508 if want < limit else 0x135D518)
                    short = said == want and not moving
                    assert on.armed() == short, (bits, want, have, moving, said, on.armed())
                    assert got[1][3] == (SHORT[bits][1] if short else 8900) and (short or got[0] == got[1]), (want, have, moving, got)
    e = stock.e; ran = []
    hooks = {0x135E258: "order", 0x24E6768: "photo"}
    old = {a: e.r(a, 8) for a in hooks}
    for a, name in hooks.items(): e.stub(a); e.hook(lambda u, at, *_: ran.append((hooks[at], e.reg("r1"))) if at in hooks else None, a, a)
    for have in (AV, AV - 4, AV + 4):
        stock.record(A, 900); stock.lens(have); ran.clear(); e.call(0x24E6828)
        assert ran[0][0] == ("photo" if have == AV else "order") and len(ran) == 1 and (have == AV or ran[0][1] == AV), (have, ran)
    for a, b in old.items(): e.w(a, b)


def series(on, stock):
    """Bursts and brackets use sequence B. Also right after a single photo that was cancelled before its frame."""
    for bits in (16, 14):
        got = []
        for s in (stock, on):
            s.record(A, 900, bits); s.setup()
            if s is on: assert s.armed()
            s.begin(B); assert not s.armed()
            s.record(B, 900, bits); e = s.e; e.w32(FRAMES, 0); e.call(0x24EEF64, 0, OUT, FRAMES, ARGS, 0); got.append((e.r8(OUT + 9), *s.state()))
        assert got[0] == got[1] and got[0][3] == 8900, got


# The lens's reply as stock's lens task finds it (0x01C65B74), and what goes wrong there. The bus itself and the kernel's wait are made up,
# everything from the reply to the reported aperture is stock's: 0x01364328 and what it calls.
REPLY, GONE = 0x01C65B74, 0x132BFB8
REPLIES = {"good": {}, "iris position not given": {0x0A: 1}, "busy": {0x10: 1}, "state not given": {0x26: 1}, "stopped at its end": {0x39: 1}, "lens gone": None}


def lens_task(s, f, *a, gone=0):
    """Runs one of the lens task's own functions, with the bus and the kernel made up for that time only."""
    e = s.e; made = {x: 0 for x in (0x1329644, 0x121BF84, 0x132B98C, 0x12B64BC, 0x12B6624, 0x12C85C4, 0x132BBEC, 0x132C2EC, 0x1331304)}
    made |= {0x12B6094: 0x52, GONE: gone}; old = {x: e.r(x, 8) for x in made}
    for x, v in made.items(): e.stub(x, v)
    e.call(f, *a)
    for x, b in old.items(): e.w(x, b)
    e.flush()


def order(s): lens_task(s, 0x1361D04, 0, 0, 0, 0); assert s.e.r8(LENS + 0xAA) == 1             # stock's own start of a movement


def reply(s, n, kind="good"):
    e, change = s.e, REPLIES[kind]; e.w(REPLY, bytes(0x40)); e.w(REPLY + 0x0D, bytes([n]))
    for o, v in (change or {}).items(): e.w(REPLY + o, bytes([v]))
    lens_task(s, 0x1364328, gone=int(change is None)); assert e.r8(LENS + 0xAA) == 0


def healthy(on, stock, bits=16):
    """An ordinary photo after a fault: short, nothing left over, the sensor's two registers and shutter line as calculated."""
    req, lines, _, ro = SHORT[bits]; got = []
    for s in (stock, on): s.record(A, 900, bits); got.append((s.setup(), s.sensor(req, 900), s.frame_starts(), s.readout(ro)[0]))
    (a, x, *u), (b, y, *v) = got
    assert a[:4] == (req, 1, 0, 8900) and b[:4] == (req, 1, 0, lines) and x[:2] == (8900, 8900) and y[:2] == (lines, lines) and u == v and not on.armed(), got


def answers(on, stock):
    """The lens answers late, never, with an error, or for the photo before."""
    n = 0
    def both(want, bits, *steps):
        """Sets a photo up after these steps. True when it is short, else it must be exactly stock's."""
        got = []
        for s in (stock, on):
            s.record(A, 900, bits, x10f=want); s.lens(31 + 3)
            for f, *a in steps: f(s, *a)
            got.append(s.setup())
        short = got[1][3] != 8900; assert short == bool(on.armed()) and (short or got[0] == got[1]) and got[0][3] == 8900, got
        return short
    for bits in (16, 14):
        assert not both(AV, bits, (order,))                                        # never
        for s in (stock, on): reply(s, AV)                                         # late: after the set-up, the frame is stock's and stays it
        assert not on.armed() and on.frame_starts() == stock.frame_starts() and on.readout(SHORT[bits][3]) == stock.readout(SHORT[bits][3])
        healthy(on, stock, bits)
        for kind in REPLIES:
            assert both(AV, bits, (order,), (reply, AV, kind)) == (kind == "good"), (bits, kind)
            healthy(on, stock, bits); n += 1
        assert not both(AV, bits, (order,), (reply, AV - 1))                       # it stopped somewhere else
        assert not both(AV, bits, (order,), (reply, 3), (order,))                  # the answer to the order before, this one still runs
        assert not both(AV, bits, (order,), (order,), (reply, 3))                  # the same, and stock already takes the movement for finished
        assert not both(AV, bits, (order,), (reply, AV), (order,))                 # at the right place, but on its way to another
        healthy(on, stock, bits)
        for _ in range(10): assert both(AV, bits, (order,), (reply, AV))
        assert not both(AV, bits, (order,), (reply, AV, "busy")); healthy(on, stock, bits)
    return n


def old_length(stock):
    """Stock never clears the first frame's length (+0x1E0), and MS photos don't set it. So who reads it?
    Only requests with an ES frame, and only while stock's own flag (+0x1DC) is 1. Those set it themselves."""
    e, seen = stock.e, set()
    for f in (0x24FBBEC, 0x250C900, 0x2504318):                         # all of stock's readers
        for req in range(1, 0x51):
            for tv in (300, 600, 900, 1400):
                got = []
                for left in ((8900, 2948, 4426), (610, 2948, 281)):
                    stock.record(A, tv); e.w(ST + 0x1DC, b"\1\1"); e.w32(ST + 0x1E0, *left); e.w(ST + 2, bytes([req])); e.w(OUT, bytes(0x100))
                    try: x = e.call(f, req, *((tv, 0, 0) if f != 0x2504318 else (0, tv, 0)), count=300000)
                    except RuntimeError as err: x = str(err).split(" pc")[0]
                    got.append((x, e.r(OUT, 0x100)))
                if got[0] != got[1]: seen.add(req)
    assert seen == {8, 9, 28, 29, 48, 49, 68, 69}, seen


def interrupted(on, stock):
    """The sensor's frames stop coming, come twice, or the photo is cancelled. Then a photo of every kind, and it must be as if nothing had happened."""
    n, late = 0, set(); old_length(stock)
    for bits in (16, 14):
        req, lines, _, ro = SHORT[bits]
        for name, steps in {"no frame at all": (), "no readout": ("start",), "two starts": ("start", "start"), "readout without a start": ("read",),
                            "two readouts": ("start", "read", "read")}.items():
            for after in ("single", "other depth", "MS", "1/4000", "1/50", "crop", "series"):
                for s in (stock, on):
                    s.record(A, 900, bits); assert s.setup()[3] == (lines if s is on else 8900); s.sensor(req, 900)
                    for x in steps:
                        if x == "start": assert s.frame_starts() == (8900, 8900, 8900), name
                        else: assert s.readout(ro)[0] == (8900, 8900) and not s.armed(), name
                if after == "single": healthy(on, stock, bits)
                elif after == "other depth": healthy(on, stock, 30 - bits)
                else:
                    seq, tv, shutter, change = {"MS": (A, 900, 0, {}), "1/4000": (A, 1232, 1, {}), "1/50": (A, 560, 1, {}), "crop": (A, 900, 1, dict(x110=41)), "series": (B, 900, 1, {})}[after]
                    got = []
                    for s in (stock, on):
                        e = s.e
                        if seq == B: s.begin(B)
                        s.record(seq, tv, bits, shutter, **change); e.w32(FRAMES, 0)
                        if seq == B: e.call(0x24EEF64, 0, OUT, FRAMES, ARGS, 0); x = (e.r8(OUT + 9), *s.state())
                        else: x = s.setup()
                        assert not s.armed(); old = x[3]
                        got.append((old, x[:3], x[4], s.sensor(x[0], tv), after == "MS" or e.r8(ST + 0x1DC) == 0 or e.r32(ST + 0x1E0, 3), s.frame_starts(), s.told(seq, tv)))
                    assert got[0][1:] == got[1][1:], (name, after, got)
                    if got[0][0] != got[1][0]: late.add(after)          # the old length was still there after the set-up, and gone when the sensor was told
                n += 1
    assert late <= {"MS", "1/4000", "series"}, late
    return n


def steps_added(on):
    """Instructions that a photo takes more with the option ON than OFF. Our code has no wait and no loop."""
    got = []
    for n in (0, 1):
        s = on; on.option(n); n = [0]; s.record(A, 900); h = s.e.hook(lambda *a: n.__setitem__(0, n[0] + 1))
        s.setup(); s.frame_starts(); s.readout(SHORT[16][3]); s.e.unhook(h); got.append(n[0])
    return got[1] - got[0]


def without(on, stock):
    """Each safeguard taken out must be noticed."""
    e, sym = on.e, on.cam.sym
    def fails(what, *checks):
        for f in checks:
            try: f(on, stock)
            except AssertionError: return
        raise SystemExit(f"FAIL: nothing notices that {what} is gone")
    at = sym["pro_es_short_first"]; at = next(x for x in range(at, at + 0x100, 4) if e.r32(x) & 0xFFFF0FFF == 0xE30C025A)      # movw rd, #0xC25A
    e.w(LENS + 0xAB, b"\0")
    for a, new, what in ((at - 4, 0xE320F000, "the comparison with the lens's report"), (at, e.r32(at) + 1, "the question whether the lens still moves")):
        old = e.r32(a); assert new != 0xE320F000 or old >> 24 == 0x1A                     # the comparison ends in a bne
        e.w32(a, new); e.flush(); fails(what, answers); e.w32(a, old); e.flush()
    e.w32(sym["g_pro_es_short"], 0)
    a = 0x24F5540; old = e.r(a, 4); e.w(a, stock.e.r(a, 4)); e.flush(); fails("the clean start of a series", interrupted); e.w(a, old); e.flush(); e.w32(sym["g_pro_es_short"], 0)


def left_over(on):
    """A mark left by a cancelled photo: only the four still requests with ES would see it, and only with stock's own flag."""
    seen = set()
    for req in range(1, 0x51):
        for flag in (0, 1):
            got = []
            for mark in (0, 1):
                on.e.w32(on.cam.sym["g_pro_es_short"], mark)
                try: got.append(on.lengths(req, 900, flag))
                except RuntimeError as err: got.append(str(err).split(" pc")[0])
            if got[0] != got[1]: seen.add((req, flag))
    on.e.w32(on.cam.sym["g_pro_es_short"], 0); assert seen == {(8, 1), (9, 1), (28, 1), (29, 1)}, seen


def requests(on, stock):
    """Every request of the sensor: Live View, movies, all still modes. Same answers, with stock's flag and without."""
    n, bad = 0, []
    for req in range(1, 0x51):
        for tv in (300, 600, 900, 1400):
            for flag in (0, 1):
                got = []
                for s in (stock, on):
                    try: got.append(s.lengths(req, tv, flag))
                    except RuntimeError as err: got.append(str(err).split(" pc")[0])
                assert got[0] == got[1], (req, tv, flag, got); n += 1; bad.append(req) if isinstance(got[0], str) else None
    assert not on.armed(); return n, sorted(set(bad))


def main():
    for slot in "ab":
        stock = Shot(slot, False); on = Shot(slot); on.option(0)
        for bits in (16, 14):                                         # OFF is stock
            for tv in TVS: same(on, stock, "off", tv=tv, bits=bits)
        on.option(1)
        for bits in (16, 14): photo(on, stock, bits)
        others(on, stock); aperture(on, stock); series(on, stock)
        print(f"  slot {slot}: {answers(on, stock)} answers of the lens, {interrupted(on, stock)} interrupted photos, {steps_added(on)} instructions more with the option on")
        left_over(on); n, bad = requests(on, stock)
        code = {lr for _, lr in stock.readers | on.readers}
        assert all(0x250D630 <= lr < 0x250D77C or lr == 0x129D574 for lr in code), [hex(x) for x in code]
        print(f"slot {slot}: single ES at 16 and 14 bit short, the rest as stock, {n} request cases equal"
              + (f", requests {bad} can't be asked in both" if bad else ""))
        without(on, stock)
    print("PASS es_short")


if __name__ == "__main__": main()
