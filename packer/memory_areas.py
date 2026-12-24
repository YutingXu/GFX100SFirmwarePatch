# SPDX-License-Identifier: GPL-2.0-only
"""The register of fixed addresses in frame memory. See docs/MEMORY.md."""

from __future__ import annotations

import bisect
from pathlib import Path
import struct

from packer.movie_buffers import FHD_BASE, FHD_ROWS, ROW, UHD_BASE, UHD_SIZE

# Class, name, physical address, bytes, memory bank as in stock's own block at that address.
# Empty: we own no large memory. HDR JPEG borrows a block from stock for one photo (pro_memory.c).
AREAS = ()

# Memory a fixed address can hit: stock's frames and buffers behind its program, then the CPU windows.
LOW, HIGH = 0x04680000, 0xDB000000
# Every page-aligned constant in our code inside that range. Memory first, then values that are no address.
REGISTERED: dict[int, str] = {
    0x05608000: "stock's own icon buffer, filled in place of stock's icon drawing",
    0x2C546000: "stock's autofocus gain tables, in place of the stock function that scales them",
    0x2C548000: "stock's autofocus gain tables, second part",
    0x2E6C5000: "stock's movie output pictures, compared with the base stock uses, never written",
    0x78B06000: "stock's own table of its buffer queues, compared by the memory counters (--mem-watch only)",
    0x86000000: "end of the memory that stock maps one to one",
    0xC2000000: "a place of stock's HDR picture, compared, never used as an address",
}
NOT_AN_ADDRESS: dict[int, str] = {
    0x05000000: "80 MB, the largest JPEG block",
    0x08860000: "bit set of sensor modes",
    0x0F000000: "HDR HEIF: size and offset inside the borrowed picture buffer",
    0x12200000: "HDR HEIF: offset", 0x186A0000: "HDR HEIF: 100000 in 16.16", 0x04800000: "HDR HEIF: size",
    0x24642000: "HDR HEIF: size of stock's buffer",
    0x16C40000: "gain limit in 16.16",
    0x3FEC0000: "audio range compare", 0x3FF00000: "audio range compare", 0x3FF80000: "audio range compare",
    0x20000000: "bit or half scale", 0x30000000: "bits", 0x40000000: "bit or half scale",
    0x3F000000: "display assists: 0.5, a float", 0x3F800000: "log curves: 1.0, a float", 0x43000000: "display assists: exponent when a colour byte becomes a float",
    0x7F800000: "float exponent", 0x80000000: "sign bit", 0x80800000: "two rounding halves",
    0x80008000: "LIVE GND: sign bits of two samples",
    0x80006000: "clarity: range compare",
    0x1E000000: "developer test: scale", 0x1D3B0000: "developer test: two sizes", 0x08000000: "developer test: scale",
    0x094C0000: "developer test: size", 0x06B10000: "developer test: size", 0x14000000: "developer test: 320 MB size",
    0x09000000: "developer test: register value",
    0x10001000: "two lens table sizes of 4096", 0x08701000: "a picture size, 4096 by 2160",
}

# The rows of the larger Full HD buffers (packer/movie_buffers.py): each word by name, with its place and its value.
# Our code may not use these addresses, so they are not in the lists above.
MOVIE_ROWS: dict[str, tuple[int, int]] = {}
for _i in range(8):
    _at = FHD_BASE + _i * UHD_SIZE if _i < 4 else UHD_BASE + (_i - 4) * UHD_SIZE
    MOVIE_ROWS[f"movie_fhd_buffer_{_i}_size"] = (FHD_ROWS + ROW * _i + 24, UHD_SIZE)
    MOVIE_ROWS.update({f"movie_fhd_buffer_{_i}_addr{_k}": (FHD_ROWS + ROW * _i + _k, _at) for _k in (4, 8, 16)})


def movie_row(edit) -> bool:
    return MOVIE_ROWS.get(edit.name) == (edit.address, edit.new)


def check_areas() -> None:
    """Our block and the larger movie buffers never share memory, although they belong to different modes."""
    for _, name, at, size, _ in AREAS:
        for i in range(8):
            start = MOVIE_ROWS[f"movie_fhd_buffer_{i}_addr4"][1]
            if at < start + UHD_SIZE and start < at + size:
                raise ValueError(f"Our memory block '{name}' overlaps the Full HD movie buffer at 0x{start:08X}")


def code_ranges(elf: Path):
    """Start addresses of code and data, sorted: the compiler's marks, and the end of each code part."""
    raw, marks = Path(elf).read_bytes(), {}
    hdr = struct.unpack_from("<16sHHIIIIIHHHHHH", raw)
    secs = [struct.unpack_from("<10I", raw, hdr[6] + i * hdr[11]) for i in range(hdr[12])]
    for sec in secs:
        if sec[1] != 2:
            continue
        names = secs[sec[6]][4]
        for off in range(sec[4], sec[4] + sec[5], sec[9]):
            name, value = struct.unpack_from("<II", raw, off)
            tag = raw[names + name:names + name + 2]
            if raw[names + name:names + name + 18].split(b"\0")[0] in (b"pro_app_code_end", b"pro_room_code_end"):
                tag = b"$d"
            if tag in (b"$a", b"$d", b"$t"):
                marks[value] = tag
    return sorted(marks.items())


def is_code(marks, address: int) -> bool:
    i = bisect.bisect_right(marks, address, key=lambda m: m[0]) - 1
    return i >= 0 and marks[i][1] == b"$a"


def constants(data: bytes):
    """Constants that ARM code builds, as (offset, value): MOVW with MOVT, MOV, and loads from a literal pool."""
    words = struct.unpack(f"<{len(data) // 4}I", data[:len(data) & ~3])
    for i, w in enumerate(words):
        if w >> 28 == 15:
            continue
        op, rd = w & 0x0FF00000, w >> 12 & 15
        if op == 0x03400000:                                    # MOVT
            low = 0
            for v in reversed(words[max(0, i - 24):i]):
                if v & 0x0FF0F000 == 0x03000000 | rd << 12:
                    low = v >> 4 & 0xF000 | v & 0xFFF
                    break
            yield i * 4, (w >> 4 & 0xF000 | w & 0xFFF) << 16 | low
        elif w & 0x0FEF0000 == 0x03A00000:                      # MOV, rotated byte
            r = (w >> 8 & 15) * 2
            yield i * 4, ((w & 255) >> r | (w & 255) << (32 - r)) & 0xFFFFFFFF
        elif w & 0x0F7F0000 == 0x051F0000:                      # LDR from the pool
            at = i * 4 + 8 + (w & 0xFFF) * (1 if w & 1 << 23 else -1)
            if 0 <= at < len(words) * 4 and not at & 3:
                yield i * 4, words[at // 4]


def unregistered(data: bytes):
    known = REGISTERED.keys() | NOT_AN_ADDRESS.keys()
    return [(at, v) for at, v in constants(data) if LOW <= v < HIGH and not v & 0xFFF and v not in known]


def check_fixed_addresses(regions, edits, elf_a: Path, elf_b: Path) -> str:
    check_areas()
    bad, seen, marks = [], 0, {"b.bin": code_ranges(elf_b)}
    first = code_ranges(elf_a)
    code = [(r.name, r.address, bytes(r.data)) for r in regions if any(k in r.name for k in ("slot", "room", "immutable"))]
    for name, base, data in code:
        seen += 1
        m = marks.get(name[-5:], first)
        bad += [f"0x{v:08X} at 0x{base + at:08X} in {name}" for at, v in unregistered(data) if is_code(m, base + at)]
    bad += [f"0x{e.new:08X} in {e.name}" for e in edits
            if LOW <= e.new < HIGH and not e.new & 0xFFF and e.new not in REGISTERED and e.new not in NOT_AN_ADDRESS
            and not movie_row(e)]
    if bad:
        raise ValueError("Fixed address without an entry in packer/memory_areas.py. Take memory from pro_memory.c, or "
                         "register it: " + ", ".join(bad[:12]) + (f" and {len(bad) - 12} more" if len(bad) > 12 else ""))
    return f"{seen} code parts hold no unregistered address in frame memory"
