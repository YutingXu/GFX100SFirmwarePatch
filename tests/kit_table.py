"""Where a kit's changed stock word leads: its place in the call table, read from the kit and checked in both slots."""
# SPDX-License-Identifier: GPL-2.0-only
import json
from pathlib import Path
import struct

STUBS, TABLES, PLACES = 0x898000, 0x899000, 240


def place(directory, address, function, call):
    """(word, place) of the changed stock word at ADDRESS. It must be a call or a plain jump, as CALL says, to an
    unchanged stub of the call table, and that place must hold FUNCTION in slot A and in slot B."""
    from packer.build_payload import read_elf_syms
    directory = Path(directory); build = directory / "_build"
    found = [int(w["new"], 0) for w in json.loads((directory / "manifest.json").read_bytes())["words"]
             if int(w["address"], 0) == address]
    if len(found) != 1:
        raise ValueError(f"{address:#x} is not changed exactly once")
    word = found[0]
    if word >> 24 != (0xEB if call else 0xEA):
        raise ValueError(f"{address:#x} holds {word:#x}, not a {'call' if call else 'jump'}")
    offset = word & 0xFFFFFF
    target = address + 8 + 4 * (offset - ((offset & 0x800000) << 1))
    index, rest = divmod(target - STUBS, 8)
    if rest or not 0 <= index < PLACES:
        raise ValueError(f"{address:#x} leads to {target:#x}, outside the call table")
    stub = (build / "gfx100s_pro_trampolines.bin").read_bytes()[8 * index:8 * index + 8]
    # ldr ip, [active table]; ldr pc, [ip, 4 * index]
    if stub != struct.pack("<2I", 0xE59FC000 | (0xFF8 - 8 - 8 * index), 0xE59CF000 | 4 * index):
        raise ValueError(f"Stub {index} is not the usual one: {stub.hex()}")
    table = (build / "gfx100s_pro_dispatch_ab.bin").read_bytes()
    for slot, letter in enumerate("ab"):
        have, = struct.unpack_from("<I", table, 0x400 * slot + 4 * index)
        want = read_elf_syms(build / f"gfx100s_pro_slot_{letter}.elf")[function]
        if have != want:
            raise ValueError(f"{address:#x} leads to {have:#x} in slot {letter}, not to {function} at {want:#x}")
    return word, index


def open_rows(directory):
    """The movie rows of ours a kit opens: 0x21 is 2880 x 2160, 0x20 is 3840 x 2880, 75 is Full HD 75p."""
    path = Path(directory) / "manifest.json"
    groups = set(json.loads(path.read_bytes())["features"]) if path.exists() else set()
    rows = {"open_gate": 0x21, "open_gate_full": 0x20} if "gate_rows" in groups else {}
    if "rate_75p" in groups:
        rows["fhd75"] = 75
    return {row for group, row in rows.items() if group in groups}


def rows_flag(directory):
    """The same for the C tests: bit 0 is 2880 x 2160, bit 1 is 3840 x 2880, bit 2 is 75p."""
    rows = open_rows(directory)
    return f"-DROWS_OPEN={(0x21 in rows) | (0x20 in rows) << 1 | (75 in rows) << 2}"
