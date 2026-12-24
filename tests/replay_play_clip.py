"""Playback, USB and the phone meet a clip the camera can't play: "jpeg" (MJPEG) and "gfrw" (RAW). Both slots, offline.

  python3 tests/replay_play_clip.py BUILD_FOLDER CLIP.MOV [--raw CLIP.MOV] [--foreign CLIP ...] [--slots ab]
                                                        needs GFX_STOCK_RAM and GFX_UNICORN_LIB

SPDX-License-Identifier: GPL-2.0-only
CLIP is an H.265 clip from the camera, --raw a clip or header the build wrote, --foreign other people's clips.
Real: stock's clip reader and the Playback functions that call it, up to the choice of what is shown and the start of the
movie player. The measure for our clips is stock itself with an H.265 clip whose size it doesn't know.
  reader    every other clip, broken and cut ones too: same answer, errors, registers at the error and memory as stock.
            Ours: no error, whole or cut, from every caller. USB and the phone get the true size
  show      0x0434BD68, 0x0434C508, 0x0434E0E8: never choice 6, the only one that gives the clip to the video unit
  play      0x04308354: stock's error, no player
  4:3       2880 x 2160 opens and plays as UHD does, 3840 x 2880 is refused as stock refuses an unknown size
  others    0x04366B30 and 0x0435D79C, the small picture; 0x021C88F4, USB; 0x0434BE5C, the reader's second entry
Not shown: the choice of the file, the card, menus, the pictures on the screen.
"""
import argparse, hashlib, json, struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from arm_guest import E, END, IMG
from packer.build_payload import read_elf_syms

ERROR, READER, READER2, CODEC, JUMP, JUMP2 = 0x115a540, 0x11add58, 0x11ade6c, 0x11ad12c, 0x44e4b88, 0x44e4990
STILL, MOVIE, START, MESSAGE = 0x434f958, 0x4376d10, 0x4323660, 0x4348fac
VIEW, FILE, LENGTH = 0x3b7b6e0, 0x3ba79dc, 0x2ae31000     # Playback's view, the file it shows, how much of it is loaded
BUF, OUT, PBUF, POUT, N = 0x3a787000, 0x2ada2000, 0x40130000, 0x40b30000, 0xa00000
MEM, SP = 0x4e00000, 0x4f00000
OWN = (0x860000, 0x8a0000), (0xe80000, 0x1080000)             # the kit's memory
STATE = 0x18701c0, 0x18701f8                                  # the reader's own words
CALLERS = {"Playback, a file": 0x434be20, "Playback, PLAY": 0x4349a24, "Playback, picture": 0x4366bec, "Playback, deleting": 0x435d840,
           "first of Playback": 0x4300000, "last of Playback": 0x4378ffc}
OTHERS = {"USB": 0x21c89b8, "phone": 0x43b01bc, "just below Playback": 0x42ffffc, "just above Playback": 0x4379000}
OPEN, PICTURE, JPEG = 0x4326324, 0x4323a0c, 0x4330ec8         # the still player's start, the small picture's, the JPEG unit
LOAD = 0x430ef20, 0x430f030                                   # Playback's loading steps: the clip's front, the small picture alone
REGS = [f"r{i}" for i in range(12)]+["sp", "lr"]


class Machine(E):
    def __init__(g, kit=None, slot=None):
        super().__init__(); g.sym, g.names = {}, []
        if kit:
            for r in json.loads((kit/"manifest.json").read_text())["regions"]:
                f = kit/"_build"/r["file"]
                if f.exists(): g.w(int(r["address"], 16), f.read_bytes()[:r["size"]])
            g.sym = read_elf_syms(kit/"_build"/f"gfx100s_pro_slot_{slot}.elf")
            for w in json.loads((kit/"manifest.json").read_text())["words"]: g.w32(int(w["address"], 16), int(w["new"], 16)); g.names.append(w["name"])
            g.w32(0x898FF8, 0x899000 if slot == "a" else 0x899400)
        for a, n in ((0x2a000000, 0x5000000), (0x3a000000, 0x8000000), (0x18400000, 0x200000), (0x4fff0000, 0x1000)):
            g.ck(_map(g, a, n))
        g.errors, g.reached, g.said, g.codecs = [], [], [], 0
        g.hook(g.error, ERROR, ERROR); g.hook(g.codec, CODEC, CODEC)
        for a in (STILL, MOVIE, START, OPEN): g.hook(lambda u, a, n, _: (g.reached.append(a), g.back(0)), a, a)
        g.hook(lambda u, a, n, _: g.said.append(g.reg("r0")), MESSAGE, MESSAGE)
        for a in (0x44e49d8, 0x432c0b8, 0x44e5558): g.hook(lambda u, a, n, _: g.back(0), a, a)       # messages to tasks, the screen
        for a, f in ((0x44e54d8, g.opened), (0x44e4840, lambda: 0), (0x44e4960, lambda: 0), (0x44e5050, g.read), (0x44e52e0, g.seek), (0x434b878, g.loaded)):
            g.hook(lambda u, a, n, _, f=f: g.back(f()), a, a)
        g.first = g.r(0, MEM)

    # the card: the file is `clip`
    def opened(g): g.at = 0; return 1
    def read(g): n, to = g.reg("r1"), g.reg("r2"); g.w(to, g.clip[g.at:g.at+n].ljust(n, b"\0")); g.at += n; return n
    def seek(g):
        o = g.reg("r2") | g.reg("r3") << 32; o -= (o >> 63) << 64; g.at = o if not g.r32(g.reg("sp")) else g.at+o; return 0
    def loaded(g): g.at = 0; g.w(BUF, g.clip[:N].ljust(N, b"\0")); g.w32(LENGTH, g.length); return 2      # the front of the clip is in memory

    def back(g, v): g.reg("r0", v); g.reg("pc", g.reg("lr"))
    def codec(g, *_): g.codecs += 1
    def error(g, *_): g.errors.append(tuple(g.reg(r) for r in REGS)); g.back(0)

    def fresh(g, length=N, keep=False):
        """Every case starts from the same memory: Playback shows a clip (kind 8) of which `length` bytes are loaded.
        keep: what the clip before left stays."""
        if not keep: g.w(0, g.first)
        g.w(OUT, bytes(0x40000)); g.w(POUT, bytes(0x40000)); g.w(SP-0x10000, b"\xa5"*0x10000)
        g.errors, g.reached, g.said, g.codecs, g.at, g.clip, g.length = [], [], [], 0, 0, b"", length
        g.w(VIEW, bytes(0x40)); g.w(FILE, bytes(0x500))
        g.w32(VIEW, FILE); g.w32(VIEW+0x10, FILE+0x68); g.w32(VIEW+0x34, LENGTH); g.w(VIEW+0x14, b"\2")
        g.w32(FILE, 0x2ae00000, 0x2ae10000, 0x2ae20000, OUT, N, BUF, N); g.w(FILE+0x59, b"\x08"); g.w32(FILE+0x5c, 0x2ae30000); g.w32(LENGTH, length); g.w32(FILE+0x4b0, LENGTH)
        g.w(FILE+0x3c, b"\1"); g.w(0x2ae30000, bytes(0x100)); g.w(0x2ae3007c, b"\x08")
        g.w32(0x3b7b244+0x1e4, 0)
        g.before = g.r(0, MEM)

    def go(g, fn, *a, lr=END, count=60_000_000):
        g.reg("sp", SP); g.reg("lr", lr)
        for i in range(4): g.reg(f"r{i}", a[i] if i < len(a) else 0)
        for i in range(4, 12): g.reg(f"r{i}", 0)
        if len(a) > 4: g.w32(SP, *a[4:])
        if lr != END: g.flush()     # else the emulator runs past a return address that it has translated before
        try: g.start(fn, lr, count)
        except RuntimeError as x: return "does not end" if "budget" in str(x) else str(x)
        return g.reg("r0")

    def changed(g):
        """What the run left in memory: outside the stack and the kit's own memory."""
        now, out = g.r(0, MEM), {}
        for p in range(0, MEM, 4096):
            if now[p:p+4096] == g.before[p:p+4096] or any(a <= p < b for a, b in OWN): continue
            for i in range(p, p+4096):
                if now[i] != g.before[i]: out[i] = now[i]
        return out


def _map(g, a, n):
    import ctypes as C
    from arm_guest import L
    return L.uc_mem_map(g.u, C.c_uint64(a), C.c_size_t(n), 7)


def named(b, name, size=None):
    """The clip with another codec name and, for ours, without its settings box, as the build writes it."""
    b = bytearray(b); i = b.index(b"stsd"); b[i+16:i+20] = name
    if name in (b"jpeg", b"gfrw"):
        for box in (b"hvcC", b"avcC"):
            j = b.find(box, i, i+400)
            if j > 0: b[j:j+4] = b"free"
    if size: i = b.index(b"tkhd"); struct.pack_into(">II", b, i+80, size[0] << 16, size[1] << 16)
    return bytes(b)


def size_of(b): i = b.index(b"tkhd"); return tuple(v >> 16 for v in struct.unpack_from(">II", b, i+80))


BAD, COUNT = [], [0]
def check(ok, *what):
    COUNT[0] += 1
    if not ok: BAD.append(what); print("  FAIL", *what, flush=True)
    return ok


def reader(g, clip, lr, via=JUMP, length=N):
    g.fresh(length); g.w(BUF, clip[:N].ljust(N, b"\0"))
    r = g.go(via, BUF, OUT, length, N, 1, lr=lr)
    return r, g.r(OUT, 0x40000)


SAVED, DEEPER = 0x18701e8, 24     # the reader keeps the address of its locals here; our step above it takes 24 bytes of stack
def level(errors, by):
    """The registers at the error, with every stack address moved up by `by`. All else has to be equal as it is."""
    return [tuple(v+by if SP-0x10000 <= v < SP else v for v in e) for e in errors]


def same(r, stock_):
    """A clip cut off in its header: for hvc1 stock answers 1 where the codec's settings end, for ours -1 is left. Playback
    refuses both. It must never be 0."""
    return r == stock_ or (r, stock_) == (0xffffffff, 1)


def picture(g): t = g.r32(OUT+0xc); return struct.unpack("<HxxH", g.r(t+0xec, 6))


def show(g, clip, kind, flags, length, keep=False):
    """The file on the screen: read it, judge it, choose what is shown. Then stock's two steps that act on the choice."""
    g.fresh(length, keep); g.clip = clip; g.w(BUF, clip[:N].ljust(N, b"\0")); g.w(FILE+0x59, bytes([kind])); g.w(0x2ae3007c, bytes([kind])); g.w(FILE+0x3e, bytes(flags[:2])); g.w(FILE+0x43, bytes([flags[2]]))
    r = g.go(0x434bd68); s = g.go(0x434c508, r) if isinstance(r, int) else r
    choice = g.go(0x434e0e8) if isinstance(s, int) else s; left = g.r(VIEW, 0x40), g.r(FILE, 0x500); steps = []
    for step in (0x430fb80, 0x430fe94):
        calls, jobs = [], []
        def job(u, a, n, _): q = g.r(g.reg("r0"), 0x18); at, size = struct.unpack_from("<2I", q, 8); jobs.append((q[0], at, size, g.r(at, 3))); g.back(0)
        def load(u, a, n, _): step_ = LOAD[g.r8(VIEW+0x15) == 1]; calls.append(hex(step_)); g.reg("pc", step_)
        def other(u, a, n, _): calls.append(hex(a)); g.back(0)
        on = [g.hook(f, a, a) for f, a in ((load, 0x4323b00), (other, PICTURE), (other, 0x4323cd0), (job, JPEG))]
        r_ = g.go(step); state = g.r(0x3b7c578+0x54, 2)
        if hex(PICTURE) in calls: g.go(0x434ed38)               # the small picture goes to the JPEG unit
        steps.append((r_, calls, state, jobs)); [g.unhook(h) for h in on]
    return r, s, choice, left, steps, list(g.reached)


def play(g, clip, keep=False):
    g.fresh(keep=keep); g.w(PBUF, clip[:N].ljust(N, b"\0")); return g.go(0x4308354), list(g.reached), list(g.said)


def small(g, clip, fn):
    g.fresh(); g.w(BUF, clip[:N].ljust(N, b"\0"))
    for at in (0x3bbd5e8+0x84, 0x3bbb400+0x7f4): g.w(at, b"\x08")
    g.w32(0x3bbd700, N); g.w32(0x3bbb468, BUF)
    r = g.go(fn, 1); return r, g.r(0x3bbb400, 0xb0), g.r(0x3f1c8820, 0x4000)


def usb(g, clip, kind):
    g.fresh(); g.w(PBUF, clip[:N].ljust(N, b"\0")); obj, rec = 0x4e10000, 0x4e11000
    g.w(obj, bytes(0x100)); g.w(obj+0x30, struct.pack("<H", kind)); g.w(rec, bytes(0x80)); g.w(0x18400000, bytes(0x40000))
    keep = [g.hook(lambda u, a, n, _, v=v: g.back(v), at, at) for at, v in ((0x21c87c4, obj), (0x21c832c, rec), (0x21bfd7c, 0))]
    r = g.go(0x21c88f4, PBUF, 0, N, N, 0); [g.unhook(h) for h in keep]
    return r, g.r(rec, 0x80), g.r(0x18400000, 0x40000)


def second(g, clip):
    """0x0434BE5C looks for the small picture itself: file calls answered from the clip."""
    g.fresh(); g.clip = clip; g.w(BUF, bytes(N)); return g.go(0x434be5c)


def main():
    p = argparse.ArgumentParser(); p.add_argument("kit", type=Path); p.add_argument("clip", type=Path)
    p.add_argument("--raw", type=Path); p.add_argument("--foreign", type=Path, nargs="*", default=[]); p.add_argument("--slots", default="ab")
    a = p.parse_args(); good = a.clip.open("rb").read(N); size = size_of(good); assert good[good.index(b"stsd")+16:][:4] == b"hvc1"
    odd = size[0] | 2, size[1]; m = good.index(b"moov")-4
    ours = {"MJPEG": named(good, b"jpeg"), "RAW": named(good, b"gfrw")}
    ours |= {f"RAW {w} x {h}": named(good, b"gfrw", (w, h)) for w, h in ((2304, 1296), (3072, 1728), (3840, 2166))}
    ours |= {f"MJPEG {w} x {h}": named(good, b"jpeg", (w, h)) for w, h in ((3840, 2160), (1920, 1080), (2880, 2160)) if (w, h) != size}
    if a.raw: ours["RAW header from the build"] = a.raw.open("rb").read(N)
    whole = {"H.265": good, "H.265, unknown size": named(good, b"hvc1", odd), "ap4h": named(good, b"ap4h"), "a name of zeros": named(good, bytes(4)),
             "jpgx": named(good, b"jpgx"), "Jpeg": named(good, b"Jpeg")}
    whole |= {f.name: f.open("rb").read(N) for f in a.foreign}
    broken = {f"H.265, cut at {c}": good[:c] for c in (0, 20, 200, 430, 512, 700, 4000, 0x10000)}
    broken |= {f"ap4h, cut at {c}": whole["ap4h"][:c] for c in (512, 4000)}
    broken |= {"no moov": good[:m]+bytes(4096), "front 0xFF": b"\xff"*4096+good[4096:0x100000], "front empty": bytes(4096)+good[4096:0x100000]}
    stock = Machine(); ref = {}
    long = {f.name: min(N, f.stat().st_size) for f in a.foreign}    # as Playback does: what is loaded of the file
    for n, c in {**whole, **broken}.items(): x = reader(stock, c, CALLERS["Playback, a file"], length=long.get(n, N)); assert n not in long or x[0] == 0, "stock doesn't read "+n; ref[n] = x, list(stock.errors), stock.changed(), stock.r32(SAVED)
    assert ref["ap4h"][1] and not ref["H.265"][1], "the test doesn't see stock's error"
    states = [(k, (x, y, z), n) for k in (8, 10) for x in (0, 1, 2, 4) for y in (0, 1) for z in (0, 1) for n in (N, 0x100000)]
    shown = {s: show(stock, whole["H.265, unknown size"], *s) for s in states}; known = {s: show(stock, good, *s) for s in states}
    lookup = stock.go(0x434817c, *size) != 0xffffffff
    if lookup: assert any(v[2] == 6 for v in known.values()), "the test never gets to the video unit"
    if lookup: assert any(OPEN in v[5] for v in known.values()), "the test never opens the still player"
    if lookup: assert any(j[3] == b"\xff\xd8\xff" for v in known.values() for x in v[4] for j in x[3]), "the small picture never gets to the JPEG unit"
    # Stock loads the front in the background, this test at once: after stock's own search (0x0434BE5C) the job's address is
    # off, for every clip. So for our clips the test shows which unit gets the job and how long it is, not the picture.
    if lookup: assert any(j[0] == 1 for v in shown.values() for x in v[4] for j in x[3]), "an unknown size never gets to the JPEG unit"
    assert not any(v[2] == 6 or v[5] for v in shown.values())
    playing = play(stock, good), play(stock, whole["H.265, unknown size"]); print("stock: PLAY", [(hex(x[0]), [hex(v) for v in x[1]], x[2]) for x in playing])
    assert not lookup or START in playing[0][1]; assert not playing[1][1] and playing[1][2]
    pics = {f: small(stock, good, f) for f in (0x4366b30, 0x435d79c)}; sent = {k: usb(stock, good, k) for k in (0x300d, 0xb982)}
    print("stock: choices", sorted({v[2] for v in known.values()}), "for a clip it knows,", sorted({v[2] for v in shown.values()}), "for an unknown size", flush=True)
    for slot in a.slots:
        g = Machine(a.kit, slot); before = len(BAD)
        for n, c in {**whole, **broken}.items():
            x = reader(g, c, CALLERS["Playback, a file"], length=long.get(n, N)); check((x, level(g.errors, DEEPER)) == ref[n][:2], slot, "reader differs from stock:", n, x[0], ref[n][0][0], len(g.errors), len(ref[n][1]))
            check(g.r32(SAVED) == ref[n][3]-DEEPER, slot, "the reader's stack:", n, hex(g.r32(SAVED)), hex(ref[n][3]))
            d = g.changed(); w = ref[n][2]; u = [hex(i) for i in d.keys() | w.keys() if d.get(i) != w.get(i) and not SP-0x10000 <= i < SP+64 and not SAVED <= i < SAVED+4]
            check(not u, slot, "memory differs from stock:", n, len(u), sorted(u)[:6])
        for n, c in ours.items():
            true = size_of(c)
            for who, lr in {**CALLERS, **OTHERS}.items():
                short = len(c) < 0x20000; n_ = len(c) if short else N; r, o = reader(g, c, lr, length=n_)
                want = reader(stock, named(c, b"hvc1"), lr, length=n_)[0] if short else 0
                check(same(r, want) and not g.errors, slot, n, who, "answer", r, "system errors", len(g.errors))
                check(picture(g) == ((true[0] | 2, true[1]) if who in CALLERS else true), slot, n, who, "size", picture(g))
                check(g.go(0x434817c, *picture(g)) == 0xffffffff or who in OTHERS, slot, n, who, "Playback knows this size")
            if len(c) < 0x20000:                                # only a header: nothing behind it to show
                for s in states: v = show(g, c, *s[:2], len(c)); check(not g.errors and v[2] == 0 and not v[5], slot, n, "show", s, v[:3], v[5], "errors", len(g.errors))
                continue
            for s in states:
                v = show(g, c, *s); want = shown[s]
                check(not g.errors and v == want and v[2] != 6 and not v[5], slot, n, "show", s, "gives", v[:3], v[4:], "stock", want[:3], want[4:], "system errors", len(g.errors))
            v = play(g, c); check(v == playing[1] and not g.errors, slot, n, "PLAY gives", v, "errors", len(g.errors))
            for f in pics: v = small(g, c, f); check(v == pics[f] and not g.errors, slot, n, hex(f), v[0], pics[f][0], "errors", len(g.errors))
            for k in sent:
                v = usb(g, c, k); check(v[0] == sent[k][0] and not g.errors, slot, n, "USB", hex(k), v[0], "errors", len(g.errors))
                if true == size: check(v[1] == sent[k][1], slot, n, "USB tells something else", hex(k))
            show(g, good, *states[0]); play(g, good, True); began = START in g.reached or not lookup; g.reached.clear()
            v = show(g, c, *states[0], keep=True); w = play(g, c, True)
            check(began and not v[5] and v[2] != 6 and w == playing[1], slot, n, "after an H.265 clip: show", v[:3], v[5], "PLAY", w)
            r = second(g, c); check(not g.codecs and not g.errors, slot, n, "second entry reads the codec", r)
        for name in (b"jpeg", b"gfrw"):
            c = named(good, name)
            for cut in (0, 20, 200, 430, 440, 445, 450, 460, 480, 512, 700, 1000, 2000, 4000, 0x10000, 0x100000):
                for length in (N, cut):
                    r, _ = reader(g, c[:cut], CALLERS["Playback, a file"], length=length)
                    h = reader(stock, good[:cut], CALLERS["Playback, a file"], length=length)[0]
                    check((not g.errors or stock.errors) and same(r, h), slot, name, "cut at", cut, length, "answer", r, "as H.265 in stock", h, "errors", len(g.errors), len(stock.errors))
        for c in (good, whole["ap4h"]):                          # nothing is left over from our clip
            reader(g, ours["MJPEG"], CALLERS["Playback, a file"]); reader(g, c, CALLERS["Playback, a file"]); check(picture(g) == size, slot, "the next clip has the size", picture(g))
        for s in states:
            for n, w in (("H.265", known), ("H.265, unknown size", shown)): v = show(g, whole[n], *s); check(v == w[s], slot, n, "show", s, v[:3], w[s][:3])
        check((play(g, good), play(g, whole["H.265, unknown size"])) == playing, slot, "PLAY of an H.265 clip")
        # Our 4:3 sizes, both H.265. 2880 x 2160 plays when the kit has the group open_gate. 3840 x 2880 never does: it has to be
        # refused as stock refuses any size it doesn't know.
        for w_, h_ in ((2880, 2160), (3840, 2880)):
            c = named(good, b"hvc1", (w_, h_)); plays = h_ == 2160 and any(n.startswith("play_43") for n in g.names)
            check((g.go(0x434817c, w_, h_) != 0xffffffff) == plays, slot, w_, h_, "known to Playback")
            for s in states:
                v = show(g, c, *s); want = known[s] if plays and lookup else shown[s]
                check(not g.errors and v[2] == want[2] and v[5] == want[5] and (plays or v == want), slot, w_, h_, "show", s, v[:3], v[5], "wanted", want[:3], want[5])
            v = play(g, c); check(not g.errors and v == playing[0 if plays and lookup else 1], slot, w_, h_, "PLAY gives", v)
        print("slot %s: %d clips as in stock, %d of ours, %d states each: %s" % (slot, len(whole)+len(broken), len(ours), len(states), "ok" if len(BAD) == before else "%d wrong" % (len(BAD)-before)), flush=True)
    per = 3*(len(whole)+len(broken)) + 3*len(ours)*(len(CALLERS)+len(OTHERS)) + sum(len(states)+1+len(pics)+2+sum(1+(size_of(c) == size) for k in sent) for c in ours.values() if len(c) >= 0x20000) + len(states)*sum(len(c) < 0x20000 for c in ours.values()) + 2*16*2 + 2 + 2*len(states) + 1 + 2*(len(states)+2)
    want = per*len(a.slots); print("expected %d, run %d, wrong %d" % (want, COUNT[0], len(BAD))); check(COUNT[0] == want, "the number of checks")
    if a.kit.joinpath("ffboot.bin").exists(): print("kit", hashlib.sha256(a.kit.joinpath("ffboot.bin").read_bytes()).hexdigest(), "test", hashlib.sha256(Path(__file__).read_bytes()).hexdigest())
    print("PASS" if not BAD else "FAIL: %d" % len(BAD)); return bool(BAD)


if __name__ == "__main__": sys.exit(main())
