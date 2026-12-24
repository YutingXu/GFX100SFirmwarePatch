"""Stand-in for the stock 2.13 card calls, backed by a dict of {path: bytes}.

The calls only start here, as in stock. The answer comes later, in the load-test task, which runs
from its own receive call in the stock loop, with its real stack size, a stock task's processor
state and the FPU off. It calls and tells nobody. The UI task then asks for a menu value, as after every key,
and that is where the file is taken into use.
Stock has two places for open files on each card, and its photo saver needs both.
Stock copies the last piece of a file, under 512 bytes, with the CPU (0x00E39C60), so it is only in
the cache. The emulator has none. Here such a line goes back to its old content when our code drops
it (DCIMVAC) without writing it back first.
SPDX-License-Identifier: GPL-2.0-only
"""
import ctypes as C
import fnmatch
import struct

from tests.isp_guest import CODE_HOOK, STACK

TASK, WAKE, ASK, LUT_LIST = 146, 0x18F7, 0x021697E4, 0x7D9
MODE, NEXT_MODE, SCREEN, TICK, CLIPS = 0x01CBFC98, 0x01CBFC9B, 0x01CC6424, 0x0005C104, 0x02F3BDEC
STACK_TOP, STACK_SIZE, STUB, UI_STACK = 0x7FFD8000, 3072, 0x7FFE0000, 6144
DROP, CLEAN, CLEAN_DROP = 0xEE070F36, 0xEE070F3A, 0xEE070F3E      # mcr p15, 0, rt, c7, c6/c10/c14, 1
LOOP, END = 0x012E431C, 0x7FF00000
LR, PC, SP, CPSR, FPEXC = 10, 11, 12, 3, 4


class Card(dict):
    def __init__(self, g):
        super().__init__()
        self.g, self.wakes, self.pending = g, 0, None
        self.calls, self.task, self.open, self.drives = [], False, None, "AB"
        self.failed, self.ui_stack = None, 0
        self.free, self.full = True, False      # no photo is taken or saved; all 16 handles are in use
        self.number, self.taken = 0, 0          # the last handle; places held by stock
        self.at_event = lambda: None            # a file is ready, before the UI task looks
        self.fail = None                        # a call that stock answers with an error
        self.other = []                         # stock message numbers for the task
        self.before = lambda name: None         # a test may change the camera here
        self.delay = lambda name: 1             # in 10 ms, None for never
        self._on(0x012B2664, lambda d, *_: 4 if chr(d) in self.drives else 0)
        self._on(0x012B30B4, self._open)
        self._on(0x012B3190, self._read)
        self._on(0x012B3320, self._close)
        self._on(0x012B33D8, self._seek)
        self._on(0x0210098C, lambda *_: int(self.free))
        self.names = []                         # what the search has still to return
        self._on(0x012B36E0, self._find_first)
        self._on(0x012B373C, lambda d, cb, entry, _: self._find(cb, entry))
        self._on(0x012B6C9C, self._send)
        self._on(0x0115A664, self._ui_send)
        self._on(0x012B6EE8, self._receive)
        # push {r0-r2, lr}; answer(status, count); pop; back into the receive call
        g.put(STUB, struct.pack("<7I", 0xE92D4007, 0xE59F0010, 0xE59F1010, 0xE59FC010, 0xE12FFF3C, 0xE8BD4007, 0xE59FF008))
        g.u32(STUB + 40, 0x012B6EE8)
        g.put(STUB + 48, struct.pack("<2I", 0xEE0D0F30, 0xE12FFF1E))    # number of the running task
        self.number_of_task(1)
        self.dirty, self.lost, self.saved = {}, 0, 0
        slot = 0xE80000 if g.w32(0x898FF8) == 0x899000 else 0xF80000
        for i, op in enumerate(struct.unpack("<131072I", g.get(slot, 0x80000))):
            if op & 0xFFFF0FFF in (DROP, CLEAN, CLEAN_DROP) and op >> 12 & 15 < 13:
                self._on(slot + 4 * i, lambda *_, op=op: self._cache(op))
        self.map()

    def _cache(self, op):
        line = self.g.reg(66 + (op >> 12 & 15)) & ~63
        old = self.dirty.pop(line, None)
        if old is not None and op & 0xFFFF0FFF == DROP:
            self.g.put(line, old)
            self.lost += 1
        elif old is not None:
            self.saved += 1

    def _on(self, address, fn):
        """fn returns r0, or (pc, r0), or None to let stock's own code run. An error in it is raised after the run:
        ctypes would only print it."""
        g = self.g

        def hook(_uc, _pc, _size, _data):
            try:
                out = fn(*(g.reg(66 + i) for i in range(4)))
            except Exception as e:                          # noqa: BLE001
                self.failed = self.failed or e
                g.lib.uc_emu_stop(g.uc)
                return
            if out is not None:
                pc, r0 = out if isinstance(out, tuple) else (g.reg(LR), out)
                g.reg(66, r0)
                g.reg(PC, pc)
        cb, h = CODE_HOOK(hook), C.c_size_t()
        g.keep.append(cb)
        g.ok(g.lib.uc_hook_add(g.uc, C.byref(h), 4, cb, None, address, address))

    def check(self):
        if self.failed:
            raise self.failed

    def map(self):
        for i, d in enumerate("AB"):
            self.g.u32(0x019D6F9C + 4 * i, i)
            self.g.u32(0x019D7270 + 4 * i, 0x1000 if d in self.drives else 0)

    def _start(self, name, cb, status=0, count=0, buf=None, data=b""):
        assert self.task and self.pending is None, name      # never from the menu, one at a time
        assert self.g.w32(self.g.sym["g_pro_card_taken"]) == 1, name + " without the mark for our one open file"
        self.calls.append(name)
        there = self.drives
        self.before(name)
        if self.drives != there:
            status, count, data = 5, 0, b""         # pulled during this call
            self.open = None
        if name == self.fail:
            status, count, data = 5, 0, b""
        wait = self.delay(name)
        self.pending = [None if wait is None else self.now() + wait, cb, status, count, buf, data]

    def _open(self, cb, path, how, _):
        path = self.g.get(path, 64).split(b"\0")[0].decode()
        assert self.task and how == 0 and self.open is None and path[0] in self.drives
        if self.full:                                       # stock returns 0 and still answers
            self._start("open", cb, 5)
            return 0
        self.number += 1
        if path not in self or self.taken > 1:              # a handle, then an error: both places taken, or no file
            self._start("open", cb, 8 if self.taken > 1 else 6)
            return self.number
        self.open, self.at = path, 0
        self._start("open", cb, 0, self.number)
        return self.number

    def _mine(self, fh):
        assert fh == self.number and self.open and self.open[0] in self.drives

    def _seek(self, cb, fh, low, high):
        self._mine(fh)
        assert not high and low <= len(self[self.open]) and not self.g.w32(self.g.reg(SP))
        self.at = low
        self._start("seek", cb)
        return 0

    def _read(self, cb, fh, n, buf):
        self._mine(fh)
        assert 0 < n <= 8192 and buf % 64 == 0
        data = self[self.open][self.at:self.at + n]
        self.at += len(data)
        self._start("read", cb, 0 if data else 8, len(data), buf, data)
        return 0

    def _close(self, cb, fh, *_):
        self._mine(fh)
        self.open = None
        self._start("close", cb)
        return 0

    def _find_first(self, drive, cb, entry, folder):
        folder, mask = (self.g.get(p, 64).split(b"\0")[0].decode() for p in (folder, self.g.w32(self.g.reg(SP))))
        assert folder[0] == chr(drive) and folder[1:3] == ":\\", folder
        inside = [n[len(folder) + 1:] for n in self if n.startswith(folder + "\\")]
        self.names = [(folder, n) for n in inside if fnmatch.fnmatchcase(n.upper(), mask)]
        return self._find(cb, entry)

    def _find(self, cb, entry):
        if not self.names:
            self._start("find", cb, 8)
            return 0
        folder, name = self.names.pop(0)
        there = self.drives
        self._start("find", cb)
        if self.drives == there and self.fail != "find":     # stock writes the entry before it answers
            self.g.put(entry, name.encode().ljust(48, b"\0") + struct.pack("<2I", 0, len(self[f"{folder}\\{name}"])))
        return 0

    def _send(self, queue, msg, *_):
        if queue != TASK:
            return None                                     # stock's own, to another task
        assert struct.unpack("<H", self.g.get(msg, 2))[0] == WAKE
        self.wakes = min(self.wakes + 1, 48)
        return 0

    def _ui_send(self, *_):
        assert not self.task, "the loader sent an event to the UI task"

    def number_of_task(self, n): self.g.call(STUB + 48, n)

    def due(self): return "s_due" in self.g.sym and self.g.r8(self.g.sym["s_due"])

    def now(self): return self.g.w32(TICK)

    def _receive(self, queue, msg, wait, _):
        g = self.g
        if queue != TASK:
            return None
        assert self.task
        forever = wait == 0xFFFFFFFF
        assert self.open is None or self.pending            # never open while nothing is asked
        end = self.now() + wait // 10
        if not self.wakes and self.pending and self.pending[0] is not None and (forever or self.pending[0] <= end):
            when, cb, status, count, buf, data = self.pending
            self.pending = None
            g.u32(TICK, max(when, self.now()))
            if data:
                for at in range(buf + (len(data) & ~511), buf + len(data), 64):
                    self.dirty.setdefault(at, g.get(at, 64))
                g.put(buf, data)
            g.put(STUB + 28, struct.pack("<3I", status & 0xFFFFFFFF, count, cb))
            return STUB, queue
        if self.wakes:
            self.wakes -= 1
            g.put(msg, struct.pack("<HBBI", WAKE, 0, TASK, 0))
            return g.reg(LR), 0
        if forever and self.other:                          # a message that is not ours goes back to the stock loop
            g.put(msg, struct.pack("<HBBI", self.other.pop(), 0, TASK, 0))
            return g.reg(LR), 0
        if forever:
            return END, 0                                   # nothing to do: the task sleeps
        g.u32(TICK, end)
        return g.reg(LR), 0xFFFFFFCE

    def load(self):
        """The load-test task, until it sleeps. Returns the bytes of stack it used."""
        g = self.g
        g.put(STACK_TOP - STACK_SIZE - 1024, b"\xC5" * (STACK_SIZE + 1024))
        self.task = True
        for r, v in ((70, 0x019FAE34), (SP, STACK_TOP - 32), (LR, END), (CPSR, 0x53), (FPEXC, 0)):
            g.reg(r, v)
        g.ok(g.lib.uc_emu_start(g.uc, LOOP, END, 0, 4_000_000_000))
        self.check()
        self.task = False
        assert not g.reg(FPEXC), "the loader used the vector unit"
        g.reg(FPEXC, 1 << 30)                               # the other tasks
        assert not self.lost, self.lost
        assert g.reg(PC) == END, hex(g.reg(PC))
        stack = g.get(STACK_TOP - STACK_SIZE - 1024, STACK_SIZE + 1024)
        used = len(stack) - next(i for i, b in enumerate(stack) if b != 0xC5)
        assert used < STACK_SIZE, used
        for _ in range(20):                                 # it waits for photos to be saved, for a list to be left
            if not self.due(): break
            self.at_event()
            self.ui()
        return used

    def ui(self):
        g = self.g
        g.put(STACK - UI_STACK, b"\xA5" * UI_STACK)
        self.number_of_task(1)
        g.run(ASK, END, (LUT_LIST,), 20_000_000)
        self.check()
        left = g.get(STACK - UI_STACK, UI_STACK)
        self.ui_stack = max(self.ui_stack, UI_STACK - (len(left) - len(left.lstrip(b"\xA5"))))

    def finish(self):
        """Read what the menu asked for and let the UI task use it, in the menu of the shooting mode."""
        g = self.g
        keep = [(a, g.get(a, n)) for a, n in ((MODE, 4), (SCREEN, 2), (CLIPS, 4))]
        g.u8(MODE, 5); g.u8(NEXT_MODE, 0); g.put(SCREEN, bytes(2)); g.u32(CLIPS, 0)
        used = self.load()
        for a, b in keep:
            g.put(a, b)
        return used


def mount(g):
    return Card(g)
