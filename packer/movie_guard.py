"""Stops the build when the 500, 600 and 720 Mb/s rows come without their buffer limits.

SPDX-License-Identifier: GPL-2.0-only

Stock collects one second of a clip in one buffer. It ends the recording when a frame no longer fits, but does not
count the space in front of the frames, so up to 0.6 MB could pass the end. This check trusts no build
option. It reads the finished slots: where the installed hooks lead, which numbers the limit uses, and how large the
buffers are in the pool table after this build has changed it. No two buffers of a pool may overlap.
"""

from __future__ import annotations

import struct
from typing import Dict, Iterable, List

from packer.movie_buffers import MODE_STEP, POOLS, TYPE_CHUNK, UHD_BASE, UHD_SIZE, FHD_BASE, FHD_SIZE, check_layout

RATE_SITES = {0x0233D678: "encoder target", 0x0233B60C: "4K frame cap", 0x0233B63C: "Full HD frame cap"}
COPY_SITE = 0x0233DFF4                                               # before a coded frame is copied
RATE_LIMIT, COPY_LIMIT, NUMBERS = "pro_movie_rate_fits", "pro_movie_chunk_bound", "g_pro_movie_limits"
BITRATE_MENU = "menu_tbl_mov_bitrate"                              # table patches that add the three rows

STUBS, STUBS_FULL, ENTRIES = 0x00898000, 0x00898920, {"A": 0x00899000, "B": 0x00899400}

FHD_MODES, UHD_MODES = (0,), (3, 4, 5, 6, 7, 8)
HEAD_BYTES = 0x93000 + 0x240                                         # sound or MOV header, then the frame index
CHUNK_SECONDS = 1.001
OVERSHOOT = 1.10        # highest second measured on this camera: 1.08 x its target
RATES = (500000000, 600000000, 720000000)
FHD_MEMORY = ((FHD_BASE, FHD_BASE + 8 * FHD_SIZE), (UHD_BASE, UHD_BASE + 4 * UHD_SIZE))   # stock Full HD, and first four of 4K


def _word(ram: bytes, addr: int) -> int:
    return struct.unpack_from("<I", ram, addr)[0]


def chunk_buffers(ram: bytes, mode: int) -> List[int]:
    """Sizes of the one-second buffers of a pool mode in this stock firmware."""
    count, rows = struct.unpack_from("<2I", ram, POOLS + mode * MODE_STEP + 8 * TYPE_CHUNK)
    return [_word(ram, rows + 48 * i + 24) for i in range(count)]


def largest_second(bps: int) -> int:
    return int(bps / 8 * CHUNK_SECONDS * OVERSHOOT) + HEAD_BYTES


def allowed(bps: int, size: int, front: int, shift: int) -> bool:
    """The rule of pro_movie_limit.c."""
    return size >= bps // 8 + (bps // 8 >> shift) + front


def patched_ram(ram: bytes, edits: Iterable) -> bytes:
    out = bytearray(ram)
    for e in edits:
        if e.address + 4 <= len(out):
            struct.pack_into("<I", out, e.address, e.new)
    return bytes(out)


def _is_branch(word: int) -> bool:
    return word >> 25 & 7 == 5


def _target(addr: int, word: int) -> int:
    return addr + 8 + 4 * ((word & 0xFFFFFF) - (word << 1 & 0x1000000))


class _Slot:
    def __init__(self, regions: Iterable, syms: Dict[str, int], name: str):
        self.regions, self.syms, self.name = list(regions), syms, name
        self.starts = sorted(set(syms.values()))

    def read(self, addr: int, size: int) -> bytes:
        for r in self.regions:
            if r.address <= addr and addr + size <= r.address + len(r.data):
                return r.data[addr - r.address:addr - r.address + size]
        raise ValueError(f"Slot {self.name}: 0x{addr:08x} is not in the build")

    def _calls(self, start: int) -> set[int]:
        """Targets of the ARM branches between this symbol and the next one."""
        end = next((s for s in self.starts if s > start), start + 4)
        out = set()
        for addr in range(start, min(end, start + 0x2000), 4):
            try:
                word, = struct.unpack("<I", self.read(addr, 4))
            except ValueError:
                break                                                # last function of its region
            if word >> 28 != 15 and _is_branch(word):
                out.add(_target(addr, word))
        return out

    def installed(self, site: int, word: int) -> int:
        """Where a patched instruction ends up in this slot, read from the stub and the slot's entry table."""
        stub = _target(site, word) if _is_branch(word) else 0
        if STUBS <= stub < STUBS_FULL and stub % 8 == 0:
            index = (stub - STUBS) // 8
        elif STUBS_FULL <= stub < STUBS_FULL + 16 * 32 and (stub - STUBS_FULL) % 32 == 0:
            index = 240 + (stub - STUBS_FULL) // 32
        else:
            return 0
        return struct.unpack("<I", self.read(ENTRIES[self.name] + 4 * index, 4))[0]

    def reaches(self, start: int, limit: str, depth: int = 5) -> bool:
        if not start or limit not in self.syms:
            return False
        goal, seen, todo = self.syms[limit], set(), {start}
        for _ in range(depth):
            seen |= todo
            todo = {t for s in todo for t in self._calls(s)} - seen
            if goal in todo:
                return True
            todo &= set(self.starts)
        return False


def check_movie_limits(ram: bytes, regions: Iterable, edits: Iterable, syms_a: Dict[str, int],
                       syms_b: Dict[str, int]) -> str:
    """Raise ValueError if the high rates are reachable and either limit is missing in either slot."""
    regions, edits = list(regions), list(edits)
    patched = {e.address: e.new for e in edits}
    rows = any(e.name.startswith(BITRATE_MENU) for e in edits)
    if not rows and not patched.keys() & RATE_SITES.keys():
        return "no 500, 600 or 720 Mb/s rows in this build"
    ram, top = patched_ram(ram, edits), {}
    bad = [f"no hook at 0x{site:08X} ({what})" for site, what in
           {**RATE_SITES, COPY_SITE: "end check of the frame copy"}.items() if site not in patched]
    for syms, name in ((syms_a, "A"), (syms_b, "B")):
        slot = _Slot(regions, syms, name)
        for site, what in RATE_SITES.items():
            if site in patched and not slot.reaches(slot.installed(site, patched[site]), RATE_LIMIT):
                bad.append(f"slot {name}: the {what} hook does not use the rate limit")
        if COPY_SITE in patched and not slot.reaches(slot.installed(COPY_SITE, patched[COPY_SITE]), COPY_LIMIT):
            bad.append(f"slot {name}: the frame copy hook does not use the end check")
        if NUMBERS not in syms:
            bad.append(f"slot {name}: no limit numbers")
            continue
        directory, front, shift = struct.unpack("<3I", slot.read(syms[NUMBERS], 12))
        if directory != POOLS or front < HEAD_BYTES or not 1 <= shift <= 3:
            bad.append(f"slot {name}: wrong limit numbers 0x{directory:08X}, {front}, {shift}")
            continue
        for modes, least, what in ((FHD_MODES, 500000000, "Full HD"), (UHD_MODES, 720000000, "4K")):
            size = min((s for m in modes for s in chunk_buffers(ram, m)), default=0)
            for bps in RATES:
                if allowed(bps, size, front, shift):
                    top[what] = bps // 1000000
                    if largest_second(bps) > size:
                        bad.append(f"slot {name}: {what} at {bps // 1000000} Mb/s needs {largest_second(bps):,} bytes, "
                                   f"the buffer has {size:,}")
                elif bps <= least:
                    bad.append(f"slot {name}: {what} at {bps // 1000000} Mb/s does not fit, the buffer has {size:,}")
    try:
        for mode in (*FHD_MODES, *UHD_MODES):
            spans = check_layout(ram, mode)
            if mode in FHD_MODES and any(not any(a <= s and e <= b for a, b in FHD_MEMORY) for s, e in spans):
                bad.append("a Full HD buffer lies outside the memory of the stock movie buffers")
    except ValueError as err:
        bad.append(str(err))
    if bad:
        raise ValueError("Movie buffer limits: " + "; ".join(bad))
    return (f"movie bitrate limit and end check in both slots, up to {top['Full HD']} Mb/s in Full HD and "
            f"{top['4K']} in 4K")
