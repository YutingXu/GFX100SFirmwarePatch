"""Small Unicorn 2 wrapper: stock 2.13 RAM plus one packaged slot, driven from Python.
SPDX-License-Identifier: GPL-2.0-only
"""
import ctypes as C
import json
import os
import struct
import subprocess
from pathlib import Path

from packer.build_payload import read_elf_syms
from tests.callback_errors import raise_first

STOP, STACK, TABLE = 0x7FF00000, 0x7FFF8000, 0x7FF10000
LR, PC, SP, CPSR = 10, 11, 12, 3
TASK = int(os.environ.get("GFX_TASK_CPSR", "0x53"), 0)   # a stock task: see tests/task_state.h
CODE_HOOK = C.CFUNCTYPE(None, C.c_void_p, C.c_uint64, C.c_uint32, C.c_void_p)
MEM_HOOK = C.CFUNCTYPE(None, C.c_void_p, C.c_int, C.c_uint64, C.c_int, C.c_int64, C.c_void_p)


def library(path, work):
    """Accept a shared library or the static archive the emulator build leaves behind."""
    path = Path(path)
    if path.suffix == ".a":
        out = Path(work) / "libuc.dylib"
        subprocess.run(["clang", "-dynamiclib", "-o", out, f"-Wl,-force_load,{path}"], check=True)
        path = out
    lib = C.CDLL(str(path))
    P, U, S = C.c_void_p, C.c_uint64, C.c_size_t
    lib.uc_strerror.restype = C.c_char_p
    lib.uc_mem_map.argtypes = [P, U, S, C.c_uint32]
    lib.uc_mem_write.argtypes = [P, U, C.c_char_p, S]
    lib.uc_mem_read.argtypes = [P, U, P, S]
    lib.uc_emu_start.argtypes = [P, U, U, U, S]
    lib.uc_emu_stop.argtypes = [P]
    lib.uc_reg_write.argtypes = lib.uc_reg_read.argtypes = [P, C.c_int, P]
    lib.uc_hook_add.argtypes = [P, P, C.c_int, P, P, U, U]
    return lib


def zero_sections(elf):
    data = Path(elf).read_bytes()
    table, size, count = struct.unpack_from("<I", data, 32)[0], *struct.unpack_from("<2H", data, 46)
    for i in range(count):
        kind, _, at, _, length = struct.unpack_from("<5I", data, table + i * size + 4)
        if kind == 8 and 0xDA0000 <= at < 0xE20000 and length:
            yield at, length


class Guest:
    def __init__(self, lib, ram, cfgdata, card=None, slot="a", hooks=True):
        self.lib, self.uc, self.keep = lib, C.c_void_p(), []
        self.ok(lib.uc_open(1, 0, C.byref(self.uc)))
        self.ok(lib.uc_mem_map(self.uc, 0, 0x10000000, 7))
        self.ok(lib.uc_mem_map(self.uc, STOP, 0x100000, 7))
        self.ok(lib.uc_mem_map(self.uc, 0xFFF00000, 0x100000, 3))     # peripheral registers, as plain memory
        # Flat one-to-one map as normal memory. With the MMU off every unaligned load faults;
        # the camera runs with it on.
        self.put(TABLE, struct.pack("<4096I", *((i << 20) | 0x1C0E for i in range(4096))))
        self.put(STOP + 0x100, struct.pack("<9I", 0xEE020F10, 0xE3E01000, 0xEE031F10, 0xF57FF06F,
                                           0xEE111F10, 0xE3811001, 0xEE011F10, 0xF57FF06F, 0xE12FFF1E))
        self.call(STOP + 0x100, TABLE)
        for r, v in ((117, 0xF << 20), (4, 1 << 30)): self.reg(r, v)   # vector unit: stock's kernel turns it on when a task first uses it
        self.put(0, ram)
        self.put(0x4E08000, cfgdata)
        self.u32(0x018C3CF0, 0x4E08000)
        self.sym = {}
        if card:
            build = card / "_build"
            manifest = json.loads((card / "manifest.json").read_text())
            self.sym = read_elf_syms(build / f"gfx100s_pro_slot_{slot}.elf")
            for s, base in (("a", 0xE80000), ("b", 0xF80000)):
                self.put(base, (build / f"gfx100s_pro_slot_{s}.bin").read_bytes())
            # Power-on noise in the extra room. The loader copies the image and clears what
            # follows up to the end of its zero section. The rest stays noise.
            noise = os.environ.get("GFX_ROOM_NOISE")
            if noise:
                self.put(0xDA0000, Path(noise).read_bytes()[:0x80000])
                for s in "ab":
                    for at, size in zero_sections(build / f"gfx100s_pro_slot_{s}.elf"):
                        self.put(at, bytes(size))
            for region in manifest["regions"]:
                part = build / region["file"]
                if part.exists():
                    self.put(int(region["address"], 16), part.read_bytes())
            self.u32(0x898FF8, 0x899000 if slot == "a" else 0x899400)
            if hooks:
                for w in manifest["words"]:
                    a, old = int(w["address"], 16), int(w["old"], 16)
                    if a + 4 <= len(ram) and self.w32(a) == old:
                        self.u32(a, int(w["new"], 16))

    def ok(self, err):
        if err:
            raise RuntimeError(f"{self.lib.uc_strerror(err).decode()} pc={self.reg(PC):#x} lr={self.reg(LR):#x}")

    def put(self, a, b): self.ok(self.lib.uc_mem_write(self.uc, a, bytes(b), len(b)))
    def u8(self, a, v): self.put(a, bytes([v]))
    def u32(self, a, v): self.put(a, struct.pack("<I", v & 0xFFFFFFFF))

    def get(self, a, n):
        b = C.create_string_buffer(n)
        self.ok(self.lib.uc_mem_read(self.uc, a, b, n))
        return b.raw

    def r8(self, a): return self.get(a, 1)[0]
    def w32(self, a): return struct.unpack("<I", self.get(a, 4))[0]

    def reg(self, i, v=None):
        x = C.c_uint32(0 if v is None else v & 0xFFFFFFFF)
        (self.lib.uc_reg_read if v is None else self.lib.uc_reg_write)(self.uc, i, C.byref(x))
        return x.value

    def on(self, address, fn):
        """Replace the function at `address` with a Python one. It returns r0."""
        def hook(_uc, _pc, _size, _data):
            self.reg(66, fn(*(self.reg(66 + i) for i in range(4))) or 0)
            self.reg(PC, self.reg(LR))
        cb, h = CODE_HOOK(hook), C.c_size_t()
        self.keep.append(cb)
        self.ok(self.lib.uc_hook_add(self.uc, C.byref(h), 4, cb, None, address, address))

    def jump(self, address, fn):
        """Divert `address` to the (pc, r0) that `fn` returns. The return address stays."""
        def hook(_uc, _pc, _size, _data):
            pc, r0 = fn(*(self.reg(66 + i) for i in range(4)))
            self.reg(66, r0)
            self.reg(PC, pc)
        cb, h = CODE_HOOK(hook), C.c_size_t()
        self.keep.append(cb)
        self.ok(self.lib.uc_hook_add(self.uc, C.byref(h), 4, cb, None, address, address))

    def watch_writes(self, address, size):
        """A list that gets (pc, address, size, value) for every write the guest does in this range."""
        found = []

        def hook(_uc, _kind, at, length, value, _data):
            found.append((self.reg(PC), at, length, value & (1 << 8 * length) - 1))
        cb, h = MEM_HOOK(hook), C.c_size_t()
        self.keep.append(cb)
        self.ok(self.lib.uc_hook_add(self.uc, C.byref(h), 2048, cb, None, address, address + size - 1))
        return found

    def run(self, pc, until, regs=(), limit=40_000_000):
        self.reg(CPSR, TASK)
        self.reg(SP, STACK)
        self.reg(LR, STOP)
        for i, v in enumerate(regs):
            self.reg(66 + i, v)
        err = self.lib.uc_emu_start(self.uc, pc, until, 0, limit)
        raise_first()
        self.ok(err)
        if self.reg(PC) != until:
            raise RuntimeError(f"stopped at {self.reg(PC):#x}")
        return self.reg(66)

    def call(self, pc, *args): return self.run(pc, STOP, args)
