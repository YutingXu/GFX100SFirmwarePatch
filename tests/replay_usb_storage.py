"""Replay the USB-C drive and the MTP read-ahead on stock 2.13 under Unicorn 2, slots A and B.
The host controller, hub, drive, card and USB sender are models. No camera access."""
# SPDX-License-Identifier: GPL-2.0-only
import os
import argparse, ctypes as C, importlib.util, json, math, struct, subprocess, sys, tempfile
from hashlib import sha256
from pathlib import Path

SRC = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SRC))
import features
import callback_errors  # noqa: F401  an error in a callback fails the test
from packer.build_payload import read_elf_syms

RAM_SHA = "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
R = [66 + i for i in range(13)]; SP, LR, PC = 12, 10, 11   # unicorn/arm.h register numbers
REC_PTR = 0x02F3BDEC
END, STACK = 0x04FF0000, 0x04FE0000
HOOK_CODE, HOOK_READ, HOOK_WRITE = 4, 1024, 2048
CODE = C.CFUNCTYPE(None, C.c_void_p, C.c_uint64, C.c_uint32, C.c_void_p)
MEM = C.CFUNCTYPE(None, C.c_void_p, C.c_int, C.c_uint64, C.c_int, C.c_int64, C.c_void_p)


class Cpu:
    """Stock RAM with one kit applied exactly as its manifest says."""
    def __init__(s, lib, ram, kit, slot, words=True):
        s.l, s.h, s.keep, s.fail, s.traps = lib, C.c_void_p(), [], None, {}
        assert lib.uc_open(1, 0, C.byref(s.h)) == 0
        assert lib.cortex_a7(s.h) == 0
        for r, v in ((REG_CPACR, 0xF00000), (REG_FPEXC, 0x40000000)): s.set(r, v)
        s.set(3, int(os.environ.get("GFX_TASK_CPSR", "0x53"), 0) | 0x40000000)   # a stock task: see tests/task_state.h
        for a, n in ((0, 0x5000000), (0x2E500000, 0x500000), (0x40500000, 0x10000), (0x50000000, 0x1000000)): s.map(a, n)
        s.w(0, ram)
        if kit: s.load(ram, kit, slot, words)
    def map(s, a, n): assert s.l.uc_mem_map(s.h, C.c_uint64(a), C.c_uint64(n), 7) == 0
    def w(s, a, b): assert s.l.uc_mem_write(s.h, C.c_uint64(a), bytes(b), C.c_uint64(len(b))) == 0, hex(a)
    def r(s, a, n):
        b = C.create_string_buffer(n); assert s.l.uc_mem_read(s.h, C.c_uint64(a), b, C.c_uint64(n)) == 0, hex(a); return b.raw
    def u32(s, a): return struct.unpack("<I", s.r(a, 4))[0]
    def w32(s, a, v): s.w(a, struct.pack("<I", v & 0xFFFFFFFF))
    def set(s, r, v): v = C.c_uint32(v & 0xFFFFFFFF); assert s.l.uc_reg_write(s.h, r, C.byref(v)) == 0
    def get(s, r): v = C.c_uint32(); s.l.uc_reg_read(s.h, r, C.byref(v)); return v.value
    def load(s, ram, kit, slot, words):
        kit = Path(kit); m = json.loads((kit/"manifest.json").read_text()); b = kit/"_build"
        q = importlib.util.spec_from_file_location("mb", SRC/"packer/menu_builder.py")
        mb = importlib.util.module_from_spec(q); sys.modules["mb"] = mb; q.loader.exec_module(mb)
        v = mb.build_menu_arena(ram, b/"gfx100s_pro_menu_source.elf", mb.MENU_ARENA_SIZE, mb.SHARED_STATE_LIMIT - mb.SHARED_STATE_BASE,
                                enabled_features=set(m["features"]), has_cube=bool(m["user_cube"] or m["sd_cube"]),
                                has_flog=bool(m["user_flog"]), feature_tests=bool(m.get("feature_tests")))
        extra = {"gfx100s_pro_menu_arena.bin": v.menu_arena, "gfx100s_pro_shared_state.bin": v.shared_state}
        for x in m["regions"]:
            d = extra.get(x["file"]); d = (d + bytes(x["size"]))[:x["size"]] if d else (b/x["file"]).read_bytes()
            assert sha256(d).hexdigest() == x["sha256"], x["file"]
            s.w(int(x["address"], 16), d)
        for x in m["words"] if words else ():
            a = int(x["address"], 16); assert s.u32(a) == int(x["old"], 16), x; s.w32(a, int(x["new"], 16))
        s.sym = read_elf_syms(b/f"gfx100s_pro_slot_{slot}.elf")
        s.w32(0x898FF8, s.sym["g_pro_ab_dispatch_" + slot])
    def menu(s, value):
        """Value of USB-C MODE through the real menu commit hook target."""
        s.call(s.sym["gfx_pro_hook_menu_commit"], 0x806, value)
        assert s.call(s.sym["gfx_pro_native_menus_get_val"], 49) == value
    def guard(s, f, *a):
        try: f(*a)
        except BaseException as e:
            if not s.fail: s.fail = e
            s.l.uc_emu_stop(s.h)
    def trap(s, a, f, keep_going=False):
        """f(r0..r3) returns r0. A later trap at the same place replaces it. keep_going lets the stock code run too."""
        old = s.traps.get(a); s.traps[a] = f
        if old: return
        def go():
            v = s.traps[a](*[s.get(x) for x in R[:4]])
            if not keep_going: s.set(R[0], v or 0); s.set(PC, s.get(LR))
        cb = CODE(lambda *_: s.guard(go)); h = C.c_size_t(); s.keep.append(cb)
        assert s.l.uc_hook_add(s.h, C.byref(h), HOOK_CODE, cb, None, C.c_uint64(a), C.c_uint64(a)) == 0
    def mmio(s, a, n, read, write):
        s.map(a, n)
        def go(_, kind, at, size, value, __):
            s.guard(lambda: write(at, value & 0xFFFFFFFF) if kind == 17 else s.w32(at, read(at)))
        cb = MEM(go); h = C.c_size_t(); s.keep.append(cb)
        assert s.l.uc_hook_add(s.h, C.byref(h), HOOK_READ | HOOK_WRITE, cb, None, C.c_uint64(a), C.c_uint64(a + n - 1)) == 0
    def call(s, entry, *args, stack=(), sp=STACK, until=END):
        """AAPCS call. Checks the saved registers and the stack pointer."""
        saved = [0xC0DE0000 + i for i in range(8)]
        for i in range(4): s.set(R[i], args[i] if i < len(args) else 0)
        for i in range(8): s.set(R[4 + i], saved[i])
        for i, v in enumerate(stack): s.w32(sp + i * 4, v)
        s.set(SP, sp); s.set(LR, END)
        e = s.l.uc_emu_start(s.h, C.c_uint64(entry), C.c_uint64(until), C.c_uint64(0), C.c_size_t(0))
        if s.fail: f, s.fail = s.fail, None; raise f
        assert e == 0 and s.get(PC) == until, f"error {e} pc={s.get(PC):#x} entry={entry:#x}"
        if until == END: assert [s.get(x) for x in R[4:12]] == saved and s.get(SP) == sp, "register or stack damage"
        return s.get(R[0])


class Disk:
    """A bulk-only drive. Sparse sectors."""
    def __init__(s, sectors=1 << 28, block=512): s.n, s.b, s.d, s.log, s.warm, s.faults = sectors, block, {}, [], 2, []
    def command(s, c, data):
        """Return (status, reply)."""
        op = c[0]; s.log.append(op)
        if op == 0:
            s.warm -= 1; return (int(s.warm >= 0), b"")
        if op == 3: return 0, bytes([0x70, 0, 6, 0, 0, 0, 0, 10]) + bytes(10)
        if op == 0x25: return 0, struct.pack(">II", s.n - 1, s.b)
        if op == 0x35: return 0, b""
        lba, n = struct.unpack(">I", c[2:6])[0], struct.unpack(">H", c[7:9])[0]
        assert op in (0x28, 0x2A) and n and lba + n <= s.n, (op, lba, n)
        if op == 0x28: return 0, b"".join(s.d.get(lba + i, bytes(512)) for i in range(n))
        assert len(data) == n * 512
        for i in range(n): s.d[lba + i] = data[i * 512:i * 512 + 512]
        return 0, b""


class Usb:
    """One device: descriptors, and for a hub its ports."""
    def __init__(s, speed, disk=None, ports=None, uas=False):
        s.speed, s.disk, s.ports, s.powered, s.reset, s.conf = speed, disk, ports or {}, set(), set(), 0
        s.cbw, s.reply, s.csw, s.halt, s.depth = None, None, None, set(), None
        ss, mps = speed >= 4, 1024 if speed >= 4 else 512
        ep = lambda a: struct.pack("<BBBBHB", 7, 5, a, 2, mps, 0) + (bytes([6, 0x30, 15, 0, 0, 0]) if ss else b"")
        i = b""
        if uas: i = bytes([9, 4, 0, 1, 4, 8, 6, 0x62, 0]) + ep(0x81) + ep(0x02) + ep(0x83) + ep(0x04)
        if disk: body = bytes([9, 4, 0, 0, 2, 8, 6, 0x50, 0]) + ep(0x81) + ep(0x02) + i
        else: body = bytes([9, 4, 0, 0, 1, 9, 0, 0, 0]) + struct.pack("<BBBBHB", 7, 5, 0x81, 3, 2, 8)
        s.config = struct.pack("<BBHBBBBB", 9, 2, 9 + len(body), 1, 1, 0, 0x80, 50) + body
        s.dev = struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x320 if ss else 0x210, 0 if disk else 9, 0, 3 if ss else 1, 9 if ss else 64, 1, 2, 3, 0, 0, 0, 1)
    def control(s, rt, rq, v, i, n):
        """None: stall."""
        if (rt, rq) == (0x80, 6): return (s.dev if v >> 8 == 1 else s.config)[:n]
        if (rt, rq) == (0, 9): s.conf = v; return b""
        if s.disk:
            if (rt, rq) == (0x21, 0xFF): s.cbw = s.reply = s.csw = None; s.halt = {"reset"}; return b""
            if (rt, rq) == (2, 1): s.halt.discard("reset"); s.halt.discard(i); return b""
            return None
        assert s.conf == 1
        ss = s.speed >= 4
        if (rt, rq) == (0x20, 12) and ss: s.depth = v; return b""
        if (rt, rq) == (0xA0, 6): assert v == (0x2A00 if ss else 0x2900); return bytes([12 if ss else 9, v >> 8, 4, 0, 0, 50, 0, 0])[:n]
        if (rt, rq) == (0x23, 3):
            if v == 8: s.powered.add(i)
            elif v == 4: s.reset.add(i)
            else: return None
            return b""
        if (rt, rq) == (0x23, 1): return b""
        if (rt, rq) == (0xA3, 0):
            on = i in s.ports and i in s.powered; st = 0
            if on: st = 1 | (2 if ss or i in s.reset else 0) | (0x200 if ss else 0x100 | (0x400 if s.ports[i].speed == 3 else 0))
            return struct.pack("<HH", st, 1 if on else 0)
        return None


class Host:
    """The part of a DWC3 in host mode that the driver may use. Strict: any misuse fails the test."""
    B = 0xFFB00000
    def __init__(s, cpu, tree, ssz=False, pages=2, ppc=False, ac64=True, vbus=1, dead=False):
        s.c, s.tree, s.vbus, s.dead, s.seen, s.ms, s.log = cpu, tree, vbus, dead, {}, 0, []
        s.csz = 64 if ssz else 32; s.pages = pages; s.gctl = 0x30D82000; s.hcc = int(ac64) | int(ssz) << 2 | int(ppc) << 3
        s.high = {}; s.on_ms = None; s.faults = []; s.max = 0; s.reset()
        cpu.mmio(0xFFB00000, 0x10000, s.read, s.write); cpu.mmio(0xFFF4A000, 0x1000, lambda a: s.vbus if a == 0xFFF4A300 else 0, s.no)
        cpu.trap(0x012B60A4, s.sleep); cpu.trap(0x012B7178, lambda *_: 0)
        cpu.trap(0x012B9424, s.flush); cpu.trap(0x012B92F0, s.flush_all)
        s.mem = {}; s.flushes = []; s.ports = [0x2A0, 0x2A0]
        for i, d in enumerate(tree):
            if d: s.ports[i] = 0x201 | d.speed << 10 | (2 if d.speed >= 4 else 0)
    def no(s, a, v): raise AssertionError(f"write {a:#x} = {v:#x}")
    def reset(s):
        s.run, s.crcr, s.dcbaa, s.cfg, s.erst, s.erdp, s.ersz = 0, 0, 0, 0, 0, 0, 0
        s.slots, s.ev_i, s.ev_c, s.cmd = {}, 0, 1, None
    def sleep(s, ms, *_):
        s.ms += ms
        if s.on_ms: s.on_ms()
    # Cache model: the controller sees a line only as of its last clean and invalidate.
    def flush(s, a, n, *_):
        assert n and a + n <= 0x86000000, (hex(a), n)
        s.flushes.append((a, n)); lo, hi = a & ~63, (a + n + 63) & ~63
        now = s.c.r(lo, hi - lo)
        for k in range(lo, hi, 64):
            line = now[k - lo:k - lo + 64]; m = s.mem.get(k)
            if not m: s.mem[k] = [line, line]; continue
            if line != m[0]:
                assert m[1] == m[0], f"the processor and the controller both wrote line {k:#x}"
                m[0] = m[1] = line
            elif m[1] != m[0]: s.c.w(k, m[1]); m[0] = m[1]
        return 0
    def flush_all(s, *_): s.flushes.append("all"); return 0
    def dma(s, a, n):
        if a >= 1 << 31: return bytes(s.high.setdefault(a - a % 0x1000000, bytearray(0x1000000))[a % 0x1000000:a % 0x1000000 + n])
        out = b""
        for k in range(a & ~63, a + n, 64):
            assert k in s.mem, f"controller read of a line never cleaned {k:#x}"
            out += s.mem[k][1]
        return out[a & 63:(a & 63) + n]
    def dma_w(s, a, b):
        if a >= 1 << 31: s.high.setdefault(a - a % 0x1000000, bytearray(0x1000000))[a % 0x1000000:a % 0x1000000 + len(b)] = b; return
        for k in range(a & ~63, a + len(b), 64):
            assert k in s.mem and s.c.r(k, 64) == s.mem[k][0], f"controller write to a line with unwritten data {k:#x}"
            line = bytearray(s.mem[k][1]); lo, hi = max(a, k), min(a + len(b), k + 64)
            line[lo - k:hi - k] = b[lo - a:hi - a]; s.mem[k][1] = bytes(line)
    def words(s, a, n): return list(struct.unpack(f"<{n}I", s.dma(a, n * 4)))
    def read(s, a):
        o = a - s.B
        if o == 0xC110: return s.gctl
        if o == 0xC140: return 0x4020404A
        if s.dead: return 0xFFFFFFFF if o < 0x20 else 0
        if o < 0x20: return [0x01100020, 0x02000120, s.pages << 27, 0, s.hcc, 0x480, 0x440, 0][o // 4]
        assert s.gctl & 0x3000 == 0x1000, f"host register {o:#x} read in device mode"
        if o == 0x20: return s.run
        if o == 0x24: return int(not s.run & 1)
        if o == 0x28: return 1
        if 0x420 <= o < 0x440: p, k = divmod(o - 0x420, 16); return s.ports[p] if k == 0 else 0
        raise AssertionError(f"read {a:#x}")
    def write(s, a, v):
        o = a - s.B; s.log.append((o, v))
        if o == 0xC110:
            assert v & ~0x3000 == 0x30D82000 & ~0x3000 and not s.run & 1; s.gctl = v; return
        assert s.gctl & 0x3000 == 0x1000, f"host register {o:#x} written in device mode"
        if o == 0x20:
            assert not v & 4, "interrupts enabled"
            if v & 2: s.reset(); return
            if v & 1 and not s.run & 1:
                assert s.dcbaa and s.erst and s.crcr & 1 and s.cfg
                s.cmd = [s.crcr & ~63, 1]
                if s.pages: arr = s.words(s.dcbaa, 2)[0]; assert all(s.words(arr + i * 8, 1)[0] % 4096 == 0 for i in range(s.pages))
            s.run = v
        elif o == 0x38: assert not s.run & 1; s.crcr = v
        elif o == 0x50: s.dcbaa = v
        elif o == 0x58: s.cfg = v
        elif o in (0x3C, 0x54): assert v == 0
        elif 0x420 <= o < 0x440 and o & 15 == 0:
            p = (o - 0x420) // 16; assert v & 0x200 and v & 0x10 and not v & 2, hex(v)
            if s.tree[p]: s.ports[p] |= 2 | 1 << 21
        elif o == 0x468: s.ersz = v
        elif o == 0x470: s.erst = v; base, _, n, _ = s.words(v, 4); s.er = (base, n)
        elif o == 0x478: s.erdp = v & ~15
        elif o in (0x474, 0x47C): assert v == 0
        elif o >= 0x480: s.bell((o - 0x480) // 4, v)
        else: raise AssertionError(f"write {a:#x} = {v:#x}")
    def event(s, ptr, code, left, kind, slot, ep=0):
        base, n = s.er
        s.dma_w(base + s.ev_i * 16, struct.pack("<4I", ptr, 0, left | code << 24, s.ev_c | kind << 10 | ep << 16 | slot << 24))
        s.ev_i += 1
        if s.ev_i == n: s.ev_i, s.ev_c = 0, s.ev_c ^ 1
    def trbs(s, ring):
        """Consume one transfer descriptor."""
        out = []
        while True:
            a = ring[0]; t = s.words(a, 4)
            if t[3] & 1 != ring[1]: assert not out, "descriptor rung before it was complete"; return out
            kind = t[3] >> 10 & 63
            if kind == 6:
                ring[0] = t[0]; ring[1] ^= t[3] >> 1 & 1; assert not t[3] & 1 << 4; continue
            ring[0] += 16; out.append((a, t))
            if not t[3] & 1 << 4 and kind != 2 and kind != 3: return out
    def bell(s, slot, v):
        assert s.run & 1
        if not slot: return s.commands()
        d = s.slots[slot]; ring = d["ep"][v]
        while (td := s.trbs(ring)): s.transfer(slot, d, v, td)
    def context(s, a): return s.words(a, 5)
    def commands(s):
        while (td := s.trbs(s.cmd)):
            (a, t), = td; kind, slot, code = t[3] >> 10 & 63, t[3] >> 24, 1; z = s.csz
            if s.faults and s.faults[0] == ("cmd", kind): s.faults.pop(0); s.event(a, 4, 0, 33, slot); continue
            if kind == 9:
                slot = min(set(range(1, 9)) - set(s.slots)); s.slots[slot] = {"ep": {}, "dev": None, "state": 0}
            elif kind == 10: del s.slots[slot]
            elif kind == 11:
                add, sl, ep = s.words(t[0] + 4, 1)[0], s.context(t[0] + z), s.context(t[0] + 2 * z); assert add == 3 and sl[0] >> 27 == 1
                dev = s.tree[(sl[1] >> 16 & 255) - 1]; route = sl[0] & 0xFFFFF; tier = 0
                while route:
                    p = route & 15; assert p in dev.powered and (dev.speed >= 4 or p in dev.reset); assert dev.speed < 4 or dev.depth == tier
                    assert any(x["dev"] is dev and x.get("hub") for x in s.slots.values()), "hub not described to the controller"
                    dev = dev.ports[p]; route >>= 4; tier += 1
                assert dev and dev.speed == sl[0] >> 20 & 15 and s.words(s.dcbaa + slot * 8, 1)[0]
                assert ep[1] >> 16 == (512 if dev.speed >= 4 else 64) and ep[1] >> 3 & 7 == 4
                s.slots[slot].update(dev=dev, state=2, ep={1: [ep[2] & ~15, ep[2] & 1]}); dev.halt = set()
            elif kind == 12:
                d = s.slots[slot]; add, sl = s.words(t[0] + 4, 1)[0], s.context(t[0] + z); drop = s.words(t[0], 1)[0]; assert add & 1
                assert drop in (0, add & ~1); assert not drop or not d["dev"].halt, "pipes restarted before the drive"
                for i in range(2, 32):
                    if drop >> i & 1: assert d["stopped"] >> i & 1; del d["ep"][i]
                if sl[0] >> 26 & 1: assert sl[1] >> 24 == 4; d["hub"] = True
                for i in range(2, 32):
                    if add >> i & 1:
                        e = s.context(t[0] + z * (1 + i)); assert sl[0] >> 27 >= i and e[1] >> 3 & 7 == (6 if i & 1 else 2)
                        assert not d["ep"].get(i), "pipe added twice"
                        assert e[1] >> 16 == (1024 if d["dev"].speed >= 4 else 512) and e[1] >> 1 & 3 == 3; d["ep"][i] = [e[2] & ~15, e[2] & 1]
            elif kind == 15: s.slots[slot]["stopped"] = s.slots[slot].get("stopped", 0) | 1 << (t[3] >> 16 & 31)
            elif kind == 14: pass
            else: raise AssertionError(kind)
            s.event(a, code, 0, 33, slot)
    def transfer(s, slot, d, ep, td):
        dev = d["dev"]; last = td[-1][0]
        fault = s.faults and s.faults[0]
        if ep == 1:
            t = td[0][1]; rt, rq, v = t[0] & 255, t[0] >> 8 & 255, t[0] >> 16; i, n = t[1] & 0xFFFF, t[1] >> 16
            assert t[3] >> 6 & 1 and t[2] == 8 and len(td) == (3 if n else 2) and td[-1][1][3] >> 5 & 1
            assert t[3] >> 16 & 3 == ((3 if rt & 128 else 2) if n else 0)
            r = dev.control(rt, rq, v, i, n)
            if r is None: return s.event(td[0][0], 6, 0, 32, slot, ep)
            if n: s.dma_w(td[1][1][0], r); assert len(r) <= td[1][1][2] & 0x1FFFF
            return s.event(last, 1, 0, 32, slot, ep)
        total = sum(t[2] & 0x1FFFF for _, t in td); s.max = max(s.max, total); mps = 1024 if dev.speed >= 4 else 512; done = 0
        for k, (a, t) in enumerate(td):
            n = t[2] & 0x1FFFF; done += n
            assert t[0] // 65536 == (t[0] + n - 1) // 65536, "crosses 64 KiB"
            want = 0 if k == len(td) - 1 else min(31, -(-total // mps) - done // mps); assert t[2] >> 17 & 31 == want
            assert bool(t[3] >> 5 & 1) == (k == len(td) - 1) and t[3] >> 2 & 1 == ep & 1
        assert not dev.halt, "endpoint used before the drive was reset"
        address = lambda t: t[0] | t[1] << 32
        if not ep & 1:
            data = b"".join(s.dma(address(t), t[2] & 0x1FFFF) for _, t in td)
            if dev.cbw is None:
                assert len(data) == 31 and data[:4] == b"USBC" and data[13] == 0; dev.cbw = data
                tag, n, flags, _, size = struct.unpack("<4xIIBBB", data[:15]); cmd = data[15:15 + size]
                if fault and fault[0] == cmd[0] and fault[1] == "gone": s.vbus = 0; return
                if n and flags >> 7: st, dev.reply = dev.disk.command(cmd, b""); assert len(dev.reply) <= n
                elif n: dev.want = n; return s.event(last, 1, 0, 32, slot, ep)
                else: st = dev.disk.command(cmd, b"")[0]
            else:
                assert len(data) == dev.want; st = dev.disk.command(dev.cbw[15:], data)[0]; tag = struct.unpack("<I", dev.cbw[4:8])[0]
            op = dev.cbw[15]; dev.csw = struct.pack("<4sIIB", b"USBS", tag, 0, st)
            if fault and fault[0] == op: s.faults.pop(0); s.spoil(dev, fault[1])
            return s.event(last, 1, 0, 32, slot, ep)
        if dev.reply is not None: data, dev.reply = dev.reply, None
        elif dev.csw == "none": return
        else: data, dev.csw, dev.cbw = dev.csw, None, None
        if data == "stall": dev.halt = {0x81}; return s.event(td[0][0], 6, total, 32, slot, ep)
        for k, (a, t) in enumerate(td):
            n = t[2] & 0x1FFFF; s.dma_w(address(t), data[:n]) if data[:n] else None; data = data[n:]
        s.event(last, 1, 0, 32, slot, ep)
    @staticmethod
    def spoil(dev, how):
        if how == "stall": dev.reply = "stall"
        elif how == "silent": dev.csw = "none"
        elif how == "tag": dev.csw = dev.csw[:4] + b"\1\2\3\4" + dev.csw[8:]
        elif how == "check": dev.csw = dev.csw[:12] + b"\1"


def field(cpu, name):
    """Names of ProSsd in order, from the header."""
    names = "state why active stop busy skip generation bound".split() + [f"caps{i}" for i in range(6)] + \
            "gctl sectors speed port route reads writes retries errors no_sync".split()
    return cpu.u32(cpu.sym["g_pro_ssd"] + 4 * names.index(name))


def plug(cpu, host, counts):
    """Run the stock tail of USB start from the hooked call, then return how it ended."""
    seen = []
    cpu.w32(0x02F38028, 0)
    for a in (0x011E8DE4, 0x011E8BA8): cpu.trap(a, lambda *_: seen.append("connected") or 0)
    # Stock frame of 0x021A98EC: push {r4-r7, r11, lr}
    sp = STACK - 24
    for i, v in enumerate((*[0xC0DE0000 + i for i in range(4)], 0xC0DE0007, END)): cpu.w32(sp + 4 * i, v)
    for i in range(8): cpu.set(R[4 + i], 0xC0DE0000 + i)
    cpu.set(R[4], 0xFFB0C704); cpu.set(R[0], 0xFFB0C704); cpu.set(R[1], 0x80000000); cpu.set(SP, sp); cpu.set(LR, 0)
    e = cpu.l.uc_emu_start(cpu.h, C.c_uint64(0x021AA17C), C.c_uint64(END), C.c_uint64(0), C.c_size_t(0))
    if cpu.fail: f, cpu.fail = cpu.fail, None; raise f
    assert e == 0 and cpu.get(PC) == END and cpu.get(SP) == STACK and cpu.get(R[0]) == 0
    assert [cpu.get(x) for x in R[4:12]][:4] == [0xC0DE0000 + i for i in range(4)] and cpu.get(R[11]) == 0xC0DE0007
    return seen


def ssd(new, log):
    def machine(tree, option=3, **k):
        cpu = new(); host = Host(cpu, tree, **k); cpu.menu(option); host.device = []
        cpu.trap(0x02322158, lambda a, v, *_: host.device.append((a, v)) or 0)
        cpu.trap(0x023221D0, lambda a, *_: 0)
        cpu.trap(0x021A98EC, lambda *_: host.device.append("restart") or 0)
        cpu.trap(0x011E8CA8, lambda *_: 0); cpu.trap(0x011F7820, lambda *_: 0); cpu.trap(0x011DA978, lambda *_: 0)
        # the stock card driver behind the hooks
        host.card = []
        cpu.trap(0x011E9694, lambda *_: host.card.append("open") or 1)
        return cpu, host
    connect = (0xFFB0C704, 0x80000000)
    # 1. Off, and FAST: the stock start, no host access at all.
    for option in (0, 1):
        cpu, h = machine([None, None], option)
        assert plug(cpu, h, 0) == ["connected"] * 2 and h.device[0] == connect and not h.log; log("start_stock")
    # 2. CHECK reads capabilities and stays a device.
    cpu, h = machine([None, None], 2)
    assert plug(cpu, h, 0) == ["connected"] * 2 and h.device[0] == connect and not h.log and field(cpu, "caps0") == 0x01100020 and field(cpu, "why") == 0; log("check")
    # 3. Refusals happen before the port changes role.
    for k, why in (({"dead": True}, 2), ({"ppc": True}, 3), ({"ac64": False}, 4), ({"pages": 9}, 5), ({"vbus": 0}, 6)):
        cpu, h = machine([None, Usb(4, Disk())], **k)
        assert plug(cpu, h, 0) == ["connected"] * 2 and h.device[0] == connect and not h.log and field(cpu, "why") == why; log("refused")
    # 4. Nothing or no drive: back to a clean stock start, port role restored.
    for tree in ([None, None], [Usb(3, ports={}), None], [None, Usb(4, Disk(block=4096))], [None, Usb(4, Disk(1 << 32))]):
        cpu, h = machine(tree); assert plug(cpu, h, 0) == [] and h.device == ["restart"]
        assert h.gctl == 0x30D82000 and not h.run & 1 and field(cpu, "active") == 0 and field(cpu, "state") == 0; log("no_drive")
    trees = {"direct": lambda d: [None, Usb(4, d)], "direct_usb2": lambda d: [Usb(3, d), None], "uas": lambda d: [None, Usb(4, d, uas=True)],
             "hub": lambda d: [Usb(3, ports={}), Usb(4, ports={2: Usb(4, d)})], "hub_usb2": lambda d: [Usb(3, ports={3: Usb(3, d)}), None],
             "two_hubs": lambda d: [None, Usb(5, ports={1: Usb(5, ports={4: Usb(5, d)})})]}
    for name, make in trees.items():
        for wide in (False, True):
            d = Disk(); cpu, h = machine(make(d), ssz=wide, pages=0 if wide else 2)
            assert plug(cpu, h, 0) == [] and not h.device and cpu.u32(0x02F38028) & 255 == 1, name
            assert field(cpu, "state") == 2 and field(cpu, "sectors") == d.n and h.gctl == 0x30D81000; log("enumerate_" + name)
            io(cpu, h, d, log)
            cpu.trap(0x011E9694, lambda *_: 1)
            h.device.clear(); cpu.call(0x021AA3A8)
            assert h.gctl == 0x30D82000 and not h.run & 1 and (0xFFB0C704, 0x40000000) in h.device and field(cpu, "active") == 0; log("stop")
            assert io_raw(cpu, 0x011EBFBC, 0x10000, 5, 1, 0x50000000) == 2 and not h.card; log("after_stop_no_card_access")
    faults(machine, log)
    # A powered hub that reports itself as a charger starts USB only in SSD mode, with outside power.
    for option in range(4):
        for kind, code in ((0, 0), (0x10, 1), (0x20, 3), (0x30, 2)):
            for vbus in (0, 1):
                cpu, h = machine([None, None], option, vbus=vbus); votes = []
                cpu.trap(0x011DA978, lambda a, b, *_: votes.append((a, b)) or 0)
                cpu.trap(0x0120BE60, lambda r, p, *_: cpu.w(p, struct.pack("<H", kind)) or 0)
                want = kind == 0x10 or (option == 3 and vbus and kind > 0x10)
                for site in (0x023553BC, 0x0235543C):
                    votes.clear(); assert cpu.call(site, until=site + 4) is not None and cpu.get(R[0]) == want
                    assert votes == [(0xFFFFFFFF, 1)] * want and cpu.r(0x01879067, 1)[0] == code
                log("port_type")


def io_raw(cpu, entry, handle, lba, n, address):
    return cpu.call(entry, handle, lba, n, 0, stack=(address & 0xFFFFFFFF, address >> 32))


def mount(cpu, h, handle=0x10000, card=2):
    """Stock identify through the hook. The card layer below answers `card`."""
    cpu.trap(0x011EB3BC, lambda *_: 0, True)
    out = 0x04F00000; cpu.w(out, bytes(16))
    stop = {"n": 0}
    # Stock's own body is replaced at its first call by the card's answer.
    def body(*_):
        fp = cpu.get(R[11]); cpu.w32(cpu.get(R[5]), 512); cpu.w(cpu.get(R[4]), struct.pack("<Q", 0x1234000)); stop["n"] += 1
        cpu.set(SP, fp - 20); cpu.set(LR, 0x011EB460); return card
    cpu.trap(0x011E9694, body)
    r = cpu.call(0x011EB380, handle, out, out + 8)
    assert stop["n"] == 1 and r == card
    return struct.unpack("<IxxxxQ", cpu.r(out, 16))


def io(cpu, h, d, log):
    n = field(cpu, "sectors")
    assert mount(cpu, h, 0) == (512, 0x1234000) and field(cpu, "bound") == 0; log("slot1_stays_card")
    assert mount(cpu, h, card=5) == (512, 0x1234000) and field(cpu, "bound") == 0; log("failed_card_stays_card")
    assert mount(cpu, h) == (512, n) and field(cpu, "bound") == field(cpu, "generation"); log("mount")
    pattern = lambda k, size: bytes((i * 7 + k + (i >> 9)) & 255 for i in range(size))
    # through the real slot 2 driver entries, low aligned, low odd, and above 4 GB
    cpu.w(0x00F69BB0, struct.pack("<BxxxI", 1, 0x10000) * 2); cpu.trap(0x00F25154, lambda *_: 2)
    for k, (address, count) in enumerate(((0x50000000, 1), (0x5000F040, 8), (0x50001234 & ~3, 300), (0x50010000, 5000), (0x1_20000000, 3), (0x1_20FF0010 - 0xF00000, 4500), (0x90000040, 64))):
        data = pattern(k, count * 512); lba = 1000 + k * 10000; high = address >= 1 << 31
        def put(b):
            if high: base = address - address % 0x1000000; h.high.setdefault(base, bytearray(0x1000000))[address % 0x1000000:address % 0x1000000 + len(b)] = b
            else: cpu.w(address, b)
        h.flushes.clear(); d.log.clear(); put(data)
        assert io_raw(cpu, 0x011EC234, 0x10000, lba, count, address) == 0
        assert b"".join(d.d[lba + i] for i in range(count)) == data and d.log[:1] == [0x2A] and (d.log[-1] == 0x35) == (count <= 8)
        assert h.flushes.count("all") == int(high and bool(address & 63)); log("write")
        put(bytes(len(data))); h.flushes.clear()
        assert io_raw(cpu, 0x00F25500 + 0x4C if False else 0x011EBFBC, 0x10000, lba, count, address) == 0
        assert (h.dma(address, len(data)) if high else cpu.r(address, len(data))) == data
        assert h.flushes.count("all") == 2 * int(high and bool(address & 63)); log("read")
    assert h.max <= 2 << 20
    h.card.clear(); assert io_raw(cpu, 0x011EBFBC, 0x10000, n - 1, 2, 0x50000000) == 6; log("past_end")
    for i in range(70): assert io_raw(cpu, 0x011EBFBC, 0x10000, 1000, 1, 0x50000000) == 0
    log("ring_wraps")


def faults(machine, log):
    def ready():
        d = Disk(); cpu, h = machine([None, Usb(4, d)]); plug(cpu, h, 0); mount(cpu, h); h.card.clear(); cpu.w(0x50000000, bytes(range(256)) * 32); return cpu, h, d
    for op, entry in ((0x28, 0x011EBFBC), (0x2A, 0x011EC234)):
        for how in ("silent", "tag", "check") + (("stall",) if op == 0x28 else ()):
            cpu, h, d = ready(); h.faults = [(op, how)]
            assert io_raw(cpu, entry, 0x10000, 50, 16, 0x50000000) == 0 and not h.faults and field(cpu, "state") == 2; log("recovered")
            assert (d.d.get(50) or bytes(512)) == (bytes(range(256)) * 2 if op == 0x2A else bytes(512))
        cpu, h, d = ready(); h.faults = [(op, "silent")] * 3
        assert io_raw(cpu, entry, 0x10000, 50, 16, 0x50000000) == 2 and field(cpu, "state") == 3 and field(cpu, "busy") == 0
        assert io_raw(cpu, entry, 0x10000, 50, 16, 0x50000000) == 2 and not h.card; log("lost_is_card_absent")
        cpu, h, d = ready(); h.faults = [(op, "gone")]; t = h.ms
        assert io_raw(cpu, entry, 0x10000, 50, 16, 0x50000000) == 2 and h.ms - t < 50 and not h.card; log("unplugged_ends_quickly")
    # Drive appears after the mount: the slot stays the card until the next mount.
    d = Disk(); cpu, h = machine([None, Usb(4, d)]); assert mount(cpu, h) == (512, 0x1234000)
    plug(cpu, h, 0); assert field(cpu, "state") == 2 and field(cpu, "bound") == 0; log("late_drive_waits_for_mount")
    # Replugged drive is not trusted until it is mounted again.
    mount(cpu, h); cpu.call(0x021AA3A8); h.tree[1].disk.warm = 2; plug(cpu, h, 0); assert field(cpu, "state") == 2
    assert io_raw(cpu, 0x011EC234, 0x10000, 1, 1, 0x50000000) == 2 and 1 not in d.d; log("replug_needs_mount")
    # Option turned off while mounted: still the drive, never the card.
    cpu, h, d = ready(); cpu.menu(0); assert io_raw(cpu, 0x011EC234, 0x10000, 9, 1, 0x50000000) == 0 and 9 in d.d and not h.card; log("option_change_safe")


def passthrough(new, base, log):
    """Card slots with nothing bound: same registers and stack at the second stock instruction."""
    for entry, words in ((0x011EBFBC, 9), (0x011EC234, 8), (0x021AA3A8, 4)):
        for handle in (0, 0x10000):
            got = []
            for make in (base, new):
                cpu = make(); state = []
                def look(*_):
                    state.append([cpu.get(x) for x in R] + [cpu.get(SP), cpu.r(cpu.get(SP), words * 4 + 8)]); raise StopIteration
                cpu.trap(entry + 4, look)
                try: cpu.call(entry, handle, 0x1234, 0x5678, 0, stack=(0x11111111, 0x2222))
                except StopIteration: pass
                state[0][12] = 0  # r12 is free at a call
                got.append(state)
            assert got[0] == got[1], hex(entry); log("stock_passthrough")
    for tc in (0, 2):   # the recorder's receive call: any other message, or an error, passes unchanged
        cpu = new(); cpu.call(cpu.sym["gfx_pro_hook_menu_commit"], 0x7F6, tc)
        for kind, r in ((0x128F, 0), (0x1273, 0), (0x24, 0), (0x128E, -1), (0x128E, 0)):
            if kind == 0x128E and r == 0 and tc: continue
            wrote = []; cb = MEM(lambda *x: wrote.append(x[2]) if x[2] < STACK - 0x1000 else None); h = C.c_size_t(); cpu.keep.append(cb)
            assert cpu.l.uc_hook_add(cpu.h, C.byref(h), HOOK_WRITE, cb, None, C.c_uint64(0), C.c_uint64(0x4FFFFFF)) == 0
            args = []; cpu.trap(0x012B6EE8, lambda *a: args.append(a[:3]) or cpu.w(0x02D6A730, struct.pack("<H", kind)) or r)
            assert cpu.call(0x0232C80C) == (0 if r == 0 else 0xFFFFFF01) and args == [(32, 0x02D6A730, 0xFFFFFFFF)] and not wrote, wrote
        log("recorder_receive_passthrough")


class Mtp:
    """Stock stream, stock completion handler, a card and a USB sender."""
    BUF = 0x2E55A034
    def __init__(s, cpu, size, option, card_first, limit=0, fail_at=None):
        s.c, s.size, s.limit, s.sent, s.queue, s.card, s.live, s.fail_at, s.reads = cpu, size, min(limit, size), bytearray(), [], [], None, fail_at, 0
        s.first_card, s.over, s.closed = card_first, 0, 0
        cpu.menu(option); obj = 0x04E00000; cpu.w(obj, bytes(256)); cpu.w(obj + 56, struct.pack("<Q", size))
        cpu.w(0x02945600, bytes(0x200)); cpu.w32(0x03380FC8 + 0x5C8, 0)
        cpu.trap(0x021C06B8, lambda *_: obj); cpu.trap(0x021C4898, lambda *_: 0)
        cpu.trap(0x021C3364, s.opened); cpu.trap(0x021B292C, lambda *_: 0)
        cpu.trap(0x012B3190, s.read); cpu.trap(0x021B29F0, lambda st, n, *_: s.queue.append((st, n)) or 0)
        cpu.trap(0x021B7AD8, s.send); cpu.trap(0x021C2CA4, s.close); cpu.trap(0x012B60A4, lambda *_: s.finish() or 0)
    def opened(s, *_): s.c.w32(0x02945728, 0x42); s.pos = 0; s.begin = True; return 0
    def read(s, cb, fd, n, buf):
        assert fd == 0x42 and n and s.BUF <= buf and buf + n <= s.BUF + 0x400000 and s.pos + n <= s.size, (hex(buf), n, s.pos, s.size, s.limit, s.parts, fd, s.card)
        if s.live: assert buf + n <= s.live[0] or buf >= s.live[0] + s.live[1], "card writes over data being sent"
        assert not s.card, "two card reads at once"
        s.card.append((cb, buf, n, s.pos)); s.pos += n; s.reads += 1
        if s.live: s.over += 1
        return 0
    def finish(s):
        if not s.card: return
        cb, buf, n, pos = s.card.pop(0); bad = s.fail_at is not None and pos <= s.fail_at < pos + n
        if not bad: s.c.w(buf, s.big[pos:pos + n])
        s.done.append((cb, int(bad), 0 if bad else n))
    def send(s, buf, _, lo, hi):
        s.live = (buf, lo); s.parts.append((buf, lo)); return 0
    def close(s, *_):
        """Stock closes the card file first, then sends the last part."""
        s.closed += 1; s.c.w32(0x02945754, 0)
        if not s.c.u32(0x02945760): s.send(s.c.u32(0x02945738), 0, s.c.u32(0x02945740), 0)
        return 0
    def run(s, big, stop_after=None):
        s.big, s.done, s.parts, s.pos, s.begin = big, [], [], 0, False
        step = lambda kind, off: s.c.call(0x021C35DC, 0x021B7AD8, 7, 0x1000, 0, stack=(off & 0xFFFFFFFF, off >> 32, 0, s.limit and s.limit - off, kind))
        step(1, 0); assert s.begin
        s.c.call(0x021C2EF4, 0x42, s.c.u32(0x02945738), s.c.u32(0x02945740))
        total = min(s.size, s.limit or s.size)
        for _ in range(100000):
            if s.done: cb, st, n = s.done.pop(0); s.c.call(cb, st, n)
            elif s.queue: assert not s.live; st, n = s.queue.pop(0); s.c.call(s.c.u32(0x03381500), st, n)
            elif s.card and (s.first_card or not s.live): s.finish()
            elif s.live:
                s.sent += s.c.r(*s.live); s.live = None
                if len(s.sent) == total or (stop_after and len(s.parts) >= stop_after): return
                step(2, len(s.sent))
            elif s.closed: return
            else: raise AssertionError("transfer stopped")
        raise AssertionError("no end")


def mtp(new, base, log):
    big = bytes(bytearray((i * 31 ^ i >> 8 ^ i >> 16) & 255 for i in range(65536))) ; big = b"".join(struct.pack("<I", k) + big[4:] for k in range(300))
    H = 0x1FFC00
    for size in (5, 1000, H - 12, H - 11, 3 * H - 12, 0x3FFBF4, 0x3FFBF5, 9_000_001, 19_000_000):
        for limit in (0, 7_000_000):
            for first in (True, False):
                want = big[:min(size, limit or size)]; seen = []
                for make, option in ((base, None), (new, 0), (new, 1)):
                    cpu = make()
                    if option is None: cpu.menu = lambda *_: None
                    m = Mtp(cpu, size, option, first, limit); m.run(big[:size])
                    assert m.sent == want, (size, limit, option, len(m.sent), m.parts, bytes(m.sent[:9]), want[:9]); seen.append((m.parts, m.reads, m.closed))
                    if option == 1 and len(want) > H: assert m.over == len(m.parts) - 1 and cpu.u32(cpu.sym["g_pro_readahead"] + 36) + cpu.u32(cpu.sym["g_pro_readahead"] + 40) == m.over
                assert seen[0] == seen[1], "off must equal stock"; log("mtp_file")
    # A card error stops the file with the stock close, at once or on the part it belongs to.
    for at in (0, H, 3 * H):
        cpu = new(); m = Mtp(cpu, 9_000_001, 1, True, fail_at=at); m.run(big[:9_000_001])
        assert m.closed == 1 and cpu.u32(0x02945760) == 0x80000000 and m.sent == big[:len(m.sent)] and len(m.sent) < 9_000_001; log("mtp_card_error")
    # Cancelled with a read running, then the next file.
    for lands in (True, False):
        cpu = new(); m = Mtp(cpu, 9_000_001, 1, False); m.run(big[:9_000_001], stop_after=1); (cb, buf, k, _), = m.card
        n = Mtp(cpu, 5_000_000, 1, True); slept = []
        def late(ms, *_):
            slept.append(ms)
            if lands and len(slept) == 20: cpu.w(buf, b"\xEE" * k); cpu.w32(cpu.sym["g_pro_readahead"] + 4, 3)
            return 0
        cpu.trap(0x012B60A4, late); n.run(big[1000:5_001_000])
        assert n.sent == big[1000:5_001_000] and len(slept) == (20 if lands else 1000) and bool(n.over) == lands; log("mtp_cancel_then_next")


def audio(new, base, log):
    """The stock level-meter scan at 0x0129B6C8 over a 24-bit capture ring that the DMA keeps filling."""
    import random
    CTX, BUF, PCM, REC, FP = 0x018C2A00, 768, 0x30000000, 0x30100000, STACK - 0x100
    LEAD = 14    # the ring does not start on a cache line
    def run(make, ticks, filt=0, tc=0, frame=33632, code=4, n=60, seed=1, amp=6000000):
        cpu = make(); rng = random.Random(seed); cpu.map(PCM, 0x200000); cpu.trap(0x012B9424, lambda *_: 0)
        if make is new:
            for row, i, v in ((0x7F4, 31, filt), (0x7F6, 33, tc)):
                cpu.s_menu = cpu.call(cpu.sym["gfx_pro_hook_menu_commit"], row, v); assert cpu.call(cpu.sym["gfx_pro_native_menus_get_val"], i) == v
        cpu.w32(REC_PTR, REC); cpu.w(REC + 0xF94, struct.pack("<5I", frame, frame, {1: 2073599, 2: 2073599, 3: 2159999, 5: 2159999}.get(code, 2589407), 0, code << 16))
        ring = PCM + LEAD
        for i in range(128): cpu.w(CTX + 0x68 + i * 12, struct.pack("<II", ring + (i % n) * BUF * 6, BUF))
        cpu.w32(CTX + 0x48, 0); cpu.w32(CTX + 0x4C, 0); cpu.w32(CTX + 0x50, 24); cpu.w32(CTX + 0x5C, n)
        pos, total, src, bad, meters = 1, 0, bytearray(n * BUF * 6), [], []
        def wrote(*x):
            at, size = x[2], x[3]
            if ring - LEAD <= at < ring + len(src) and at + size > (ring + pos * 6 & ~63): bad.append((hex(at), size))
        cb = MEM(wrote); h = C.c_size_t(); cpu.keep.append(cb)
        assert cpu.l.uc_hook_add(cpu.h, C.byref(h), HOOK_WRITE, cb, None, C.c_uint64(PCM), C.c_uint64(PCM + 0xFFFFF)) == 0
        def put(a, b):   # what the microphone path stored: a loud 100 Hz tone with an offset, and noise
            for k in range(a, b):
                v = int(amp * math.sin(2 * math.pi * 100 * k / 48000)) + 400000 + rng.randrange(-2000, 2000)
                src[k * 6:k * 6 + 6] = struct.pack("<i", v)[:3] + struct.pack("<i", -v // 2)[:3]
            cpu.w(ring + a * 6, bytes(src[a * 6:b * 6]))
        put(0, pos)
        cpu.trap(0x01299770, lambda p, *_: cpu.w32(p, ring + pos * 6 + pos % 6) or 0)
        for step in ticks:
            put(pos, pos + step); pos += step; assert pos < n * BUF
            for i, v in ((10, CTX), (11, FP)): cpu.set(R[i] if i < 13 else R[i], v)
            cpu.w32(FP - 0xA8, 0xAAAAAAAB); cpu.set(SP, STACK - 0x800)
            e = cpu.l.uc_emu_start(cpu.h, C.c_uint64(0x0129B6C8), C.c_uint64(0x0129B8A0), C.c_uint64(0), C.c_size_t(0))
            if cpu.fail: raise cpu.fail
            assert e == 0 and cpu.get(PC) == 0x0129B8A0 and cpu.get(SP) == STACK - 0x800, (e, hex(cpu.get(PC)))
            meters.append([cpu.get(x) for x in (R[9], R[12], LR, R[8], R[10], R[11])])
            cpu.w32(CTX + 0x48, cpu.get(R[9])); cpu.w32(CTX + 0x4C, cpu.get(R[12]))
        assert not bad, bad[:4]
        return bytes(src), cpu.r(ring, len(src)), meters, pos, cpu
    short = [1, 9, 10, 11, 800, 767, 1, 1603, 33, 1600, 1700, 64, 2, 1601] * 2
    src, out, stock, *_ = run(base, short); assert out == src
    a, b, m, *_ = run(new, short); assert (a, b, m) == (src, src, stock); log("OFF: same ring, meter and registers as stock")
    left = lambda b, i: int.from_bytes(b[i * 6:i * 6 + 3], "little", signed=True)
    for mode in (1, 2, 3):
        amp = 7900000 if mode == 2 else 6000000; one = run(new, short, mode, amp=amp); two = run(new, [1, sum(short[1:14])] + short[14:], mode, amp=amp)   # the first tick only marks the start
        src = one[0]; end = one[3]; safe = ((PCM + LEAD + end * 6 & ~63) - PCM - LEAD) // 6 - 1
        same = one[1][:safe * 6] == two[1][:safe * 6]; assert same, "output depends on tick size"
        assert one[1][safe * 6 + 12:] == src[safe * 6 + 12:]
        assert sum(one[1][i * 6:i * 6 + 6] != src[i * 6:i * 6 + 6] for i in range(safe)) > safe * .9
        mean = sum(left(one[1], i) for i in range(9600, 14400)) / 4800; peak = max(abs(left(one[1], i)) for i in range(9600, safe))
        if mode != 2: assert abs(mean) < 40000, mean           # the 400000 offset is gone
        if mode == 2: assert peak <= 0x7FFFFF * 10 ** (-1 / 20) + 100, peak   # input peak is over -0.1 dB
        log(f"filter {mode}: every finished sample once, none at the write position")
    def record(make, order, filt=0, tc=0, lead=0, late=1, blocks=150, frames=960, buffers=41):
        """What the recorder finds in each finished block, with the meter and the real receive call in any order."""
        cpu = make(); rng = random.Random(order); cpu.map(PCM, 0x200000); cpu.trap(0x012B9424, lambda *_: 0)
        if make is new:
            for row, v in ((0x7F4, filt), (0x7F6, tc)): cpu.call(cpu.sym["gfx_pro_hook_menu_commit"], row, v)
        cpu.w32(REC_PTR, REC); cpu.w(REC + 0xF94, struct.pack("<5I", 40000, 40000, 2589407, 0, 4 << 16))
        size = frames * 6; at = lambda b: PCM + lead + b % buffers * size
        dma, bad, got, kind = [at(0)], [], [], [0x128E]
        cb = MEM(lambda *x: bad.append(hex(x[2])) if dma[0] & ~63 <= x[2] < (dma[0] & ~63) + 64 else None); h = C.c_size_t(); cpu.keep.append(cb)
        assert cpu.l.uc_hook_add(cpu.h, C.byref(h), HOOK_WRITE, cb, None, C.c_uint64(PCM), C.c_uint64(PCM + 0xFFFFF)) == 0
        cpu.trap(0x01299770, lambda p, *_: cpu.w32(p, dma[0]) or 0); cpu.w(CTX + 0x48, bytes(8)); cpu.w32(CTX + 0x50, 24)
        cpu.trap(0x012B6EE8, lambda q, p, *_: cpu.w(p, struct.pack("<H", kind[0])) or 0)
        for i in range(20): cpu.w(CTX + 0x68 + i * 12, struct.pack("<II", at(i), frames))
        pos, shown = 0, 0
        while shown < blocks:
            step = rng.randrange(1, 900); new_pos = pos + step
            while pos < new_pos:
                n = min(new_pos - pos, frames - pos % frames); cpu.w(at(pos // frames) + pos % frames * 6, tone[pos * 6:(pos + n) * 6]); pos += n
            b = pos // frames; dma[0] = at(b) + pos % frames * 6; cpu.w32(CTX + 0x54, b & 127); cpu.w32(CTX + 0x5C, b + 2 & 127)
            for i in range(b, b + 20): cpu.w(CTX + 0x68 + (i & 127) * 12, struct.pack("<II", at(i), frames))
            def meter():
                if pos % frames == 0: return
                cpu.set(R[10], CTX); cpu.set(R[11], FP); cpu.w32(FP - 0xA8, 0xAAAAAAAB); cpu.set(SP, STACK - 0x800)
                e = cpu.l.uc_emu_start(cpu.h, C.c_uint64(0x0129B6C8), C.c_uint64(0x0129B8A0), C.c_uint64(0), C.c_size_t(0))
                if cpu.fail: raise cpu.fail
                assert e == 0 and cpu.get(PC) == 0x0129B8A0; cpu.w32(CTX + 0x48, cpu.get(R[9])); cpu.w32(CTX + 0x4C, cpu.get(R[12]))
            def message():
                kind[0] = 0x128F; assert cpu.call(0x0232C80C) == 0; kind[0] = 0x128E; assert cpu.call(0x0232C80C) == 0
            ready = b - shown >= (late if shown else 1); todo = [meter] * rng.randrange(2) + [message] * ready; rng.shuffle(todo)
            for f in todo: f()
            if ready:
                for i in range(shown, b): got.append(cpu.r(at(i), size))
                shown = b
        assert not bad, bad[:4]
        return b"".join(got[:blocks])
    rng = random.Random(5); tone = b"".join(struct.pack("<i", int(6000000 * math.sin(2 * math.pi * 100 * k / 48000)) + 400000 + rng.randrange(-2000, 2000))[:3] + struct.pack("<i", -k * 40 % 4000000)[:3] for k in range(200000))
    n = 150 * 960
    assert record(new, 1) == record(base, 1) == tone[:n * 6]; log("OFF: the recorder gets what the DMA stored")
    for filt, tc in ((1, 0), (0, 2), (3, 2)):
        first = record(new, 1, filt, tc); assert sum(first[i * 6 + (0 if filt else 3):][:3] != tone[i * 6 + (0 if filt else 3):][:3] for i in range(n)) > n * .99
        for order in (2, 3): assert record(new, order, filt, tc, late=order) == first
        log("the recorder gets every finished block processed once, whatever comes first")
        odd = record(new, 4, filt, tc, lead=14); assert sum(odd[i] != first[i] for i in range(len(odd))) <= 150 * 66; log("buffers off a cache line: only the last line can be late")
    for code, per5, fps in ((1, 10010, 24), (2, 10000, 24), (3, 9600, 25), (4, 8008, 30), (5, 9600, 25), (6, 8008, 30)):
        start = 40000; s0, o, m, end, cpu = run(new, short, 0, 2, start, code)
        assert all(o[i * 6:i * 6 + 3] == s0[i * 6:i * 6 + 3] for i in range(end)), "left channel"
        r = [int.from_bytes(o[i * 6 + 3:i * 6 + 6], "little", signed=True) for i in range(end - 12)]
        edges = [i for i in range(1, len(r)) if (r[i] >= 0) != (r[i - 1] >= 0)]; half = per5 / 5 / 160; bits, k = [], 0
        while k + 1 < len(edges):   # biphase mark: one long gap is 0, two short gaps are 1
            if edges[k + 1] - edges[k] > half * 1.5: bits.append((0, edges[k])); k += 1
            else: bits.append((1, edges[k])); k += 2
        sync = [0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1]; v = [x[0] for x in bits]; got = []
        for i in range(64, len(v) - 15):
            if v[i:i + 16] == sync:
                f = v[i - 64:i]; bcd = lambda p, n: sum(f[p + j] << j for j in range(n)); got.append((bcd(56, 2) * 10 + bcd(48, 4), bcd(40, 3) * 10 + bcd(32, 4), bcd(24, 3) * 10 + bcd(16, 4), bcd(8, 2) * 10 + bcd(0, 4)))
        def label(f):
            if code in (4, 6): d = f % 17982; f += 18 * (f // 17982) + (2 * ((d - 2) // 1798) if d > 1 else 0)
            return f // fps // 3600 % 24, f // fps // 60 % 60, f // fps % 60, f % fps
        assert len(got) >= 6 and got == [label(start + i + (got[0] != label(start))) for i in range(len(got))], (code, got, label(start))
        cpu.call(cpu.sym["gfx_pro_tc_live_tick"]); w = cpu.call(cpu.sym["gfx_pro_tc_display_word"]); h, mi, se, fr = label(start)
        assert w == 0x80000000 | h << 24 | mi << 16 | se << 8 | fr, hex(w)
        log("LTC decoded back from the right channel at the recorder's own time, and the same time shown")


def clean(new, base, log):
    """Sensor cleaning through the stock state machine: UI event 81 starts, reply 0x8029 with the newest id ends."""
    def run(make, option, key, fail_second=False):
        cpu = make(); sent, ui = [], []; cpu.w32(0x01CBF0EC, 0x010D0000)   # as the stock counters start
        if make is new: cpu.call(cpu.sym["gfx_pro_hook_menu_commit"], 0x809, option); assert cpu.call(cpu.sym["gfx_pro_native_menus_get_val"], 52) == option
        for a in (0x02123E70, 0x02124124, 0x02123D1C): cpu.trap(a, lambda x, *_, a=a: ui.append((hex(a), x)) or 0)
        for a in (0x021289BC, 0x021289D8, 0x021288D8, 0x0119E224, 0x0115A59C): cpu.trap(a, lambda *_: 0)
        def send(kind, n, p, *_):
            assert (kind, n) == (9, 8); sent.append(struct.unpack("<II", cpu.r(p, 8))); return int(fail_second and len(sent) == 2)
        cpu.trap(0x021F7598, send)
        state = lambda: struct.unpack("<H", cpu.r(0x02D6A932, 2))[0]
        def event(kind, ident=0): cpu.w(0x01CBF020, struct.pack("<H", kind if kind < 256 else 0)); cpu.w32(0x01CB6B70, kind); cpu.w32(0x01CB6B74, ident); cpu.call(0x01F6CD28)
        event(key); trail = [(state(), len(sent), len(ui))]
        event(0x8029, 0x12345); assert (state(), len(sent)) == trail[0][:2], "a foreign reply was accepted"
        for _ in range(3):
            event(0x8029, sent[-1][1]); trail.append((state(), len(sent), len(ui)))
        return [c for c, _ in sent], trail, ui, len({i for _, i in sent})
    for key in (81, 82):
        stock = run(base, 0, key); assert run(new, 0, key) == stock and len(stock[0]) == 1; log("OFF: stock, one cleaning")
    assert run(new, 1, 82) == run(base, 0, 82); log("TWICE: power-on cleaning stays stock")
    s, two = run(base, 0, 81), run(new, 1, 81)
    assert s[0] == [0x107] and two[0] == [0x107, 0x107] and two[3] == 2 and two[2] == s[2] and [t[0] for t in s[1]] == [1, 0, 0, 0] and [t[0] for t in two[1]] == [1, 1, 0, 0]
    log("TWICE: one more stock request, then the stock ending once")
    f = run(new, 1, 81, True); assert f[2] == s[2] and [t[0] for t in f[1]] == [1, 0, 0, 0]; log("TWICE: refused second request ends as stock")


def lens(new, base, log):
    """Stock itself already skips the lens read for the same lens, and reads a known lens from its own store."""
    for make in (base, new):
        for case, want in (("same", (0, 0)), ("known", (0, 1)), ("new", (1, 0))):
            cpu = make(); n = {"lens": 0, "store": 0}; ident = bytes(range(1, 129)); cpu.w(0x01C670F0, ident if case == "same" else bytes(128))
            cpu.w(0x01867DC0, bytes(1288)); cpu.w(0x01867DC0, bytes([0, 0, 1]))
            cpu.trap(0x0122E414, lambda *_: 1); cpu.trap(0x0122E2E8, lambda p, *_: cpu.w(p, ident) or 0)
            cpu.trap(0x012246E0, lambda *_: int(case == "known"))
            cpu.trap(0x012247B4, lambda *_: n.__setitem__("lens", n["lens"] + 1) or 0); cpu.trap(0x012A0B8C, lambda *_: n.__setitem__("store", n["store"] + 1) or 0)
            for a in (0x012C85C4, 0x013694FC, 0x012CD264, 0x0122D738, 0x0122D760, 0x012B621C, 0x012B6094, 0x0122D7DC, 0x0123956C, 0x01224E08, 0x0129D2D8): cpu.trap(a, lambda *_: 0)
            cpu.w(0x30000 + 0x4F00000, bytes([0, 0, 0, 0, 1])); cpu.call(0x01225310, 0x4F30000)
            assert (n["lens"], n["store"]) == want, (case, n); log("lens " + case)


def main():
    p = argparse.ArgumentParser(description=__doc__); p.add_argument("ram", type=Path); p.add_argument("kit", type=Path)
    p.add_argument("--include", type=Path); p.add_argument("--lib", type=Path, required=True); p.add_argument("--only", default="")
    a = p.parse_args(); ram = a.ram.read_bytes(); assert sha256(ram).hexdigest() == RAM_SHA
    global REG_CPACR, REG_FPEXC, R, SP, LR, PC
    with tempfile.TemporaryDirectory() as t:
        so, ex = Path(t)/"uc.dylib", Path(t)/"ids"
        (Path(t)/"cpu.c").write_text('#include <unicorn/unicorn.h>\nint cortex_a7(uc_engine *u){return uc_ctl_set_cpu_model(u,UC_CPU_ARM_CORTEX_A7);}')
        subprocess.run(["clang", "-shared", "-I", a.include, Path(t)/"cpu.c", f"-Wl,-force_load,{a.lib}", "-lm", "-o", so], check=True)
        (Path(t)/"ids.c").write_text('#include <stdio.h>\n#include <unicorn/unicorn.h>\nint main(){printf("%d %d %d %d %d %d %d",UC_ARM_REG_C1_C0_2,UC_ARM_REG_FPEXC,UC_ARM_REG_R0,UC_ARM_REG_SP,UC_ARM_REG_LR,UC_ARM_REG_PC,UC_MEM_WRITE);}')
        subprocess.run(["clang", "-I", a.include, Path(t)/"ids.c", "-o", ex], check=True)
        REG_CPACR, REG_FPEXC, r0, SP, LR, PC, wr = map(int, subprocess.check_output([ex]).split()); assert wr == 17
        R = [r0 + i for i in range(13)]; lib = C.CDLL(str(so)); ram = ram[:0x5000000]
        for slot in "ab":
            count = {}
            def log(name): count[name] = count.get(name, 0) + 1
            new = lambda: Cpu(lib, ram, a.kit, slot); base = lambda: Cpu(lib, ram, None, slot)
            for name, f in (("passthrough", lambda: passthrough(new, base, log)), ("mtp", lambda: mtp(new, base, log)), ("ssd", lambda: ssd(new, log)),
                            ("audio", lambda: audio(new, base, log)), ("clean", lambda: clean(new, base, log)), ("lens", lambda: lens(new, base, log))):
                if a.only in name: f()
            print(slot, json.dumps(count))
    print("PASS")


if __name__ == "__main__": main()
