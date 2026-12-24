"""MJPEG next to stock's thumbnail task: stock's own scaler and JPEG code, several tasks at once, hardware that answers, is late or is silent.

SPDX-License-Identifier: GPL-2.0-only

  python3 tests/replay_mjpeg_tasks.py BUILD_FOLDER [--slots ab] [--fine N]      needs GFX_STOCK_RAM and GFX_UNICORN_LIB

On the first picture of a clip stock's recmb_enc (0x29) and recmb_thu (0x2A) start at the same moment, and coded frames
are copied in recmb_add (0x2B). Here each task has its own registers and stack and runs a few instructions in turn, as on
the camera's cores, with every start of one against the other. Real: stock's scaler path 0x022A119C, 0x022B84E8 and driver,
the thumbnail 0x0233C1EC and 0x0233C470, the JPEG driver, both interrupt routines, all of our code. Modelled: the RTOS
calls (flags, locks, sleep), the registers of the two units, clocks, caches. Offline. It shows no speed and no picture.
"""
import argparse, ctypes as C, json, random, struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from arm_guest import E, L, END
from callback_errors import raise_first
from packer.build_payload import read_elf_syms

MS = 2000                                   # instructions of one task per millisecond, about
ENC, THU, ADD, PHOTO = 0x29, 0x2A, 0x2B, 0x20
RECS, CHUNK, CFG, BUFS, LISTS, WORK = 0x7000000, 0x7100000, 0x7101000, 0x7110000, 0x7180000, 0x7190000
BASE, SIZE = 0x70A73000, 0x440E000          # as on the camera: the chunk ends at 0x74E81000
BLOCK, BUSY, WAITER = 0x02D64EC0, 0x0295457A, 0x039A6EAF
CLIP, FULL = 0x07C30000, 0xF7C              # stock's open clip and its flag "no buffer free", which ends the clip
REGS = [f"r{i}" for i in range(13)]+["sp", "lr", "pc", "cpsr"]


class Task:
    def __init__(s, name, ident, calls, at=0):
        s.name, s.id, s.calls, s.flags, s.results = name, ident, list(calls), 0, []
        s.stack = 0x7E00000-0x8000*(ident-0x1F); s.wait = None; s.wake = at; s.live = False; s.regs = None; s.reads = 0, 0

    def next(s):
        if not s.calls: return False
        fn, args, keep = s.calls.pop(0)
        sp = s.stack-0x100
        s.regs = dict.fromkeys(REGS, 0); s.regs.update(pc=fn, sp=sp, lr=END, cpsr=0x53)
        for i, v in enumerate(args[:4]): s.regs[f"r{i}"] = v
        s.more, s.keep, s.live = args[4:], keep, True
        return True


class Camera(E):
    """One camera: memory of the kit and stock, the two units, a clock counted in instructions."""
    def __init__(g, kit, slot):
        super().__init__(); m = json.loads((kit/"manifest.json").read_text())
        g.ck(L.uc_mem_map(g.u, C.c_uint64(0xFFF3C000), C.c_size_t(0x1000), 3))      # the timer stock's trace log reads
        for r in m["regions"]:
            f = kit/"_build"/r["file"]
            if f.exists(): g.w(int(r["address"], 16), f.read_bytes()[:r["size"]])
        g.sym = read_elf_syms(kit/"_build"/f"gfx100s_pro_slot_{slot}.elf")
        for w in m["words"]: g.w32(int(w["address"], 16), int(w["new"], 16))
        g.w32(0x898FF8, 0x899000 if slot == "a" else 0x899400)      # the slot in use
        if "mjpeg" not in m["features"]: raise SystemExit("this build has no MJPEG")
        g.image = g.r(0, 0x8000000); g.stop = None
        g.calls = {0x57DE0: g.ident, 0x12B65AC: g.post, 0x12B64BC: g.wait_flag, 0x12B6674: g.keep_flags, 0x12B6624: g.no_flags,
                   0x12B6834: g.lock, 0x12B6884: g.unlock, 0x12B60A4: g.sleep, 0x11E8BA8: g.irq_on, 0x11E8CA8: g.irq_off,
                   0x11F7820: g.clock, 0x2311548: g.complain, 0x5AFD8: g.read, 0x5AF90: g.write}
        for a, v in ((0x25B52B8, 0), (0x57618, 0), (0x23120C8, 0), (0x23120D8, 0), (0x12B92F0, 0), (0x22918AC, 1), (0x233D790, 1),
                     (0x233C3A0, 0), (0x11ADB08, 0), (g.sym["gfx_pro_native_menus_get_val"], 7)): g.calls[a] = (lambda t, v=v: v)
        for a in g.calls: g.hook(g.caught, a, a)
        g.budget = 0

    def caught(g, u, pc, n, c): g.stop = pc; L.uc_emu_stop(g.u)

    # ---- the clip ----
    def reset(g, scaler="good", jpeg="good", latency=1200):
        g.w(0, g.image); g.flush(); g.now = 0; g.tasks = {}; g.irq = {}; g.locks = {}; g.log = []; g.wrong = []; g.events = []
        g.clocks = {}; g.regs = {}; g.scaler, g.jpeg, g.latency = scaler, jpeg, latency; g.runs = []; g.shots = []; g.polls = False; g.active = {}
        g.w(BLOCK, b"\x2c"); g.w(BLOCK+0x6C, bytes([7, 0, 4, 0, 2]))
        g.w32(0x02F3BDEC, CLIP)
        for n in range(10): g.record(n, n)
        g.w32(CHUNK+0x90, BASE); g.w32(CHUNK+0x94, 0); g.w32(CHUNK+0xA0, SIZE)

    def rec(g, n): return RECS+n*0x10000
    def record(g, n, frame):
        r = g.rec(n)
        g.w32(r+0x128, 0, 0, 0xA72C0000+n*0x880000, 1, 0, 0, 0x440000, 4096, 3840, 1080, 0x080802, 0)
        g.w32(r+0x7670, CFG, BUFS, CHUNK); g.w32(r+0x7A0C, frame)
        g.w(CFG+0xA8D, b"\0"); g.w(CFG+0xA94, struct.pack("<2H", 1920, 1080))
        for d, a in ((0x12328, 0x68000000), (0x12368, 0x68100000)): g.w32(BUFS+d, 0, 0, a, 0, 0, 0, 0x9600, 320, 320, 120, 0x100402, 0)

    def submit(g, n):   return g.target(0x02339D60), (g.rec(n),), "submit"
    def frame(g, n, at=0x100000):
        g.w32(LISTS+0x40*n, 0x31000040, BASE+0x93040+at*(n % 30), 500000, 0)
        return g.sym["pro_movie_mjpeg_frame"], (g.rec(n), LISTS+0x40*n, 500000), "frame"
    def thumb(g):       # the steps of stock's 0x02339C2C to 0x02339C74
        return [(0x233C1EC, (g.rec(0), g.rec(0)+0x128, BUFS+0x12328), "scale"), (0x233C470, (g.rec(0), 2, BUFS+0x12328, BUFS+0x12368), "jpeg")]
    def photo(g):       # another user of the scaler, as the photo tasks call it
        g.w32(WORK, 0, 0, 0x90000000, 0, 0, 0, 0x440000, 4096, 3840, 1080, 0x080802, 0); g.w32(WORK+0x40, 0, 0, 0x91000000, 0, 0, 0, 0x1FA400, 3840, 1920, 540, 0x100402, 0)
        g.w(WORK+0x80, bytes(0x60))
        return 0x22A119C, (WORK, WORK, WORK+0x40, WORK+0x80, WORK+0xB0, 0, 1), "photo"
    def target(g, a):
        w = g.r32(a); o = w & 0xFFFFFF; return a+8+4*(o-(1 << 24) if o >> 23 else o)

    # ---- the RTOS ----
    def ident(g, t): return t.id
    def post(g, t):
        to = g.tasks.get(g.reg("r0"))
        if to: to.flags |= g.reg("r1")
        return 0
    def wait_flag(g, t):
        mask, out, ms = g.reg("r0"), g.reg("r1"), g.reg("r2")
        t.wait = ("flag", mask, out); t.wake = None if ms == 0xFFFFFFFF else g.now+ms*MS; return None
    def keep_flags(g, t): t.flags &= g.reg("r0"); return 0
    def no_flags(g, t): t.flags = 0; return 0
    def lock(g, t):
        n, ms = g.reg("r0"), g.reg("r1"); t.wait = ("lock", n); t.wake = None if ms == 0xFFFFFFFF else g.now+ms*MS; return None
    def unlock(g, t):
        n = g.reg("r0"); own = g.locks.get(n)
        if not own or own[0] != t.id: g.wrong.append(f"{t.name} gives back lock {n} it does not have"); return 0xFFFFFFD5
        g.locks[n] = (t.id, own[1]-1) if own[1] > 1 else None; return 0
    def sleep(g, t): t.wait = ("sleep",); t.wake = g.now+max(1, g.reg("r0"))*MS; return None
    def clock(g, t):
        w = g.reg("r1"); g.clocks[w >> 16] = (w & 0xFFFF) not in (0, 0xF); return 0
    def complain(g, t): g.log.append((g.now, t.name, "stock reports", g.r(g.reg("r0"), 24).split(b"\0")[0].decode("latin1"))); return 0
    def irq_on(g, t):
        h = g.reg("r0"); g.irq[h] = g.reg("r1"); g.w32(g.reg("r2"), h); return 0
    def irq_off(g, t): g.irq.pop(g.reg("r0"), None); return 0

    # ---- the units: scaler at 0xFFFA3000, JPEG at 0xFFFA0000 ----
    def unit(g, reg): return "scaler" if reg & 0xF000 == 0x3000 else "jpeg"
    def ready_at(g, unit): return not g.active.get(unit)
    def read(g, t):
        a = g.reg("r0"); u = g.unit(a); stuck = getattr(g, u) == "stuck" and any(r[0] == u for r in g.runs+g.shots)
        g.polls = stuck or a == 0xFFFA3098
        t.reads = a, t.reads[1]+1 if t.reads[0] == a else 1
        if t.reads[1] > 60000: t.wait = ("a poll without an end",); t.wake = None          # ours end after 20000
        if not g.clocks.get(0x3B if u == "scaler" else 0x35): g.wrong.append(f"{t.name} reads {a:#x} with the clock off")
        if a == 0xFFFA3000: return 0 if stuck else 1
        if a == 0xFFFA3098: return 0 if stuck or g.active.get("scaler") else 0x00010001
        if a == 0xFFFA0024: return 0 if stuck else 0x00010010
        if a == 0xFFFA0000: return 0
        if u == "jpeg": return g.r32(g.r32(0x0295451C)+0x48)//2                # bytes: half of the job's limit
        return g.regs.get(a, 0)
    def write(g, t):
        a, v = g.reg("r0"), g.reg("r1"); u = g.unit(a); g.regs[a] = v
        if not g.clocks.get(0x3B if u == "scaler" else 0x35): g.wrong.append(f"{t.name} writes {a:#x} with the clock off")
        if a == 0xFFFA3000 and not v & 1 or a == 0xFFFA0000 and v & 0x100:          # reset
            run = g.active.pop(u, None)
            if run and run[2] != t.id: g.wrong.append(f"{t.name} resets the {u} while it works for {g.tasks[run[2]].name}")
        if a == 0xFFFA3004 and v & 1 or a == 0xFFFA0000 and v & 1:
            if g.active.get(u): g.wrong.append(f"{t.name} starts the {u} while it is running")
            job = 0x02D88E20 if u == "scaler" else g.r32(0x0295451C)
            run = [u, g.now, t.id, dict(g.regs), job]
            (g.runs if u == "scaler" else g.shots).append(run); g.active[u] = run
            how = getattr(g, u); mine = t.id != THU and t.name != "photo"
            if how in ("good", "error") or how in ("silent", "late", "stuck") and not mine: g.events.append((g.now+g.latency, u, run))
            elif how == "late": g.events.append((g.now+130*MS, u, run))
            if u == "scaler" and g.active.get("jpeg") and mine:
                src = g.active["jpeg"][5]
                if src in g.values(run[3]): g.wrong.append("a picture is written while the JPEG unit reads it")
            if u == "jpeg": run.append(struct.unpack("<Q", g.r(job+0x30, 8))[0] & 0xFFFFFFFF)
        return 0
    def values(g, regs): return set(regs.values()) | {v << 4 & 0xFFFFFFFF for v in regs.values()} | {v << 5 & 0xFFFFFFFF for v in regs.values()}

    # ---- running ----
    def go(g, t, count):
        """Up to count instructions of a task. Ends early at a modelled call."""
        for k in REGS: g.reg(k, t.regs[k])
        if t.more: g.w32(t.regs["sp"], *t.more); t.more = ()
        g.stop = None
        e = L.uc_emu_start(g.u, C.c_uint64(t.regs["pc"]), C.c_uint64(END), C.c_uint64(0), C.c_size_t(count)); raise_first(); g.ck(e)
        g.now += 1 if g.polls else count//2 or 1; g.polls = False           # a register read takes about a microsecond
        if g.stop is not None:
            a = g.stop
            if g.reg("pc") != a: raise RuntimeError(f"stopped at {g.reg('pc'):#x}, not {a:#x}")
            r = g.calls[a](t)
            if r is not None: g.reg("r0", r)
            g.reg("pc", g.reg("lr"))
        for k in REGS: t.regs[k] = g.reg(k)
        if t.regs["pc"] == END and t.wait is None:
            t.results.append((t.keep, t.regs["r0"])); t.live = False
    def interrupt(g, unit, run):
        if g.active.get(unit) is not run: return                    # reset in the meantime
        g.active.pop(unit)
        fn = [f for f in g.irq.values() if f == (0x21E598C if unit == "scaler" else 0x21E1434)]
        if not fn: return
        i = Task("interrupt", 0x1F, [(fn[0], (), "irq")]); i.next(); i.regs["cpsr"] = 0x53
        while i.live: g.go(i, 1000)
    def due(g, t):
        """Can the task run now? Ends a wait that is over."""
        if t.wait is None: return t.wake is None or g.now >= t.wake
        kind = t.wait[0]; over = t.wake is not None and g.now >= t.wake; r = None
        if kind == "flag" and t.flags & t.wait[1]:
            g.w32(t.wait[2], t.flags & t.wait[1]); t.flags &= ~t.wait[1]; r = 0
        elif kind == "lock" and (not g.locks.get(t.wait[1]) or g.locks[t.wait[1]][0] == t.id):
            own = g.locks.get(t.wait[1]); g.locks[t.wait[1]] = (t.id, own[1]+1 if own else 1); r = 0
        elif over: r = 0 if kind == "sleep" else 0xFFFFFFCE
        if r is None: return False
        t.regs["r0"] = r; t.wait = None; t.wake = None
        if t.regs["pc"] == END: t.results.append((t.keep, r)); t.live = False
        return True
    def run(g, tasks, quantum=40, limit=1500, rnd=None):
        """All tasks to their end. Returns the names of those that never finish within limit milliseconds."""
        g.tasks = {t.id: t for t in tasks}; end = g.now+limit*MS
        while g.now < end:
            g.events.sort(key=lambda e: e[0])
            while g.events and g.events[0][0] <= g.now: _, u, r = g.events.pop(0); g.interrupt(u, r)
            moved = False
            for t in (rnd.sample(tasks, len(tasks)) if rnd else tasks):
                if not t.live and not t.calls or not g.due(t): continue
                if not t.live and not t.next(): continue
                t.wake = None; moved = True; g.go(t, rnd.randint(1, 2*quantum) if rnd else quantum)
            if not any(t.live or t.calls for t in tasks): return []
            if not moved:
                at = [t.wake for t in tasks if t.wake is not None and (t.live or t.calls)]+[e[0] for e in g.events]
                if not at: break
                g.now = max(g.now+1, min(at))
        return [t.name for t in tasks if t.live or t.calls]

    def state(g):
        k = ("source", "quant", "last", "bytes", "clip", "frames", "repeats", "errors", "headers", "dropped", "bad", "late", "dead", "ended", "skipped", "over")
        return dict(zip(k, g.r32(g.sym["g_pro_movie_mjpeg"], 16)))
    def closed(g):
        """Both units as stock leaves them, and nobody noted to be woken."""
        out = []
        if g.r8(BUSY): out.append(f"scaler state {g.r8(BUSY)}")
        if g.r8(0x02954518): out.append("JPEG unit open")
        if any(g.locks.values()): out.append(f"locks {g.locks}")
        if g.r8(WAITER) or g.r8(0x02C46C12): out.append("a task is still noted for the wake-up")
        return out


def first(g, delay, quantum=40, rnd=None, **hw):
    """The first picture of a clip: encoder and thumbnail task, one delay instructions behind the other. Then the frame, then the next user."""
    g.reset(**hw); why = []
    enc, thu = Task("recmb_enc", ENC, [g.submit(0)], max(0, -delay)), Task("recmb_thu", THU, g.thumb(), max(0, delay))
    hung = g.run([enc, thu], quantum, rnd=rnd)
    if hung: return [f"{', '.join(hung)} never ends (scaler state {g.r8(BUSY)}, task to wake {g.r8(WAITER):#x})"]
    scale = dict(thu.results).get("scale")
    add = Task("recmb_add", ADD, [g.frame(0)])
    if g.run([add], quantum): return ["recmb_add never ends"]
    s = g.state(); why += g.wrong+g.closed()
    good = g.scaler == "good" and g.jpeg == "good"
    if s["clip"] != (1 if good else 2): why.append(f"the clip is {s['clip']}, frames {s['frames']}, errors {s['errors']}, late {s['late']}")
    if scale != 0: why.append("no thumbnail")
    if len([r for r in g.runs if r[2] == THU]) != 4 or len([r for r in g.shots if r[2] == THU]) != 1: why.append("the thumbnail did not get its four scaler runs and one JPEG")
    if not s["skipped"] == (0 if good else 1): why.append(f"skipped {s['skipped']}")
    p = Task("photo", PHOTO, [g.photo()])
    if g.run([p], 400): why.append("a photo afterwards never ends")
    elif p.results[0][1] != 1: why.append("a photo afterwards gets no picture")
    return why+[w for w in g.wrong+g.closed() if w not in why]


def clip(g, count, gap, rnd=None, fail=None, **hw):
    """A clip whose frames are copied while the next picture is converted. fail: from which picture on the unit is silent."""
    g.reset(**hw); why = []; good = dict(scaler=g.scaler, jpeg=g.jpeg)
    pictures = 0; done = []
    for i in range(count):
        if fail and i == fail[1]: setattr(g, fail[0], fail[2])
        g.record(i % 10, i)
        tasks = [Task("recmb_enc", ENC, [g.submit(i % 10)], g.now)]
        if i >= gap: tasks.append(Task("recmb_add", ADD, [g.frame((i-gap) % 10)], g.now+(rnd.randint(0, 3000) if rnd else 0)))
        if i == 0: tasks.append(Task("recmb_thu", THU, g.thumb(), g.now))
        begin = g.now; hung = g.run(tasks, 200, rnd=rnd)
        if hung: return [f"picture {i}: {', '.join(hung)} never ends"], 0, None
        done.append((g.now-begin)/MS)
    s = g.state(); why += g.wrong+g.closed()
    return why, max(done), s


def queued(g, unit, how, count=10):
    """A stop or a switch-off waits in recmb_enc's queue behind count pictures while a unit doesn't answer. Then the next clip, straight away."""
    g.reset(**{unit: how}); why = []; count = min(count, 10)
    enc = Task("recmb_enc", ENC, [g.submit(n) for n in range(count)]+[(0x233D790, (0,), "end")])
    add = Task("recmb_add", ADD, [g.frame(n) for n in range(count)], 1000*MS)       # the encoder task has to give up by itself
    ended = []; g.calls[0x233D790] = lambda t: (ended.append(g.now) if g.reg("r0") == 0 else None, 1)[1]
    hung = g.run([enc, add], 200, limit=5000)
    if hung: return [f"{', '.join(hung)} never ends, the recorder can't close the file"], 0
    took = ended[0]/MS; why += g.wrong+[w for w in g.closed() if how != "stuck" or not w.startswith("scaler state 2")]
    if took > 700: why.append(f"the end comes after {took:.0f} ms")
    dead = g.state()["dead"]; g.scaler = g.jpeg = "good"; g.wrong.clear()
    head = Task("header", 0x2C, [(g.sym["pro_movie_mjpeg_header"], (0, 0, 0), "header")]); g.run([head], 200)
    for n in range(10): g.record(n, n)
    enc = Task("recmb_enc", ENC, [g.submit(0)], g.now); thu = Task("recmb_thu", THU, g.thumb(), g.now)
    if g.run([enc, thu], 200): return why+["the next clip hangs"], took
    if g.run([Task("recmb_add", ADD, [g.frame(0)])], 200): return why+["the next clip hangs"], took
    s = g.state()["clip"]
    if s != (2 if dead else 1): why.append(f"the next clip is {s}")
    if bool(dead) != (how == "stuck"): why.append(f"dead {dead}")
    return why+g.wrong, took


def left_over(g):
    """Three pictures were converted, but their frames never came. The next clip starts at once with other records."""
    g.reset()
    if g.run([Task("recmb_enc", ENC, [g.submit(n) for n in (7, 8, 9)])], 200): return ["hangs"]
    g.run([Task("header", 0x2C, [(g.sym["pro_movie_mjpeg_header"], (0, 0, 0), "header")])], 200)
    if g.run([Task("recmb_enc", ENC, [g.submit(0)], g.now)], 200) or g.run([Task("recmb_add", ADD, [g.frame(0)])], 200): return ["hangs"]
    return [] if g.state()["clip"] == 1 else [f"the next clip is {g.state()['clip']}"]


def old_picture(g):
    """A frame never came, its record comes again, and this time the scaler is taken: the last JPEG again, not the old picture."""
    g.reset(); task = lambda c: Task("recmb_enc", ENC, [c], g.now); add = lambda c: Task("recmb_add", ADD, [c], g.now)
    for t in (task(g.submit(0)), add(g.frame(0)), ):
        if g.run([t], 200): return ["hangs"]
    g.record(1, 1)
    if g.run([task(g.submit(1))], 200): return ["hangs"]
    g.w32(g.sym["g_scaler_lock"], 1); g.record(1, 2)
    if g.run([task(g.submit(1))], 200): return ["hangs"]
    g.w32(g.sym["g_scaler_lock"], 0)
    if g.run([add(g.frame(1))], 200): return ["hangs"]
    s = g.state(); return [] if (s["frames"], s["repeats"]) == (1, 1) else [f"frames {s['frames']}, repeats {s['repeats']}: an old picture was used"]


def main():
    a = argparse.ArgumentParser(); a.add_argument("kit", type=Path); a.add_argument("--slots", default="ab"); a.add_argument("--fine", type=int, default=60)
    a = a.parse_args(); bad = 0
    for slot in a.slots:
        g = Camera(a.kit, slot); rnd = random.Random(1)
        def tell(name, cases):
            nonlocal bad; wrong = [(c, w) for c, w in cases if w]; bad += len(wrong)
            print(f"slot {slot}, {name}: {len(cases)} cases, {len(wrong)} wrong"+(f". First: {wrong[0][0]}: {'; '.join(wrong[0][1][:3])}" if wrong else ""), flush=True)
        delays = range(-3000, 3001, a.fine)
        tell("first picture, thumbnail before, during and after", [(f"{d} instructions", first(g, d)) for d in delays])
        tell("the same, chance order", [(f"case {i}", first(g, rnd.randint(-2500, 2500), 15, rnd)) for i in range(60)])
        for unit in ("scaler", "jpeg"):
            for how in ("silent", "late"):
                tell(f"{unit} {how} for our picture only", [(f"{d} instructions", first(g, d, **{unit: how})) for d in range(-3000, 3001, max(a.fine, 500))])
        def full(gap, r):
            why, longest, s = clip(g, 40, gap, r)
            if s and (s["frames"], s["repeats"], s["errors"], s["skipped"]) != (40-gap, 0, 0, 0): why.append(str(s))
            return why
        tell("40 pictures, frames copied while the next ones are converted", [(f"{gap} behind, order {i}", full(gap, random.Random(i) if i else None)) for gap in (1, 2) for i in range(4)])
        def ends(unit, how):
            why, longest, s = clip(g, 24, 1, None, (unit, 10, how))
            if s:
                if s["ended"] != 1 or not g.r8(CLIP+FULL): why.append(f"the clip is not ended: {s}")
                if longest > 700: why.append(f"one picture took {longest:.0f} ms")
                if how != "stuck" and s["dead"] or how == "stuck" and not s["dead"]: why.append(f"dead {s['dead']}")
                if how == "stuck": why = [w for w in why if not w.startswith("scaler state 2")]
            return why
        tell("a unit goes silent in the clip", [(f"{u} {h}", ends(u, h)) for u in ("scaler", "jpeg") for h in ("silent", "late", "stuck")])
        longest = 0
        def stop(u, h):
            nonlocal longest; why, took = queued(g, u, h); longest = max(longest, took); return why
        tell("stop or switch-off behind ten pictures, then the next clip", [(f"{u} {h}", stop(u, h)) for u in ("scaler", "jpeg") for h in ("silent", "late", "stuck")])
        print(f"         the end came after {longest:.0f} ms at most")
        tell("pictures left over from the clip before", [("three", left_over(g))])
        if "g_scaler_lock" in g.sym: tell("an old picture under the same record", [("one", old_picture(g))])
        else: bad += 1; print(f"slot {slot}, an old picture under the same record: this kit has no turns at the scaler")
    print("FAIL" if bad else "PASS: both tasks get their own answer, and nothing waits without an end")
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())
