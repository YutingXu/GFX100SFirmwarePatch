"""The extra code room of one slot as the camera's boot code leaves it.
SPDX-License-Identifier: GPL-2.0-only

Power-on memory is noise. Boot copies the stored bytes, clears the zeroed variables and leaves the rest.
Set GFX_ROOM_NOISE to a recorded dump that starts at 0xDA0000 to use real noise instead of 0xFF.
"""
import os
from pathlib import Path

from isp_guest import zero_sections

SIZE = 0x40000
BASE = {"a": 0xDA0000, "b": 0xDE0000}


def room_image(build, slot):
    """Address and 256 KiB of contents, or no bytes when the build has no room."""
    base, path = BASE[slot], Path(build) / f"gfx100s_pro_room_{slot}.bin"
    if not path.exists():
        return base, b""
    dump = os.environ.get("GFX_ROOM_NOISE")
    at = base - BASE["a"]
    room = bytearray(Path(dump).read_bytes()[at:at + SIZE] if dump else b"\xff" * SIZE)
    if len(room) != SIZE:
        raise ValueError("The noise dump must cover both rooms")
    for start, size in zero_sections(Path(build) / f"gfx100s_pro_slot_{slot}.elf"):
        room[start - base:start - base + size] = bytes(size)
    code = path.read_bytes()
    room[:len(code)] = code
    return base, bytes(room)
