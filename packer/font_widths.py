"""Read the letter widths of the camera's own Latin font from the user's firmware file."""
# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path

FONT_OFFSET = 0x2BA0000 + 0x274     # FONT_LATIN, stored without compression
TABLE, RECORDS = 0x45, 0xC04D       # 4-byte entries from U+0000: 24-bit record offset, flag
EM = 36                             # PRO_UI_EM, the size of stock menu text


def letter_widths(inverted_dat: bytes) -> list[int]:
    """Advance of U+0020..U+007E at 36 units, rounded as stock's layout routine does."""
    def u(offset, size):
        return int.from_bytes(inverted_dat[FONT_OFFSET + offset:FONT_OFFSET + offset + size], "little")
    if inverted_dat[FONT_OFFSET:FONT_OFFSET + 8] != b"FDL Font":
        raise ValueError("Latin font not found in the firmware")
    widths = []
    for ch in range(0x20, 0x7F):
        entry = u(TABLE + 4 * ch, 4)
        if entry >> 24 != 1:
            raise ValueError(f"No Latin glyph for {chr(ch)!r}")
        widths.append(-(-EM * u(RECORDS + (entry & 0xFFFFFF) + 2, 2) // 1000) + 2)
    if not all(3 <= w <= 2 * EM for w in widths):
        raise ValueError("Unexpected Latin letter width")
    return widths


def font_width_flags(inverted_dat: bytes, build_dir: Path) -> tuple[str, ...]:
    build_dir.mkdir(parents=True, exist_ok=True)
    header = build_dir.resolve() / "font_widths.generated.h"
    header.write_text("static const u8 font_widths[95] = {"
                      + ",".join(map(str, letter_widths(inverted_dat))) + "};\n", encoding="ascii")
    return "-DPRO_UI_FONT_WIDTHS", "-I" + str(header.parent)
