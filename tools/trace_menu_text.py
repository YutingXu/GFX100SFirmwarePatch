"""Trace GFX100S 2.13 menu text offline. Run with python3 -m tools.trace_menu_text.
SPDX-License-Identifier: GPL-2.0-only
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile

import features
from packer import menu_builder as mb
from packer.build_payload import build_dual_slot_payload, discover_toolchain
from packer.dat_unpack import OFFICIAL_DAT_OFFSET, load_ram_from_dat
from packer.font_widths import font_width_flags, letter_widths

# Each language bank is loaded separately at the same RAM address.
LANGUAGES = ("ja en de fr es zh-Hans it ko th zh-Hant ru pt nl tr cs hu pl sv no da fi "
             "sk ar fa el uk lt id ro vi he lv bg sr kk").split()
BANK_SIZE = 0x40000
BANK_BASE = 0x8A0000
FIRST_BANK = OFFICIAL_DAT_OFFSET + 0x1E80000
MESSAGE_LIMIT = 0xED1
HEADER = struct.Struct("<4H6I")

# Stock child rows to compare against newly created popups. These are zero-based
# indices in the original 2.13 parent, before any edits or reordering.
PEERS = {
    "drive": range(8), "drive_alt": range(8), "iq": (1, 6, 17),
    "shooting": (1, 12), "movie": (1, 2), "audio": (3, 4, 5),
    "playback": (9,), "screen_setup": (6, 18, 23), "button_dial": (8, 15),
    "connection": (4,), "power_mgmt": (1, 3), "touch_set": (0,),
    "face_eye": (0,), "face_eye_mymenu": (0,), "mov_face_eye": (0,),
    "mov_face_eye_my": (0,),
    "fs_settings": (10, 11), "fs_mymenu": (10, 11), "fs_fn_quick": (10, 11),
    "mov_fs_settings": (10, 11), "mov_fs_mymenu": (10, 11),
    "mov_fs_fn_quick": (10, 11), "mov_fs_optimized": (10, 11),
    "mf_assist": (1, 3), "mf_assist_my": (1, 3),
    "mov_mf_assist": (1,), "mov_mf_assist_my": (1,),
}


def message(bank: bytes, ram: bytes, key: int) -> dict:
    """Decode the language directory and each line record, preserving PUA and spaces."""
    width, count, flags, ptr = struct.unpack_from("<HBBI", bank, key * 8)
    if not count or not BANK_BASE <= ptr <= BANK_BASE + len(bank) - count * 12:
        raise ValueError(f"Invalid language record for {key:#x}")
    lines = []
    for i in range(count):
        addr, sx, sy, attr = struct.unpack_from("<IHHI", bank, ptr - BANK_BASE + i * 12)
        start = addr - BANK_BASE
        if not 0 <= start < len(bank) or start % 2:
            raise ValueError(f"Invalid text pointer for {key:#x}")
        end = start
        while end + 2 <= len(bank) and bank[end:end+2] != b"\0\0":
            end += 2
        if end + 2 > len(bank):
            raise ValueError(f"Unterminated message {key:#x}")
        lines.append(dict(text=bank[start:end].decode("utf-16le"), x=sx, y=sy, attr=attr))
    # 0x03FD14B4 reads the line step at +8 of each 10-byte resource.
    step, = struct.unpack_from("<H", ram, 0x1E0000 + key * 10 + 8)
    return dict(width=width, step=step, flags=flags, lines=lines)


def rows(image: bytes, header: bytes, base: int = 0) -> list[tuple]:
    _, _, _, _, _, _, _, entries, props, _ = HEADER.unpack(header)
    result = []
    for index in range(256):
        e, p = entries - base + index * 8, props - base + index * 48
        if not (0 <= e <= len(image) - 8 and 0 <= p <= len(image) - 48):
            raise ValueError(f"Invalid menu row at {entries:#x}, {props:#x} + row {index}")
        value, child = struct.unpack_from("<II", image, e)
        if value == mb.FUJI_MENU_SENTINEL_VAL:
            return result
        result.append((value, child, struct.unpack_from("<12I", image, p)))
    raise ValueError(f"Missing menu sentinel at {entries:#x}")


def diff(stock: list[tuple], built: list[tuple]):
    """Match by value, since the two stock face detection rows trade places."""
    original = {row[0]: (i, row) for i, row in enumerate(stock)}
    if len(original) != len(stock) or len({r[0] for r in built}) != len(built):
        raise ValueError("Ambiguous item values")
    for index, row in enumerate(built):
        old_index, old = original.pop(row[0], (None, None))
        state = ("added" if old is None else "changed" if old != row else
                 "moved" if old_index != index else "stock")
        yield index, state, row, old_index, old
    if original:
        raise ValueError(f"Stock entries removed: {list(original)}")


def preview_icons(work: Path, clang: str):
    """Use the payload's own icon getters, dimensions and rasterizer on the host."""
    tools = Path(__file__).resolve().parent
    src = tools.parent / "payload" / "src"
    exe = work / "menu_icons"
    subprocess.run([clang, "-std=c11", "-DPRO_UI_HOST_TEST", "-I", src,
                    tools / "menu_icons.c", src / "pro_ui_font_icons.c", "-o", exe], check=True)
    metrics, *rows = subprocess.check_output([exe], text=True).splitlines()
    advance, step, limit = map(int, metrics.split())
    icons = {}
    for line in rows:
        key, width, height, pixels = line.split()
        if len(pixels) != int(width) * int(height) or not pixels.strip("0"):
            raise ValueError(f"Empty or truncated icon {key}")
        icons[key] = dict(size=[int(width), int(height)], pixels=pixels)
    return dict(advance=advance, step=step, limit=limit), icons


def trace(ram, elf, menu, messages, icons=None):
    """Walk the output pointers. Unreferenced child descriptors are deliberately skipped."""
    arena = menu.menu_arena
    base = mb.MENU_ARENA_BASE
    pool = elf.syms["g_menu_str_pool"]
    end = pool + menu.str_pool_used

    def field(word):
        if not word:
            return None
        if pool <= word < end:
            offset = word - base
            nul = arena.index(0, offset, end - base)
            return dict(ptr=hex(word), text=arena[offset:nul].decode("ascii"))
        if word <= MESSAGE_LIMIT:
            messages.add(word)
            return dict(msg=hex(word))
        if icons and hex(word) in icons:
            return dict(icon=hex(word), size=icons[hex(word)]["size"])
        if 0xFF000000 <= word <= 0xFF000F84:
            addr = 0x1E9440 + (word & 0xffff) * 12 if word != 0xFF000F84 else 0x79FCDC
            return dict(icon=hex(word), size=list(struct.unpack_from("<HH", ram, addr)))
        raise ValueError(f"Unclassified property {word:#x}")

    def fields(words):
        return {str(i): field(w) for i, w in enumerate(words) if w}

    def child_table(addr, custom):
        image, origin = (arena, base) if custom else (ram, 0)
        offset = addr - origin
        header = image[offset:offset+32]
        items = rows(image, header, origin)
        return dict(address=hex(addr), group=hex(HEADER.unpack(header)[2]),
                    rows=[dict(value=hex(v), fields=fields(w)) for v, _, w in items])

    tables = []
    for i, name in enumerate(mb.NATIVE_MENU_TABLE_NAMES):
        if name not in menu.table_headers:
            continue
        addr = elf.read_u32(elf.syms["k_parent_specs"] + 16*i)
        stock = rows(ram, ram[addr:addr+32])
        header = menu.table_headers[name]
        built = rows(arena, header, base)
        _, kind, group, _, _, _, _, entries, props, _ = HEADER.unpack(header)
        items = []
        for index, state, (v, child, words), before, old in diff(stock, built):
            item = dict(index=index, value=hex(v), state=state, fields=fields(words),
                        before=before, child=hex(child) if child else None)
            if state == "changed":
                item["original"] = fields(old[2])
            if base <= child < base + len(arena):
                item["options"] = child_table(child, True)
            elif child and before in PEERS.get(name, ()):
                item["options"] = child_table(child, False)
            items.append(item)
        tables.append(dict(name=name, address=hex(addr), group=hex(group), kind=kind,
                           entries=hex(entries), props=hex(props), rows=items))
    # Stock lists with choices of settings that have no row, see pro_menu_fold.h.
    words = {int(w["address"], 16): int(w["new"], 16) for w in getattr(menu, "table_patches", ()) if w["name"].startswith("menu_fold_")}
    for group, twins in getattr(mb, "FOLD_TABLES", {}).items():
        for i, (addr, _, kind) in enumerate(twins):
            if addr + 0x14 not in words:
                continue
            entries, props = words[addr + 0x14], words[addr + 0x18]
            header = ram[addr:addr+0x14] + struct.pack("<2I", entries, props) + ram[addr+0x1C:addr+32]
            tables.append(dict(name=f"fold_{group:x}_{i}", address=hex(addr), group=hex(group), kind=kind,
                               entries=hex(entries), props=hex(props),
                               rows=[dict(index=index, value=hex(v), state=state, fields=fields(w), before=before, child=None)
                                     for index, state, (v, _, w), before, _ in diff(rows(ram, ram[addr:addr+32]), rows(arena, header, base))]))
    return tables


def overlay_text(elf):
    """Read indexed labels in their actual mode order, independent of menu order."""
    def pointers(name):
        start = elf.syms[name]
        return [elf.read_cstr(elf.read_u32(start + off))
                for off in range(0, elf.sym_sizes[name], 4)]

    def fixed(name):
        start = elf.syms[name]
        return [elf.read_cstr(start + off) for off in range(0, elf.sym_sizes[name], 7)]

    sleep = "gfx_pro_soft_sleep_stamp_toplcd_badge.k_label"
    return {
        "Live GND": pointers("update_live_gnd_horizon_on_slot.kGndLabels"),
        "Subject detection": pointers("gfx_pro_osd_draw_live_abgr.kAiLabels"),
        "Top LCD film": fixed("tlcd_draw_zone_a.tags"),
        "Top LCD log": fixed("tlcd_draw_zone_a.logs"),
        "Top LCD sleep": [elf.read_va(elf.syms[sleep], elf.sym_sizes[sleep]).decode("ascii")],
    }


ROW_BUDGET = 500  # Drawn narrower above 400, here to 80 percent. Stock narrows its own text to 76.


def validate_style(tables, english, metrics, icons):
    """Gate only reachable custom fields, in native layout units with the camera's letter widths."""
    def check_text(field, budget):
        if "text" not in field:
            return
        text = field["text"]
        if (not text or not text.isascii() or not text.isprintable() or text != text.strip()
                or len(text) > metrics["limit"] or sum(metrics["widths"][ord(c) - 32] for c in text) > budget):
            raise ValueError(f"{name} {value} exceeds {budget} or has invalid text {text!r}")

    for table in tables:
        name = table["name"]
        rows = table["rows"]
        is_q = name.endswith(("_q", "_qmenu"))
        tiles = {r["fields"]["4"]["icon"] for r in rows if is_q and r["state"] == "stock"}
        labels = set()
        for row in rows:
            value, f = row["value"], row["fields"]
            if is_q and row["state"] == "added":
                tile = f.get("4", {}).get("icon")
                title = f.get("0", {}).get("text")  # a shared tile is fine when the title names the item
                if (f["4"]["size"] != [80, 48] or (tile, title) in tiles or not title and
                        (tile in tiles or tile not in icons or f.get("0") != rows[0]["fields"]["0"])):
                    raise ValueError(f"{name} {value} lost category or unique 80x48 tile")
                tiles.add((tile, title) if title else tile)
            if name == "mov_bitrate":
                rate = f["3"]
                label = rate.get("text") or english[rate["msg"]]["lines"][0]["text"]
                if label in labels:
                    raise ValueError(f"Duplicate movie bit rate {label}")
                labels.add(label)
            if row["state"] not in ("changed", "added"):
                continue
            for key, field in f.items():
                compact = (name == "raw_rec" or
                           (key == "1" and ("mf_assist" in name or name.endswith("_fn"))))
                check_text(field, 150 if compact else ROW_BUDGET)  # stock's own STRONG takes 148
            if row["state"] != "added":
                continue
            if name.startswith(("fs_", "mov_fs_")) and not is_q:
                caption = f["3"]["text"]
                if (not caption[0].isupper() or caption.isupper()
                        or f.get("0") != rows[0]["fields"]["0"]
                        or any(f[k]["size"] != [36, 36] for k in ("4", "6"))):
                    raise ValueError(f"{name} {value} invalid film caption or badge")
            if name in ("mov_pixel", "mov_fps"):
                expected = [81, 28] if name == "mov_pixel" else [66, 32]
                if f["1"]["size"] != [150, 42] or f["2"]["size"] != expected:
                    raise ValueError(f"{name} {value} invalid rail or selector size")
            for option in row.get("options", {}).get("rows", []):
                for key, field in option["fields"].items():
                    check_text(field, 180 if key == "1" else ROW_BUDGET)
                    if "msg" in field and english[field["msg"]]["width"] != (120 if key == "1" else 340):
                        raise ValueError(f"{name} {value} incorrect message width for w{key}")


def collect(dat, ram, payloads, languages, metrics, icons):
    """payloads: profile name to (its groups, its build)."""
    messages = set()
    profiles = {}
    for profile, (groups, payload) in payloads.items():
        elf = mb.Elf32Image(payload.elf_menu)
        for cube, flog in ((False, False), (True, False), (False, True), (True, True)):
            if (cube and "hwlut" not in groups) or (flog and "cinema" not in groups):
                continue
            menu = mb.build_menu_arena(
                ram, payload.elf_menu, payload.menu_arena_size, payload.shared_state_size,
                enabled_features=groups, has_cube=cube, has_flog=flog)
            name = profile + (" + CUBE" if cube else "") + (" + FLOG" if flog else "")
            profiles[name] = trace(ram, elf, menu, messages, icons)
    banks = {}
    for lang in dict.fromkeys(languages):
        start = FIRST_BANK + LANGUAGES.index(lang) * BANK_SIZE
        bank = dat[start:start+BANK_SIZE]
        banks[lang] = {hex(k): message(bank, ram, k) for k in sorted(messages)}
    for tables in profiles.values():
        validate_style(tables, banks["en"], metrics, icons)
    elf = mb.Elf32Image(payloads["full"][1].elf_menu)
    # The text inside the badges is baked into these custom coverage masks.
    masks = []
    for symbol, width, height in (("kProFsCanisters58x50", 58, 50),
                                  ("kFsimRecMasks_4b", 36, 28),
                                  ("kFsimInfoMasks_4b", 54, 34)):
        size = width * height // 2
        count = elf.sym_sizes[symbol] // size
        if elf.sym_sizes[symbol] != count * size or count not in (4, 6):
            raise ValueError(f"Unexpected badge dimensions for {symbol}")
        masks.append(dict(symbol=symbol, width=width, height=height,
                          data=[elf.read_va(elf.syms[symbol] + size*i, size).hex() for i in range(count)]))
    overlays = overlay_text(elf)
    if overlays["Top LCD film"][1:5] != ["RA", "FC", "W+", "3D"]:
        raise ValueError("Unexpected top LCD film abbreviations")
    for table in profiles["full"]:
        if "face_eye" in table["name"]:
            for row in table["rows"]:
                if row["state"] == "added":
                    mode = int(row["value"], 16) - 0x20
                    live = overlays["Subject detection"][mode]  # the menu may add a note, as in EXPERIMENTAL
                    if not (row["fields"]["2"]["text"] + " ").startswith(live + " "):
                        raise ValueError(f"Live subject label mismatch for mode {mode}")
    return dict(profiles=profiles, languages=banks, masks=masks, overlays=overlays,
                metrics=metrics, icons=icons,
                parents=mb.NATIVE_MENU_TABLE_NAMES)


def build(dat, groups, work, toolchain_dir):
    """The payload of one profile, as patch.py compiles it."""
    work.mkdir()
    defines = dict(features.SOURCE_DEFINES)
    for group in groups:
        for name, flag in features.GROUP_DEFINES.get(group, {}).items():
            defines[name] = (flag, *defines.get(name, ()))
    sources, exports, shared, immutable, aapcs, zclob = features.without_left_out(
        groups, features.OS_SOURCES, features.EXPORTED_SYMS, features.SHARED_STATE_SYMS, features.IMMUTABLE_SYMS,
        features.AAPCS_SYM_ORDER, features.ZCLOB_SYM_ORDER)
    defines["pro_ui_font_icons.c"] = (*defines.get("pro_ui_font_icons.c", ()), *font_width_flags(dat, work))
    people = "people" in groups
    return build_dual_slot_payload(
        build_dir=work, toolchain_dir=toolchain_dir,
        os_sources=(*sources, *(("pro_eye.c",) if people else ())), o3_sources=features.O3_SOURCES,
        asm_sources=features.ASM_SOURCES, extra_defines=defines,
        exported_syms=exports, shared_state_syms=shared,
        immutable_syms=immutable, aapcs_sym_order=aapcs,
        zclob_sym_order=zclob, menu_source_syms=features.MENU_SOURCE_SYMS,
        room_sources=tuple(n for n in features.ROOM_SOURCES if not people or n != "pro_subject.c"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dat", type=Path)
    parser.add_argument("--output", type=Path,
                        help="Private directory outside the source tree. Defaults to a temporary folder.")
    parser.add_argument("--toolchain-dir", type=Path)
    parser.add_argument("--features", help="Also trace the full profile with these groups, as for patch.py.")
    parser.add_argument("--language", action="append", choices=LANGUAGES,
                        help="Limit to the selected languages plus English (repeatable). Default is all banks.")
    args = parser.parse_args()
    dat, ram, _ = load_ram_from_dat(args.dat)
    profiles = {name: features.resolve_features(name) for name in features.PROFILES}
    if args.features:
        profiles["with choices"] = features.resolve_features("full", [*profiles["full"], *args.features.split(",")])
    with tempfile.TemporaryDirectory() as tmp:
        payloads = {}
        for name, groups in profiles.items():
            payloads[name] = groups, build(dat, groups, Path(tmp) / name.replace(" ", "_"), args.toolchain_dir)
        work = Path(tmp) / "full"
        metrics, icons = preview_icons(work, discover_toolchain(args.toolchain_dir).clang)
        metrics["widths"] = letter_widths(dat)
        report = collect(dat, ram, payloads, ["en", *(args.language or LANGUAGES)], metrics, icons)
    template = Path(__file__).with_name("menu_text.html").read_text(encoding="utf-8")
    if args.output is None:
        args.output = Path(tempfile.mkdtemp(prefix="gfx100s-menu-text-"))
    args.output.mkdir(parents=True, exist_ok=True)
    data = json.dumps(report, ensure_ascii=False, separators=(",", ":"))
    (args.output / "trace.json").write_text(data, encoding="utf-8")
    html = template.replace("<!--TRACE-->", data.replace("<", "\\u003c"))
    (args.output / "index.html").write_text(html, encoding="utf-8")
    for name, tables in report["profiles"].items():
        changed = [r for t in tables for r in t["rows"] if r["state"] != "stock"]
        print(name, len(tables), "patched tables,", len(changed), "added, changed or moved rows")
    print(args.output / "index.html")


if __name__ == "__main__":
    main()
