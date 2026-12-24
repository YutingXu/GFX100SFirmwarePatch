"""Full HD one-second buffers as large as the 4K ones.

SPDX-License-Identifier: GPL-2.0-only

Stock has 1.1 GB for these buffers in 4K and uses 571 MB in Full HD. Eight rows of the stock pool table for Full HD
(mode 0) change. Four buffers stay in the memory they had. Four take the addresses of the first four 4K buffers,
which no other Full HD row uses. Still eight buffers, still one second each. No code changes: the allocator, the end
test and the write to the card take the size from the row.
"""

from __future__ import annotations

import struct
from typing import List, Tuple

POOLS, MODE_STEP, TYPES, TYPE_CHUNK, ROW = 0x02734DA0, 0x108, 33, 22, 48
FHD_ROWS, UHD_ROWS, FHD_BASE, UHD_BASE = 0x027288F0, 0x02724AE0, 0x2E6C5000, 0x54DC5000
FHD_SIZE, UHD_SIZE = 0x0440E000, 0x08147000


def _words(ram: bytes, addr: int, count: int) -> Tuple[int, ...]:
    return struct.unpack_from(f"<{count}I", ram, addr)


def pool_rows(ram: bytes, mode: int, kind: int) -> List[Tuple[int, ...]]:
    count, rows = _words(ram, POOLS + mode * MODE_STEP + 8 * kind, 2)
    return [_words(ram, rows + ROW * i, 12) for i in range(count & 0xFFFF)] if rows else []


def check_layout(ram: bytes, mode: int = 0) -> List[Tuple[int, int]]:
    """Address spans of the one-second buffers. Raises if any two buffers of this mode overlap."""
    spans = sorted((r[3] << 32 | r[1], (r[3] << 32 | r[1]) + r[6], kind)
                   for kind in range(TYPES) for r in pool_rows(ram, mode, kind))
    for (_, end, a), (start, _, b) in zip(spans, spans[1:]):
        if start < end:
            raise ValueError(f"Movie pool mode {mode}: buffers of type {a} and {b} overlap at 0x{start:x}")
    return [(s, e) for s, e, kind in spans if kind == TYPE_CHUNK]


def fhd_buffer_words(ram: bytes) -> List[Tuple[str, int, int, int]]:
    """(name, address, stock value, new value) of the rows that change."""
    for mode, rows, base, size in ((0, FHD_ROWS, FHD_BASE, FHD_SIZE), (3, UHD_ROWS, UHD_BASE, UHD_SIZE)):
        if _words(ram, POOLS + mode * MODE_STEP + 8 * TYPE_CHUNK, 2) != (8, rows):
            raise ValueError(f"Movie pool mode {mode}: unexpected list of one-second buffers")
        for i in range(8 if mode == 0 else 4):
            at = base + i * size
            if _words(ram, rows + ROW * i, 12) != (0, at, at, 0, at, 0, size, 0, 0, 0, 0, 0):
                raise ValueError(f"Movie pool mode {mode}: unexpected buffer {i}")
    out = []
    for i in range(8):
        old, new = FHD_BASE + i * FHD_SIZE, FHD_BASE + i * UHD_SIZE if i < 4 else UHD_BASE + (i - 4) * UHD_SIZE
        row = FHD_ROWS + ROW * i
        out += [(f"movie_fhd_buffer_{i}_addr{k}", row + k, old, new) for k in (4, 8, 16) if old != new]
        out.append((f"movie_fhd_buffer_{i}_size", row + 24, FHD_SIZE, UHD_SIZE))
    return out
