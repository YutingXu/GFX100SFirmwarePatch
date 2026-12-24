# SPDX-License-Identifier: GPL-2.0-only
"""One press, a whole series: the shutter-button side of LIVE ND, STAR TRAILS and HDR, in both slots.

Same set-up as replay_shoot_gate.py. The hook runs from its real call site, and stock's own test for "no photo is
taken or saved" (0x0210098C) runs as ARM code over modelled marks. The model takes a photo at every full press that
reaches stock, holds the marks for as long as it is taken and saved, and reports the saved RAW as the photo worker does.
Every event goes the way it goes in the camera: the gate first, then stock's own note of the keys (0x02120334) on what the
gate left. The model of the merge asks the packaged pro_ser_leaving whether to go on. No key state is written by the test.
"""
import random, struct, sys
import replay_shoot_gate as R
from replay_shoot_gate import DN1, DN2, UP1, UP2, IN, S1, S2, REL
F = {n: 4 * i for i, n in enumerate("state ended mode option count taken shown why result code open first number packed broken frames".split())}
IDLE, TAKING, ARMED, MERGING = range(4)
STOPPED, NEEDS_ES, NEEDS_RAW, NEEDS_3, LOST, NEEDS_CONT, NEEDS_BOTH = range(32, 39)
ND, PAIR, TRAILS = 1, 2, 4
MARK, NOTE, ROWS = 0x7C0A000, 0x02120334, 0x7C0A010
POWER, PLAY, CARD, DOOR = 6, 0x0A, 0x0E, 0x2032


class Cam(R.Cam):
    def __init__(s, slot):
        super().__init__(slot)
        s.e.w32(0x115966C, 0xE59F0004, 0xE5900000, 0xE12FFF1E, MARK); s.e.w32(MARK, 0)
        s.e.stub(0x2123E70)                                  # stock's wish for a new picture
        # Stock's stored settings: FRAMES 0x4F8 and 1 FRAME/CONTINUOUS 0x4FB of AE BKT SETTING. Stock's own code turns them into rows.
        s.e.w32(0x1021470, 0xE59F2020, 0xE1500002, 0x059F201C, 0x05920000, 0x012FFF1E, 0xE59F2014, 0xE1500002, 0xE59F2010, 0xE5920000, 0xE12FFF1E,
                0x4F8, ROWS, 0x4FB, ROWS + 4)
        s.ae_bkt(4, 1)
        s.cap = s.sym["g_pro_cap"]; s.e.w(s.cap, bytes(136)); s.e.w(IN + 0x8A, b"\1")
        s.until = None; s.photos = 0; s.taking, s.saving, s.merging = 100, 1500, 20000; s.refuse = 0; s.raw = 1; s.delay = 30
        s.bracket = 1; s.busy_at_press = 0; s.packed = 0
        s.e.w(0x01CBFC9B, b"\0"); s.e.w(0x01CC0036, b"\0")
        for i, m in ((S1, REL), (S2, REL), (PLAY, REL), (CARD, 0), (DOOR, REL), (0x3001, 0)): s.note(i, m)
        s.clear()
    def ae_bkt(s, frames, continuous): s.e.w32(ROWS, frames, continuous)
    def note(s, i, m=0):
        s.e.w32(R.EV, i, 0); s.e.w(R.EV + 8, struct.pack("<H", m)); s.e.call(NOTE)
    def event(s, i, sub=0, m=0):
        got = super().event(i, sub, m)
        if s.e.r32(R.EV): s.e.call(NOTE)
        return got
    def leave(s): return s.e.call(s.sym["pro_ser_leaving"])
    def get(s, n): return s.e.r32(s.cap + F[n])
    def set(s, n, v): s.e.w32(s.cap + F[n], v)
    def choose(s, mode, opt): assert s.e.call(s.sym["pro_ser_select"], mode, opt) == 1
    def on_stock(s, u, a, n, d):
        i, sub = s.e.r32(R.EV, 2); m = struct.unpack("<H", s.e.r(R.EV + 8, 2))[0]
        s.seen.append((i, sub, m))
        if i == S2 and m == 0 and not sub:
            s.busy_at_press += s.until is not None
            if s.photos != s.refuse - 1: s.begin = s.now + s.delay; s.until = s.begin + s.bracket * s.taking + s.saving; s.mine = 0
            s.photos += 1
    def step(s, ms):
        end = s.now + ms
        while s.now < end:
            s.run(10)
            if s.until is None: continue
            on = s.now >= s.begin; s.e.w32(MARK, int(on))
            s.e.w(0x01CC27BC, bytes([1 if on and s.now < s.begin + s.taking else 0]))
            for k in range(s.bracket):
                if on and s.mine == k and s.now >= s.begin + (k + 1) * s.taking:
                    s.mine += 1; s.set("frames", s.get("frames") + 1)
                    armed = s.get("state") == ARMED or (s.get("mode") == PAIR and s.get("state") == TAKING and s.get("frames") == 3)
                    if armed: s.set("state", MERGING); s.until += s.merging; s.merge_end = s.now + s.merging; s.e.call(s.sym["pro_ser_watch"])
            if s.get("state") == MERGING and s.leave():
                s.set("state", IDLE); s.set("why", STOPPED); s.set("ended", s.get("ended") + 1); s.until = s.now + s.saving
            if s.get("state") == MERGING and s.now >= s.merge_end:
                s.set("state", IDLE); s.set("why", 0); s.set("ended", s.get("ended") + 1)
            if s.now >= s.until:
                s.until = None; s.e.w32(MARK, 0)
                if s.get("state") in (TAKING, ARMED) and s.raw:
                    s.set("taken", s.get("taken") + 1)
                    if s.packed: s.set("packed", 1)
    def press(s, hold=0):
        s.key(S1); s.key(S2)
        if not hold: s.key(S2, 1); s.key(S1, 1)
    def idle(s): return not s.timers and s.get("state") == IDLE
    def fresh(s): s.clear(); s.photos = 0
    def paired(s):
        """Stock sees every press once and every release after its press. Once battery, heat or sleep has the camera, the
        gate leaves every event alone, so the owner's own release can come after ours: a second release, never a press."""
        down = {S1: 0, S2: 0}; off = s.e.r32(s.sym["g_ss_state"]) != 0
        for i, m in s.real():
            if i in down:
                if off and m == REL and not down[i]: continue
                assert down[i] == (m == REL), s.real(); down[i] = m != REL
        assert not any(down.values()), s.real()


def series(c):
    for mode in (ND, TRAILS):
        for opt in range(1, 5):
            for hold in (0, 1):
                c.fresh(); c.choose(mode, opt); c.press(hold); n = 2 ** max(opt, 2 if mode == TRAILS else 1) + 1;  # STAR TRAILS 2 of an older build counts as 4
                c.step(n * 2500 + 25000)
                if hold: c.key(S2, 1); c.key(S1, 1)
                assert c.real() == [DN1] + [DN2, UP2] * n + [UP1], (mode, opt, hold, c.real())
                assert c.photos == n and not c.busy_at_press and c.idle() and c.get("why") == 0 and c.get("ended"), c.photos
                assert c.get("count") == n - 1 and c.get("taken") == n - 1
    # Long exposures and a self-timer
    for c.taking, c.delay in ((30000, 30), (100, 10000)):
        c.fresh(); c.choose(ND, 1); c.press(); c.step(3 * (c.taking + c.delay + 2000) + 25000)
        assert c.photos == 3 and c.idle() and c.real() == [DN1] + [DN2, UP2] * 3 + [UP1], c.real()

def ordinary(c):
    """Not one event differs when no series is wanted or possible."""
    plain = [DN1, DN2, UP2, UP1]
    def one(why=None):
        c.fresh(); n = c.get("ended"); c.press(); c.step(4000)
        assert c.real() == plain and c.photos == 1 and c.idle(), c.real()
        assert c.get("ended") == n + (why is not None) and (why is None or c.get("why") == why)
    one(); c.choose(ND, 2)
    for drive in (1, 2, 5, 0xB): c.e.w32(IN + 4, drive); one()
    c.e.w32(IN + 4, 0); c.e.w(IN + 0x8A, b"\0"); one(NEEDS_ES); c.e.w(IN + 0x8A, b"\1")
    c.e.w32(0x01CBF518, 0x04000000); one(); c.e.w32(0x01CBF518, 0)       # movie
    c.choose(PAIR, 1); one()                                               # HDR in single drive
    c.choose(ND, 1); c.bulb(); c.exposing_after = 1; one(); c.e.w32(IN + 0x84, 50)
    c.event(S2, 0x110); assert c.idle()                                    # a key made by software

def off_writes_nothing(slot):
    """With every mode OFF no power, Playback, ring or card event leaves a trace in the gate or the capture."""
    for ev in ((POWER, 0), (POWER, REL), (0xA00B, 0), (0xA05D, 0), (0xA002, 0), (0x3000, 0), (0x3001, 0), (PLAY, 0), (0x2004, 0), (0x2005, 0),
               (0x2006, 0), (CARD, 0), (CARD, REL), (DOOR, 0)):
        c = Cam(slot); a, z = (c.sym[n] for n in ("g_shoot_gate", "g_pro_cap")); look = lambda: (c.e.r(a, 128), c.e.r(z, 136)); was = look()
        c.event(ev[0], 0, ev[1]); assert look() == was, ev

def stops(c):
    c.choose(ND, 3)
    for again in (S1, S2):                                                 # a new press ends it
        c.fresh(); c.press(); c.step(4000); n = c.photos; assert n in (2, 3)
        c.key(again); c.key(again, 1); c.step(20000)
        assert c.photos == n and c.idle() and c.get("why") == STOPPED and c.real()[-1] == UP1 and c.real().count(UP1) == 1, c.real()
        assert c.real().count(DN2) == c.real().count(UP2)
        c.fresh(); c.press(); c.step(45000); assert c.photos == 9 and c.idle(), "and the next series is complete"
    # Held all the time, then S2 again without letting S1 go: stock gets S1 first
    c.choose(ND, 1); c.fresh(); c.press(1); c.step(40000); c.key(S2, 1); c.clear(); c.photos = 0; c.key(S2); assert c.real() == [DN1, DN2]
    c.key(S2, 1); c.key(S1, 1); c.step(40000); assert c.photos == 3 and c.real() == [DN1] + [DN2, UP2] * 3 + [UP1], c.real()
    def good():
        c.e.w32(c.sym["g_ss_state"], 0); c.choose(ND, 1); c.fresh(); c.press(); c.step(30000)
        assert c.photos == 3 and c.idle() and c.get("why") == 0, "the next series is complete"
        c.choose(ND, 3)
    good()
    for ev in ((6, 0), (0x2004, 0), (0xA002, 0), (0xA00B, 0), (0xA05D, 3), (0x3000, 0), (6, REL)):  # power, battery, heat, sleep, Playback
        c.fresh(); c.press(); c.step(4000); n = c.photos; i, m = ev
        got = c.event(i, 0, m); assert got[0] == i and (i > 0x6000 or got[2] == m), "the event itself is as it was"
        c.drain(); c.step(20000); assert c.photos == n and c.idle() and c.get("why") == STOPPED, ev; good()
    for what, on, off in ((0x01CBFC9B, 4, 0), (0x01CBFC98, 4, 3), (IN + 4, 1, 0), (IN + 0x8A, 0, 1), (0x01CBF51B, 4, 0)):
        c.fresh(); c.press(); c.step(4000); n = c.photos; c.e.w(what, bytes([on])); c.step(20000); c.e.w(what, bytes([off]))
        assert c.photos == n and c.idle() and c.get("why") == STOPPED, hex(what); good()
    c.fresh(); c.press(); c.step(4000); n = c.photos; c.choose(ND, 0); c.step(20000); assert c.photos == n and c.idle(); c.choose(ND, 3)
    # Compressed RAW, RAW off, a photo that was not saved, a full card
    c.packed = 1; c.fresh(); c.press(); c.step(20000); assert c.photos == 1 and c.get("why") == 1; c.packed = 0
    c.raw = 0; c.fresh(); c.press(); c.step(20000); assert c.photos == 1 and c.get("why") == NEEDS_RAW; c.raw = 1
    c.fresh(); c.press(); c.step(2500); c.raw = 0; c.step(20000); c.raw = 1; assert c.photos <= 3 and c.get("why") == LOST
    c.fresh(); c.refuse = 3; c.press(); c.step(40000); c.refuse = 0; assert c.photos == 3 and c.get("why") == LOST and c.idle()
    assert c.real()[-2:] == [UP2, UP1] and not c.busy_at_press

def merging(c):
    """While the last photo is merged a press stops the merge, and stock never sees it."""
    for full in (0, 1):
        c.choose(ND, 1); c.fresh(); c.press(); c.step(6000); assert c.get("state") == MERGING
        n = len(c.real()); c.key(S1)
        if full: c.key(S2); c.key(S2, 1)
        c.key(S1, 1); c.step(50); assert c.get("state") == IDLE and c.get("why") == STOPPED, "HALF PRESS TO STOP"
        c.step(30000); assert c.idle() and len(c.real()) == n and c.photos == 3
    c.choose(ND, 1); c.fresh(); c.press(1); c.step(6000); assert c.get("state") == MERGING
    c.key(S2, 1); c.key(S1, 1); c.step(30000); assert c.idle() and c.get("why") == 0, "letting go does not stop it"
    c.fresh(); c.choose(ND, 0); c.press(); assert c.real() == [DN1, DN2, UP2, UP1]

# ---- every way to stop, at every stage ----

def until(c, f, ms=60000):
    for _ in range(ms // 10):
        if f(): return
        c.step(10)
    assert 0, "stage not reached"
def queued(c):
    """Runs until the gate has just put its own full press into the queue, and leaves it there."""
    drain, hit = c.drain, []
    def held():
        out = []
        while c.q:
            if c.photos and c.q[0][0] == 0xAFF1 and c.q[0][1] & 0xFFF == S2: hit.append(1); return out
            out.append(c.event(*c.q.pop(0)))
        return out
    c.drain = held
    until(c, lambda: hit); c.drain = drain
exposing = lambda c: c.e.r8(0x01CC27BC) == 1
def stage_first(c): assert c.photos == 1 and not exposing(c)
def stage_exposing(c): until(c, lambda: exposing(c))
def stage_saving(c): until(c, lambda: exposing(c)); until(c, lambda: not exposing(c)); c.step(200)
def stage_between(c): until(c, lambda: c.photos == 2)
def stage_middle(c): until(c, lambda: c.photos == 2 and exposing(c)); until(c, lambda: not exposing(c)); c.step(200)
def stage_last(c): until(c, lambda: c.get("state") == ARMED and c.photos == 5)
def stage_merging(c): until(c, lambda: c.get("state") == MERGING); c.step(300)
def stage_merged(c): until(c, lambda: c.get("state") == IDLE)
STAGES = dict(first=stage_first, exposing=stage_exposing, saving=stage_saving, queued=queued, between=stage_between, middle=stage_middle,
              last=stage_last, merging=stage_merging, merged=stage_merged)

def post(c, *keys):
    """Ahead of anything of ours that is still in the queue."""
    c.q[:0] = [(i | m, 0) for i, m in keys]; c.drain()
def poke(at, v): return lambda c, hold: (c.e.w(at, bytes([v])), c.drain())
def let_go(hold): return [UP2, UP1] if hold else []
WAYS = {
    "half press": lambda c, hold: post(c, *let_go(hold), DN1),
    "full press": lambda c, hold: post(c, *let_go(hold), DN1, DN2),
    "S2 again": lambda c, hold: post(c, UP2, DN2) if hold else post(c, DN1, DN2),
    "full press and release": lambda c, hold: post(c, *let_go(hold), DN1, DN2, UP2, UP1),
    "PLAY": lambda c, hold: post(c, (PLAY, 0)), "Playback": lambda c, hold: post(c, (0x3000, 0)),
    "power off": lambda c, hold: post(c, (POWER, REL)), "power key": lambda c, hold: post(c, (POWER, 0)),
    "ring off": lambda c, hold: post(c, (0x2004, 0)), "movie position": lambda c, hold: post(c, (0x3000, 0), (0x3001, 0)),
    "battery": lambda c, hold: post(c, (0xA00B, 0)), "heat": lambda c, hold: post(c, (0xA05D, 0)), "sleep": lambda c, hold: post(c, (0xA002, 0)),
    "card door": lambda c, hold: post(c, (DOOR, 0)), "card out": lambda c, hold: post(c, (CARD, REL)),
    "next mode": poke(0x01CBFC9B, 4), "other screen": poke(0x01CBFC98, 5), "movie": poke(0x01CBF51B, 4),
    "drive": poke(IN + 4, 1), "shutter": poke(IN + 0x8A, 0), "mode off": lambda c, hold: (c.choose(ND, 0), c.drain()) }
SETTING = ("drive", "shutter", "mode off")                       # these end the taking. They do not concern the last photo

def one_stop(slot, mode, stage, way, hold):
    c = Cam(slot)
    if mode == PAIR: c.e.w32(IN + 4, 5); c.bracket = 3
    c.choose(mode, 1 if mode == PAIR else 2); c.fresh(); c.press(hold)
    STAGES[stage](c); n = c.photos; before = c.get("state"), c.get("ended")
    WAYS[way](c, hold)
    if stage not in ("last", "merging", "merged") or way not in SETTING: c.step(100)
    c.step(60000)
    # Whatever is still down is let go
    held = {S1: 0, S2: 0}
    if hold: held = {S1: 1, S2: 1}
    if way == "half press": held = {S1: 1, S2: 0}
    if way in ("full press", "S2 again"): held = {S1: 1, S2: 1}
    if way == "full press and release": held = {S1: 0, S2: 0}
    for i in (S2, S1):
        if held[i]: c.key(i, 1)
    c.step(1000)
    assert c.photos == n, f"{c.photos - n} more photos"
    late = way in SETTING and (stage in ("last", "merging", "merged") or mode == PAIR)
    assert not c.timers and c.get("state") == IDLE and c.get("ended") > (before[1] if stage != "merged" else before[1] - 1), "still on"
    assert c.get("why") == (0 if late or stage == "merged" else STOPPED), c.get("why")
    c.paired()

def everywhere(slot):
    n = 0
    for mode in (ND, PAIR):
        for stage in STAGES:
            if mode == PAIR and stage in ("queued", "between", "middle", "last"): continue      # stock runs a bracket by itself
            for way in WAYS:
                if mode == PAIR and way == "mode off": continue
                for hold in (0, 1):
                    try: one_stop(slot, mode, stage, way, hold); n += 1
                    except AssertionError as x: raise AssertionError(f"mode {mode}, {stage}, {way}, held {hold}: {x}")
    print(f"  {n} stops", flush=True)

def saving_first(c):
    """A press while an earlier photo is on its way to the card takes an ordinary photo, and says why."""
    for mode, drive in ((ND, 0), (TRAILS, 0), (PAIR, 5)):
        c.e.w32(IN + 4, 0); c.choose(ND, 0); c.fresh(); c.press(); c.step(300); assert c.until
        c.choose(mode, 1); c.e.w32(IN + 4, drive); n = c.get("ended"); c.press()
        assert c.get("state") == IDLE and not c.timers and c.get("ended") == n + 1 and c.get("why") == 5 and c.photos == 2; c.step(9000)
        assert c.photos == 2 and c.idle(); c.paired()
    c.e.w32(IN + 4, 0); c.choose(ND, 1); c.fresh(); c.press(); c.step(40000); assert c.photos == 3 and c.get("why") == 0

# ---- the four faults of the first version, one by one ----

def stopping_full_press(slot):
    c = Cam(slot); c.choose(ND, 3); c.fresh(); c.press(); c.step(4000); n = c.photos
    c.press(); c.step(45000); assert c.photos == n, f"{c.photos - n} more photos after a full press meant to stop"
def stop_before_our_press(slot):
    for ev in ((0x3000, 0), (PLAY, 0), (POWER, 0), (POWER, REL), (S1, 0)):
        c = Cam(slot); c.choose(ND, 3); c.fresh(); c.press(); queued(c); n = c.photos
        post(c, ev); c.step(20000); assert c.photos == n, f"{c.photos - n} photo after {ev}"
def power_before_our_hand_back(slot):
    """S1 has stayed down since a series. S2, then an event that ends it all, before our S1 and S2 come out of the queue."""
    for ev in ((POWER, 0), (POWER, REL), (0xA00B, 0), (0xA05D, 0), (0xA002, 0), (0x3000, 0), (PLAY, 0), (0x2004, 0), (CARD, REL), (DOOR, 0)):
        for quick in (0, 1):                               # quick: the button is let go and pressed anew right behind it
            c = Cam(slot); c.choose(ND, 1); c.fresh(); c.press(1); c.key(S2, 1); c.step(40000); assert c.photos == 3 and c.idle()
            c.q += [(S2, 0), (ev[0] | ev[1], 0)] + quick * [(S2 | REL, 0), (S1 | REL, 0), (S1, 0)]; c.drain(); c.step(20000)
            assert c.photos == 3 and c.idle(), f"{c.photos - 3} photos after {ev}, quick {quick}"
            if c.e.r32(c.sym["g_ss_state"]): continue       # battery or heat has the camera, every key is stock's
            if not quick:
                c.key(S2, 1); c.key(S2); c.step(20000); assert c.photos == 3, (ev, "S2 again, S1 still down")
                c.key(S2, 1); c.key(S1, 1); c.key(S1)
            c.key(S2); c.key(S2, 1); c.key(S1, 1); c.step(40000); assert c.photos == 6 and c.idle() and c.get("why") == 0, (ev, quick, c.photos); c.paired()
        # The button is down, no series yet: an ordinary photo, no series
        c = Cam(slot); c.choose(ND, 1); c.fresh(); c.key(S1); c.event(ev[0], 0, ev[1]); c.drain(); c.key(S2); c.key(S2, 1); c.key(S1, 1); c.step(20000)
        assert c.photos == 1 and c.idle(), (ev, c.photos); c.paired()
        if c.e.r32(c.sym["g_ss_state"]): continue
        c.press(); c.step(40000); assert c.photos == 4 and c.get("why") == 0; c.paired()
def half_press_stops_merge(slot):
    c = Cam(slot); c.choose(ND, 1); c.fresh(); c.press(); until(c, lambda: c.get("state") == MERGING); c.step(300)
    assert not c.leave(); c.key(S1); assert c.leave(), "the merge does not see the press"
def press_while_saving(slot):
    c = Cam(slot); c.choose(PAIR, 1); c.e.w32(IN + 4, 5); c.fresh(); c.e.w32(MARK, 1); c.key(S1); c.key(S2)
    assert c.get("state") == IDLE, "the RAW of the photo before would count as the first"

def storm(slot):
    """Fast and slow presses at any time. After the first one no photo of ours follows, and stock's keys stay in order."""
    for seed in range(60):
        rnd = random.Random(seed); c = Cam(slot); mode = PAIR if seed % 4 == 3 else ND
        if mode == PAIR: c.e.w32(IN + 4, 5); c.bracket = 3
        c.choose(mode, 1 if mode == PAIR else 2); c.fresh(); c.press(); c.step(rnd.choice((10, 60, 200, 1500, 1700, 5000, 9000)) + 10 * rnd.randrange(8))
        ours = c.get("state") != IDLE; owner = 0
        for _ in range(40):
            full = rnd.random() < .6; first = c.photos; was = c.get("state")
            c.key(S1); c.step(rnd.choice((0, 10, 30)))
            if full:
                if was in (TAKING, ARMED, MERGING): c.key(S2); assert c.photos == first, "a stopping press took a photo"
                else: owner += 1; c.key(S2); assert c.photos == first + (c.photos > first)
                c.step(rnd.choice((0, 10, 80))); c.key(S2, 1)
            c.key(S1, 1); c.step(rnd.choice((0, 10, 50, 300)))
        c.step(80000); assert c.idle(); c.paired()
        assert c.photos <= 5 + 5 * owner, (seed, c.photos, owner)
        c.fresh(); c.press(); c.step(60000); assert c.photos == (1 if mode == PAIR else 5) and c.get("why") == 0, "the next series is complete"
    print("  60 storms", flush=True)

def bracket(c):
    c.choose(PAIR, 1); c.e.w32(IN + 4, 5)
    for c.bracket, why in ((3, 0), (5, 0), (2, NEEDS_3)):
        for hold in (0, 1):
            c.fresh(); c.press(hold); c.step(1000)
            if hold: c.key(S2, 1); c.key(S1, 1)
            assert c.real() == [DN1, DN2, UP2, UP1], c.real()
            c.step(40000); assert c.photos == 1 and c.idle() and c.get("why") == why and len(c.real()) == 4, (c.bracket, c.get("why"))

def bracket_setting(c):
    """HDR MERGE without 3 frames or without CONTINUOUS: no photo at all, the reason is on the screen, and the next press counts."""
    c.choose(PAIR, 1); c.e.w32(IN + 4, 5); c.bracket = 3
    for frames in range(8):
        for cont in (0, 1):
            few = frames in (0, 2); why = NEEDS_BOTH if few and not cont else NEEDS_3 if few else 0 if cont else NEEDS_CONT
            for hold in (0, 1):
                c.ae_bkt(frames, cont); c.fresh(); n = c.get("ended"); c.press(hold); c.step(1000)
                if hold: c.key(S2, 1); c.key(S1, 1)
                c.step(40000); assert c.idle() and c.get("why") == why and c.get("ended") == n + 1, (frames, cont, c.get("why"))
                assert c.real() == ([DN1, UP1] if why else [DN1, DN2, UP2, UP1]) and c.photos == (not why), (frames, cont, c.real())
                if why:                                     # S1 stays down, the setting is right by then: an ordinary HDR press
                    c.key(S1); c.key(S2); c.key(S2, 1); c.ae_bkt(4, 1); c.key(S2); c.key(S2, 1); c.key(S1, 1); c.step(40000); c.paired()
                    assert c.photos == 1 and c.get("why") == 0
    c.ae_bkt(0, 0); c.choose(PAIR, 0); c.fresh(); c.press(); c.step(40000); assert c.real() == [DN1, DN2, UP2, UP1], "HDR MERGE off: stock's"
    c.choose(PAIR, 1); c.e.w32(IN + 4, 0); c.fresh(); c.press(); c.step(40000); assert c.real() == [DN1, DN2, UP2, UP1], "another drive: stock's"

if __name__ == "__main__":
    bad = 0
    for slot in "ab":
        for f in (series, ordinary, off_writes_nothing, stops, merging, bracket, bracket_setting, saving_first, stopping_full_press, stop_before_our_press, power_before_our_hand_back, half_press_stops_merge, press_while_saving, everywhere, storm):
            try: f(slot if f.__code__.co_varnames[0] == "slot" else Cam(slot)); print(f"slot {slot} {f.__name__}: pass", flush=True)
            except Exception as x:
                bad += 1; t = x.__traceback__
                while t.tb_next: t = t.tb_next
                print(f"slot {slot} {f.__name__}: FAIL {type(x).__name__} {x} line {t.tb_lineno} {t.tb_frame.f_code.co_name}", flush=True)
    sys.exit(bool(bad))
