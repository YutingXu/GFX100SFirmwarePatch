# SPDX-License-Identifier: GPL-2.0-only
"""Follow the shutter-button features into unmodified 2.13 code, in both slots.

Covers the lens table, the lens request message, the pre-shoot drive decision,
manual gain as far as the sensor register values, the pixel-shift wait, and
the stock rule that turns flash off with the electronic shutter.
"""
import struct, sys
import arm_guest
from arm_guest import E
import replay_shoot_gate as R

IN, SHADOW = R.IN, 0x02FED698
EEP = 0x7C06000     # guest table of EEPROM bytes, by low address byte

def table(c):
    """Pulse to distance with stock 0x01332120 must invert the payload table search."""
    e = c.e; e.w32(0x7C10000, 0)
    for f in (0x1330A98, 0x132ECEC): assert e.r32(f)
    # Zoom row 0, no offsets: *out = 0 and the second correction returns 0.
    e.w32(0x1330A98, 0xE59DC000, 0xE3A00000, 0xE1CC00B0, 0xE12FFF1E)
    e.stub(0x132ECEC, 0)
    c.row(snap=0)
    out = 0x7C07000
    for cm in (45, 60, 100, 150, 200, 250, 300, 500, 900, 2000, 4000):
        assert e.call(c.sym["pro_shoot_pulse"], R.DIST, R.PULSE, cm, out) == 1
        pos = struct.unpack("<i", e.r(out, 4))[0]
        back = e.call(0x1332120, pos, 0, 0, 0, 0, 0)
        assert abs(back - cm) <= max(2, cm // 50), (cm, pos, back)

def lens_request(c):
    """The payload struct through the real 0x021F6BF0 becomes REC message 0x20D."""
    e = c.e; ref = E(); got = []
    ref.w32(0x7C08000, (-321) & 0xffffffff, 0x02077EA1)
    lo, hi = 0x21F6C3C, 0x21F6C60
    # Stop at the queue send, where r1 is the message header.
    tgt = next(a for a in range(lo, hi, 4) if ref.r32(a) >> 24 == 0xEB)
    ref.reg("sp", arm_guest.STACK); ref.reg("lr", arm_guest.END); ref.reg("r0", 0x7C08000)
    ref.stub(0x12B6094, 9); ref.start(0x21F6BF0, tgt)
    head = ref.reg("r1"); m, src, dst, size, body = struct.unpack("<HBBII", ref.r(head, 12))
    assert (m, dst) == (0x20D, 14), (hex(m), dst)
    kind = ref.r8(body); pos, cid = struct.unpack("<iI", ref.r(body + 12, 8))
    assert (kind, pos, cid) == (2, -321, 0x02077EA1), (kind, pos, hex(cid))

def preshot_drive(c):
    """CH with the electronic shutter becomes the stock pre-shoot drive (2), only then."""
    e = c.e; pos = 0x7C09000
    rd = (0xE59F0004, 0xE5900000, 0xE12FFF1E)
    e.w32(0x118604C, *rd, pos); e.w32(0x1021470, *rd, pos + 4)     # drive dial, saved settings
    e.w32(pos, 0x3002, 0)
    for es, pre in ((0, 0), (1, 0), (2, 1), (3, 1)):
        c.row(es=es); e.w(IN, bytes([36])); e.w32(pos + 4, 0)
        e.reg("r0", 0); e.reg("sp", arm_guest.STACK); e.start(0x117FC60, 0x117FC64)
        assert e.r8(0x01CC1417) == pre
        for shut in (0, 1, 2):
            e.w(IN + 0x8A, bytes([shut])); r = {}
            for v in range(3, 15): e.w32(pos + 4, v); r[v] = e.call(0x11884DC)
            assert (2 in r.values()) == bool(pre and shut == 1), (es, shut, r)
            assert 1 in r.values() or 2 in r.values(), r       # CH is among the positions

def gain(c):
    e = c.e; res = {}
    ee = {}
    def prep(g):
        # stock EEPROM byte reader and word readers replaced by fixed values
        g.w32(0x129D568, 0xE20000FF, 0xE59F1004, 0xE7D10000, 0xE12FFF1E, EEP)
        # switch point parts, then base gain (0.01 stop) for low and high gain
        lut = {0x81: 16, 0x82: 16, 0x93: 0, 0x94: 40, 0x95: 0, 0x96: 40, 0x97: 1, 0x98: 0}
        g.w(EEP, bytes(lut.get(i, 32) for i in range(256)))
        for a in (0x1327E54, 0x1328420): g.stub(a)     # two analog filter pins
    prep(e); ref = E(); prep(ref)
    for sv in (60, 120, 200, 260, 320, 400, 560, 640, 720, 900):
        for f1, f2 in ((0, 0), (1, 0)):
            want = ref.call(0x24F6964, sv, f1, f2) & 0xFF
            got = []
            for d in (0, 1, 2):
                c.row(dual=d); got.append(e.call(0x24F6964, sv, f1, f2) & 0xFF)
            assert got[0] == want, (sv, got, want)
            res[sv, f1] = got
    print("   gain decision auto/low/high:", res)
    assert any(v[1] != v[2] for v in res.values())
    # Stock stores the decision (0x024FBEBC), then the gain set-up (0x02500D10)
    # turns it into sensor register values. Mode byte 21 is the 14-bit still.
    out = {}
    for d in (None, 0, 1, 2):
        g = ref if d is None else e
        if d is not None: c.row(dual=d)
        for a in (0x129D5FC, 0x129D634): g.w32(a, 0xE3A00000, 0xE12FFF1E)
        g.w(SHADOW, bytes(0x1000)); g.w(0x0337A4E0, bytes(0x200)); g.w(0x0337A4E2, bytes([21]))
        g.call(0x24FBEBC, 0, 320, 0, 0)
        g.call(0x2500D10, 320, 0, 0, 0)
        out[d] = [hex(g.r32(SHADOW + o)) for o in (0x8FC, 0x904, 0x90C, 0x914, 0x93C)] + [g.r8(0x0337A5FC)]
    print("   sensor values stock/auto/low/high:", out)
    assert out[None] == out[0] and out[1] != out[2]

def shift_wait(c):
    """Stock 0x024F4654 must start its own settle timer with the longer time."""
    e = c.e; ms = []
    e.w32(0x129D568, 0xE3A00020, 0xE12FFF1E)                      # 32 -> 320 ms
    e.stub(0x132A248); e.hook(lambda *a: ms.append(e.reg("r0")), 0x132A248, 0x132A248)
    for sel in range(5):
        c.row(psms=sel); e.w(0x7C0A000, bytes(0x500)); e.call(0x24F4654, 0x7C0A000, 0x7C0B000)
    assert ms == [320, 470, 620, 820, 50], ms                     # GYRO: steps of 50 ms, see replay_psms_settle.py

def flash_refusal(c):
    """Where stock keeps flash off with ES. FLASH / ES is not wired; this pins the reason."""
    e = c.e; snap = 0x7C0C000; rec = 0x7C0D000
    def pattern(shutter, want, kind, sync):
        # Snapshot fields: +0 mode, +3 pattern wanted, +9 flash kind, +A sync, +46 shutter type.
        e.w(snap, bytes(0x100)); e.w(snap, bytes([36])); e.w(snap + 3, bytes([want]))
        e.w(snap + 9, bytes([kind, sync])); e.w(snap + 0x46, bytes([shutter])); return e.call(0x01026160, snap, 0, 0)
    free = 0
    for kind in range(4):
        for sync in range(6):
            for want in range(6):
                assert pattern(1, want, kind, sync) == 5              # electronic: always off
                for shutter in (0, 2, 3, 4, 5): free += pattern(shutter, want, kind, sync) != 5
    assert free
    # Sensor side: pattern 5 with a flash attached means "no flash".
    for p in (0, 1, 2, 3, 4, 5):
        e.w(rec, bytes(0x100)); e.w(rec + 0x28, b"\1"); e.w(rec + 0x2E, bytes([p]))
        assert e.call(0x012D3440, rec) == (p != 5), p
    # Mixed shutter types fall back to a mechanical one with flash. Plain ES has no such fallback.
    assert [e.call(0x012DFCA8, t, 6) for t in range(6)] == [0, 1, 2, 3, 4, 5]
    assert [e.call(0x012DFCA8, t, 4) for t in range(6)] == [0, 1, 0, 3, 4, 4]

CASES = (shift_wait, table, lens_request, preshot_drive, gain, flash_refusal)
if __name__ == "__main__":
    bad = 0
    for slot in "ab":
        for f in CASES:
            try: f(R.Cam(slot)); print(f"slot {slot} {f.__name__}: pass")
            except Exception as x:
                bad += 1; tb = x.__traceback__.tb_next
                print(f"slot {slot} {f.__name__}: FAIL {type(x).__name__} {x} line {tb.tb_lineno if tb else 0}")
    sys.exit(bool(bad))
