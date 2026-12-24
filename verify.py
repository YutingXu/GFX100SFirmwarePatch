#!/usr/bin/env python3
"""Independent verifier for GFX100SFirmwarePatch outputs, ELFs, inputs, and repo hygiene.

SPDX-License-Identifier: GPL-2.0-only

Intentionally imports ZERO modules from ``packer/``, ``patch.py``, or ``features.py``.
Uses only the Python 3.10+ standard library (plus auto-discovered ``llvm-objdump``
when auditing an ARMv7 ELF).
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
from typing import List, Optional, Tuple
import zlib

# Independent reference constants for GFX100S 2.13 RAM-only HYB2 images.
EXPECTED_DAT_BYTES = 50_197_040
EXPECTED_DAT_SHA256 = "ea997915ac5accc79699392b47909bb29506f66ec8d571e5804dd1fb0408fd12"

HYB2_OFFSET = 0x0004_0000
HYB2_MAGIC = 0x3242_5948  # "HYB2"
HYB2_HDR_SIZE = 0x60
HYB2_META_MAX = 0x0001_F000
# XP4 FFINIT template at 0x4000, load configuration at template offset 0x780.
FFINIT_CONFIG = 0x4780
SLOT_CAP_BYTES = 0x0008_0000
SLOT_A_BASE = 0x00E8_0000
SLOT_B_BASE = 0x00F8_0000
ROOM_BASES = (0x00DA_0000, 0x00DE_0000)
ROOM_CAP_BYTES = 0x0004_0000
ROOM_SHARED = (0x00F0_0000, 0x0002_0000)

ID_CHECKS: Tuple[Tuple[str, int, int, str], ...] = (
    ("cfg_read_byte", 0x0129_D2D8, 36, "fd4cb46daf766b1ad67d16bc74fae342c928c0fd6a5acec5bae9118f6f037ed1"),
    ("firmware_id_block", 0x0235_7010, 180, "31c1701425c61d6fdd01165ca253f19a63f4791e079c3291d7240c09fb1e14fd"),
)

FORBIDDEN_RANGES: Tuple[Tuple[str, int, int], ...] = (
    ("bkup_nvram_shadow", 0x01C7_339C, 0x01C7_BFEC),
    ("bkup_undo_buffer", 0x0186_A0A0, 0x0186_E6C8),
    ("ab_staging_window", 0x0089_0000, 0x0089_8000),
    ("nor_flash_aperture", 0xF000_0000, 0xF800_0000),
    ("soc_mmio_space", 0xFF00_0000, 0xFFFF_FFFF),
)

_D16_31_RE = re.compile(r"\b(d1[6-9]|d2[0-9]|d3[01]|q[89]|q1[0-5])\b", re.IGNORECASE)
_SKIP_DATA_SECS = frozenset(
    {"gfx_pro_tramp_aapcs_table", "gfx_pro_tramp_hil_exec", "gfx_pro_tramp_zclob_table"}
)

_BLOCKED_EXTS = {".dat", ".elf", ".img", ".raf", ".mov", ".mp4", ".dng", ".dmp"}
_LOCAL_PATH_RE = re.compile(r"(?:/Users/|/home/)[A-Za-z0-9._-]+/")
_BRAND_TERMS = (
    "nik" "on",
    "so" "ny",
    "ar" "ri",
    "can" "on",
    "lei" "ca",
    "hassel" "blad",
    "om-" "1",
    "ri" "coh",
    "davin" "ci",
    "premi" "ere",
    "tenta" "cle",
    "nostalgic " "neg",
    "fuji-x-" "weekly",
    "cinema" "dng",
    "f-log" "2",
)
_BRAND_RE = re.compile(r"\b(?:" + "|".join(re.escape(t) for t in _BRAND_TERMS) + r")\b", re.I)
_SCAN_SUFFIXES = {".c", ".h", ".S", ".py", ".md", ".txt", ".json"}
_SKIP_BRAND_FILES = {"NOTICE.md", "CHANGELOG.md", ".githooks/pre-commit"}


def _sha256(data: bytes | memoryview) -> str:
    return hashlib.sha256(data).hexdigest()


def _crc32(data: bytes | memoryview) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def _u32(buf: bytes, off: int) -> int:
    return struct.unpack_from("<I", buf, off)[0]


def _check_addr_safe(addr: int, label: str, errors: List[str]) -> None:
    for id_name, start, size, _sha in ID_CHECKS:
        if start <= addr < start + size:
            errors.append(f"{label} @ 0x{addr:08x} overlaps identity check '{id_name}'")
    for reg_name, start, end in FORBIDDEN_RANGES:
        if start <= addr < end:
            errors.append(f"{label} @ 0x{addr:08x} overlaps forbidden region '{reg_name}'")


def verify_dat(dat_path: Path) -> Tuple[List[str], str]:
    errors: List[str] = []
    if not dat_path.is_file():
        return [f"DAT file not found: {dat_path}"], ""
    raw = dat_path.read_bytes()
    if len(raw) != EXPECTED_DAT_BYTES:
        errors.append(f"DAT size mismatch: got {len(raw):,} B, expected {EXPECTED_DAT_BYTES:,} B")
    digest = _sha256(raw)
    if digest != EXPECTED_DAT_SHA256:
        errors.append(f"DAT SHA-256 mismatch: got {digest}, expected {EXPECTED_DAT_SHA256}")
    return errors, f"DAT OK: {dat_path.name} ({len(raw):,} B, sha256={digest[:16]}...)"


def hyb2_slots(payload: bytes) -> tuple[bytes, bytes]:
    """Replay the two slot copies and any subsequent B regions from HYB2."""
    return hyb2_images(payload)[:2]


def hyb2_images(payload: bytes) -> tuple[bytes, bytes, bytes, bytes]:
    """Slot A, slot B, room A and room B as the camera has them after HYB2."""
    if len(payload) < HYB2_HDR_SIZE:
        raise ValueError("Truncated HYB2 header")
    hdr = struct.unpack_from("<24I", payload)
    meta, count, regions = hdr[3], hdr[5], hdr[17]
    a, size_a, b, size_b = hdr[6:10]
    if not HYB2_HDR_SIZE <= meta <= min(HYB2_META_MAX, len(payload)):
        raise ValueError("Invalid HYB2 metadata size")
    if (a | b | size_a | size_b) & 3 or max(size_a, size_b) > SLOT_CAP_BYTES:
        raise ValueError("Invalid HYB2 slot alignment or size")
    shared = a == b and size_a != 0
    if (a != meta or b != (a if shared else a + size_a)
            or (shared and size_a != size_b)
            or (b + size_b != len(payload) if not hdr[21] else b + size_b > len(payload))):
        raise ValueError("Invalid HYB2 slot layout")
    table_end = regions + count * 12
    if regions < HYB2_HDR_SIZE or regions & 3 or table_end > meta:
        raise ValueError("HYB2 region table exceeds metadata")
    slot_b = bytearray(payload[b:b + size_b])
    rooms = _hyb2_rooms(payload, hdr, slot_b, b + size_b, shared)
    last = SLOT_B_BASE
    for i in range(count):
        addr, size, off = struct.unpack_from("<III", payload, regions + i * 12)
        if (addr | size | off) & 3 or off < table_end or off + size > meta:
            raise ValueError(f"Invalid HYB2 region[{i}] source or alignment")
        if 0x0086_0000 <= addr <= addr + size <= 0x008A_0000:
            continue
        if not shared or not size or addr < last or addr + size > SLOT_B_BASE + size_b:
            raise ValueError(f"HYB2 region[{i}] outside mod RAM or invalid slot B run")
        pos = addr - SLOT_B_BASE
        slot_b[pos:pos + size] = payload[off:off + size]
        last = addr + size
    return payload[a:a + size_a], bytes(slot_b), *rooms


def _hyb2_rooms(payload: bytes, hdr: tuple[int, ...], slot_b: bytearray, start: int,
                shared: bool) -> tuple[bytes, bytes]:
    """Replay the room copy list and test it against the room check list."""
    copies, n_copies, checks, n_checks = hdr[20:24]
    if not any(hdr[20:24]):
        return b"", b""
    if n_checks != 2 or checks & 3 or checks < HYB2_HDR_SIZE or checks + 32 > hdr[3]:
        raise ValueError("Invalid HYB2 room check list")
    if copies & 3 or copies < start or copies + 12 * n_copies != len(payload) or n_copies < 2:
        raise ValueError("Invalid HYB2 room copy list")
    rows = [struct.unpack_from("<4I", payload, checks + 16 * i) for i in range(2)]
    if any(r[0] != base or r[1] & 3 or not 0 < r[1] <= ROOM_CAP_BYTES
           for r, base in zip(rows, ROOM_BASES)):
        raise ValueError("Invalid HYB2 room address or size")
    spans = [(ROOM_BASES[i], bytearray(rows[i][1])) for i in range(2)]
    if shared:
        spans.append((SLOT_B_BASE, slot_b))
    written = [0, 0]
    for i in range(n_copies):
        src, dst, size = struct.unpack_from("<3I", payload, copies + 12 * i)
        if (src | dst | size) & 3 or not size or src < start or src + size > copies:
            raise ValueError(f"Invalid HYB2 room copy[{i}]")
        for j, (base, data) in enumerate(spans):
            if base <= dst and dst + size <= base + len(data):
                data[dst - base:dst - base + size] = payload[src:src + size]
                if j < 2 and dst == base and size == len(data):
                    written[j] = 1
                break
        else:
            raise ValueError(f"HYB2 room copy[{i}] outside its room or slot B")
    if written != [1, 1]:
        raise ValueError("HYB2 room copies leave a gap")
    for (base, size, want_a, want_b), (_, data) in zip(rows, spans):
        a = b = 0xFFFF_FFFF
        for (w,) in struct.iter_unpack("<I", data):
            a = (a + w) & 0xFFFF_FFFF
            b = (b + a) & 0xFFFF_FFFF
        if (a, b) != (want_a, want_b):
            raise ValueError(f"HYB2 room at {base:#x} does not match its check list")
    zeros = [struct.unpack_from("<2I", payload, hdr[19] + 8 * i) for i in range(hdr[18])]
    tails = [(base + size, ROOM_CAP_BYTES - size) for base, size, *_ in rows if size < ROOM_CAP_BYTES]
    if any(span not in zeros for span in (*tails, ROOM_SHARED)):
        raise ValueError("HYB2 leaves room working memory uncleared")
    return bytes(spans[0][1]), bytes(spans[1][1])


def verify_card_dir(card_dir: Path) -> Tuple[List[str], List[str]]:
    errors: List[str] = []
    notes: List[str] = []
    ffinit_p = card_dir / "ffinit.bin"
    ffboot_p = card_dir / "ffboot.bin"
    if not ffinit_p.is_file():
        errors.append(f"missing {ffinit_p}")
    if not ffboot_p.is_file():
        errors.append(f"missing {ffboot_p}")
    if errors:
        return errors, notes

    ffinit = ffinit_p.read_bytes()
    ffboot = ffboot_p.read_bytes()
    if len(ffinit) < FFINIT_CONFIG + 12:
        errors.append(f"ffinit.bin unexpectedly small: {len(ffinit)} B")
    elif struct.unpack_from("<II", ffinit, FFINIT_CONFIG + 4) != (len(ffboot), _crc32(ffboot)):
        errors.append("ffinit.bin expects a different ffboot.bin length or CRC-32")
    if len(ffboot) < HYB2_OFFSET + HYB2_HDR_SIZE:
        errors.append(f"ffboot.bin unexpectedly small: {len(ffboot)} B")
        return errors, notes

    payload = ffboot[HYB2_OFFSET:]
    magic, total, hdr_crc, meta_bytes, n_patches, n_regions, slot_a_off, slot_a_sz, slot_b_off, slot_b_sz = (
        struct.unpack_from("<10I", payload, 0)
    )
    id1_addr, id1_sz, id1_off, id2_addr, id2_sz, id2_off, patches_off, regions_off, n_zeros, zeros_off = (
        struct.unpack_from("<10I", payload, 0x28)
    )

    if magic != HYB2_MAGIC:
        errors.append(f"HYB2 bad magic: 0x{magic:08x} (expected 0x{HYB2_MAGIC:08x})")
    if total != len(payload):
        errors.append(f"HYB2 length mismatch: header={total}, actual={len(payload)}")
    calc_crc = _crc32(memoryview(payload)[0x0C:])
    if hdr_crc != calc_crc:
        errors.append(f"HYB2 CRC-32 mismatch: header=0x{hdr_crc:08x}, calc=0x{calc_crc:08x}")
    slots = None
    try:
        slots = hyb2_images(payload)
    except ValueError as exc:
        errors.append(str(exc))

    # Verify embedded identity check blocks.
    expected_ids = [(id1_addr, id1_sz, id1_off), (id2_addr, id2_sz, id2_off)]
    for (label, exp_addr, exp_sz, exp_sha), (got_addr, got_sz, got_off) in zip(ID_CHECKS, expected_ids):
        if got_addr != exp_addr or got_sz != exp_sz:
            errors.append(
                f"identity '{label}' mismatch: header=(0x{got_addr:08x},{got_sz}), "
                f"expected=(0x{exp_addr:08x},{exp_sz})"
            )
        elif got_off + got_sz > len(payload):
            errors.append(f"identity '{label}' out of bounds")
        else:
            got_sha = _sha256(memoryview(payload)[got_off : got_off + got_sz])
            if got_sha != exp_sha:
                errors.append(f"identity '{label}' SHA-256 mismatch: got {got_sha}")

    # Verify every patch word offset, bounds, and safety (0 BKUP, 0 identity, 0 NOR/MMIO).
    if patches_off + n_patches * 12 > min(meta_bytes, len(payload)):
        errors.append("HYB2 patch table exceeds metadata bounds")
    else:
        for i in range(n_patches):
            p_addr, _p_old, _p_new = struct.unpack_from("<3I", payload, patches_off + i * 12)
            _check_addr_safe(p_addr, f"HYB2 patch[{i}]", errors)

    if zeros_off + n_zeros * 8 > min(meta_bytes, len(payload)):
        errors.append("HYB2 zero table exceeds metadata bounds")

    # Optional manifest cross-check if present in output folder.
    manifest_p = card_dir / "manifest.json"
    if manifest_p.is_file():
        try:
            manifest = json.loads(manifest_p.read_text(encoding="utf-8"))
        except json.JSONDecodeError as exc:
            errors.append(f"manifest.json invalid JSON: {exc}")
        else:
            if manifest.get("flash_writes", 1) != 0:
                errors.append("manifest.json flash_writes is not 0")
            if manifest.get("bkup_writes", 0) != 0:
                errors.append("manifest.json bkup_writes is not 0")
            if slots is not None and isinstance(manifest.get("regions"), list):
                for base, data in zip((SLOT_A_BASE, SLOT_B_BASE, *ROOM_BASES), slots):
                    if not data and base in ROOM_BASES:
                        continue
                    entries = [r for r in manifest["regions"]
                               if isinstance(r, dict) and r.get("address") == hex(base)]
                    if (len(entries) != 1 or entries[0].get("size") != len(data)
                            or entries[0].get("sha256") != _sha256(data)):
                        errors.append(f"Reconstructed slot at {base:#x} differs from manifest.json")
            sd_art = manifest.get("sd_artifacts")
            if isinstance(sd_art, dict):
                for fname, raw in (("ffinit", ffinit), ("ffboot", ffboot)):
                    meta = sd_art.get(fname)
                    if isinstance(meta, dict):
                        if meta.get("sha256") and meta["sha256"] != _sha256(raw):
                            errors.append(f"manifest.json {fname} SHA-256 mismatch")
                        if meta.get("crc32") and meta["crc32"].lower() != f"0x{_crc32(raw):08x}":
                            errors.append(f"manifest.json {fname} CRC-32 mismatch")

    notes.append(
        f"HYB2 OK: ffinit={len(ffinit):,} B (crc=0x{_crc32(ffinit):08x}), "
        f"ffboot={len(ffboot):,} B (crc=0x{_crc32(ffboot):08x}), "
        f"patches={n_patches}, regions={n_regions}, slot_a={slot_a_sz:,} B, slot_b={slot_b_sz:,} B, "
        + (f"room_a={len(slots[2]):,} B, room_b={len(slots[3]):,} B, " if slots and slots[2] else "")
        + "flash_writes=0, bkup_writes=0"
    )
    return errors, notes


def _find_objdump(toolchain_dir: Optional[Path]) -> Optional[str]:
    candidates: List[Path] = []
    if toolchain_dir is not None:
        candidates.extend([toolchain_dir / "llvm-objdump", toolchain_dir / "bin" / "llvm-objdump"])
    for c in candidates:
        if c.is_file():
            return str(c)
    found = shutil.which("llvm-objdump")
    if found:
        return found
    rustup_root = Path.home() / ".rustup" / "toolchains"
    if rustup_root.is_dir():
        for p in sorted(rustup_root.glob("*/lib/rustlib/*/bin/llvm-objdump"), reverse=True):
            if p.is_file():
                return str(p)
    return None


def verify_elf(elf_path: Path, toolchain_dir: Optional[Path]) -> Tuple[List[str], str]:
    errors: List[str] = []
    if not elf_path.is_file():
        return [f"ELF not found: {elf_path}"], ""
    objdump = _find_objdump(toolchain_dir)
    if not objdump:
        return ["llvm-objdump not found; pass --toolchain-dir to audit ELF"], ""

    sym_txt = subprocess.check_output([objdump, "-t", str(elf_path)], text=True)
    for line in sym_txt.splitlines():
        if "*UND*" in line:
            errors.append(f"Undefined symbol in {elf_path.name}: {line}")
        if "__aeabi_uldivmod" in line or "__aeabi_ldivmod" in line:
            errors.append(f"64-bit EABI div leak in {elf_path.name}: {line}")

    dis = subprocess.check_output(
        [objdump, "-d", "--mcpu=cortex-a7", "--mattr=+neon", str(elf_path)], text=True
    )
    cur_fn = ""
    fns = set()
    for line in dis.splitlines():
        if line.endswith(">:"):
            cur_fn = line.split("<", 1)[1][:-2]
            fns.add(cur_fn)
            continue
        if "\t" not in line:
            continue
        parts = line.split("\t")
        head = parts[0].split(":", 1)
        if len(head) == 2:
            wstr = head[1].strip()
            if len(wstr) == 8:
                try:
                    w = int(wstr, 16)
                except ValueError:
                    w = 0
                if ((w >> 24) & 0xFF) in (0xF2, 0xF3, 0xF4):
                    errors.append(f"NEON opcode (0x{w:08x}) in {elf_path.name} <{cur_fn}>")
        if cur_fn not in _SKIP_DATA_SECS and len(parts) >= 2:
            m = _D16_31_RE.search(" ".join(parts[1:]))
            if m is not None:
                errors.append(f"D16..D31 register ({m.group(0)}) in {elf_path.name} <{cur_fn}>")

    return errors, (
        f"ELF OK: {elf_path.name} ({len(fns)} syms, 0 NEON, 0 D16..D31, 0 *UND*, 0 div64)"
    )


def scan_repo(repo_dir: Path) -> Tuple[List[str], str]:
    errors: List[str] = []
    scanned = 0
    for p in sorted(repo_dir.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(repo_dir).as_posix()
        if rel.startswith(".git/") or "__pycache__/" in rel or rel.startswith("build/"):
            continue
        suf = p.suffix.lower()
        if suf in _BLOCKED_EXTS:
            errors.append(f"blocked firmware/media extension: {rel}")
            continue
        if suf == ".bin" and not rel.startswith("packer/assets/"):
            errors.append(f"stray binary outside packer/assets/: {rel}")
            continue
        if p.suffix not in _SCAN_SUFFIXES:
            continue
        scanned += 1
        try:
            text = p.read_text(encoding="utf-8", errors="ignore")
        except OSError:
            continue
        for idx, line in enumerate(text.splitlines(), 1):
            if _LOCAL_PATH_RE.search(line):
                errors.append(f"hardcoded local path in {rel}:{idx}")
            if rel not in _SKIP_BRAND_FILES:
                m = _BRAND_RE.search(line)
                if m:
                    errors.append(f"blocked brand term '{m.group(0)}' in {rel}:{idx}")
    return errors, f"REPO HYGIENE OK: scanned {scanned} text files, 0 .DAT / 0 local paths / 0 brand terms"


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="Independent verifier for GFX100SFirmwarePatch.")
    p.add_argument("target", nargs="?", help="SD card output directory containing ffinit.bin and ffboot.bin.")
    p.add_argument("--card-dir", help="SD card output directory containing ffinit.bin and ffboot.bin.")
    p.add_argument("--dat", help="Verify an official FWUP0026.DAT input file.")
    p.add_argument("--elf", help="Audit an ARMv7 Cortex-A7 ELF for strict VFPv4-D16 compliance.")
    p.add_argument("--toolchain-dir", help="Optional LLVM bin directory for llvm-objdump.")
    p.add_argument("--scan-repo", help="Scan a repository tree for .DAT, stray binaries, paths, and brand terms.")
    return p


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    card = args.card_dir or args.target
    if not any((card, args.dat, args.elf, args.scan_repo)):
        parser.error("specify a card directory, --dat, --elf, or --scan-repo")

    all_errors: List[str] = []
    notes: List[str] = []
    tc_dir = Path(args.toolchain_dir).expanduser().resolve() if args.toolchain_dir else None

    if args.dat:
        errs, note = verify_dat(Path(args.dat).expanduser().resolve())
        all_errors.extend(errs)
        if not errs:
            notes.append(note)

    if card:
        errs, cnotes = verify_card_dir(Path(card).expanduser().resolve())
        all_errors.extend(errs)
        if not errs:
            notes.extend(cnotes)

    if args.elf:
        errs, note = verify_elf(Path(args.elf).expanduser().resolve(), tc_dir)
        all_errors.extend(errs)
        if not errs:
            notes.append(note)

    if args.scan_repo:
        errs, note = scan_repo(Path(args.scan_repo).expanduser().resolve())
        all_errors.extend(errs)
        if not errs:
            notes.append(note)

    for note in notes:
        print(f"[PASS] {note}")
    if all_errors:
        print(f"[FAIL] {len(all_errors)} verification error(s):", file=sys.stderr)
        for err in all_errors:
            print(f"  - {err}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
