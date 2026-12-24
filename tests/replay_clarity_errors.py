# SPDX-License-Identifier: GPL-2.0-only
"""Failed jobs and switching off, with CLARITY SPEED set to AHEAD and two Clarity jobs open.

  python3 tests/replay_clarity_errors.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

1. The stock worker gets every error code at every stage of a Clarity, compression or card job. It must answer.
2. The answers go through the stock message pump. Each photo must leave the list of unfinished photos.
3. The screen asks to leave shooting for the power switch, sleep, an empty battery and playback, after every step of one
   and of two photos. The busy word 0x01CBF4D8 is set and cleared by stock: 0x2000 when a photo begins (0x0211F7C8), 0
   when the last one is saved (0x0211FCB0). With OFF everything must be as in stock; with AHEAD the request must be
   served too, never lost, and every photo finished. "Not now" must be asked again.
   What asks again: a request sets the flag 0x01CBFCA2. While it is set, each later message about the newest photo makes
   stock's 0x021209D0 post 0xA005 again; 0x020B6D60 then raises event 12 (0x01CBF020) and stock's screen decides anew.
   The photo's last message is sent when it leaves the list of unfinished photos. Stock ends photos oldest first, so the
   newest photo's last message always comes when nothing is open any more. Case OVERTAKES checks that.
   Controls: with the last message held back, or sent for photo 2 while photo 1 is open, the request must be lost here.
4. Live View has the mixer and the photo's mixer job waits for it, with AHEAD. The request must wait or get "not now", and be
   served once Live View has let go and the photo is saved. Both mixer jobs, the lock and stock's driver run here.
   Controls: in stock the two jobs must clash, and with the last message held back the request must be lost.
Modelled: the engines, the card, locks, the parts of the photo's end that free memory, the time and order of a photo's
messages before the last one, stock's way from the recorder's "photo is finished" (0x9158) to the screen's 0x8029, and what
stock's display parts do once the camera may leave. The power supply itself is not part of this test, nor is the way
from the switch, the timer or the battery to stock's request code 0x0211E39C.
"""
import argparse
import collections
import ctypes
import hashlib
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import CODE_HOOK, LR, PC  # noqa: E402
from tests.replay_clarity import CONTROL, DONE, EVENTS, PHOTO, PHOTOS, SCHEDULED, STRIDE, Camera, Guest, library  # noqa: E402
from tests.replay_clarity_mixer import STATE as MIXER, STEPS, FIELDS, Bench, Side  # noqa: E402
from tests.replay_clarity_playback import LIST, REPLY, STATES, bit, camera, schedule, shot  # noqa: E402

JOB, MSG = 0x8070000, 0x8071000
ORDERS = {6: 104, 34: 88, 35: 90, 36: 94, 37: 96, 38: 98}   # Clarity, JPEG, RAW, three card writes: step done by the answer
ERRORS = (1, 2, 3, 4, 6, 7, 8, 9, 10)
TOLD = {3: 2, 8: 2, 6: 0}                                   # what stock's sender makes of three of them
POST, DELAY, WORKER, PUMP = 0x012B6C9C, 0x012B60A4, 0x02306C44, 0x022D56A4
MODE = 0x01CBFB70
ASK = {"power switch": (18, 14), "sleep": (19, 13), "empty battery": (20, 15), "playback": (2, 4)}


def skip(g, at):
    """Leave out the one call at `at`. It returns 0."""
    def hook(*_): g.reg(66, 0); g.reg(PC, at + 4)
    cb, h = CODE_HOOK(hook), ctypes.c_size_t(); g.keep.append(cb)
    g.ok(g.lib.uc_hook_add(g.uc, ctypes.byref(h), 4, cb, None, at, at))


def posts(c):
    """Messages stock sends to other tasks: (code, payload)."""
    g, out = c.g, []

    def post(_task, m, *_):
        code, _, _, size, at = struct.unpack("<HBBII", g.get(m, 12))
        out.append((code, g.get(at, size)))
        return 0
    g.on(POST, post)
    return out


def job(g, order, n):
    g.put(JOB, bytes(0x80))
    g.u32(JOB, PHOTOS + n * STRIDE); g.u8(JOB + 4, order); g.u32(JOB + 8, 0x022CE5AC); g.u8(JOB + 0x38, 15)
    g.put(PHOTOS + n * STRIDE + 4, b"\xff")                 # no stage done yet


def stages(g, order):
    at = 0x02740844
    while g.r8(at) != order: at += 8
    at, out = g.w32(at + 4), []
    while g.r8(at) != 124: out.append(g.r8(at)); at += 1
    return out


def worker(make):
    """Every stage of every job fails once with every error code."""
    c = camera(make); g = c.g; sent = posts(c); plan = {}
    for a in (0x012B6624, 0x022963FC): g.on(a, lambda *_: 0)
    g.on(0x022F47E0, lambda *_: 0xFF)

    def dispatch(*_):
        op = plan["left"].pop(0)
        plan["ran"].append(op)
        g.reg(66 + 7, plan["code"] if op == plan["bad"] else 0)
        g.reg(PC, 0x02306DB4 if op != 123 else 0x023076E8)
    cb, h = CODE_HOOK(dispatch), ctypes.c_size_t()
    g.keep.append(cb)
    g.ok(g.lib.uc_hook_add(g.uc, ctypes.byref(h), 4, cb, None, 0x023078B8, 0x023078B8))
    ran = 0
    c.photo(2, 3)
    for order in ORDERS:
        ops = stages(g, order)
        for bad in ops[:-1]:
            for code in ERRORS:
                job(g, order, 2); sent.clear()
                plan.update(left=list(ops), ran=[], bad=bad, code=code)
                g.call(WORKER, JOB)
                assert plan["ran"] == ops[:ops.index(bad) + 1], "the job must stop at the failed stage"
                assert len(sent) == 1 and sent[0][0] == 0x9240, (order, bad, code, sent)
                _, frame, result, _, unit, who = struct.unpack("<IIBBHB", sent[0][1][:13])
                assert (frame, result, unit, who) == (PHOTOS + 2 * STRIDE, TOLD.get(code, code), 0xF7, order)
                ran += 1
    return ran


STOP_CB, LAYER, ROW = 0x8072000, 0x026CDA68, 0x02DC6DB0 + 46


def answer(c, sent, order, n, code):
    """The unit answers through stock's sender; the recorder's pump takes the message."""
    g = c.g; job(g, order, n); sent.clear()
    g.call(0x022CE5AC, JOB, 0xF7, code)
    (what, payload), = sent
    g.put(MSG, struct.pack("<HBBII", what, 0, 0, len(payload), MSG + 32)); g.put(MSG + 32, payload)
    assert g.call(PUMP, MSG) == 1


def unfinished(g):
    out = []
    while len(out) < 128 and g.w32(LIST + 8 * len(out)) != 0xFFFFFFFF: out.append(g.w32(LIST + 8 * len(out)))
    return out


def no_photos(g):
    for i in range(129): g.u32(LIST + 8 * i, 0xFFFFFFFF)
    g.u32(CONTROL + 0x4F8, 0)


def recorder(make):
    c = camera(make); g = c.g; sent = posts(c)
    for a in (0x012C85C4, 0x012E40F4, 0x022D54A4, 0x022EAC48, 0x02312138): g.on(a, lambda *_: 0)

    def ended(n, event, *_):
        assert event in (10, 11); c.ended.append(n)
        return 0
    c.ended = []; g.on(0x022E127C, ended)                   # the photo's own state machine: "all steps done"
    no_photos(g)
    c.pauses = []; g.on(DELAY, lambda ms, *_: c.pauses.append(ms) or 0)
    return c, sent


def take(c, n, files="RAW + JPEG"):
    """A single shot with Clarity: its job has begun, no file is written. Stock puts it in the list."""
    shot(c, n, files, card=False); assert c.g.call(0x022E0034, n, 0) == 0
    return schedule(c, n)


def go_on(c, n, last, fails=False):
    """The job of photo n runs on from stage 89 to `last`. A stage that fails gives nothing back."""
    for op in range(89, last + 1):
        if op > 89: c.stage(n, op, 0)                       # shot() has begun stage 89
        if op < last or not fails: c.stage(n, op, 2)


def end(c, n):
    """Stock frame end. Of the photo's own end, stock's memory release and its removal from the list run."""
    g = c.g; g.call(0x022D4EFC, n)
    while c.ended:
        done = c.ended.pop(0)
        g.call(0x022C2D34, done, 0); g.call(0x022E011C, done)


def settle(c):
    """Every unfinished photo gets its turn until nothing changes."""
    g, last = c.g, None
    while last != (last := unfinished(g)):
        for n in unfinished(g): g.call(0x022D4BA8, n)
        for n in unfinished(g): end(c, n)


def files_done(c, sent, n, code):
    """Compression and card writes answer with `code`; other units, which are modelled, are done."""
    g = c.g
    for order in (34, 37, 38):
        if bit(g, n, DONE, ORDERS[order]): continue         # not one of this photo's files
        answer(c, sent, order, n, code)
        assert bit(g, n, DONE, ORDERS[order]), "a failed job must count as answered"
    for i in range(241):
        if i not in (104, 141, 160, 216) and not bit(g, n, DONE, i): c.flag(n, DONE, i)


def ask(c):
    """The leave check on the card. 147: may leave now. 1: "not now"."""
    return c.g.call(c.g.sym["gfx_pro_clarity_leave_shooting"], 0) if c.g.sym else None


def failures(make):
    """Two photos with open jobs. Whatever fails, both must leave the list and leaving must be allowed again."""
    n = 0
    for files in ("RAW", "JPEG", "RAW + JPEG"):
        for code in ERRORS:
            for stages_, order in (((89, 89), (1, 2)), ((89, 89), (2, 1)), ((96, 96), (1, 2)), ((102, 89), (1, 2))):
                c, sent = recorder(make); g = c.g; g.on(0x0228BBFC, lambda *_: 147)
                assert take(c, 1, files) == (1, 0), "the next shot must be allowed early"
                take(c, 2, files); assert unfinished(g) == [2, 1]
                for k, last in zip((1, 2), stages_): go_on(c, k, last, True)
                for k in order:
                    assert ask(c) == 1
                    answer(c, sent, 6, k, code); assert bit(g, k, DONE, 104)
                assert ask(c) == 147, "only open Clarity jobs may hold the camera, not files that are not written"
                for k in order: files_done(c, sent, k, code); settle(c)
                assert unfinished(g) == [] and c.free() == 93, (files, code, stages_, unfinished(g), c.free())
                assert bit(g, 1, DONE, 160) and bit(g, 2, DONE, 160), "playback must be allowed"
                n += 1; g.lib.uc_close(g.uc)
    return n


def no_memory(make):
    """The second job finds no memory. It sleeps, and goes on when the first photo has ended with an error."""
    c, sent = recorder(make); g = c.g
    take(c, 1); take(c, 2); go_on(c, 1, 97, True); go_on(c, 2, 96)
    try: c.stage(2, 97, 0)
    except RuntimeError: assert c.waits == 1
    else: raise AssertionError("two jobs cannot both be past stage 96")
    answer(c, sent, 6, 1, 2); files_done(c, sent, 1, 2); settle(c)
    assert unfinished(g) == [2]
    for op in range(97, 103): c.stage(2, op, 0); c.stage(2, op, 2)
    answer(c, sent, 6, 2, 0); files_done(c, sent, 2, 0); settle(c)
    assert unfinished(g) == [] and c.free() == 93


def interrupted(make):
    """Stock's "stop writing to the card": files not begun are skipped. The jobs still answer and both photos end."""
    c, sent = recorder(make); g = c.g; g.on(0x0228BBFC, lambda *_: 147)
    take(c, 1); take(c, 2)
    told = []; g.on(STOP_CB, lambda *_: told.append(1) or 0); g.u32(CONTROL + 712704 + 0x5A8, STOP_CB)
    skip(g, 0x022DD384)
    for k in (1, 2): g.put(CONTROL + k * PHOTO + DONE + 12, (g.w32(CONTROL + k * PHOTO + DONE + 12) & ~2).to_bytes(4, "little"))
    g.call(0x022DD364, 2)
    assert told and g.r8(PHOTOS + STRIDE + 0x4197) and g.r8(PHOTOS + 2 * STRIDE + 0x4197), "both files are to be skipped"
    assert ask(c) == 1
    for k in (1, 2): answer(c, sent, 6, k, 0); files_done(c, sent, k, 0); settle(c)
    assert unfinished(g) == [] and ask(c) == 147


UI, EVENT, NOW, BUSY = 0x01CB6B70, 0x02DC6DB0, 0x02D6A80C, 0x01CBF4D8   # the screen's message, events, states, open requests
KEPT, CARD_BUSY, SAVE_ID = MODE + 0x132, 0x01CC0072, 0x01CBF184         # request kept, a stock "busy" byte, newest photo's number
BEGUN, SHOWN, LAST = (0x8053, 0x8056, 0x8058, 0x8069), (0x805D, 0x805C, 0x805E), 0x8029


class LiveView(Bench):
    """One mixer job of Live View and one of a photo. Its models are out of the way while `saved` is True."""
    def __init__(self, g):
        super().__init__(g); self.solo = {}
        for photo, live in ((1, 0), (0, 1)):                # each alone first: these are its own settings
            self.new(photo, live); assert self.until(self.over, self.photo, self.live) and not self.clashes()
        self.new(1, 1)

    def new(self, photo, live):
        g = self.g; g.put(MIXER, bytes(16)); g.u32(STEPS, 1000)
        if self.lock: g.put(self.lock, bytes(4 * len(FIELDS)))
        self.photo, self.live, self.second = Side("photo", photo, 1), Side("Live View", live), Side("photo 2", 0, 2)
        self.slow, self.long, self.job, self.irq, self.clock, self.dead = 50, None, None, False, 1000, None   # Live View's job takes 0.5 s
        self.hang = self.stuck_at = self.gave_at = None
        self.errors, self.began, self.settings, self.saved = 0, 1000, bytes(0xB0), True
        self.faults, self.ran = collections.Counter(), collections.Counter()

    def over(self): return self.photo.phase == self.live.phase == "end"
    def clashes(self): return sum(self.faults.values()) + self.errors + sum(not a for a in self.photo.answers)

    def until(self, done, *sides):
        """These sides run until `done`. False: not within 40 s."""
        self.saved = None
        for _ in range(4000):
            if done(): break
            for s in sides:
                if self.ready(s): self.go(s, 100000); break
            else: self.tick()
        self.saved = True
        return bool(done())


class Shooting:
    """Stock's shooting screen and stock's recorder, joined by their messages. One message at a time, as in stock's main loop."""
    def __init__(self, make, early=False, hold=False, live=False):
        def whole():                                        # stock's "this photo is finished" (0x022C7E38) runs here
            c = make(); g, on = c.g, c.g.on

            def shared(a, fn):
                """As g.on, but while a mixer job runs only the mixer test's own models act."""
                def hook(*_):
                    if self.mixer.saved is not True: return
                    g.reg(66, fn(*(g.reg(66 + i) for i in range(4))) or 0); g.reg(PC, g.reg(LR))
                cb, h = CODE_HOOK(hook), ctypes.c_size_t(); g.keep.append(cb)
                g.ok(g.lib.uc_hook_add(g.uc, ctypes.byref(h), 4, cb, None, a, a))
            self.mixer = LiveView(g) if live else None
            g.on = lambda a, fn: None if a == 0x022C7E38 else (shared if live else on)(a, fn)
            return c
        self.c, self.sent = c, sent = recorder(whole); g = self.g = c.g; self.hold = hold
        g.on(0x022595B4, self.finished)
        self.line, self.told, self.left, self.asked, self.refused, self.ids, self.next_early = [], [], [], [], 0, {}, []
        for a in (0x0118604C, 0x011869F0, 0x01159FD0, 0x01158954, 0x020B1EA8, 0x0116674C, 0x01191F00, 0x011F76A0, 0x01214048,
                  0x02128B50, 0x0115A59C, 0x020C1710, 0x012B6094, 0x0228F4E4, 0x02270B90): g.on(a, lambda *_: 0)
        g.on(0x02279E90, lambda *_: 1)
        skip(g, 0x022273D0)                                 # once the camera may leave, stock tells its display parts
        g.on(0x0115A664, lambda code, arg, *_: self.line.append((code, arg)) or 0)              # the screen to itself
        g.on(0x012CE108, lambda m, *_: self.told.append((g.w32(m), g.w32(m + 4))) or 0)         # recorder to screen
        g.on(0x0221CD50, lambda *_: self.left.append(g.r8(0x02D77FE0)) or 0)
        for i in range(17): g.u32(0x01CBF150 + 4 * i, 0x02000000 | i << 16)                     # as stock's 0x01178F90 leaves them
        # The recorder's own machines (0x032B9828): 5 = shooting, 6 at 10, 83 = ready. The screen has others, at 0x02D6A80C.
        for m, state in ((5, 3), (6, 10), (83, 0)): g.put(STATES + 2 * m, state.to_bytes(2, "little"))
        g.call(0x01F74AA8)                                  # stock sets up its screen, as at the start
        for m, state in ((0, 3), (23, 0)): g.put(NOW + 2 * m, state.to_bytes(2, "little"))
        g.u8(MODE + 0x128, 3); g.u8(MODE + 0x12B, 0); g.put(LAYER, (50).to_bytes(2, "little"))
        for a in (0x01C97EB8, 0x01CC1CEA): g.u8(a, 31 if early else 29)
        if early: g.on(0x011923A8, lambda *_: 135)          # as on a camera: Playback is asked for before the file is done

    def busy(self): return self.g.w32(BUSY) | self.g.w32(BUSY + 4) << 32

    def finished(self, code, _size, at, *_):
        """What stock's recorder tells itself. 0x9158 is the photo's end, and makes stock send the screen 0x8029."""
        if code == 0x9158: self.line += [] if self.hold else [(LAST, self.g.w32(at))]
        return 0

    def plain(self, n):
        shot(self.c, n, "RAW + JPEG", clarity=0, card=False); assert self.c.g.call(0x022E0034, n, 0) == 0
        return schedule(self.c, n)[0]

    def end(self):
        """Stock's frame end for every unfinished photo, with the photo's own state machine, until nothing changes."""
        g, last = self.g, None
        while last != (last := unfinished(g)):
            for n in unfinished(g): g.call(0x022D4BA8, n)
            for n in unfinished(g):
                g.call(0x022D4EFC, n)
                while self.c.ended:
                    n = self.c.ended.pop(0); g.put(0x034E9C2C, n.to_bytes(2, "little"))
                    g.put(0x032A056C + 6 * n, struct.pack("<HHH", 0, 1, 1)); g.call(0x022E1114, n, 10)      # picture taken, being saved

    def press(self, n, clarity=True):
        """Full press. Stock's own code numbers the photo, counts it and sets the busy word."""
        g, last = self.g, self.g.w32(SAVE_ID)
        g.put(EVENT + 58, (1).to_bytes(2, "little")); g.call(0x01F3EC80, 29)
        if g.w32(SAVE_ID) == last: assert g.r8(KEPT); return                # stock starts no photo once it is to leave
        self.ids[n] = g.w32(SAVE_ID); self.next_early.append(take(self.c, n)[0] if clarity else self.plain(n))
        g.u32(CONTROL + n * PHOTO + 0xA7A8, 0x022857E8)     # stock's own listener for stills, and the photo's number
        for o in range(0xA7B0, 0xA7CC, 4): g.u32(CONTROL + n * PHOTO + o, self.ids[n])
        assert self.ids[n] == 0x020D0000 + n and self.busy() == 0x2000, "one photo being saved is 0x2000, as measured"

    def request(self, why):
        g = self.g; act, self.mode = ASK[why]
        g.put(UI, struct.pack("<III", 1, 0, 0)); g.call(0x0211E39C, act)
        assert g.r8(MODE + 0x12B) == self.mode and g.r8(KEPT) == 1 and self.line[-1][0] == 0xA005

    def turn(self, code, ident):
        g = self.g; self.sent.clear(); g.put(UI, struct.pack("<III", code, ident, 0))
        for f, a in ((0x01158C54, (0, 0, 0, 0)), (0x021202C4, ()), (0x0212FECC, ()), (0x01F40048, ())): g.call(f, *a)
        for payload in [p for k, p in self.sent if k == 0x201]:
            self.asked.append((payload[:12], self.busy() & ~2)); self.told.clear()
            g.put(0x02D60748, struct.pack("<HBBII", 0x201, 0, 0, 16, 0) + payload); g.call(0x02218750, 0)
            assert len(self.told) + len(self.left) == 1, "the recorder must answer every request once"
            if self.told:
                assert self.told[0][0] == 0x8054 and g.r8(STATES + 10) == 3, "refused: \"not now\", and it stays in shooting"
                self.refused += 1; self.line += self.told

    def run(self, rounds=3):
        """Until nothing is waiting. While the recorder says no and nothing is being saved, stock asks again and again."""
        stop = self.refused + rounds
        while self.line and not self.left and self.refused < stop: self.turn(*self.line.pop(0))

    def tell(self, n, codes): self.line += [(code, self.ids[n]) for code in codes]

    def step(self, what, n, code=0):
        c, g = self.c, self.g
        if what in ("press", "plain"):                      # "plain": CLARITY 0, so this photo has no job
            self.press(n, what == "press")
            if n in self.ids: self.tell(n, BEGUN)
        elif n not in self.ids: return
        elif what == "job":
            go_on(c, n, 96 if code else 102, bool(code)); answer(c, self.sent, 6, n, code); c.flag(n, DONE, 199)
            if schedule(c, n)[0]: g.call(0x0228BBFC, 1)
        elif what == "shown": self.tell(n, SHOWN)
        elif what == "files": files_done(c, self.sent, n, code); self.end()
        elif what == "forged": self.tell(n, (LAST,))


ONE = [("press", 1), ("job", 1), ("shown", 1), ("files", 1)]
SOON = [("press", 1), ("shown", 1), ("job", 1), ("files", 1)]                           # playback asks too early: "not now" while busy
AFTER = ONE[:3] + [("press", 2)] + ONE[3:] + [("job", 2), ("shown", 2), ("files", 2)]   # two photos with OFF
TWO = ONE[:1] + [("press", 2)] + ONE[1:] + [("job", 2), ("shown", 2), ("files", 2)]
SLOW = ONE[:1] + [("press", 2)] + ONE[1:3] + [("job", 2), ("shown", 2)] + ONE[3:] + [("files", 2)]
TWO_SOON = ONE[:1] + [("press", 2), ("shown", 2)] + ONE[1:] + [("job", 2), ("files", 2)]
OVERTAKES = ONE[:1] + [("press", 2), ("job", 2), ("shown", 2), ("files", 2)] + ONE[1:]  # photo 2 is done long before photo 1
PLAIN = ONE[:1] + [("plain", 2), ("shown", 2), ("files", 2)] + ONE[1:]                  # and has no job at all
FORGED = ONE[:1] + [("press", 2), ("job", 2), ("shown", 2), ("forged", 2)] + ONE[1:] + [("files", 2)]
WAYS = [(why, False) for why in ASK] + [("playback", True)]


def leave(make, why, early, steps, at, byte=0, opened=0, hold=False, code=0):
    """The request comes after step `at`. Returns the step at which the camera left (None: never), and what happened."""
    s = Shooting(make, early, hold); g = s.g; gone = None
    for i, (what, n) in enumerate(steps):
        s.step(what, n, code); s.run()
        if i == at:
            g.u8(CARD_BUSY, byte)
            if opened: assert g.call(0x0211F7C8, opened) >> 16 == opened >> 16
            s.request(why); s.run()
        if s.left: gone = i; break
    still = unfinished(g)
    if s.left:
        assert s.left == [2] and int.from_bytes(g.get(STATES + 10, 2), "little") == 4 and g.r8(MODE + 0x12B) == s.mode
        for what, n in steps[gone + 1:]:                    # what was still open must be finished afterwards
            if what in ("job", "files"): s.step(what, n, code)
        assert unfinished(g) == [], "every photo must be finished after the screen has left"
    out = gone, s.refused, [word for _, word in s.asked], still, s.next_early, s.c.pauses
    g.lib.uc_close(g.uc)
    return out


def served(make, name, steps, ways=WAYS, **more):
    """Every request, after every step. None may be lost. Returns what happened, and how often "not now" came while busy."""
    out, no = {}, 0
    for why, early in ways:
        for at in range(len(steps)):
            r = out[why, early, at] = leave(make, why, early, steps, at, **more); gone, refused, words, still, _, _ = r
            assert gone is not None, (name, why, early, steps[at], more, r, "the request is lost")
            if not early: assert refused == 0 and words == [0] and still == [], (name, why, steps[at], r)
            assert refused == len(words) - 1 and all(w == 0x2000 for w in words[:-1])
            no += refused
    return out, no


def shares(make, why, early, at, hold=False):
    """AHEAD lets the next shot start early, then Live View begins to use the mixer and has it when the photo needs it.
    The request comes after step `at` of SOON, in that moment. Returns whether it was served, "not now" there, and clashes."""
    s = Shooting(make, early, hold, live=True); g, b = s.g, s.mixer
    s.step("press", 1); s.run()
    g.u8(0x01C97EB8 + 0x553, 2); g.u8(0x01C97EB8 + 0x554, 1)            # PERFORMANCE on BOOST, EVF RESOLUTION PRIORITY
    assert b.until(lambda: b.job, b.live) and b.job[0] == "Live View"
    if not b.lock:                                          # stock: nothing makes the photo wait
        b.until(lambda: b.photo.phase == "end", b.photo); out = False, 0, b.clashes()
        g.lib.uc_close(g.uc)
        return out
    assert s.next_early == [1], "AHEAD must have let the next shot start early"
    assert b.until(lambda: b.field("photo_waits"), b.photo)
    assert b.field("owner") & 3 == 2 and not b.photo.answers, "Live View has the mixer, the photo waits"
    if at: s.step("shown", 1); s.run()
    s.request(why); s.run(); refused = s.refused
    assert not s.left and b.job[0] == "Live View" and unfinished(g) == [1], "the camera left with the photo's job waiting"
    assert all(w == 0x2000 for _, w in s.asked) and len(s.asked) == refused
    assert b.until(b.over, b.live, b.photo), "a mixer job waits for ever"
    assert all(b.photo.answers) and b.ran == {"Live View": 1, "photo": 1} and not b.clashes(), (b.photo.answers, b.ran, b.faults)
    assert not (b.field("owner") or b.field("photo_gave_up") or b.field("live_skipped")), "the lock must be free, and nobody gave up"
    s.run(); assert not s.left, "the photo is not saved yet"
    if not at: s.step("shown", 1); s.run()
    for what in ("job", "files"): s.step(what, 1); s.run()
    assert unfinished(g) == [], "the photo must be finished"
    if s.left: assert s.left == [2] and g.r8(MODE + 0x12B) == s.mode
    out = bool(s.left), refused, b.clashes()
    g.lib.uc_close(g.uc)
    return out


def closes(make):
    """The recorder's own close, stock's main state machine: refused until no photo is unfinished."""
    c = camera(make); g = c.g; seen = []; no_photos(g)
    for a in (0x012C85C4, 0x012E40F4, 0x022E127C, 0x0119E224, 0x02312128, 0x022CF1B0, 0x022DB9B8, 0x022C5A14, 0x022CAF38, 0x022C63BC, 0x022C642C, 0x022C694C, 0x022C6978, 0x023127EC,
              0x02311FD8, 0x02312100, 0x022CBCE0, 0x022CAFC8, 0x022C6A98, 0x022C31C0): g.on(a, lambda *_: 0)
    g.on(0x022DEE58, lambda *_: seen.append("closed") or 0); g.on(0x022DE2B0, lambda *_: seen.append("refused") or 0)
    for n in (1, 2): assert g.call(0x022E0034, n, 1) == 0
    for i, v in ((0, 3), (1, 1), (5, 1)): g.put(0x02D6F838 + 2 * i, v.to_bytes(2, "little"))

    def message(m):
        g.put(0x03995088, m.to_bytes(2, "little")); g.call(0x022BCE1C, 0)
    for n in (1, 2):
        message(0x114F); assert seen == ["refused"] * n
        g.call(0x022E011C, n); message(0x116C)
    message(0x114F); assert seen == ["refused", "refused", "closed"]


def full(what, expected, run):
    """No case may be left out silently."""
    assert run == expected, f"{what}: expected {expected}, run {run}"
    return f"expected {expected}, run {run}"


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    for o in ("--stock-ram", "--cfgdata"): p.add_argument(o, type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    print("card", a.card)
    for f in sorted(a.card.iterdir()):
        if f.is_file(): print(" ", hashlib.sha256(f.read_bytes()).hexdigest(), f.name)
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp); lib.uc_close.argtypes = [ctypes.c_void_p]

        def stock(): return Camera(Guest(lib, ram, cfg))
        print("stock worker: failures at every stage with every code, each answered once:", full("failures", 252, worker(stock)))
        closes(stock); print("stock recorder: close is refused until both photos are finished")
        print("Recorder machines are read and set at 0x032B9828 (6 at 10 is the recorder's), the screen's at 0x02D6A80C.")
        old = {name: served(stock, name, steps) for name, steps in (("ONE", ONE), ("SOON", SOON), ("AFTER", AFTER))}
        assert old["SOON"][1] and not old["ONE"][1], "\"not now\" while the busy word is 0x2000 must really happen here"
        print(f"stock: requests, all served: {full('requests', 80, sum(len(o) for o, _ in old.values()))}; {sum(n for _, n in old.values())} times \"not now\" with the word at 0x2000, each asked again")
        for why in ASK: assert leave(stock, why, False, ONE, 1, hold=True)[0] is None, (why, "the control must lose the request")
        print("control: the photo's last message held back: the request is lost, and this test sees it")
        assert shares(stock, "playback", False, 0)[2], "stock has no lock: the two mixer jobs must clash here"
        print("control: Live View and a photo on the mixer at the same time clash in stock, and this test sees it")
        for slot in "ab":
            def maker(speed):
                def make():
                    c = Camera(Guest(lib, ram, cfg, a.card, slot))
                    val = c.g.sym["gfx_pro_native_menus_get_val"]
                    c.g.call(val, 0); c.g.run(0x0215DEBC, 0x7FF00000, (0x7DD, speed))
                    assert c.g.call(val, 8) == speed
                    return c
                return make
            make = maker(1)
            print(f"slot {slot}: two failing photos, both leave the list, leaving is allowed again: {full('pairs', 108, failures(make))}")
            no_memory(make); interrupted(make)
            print(f"slot {slot}: no memory for the second job, and card writing stopped by the camera: both photos end")
            off = maker(0)
            for name, steps in (("ONE", ONE), ("SOON", SOON), ("AFTER", AFTER)):
                assert served(off, name, steps) == old[name], (name, "OFF must be stock")
            print(f"slot {slot}: OFF: exactly as stock")
            for why in ASK:
                assert leave(make, why, False, FORGED, 1)[0] is None and leave(make, why, False, TWO, 1, hold=True)[0] is None, (why, "the control must lose the request")
            print(f"slot {slot}: controls with AHEAD: last messages held back, or sent for photo 2 while photo 1 is open: lost, and this test sees it")
            count = no = 0
            for name, steps in (("ONE", ONE), ("SOON", SOON), ("AFTER", AFTER), ("TWO", TWO), ("SLOW", SLOW), ("TWO_SOON", TWO_SOON), ("OVERTAKES", OVERTAKES), ("PLAIN", PLAIN)):
                for code in (0, 2) if name in ("TWO", "OVERTAKES") else (0,):
                    out, n = served(make, name, steps, code=code); count += len(out); no += n
                    if name == "TWO_SOON": assert n, "two jobs: \"not now\" while busy must really happen"
                    if name == "TWO": assert all(r[4] == [1, 0] for (_, _, at), r in out.items() if at), "photo 2 begins before job 1 is over, a third must wait"
            print(f"slot {slot}: AHEAD, one and two photos: requests, all served, all photos finished: {full('requests', 355, count)}; {no} times \"not now\", each asked again")
            lost = [shares(make, why, early, 1, hold=True)[0] for why, early in WAYS]
            assert not any(lost), "the control must lose the request"
            got = [shares(make, why, early, at) for why, early in WAYS for at in (0, 1)]
            assert all(gone for gone, _, _ in got), "a request made while Live View has the mixer is lost"
            no = sum(n for _, n, _ in got); assert no, "\"not now\" while Live View has the mixer must really happen"
            print(f"slot {slot}: AHEAD, the photo waits for Live View's mixer job: requests, all served afterwards: {full('requests', 10, len(got))}; {no} times \"not now\" meanwhile. Last message held back, all lost: {full('controls', 5, len(lost))}")
            count = 0
            for speed, steps in ((0, SOON), (1, SOON), (1, TWO_SOON), (1, OVERTAKES)):
                for more in ({"byte": 1}, {"opened": 0x01090000}, {"opened": 0x01240000}, {"opened": 0x01250000}): count += len(served(maker(speed), "busy", steps, **more)[0])
            print(f"slot {slot}: the same with byte 0x01CC0072 set, and with a request 0x0109, 0x0124 or 0x0125 left open, all served: {count} requests")


if __name__ == "__main__":
    main()
