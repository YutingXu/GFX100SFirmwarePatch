"""Walk the finished subject lists of a kit the way the camera does.

The camera stores every row the cursor passes. The subject modes are refused while OFF is stored, so OFF must not lie
between them and FACE DETECTION ON. Usage: replay_subject_order.py STOCK_RAM KIT. SPDX-License-Identifier: GPL-2.0-only
"""
import hashlib
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from packer import menu_builder as mb

TABLES = {"still page": 0x01533060, "still My Menu": 0x01533080, "still Q and Fn": 0x0150DE68,
          "movie page": 0x01533020, "movie My Menu": 0x01533040, "movie Q and Fn": 0x0150DE48}
ON, OFF, HUMAN, BIRD, ANIMAL, VEHICLE = 0, 1, 0x22, 0x23, 0x24, 0x25
SUBJECTS = {HUMAN, BIRD, ANIMAL, VEHICLE}


def read_lists(ram, kit):
    """The packed menu data and the packed table addresses, both taken from the kit itself."""
    m = json.loads((kit/"manifest.json").read_text())
    region = next(x for x in m["regions"] if int(x["address"], 16) == mb.MENU_ARENA_BASE)
    boot = (kit/"ffboot.bin").read_bytes(); start = boot.index(b"HYB2")
    count, table = struct.unpack_from("<24I", boot, start)[5], struct.unpack_from("<24I", boot, start)[17]
    arena = bytearray(region["size"])                             # the packed runs, put where the camera puts them
    for i in range(count):
        addr, size, off = struct.unpack_from("<3I", boot, start + table + 12*i); pos = addr - mb.MENU_ARENA_BASE
        if 0 <= pos < len(arena): arena[pos:pos + size] = boot[start + off:start + off + size]
    arena = bytes(arena[:region["size"]])
    assert hashlib.sha256(arena).hexdigest() == region["sha256"], "the menu data in ffboot.bin is not the manifest's"
    edits = {int(p["address"], 16): int(p["new"], 16) for p in m["words"]}

    def words(a, n):
        off = a - mb.MENU_ARENA_BASE
        return struct.unpack_from(f"<{n}I", arena if 0 <= off < len(arena) else ram, off if 0 <= off < len(arena) else a)
    out = {}
    for name, t in TABLES.items():
        old_e, old_p = struct.unpack_from("<2I", ram, t + 0x14)
        ent, prp = edits.get(t + 0x14, old_e), edits.get(t + 0x18, old_p)
        rows = []
        while words(ent + 8*len(rows), 1)[0] != mb.FUJI_MENU_SENTINEL_VAL:
            i = len(rows)
            rows.append((words(ent + 8*i, 2), words(prp + 48*i, 12)))
            assert len(rows) < 16, name
        stock = {ram_w[0]: struct.unpack_from("<12I", ram, old_p + 48*i)
                 for i in range(2) for ram_w in [struct.unpack_from("<2I", ram, old_e + 8*i)]}
        out[name] = rows, stock
    return out


class Camera:
    """Cursor, stock's face setting and our choice, as measured with stock's own tasks: a refused row keeps the old
    choice, and choosing HUMAN / EYE does not switch face detection on."""
    def __init__(self, order, stored):
        self.order, self.faces, self.subject, self.row = order, stored != OFF, stored if stored in SUBJECTS else None, order.index(stored)

    def works(self, goal):
        return (self.faces, self.subject) == (goal != OFF, goal if goal in SUBJECTS else None)

    def key(self, step):
        self.row = (self.row + step) % len(self.order); v = self.order[self.row]
        if v in (ON, OFF): self.faces, self.subject = v == ON, None
        elif self.faces or v == HUMAN: self.subject = v


def walk(order):
    """Returns the rows that cannot be reached, with the way tried."""
    lost = []
    for goal in order:                                             # down from the first row
        c = Camera(order, ON)
        while c.order[c.row] != goal: c.key(+1)
        if not c.works(goal): lost.append((hex(goal), "down"))
    c = Camera(order, ON); c.key(-1); c.key(+1)                    # up over the end and back
    if not c.works(ON): lost.append(("face detection on", "back from the end"))
    while c.order[c.row] != BIRD: c.key(+1)
    if not c.works(BIRD): lost.append((hex(BIRD), "after the end was passed"))
    for goal in order:                                             # the list opens on OFF
        c = Camera(order, OFF)
        for _ in range(2*len(order)):
            if c.order[c.row] == goal: break
            c.key(+1)
        if not c.works(goal): lost.append((hex(goal), "down from OFF"))
    c = Camera(order, order[-2])                                   # back up to the first row
    while c.row:
        c.key(-1)
        if not c.works(c.order[c.row]): lost.append((hex(c.order[c.row]), "up"))
    return lost


def main():
    ram, kit = Path(sys.argv[1]).read_bytes(), Path(sys.argv[2])
    want = [ON, HUMAN, ANIMAL, BIRD, VEHICLE, OFF]; bad = 0
    old = [ON, OFF, HUMAN, ANIMAL, BIRD, VEHICLE]
    assert {x[0] for x in walk(old)} >= {hex(v) for v in SUBJECTS}, "the walk must fail with the old order"
    for name, (rows, stock) in read_lists(ram, kit).items():
        order = [e[0] for e, _ in rows]; lost = walk(order) if set(order) == set(want) else ["rows missing"]
        text = all(p[1:] == stock[e[0]][1:] for e, p in rows if e[0] in stock)       # text and help move with the row
        ok = order == want and text and not lost; bad += not ok
        print("PASS" if ok else "FAIL", name, [hex(v) for v in order], "own text" if text else "WRONG TEXT", "not reachable:" if lost else "", lost or "")
    return bad


if __name__ == "__main__":
    sys.exit(1 if main() else 0)
