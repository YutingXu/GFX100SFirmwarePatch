"""Index the unmodified 2.13 recording tables without copying any rule bodies."""
# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import struct


def _rules(ram: bytes, table: int, groups: int):
    """Yield the stock order, including duplicate actions and conditions."""
    for group in range(groups + 1):
        flag, ptr = struct.unpack_from("<II", ram, table + 8 * group)
        if group == groups:
            if flag != 0xFFFFFFFF:
                raise ValueError("Missing recording group terminator")
            break
        if flag >= 67 or ptr & 3:
            raise ValueError(f"Invalid recording group {group}")
        for row in range(256):
            address = ptr + 12 * row
            if not 0x0273C360 <= address < 0x0273E010:
                raise ValueError(f"Invalid recording rule address {address:#x}")
            action, = struct.unpack_from("<I", ram, address)
            if action == 0xFFFFFFFF:
                break
            if action >= 241:
                raise ValueError(f"Invalid recording action {action}")
            yield action, flag, group, row
        else:
            raise ValueError(f"Unterminated recording group {group}")


def shutter_index_flags(ram: bytes, build_dir: Path) -> tuple[str, ...]:
    # A primary action suppresses an optional action independently of its
    # conditions. The subsequent merge needs every matching optional rule.
    primary = [0] * 241
    for action, flag, _, _ in _rules(ram, 0x0273C330, 5):
        if flag >= 5:
            raise ValueError(f"Invalid primary flag {flag}")
        primary[action] |= 1 << flag
    rows = [[] for _ in range(241)]
    for action, _, group, row in _rules(ram, 0x0273E010, 36):
        rows[action].append((group, row))
    offsets = [0]
    for group_rows in rows:
        offsets.append(offsets[-1] + len(group_rows))
    if offsets[-1] != 243:
        raise ValueError("Unexpected 2.13 recording rule count")
    build_dir.mkdir(parents=True, exist_ok=True)
    header = build_dir.resolve() / "shutter_index.generated.h"
    header.write_text(
        "static const uint8_t primary_mask[] = {" + ",".join(map(str, primary)) + "};\n"
        "static const uint8_t offsets[] = {" + ",".join(map(str, offsets)) + "};\n"
        "static const uint8_t references[][2] = {\n"
        + "".join(f"    {{{g},{r}}},\n" for entries in rows for g, r in entries) + "};\n",
        encoding="ascii",
    )
    return "-DPRO_SHUTTER_INDEX", "-I" + str(header.parent)
