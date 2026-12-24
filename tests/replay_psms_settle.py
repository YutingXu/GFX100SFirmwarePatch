"""PIXEL SHIFT WAIT through stock's own code, both slots: 0x024F4654, its repeating timer and both callbacks.
SPDX-License-Identifier: GPL-2.0-only

GFX_UNICORN_LIB, GFX_STOCK_RAM and a built card folder (argument 1) are needed, as for replay_shoot_gate.py.
Stock's wait is 100 ms on the camera this was measured on. The fixed rows add 150, 300 and 500 ms. GYRO adds
150 ms and goes on while the sensor position jumps, up to 1.5 s in all. It never sleeps: any call of the stock
sleep fails the test. The timer list, the callbacks, the flags and the barrier are stock's. Only the parameter
read, the timer hardware, the task service and the last event message are replaced.
"""
import struct
import arm_guest
import replay_shoot_gate as gate

KEY, ROW, STOCK = 0x22CC3, 18, 10
EEP, POS = 0x0129D568, 0x01C66B48
CONFIG = 0x7C20000                     # what stock's start of a series copies from
SLEEP, SLEEP2 = 0x0004DE7C, 0x012B60A4
START, SETTLED, BARRIER, NEXT = 0x024F4654, 0x024F46A0, 0x024F50FC, 0x024F50EC
SEQS = ((0x02AB1318, 0x024E6BEC), (0x02AB1920, 0x024F0838))
DRIVE, FRAMES, TIME, FLAGS, WANT, HANDLE = 0x10D, 0x214, 0x2BC, 0x3E3, 0x3E4, 0x404


class Shift:
    """One slot. s.live maps a handle to [callback, period, next firing], as stock's list does."""

    def __init__(s, slot):
        s.cam = gate.Cam(slot, False); e = s.e = s.cam.e
        s.live, s.killed, s.next, s.bad, s.now = {}, [], [], [], 0
        s.ids = 0x40
        e.stub(EEP, STOCK); e.hook(lambda *a: s.bad.append(hex(e.reg("r0"))) if e.reg("r0") != KEY else None, EEP, EEP)
        # Timer start: hand out a handle through r3, return 0. Timer cancel: return 0.
        s.box = 0x7C04000
        e.w32(0x1296C04, 0xE59FC008, 0xE59CC000, 0xE583C000, 0xEA000000, s.box, 0xE3A00000, 0xE12FFF1E); e.flush()
        e.hook(s.on_start, 0x1296C04, 0x1296C04); e.hook(s.on_cancel, 0x1296E74, 0x1296E74)
        for a in (0x1328EE4, 0x1328F1C): e.stub(a)                  # stock lock 0x33: one task here
        e.stub(NEXT); e.hook(lambda *a: s.next.append((s.now, e.reg("r0"))), NEXT, NEXT)
        e.w32(0x24B8BB0, 0xE59F0000, 0xE12FFF1E, CONFIG); e.flush()  # where the settings of a series are
        e.stub(0x24E1F70)                                           # end of stock's clean-up: calls other tasks
        for a in (SLEEP, SLEEP2): e.hook(lambda *a: s.bad.append("sleep"), a, a)
        s.row_at = s.cam.sym["g_pro_menu_state"] + 20 + ROW

    def on_start(s, *_):
        s.ids += 1; s.e.w32(s.box, s.ids); e = s.e
        assert e.reg("r1") == 1                                     # stock asks for a repeating timer
        s.live[s.ids] = [e.reg("r2"), e.reg("r0"), s.now + e.reg("r0")]

    def on_cancel(s, *_): s.killed.append(s.e.reg("r0")); s.live.pop(s.e.reg("r0"), None)

    def row(s, n): s.e.w(s.row_at, bytes([n])); assert s.e.call(s.cam.sym["gfx_pro_native_menus_get_val"], ROW) == n

    def pos(s, x=0, y=0, r=0): s.e.w(POS, struct.pack("<3H", x & 0xFFF, y & 0xFFF, r & 0xFFFF))

    def begin(s, seq, frames=2, time=777):
        """A Pixel Shift sequence with everything ready except the settled flag."""
        e = s.e; e.w(seq + DRIVE, b"\x12"); e.w32(seq + FRAMES, frames); e.w32(seq + TIME, time)
        e.w(seq + FLAGS, bytes([0x7B, 0x0B])); e.w32(seq + HANDLE, 0); s.next.clear()

    def start(s, seq):
        """Stock's start of a series, from the call inside its handler to the instruction after it."""
        e = s.e; at = {0x02AB1318: 0x24E6A18, 0x02AB1920: 0x24F06F4}[seq]
        e.w(CONFIG, bytes(0x100)); e.w32(CONFIG + 0x60, CONFIG + 0x100)
        body = bytearray(0x168); body[DRIVE - 0x50] = 0x12; e.w(CONFIG + 0x100, bytes(body))
        e.run(at, at + 4, seq, count=5000000); assert e.r8(seq + DRIVE) == 0x12 and e.r32(seq + FRAMES) == 0

    def move_done(s, seq, cb): s.e.call(START, seq, cb)

    def run(s, until, each=lambda s: None):
        while True:
            due = sorted((v[2], k) for k, v in s.live.items() if v[2] <= until)
            if not due: break
            s.now, k = due[0]; cb, period, _ = s.live[k]
            s.live[k][2] += period                                  # stock re-inserts before it calls
            each(s); s.e.call(cb, k)
        s.now = until


def waits(s):
    """Every row and both callbacks: when does the next frame start?"""
    for seq, cb in SEQS:
        for row, ms in enumerate((100, 250, 400, 600, 250)):
            s.row(row); s.pos(5, 0xFFF, 1); s.begin(seq); t = s.now; s.move_done(seq, cb)
            s.run(t + 3000)
            assert [(a - t, b) for a, b in s.next] == [(ms, seq)], (hex(seq), row, s.next, t)
            assert not s.live and s.e.r32(seq + HANDLE) == 0 and s.e.r(seq + FLAGS, 2) == b"\0\0"
    # A stock wait of 0 calls straight through in every row but GYRO, which still gives +150 ms.
    s.e.stub(EEP, 0)
    for row, ms in enumerate((0, 150, 300, 500, 150)):
        seq, cb = SEQS[1]; s.row(row); s.begin(seq); t = s.now; s.move_done(seq, cb); s.run(t + 3000)
        assert [a - t for a, _ in s.next] == [ms], (row, s.next)
    s.e.stub(EEP, STOCK)


def moving(s):
    """GYRO: quiet for 300 ms after the last jump, or 1.5 s."""
    s.row(4)
    for seq, cb in SEQS:
        for last, ms in ((0, 250), (1, 350), (4, 500), (10, 800), (23, 1450), (24, 1500), (99, 1500)):
            s.pos(); s.begin(seq); t = s.now; n = [0]

            def shake(s):
                n[0] += 1
                if n[0] <= last: s.pos(40 * n[0], -40 * n[0])
            s.move_done(seq, cb); s.run(t + 3000, shake)
            assert [a - t for a, _ in s.next] == [ms] and not s.live, (last, ms, [a - t for a, _ in s.next])
    # Noise around zero is not a jump (the numbers are signed 12-bit).
    seq, cb = SEQS[1]; s.pos(); s.begin(seq); t = s.now; n = [0]

    def noise(s): n[0] += 1; s.pos(-(n[0] & 1), n[0] & 1, 0)
    s.move_done(seq, cb); s.run(t + 3000, noise); assert [a - t for a, _ in s.next] == [250]


def slow_others(s):
    """The wait ends first, a later flag (the user's interval, 15 s) starts the frame. Stock's order is kept."""
    s.row(4); seq, cb = SEQS[1]; s.pos(); s.begin(seq); s.e.w(seq + FLAGS, bytes([0x73])); t = s.now
    s.move_done(seq, cb); s.run(t + 15000); assert not s.next and not s.live and s.e.r8(seq + FLAGS) == 0xF3
    s.e.w(seq + FLAGS, bytes([0xFB])); s.e.call(BARRIER, seq); assert len(s.next) == 1


def cancelled(s):
    s.row(4); seq, cb = SEQS[1]

    def shake(s): s.pos(s.now & 0x7FF, 0)
    # Stopped by the photographer: the flags are cleared and nothing follows. The timer ends by itself.
    s.begin(seq); t = s.now; s.move_done(seq, cb); s.run(t + 200, shake); s.e.w(seq + FLAGS, b"\0\0")
    s.run(t + 1500, shake); assert not s.live and not s.next
    # A new sequence starts within the wait: the old timer stops and leaves the flag alone.
    for frames, time in ((0, 777), (1, 778), (2, 778)):
        s.begin(seq); t = s.now; s.move_done(seq, cb); s.run(t + 200, shake)
        s.e.w(seq + FLAGS, b"\0\0"); s.e.w32(seq + FRAMES, frames); s.e.w32(seq + TIME, time)
        s.run(t + 260, shake); assert not s.live and s.e.r8(seq + FLAGS) == 0 and s.e.r32(seq + HANDLE) == 0
        # Its own first move then waits in full.
        s.e.w(seq + FLAGS, bytes([0x7B, 0x0B])); s.pos(); t = s.now; s.move_done(seq, cb); s.run(t + 3000)
        assert [a - t for a, _ in s.next] == [250], s.next
    # A new move while the old timer is still there: one timer is left, not two. Also with GYRO switched off.
    for row, ms in ((4, 250), (0, 100)):
        s.row(4); s.begin(seq); s.move_done(seq, cb); old = next(iter(s.live)); s.row(row)
        s.pos(); t = s.now; s.move_done(seq, cb); assert old not in s.live and len(s.live) == 1
        s.run(t + 3000); assert [a - t for a, _ in s.next] == [ms] and not s.live
    # Power off or a mode change within the wait: stock's own clean-up of the sequence runs, then the timer ends late.
    # Stock's settled step sets one flag and cancels the timer. No frame starts and nothing else changes.
    for q, clear in ((SEQS[0], 0x24EA0A4), (SEQS[1], 0)):
        for steady in (0, 1):
            s.row(4); s.pos(); s.begin(q[0]); t = s.now; s.move_done(*q); s.run(t + 100, shake)
            if clear: s.e.call(clear)
            else: s.e.w(q[0] + FLAGS, b"\0\0")
            assert s.e.r32(q[0] + HANDLE) in s.live                  # stock leaves the timer and its handle
            before = s.e.r(q[0], 0x3E3)
            s.run(t + 3000, (lambda s: None) if steady else shake)
            assert not s.live and not s.next and s.e.r32(q[0] + HANDLE) == 0
            assert s.e.r(q[0], 0x3E3) == before and s.e.r(q[0] + FLAGS, 2) == b"\x80\0"
            s.start(q[0]); assert s.e.r(q[0] + FLAGS, 2) == b"\0\0"  # the next series does not inherit the flag
            s.e.w(q[0] + FLAGS, b"\x80"); s.start(q[0]); assert s.e.r8(q[0] + FLAGS) == 0x80   # else as stock
    # Cancelled and started again within the wait, through stock's own start: the old timer is gone at once.
    for q in SEQS:
        for wait in (0, 30, 60, 700, 1490):
            s.row(4); s.pos(); s.begin(q[0], frames=1); t = s.now; s.move_done(*q); s.run(t + wait, shake)
            s.start(q[0]); assert not s.live and s.e.r32(q[0] + HANDLE) == 0 and not s.e.r8(q[0] + FLAGS) & 0x80
            s.e.w(q[0] + FLAGS, bytes([0x7B, 0x0B])); s.next.clear(); s.pos(); t = s.now; s.move_done(*q); s.run(t + 3000)
            assert [a - t for a, _ in s.next] == [250], (wait, s.next)
    # Another drive mode never waits.
    s.row(4); s.begin(seq); s.move_done(seq, cb); s.e.w(seq + DRIVE, b"\0"); t = s.now; s.run(t + 60, shake)
    assert not s.live and s.e.r32(seq + HANDLE) == 0


def main():
    for slot in "ab":
        s = Shift(slot)
        for f in (waits, moving, slow_others, cancelled): f(s)
        assert not s.bad, s.bad
        n = s.cam.sym["g_pro_psms_settle_state"]; assert s.e.r32(n) == 0x50534D53
        print(f"slot {slot}: +0, +150, +300, +500 ms and GYRO +150 ms to 1.5 s in all, cancel and restart safe, no sleep")


if __name__ == "__main__":
    main()
