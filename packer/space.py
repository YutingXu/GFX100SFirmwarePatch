# SPDX-License-Identifier: GPL-2.0-only
"""Where our code and data live, what each area is for, and how much is left. See docs/ROOM.md.

Every build prints this table and writes it to manifest.json as "space". A full area stops the build."""

from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class Area:
    name: str
    bytes: int
    low: int            # fewer free bytes than this print LOW
    use: str
    full: str           # what to do when it is full


AREAS: dict[str, Area] = {a.name: a for a in (
    Area("slot", 0x80000, 0x10000, "code, constants and small state. New files go here. One copy for A and one for B",
         "remove code that nothing calls, or load tables and models from the card"),
    Area("room", 0x40000, 0x4000, "large work buffers, and the few files listed in ROOM_SOURCES. One copy for A and one for B",
         "take code out of ROOM_SOURCES, so that it goes to the slot"),
    Area("shared room", 0x20000, 0x1000, "one copy for both slots: files loaded from the card (PRO_ROOM_SCRATCH)",
         "move a work buffer to the slot or the room"),
    Area("menu tables", 0x20000, 0x4000, "menu entries, texts and option tables",
         "shorten menu texts or remove rows"),
    Area("shared state", 0x4000, 0x800, "settings and counters that outlive a change of slot",
         "keep only what both slots need, the rest is ordinary data in the slot"),
    Area("fixed code", 0x700, 0x40, "the few routines that change slots",
         "keep only what runs while a slot is replaced"),
    Area("call table", 240, 8, "entries, not bytes: functions that stock code calls",
         "reuse the entry of a removed function. Never move the others"),
    Area("boot file", 0, 0x10000, "ffboot.bin, all of the above as stored on the card",
         "work buffers in the room cost nothing here, in the slot they are stored as zeros"),
)}


def table(used: dict[str, int], boot_limit: int) -> list[dict]:
    if used.keys() != AREAS.keys():
        raise ValueError(f"Space table and build disagree about the areas: {sorted(used.keys() ^ AREAS.keys())}")
    rows = []
    for name, area in AREAS.items():
        size = area.bytes or boot_limit
        rows.append({"area": name, "size": size, "used": used[name], "free": size - used[name], "low": size - used[name] < area.low})
    for r in rows:
        if r["free"] < 0:
            raise ValueError(full(r["area"], -r["free"]))
    return rows


def full(name: str, over: int = 0) -> str:
    a = AREAS[name]
    return (f"The {name} is full" + (f" by {over:,}" if over else "") + f". It is for {a.use}. To make space: {a.full}. "
            "The last successful build lists what every area has left.")


# How the linker names each area when it runs over.
LINK_ERRORS = {".app exceeds": "slot", "shared room exceeds": "shared room", "ERROR: room exceeds": "room",
               ".pro_menu_tables exceeds": "menu tables", ".pro_shared_state": "shared state", ".immutable exceeds": "fixed code"}


def explain(link_output: str) -> str:
    found = dict.fromkeys(name for text, name in LINK_ERRORS.items() if text in link_output)
    return "\n".join([*(full(n) for n in found), link_output.strip()])


def show(rows: list[dict]) -> str:
    return "\n".join(f"      {r['area']:<13}{r['used']:>10,} of {r['size']:>9,} used, {r['free']:>9,} free"
                     + ("  LOW" if r["low"] else "") for r in rows)
