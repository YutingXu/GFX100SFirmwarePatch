"""Check the linked film pickers against local stock 2.13 RAM.

Run through tests/emulate_wiring.py --stock-ram. SPDX-License-Identifier: GPL-2.0-only
"""
import struct

from packer import menu_builder as menus
from tools.trace_menu_text import HEADER, rows


FILMS = {
    "fs_settings": 0x0153A8C8, "fs_mymenu": 0x0153A8E8,
    "fs_fn_quick": 0x0150F970, "fs_qmenu": 0x0152A138,
    "mov_fs_settings": 0x0153A888, "mov_fs_mymenu": 0x0153A8A8,
    "mov_fs_fn_quick": 0x0150F868, "mov_fs_optimized": 0x0150F888,
    "mov_fs_qmenu": 0x0152A118,
}


def check_movie_films(ram, elf_path):
    elf = menus.Elf32Image(elf_path)
    base = menus.MENU_ARENA_BASE
    for enabled, cube in ((False, True), (True, False), (True, True)):
        groups = {"core", "menus", "cinema"}
        if enabled:
            groups.add("hwlut")
        result = menus.build_menu_arena(
            ram, elf_path, menus.MENU_ARENA_SIZE,
            menus.SHARED_STATE_LIMIT - menus.SHARED_STATE_BASE,
            enabled_features=groups, has_cube=cube)
        arena = result.menu_arena
        pools = {}
        edits = {int(r["address"], 16): int(r["new"], 16) for r in result.table_patches}
        for name, addr in FILMS.items():
            if not enabled:
                assert name not in result.table_headers and addr + 20 not in edits and addr + 24 not in edits
                continue
            header = ram[addr:addr+32]
            linked = result.table_headers[name]
            assert header[:20] == linked[:20] and header[28:] == linked[28:]
            _, kind, group, _, ipp, _, _, ent, props, _ = HEADER.unpack(header)
            assert group == (0x454 if name.startswith("mov_") else 0x451)
            old = rows(ram, header)
            new = rows(arena, linked, base)
            n = len(old)
            assert n == (19 if kind == 2 else 13) and new[:n] == old
            # 36 and 37 (NATURAL, NATURAL REPRO) are for stills only, and never shown: they name what is on in a greyed row.
            looks = [32, 33, 34] + [35]*cube + ([36, 37] if group == 0x451 else [])
            assert [v for v, _, _ in new[n:]] == looks
            for _, child, words in new[n:]:
                assert not child and words[0] == old[0][2][0] and words[4]
                assert not any(words[7:])
                if kind == 3:
                    assert bool(words[1]) == bool(old[0][2][1])
                    assert words[4] == words[6] and words[2] and words[3]
            ptrs = HEADER.unpack(linked)[7:9]
            assert ptrs == (edits[addr + 20], edits[addr + 24])
            assert pools.setdefault((ent, props), ptrs) == ptrs
            sentinel = ptrs[1] - base + 48*len(new)
            assert arena[sentinel:sentinel+48] == b"\xff"*48
            backup = elf.syms["g_parent_backups"] - base + 16*menus.NATIVE_MENU_TABLE_NAMES.index(name)
            assert struct.unpack_from("<IIIBBBB", arena, backup) == (addr, ent, props, n, len(new), ipp, 0)
        if enabled:
            # Only exact stock twins can share storage. Six independent pools
            # keep the still/movie titles and monochrome submenus separate.
            assert len(pools) == 6
            for ptrs in zip(*pools.values()):
                assert len(set(ptrs)) == 6
    print(f"{elf_path.name} still/movie film tables, stock rows, twins, backups and USER gating passed",
          flush=True)
