#!/usr/bin/env python3
"""Pure-Python in-memory BYO-firmware unpacker for Fujifilm GFX100S 2.13.

SPDX-License-Identifier: GPL-2.0-only

``decompress_method4`` is adapted from ``decode_method4`` in fujimod
(github.com/justjake/fujimod, GPL-2.0-only, crates/firmware/src/lib.rs). Ported from
Rust to Python by Yuting Xu, December 2026. See NOTICE.md.

Strictly Python 3.10+ stdlib. Zero Fujifilm proprietary firmware bytes are
stored anywhere in this repository: users supply their own official
``FWUP0026.DAT`` (50,197,040 bytes, SHA-256 verified before unpacking).
"""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
from pathlib import Path
import struct

OFFICIAL_DAT_FILENAME = "FWUP0026.DAT"
OFFICIAL_DAT_BYTES = 50_197_040
OFFICIAL_DAT_SHA256 = (
    "ea997915ac5accc79699392b47909bb29506f66ec8d571e5804dd1fb0408fd12"
)
OFFICIAL_DAT_OFFSET = 0x274
OFFICIAL_DAT_XOR = 0xFF

GFX100S_RAM_SIZE = 0x0466_C000
METHOD4_PAGE_SIZE = 0x4000

ID_CHECK_1_ADDR = 0x0129_D2D8  # 19_518_168
ID_CHECK_1_SIZE = 36
ID_CHECK_1_SHA256 = (
    "fd4cb46daf766b1ad67d16bc74fae342c928c0fd6a5acec5bae9118f6f037ed1"
)

ID_CHECK_2_ADDR = 0x0235_7010  # 37_056_528
ID_CHECK_2_SIZE = 180
ID_CHECK_2_SHA256 = (
    "31c1701425c61d6fdd01165ca253f19a63f4791e079c3291d7240c09fb1e14fd"
)

IDENTITY_CHECKS: tuple[tuple[str, int, int, str], ...] = (
    ("cfg_read_byte", ID_CHECK_1_ADDR, ID_CHECK_1_SIZE, ID_CHECK_1_SHA256),
    ("firmware_id_block", ID_CHECK_2_ADDR, ID_CHECK_2_SIZE, ID_CHECK_2_SHA256),
)

# Verified GFX100S 2.13 section table at flash 0x140000 (RAM 0x00e20000):
# (name, ram_addr, dat_offset, packed_size, encoding, max_decoded_size)
GFX100S_213_REGIONS: tuple[tuple[str, int, int, int, str, int], ...] = (
    ("loader+sync",   0x0000_0000, 0x0002_0274, 0x0004_0000, "raw",     0x0004_0000),
    ("section table", 0x00E2_0000, 0x0014_0274, 0x0000_0400, "raw",     0x0000_0400),
    ("kernel0",       0x0004_0000, 0x0006_0274, 0x0001_B660, "raw",     0x0001_B660),
    ("resources1",    0x001E_0000, 0x0190_0274, 0x0036_0000, "method4", 0x0067_B8A8),
    ("resources2",    0x008E_0000, 0x01DC_0274, 0x000A_3EBD, "raw",     0x000A_3EBD),
    ("module3",       0x00E2_0400, 0x0016_0274, 0x0002_4980, "raw",     0x0002_4980),
    ("module4",       0x00F2_0400, 0x001E_0274, 0x0002_4980, "raw",     0x0002_4980),
    ("section5",      0x0102_1000, 0x0026_0274, 0x003C_0000, "method4", 0x0080_1000),
    ("section6",      0x01F2_8000, 0x0062_0274, 0x0054_0000, "method4", 0x009C_6000),
    ("overlays",      0x03BF_3000, 0x00B6_0274, 0x004C_0000, "method4", 0x00A7_9000),
)

GFX100S_213_BSS: tuple[tuple[str, int, int], ...] = (
    ("kernel0",  0x0005_B660, 0x0002_9EC0),
    ("module3",  0x00E4_4D80, 0x0003_8880),
    ("module4",  0x00F4_4D80, 0x0003_8880),
    ("section5", 0x0182_2000, 0x0070_6000),
    ("section6", 0x028E_E000, 0x0130_5000),
)


@dataclass(frozen=True)
class DatInfo:
    filename: str
    size: int
    sha256: str
    dat_offset: int
    xor_mask: int


def sha256_hex(data: bytes | bytearray | memoryview) -> str:
    return hashlib.sha256(data).hexdigest()


def invert_bytes(data: bytes) -> bytes:
    """Bitwise-invert (XOR 0xFF) update container bytes using a C-speed translate table."""
    tbl = bytes(range(255, -1, -1))
    return data.translate(tbl)


def read_and_verify_dat(dat_path: Path | str) -> tuple[bytes, DatInfo]:
    """Read, strictly verify, and bitwise-invert an official GFX100S 2.13 FWUP0026.DAT.

    Returns ``(inverted_bytes, DatInfo)`` purely in memory without writing any files.
    """
    path = Path(dat_path)
    if not path.is_file():
        raise ValueError(f"Firmware input is not a regular file: {path}")
    raw = path.read_bytes()
    if len(raw) != OFFICIAL_DAT_BYTES:
        raise ValueError(
            f"Unsupported firmware length: got {len(raw):,} bytes, expected "
            f"{OFFICIAL_DAT_FILENAME} ({OFFICIAL_DAT_BYTES:,} bytes)."
        )
    digest = sha256_hex(raw)
    if digest != OFFICIAL_DAT_SHA256:
        raise ValueError(
            f"Firmware SHA-256 mismatch: got {digest}, expected official "
            f"GFX100S 2.13 {OFFICIAL_DAT_SHA256}."
        )
    inverted = invert_bytes(raw)
    if not any(inverted[:16]):
        raise ValueError("Unexpected all-zero inverted DAT header.")
    return inverted, DatInfo(
        filename=path.name,
        size=len(raw),
        sha256=digest,
        dat_offset=OFFICIAL_DAT_OFFSET,
        xor_mask=OFFICIAL_DAT_XOR,
    )


def decompress_method4(source: bytes | memoryview) -> bytes:
    """Decode a Fujifilm method-4 LZ stream (pure Python stdlib, bounds-checked)."""
    if len(source) < 20:
        raise ValueError("Truncated method-4 header")
    unpacked, packed, pages, page_size, method = struct.unpack_from("<5I", source, 0)
    if page_size != METHOD4_PAGE_SIZE:
        raise ValueError(f"Unexpected method-4 page size: {page_size:#x}")
    if method != 4:
        raise ValueError(f"Unexpected compression method: {method}")
    if packed < 20 or packed > len(source):
        raise ValueError(f"Invalid method-4 packed size: {packed:#x} (avail {len(source):#x})")
    expected_pages = (packed + METHOD4_PAGE_SIZE - 1) // METHOD4_PAGE_SIZE
    if pages != expected_pages:
        raise ValueError(f"Method-4 page count mismatch: {pages} != {expected_pages}")
    body_len = packed - 20
    if unpacked > body_len * 15:
        raise ValueError(
            f"Method-4 declared size {unpacked:#x} exceeds maximum expansion {body_len * 15:#x}"
        )

    body = source[20:packed]
    if isinstance(body, memoryview):
        body = body.tobytes()
    out = bytearray()
    pos = 0
    while pos < body_len:
        cmd = body[pos]
        pos += 1
        if cmd < 0x80:
            count = cmd
            if count == 0 or pos + count > body_len:
                raise ValueError(f"Invalid method-4 literal at offset {pos + 19:#x}")
            if len(out) + count > unpacked:
                raise ValueError(f"Method-4 literal overflows declared size {unpacked:#x}")
            out += body[pos : pos + count]
            pos += count
        else:
            if pos >= body_len:
                raise ValueError(f"Truncated method-4 match at offset {pos + 19:#x}")
            second = body[pos]
            pos += 1
            distance = ((cmd & 0x7F) << 4) | (second >> 4)
            length = second & 0x0F
            if distance == 0 or distance > len(out) or length == 0:
                raise ValueError(
                    f"Invalid method-4 match at {pos + 18:#x}: dist={distance}, len={length}"
                )
            if len(out) + length > unpacked:
                raise ValueError(f"Method-4 match overflows declared size {unpacked:#x}")
            start = len(out) - distance
            if distance == 1:
                out += out[start : start + 1] * length
            elif distance >= length:
                out += out[start : start + length]
            else:
                end = len(out) + length
                while len(out) < end:
                    chunk = min(len(out) - start, end - len(out))
                    out += out[start : start + chunk]

    if len(out) != unpacked:
        raise ValueError(f"Method-4 decoded size mismatch: {len(out):#x} != {unpacked:#x}")
    return bytes(out)


def verify_identity_checks(ram: bytes | bytearray | memoryview) -> None:
    """Verify both immutable stock GFX100S 2.13 identity spans remain untouched."""
    for name, addr, size, expected in IDENTITY_CHECKS:
        if addr + size > len(ram):
            raise ValueError(f"RAM image too short for identity check '{name}'")
        actual = sha256_hex(ram[addr : addr + size])
        if actual != expected:
            raise ValueError(
                f"Identity check '{name}' at {addr:#010x} mismatch: {actual} != {expected}"
            )


def unpack_gfx100s_213_ram(inverted: bytes) -> bytearray:
    """Unpack the full 70.4 MiB GFX100S 2.13 runtime RAM image purely in memory."""
    if len(inverted) != OFFICIAL_DAT_BYTES:
        raise ValueError(
            f"Unexpected inverted DAT length: {len(inverted)} != {OFFICIAL_DAT_BYTES}"
        )
    mv = memoryview(inverted)
    ram = bytearray(GFX100S_RAM_SIZE)
    for name, ram_addr, dat_off, size, enc, max_dec in GFX100S_213_REGIONS:
        if dat_off + size > len(inverted):
            raise ValueError(f"Region '{name}' exceeds DAT length")
        if enc == "raw":
            decoded = inverted[dat_off : dat_off + size]
        elif enc == "method4":
            decoded = decompress_method4(mv[dat_off : dat_off + size])
        else:
            raise ValueError(f"Unknown encoding '{enc}' for region '{name}'")
        if not decoded or len(decoded) > max_dec:
            raise ValueError(
                f"Region '{name}' decoded size {len(decoded):#x} outside 1..={max_dec:#x}"
            )
        end = ram_addr + len(decoded)
        if end > len(ram):
            raise ValueError(f"Region '{name}' exceeds RAM bounds {len(ram):#x}")
        ram[ram_addr:end] = decoded
    verify_identity_checks(ram)
    return ram


def load_ram_from_dat(dat_path: Path | str) -> tuple[bytes, bytearray, DatInfo]:
    """Verify user-supplied FWUP0026.DAT and unpack GFX100S 2.13 RAM in memory."""
    inverted, info = read_and_verify_dat(dat_path)
    ram = unpack_gfx100s_213_ram(inverted)
    return inverted, ram, info
