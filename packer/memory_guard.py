# SPDX-License-Identifier: GPL-2.0-only
"""Stops the build when our code holds an address in memory that stock uses while shooting."""

from __future__ import annotations

import struct

# Found busy after a feature had chosen it. Pool 48 in stills, output pictures in 4K movies.
BUSY = ((0x40500000, 0x40510000, "stock picture memory"),)


def addresses(data: bytes):
    """Every 32-bit word, and the high half that each ARM MOVT loads, as (offset, low, high) address ranges."""
    for at in range(0, len(data) - 3, 4):
        word, = struct.unpack_from("<I", data, at)
        yield at, word, word
        if word & 0x0FF00000 == 0x03400000 and word >> 28 != 15:
            high = (word >> 4 & 0xF000 | word & 0xFFF) << 16
            yield at, high, high | 0xFFFF


def check_busy_memory(regions, edits) -> str:
    bad = []
    parts = [(r.name, r.address, r.data) for r in regions] + [(e.name, e.address, struct.pack("<I", e.new)) for e in edits]
    for name, base, data in parts:
        for at, low, high in addresses(bytes(data)):
            bad += [f"{name} 0x{base + at:08X} ({why})" for lo, hi, why in BUSY if low < hi and high >= lo]
    if bad:
        raise ValueError("Code points at memory the camera is using: " + ", ".join(bad[:8]))
    return "no code points at " + ", ".join(f"0x{lo:08X} ({why})" for lo, _, why in BUSY)
