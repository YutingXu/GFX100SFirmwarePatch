"""Replay the merge of saved photos on both packaged slots, at the first step of a RAW conversion.

  python3 tests/replay_stack_series.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock code runs for: the step worker's call and its answer, the still pool (which place, free or taken,
given back), and what the UI's event loop does with a key before anything else handles it (0x02120334).
After an error, stock's worker, the end of the job and Playback's states run as well, until keys work again.
Modelled: the card, the clock, locks, stock's own work in this step, the message queue and the drawing.
The photos are made up. SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import ctypes as C
import hashlib
import json
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library  # noqa: E402

W, H, ACTIVE, PITCH = 11808, 8754, 11664, 23616
PLACE, PLANE, CFA = 0x40000000, 0x51000000, 0x30000
PLACES_2 = 0xFE00300                                       # the same for card 2
SILENT, RETURN, ANSWER, KEY_FIRST = 0x7FF00200, 0x7FF00204, 0x7FF00300, 0x7FF00340    # RETURN keeps r0
EVENT, NOTE_KEY, KEY_STATE, PLACES = 0x01CB6B70, 0x02120334, 0x01158E40, 0xFE00200
POWER, S1, S2, PLAY, CARD1, CARD2, DOOR, UP = 6, 7, 8, 10, 14, 15, 0x2032, 0x800
RING_OFF, RING_ON, PLAY_MODE = 0x2004, 0x2006, 0x3000        # with POWER one group: an event of one clears the others
ROOMS = 0x00E80000, 0x01000000                              # slot A to the end of slot B
TASK_AT, JOB, NAME = 0xFE00000, 0xFE00100, 0x03B9C8E0
STEP, STEP_END, STOCK = 0x02306E3C, 0x02306E4C, 0x022F6240
ND, PAIR, TRAILS, FOCUS = 1, 2, 4, 5
JOB_OPEN, MODE, STEP_BYTE = 0x02D83CB4, 0x02D83A78, 0xFE00300
PB_RUN, PB_STATE, PB_EVENT, PB_ERROR, PB_SAID, PB_PRESSED = 0x043001E4, 0x03B7C608, 0x03BA8234, 0x03B7B4A4, 0x03B9CA30, 0x03B9CA31
LATE = 3000                                                 # a card request after the first strip of a two-photo merge
OK, MISMATCH, IO, STOPPED, NO_MEMORY, REFUSED, AGAIN, BUSY, CHANGED = 0, 4, 5, 6, 7, 8, 32, 33, 36

PICTURES = r"""
#include <stdint.h>
enum { W = 11808, H = 8754, ACTIVE = 11664 };
void make(uint16_t *p, uint32_t seed) {
    for (uint32_t i = 0, h = seed * 2654435761u + 1; i < W * H; ++i) { h ^= h << 13; h ^= h >> 17; h ^= h << 5; p[i] = 1000 + h % 59000; }
}
/* 1 when every visible sample is the rounded mean, or the brightest, of the first n photos. moved: for black, of the later photo, so on the sum too */
int right(const uint16_t *got, uint16_t *const *photo, uint32_t n, int brightest, int moved) {
    for (uint32_t i = 0; i < W * H; ++i) {
        uint32_t sum = 0, most = 0;
        if (i % W >= ACTIVE) continue;
        for (uint32_t f = 0; f < n; ++f) { const uint32_t v = photo[f][i] + (f ? moved : 0); sum += photo[f][i]; if (v > most) most = v; }
        if (got[i] != (brightest ? most : (sum + moved + n / 2) / n)) return 0;
    }
    return 1;
}
"""


def header(iso=100, seconds=30, packed=False, black=0):
    h = bytearray(CFA + 2048)
    e, c = 0x94 + 12, CFA
    h[:16] = b"FUJIFILMCCD-RAW "
    for at, v in ((0x54, 0x94), (0x64, CFA), (0x68, 2048 + H * PITCH)):
        struct.pack_into(">I", h, at, v)

    def table(at, *tags):
        struct.pack_into("<H", h, at, len(tags))
        for i, t in enumerate(tags):
            struct.pack_into("<HHII", h, at + 2 + 12 * i, *t)
    h[e:e + 8] = h[c:c + 8] = b"II*\0\x08\0\0\0"
    table(e + 8, (0x110, 2, 8, 200), (0x8769, 4, 1, 60))
    h[e + 200:e + 207] = b"GFX100S"
    table(e + 60, (0x829A, 5, 1, 220), (0x829D, 5, 1, 228), (0x8827, 3, 1, iso))
    struct.pack_into("<4I", h, e + 220, 1, seconds, 80, 10)
    table(c + 8, (0xF000, 13, 1, 26))
    table(c + 26, (0xF001, 4, 1, W), (0xF002, 4, 1, H), (0xF003, 4, 1, 16), (0xF007, 4, 1, 2048),
          (0xF008, 4, 1, 134517136 if packed else H * PITCH), *([(0xF00A, 4, 4, 120)] if black else []))
    struct.pack_into("<4I", h, c + 120, *[black] * 4)
    return bytes(h)


class Camera:
    def __init__(self, g, photos):
        self.g, self.photos, self.heads = g, photos, {}
        for at, size in ((PLACE, 0x10900000), (PLANE, 0xC600000)):
            g.ok(g.lib.uc_mem_map(g.uc, at, size, 3))
        self.reset()
        for a in (0x012B6834, 0x012B6884, 0x02311548, 0x02312BD4, 0x012B6094, 0x012B64BC, 0x012B6624, 0x02312128):
            g.on(a, lambda *_: 0)                           # locks, logs, cache
        g.jump(0x012B60A4, self.pause)
        g.on(0x0210098C, lambda *_: self.quiet)
        g.on(0x012B2664, lambda *_: 4)
        g.on(STOCK, self.stock)
        g.jump(0x012B30B4, self.open)
        g.jump(0x012B3190, self.read)
        g.jump(0x012B3320, self.close)
        g.jump(0x012B33D8, self.seek)
        g.on(0x0432889C, lambda kind, _a, _b, at: self.sent.append((kind & 0xFFFF, g.r8(at))))   # message to Playback
        g.on(0x0432C0B8, lambda _, text, *__: self.said.append(text))           # message on the screen
        for a in (0x04363470, 0x04363E18):
            g.on(a, lambda *_: self.drawn.append(1))
        g.put(0x019D6F9C, struct.pack("<2I", 0, 1)); g.put(0x019D7270, struct.pack("<2I", 0x00E20400, 0x00F20400))   # both cards have a driver
        g.call(0x022912A4, 6)                               # stock's pools as a conversion sets them
        g.u8(0x02D83A78, 6); g.u32(0x02D83CBC, 0x0432947C)
        g.u8(0x0290CF58, 0)

    def reset(self):
        self.calls, self.steps, self.opened, self.at, self.quiet = 0, 0, None, 0, 1
        self.fail = self.hang = self.stop = 0
        self.due = self.lost = None
        self.key = None
        for table, at in ((0x00E7D554, PLACES), (0x00F7D554, PLACES_2)):     # stock sets both at the start
            self.g.put(at, bytes(64)); self.g.u32(table, at)
        self.drive = "A"
        for key, modifier in ((S1, UP), (S2, UP), (PLAY, UP), (CARD1, 0), (CARD2, UP), (DOOR, UP), (PLAY_MODE, 0)):
            self.note(key, modifier)
        assert [self.g.call(KEY_STATE, k) for k in (S1, S2, PLAY, CARD1, CARD2, DOOR, PLAY_MODE)] == [0, 0, 0, 1, 0, 0, 1]
        for a in (0x01CBFC9B, 0x01CC0036):
            self.g.u8(a, 0)
        self.g.u32(0x01CBF518, 0)

    def event(self, key, modifier):
        self.g.put(EVENT, struct.pack("<2IH", key, 0, modifier))

    def note(self, key, modifier):
        self.event(key, modifier)
        self.g.call(NOTE_KEY)
        assert self.g.call(KEY_STATE, key) == (modifier != UP), hex(key)

    def pause(self, *_):
        """The merge sleeps 10 to 20 ms. Meanwhile the card task gives one answer."""
        self.g.u32(0x0005C104, self.g.w32(0x0005C104) + 2)
        if not self.due:
            return SILENT, 0
        first, back, status, value = self.due
        self.due = None
        for reg, v in ((67, value), (68, back), (69, 0)):
            self.g.reg(reg, v)
        return first, status

    def stock(self, task, second, *_):
        assert (task, second) == (TASK_AT, 0) and self.opened is None
        self.steps += 1
        return 0

    def answer(self, back, value, result=1):
        self.calls += 1
        first = ANSWER
        if self.calls == self.stop:
            if self.key is None:
                self.g.u8(0x01CBFC9B, 14)
            else:                                           # the user acts: stock's own code notes it
                self.event(*self.key)
                first = KEY_FIRST
        bad = self.calls == self.fail
        assert not self.due, "one request at a time"
        due = (first, back, 5 if bad else 0, 0 if bad else value)
        if self.calls == self.hang:                         # stock took the request and says nothing, for now
            self.lost = due
        else:
            self.due = due
        return RETURN, 0 if bad else result

    def open(self, back, path, mode, _):
        name = self.g.get(path, 40).split(b"\0")[0].decode()
        assert mode == 0 and self.opened is None and name.startswith(self.drive + ":\\DCIM\\100_FUJI\\DSCF") and name.endswith(".RAF")
        self.opened = int(name[21:25]) - 998
        assert self.opened < len(self.photos)
        self.handle = 0x5A00 + self.opened
        return self.answer(back, 0, self.handle)

    def close(self, back, handle, x, y):
        assert handle == self.handle and not x and not y
        self.opened = None
        return self.answer(back, 0)

    def seek(self, back, handle, low, high):
        assert handle == self.handle and not high and self.g.w32(self.g.reg(12)) == 0
        self.at = low
        return self.answer(back, 0)

    def read(self, back, handle, count, to):
        assert handle == self.handle and count <= 32768 and not to & 63
        assert ROOMS[0] <= to and to + count <= ROOMS[1], "memory of ours, never a place of stock's"
        self.landing = to
        head = self.heads.get(self.opened, header())
        data = head[self.at:self.at + count]
        if len(data) < count:
            at = self.at + len(data) - len(head)
            assert at + count - len(data) <= H * PITCH
            data += C.string_at(C.addressof(self.photos[self.opened]) + at, count - len(data))
        assert len(data) == count
        self.g.put(to, data)
        self.at += count
        return self.answer(back, count)

    def load(self):
        self.g.put(PLANE, self.photos[0].raw)
        self.g.put(NAME, self.drive.encode() + b":\\DCIM\\100_FUJI\\DSCF0998.RAF\0")

    def plane(self):
        return self.g.get(PLANE, H * PITCH)

    def go(self):
        g = self.g
        g.u32(TASK_AT, JOB)
        job = bytearray(0x100)
        struct.pack_into("<3I", job, 0x2C, 77, 0, 4)
        struct.pack_into("<11I", job, 0x38, 0, PLANE, PLANE, 0, PLANE, 0, H * PITCH, PITCH, ACTIVE * 2, H, 0)
        g.put(JOB, job)
        g.run(STEP, STEP_END, (0, 0, 0, 0, 0, TASK_AT), 0)
        return g.reg(73)                                    # r7, what the worker looks at next

    def playback(self, event, error=0):
        """One event for the states of RAW CONVERSION. Returns the state after it."""
        g = self.g
        g.u8(PB_ERROR, error); g.put(PB_EVENT, struct.pack("<H", event))
        g.call(PB_RUN, 72)
        return struct.unpack("<H", g.get(PB_STATE, 2))[0]

    def error_ends(self):
        """What stock does with our 3, until Playback takes keys again."""
        g = self.g
        self.sent, self.said, self.drawn = [], [], []
        g.u32(JOB_OPEN, 1); g.put(PB_STATE, struct.pack("<H", 9)); g.u8(PB_SAID, 0); g.u8(PB_PRESSED, 0)
        g.u8(STEP_BYTE, 0); g.reg(73, 3); g.reg(75, STEP_BYTE)                  # r7, and r9: not the last step
        g.run(0x02306DB4, 0x02306CE8, (0, 0, 0, 0, 0, TASK_AT), 0)
        assert self.sent == [(0x12D0, 3)] and g.r8(MODE) == 0xFF and not g.w32(TASK_AT), "the worker closes the job"
        assert self.playback(11, 3) == 15 and self.said == [34] and len(self.drawn) == 1, "the error is shown"
        assert self.playback(10) == 15 and len(self.drawn) == 2, "the picture is there again"
        assert self.playback(9) == 16 and self.sent[1:] == [(0x12D0, 0)] and not g.w32(JOB_OPEN), "nothing left open"
        assert self.playback(11) == 0 and self.said == [34], "keys work again"
        g.call(0x022912A4, 6); g.u8(MODE, 6)                                    # the next conversion

    def trace(self):
        return dict(zip(("sequence", "mode", "count", "result", "code", "touched", "reads", "frame", "start", "stop",
                         "longest", "kbytes", "unseen"), struct.unpack("<13I", self.g.get(self.g.sym["g_pro_ser_trace"], 52))))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    groups = json.loads((a.card / "manifest.json").read_text())["features"]
    assert hashlib.sha256(ram).hexdigest() == "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    photos = [C.create_string_buffer(H * PITCH) for _ in range(4)]
    # Card, memory, stops and errors are tested with the first of the two modes that this kit has.
    capture = "capture_merge" in groups                     # the mode stays on, and Playback merges only the last series without a result
    offered = [m for m, group in ((ND, "series_nd"), (TRAILS, "series_trails")) if group in groups]
    if not offered:
        raise SystemExit("Neither LIVE ND nor STAR TRAILS is in this kit: this test needs one of them")
    main_mode, bright = offered[0], int(offered[0] == TRAILS)
    name = "STAR TRAILS" if bright else "LIVE ND"
    one, two, four, most = (1, 0), (2, bright), (4, bright), (4, 1)     # photos, brightest
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        source, helper = Path(tmp) / "pictures.c", Path(tmp) / "pictures.dylib"
        source.write_text(PICTURES)
        subprocess.run(["clang", "-O2", "-dynamiclib", "-o", helper, source], check=True)
        helper = C.CDLL(str(helper))
        for i, photo in enumerate(photos):
            helper.make(photo, i + 1)
        pointers = (C.c_void_p * len(photos))(*(C.addressof(q) for q in photos))

        def right(plane, picture):
            return helper.right(plane, pointers, *picture, *(0,) * (3 - len(picture)))
        for slot in "ab":
            g = Guest(lib, ram, cfg, a.card, slot)
            c = Camera(g, photos)
            select, option = g.sym["pro_ser_select"], g.sym["pro_ser_option"]
            g.put(SILENT, struct.pack("<2I", 0xE3A00000, 0xE12FFF1E))      # r0 = 0
            # call r2(status, value), then return r3
            g.put(ANSWER, struct.pack("<5I", 0xE92D4010, 0xE1A04003, 0xE12FFF32, 0xE1A00004, 0xE8BD8010))
            # stock notes the key, then the same
            g.put(KEY_FIRST, struct.pack("<7I", 0xE92D401F, 0xE59FC00C, 0xE12FFF3C, 0xE8BD401F, 0xEAFFFFEA, 0, NOTE_KEY))
            taken = lambda: g.w32(g.sym["g_pro_card_taken"]) + g.w32(g.sym["g_pro_card_stuck"])  # noqa: E731

            def available():
                return g.call(0x0229347C, 0x23, 4, 0)
            before = available()
            cap = g.sym["g_pro_cap"] if capture else 0

            def unfinished(mode, opt, open=1):
                g.u32(cap, 0); g.put(cap + 8, struct.pack("<2I", mode, opt)); g.u32(cap + 0x28, int(open and opt != 0))
                g.put(cap + 0x50, g.get(NAME, 40))

            def case(what, answer, result, steps, picture, mode=main_mode, opt=1, say=0, prepare=lambda: None, load=True):
                c.reset()
                assert g.call(select, mode, opt) == 1
                if load:
                    c.load()
                prepare()
                if capture:                                 # the series was taken and has no result yet
                    unfinished(mode, opt)
                assert c.go() == answer, (what, c.trace())
                t = c.trace()
                assert (t["result"], c.steps, g.call(g.sym["pro_ser_notice"])) == (result, steps, say), (what, t, c.steps)
                assert g.call(option, mode) == (0 if result == OK and not capture else opt), "off after a merge, else as it was"
                assert not capture or g.w32(cap + 0x28) == (result != OK and opt != 0), "merged once"
                assert c.opened is None or c.fail or c.hang, what
                if picture is not None:
                    assert right(c.plane(), picture), what
                print(f"slot {slot}: {what}: {t}", flush=True)
                return t

            def given_back():
                return available() == before and not taken()
            # OFF: stock's step, no card, no memory
            c.reset(); c.load(); g.call(select, main_mode, 0)
            assert c.go() == 0 and c.steps == 1 and c.calls == 0 and right(c.plane(), one)
            case(f"{name} 2", 0, OK, 1, two); assert given_back()
            if capture:
                def ordinary(what):
                    assert c.go() == 0 and c.steps == 1 and c.calls == 0 and right(c.plane(), one), what
                c.reset(); c.load(); ordinary("merged already, the mode is still on")
                c.reset(); c.load(); unfinished(main_mode, 2); ordinary("a series of another length")
                c.reset(); c.load(); unfinished(main_mode, 1); g.put(NAME + 21, b"0999"); ordinary("another photo")
                c.reset(); c.load(); unfinished(main_mode, 1); g.u32(cap, 1); ordinary("a series is being taken"); g.u32(cap, 0)
                case(f"{name} 2 again", 0, OK, 1, two); assert given_back()
                print(f"slot {slot}: with the mode on, other photos are converted as usual", flush=True)
            case("developed again, mode off", 0, AGAIN, 1, two, opt=0, load=False); assert c.calls == 0
            if len(offered) == 2:
                case("another mode for a merged RAW", 3, CHANGED, 0, two, TRAILS, opt=2, load=False); assert c.calls == 0
            else:
                print(f"slot {slot}: another mode for a merged RAW: not tested, only {name} is in this kit", flush=True)
            case(f"{name} 4", 0, OK, 1, four, opt=2); assert given_back()
            if len(offered) == 2:
                case("STAR TRAILS 4", 0, OK, 1, most, TRAILS, opt=2); assert given_back()
            # What does not fit changes nothing: converted as usual, with the reason
            for mode in {ND, TRAILS} - set(offered):
                for opt in range(1, 5):
                    assert g.call(select, main_mode, 1) == 1 and g.call(select, mode, opt) == 0 and g.call(g.sym["pro_ser_mode"]) == main_mode, "not in this build, and nothing else changes"
                print(f"slot {slot}: {'LIVE ND' if mode == ND else 'STAR TRAILS'} is not in this kit and is refused", flush=True)
            for group, what, mode, say in (("series_hdr", "MERGE without a pair", PAIR, 7), ("series_focus", "FOCUS STACK of noise", FOCUS, 8)):
                if group in groups:
                    case(what, 0, REFUSED, 1, one, mode, say=say); assert given_back()
                else:
                    assert g.call(select, main_mode, 1) == 1 and g.call(select, mode, 1) == 0 and g.call(g.sym["pro_ser_mode"]) == main_mode, "not in this build, and nothing else changes"
            c.reset()
            # The camera measures black for every photo. A few steps are the same series
            c.heads[0], c.heads[1] = header(black=4096), header(black=4100)
            case(f"{name} 2, black 4 steps apart", 0, OK, 1, (2, bright, -4)); assert given_back()
            c.heads[1] = header(black=4200)
            case("another black level", 0, MISMATCH, 1, one, say=2); assert given_back()
            c.heads.clear()
            c.heads[1] = header(iso=200)
            case("other ISO", 0, MISMATCH, 1, one, say=2); assert given_back()
            c.heads[1] = header(packed=True)
            case("compressed", 0, 3, 1, one, say=1); assert given_back()
            c.heads.clear()
            case("photo being saved", 0, BUSY, 1, one, say=5, prepare=lambda: setattr(c, "quiet", 0)); assert c.calls == 0
            # Two places for open files per card. One in use on either card, photos on card 1 and on card 2: nothing is opened
            def card(drive):
                c.drive = drive
                g.put(NAME, drive.encode())
            for drive in "AB":
                for table, which in ((PLACES, "card 1"), (PLACES_2, "card 2")):
                    for offset in (0x1C, 0x2C):
                        def used():
                            card(drive); g.u32(table + offset, 1)
                        case(f"photos on {drive}, a file is open on {which}, place {offset:#x}", 0, BUSY, 1, one, say=5, prepare=used); assert c.calls == 0
            case(f"{name} 2 from card 2", 0, OK, 1, two, prepare=lambda: card("B")); assert given_back()
            # The user acts while the merge runs, at the 30th card request. Later, with a changed RAW, further down.
            # Which key of the power group is on in Playback was not read on a camera, so each of them.
            for what, key, on in (("power key released", (POWER, UP), POWER), ("power key released, ring on", (POWER, UP), RING_ON),
                              ("power key released, play mode", (POWER, UP), PLAY_MODE), ("power key pressed", (POWER, 0), PLAY_MODE),
                              ("power ring off", (RING_OFF, 0), RING_ON), ("power ring off, play mode", (RING_OFF, 0), PLAY_MODE), ("half-press", (S1, 0), None), ("full press", (S2, 0), None), ("play button", (PLAY, 0), None),
                              ("card door", (DOOR, 0), None), ("card pulled", (CARD1, UP), None), ("mode change", None, None),
                              ("play button, late", (PLAY, 0), None)):
                at = LATE if "late" in what else 30
                def act(key=key, on=on, at=at):
                    if on:
                        c.note(on, 0)
                    c.stop, c.key = at, key
                case(what, 3, STOPPED, 0, None, prepare=act)
                assert c.calls <= at + 2 and given_back() and c.opened is None, (what, c.calls)
                c.error_ends()
                assert given_back(), what
                print(f"slot {slot}: {what}: {c.calls - at} more card requests, file closed, memory given back", flush=True)
            case("a half-merged RAW, mode off", 3, CHANGED, 0, None, opt=0, load=False); assert c.calls == 0
            c.error_ends()
            c.reset(); c.load()
            assert c.go() == 0 and c.steps == 1 and c.calls == 0 and right(c.plane(), one), "loaded again, mode off"
            case("card error", 0, IO, 1, one, say=4, prepare=lambda: setattr(c, "fail", 20)); assert available() == before
            g.u32(g.sym["g_pro_card_stuck"], 0)
            case("card error, late", 3, IO, 0, None, prepare=lambda: setattr(c, "fail", LATE)); assert given_back()
            c.error_ends()
            c.reset(); c.load(); g.call(select, main_mode, 1); g.u32(0x02D83CBC, 0x0432E000)
            assert c.go() == 0 and c.steps == 1 and c.calls == 0 and right(c.plane(), one), "USB"
            g.u32(0x02D83CBC, 0x0432947C)
            # No answer, and the RAW is changed already. Then stock hands the same place to a new photo, and the
            # answer comes after all, with other data. Nothing in that photo may change.
            case("no answer, late", 3, IO, 0, None, say=9, prepare=lambda: setattr(c, "hang", LATE))
            assert available() == before and taken(), "stock has its place back, no more card use before a restart"
            c.error_ends()
            sizes = ((PLACE, 0x10900000), (PLANE, 0xC600000))
            for at, size in sizes:
                g.put(at, bytes([0xA7]) * size)
            calls = c.calls
            g.put(c.landing, bytes([0x11]) * 32768)
            first, back, status, value = c.lost
            g.call(back, status, value)
            assert c.calls == calls and not c.due, "no further request"
            for at, size in sizes:
                assert g.get(at, size).count(0xA7) == size, "the new photo is as it was"
            case("after no answer", 0, BUSY, 1, one, say=9); assert c.calls == 0
            print(f"slot {slot}: passed", flush=True)


if __name__ == "__main__":
    main()
