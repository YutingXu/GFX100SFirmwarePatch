"""Validate optional build-time looks and emit immutable payload data.

SPDX-License-Identifier: GPL-2.0-only
"""

from __future__ import annotations

from array import array
import math
from pathlib import Path
import struct
import zlib


def _numbers(fields: list[str], count: int) -> tuple[float, ...]:
    if len(fields) != count:
        raise ValueError(f"expected {count} numeric fields")
    values = tuple(map(float, fields))
    if not all(map(math.isfinite, values)):
        raise ValueError("non-finite value")
    return values


def _axis(lo: float, hi: float, size: int, stride: int):
    """Map normalized camera inputs onto the file's declared input domain."""
    span = hi - lo
    if not math.isfinite(span) or span <= 0:
        raise ValueError("invalid input domain")
    for i in range(16):
        t = min(1.0, max(0.0, (i / 15 - lo) / span)) * (size - 1)
        start = min(int(t), size - 2)
        frac = t - start
        yield ((start * stride, 1 - frac), ((start + 1) * stride, frac))


def load_cube(path: Path) -> list[int]:
    """Trilinearly resample a red-fastest 3D .cube into 4096 XP4 RGB0 nodes."""
    size = 0
    samples = array("d")
    bounds = {"DOMAIN_MIN": (0.0,) * 3, "DOMAIN_MAX": (1.0,) * 3}
    seen = set()
    with path.open(encoding="utf-8-sig") as source:
        for line_no, line in enumerate(source, 1):
            fields = line.partition("#")[0].split()
            if not fields:
                continue
            key = fields[0].upper()
            try:
                if key in ("TITLE", "LUT_3D_SIZE", "DOMAIN_MIN", "DOMAIN_MAX", "LUT_3D_INPUT_RANGE"):
                    if samples or key in seen:
                        raise ValueError(f"late or duplicate {key}")
                    seen.add(key)
                    if key == "TITLE":
                        continue
                    if key == "LUT_3D_SIZE":
                        if len(fields) != 2 or not 2 <= int(fields[1]) <= 65:
                            raise ValueError("expected LUT_3D_SIZE in 2..65")
                        size = int(fields[1])
                    elif key == "LUT_3D_INPUT_RANGE":
                        if seen.intersection(bounds):
                            raise ValueError("conflicting input domains")
                        lo, hi = _numbers(fields[1:], 2)
                        bounds.update(DOMAIN_MIN=(lo,) * 3, DOMAIN_MAX=(hi,) * 3)
                    else:
                        if "LUT_3D_INPUT_RANGE" in seen:
                            raise ValueError("conflicting input domains")
                        bounds[key] = _numbers(fields[1:], 3)
                else:
                    if not size:
                        raise ValueError("expected LUT_3D_SIZE before RGB data")
                    if len(samples) >= 3 * size**3:
                        raise ValueError("too many RGB rows")
                    samples.extend(_numbers(fields, 3))
            except ValueError as exc:
                raise ValueError(f"{path}:{line_no}: {exc}") from exc
    if not size or len(samples) != 3 * size**3:
        raise ValueError(f"{path}: missing size or incomplete RGB data")

    axes = [list(_axis(lo, hi, size, stride)) for lo, hi, stride in
            zip(bounds["DOMAIN_MIN"], bounds["DOMAIN_MAX"], (3, 3 * size, 3 * size**2))]
    result = []
    for blue in axes[2]:
        for green in axes[1]:
            for red in axes[0]:
                rgb = [0.0, 0.0, 0.0]
                for b, wb in blue:
                    for g, wg in green:
                        for r, wr in red:
                            offset = b + g + r
                            weight = wb * wg * wr
                            for ch in range(3):
                                rgb[ch] += weight * samples[offset + ch]
                result.extend(int(4095 * min(1.0, max(0.0, v)) + 0.5) for v in rgb)
                result.append(0)
    return result


def load_flog(path: Path) -> bytes:
    """Check the FLOG v1 envelope and the same ranges as pro_log_parse_sd_profile."""
    with path.open("rb") as source:
        blob = source.read(2081)
    if len(blob) not in (88, 2080):
        raise ValueError(f"{path}: invalid FLOG length")
    magic, version, kind, length, crc, peak, grey, black, hcrc = struct.unpack_from(
        "<4sBB6xIIfHHI", blob
    )
    payload = blob[32:]
    if magic != b"FLOG" or version != 1 or kind not in (1, 2, 3):
        raise ValueError(f"{path}: unsupported FLOG header")
    if len(payload) != length or length != (56 if kind == 1 else 2048):
        raise ValueError(f"{path}: invalid FLOG payload length")
    if zlib.crc32(blob[:28]) != hcrc or zlib.crc32(payload) != crc:
        raise ValueError(f"{path}: FLOG CRC mismatch")
    if max(blob[6:9]) > 32:
        raise ValueError(f"{path}: FLOG color metadata outside firmware range")
    if not 0.125 <= peak <= 256 or max(grey, black) > 1023:
        raise ValueError(f"{path}: invalid FLOG scale or code")
    if kind == 1:
        *params, base = struct.unpack("<7f24xI", payload)
        if base > 2 or not all(map(math.isfinite, params)):
            raise ValueError(f"{path}: invalid FLOG parameters")
    elif max(struct.unpack("<1024H", payload)) > (1023 if kind == 2 else 4095):
        raise ValueError(f"{path}: FLOG sample out of range")
    return blob


def write_user_looks(path: Path, cube: Path | None, flog: Path | None,
                     *, compact_empty: bool = False) -> None:
    """Generate data definitions only after both inputs have passed validation."""
    nodes = load_cube(cube) if cube is not None else []
    profile = load_flog(flog) if flog is not None else b""

    def rows(data: list[int] | bytes) -> str:
        return ",\n".join(
            ", ".join(map(str, data[i:i + 16])) for i in range(0, len(data), 16)
        ) or "0"

    # Keep only a placeholder when absent. Readers check g_pro_user_cube_present first.
    # Playback tests put a present table once in the permanent arena, not in both slots.
    words = 16384 if nodes else 1
    placement = ('__attribute__((section(".pro_menu_tables")))\n'
                 if compact_empty and nodes else "")
    path.write_text(
        "#include <stdint.h>\n"
        f"const uint32_t g_pro_user_cube_present = {int(bool(nodes))};\n"
        f"{placement}"
        f"_Alignas(64) const uint16_t g_pro_user_cube[{words}] = {{\n"
        + rows(nodes) + "\n};\n"
        f"const uint32_t g_pro_user_flog_size = {len(profile)};\n"
        "const uint8_t g_pro_user_flog[2080] = {\n"
        + rows(profile) + "\n};\n",
        encoding="ascii",
    )
