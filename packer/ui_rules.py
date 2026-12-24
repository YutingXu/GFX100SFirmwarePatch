"""Stop a build whose menu text does not fit, or whose overlays leave the rules in docs/DESIGN_SYSTEM.md."""
# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import re

ROW, VALUE, COMPACT = 500, 180, 150  # menu units. Rows above 400 are drawn narrower.

# Interface colours, measured from stock. pro_ui_style.h holds the same values as UI_C_*.
ROLES = {"TEXT": (255, 255, 255), "QUIET": (195, 195, 195), "ACTIVE": (140, 200, 255),
         "LOCKED": (0, 255, 0), "WARN": (232, 168, 0), "ALERT": (255, 0, 0), "BACK": (0, 0, 0)}

# Files that draw over the picture. Everything else is drawn by stock in the theme's colours.
OVERLAYS = ("pro_osd_abgr_hook.c", "pro_live_assist.c", "pro_telemetry_level_hud.c",
            "pro_playback_fs_accel.c", "pro_series_note.inc")
# Not listed: pro_fn_bulb_snap.c. Its bulb, focus distance and REC screens are not called by anything.
# Add it here if they are ever connected.
# Functions whose colours are a picture or a copy of a stock tile, with the reason.
PICTURES = {
    "osd_stamp_fsim_pro_badge": "film badge, white like the stock one beside it",
    "osd_stamp_fsim_info_tile": "film tile, painted in the greys of the stock tile",
    "series_note": "finds its own box again by these near-black shades, see its header",
    "usb_panel": "test panel. It cleans up by its own shades, so they must differ from stock's",
}
LETTERS = {  # letter tables that may exist, by file
    "pro_font5x7.h": "the shared one",
    "pro_toplcd_hud.c": "one bit, stored by column",
    "pro_soft_sleep.c": "one bit, stored by column. Sleep code is not changed",
    "pro_fn_bulb_snap.c": "large countdown digits, not drawn at present",
    "pro_live_assist.c": "digits drawn as rectangles",
}

COLOUR = re.compile(r"\b(?:\w*abgr|\w*ABGR_C)\(\s*(\d+)u?\s*,\s*(\d+)u?\s*,\s*(\d+)u?\s*,")
FUNCTION = re.compile(r"^(?:[A-Za-z_][\w \t*]*?)\b(\w+)\([^;]*$", re.M)
WORDS = re.compile(r"\b(k_col\w*)\s*\[[^\]]*\]\s*=\s*\{([^}]*)\}")  # tables of 0xRRGGBBAA
TABLE = re.compile(r"\b(?!\w*width)(\w*(?:font|glyph|digit)\w*)\s*\[[^\]]*\](?:\[[^\]]*\])?\s*=", re.I)


def _strip_comments(text: str) -> str:
    return re.sub(r"/\*.*?\*/|//[^\n]*", lambda m: re.sub(r"[^\n]", " ", m[0]), text, flags=re.S)


def source_problems(src: Path) -> list[str]:
    found = []
    style = src / "pro_ui_style.h"
    if style.exists():
        named = {m[1]: tuple(bytes.fromhex(m[2])) for m in
                 re.finditer(r"#define UI_C_(\w+)\s+0x(\w{6})00u", style.read_text(encoding="utf-8"))}
        if named != ROLES:
            found.append(f"{style.name} and packer/ui_rules.py disagree about the UI_C_ roles")
    for path in sorted((*src.glob("*.c"), *src.glob("*.h"), *src.glob("*.inc"))):
        text = _strip_comments(path.read_text(encoding="utf-8"))
        def where(at):
            return f"{path.name}:{text.count(chr(10), 0, at) + 1}"
        if path.name not in LETTERS:
            found += [f"{where(m.start())} has its own letters, {m[1]}" for m in TABLE.finditer(text)]
        if path.name not in OVERLAYS:
            continue
        starts = [(m.start(), m[1]) for m in FUNCTION.finditer(text)]
        for m in COLOUR.finditer(text):
            inside = next((name for at, name in reversed(starts) if at <= m.start()), "")
            if inside not in PICTURES and tuple(map(int, m.groups())) not in ROLES.values():
                found.append(f"{where(m.start())} uses colour {', '.join(m.groups())}, which is not a UI_C_ role")
        for m in WORDS.finditer(text):
            for word in re.findall(r"0x([0-9a-fA-F]{8})", m[2]):
                rgb = tuple(bytes.fromhex(word)[:3])
                if rgb not in ROLES.values():
                    found.append(f"{where(m.start())} {m[1]} has colour {rgb}, which is not a UI_C_ role")
    return found


def text_limit(table: str, key: str, option: bool = False) -> int:
    if option:
        return VALUE if key == "1" else ROW
    compact = table == "raw_rec" or key == "1" and ("mf_assist" in table or table.endswith("_fn"))
    return COMPACT if compact else ROW


def text_problem(text: str, limit: int, widths: list[int]) -> str | None:
    if not text or not text.isascii() or not text.isprintable() or text != text.strip():
        return f"{text!r} is empty, has edge spaces or characters outside the camera's Latin font"
    width = sum(widths[ord(c) - 32] for c in text)
    return f"{text!r} is {width} units wide, limit {limit}" if width > limit else None


def menu_problems(tables: list[dict], widths: list[int]) -> list[str]:
    """tables: output of tools.trace_menu_text.trace. Stock rows are left alone."""
    found = {}
    def look(table, key, field, option=False):
        if "text" in field:
            problem = text_problem(field["text"], text_limit(table, key, option), widths)
            if problem:
                found.setdefault(problem, table)
    for table in tables:
        for row in table["rows"]:
            if row["state"] not in ("changed", "added"):
                continue
            for key, field in row["fields"].items():
                look(table["name"], key, field)
            if row["state"] == "added":
                for option in row.get("options", {}).get("rows", ()):
                    for key, field in option["fields"].items():
                        look(table["name"], key, field, True)
    return [f"{table}: {problem}" for problem, table in found.items()]


class _AnyIcon(dict):
    """The check reads text only, so every icon number is accepted."""
    def __bool__(self):
        return True

    def __contains__(self, key):
        return int(key, 16) >= 0xFF000000

    def __getitem__(self, key):
        return dict(size=None)


def check(src: Path, ram: bytes, menu_elf: Path, menu, widths: list[int]) -> str:
    """menu is None in a test build, whose extra rows name checks and not settings."""
    from packer.menu_builder import Elf32Image
    from tools.trace_menu_text import trace
    problems = source_problems(src)
    if menu is not None:
        problems += menu_problems(trace(ram, Elf32Image(menu_elf), menu, set(), _AnyIcon()), widths)
    if problems:
        raise ValueError("Interface rules (docs/DESIGN_SYSTEM.md):\n  " + "\n  ".join(problems))
    return ("menu text fits, " if menu is not None else "") + "overlay colours and letters follow the design rules"
