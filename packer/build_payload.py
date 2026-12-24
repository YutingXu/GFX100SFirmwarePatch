"""
Standalone ARMv7 Cortex-A7 VFPv4-D16 Dual-Slot A/B Payload Builder.

Zero hardcoded user paths: discovers `clang`, `ld.lld`/`rust-lld`, `llvm-objcopy`,
and `llvm-objdump` via `--toolchain-dir`, `PATH`, and `rustc --print target-libdir`.
Enforces strict real-silicon gates on every object and both linked ELFs:
  - ZERO NEON (0xF2/F3/F4 opcodes)
  - ZERO D16..D31 / Q8..Q15 registers
  - ZERO undefined symbols (*UND*)
  - ZERO 64-bit EABI division leaks (__aeabi_uldivmod / __aeabi_ldivmod)
  - Symmetric <= 512 KiB A/B slot cap + exact A==B shared/immutable symbol parity

SPDX-License-Identifier: GPL-2.0-only
"""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
from pathlib import Path
import re
import shutil
import struct
import subprocess
from typing import Dict, Iterable, List, Sequence, Tuple

from packer import space

# Real-silicon locked A/B memory map (matches payload/src/pro_ab_slots.h)
DEFAULT_PAYLOAD_SRC_DIR = Path(__file__).resolve().parent.parent / "payload" / "src"
MENU_ARENA_ADDR = 0x00860000
MENU_ARENA_LIMIT = 0x00880000
FSIM_LUT_ADDR = 0x00880000
FSIM_LUT_LIMIT = 0x00890000
STAGING_BASE_ADDR = 0x00890000
TRAMP_ADDR = 0x00898000
ZCLOB_AB_TRAMP_VA = 0x00898920
ACTIVE_TBL_PTR_VA = 0x00898FF8
DISPATCH_AB_ADDR = 0x00899000
DISPATCH_A_ADDR = 0x00899000
DISPATCH_B_ADDR = 0x00899400
DISPATCH_ZC_ADDR = 0x00899800
AB_HEADER_ADDR = 0x00899900
FALLBACK_RET0_VA = 0x00898900
ICON_DESCS_ADDR = 0x00899C00
SHARED_STATE_ADDR = 0x0089A000
SHARED_STATE_LIMIT = 0x0089F000
IMMUTABLE_ADDR = 0x0089F000
IMMUTABLE_LIMIT = 0x0089F700
SLOT_A_BASE = 0x00E80000
SLOT_B_BASE = 0x00F80000
SLOT_CAP_BYTES = 0x00080000
ROOM_A_BASE = 0x00DA0000
ROOM_B_BASE = 0x00DE0000
ROOM_CAP_BYTES = 0x00040000
ROOM_SHARED_BASE = 0x00F00000
ROOM_SHARED_BYTES = 0x00020000

_D16_31_RE = re.compile(r"\b(d1[6-9]|d2[0-9]|d3[01]|q[89]|q1[0-5])\b", re.IGNORECASE)
_SKIP_DATA_SECS = frozenset(
    {"gfx_pro_tramp_aapcs_table", "gfx_pro_tramp_hil_exec", "gfx_pro_tramp_zclob_table"}
)


@dataclass(frozen=True)
class Toolchain:
    clang: str
    lld: str
    objcopy: str
    objdump: str


def _find_tool(candidates: Sequence[str], search_dirs: Sequence[Path]) -> str | None:
    for d in search_dirs:
        for name in candidates:
            p = d / name
            if p.is_file():
                return str(p)
    for name in candidates:
        found = shutil.which(name)
        if found:
            return found
    return None


def discover_toolchain(toolchain_dir: Path | None = None) -> Toolchain:
    """Locate ARMv7 cross-toolchain without any hardcoded user-specific paths."""
    search_dirs: List[Path] = []
    if toolchain_dir is not None:
        search_dirs.append(toolchain_dir)
        if (toolchain_dir / "bin").is_dir():
            search_dirs.append(toolchain_dir / "bin")
    rustc = shutil.which("rustc")
    if rustc:
        try:
            libdir = Path(
                subprocess.check_output([rustc, "--print", "target-libdir"], text=True).strip()
            )
            rust_bin = libdir.parent / "bin"
            if rust_bin.is_dir():
                search_dirs.append(rust_bin)
        except Exception:
            pass
    rustup_root = Path.home() / ".rustup" / "toolchains"
    if rustup_root.is_dir():
        for rust_bin in sorted(rustup_root.glob("*/lib/rustlib/*/bin"), reverse=True):
            if rust_bin.is_dir() and rust_bin not in search_dirs:
                search_dirs.append(rust_bin)

    clang = _find_tool(("clang",), search_dirs)
    lld = _find_tool(("ld.lld", "rust-lld"), search_dirs)
    objcopy = _find_tool(("llvm-objcopy",), search_dirs)
    objdump = _find_tool(("llvm-objdump",), search_dirs)
    missing = [
        name for name, path in (("clang", clang), ("ld.lld/rust-lld", lld), ("llvm-objcopy", objcopy), ("llvm-objdump", objdump))
        if not path
    ]
    if missing:
        raise RuntimeError(
            f"Missing required ARMv7 build tool(s): {', '.join(missing)}. "
            "Install LLVM/clang + lld or pass --toolchain-dir."
        )
    assert clang and lld and objcopy and objdump
    return Toolchain(clang=clang, lld=lld, objcopy=objcopy, objdump=objdump)


def _audit_disasm_d16(tc: Toolchain, obj_or_elf: Path, label: str, skip_tramps: bool) -> int:
    dis = subprocess.check_output(
        [tc.objdump, "-d", "--mcpu=cortex-a7", "--mattr=+neon", str(obj_or_elf)],
        text=True,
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
            word_str = head[1].strip()
            if len(word_str) == 8:
                try:
                    word = int(word_str, 16)
                except ValueError:
                    word = 0
                if ((word >> 24) & 0xFF) in (0xF2, 0xF3, 0xF4):
                    raise AssertionError(f"NEON leak (0x{word:08x}) in {label} <{cur_fn}>: {line}")
        if (not skip_tramps or cur_fn not in _SKIP_DATA_SECS) and len(parts) >= 2:
            m = _D16_31_RE.search(" ".join(parts[1:]))
            if m is not None:
                raise AssertionError(f"D16..D31 leak ({m.group(0)}) in {label} <{cur_fn}>: {line}")
    return len(fns)


def audit_elf_vfpv4_d16(tc: Toolchain, elf_path: Path) -> int:
    """Assert 0 *UND*, 0 64-bit EABI div leaks, 0 NEON, and 0 D16..D31 in linked ELF."""
    sym_txt = subprocess.check_output([tc.objdump, "-t", str(elf_path)], text=True)
    for line in sym_txt.splitlines():
        if "*UND*" in line:
            raise AssertionError(f"Undefined symbol in {elf_path.name}: {line}")
        if "__aeabi_uldivmod" in line or "__aeabi_ldivmod" in line:
            raise AssertionError(f"64-bit EABI div leaked in {elf_path.name}: {line}")
    return _audit_disasm_d16(tc, elf_path, elf_path.name, skip_tramps=True)


def read_elf_syms(elf_path: Path) -> Dict[str, int]:
    raw = elf_path.read_bytes()
    hdr = struct.unpack_from("<16sHHIIIIIHHHHHH", raw)
    secs = [struct.unpack_from("<10I", raw, hdr[6] + i * hdr[11]) for i in range(hdr[12])]
    syms: Dict[str, int] = {}
    for sec in secs:
        if sec[1] != 2:
            continue
        strs = secs[sec[6]]
        names = raw[strs[4] : strs[4] + strs[5]]
        for off in range(sec[4], sec[4] + sec[5], sec[9]):
            no, val, *_ = struct.unpack_from("<IIIBBH", raw, off)
            s = names[no : names.index(0, no)].decode("ascii", "ignore")
            if s:
                syms[s] = val
    return syms


def read_section_sizes(tc: Toolchain, elf_path: Path) -> Dict[str, int]:
    out: Dict[str, int] = {}
    for line in subprocess.check_output([tc.objdump, "-h", str(elf_path)], text=True).splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1].startswith("."):
            try:
                out[parts[1]] = int(parts[2], 16)
            except ValueError:
                pass
    return out


def read_section_addrs(tc: Toolchain, elf_path: Path) -> Dict[str, int]:
    rows = (l.split() for l in subprocess.check_output([tc.objdump, "-h", str(elf_path)], text=True).splitlines())
    return {r[1]: int(r[3], 16) for r in rows if len(r) >= 4 and r[1].startswith(".")}


def _room_script(base: int, objects: Sequence[str], probes: Sequence[str] = ()) -> str:
    """Sections for the room of one slot. The first match wins, so
    the shared area comes first and all of it precedes .app."""
    pick = lambda what: "\n".join(f"    *{name}({what})" for name in objects)
    # Probes come last, so a test twin keeps every address of the build it checks.
    tail = ("\n  .room_probe : {\n" + "".join(f"    *{n}(.text .text.* .rodata* .data* .bss* COMMON)\n" for n in probes)
            + "    . = ALIGN(64);\n  } :room") if probes else ""
    return f"""
  .room_shared 0x{ROOM_SHARED_BASE:08x} (NOLOAD) : {{
    *(.bss.pro_shared_room*)
    . = ALIGN(64);
  }} :roomsh
  ASSERT(. <= 0x{ROOM_SHARED_BASE + ROOM_SHARED_BYTES:08x}, "ERROR: shared room exceeds {ROOM_SHARED_BYTES >> 10} KiB!")

  .room 0x{base:08x} : {{
{pick(".text .text.*")}
    *(.text.pro_room*)
    pro_room_code_end = .;
{pick(".rodata*")}
    *(.rodata.pro_room*)
{pick(".data*")}
    *(.data.pro_room*)
    . = ALIGN(64);
  }} :room
  .room_bss (NOLOAD) : {{
{pick(".bss* COMMON")}
    *(.bss.pro_room*)
    . = ALIGN(64);
  }} :room{tail}
  ASSERT(. <= 0x{base + ROOM_CAP_BYTES:08x}, "ERROR: room exceeds {ROOM_CAP_BYTES >> 10} KiB!")
"""


def _linker_script(slot_base: int, cap: int = SLOT_CAP_BYTES,
                   room: tuple[int, Sequence[str], Sequence[str]] | None = None, last: str = "") -> str:
    # An unused room leaves the script, and so every output byte, as before.
    room_phdrs = "\n  room   PT_LOAD FLAGS(7);\n  roomsh PT_LOAD FLAGS(6);" if room else ""
    room_secs = _room_script(*room) if room else ""
    return f"""
PHDRS {{
  mtbl   PT_LOAD FLAGS(6);
  tramp  PT_LOAD FLAGS(7);
  disp   PT_LOAD FLAGS(6);
  icond  PT_LOAD FLAGS(6);
  imm    PT_LOAD FLAGS(7);
  app    PT_LOAD FLAGS(7);{room_phdrs}
}}
SECTIONS {{
  .pro_menu_tables 0x{MENU_ARENA_ADDR:08x} : {{
    KEEP(*(.pro_menu_tables))
  }} :mtbl
  ASSERT(. <= 0x{MENU_ARENA_LIMIT:08x}, "ERROR: .pro_menu_tables exceeds 128 KiB!")

  .pro_fsim_lut_buf 0x{FSIM_LUT_ADDR:08x} (NOLOAD) : {{
    *(.pro_fsim_lut_buf*)
  }}
  ASSERT(. <= 0x{FSIM_LUT_LIMIT:08x}, "ERROR: .pro_fsim_lut_buf exceeds 64 KiB!")

  .pro_trampolines 0x{TRAMP_ADDR:08x} : {{
    KEEP(*(.pro_trampolines))
  }} :tramp
  ASSERT(SIZEOF(.pro_trampolines) == 0x1000, "ERROR: .pro_trampolines must be 4096 B!")

  .pro_dispatch_ab 0x{DISPATCH_AB_ADDR:08x} : {{
    KEEP(*(.pro_dispatch_ab))
  }} :disp
  ASSERT(SIZEOF(.pro_dispatch_ab) == 0x0c00, "ERROR: .pro_dispatch_ab must be 3072 B!")

  .pro_icon_descs 0x{ICON_DESCS_ADDR:08x} : {{
    KEEP(*(.rodata.g_pro_icon_descs))
    . = 0x{ICON_DESCS_ADDR + 0x200:08x};
  }} :icond
  ASSERT(SIZEOF(.pro_icon_descs) == 0x0200, "ERROR: .pro_icon_descs must be 512 B!")

  .pro_shared_state 0x{SHARED_STATE_ADDR:08x} (NOLOAD) : {{
    *(EXCLUDE_FILE(*unified_pro_usbc_dwc3_uvc.o *unified_pro_raw_mjpeg_rec.o *unified_pro_audio_wm8962_dsp.o *unified_pro_usb_ssd.o *unified_pro_usb_readahead.o) .pro_shared_state*)
    ASSERT(. <= 0x0089a780, "ERROR: base .pro_shared_state collides with 0x0089A780!")
    . = 0x0089a800;
    *unified_pro_usbc_dwc3_uvc.o(.pro_shared_state*)
    *unified_pro_raw_mjpeg_rec.o(.pro_shared_state*)
    *unified_pro_audio_wm8962_dsp.o(.pro_shared_state*)
    /* The USB trace keeps this place in every build, used or not, so a release, its test twin and
     * the diagnostic builds share one layout. Newer variables follow it. */
    . = ALIGN(64);
    pro_usb_trace_place = .;
    *(.pro_usb_trace)
    . = pro_usb_trace_place + 256;
    *unified_pro_usb_readahead.o(.pro_shared_state*)
    *unified_pro_usb_ssd.o(.pro_shared_state*)
    *(.pro_late_state)  /* the first area is full */
  }}
  ASSERT(. <= 0x0089e000, "ERROR: .pro_shared_state overlaps 0x0089E000!")
  ASSERT(. <= 0x{SHARED_STATE_LIMIT:08x}, "ERROR: .pro_shared_state exceeds 20 KiB!")

  .immutable 0x{IMMUTABLE_ADDR:08x} : {{
    KEEP(*(.pro_immutable))
  }} :imm
  ASSERT(. <= 0x{IMMUTABLE_LIMIT:08x}, "ERROR: .immutable exceeds 1792 B!")
{room_secs}
  .app 0x{slot_base:08x} : {{
    *(.text.trampolines)
    *(.text .text.*)
    pro_app_code_end = .;
    *(.rodata*)
    *(.data*)
    *(.bss* COMMON){last}
  }} :app
  ASSERT(SIZEOF(.app) <= 0x{cap:08x}, "ERROR: .app exceeds {cap >> 10} KiB!")

  /DISCARD/ : {{ *(.ARM.exidx*) *(.ARM.attributes*) *(.comment*) *(.note*) *(.pro_icon_descs) }}
}}
"""


@dataclass
class PayloadBuildResult:
    elf_a: Path
    elf_b: Path
    elf_menu: Path
    syms_a: Dict[str, int]
    syms_b: Dict[str, int]
    menu_arena_size: int
    shared_state_size: int
    fsim_lut_size: int
    tramp_bytes: bytes
    disp_bytes: bytes
    icon_descs_bytes: bytes
    imm_bytes: bytes
    slot_a_bytes: bytes
    slot_b_bytes: bytes
    slot_a_sha256: str
    slot_b_sha256: str
    audited_a: int
    audited_b: int
    tramp_va: Dict[str, int]
    dispatch_a_hex: List[str]
    dispatch_b_hex: List[str]
    room_a_bytes: bytes = b""
    room_b_bytes: bytes = b""
    room_used: int = 0
    room_shared_used: int = 0


def build_dual_slot_payload(
    *,
    build_dir: Path,
    os_sources: Sequence[str],
    o3_sources: Sequence[str],
    asm_sources: Sequence[str],
    exported_syms: Sequence[str],
    shared_state_syms: Sequence[str],
    immutable_syms: Sequence[str],
    aapcs_sym_order: Sequence[str],
    zclob_sym_order: Sequence[str],
    src_dir: Path = DEFAULT_PAYLOAD_SRC_DIR,
    menu_source_syms: Sequence[str] = (),
    extra_defines: Dict[str, Iterable[str]] | None = None,
    toolchain_dir: Path | None = None,
    room_sources: Sequence[str] = (),
    probe_sources: Sequence[str] = (),
    last_section: str = "",
) -> PayloadBuildResult:
    """Compile, audit (VFPv4-D16 strict), link, and extract Dual-Slot A/B payload binaries."""
    if len(aapcs_sym_order) > 240:
        raise ValueError("aapcs_sym_order exceeds 240 slots")
    if len(zclob_sym_order) > 16:
        raise ValueError("zclob_sym_order exceeds 16 atomic A/B slots")

    tc = discover_toolchain(toolchain_dir)
    build_dir.mkdir(parents=True, exist_ok=True)
    defines = dict(extra_defines or {})
    present = {Path(name).name for name in (*os_sources, *o3_sources)}
    room_objs = [f"unified_{Path(n).stem}.o" for n in dict.fromkeys(room_sources) if n in present]
    probe_objs = [f"unified_{Path(n).stem}.o" for n in probe_sources if n in present]
    if len(probe_objs) != len(probe_sources) or (probe_objs and not room_objs):
        raise ValueError("Probe sources need the extra room and must be part of the build")
    if room_objs:
        for name in (*os_sources, *o3_sources):
            defines[name] = (*defines.get(name, ()), "-DPRO_ROOM=1")

    objs: List[Path] = []
    for name in os_sources:
        src = src_dir / name
        obj = build_dir / f"unified_{src.stem}.o"
        cmd = [
            tc.clang, "--target=armv7-none-eabi", "-mcpu=cortex-a7", "-mfpu=vfpv4-d16",
            "-mfloat-abi=softfp", "-marm", "-Os", "-ffreestanding", "-fno-builtin",
            "-fno-stack-protector", "-ffunction-sections", "-fdata-sections",
            f"-I{src_dir}",
            *defines.get(name, ()),
            "-c", str(src), "-o", str(obj),
        ]
        subprocess.run(cmd, check=True)
        _audit_disasm_d16(tc, obj, name, skip_tramps=False)
        objs.append(obj)

    for name in o3_sources:
        src = src_dir / name
        obj = build_dir / f"unified_{src.stem}.o"
        cmd = [
            tc.clang, "--target=armv7-none-eabi", "-mcpu=cortex-a7", "-mfpu=vfpv4-d16",
            "-mfloat-abi=softfp", "-marm", "-O3", "-ffreestanding", "-fno-builtin",
            "-fno-stack-protector", "-ffunction-sections", "-fdata-sections",
            f"-I{src_dir}",
            *defines.get(name, ()),
            "-c", str(src), "-o", str(obj),
        ]
        subprocess.run(cmd, check=True)
        _audit_disasm_d16(tc, obj, name, skip_tramps=False)
        objs.append(obj)

    for name in asm_sources:
        src = src_dir / name
        obj = build_dir / f"unified_{src.stem}.o"
        subprocess.run(
            [
                tc.clang, "--target=armv7-none-eabi", "-mcpu=cortex-a7", "-mfpu=vfpv4-d16",
                "-mfloat-abi=softfp", "-marm", "-c", str(src), "-o", str(obj),
            ],
            check=True,
        )
        objs.append(obj)

    # Deduplicate -u exports while preserving order
    unique_exports = list(dict.fromkeys(exported_syms))
    # Behind everything else, so a test twin with this section has every other byte of the plain twin.
    last = f"\n    . = ALIGN(64);\n    KEEP(*({last_section}))" if last_section else ""

    def _link(name: str, base: int, extra: Sequence[str] = (), cap: int = SLOT_CAP_BYTES,
              room: int = ROOM_A_BASE) -> Path:
        ld = build_dir / f"gfx100s_pro_{name}.ld"
        elf = build_dir / f"gfx100s_pro_{name}.elf"
        ld.write_text(_linker_script(base, cap, (room, room_objs, probe_objs) if room_objs else None, last), encoding="utf-8")
        lld_args = [tc.lld]
        if Path(tc.lld).name.startswith("rust-lld"):
            lld_args += ["-flavor", "gnu"]
        lld_args += ["-T", str(ld), "-e", "gfx_pro_mod_init", "--gc-sections"]
        for s in (*unique_exports, *extra):
            lld_args += ["-u", s]
        lld_args += [str(o) for o in objs] + ["-o", str(elf)]
        run = subprocess.run(lld_args, capture_output=True, text=True)
        if run.returncode:
            raise ValueError(space.explain(run.stderr))
        if run.stderr:
            print(run.stderr, end="")
        return elf

    elf_a = _link("slot_a", SLOT_A_BASE)
    elf_b = _link("slot_b", SLOT_B_BASE, room=ROOM_B_BASE)
    # Host-only input for the menu builder. It is never packed or loaded.
    elf_menu = _link("menu_source", SLOT_A_BASE, menu_source_syms, 2 * SLOT_CAP_BYTES)
    audited_a = audit_elf_vfpv4_d16(tc, elf_a)
    audited_b = audit_elf_vfpv4_d16(tc, elf_b)

    syms_a = read_elf_syms(elf_a)
    syms_b = read_elf_syms(elf_b)
    secs_a = read_section_sizes(tc, elf_a)
    # The builder writes arena and shared-state addresses, so every symbol
    # below the slots must sit at the same address in all three links.
    fixed = [{n: v for n, v in s.items() if MENU_ARENA_ADDR <= v < IMMUTABLE_LIMIT}
             for s in (syms_a, syms_b, read_elf_syms(elf_menu))]
    if fixed[0] != fixed[1] or fixed[0] != fixed[2]:
        raise AssertionError("Fixed-address symbols differ between slots and menu source")
    if set(menu_source_syms) & set(syms_a):
        raise AssertionError("Menu source linked into a slot")

    for sym in tuple(immutable_syms) + tuple(shared_state_syms):
        if syms_a[sym] != syms_b[sym]:
            raise AssertionError(
                f"A/B symbol drift for {sym}: A=0x{syms_a[sym]:08x}, B=0x{syms_b[sym]:08x}"
            )
    for sym in shared_state_syms:
        if not (SHARED_STATE_ADDR <= syms_a[sym] < SHARED_STATE_LIMIT):
            raise AssertionError(f"Shared symbol {sym} @ 0x{syms_a[sym]:08x} outside .pro_shared_state")

    def _extract(elf: Path, sec: str, out: Path) -> bytes:
        subprocess.run([tc.objcopy, f"--only-section={sec}", "-O", "binary", str(elf), str(out)], check=True)
        return out.read_bytes()

    tramp_bytes = _extract(elf_a, ".pro_trampolines", build_dir / "gfx100s_pro_trampolines.bin")
    disp_raw = bytearray(_extract(elf_a, ".pro_dispatch_ab", build_dir / "gfx100s_pro_dispatch_ab.bin"))
    icon_descs_bytes = _extract(elf_a, ".pro_icon_descs", build_dir / "gfx100s_pro_icon_descs.bin")
    imm_bytes = _extract(elf_a, ".immutable", build_dir / "gfx100s_pro_immutable.bin")
    slot_a_bytes = _extract(elf_a, ".app", build_dir / "gfx100s_pro_slot_a.bin")
    slot_b_bytes = _extract(elf_b, ".app", build_dir / "gfx100s_pro_slot_b.bin")

    room_a_bytes = room_b_bytes = b""
    room_used = room_shared_used = 0
    if room_objs:
        secs_b = read_section_sizes(tc, elf_b)
        room_a_bytes = _extract(elf_a, ".room", build_dir / "gfx100s_pro_room_a.bin")
        room_b_bytes = _extract(elf_b, ".room", build_dir / "gfx100s_pro_room_b.bin")
        if probe_objs:
            for elf, slot, base in ((elf_a, "a", ROOM_A_BASE), (elf_b, "b", ROOM_B_BASE)):
                out = build_dir / f"gfx100s_pro_room_{slot}.bin"
                code, probe = out.read_bytes(), _extract(elf, ".room_probe", build_dir / f"probe_{slot}.bin")
                at = read_section_addrs(tc, elf)[".room_probe"] - base
                if at < len(code):
                    raise AssertionError("Probe code overlaps the room")
                out.write_bytes(code + bytes(at - len(code)) + probe)
            room_a_bytes = (build_dir / "gfx100s_pro_room_a.bin").read_bytes()
            room_b_bytes = (build_dir / "gfx100s_pro_room_b.bin").read_bytes()
        room_shared_used = secs_a.get(".room_shared", 0)
        room_used = max(len(d) + (0 if probe_objs else s.get(".room_bss", 0))
                        for d, s in ((room_a_bytes, secs_a), (room_b_bytes, secs_b)))
        if not room_a_bytes or not room_b_bytes or room_used > ROOM_CAP_BYTES:
            raise AssertionError("Room is empty or exceeds its cap")
        if room_shared_used > ROOM_SHARED_BYTES or room_shared_used != secs_b.get(".room_shared", 0):
            raise AssertionError("Shared room differs between slots or exceeds its cap")
        shared_a, shared_b = ({n: v for n, v in s.items()
                               if ROOM_SHARED_BASE <= v < ROOM_SHARED_BASE + ROOM_SHARED_BYTES}
                              for s in (syms_a, syms_b))
        if shared_a != shared_b:
            raise AssertionError("Shared room symbols differ between slots")

    if len(tramp_bytes) != 0x1000 or len(disp_raw) != 0x0C00 or len(icon_descs_bytes) != 0x0200:
        raise AssertionError("Fixed A/B trampoline/dispatch/icon section size mismatch")
    # The descriptor section is shared across slots. It must contain no slot-local pointers.
    if icon_descs_bytes != _extract(elf_b, ".pro_icon_descs", build_dir / "slot_b_icons.bin"):
        raise AssertionError("A/B icon descriptor mismatch")
    from features import UI_ICON_LAST
    ids = [*range(0xCD9, 0xCF7), *range(0xF85, UI_ICON_LAST + 1)]
    expected = b"".join(struct.pack("<II", 0x4F434950, 0xFF000000 | i) for i in ids)
    if icon_descs_bytes[:len(expected)] != expected:
        raise AssertionError("Icon IDs must match the resource table and UI lookup bounds")
    if not (0 < len(imm_bytes) <= (IMMUTABLE_LIMIT - IMMUTABLE_ADDR)):
        raise AssertionError(f"Invalid .immutable size: {len(imm_bytes)}")
    if not (0 < len(slot_a_bytes) <= SLOT_CAP_BYTES and 0 < len(slot_b_bytes) <= SLOT_CAP_BYTES):
        raise AssertionError("Slot A or Slot B exceeds symmetric 512 KiB cap")

    aapcs_tramp = {n: TRAMP_ADDR + i * 8 for i, n in enumerate(aapcs_sym_order)}
    zclob_tramp = {n: ZCLOB_AB_TRAMP_VA + j * 32 for j, n in enumerate(zclob_sym_order)}
    tramp_va = {**aapcs_tramp, **zclob_tramp}

    dispatch_a_hex: List[str] = []
    dispatch_b_hex: List[str] = []
    for i in range(256):
        if i < len(aapcs_sym_order) and aapcs_sym_order[i]:
            sym = aapcs_sym_order[i]
            va_a, va_b = syms_a[sym], syms_b[sym]
        elif 240 <= i < 240 + len(zclob_sym_order) and zclob_sym_order[i - 240]:
            sym = zclob_sym_order[i - 240]
            va_a, va_b = syms_a[sym], syms_b[sym]
        else:
            va_a = va_b = FALLBACK_RET0_VA
        struct.pack_into("<I", disp_raw, 0x000 + i * 4, va_a)
        struct.pack_into("<I", disp_raw, 0x400 + i * 4, va_b)
        dispatch_a_hex.append(hex(va_a))
        dispatch_b_hex.append(hex(va_b))

    for j in range(16):
        struct.pack_into("<I", disp_raw, 0x800 + j * 4, ZCLOB_AB_TRAMP_VA + j * 32)

    slot_a_sha = hashlib.sha256(slot_a_bytes).hexdigest()
    slot_b_sha = hashlib.sha256(slot_b_bytes).hexdigest()
    sha_a_lo = struct.unpack_from("<I", bytes.fromhex(slot_a_sha[:8]), 0)[0]
    sha_b_lo = struct.unpack_from("<I", bytes.fromhex(slot_b_sha[:8]), 0)[0]
    struct.pack_into("<IIII", disp_raw, 0x900 + 0x20, len(slot_a_bytes), len(slot_b_bytes), sha_a_lo, sha_b_lo)
    (build_dir / "gfx100s_pro_dispatch_ab.bin").write_bytes(disp_raw)

    return PayloadBuildResult(
        elf_a=elf_a,
        elf_b=elf_b,
        elf_menu=elf_menu,
        syms_a=syms_a,
        syms_b=syms_b,
        menu_arena_size=secs_a.get(".pro_menu_tables", 0),
        shared_state_size=secs_a.get(".pro_shared_state", 0),
        fsim_lut_size=secs_a.get(".pro_fsim_lut_buf", 0),
        tramp_bytes=tramp_bytes,
        disp_bytes=bytes(disp_raw),
        icon_descs_bytes=icon_descs_bytes,
        imm_bytes=imm_bytes,
        slot_a_bytes=slot_a_bytes,
        slot_b_bytes=slot_b_bytes,
        slot_a_sha256=slot_a_sha,
        slot_b_sha256=slot_b_sha,
        audited_a=audited_a,
        audited_b=audited_b,
        tramp_va=tramp_va,
        dispatch_a_hex=dispatch_a_hex,
        dispatch_b_hex=dispatch_b_hex,
        room_a_bytes=room_a_bytes,
        room_b_bytes=room_b_bytes,
        room_used=room_used,
        room_shared_used=room_shared_used,
    )
