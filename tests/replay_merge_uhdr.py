"""MERGE and HDR JPEG both on: a photo, a RAW conversion that merges two saved photos, a photo. On both packaged slots.

  python3 tests/replay_merge_uhdr.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN
      --raf PHOTO.RAF --jpeg PHOTO.JPG --pair DARKER.RAF BRIGHTER.RAF

Stock code runs for: the start of a conversion (0x02304968, with its new memory table, tag and job), the step worker's
call of the merge, the still pool, the mapper, the release of the RAW, the place of the JPEG and its save.
Modelled: the card, locks, clock, page tables, the photo's settings in the RAF, stock's development and JPEG encoder.
At the end the test is broken on purpose in three ways, and each has to be noticed. The files are only read.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import ctypes as C
import hashlib
import mmap
import struct
import sys
import tempfile
from pathlib import Path

import rawpy

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests import replay_stack_series as rs  # noqa: E402
from tests.isp_guest import CODE_HOOK, LR, PC, SP, STACK, STOP, Guest, library  # noqa: E402
from tests.replay_uhdr_live import lens_table  # noqa: E402

COMMIT, GET, JPEG_MENU, DUAL_GAIN, HDR, MERGE = 0x0215DEBC, 0x021697E4, 0x7D7, 0x7E3, 3, 0x11
START, STARTED, PLAYBACK, TASK = 0x02304968, 0x02304CE8, 0x0432947C, 0x02D81278        # TASK: stock's own, its first word is the job
PHOTO, HOLD, SETTINGS, SOURCE, RESULT = 0x0A000000, 0x0A010000, 0x0A020000, 0x0A021000, 0x0A022000
DRIVER, FIRST, DONE = 0x0A030000, 0x0A030800, 0x0A030810
RAW_PA, ROWS, SKIP, FREE = 0x89000000, 8749, 71, 0x0229263C
SMALL, CODES, POOL, POOL_ROWS = 0x2B, 0x5F, 0x0399FBD0, 0x039A6D3C
HAS_MAP, CONVERSION = 32, 7                                 # UHDR_DONE, UHDR_FLAG_935


class Wrong(AssertionError):
    def __init__(self, part, detail):
        super().__init__(f"{part}: {detail}")
        self.part = part


def check(part, good, detail=""):
    if not good:
        raise Wrong(part, detail)


class Machine(Guest):
    def run(self, pc, until, regs=(), limit=40_000_000, stack=()):
        if stack:
            self.put(STACK, struct.pack(f"<{len(stack)}I", *stack))
        return super().run(pc, until, regs, limit)


class Both(rs.Camera):
    def __init__(self, g, raf, jpeg, lens, pair):
        self.files = []
        for path in pair:
            with open(path, "rb") as f:
                self.files.append(mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ))
        self.pauses, self.keep_place, self.windows, self.events, self.sent_files = 0, False, {}, 0, []
        super().__init__(g, [])
        self.jpeg, self.lens = jpeg, lens
        self.host = mmap.mmap(-1, 9 << 30)                  # memory by physical address, used where the flat map has none
        self.base = C.addressof(C.c_char.from_buffer(self.host))
        g.lib.uc_mem_map_ptr.argtypes = [C.c_void_p, C.c_uint64, C.c_size_t, C.c_uint32, C.c_void_p]
        g.lib.uc_mem_unmap.argtypes = [C.c_void_p, C.c_uint64, C.c_size_t]
        for at, end in ((0x10000000, rs.PLACE), (rs.PLACE + 0x10900000, rs.PLANE), (rs.PLANE + 0xC600000, STOP)):
            g.ok(g.lib.uc_mem_map_ptr(g.uc, at, end - at, 3, self.base + at))
        g.ok(g.lib.uc_mem_map(g.uc, 0xAB000000, 0x1000000, 3))      # where stock keeps a conversion's job
        g.put(rs.SILENT, struct.pack("<2I", 0xE3A00000, 0xE12FFF1E))
        g.put(rs.ANSWER, struct.pack("<5I", 0xE92D4010, 0xE1A04003, 0xE12FFF32, 0xE1A00004, 0xE8BD8010))
        for a in (0x023221C8, 0x02310E70, 0x02311644, 0x012E40F4, 0x00059224, 0x02295254, 0x0129D2D8,
                  0x02315EA8, 0x023113BC, 0x012C85C4):
            g.on(a, lambda *_: 0)                           # logs, cache lines, marks nobody reads here
        g.on(0x012B4594, lambda _, at, *__: g.put(at, b"A:\\DCIM\\TEST\0"))
        g.on(0x012B1C9C, lambda *_: 1)
        g.on(0x011A3A48, lambda *_: 0xFFFFFFFF)             # no such tag in the RAF: stock takes its default
        g.on(0x012B7148, self.two_zeros)
        g.on(0x012B931C, self.window)
        g.on(0x012B65AC, self.event_set)
        g.on(0x012B6534, self.event_get)
        g.on(0x02323BAC, self.settings)
        g.on(0x011A94FC, self.size)
        g.jump(FIRST, self.write)
        g.jump(FIRST + 4, self.write)
        g.jump(DONE, lambda *_: (self.writer, 0))
        for i in (0, 1):
            g.u32(DRIVER + 0xD0 + 4 * i, FIRST + 4 * i)

        def free(*_):
            if self.keep_place:
                g.reg(PC, g.reg(LR))
        hook, handle = CODE_HOOK(free), C.c_size_t()
        g.keep.append(hook)
        g.ok(g.lib.uc_hook_add(g.uc, C.byref(handle), 4, hook, None, FREE, FREE))
        with rawpy.imread(str(raf)) as r:
            self.raw = r.raw_image[1:1 + ROWS].tobytes()
            black = [round(v) for v in r.black_level_per_channel]
        assert len(self.raw) == ROWS * rs.PITCH
        # What eight real photos had in their jobs, with this photo's lens and black
        self.fields = [(0x8CC, "B", 0x23), (0x8CE, "B", 0x1E), (0x906, "B", 2), (0x959, "B", 1), (0xC87, "B", 1), (0xE8C, "I", 1),
                       (0xE90, "B", 1), (0x3FD4, "I", 0x2A6B0000), (0x53F4, "I", 1), (0x5424, "B", 1), (0x5E6A, "B", 5),
                       (0xD45, "B", 1), (0x4172, "B", 1), (0x8E1, "B", 2), (0x89C, "I", 0x50000001)]
        self.fields += [(0xED0 + 4 * i, "I", v << 9) for i, v in enumerate(black)]
        self.log = g.sym["g_pro_uhdr_log"]

    # ---- stock's neighbours
    def two_zeros(self, a, b, *_):
        for x in (a, b):
            if x:
                self.g.u32(x, 0)
        return 0

    def window(self, va, _, low, high):
        g, size, pa = self.g, self.g.w32(self.g.reg(SP)), low | high << 32
        assert not (size | pa | va) & 0xFFFFFF and va >= 0x86000000 and pa + size <= len(self.host)
        for at in [w for w in self.windows if w < va + size and va < w + self.windows[w]]:
            g.ok(g.lib.uc_mem_unmap(g.uc, at, self.windows.pop(at)))
        g.ok(g.lib.uc_mem_map_ptr(g.uc, va, size, 7, self.base + pa))
        self.windows[va] = size
        return 0

    def event_set(self, _, bits, *__):
        self.events |= bits
        return 0

    def event_get(self, _, at, *__):
        self.g.u32(at, self.events)
        self.events = 0
        return 0

    def settings(self, job, _, out, *__):
        """Stock copies the photo's settings from the RAF. Here they are those of an ordinary photo, so that only what
        stock itself writes into the job tells a conversion from a photo."""
        self.describe(job)
        self.g.u32(out, 0)
        return 0

    def size(self, *_):
        self.g.put(0x02A35030, struct.pack("<6H", rs.H, rs.W, 0, 0, 0, rs.ACTIVE))
        return 0

    def write(self, *_):
        g = self.g
        sp, pa = g.reg(SP), g.reg(68) | g.reg(69) << 32
        self.sent_files.append(self.host[pa:pa + g.w32(sp)])
        self.writer = g.reg(LR)
        g.reg(67, 2); g.reg(68, 0); g.reg(LR, DONE)
        return g.w32(sp + 16), g.w32(sp + 20)

    # ---- the card and the step of the merge
    def open(self, back, path, mode, _):
        name = self.g.get(path, 40).split(b"\0")[0].decode()
        assert mode == 0 and self.opened is None and name.startswith("A:\\DCIM\\100_FUJI\\DSCF") and name.endswith(".RAF")
        self.opened = int(name[21:25]) - 998
        self.handle = 0x5A00 + self.opened
        return self.answer(back, 0, self.handle)

    def read(self, back, handle, count, to):
        assert handle == self.handle and count <= 65536 and rs.ROOMS[0] <= to and to + count <= rs.ROOMS[1]
        data = self.files[self.opened][self.at:self.at + count]
        assert len(data) == count
        self.g.put(to, data)
        self.at += count
        return self.answer(back, count)

    def stock(self, task, second, *_):
        assert (task, second) == (TASK, 0) and self.opened is None
        self.steps += 1
        return 0

    def pause(self, *a):
        self.pauses += 1
        return super().pause(*a)

    # ---- the camera
    def menu(self, group, value):
        self.g.call(COMMIT, group, value)
        assert self.g.call(GET, group) == value

    def describe(self, job):
        for at, kind, value in self.fields:
            self.g.put(job + at, struct.pack("<" + kind, value))
        self.g.put(job + 0x3814, self.lens)

    def mapper(self, mode, driver=DRIVER):
        """2: photos, windows from 0x86000000. 3: a conversion, where stock sees all of that memory one to one."""
        g = self.g
        while self.windows:
            g.ok(g.lib.uc_mem_unmap(g.uc, *self.windows.popitem()))
        if mode == 3:
            self.windows[0x86000000] = 0x25000000
            g.ok(g.lib.uc_mem_map_ptr(g.uc, 0x86000000, 0x25000000, 7, self.base + 0x86000000))
        self.g.put(0x034E1768, bytes(86 * 32))
        self.g.put(0x02A32F64, bytes(85 * 4))
        self.g.u8(0x034E1768, mode)
        self.g.put(0x019D7270, struct.pack("<2I", driver, driver))

    def shooting(self):
        """Stock empties its table and sets the pools for photos."""
        g = self.g
        g.call(0x02293CF8)
        g.call(0x022912A4, 0)
        g.u32(0x01878010, 1)
        g.u32(0x01CBF4D8, 0x2000)
        self.mapper(2)

    def blocks(self):
        return [self.g.w32(POOL + 56 * i) for i in range(self.g.w32(POOL_ROWS))]

    def codes(self):
        return [b for b in self.blocks() if b >> 16 == CODES << 8 | SMALL]

    def shot(self):
        """Photos counted, and tag, made, saved of the last one."""
        n = self.g.w32(self.log + 4)
        return n, *struct.unpack("<3I", self.g.get(self.log + 16 + 32 * ((n - 1) & 7), 12))

    def mapped(self, owner, pa, size):
        at = HOLD + 0x100
        assert self.g.run(0x02312F18, STOP, (owner, 0, pa & 0xFFFFFFFF, pa >> 32), stack=(size, 1, at, at + 4)) == 0
        return self.g.w32(at), self.g.w32(at + 4)

    def photo_raw(self):
        g, job = self.g, PHOTO
        self.pauses = 0
        g.put(job, bytes(0x8000))
        self.describe(job)
        g.put(job + 0x2C, struct.pack("<3I", 1, 0, 4))
        first = RAW_PA + SKIP * rs.PITCH
        self.host[first:first + len(self.raw)] = self.raw
        va, handle = self.mapped(12, RAW_PA, 0xD000000)
        g.put(job + 0x38, struct.pack("<11I", 1, va, first, 0, RAW_PA, 0, ROWS * rs.PITCH, rs.PITCH, rs.ACTIVE * 2, ROWS, 0x50000001))
        g.u32(HOLD, job)
        g.run(0x0230471C, 0x02304720, (handle, job + 0x3C, 0, 0, HOLD, handle, 0, 0, 0, 0, 0, STACK + 0xE8), 0)
        assert g.reg(66) == 0
        check("no waiting", not self.pauses, self.pauses)

    def encode(self, job, task):
        """Stock's encoder leaves the JPEG in the place that stock's own code picks for this job."""
        g = self.g
        g.call(0x022F3E00, task, SMALL, 0x21)
        place = g.call(0x02291B7C, job + 0x2C, SMALL, 0x21)
        check("a place for the JPEG", place, self.blocks())
        pa = struct.unpack("<Q", g.get(place + 8, 8))[0]
        assert not rs.PLACE <= pa < rs.PLANE + 0xC600000, hex(pa)
        self.host[pa:pa + len(self.jpeg)] = self.jpeg
        va, _ = self.mapped(15, pa, 0x5000000)
        g.put(job + 0x270 + 0x41A8, struct.pack("<5I", va, 0, pa & 0xFFFFFFFF, pa >> 32, len(self.jpeg)))
        g.u8(job + 0x4194, 1)
        g.put(job + 0x5141, b"B:\\DCIM\\103_FUJI\\DSCF0001".ljust(48, b"\0"))         # a conversion gets its name with the wish to save

    def save(self, job, task):
        g = self.g
        self.sent_files, self.events, self.pauses = [], 0, 0
        g.u8(task + 0x1C, 0)
        g.u32(task + 0x20, HOLD + 0x200)
        g.run(0x022FA678, 0x022FA6F8, (0, 0, 0, 1, task, 1, 0, 0, 0, 0, 0, STACK + 0x80), 0)
        check("stock says saved", g.reg(66) == 1, g.reg(66))
        check("no waiting", not self.pauses, self.pauses)
        check("one save", len(self.sent_files) == 1, len(self.sent_files))
        return self.sent_files[0]

    def photo(self):
        self.photo_raw()
        self.encode(PHOTO, HOLD)
        file = self.save(PHOTO, HOLD)
        self.g.call(0x022926E0, PHOTO + 0x2C)               # stock gives everything of this photo back
        return file

    def start(self):
        """Stock's start of a RAW conversion, up to the message for its worker."""
        g = self.g
        g.u32(0x01878010, 7)
        g.u8(0x03B9FDE7, 1)
        g.u32(0x01CBF4D8, 0)
        self.mapper(3, 0x00E20400)
        g.put(SETTINGS, bytes([0] * 14 + [5] + [0] * 21))
        g.put(RESULT, bytes(64))
        g.put(SOURCE, struct.pack("<6I", SOURCE + 0x100, 0, 0, 0, rs.PLANE, rs.H * rs.PITCH))
        g.run(START, STARTED, (SETTINGS, SOURCE, RESULT, PLAYBACK), 0)
        self.job = g.w32(TASK)
        assert g.r8(self.job + 0x935) == 1 and g.w32(0x02D83CBC) == PLAYBACK

    def develop(self):
        """The step of the merge. Returns what stock's worker sees."""
        self.g.run(rs.STEP, rs.STEP_END, (0, 0, 0, 0, 0, TASK), 0)
        return self.g.reg(73)

    def release(self):
        """0x0230432C maps the RAW, develops it and lets go of it."""
        g = self.g
        va, handle = self.mapped(12, rs.PLANE, 0xD000000)
        g.u32(self.job + 0x3C, va)
        g.u32(STACK + 0x200 - 0x88, handle)
        g.run(0x023046E0, 0x0230472C, (0, 0, 0, 0, TASK, 0, 0, 0, 0, 0, 0, STACK + 0x200), 0)
        check("stock has no window to let go of", handle == 0, handle)      # so it never comes to 0x0230471C

    def ask(self):
        """HDR JPEG at 0x0230471C all the same. Its own check has to turn a conversion away."""
        self.g.run(0x0230471C, 0x02304720, (0, self.job + 0x3C, 0, 0, TASK, 0, 0, 0, 0, 0, 0, STACK + 0x200), 0)
        return self.shot()[2]

    def merge(self):
        """From the menu to the file. Returns the merged RAW and the saved JPEG."""
        g = self.g
        self.reset()
        self.start()
        self.pauses = 0
        self.menu(DUAL_GAIN, MERGE)
        at = struct.unpack(">I", self.files[0][0x64:0x68])[0] + 2048
        g.put(rs.PLANE, self.files[0][at:at + rs.H * rs.PITCH])
        g.put(rs.NAME, b"A:\\DCIM\\100_FUJI\\DSCF0998.RAF\0")

        def free():
            return g.call(0x0229347C, 0x23, 4, 0)
        before, held = free(), self.blocks()
        answer, t = self.develop(), self.trace()
        check("merged", (answer, t["result"], t["touched"], self.steps, g.call(g.sym["pro_ser_notice"])) == (0, rs.OK, 1, 1, 0), t)
        check("memory of the merge", free() == before and self.blocks() == held, (before, free(), self.blocks()))
        plane = self.plane()
        self.release()
        check("no codes for a merge", not self.codes(), self.blocks())
        # Stock develops the same RAW once more, for the file
        assert self.develop() == 0 and self.trace()["result"] == rs.AGAIN
        self.release()
        check("merged RAW unchanged", self.plane() == plane)
        self.encode(self.job, TASK)
        g.put(0x019D7270, struct.pack("<2I", DRIVER, DRIVER))
        return plane, self.save(self.job, TASK)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    for name in ("--stock-ram", "--cfgdata", "--lib", "--raf", "--jpeg"):
        p.add_argument(name, type=Path, required=True)
    p.add_argument("--pair", type=Path, nargs=2, required=True, help="the darker photo first")
    p.add_argument("--slots", default="ab")
    a = p.parse_args()
    ram, cfg, jpeg = (x.read_bytes() for x in (a.stock_ram, a.cfgdata, a.jpeg))
    assert hashlib.sha256(ram).hexdigest() == "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    lens = struct.pack("<31i", *lens_table(a.raf))
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        for slot in a.slots:
            g = Machine(lib, ram, cfg, a.card, slot)
            c = Both(g, a.raf, jpeg, lens, a.pair)
            g.call(g.sym["gfx_pro_native_menus_get_val"], 0)

            def say(text):
                print(f"slot {slot}: {text}", flush=True)

            def photo(what):
                c.shooting()
                file = c.photo()
                _, tag, made, saved = c.shot()
                check("photo has its map", saved == HAS_MAP and len(file) > len(jpeg), (what, made, saved, len(file)))
                check("memory of the photo", not c.blocks(), c.blocks())
                say(f"{what}: HDR JPEG, {len(file) - len(jpeg)} bytes more, tag {tag:#x}, nothing left in memory")
                return file

            def merge(what):
                plane, file = c.merge()
                check("merge is saved as it is", file == jpeg, len(file))
                say(f"{what}: merged, saved as an ordinary JPEG of {len(file)} bytes, {c.calls} card requests")
                return plane
            c.menu(JPEG_MENU, 0)
            c.shooting()
            check("menu off", c.photo() == jpeg)
            alone = merge("MERGE, HDR JPEG off")
            c.menu(JPEG_MENU, HDR)
            before = photo("photo before")
            noted = c.shot()
            check("same merge with HDR JPEG on", merge("MERGE, HDR JPEG on") == alone)
            check("HDR JPEG is not asked", c.shot() == noted, c.shot())
            check("HDR JPEG leaves a conversion alone", c.ask() == CONVERSION and not c.codes(), c.shot())
            check("same photo after the merge", photo("photo after") == before)
            assert g.call(GET, JPEG_MENU) == HDR and g.call(GET, DUAL_GAIN) == 0
            # RAW only: the codes of that photo wait for a JPEG that never comes. A conversion has the same tag
            c.shooting()
            c.photo_raw()
            check("codes are waiting", len(c.codes()) == 1)
            c.start()
            check("no codes left behind", not c.codes(), c.blocks())
            c.release()
            c.encode(c.job, TASK)
            c.mapper(3)
            check("conversion after a RAW-only photo", c.save(c.job, TASK) == jpeg)
            say(f"conversion after a RAW-only photo: saved as an ordinary JPEG, codes gone, HDR JPEG notes {c.shot()[3]}")
            photo("photo after that")

            def broken(part, f):
                try:
                    f()
                except Wrong as e:
                    assert e.part == part, e
                    say(f"broken on purpose and noticed: {str(e)[:150]}")
                    return
                raise SystemExit(f"slot {slot}: not noticed: {part}")

            def unmarked():
                c.reset()
                c.start()
                g.u8(c.job + 0x935, 0)
                check("HDR JPEG leaves a conversion alone", c.ask() == CONVERSION, c.shot())

            def kept():
                c.keep_place = True
                try:
                    c.merge()
                finally:
                    c.keep_place = False

            def switched_off():
                c.menu(JPEG_MENU, 0)
                photo("photo with the menu off")
            broken("HDR JPEG leaves a conversion alone", unmarked)
            broken("memory of the merge", kept)
            broken("photo has its map", switched_off)
            say("passed")


if __name__ == "__main__":
    main()
