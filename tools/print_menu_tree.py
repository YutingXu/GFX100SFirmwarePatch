"""Print the menus of a build as the camera shows them, stock and added rows together.

python3 -B -m tools.print_menu_tree DAT --memory still.ram --memory movie.ram --output tree.md

Each memory file is a dump of the running camera, real or emulated, with the menu open. Every table,
label, current value and grey-out answer is read from it: the firmware's own functions at 0x02170F44
and 0x021697E4 give the last two. On a camera with factory settings the current value is the default.
Contains stock firmware text. Keep the output out of public releases.
SPDX-License-Identifier: GPL-2.0-only
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import struct

from packer.dat_unpack import load_ram_from_dat
from tools import trace_menu_text as T

PRED, GET = 0x02170F44, 0x021697E4
CP_REG = 139  # UC_ARM_REG_CP_REG
STATE = {0: "", 1: "greyed", 2: "greyed", 3: "hidden"}
SIDES = {
    "still": (("SHOOTING MENU, STILLS", 0x1555040),),
    "movie": (("SHOOTING MENU, MOVIES", 0x151A2B0),),
}
EXTRA = {
    "still": (("PLAYBACK MENU", 0x1526010), ("DRIVE BUTTON", 0x15012C8), ("DRIVE MODE IN THE MENU", 0x14FB668), ("Q MENU", 0x1527398),
              ("ITEMS OFFERED FOR MY MENU", 0x151D858)),
    "movie": (("Q MENU, MOVIES", 0x1527398),),
}
ARENA = range(0x860000, 0x880000)
MAX_DEPTH = 4


class Image:
    def __init__(self, data: bytes, stock: bytes, bank: bytes):
        from tests.arm_guest import E
        self.data, self.stock, self.bank = data, stock, bank
        self.cpu = E()
        for at in range(0, len(data), 1 << 24):
            self.cpu.w(at, data[at:at + (1 << 24)])
        self.mmu_on()

    def mmu_on(self) -> None:
        """Flat 1 MiB sections of normal memory. The firmware stores to unaligned addresses."""
        import ctypes as C
        from tests.arm_guest import L
        cpu, at = self.cpu, 0x7F10000
        cpu.w(at, struct.pack("<4096I", *(i << 20 | 0x1C0E for i in range(4096))))
        for crn, value in ((2, at), (3, 0xFFFFFFFF), (1, 0x00C50879)):
            reg = struct.pack("<7I4xQ", 15, 0, 0, crn, 0, 0, 0, value)
            cpu.ck(L.uc_reg_write(cpu.u, CP_REG, C.create_string_buffer(reg, len(reg))))

    def ask(self, function: int, *args: int):
        try:
            return self.cpu.call(function, *args)
        except RuntimeError as error:
            return f"no answer ({error})"

    def text(self, word: int) -> str:
        if not word:
            return ""
        if word in ARENA:
            return self.data[word:self.data.index(0, word)].decode("ascii")
        if word <= T.MESSAGE_LIMIT:
            try:
                lines = T.message(self.bank, self.stock, word)["lines"]
            except ValueError:
                return f"[message {word:#x}]"
            text = " ".join(line["text"].strip() for line in lines)
            # U+E120.. repeats ASCII in the fixed face. Other private characters are drawn symbols.
            text = "".join(chr(ord(c) - 0xE100) if 0xE120 <= ord(c) < 0xE17F else c for c in text)
            return "".join(c if not 0xE000 <= ord(c) < 0xF900 else "\N{WHITE SQUARE}" for c in text).strip()
        if word >= 0xFF000000:
            return f"[icon {word & 0xFFFF:03x}]"
        end = self.data.find(0, word, word + 40)
        plain = self.data[word:end] if 0 < end else b""
        return plain.decode("ascii").strip() if plain and all(32 <= c < 127 for c in plain) else f"[{word:#x}]"

    def table(self, address: int):
        header = self.data[address:address + 32]
        fields = T.HEADER.unpack(header)
        return fields, T.rows(self.data, header)


def label(image: Image, kind: int, words) -> tuple[str, str]:
    """The row's own name, then the shorter form shown in the value column."""
    order = {0: (2, 1), 8: (2, 1), 3: (2, 3, 1), 4: (3, 2, 1), 13: (4, 3, 1), 11: (2, 1)}.get(kind, (2, 1, 3, 4, 0))
    seen = [image.text(words[i]) for i in order if words[i]]
    texts = [t for t in seen if t and not t.startswith("[icon")] or seen or [""]
    short = image.text(words[1]) if kind in (0, 8) and words[1] and words[2] else ""
    return texts[0], short if short != texts[0] else ""


def walk(image: Image, address: int, depth: int = 0, seen=()) -> list[dict]:
    (_, kind, group, _, per_page, _, _, _, _, _), rows = image.table(address)
    current = image.ask(GET, group)
    stock_values = set()
    if 0x01400000 <= address < len(image.stock):
        header = image.stock[address:address + 32]
        try:
            stock_values = {v for v, _, _ in T.rows(image.stock, header)}
        except (ValueError, struct.error):
            pass
    out = []
    for index, (value, child, words) in enumerate(rows):
        name, short = label(image, kind, words)
        state = image.ask(PRED, group, value)
        item = dict(index=index, page=index // per_page + 1, value=value, group=group, name=name, short=short,
                    header=image.text(words[0]), added=address in ARENA or value not in stock_values,
                    state=STATE.get(state, str(state)), current=current == value, kind=kind, address=address)
        if child and child not in seen and depth < MAX_DEPTH and 0 < child < len(image.data):
            try:
                item["options"] = walk(image, child, depth + 1, (*seen, address))
            except (ValueError, struct.error, OverflowError) as error:
                item["error"] = str(error)
        out.append(item)
    return out


def render(items: list[dict], depth: int, lines: list[str]) -> None:
    pages = {r["page"] for r in items}
    page = 0
    for r in items:
        if depth == 1 and len(pages) > 1 and r["page"] != page:
            page = r["page"]
            lines.append(f"\n*Page {page} of {len(pages)}*\n")
        options = r.get("options", ())
        leaf = options and not any(o.get("options") for o in options) and len(options) < 24
        mark = "**NEW** " if r["added"] and depth else ""
        note = f" ({r['state']})" if r["state"] else ""
        text = f"{r['name'] or '(no text)'}{note}"
        if leaf:
            shown = []
            for o in options:
                name = o["name"] + (f" `{o['short']}`" if o["short"] and not o["short"].startswith("[") else "")
                name = f"**{name}**" if o["current"] else name
                name = f"_new:_ {name}" if o["added"] and not r["added"] else name
                shown.append(name + (f" ({o['state']})" if o["state"] else ""))
            text += ": " + " / ".join(shown)
        long = len(options) >= 24 and not any(o["added"] or o.get("options") for o in options)
        if long:
            text += f": {len(options)} stock choices"
        lines.append("  " * max(depth - 1, 0) + f"- {mark}{text}")
        if options and not leaf and not long:
            render(options, depth + 1, lines)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("dat", type=Path)
    parser.add_argument("--memory", type=Path, action="append", required=True, help="Dump named *still* or *movie*.")
    parser.add_argument("--output", type=Path, required=True, help="Markdown file. A .json with the same data goes beside it.")
    args = parser.parse_args()
    dat, stock, _ = load_ram_from_dat(args.dat)
    bank = dat[T.FIRST_BANK + T.BANK_SIZE:T.FIRST_BANK + 2 * T.BANK_SIZE]
    report, lines = {}, ["# Menu tree", "", "Bold: factory setting. NEW and _new:_ mark what the mod adds."]
    for path in args.memory:
        side = "movie" if "movie" in path.name else "still"
        image = Image(path.read_bytes(), stock, bank)
        for title, root in SIDES[side] + EXTRA[side]:
            fields = image.table(root)[0]
            tree = walk(image, root)
            report[title] = tree
            lines += ["", f"## {title}"]
            if root in (0x1555040, 0x151A2B0, 0x1526010):
                for tab in tree:
                    rows = tab.get("options", [])
                    lines += ["", f"### {rows[0]['header'] if rows and rows[0]['header'] else 'MY MENU'}", ""]
                    render(rows, 1, lines)
            else:
                lines.append("")
                render(tree, 1, lines)
    args.output.write_text("\n".join(lines) + "\n", encoding="utf-8")
    args.output.with_suffix(".json").write_text(json.dumps(report, ensure_ascii=False, indent=1), encoding="utf-8")
    print(args.output, len(lines), "lines")


if __name__ == "__main__":
    main()
