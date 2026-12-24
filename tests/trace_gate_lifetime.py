"""Offline GFX100S 2.13 task 32 pool and message lifetime regression."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from trace_gate_startup import CONTROL, selectors


def capture(folder):
    """Use the original five-state UHD control. Ring receipts hold pointers only."""
    control = selectors(folder)
    rows = json.loads((folder/"manifest.json").read_bytes())["receipts"]
    receipts = {row["name"]: row for row in rows}
    if len(receipts) != len(rows):
        raise ValueError("Duplicate metadata receipt")

    def check(name, addr, expected):
        r = receipts[name]
        blob = (folder/(name+".bin")).read_bytes()
        if (int(r["address"], 0) != addr or r["file"] != name+".bin" or
                r["length"] != len(blob) or blob != expected or
                hashlib.sha256(blob).hexdigest() != r["sha256"]):
            raise ValueError("Unexpected receipt for " + name)

    for phase in ("pre_", "rec0_", "rec1_", "rec2_", "post_"):
        ptr = 0x02f3bdf0 if phase.startswith("rec") else 0xffffffff
        check(phase+"recorder", 0x02f3bdec, struct.pack("<I", ptr))
        check(phase+"pool_mode", 0x0399b348, b"\x05")
        check(phase+"ring", 0x02d88ad0, struct.pack("<4I", *(0x78b07194+180*i for i in range(4))))
    check("stopped_recorder", 0x02f3bdec, b"\xff"*4)
    print("Five saved ring vectors unchanged. Recorder active before request 91.", flush=True)
    return control


def mapping(folder):
    """Validate all sixteen entries, including the live supersection attributes."""
    expected = struct.pack("<17I", 0x120000, *([0x78056c12]*16))
    if not folder:
        return expected
    manifest = json.loads((folder/"manifest.json").read_bytes())
    copies = bytearray()
    for name, address, size in (("l1", 0x5b624, 4), ("sections", 0x121e00, 64)):
        row, = [r for r in manifest["receipts"] if r["name"] == name]
        data = (folder/(name+".bin")).read_bytes()
        if (row["file"] != name+".bin" or int(row["address"], 0) != address or
                len(data) != row["length"] or len(data) != size or
                hashlib.sha256(data).hexdigest() != row["sha256"]):
            raise ValueError("Invalid saved mapping receipt " + name)
        copies += data
    if copies != expected:
        raise ValueError("Unexpected ring mapping")
    print("Verified saved L1 pointer and all sixteen ring mapping words", flush=True)
    return bytes(copies)


def observer_image(build, slot):
    """Use the package's two actual patched BL instructions, stubs and active dispatch table."""
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    from packer.build_payload import read_elf_syms
    pair = json.loads((build.parent/"ab_manifest.json").read_bytes())
    settings = json.loads((build.parent/"manifest.json").read_bytes())

    def checked(entry, addr, name):
        data = (build/name).read_bytes()
        if (entry["file"] != name or int(entry["address"], 0) != addr or
                hashlib.sha256(data).hexdigest() != entry["sha256"] or len(data) != entry["size"]):
            raise ValueError("Unexpected bytes for " + name)
        return data

    base = 0xe80000 if slot == "a" else 0xf80000
    name = "gfx100s_pro_slot_" + slot
    code = checked(pair["slot_"+slot], base, name+".bin")
    elf = build/(name+".elf")
    raw = elf.read_bytes()
    start, = struct.unpack_from("<I", raw, 28)
    width, count = struct.unpack_from("<HH", raw, 42)
    headers = [struct.unpack_from("<8I", raw, start + width*i) for i in range(count)]
    segments = [raw[o:o+size] for t, o, va, _, size, _, flags, _ in headers
                if t == 1 and va == base and flags & 1]
    if not 0 < len(code) <= 0x80000 or segments != [code]:
        raise ValueError("Slot and executable disagree")
    syms = read_elf_syms(elf)
    addresses = [syms[n] for n in ("pro_gate_watch_enter", "pro_gate_watch_restore",
                                   "g_pro_gate_watch")]
    if not all(base <= a < base+len(code) and a % 4 == 0 for a in addresses):
        raise ValueError("Observer symbols outside active slot")
    patches = []
    for addr, old in ((0x0232ce38, 0xebfaf1a8), (0x0232cd94, 0xebfd9f77)):
        w, = [r for r in settings["words"] if int(r["address"], 0) == addr]
        new = int(w["new"], 0)
        if int(w["old"], 0) != old or new >> 24 != 0xeb:
            raise ValueError("Unexpected task 32 callsite")
        patches.append(new)
    regions = {r["file"]: r for r in settings["regions"]}
    stubs = "gfx100s_pro_trampolines.bin"
    dispatch = "gfx100s_pro_dispatch_ab.bin"
    tramp = checked(regions[stubs], 0x898000, stubs)
    table = checked(regions[dispatch], 0x899000, dispatch)
    if len(tramp) != 4096 or len(table) != 3072:
        raise ValueError("Incorrect dispatch layout")
    print(f"Packaged slot {slot} sha256={hashlib.sha256(code).hexdigest()} "
          f"observer={addresses[2]:08x} calls={patches[0]:08x}/{patches[1]:08x}", flush=True)
    return struct.pack("<7I", base, len(code), *addresses, *patches) + code + tramp + table


def movie_pages(folder):
    """Verify two PTE reads, the surrounding first level and all ring addresses."""
    receipts = json.loads((folder/"manifest.json").read_bytes())["receipts"]

    def sample(name, address, size):
        row, = [r for r in receipts if r["name"] == name]
        data = (folder/(name+".bin")).read_bytes()
        if (row["file"] != name+".bin" or int(row["address"], 0) != address or
                row["length"] != size or len(data) != size or
                hashlib.sha256(data).hexdigest() != row["sha256"]):
            raise ValueError("Invalid movie page receipt " + name)
        return data

    l1 = sample("mapped_l1", 0x121e00, 64)
    e, = struct.unpack_from("<I", l1, 44)
    if not (0xa0001 <= e < 0x120001 and e & 1023 == 1):
        raise ValueError("Not a stock coarse ring table")
    pages = sample("mapped_l2a", e-1+24, 8)
    if (l1 != sample("mapped_exit", 0x121e00, 64) or
            pages != sample("mapped_l2b", e-1+24, 8) or
            pages != struct.pack("<2I", 0x78b065b7, 0x78b075b7) or
            sample("mapped_rings", 0x2d88a6c, 132) !=
            struct.pack("<33I", *(0x78b06000+i*180 for i in range(33)))):
        raise ValueError("Unstable or unknown movie ring mapping")
    print(f"Movie L1={e:08x} and both ring pages verified against repeat captures")
    return l1 + pages


def check_consecutive(data):
    """Two sets of three 248-byte watch pairs, from an initially empty observer."""
    if len(data)!=1488 or any(data[:248]) or data[496:744]!=data[744:992]:
        raise ValueError("Missing zero baseline or discontinuous observer history")
    for cycle, context in enumerate((0,0xffffffff)):
        off=744*cycle
        before, active, after = (data[i:i+248] for i in range(off,off+744,248))
        expected=[2*cycle+n for n in (0,0,2,0,2,2)]
        if ([struct.unpack_from("<I",data,off+124*i)[0] for i in range(6)]!=expected or
                before[124:]!=active[124:] or active[:124]!=after[:124]):
            raise ValueError("Wrong entry/restore order or stale observation")
        if (struct.unpack_from("<I",active,16)[0]!=context or
                struct.unpack_from("<I",after,140)[0]!=0x02f3bdf0):
            raise ValueError("Wrong first, retired or restoring recorder link")


def paired_controls(data):
    """Reject order changes and plausible-but-wrong links, with matching copies."""
    def substitute(offsets, value):
        bad=bytearray(data)
        for offset in offsets:
            struct.pack_into("<I",bad,offset,value)
        return bytes(bad)

    cases=(data[744:]+data[:744],data[:248]+data[496:744]+data[248:496]+data[744:],
           substitute((264,512,760),0xffffffff),substitute((1008,1256),0),
           substitute((1008,1256),0x02f3bdf0),substitute((1380,),0xffffffff))
    for bad in cases:
        try:
            check_consecutive(bad)
        except ValueError:
            continue
        raise ValueError("Accepted corrupted two-start history")
    print("Rejected six wrong-order and recorder-link controls.",flush=True)


def replay_lifetime(ram, include=None, lib=None, control=CONTROL, *, verbose=False, build=None,
                    sections=None, pages=None, watches=None, consecutive=False, supplement=None):
    """Return 576-byte stock lifetime copies in entry, restore order for each start."""
    ram = Path(ram)
    if hashlib.sha256(ram.read_bytes()).hexdigest() != (
            "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"):
        raise ValueError("Unexpected stock firmware image. See docs/JPEG_WRITER.md")
    if control != CONTROL or sys.byteorder != "little":
        raise ValueError("Requires stock UHD selectors and a little-endian host")
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp)/"gate_lifetime"
        windows = Path(tmp)/"windows.bin"
        subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *(["-I", include] if include else []),
                        Path(__file__).with_suffix(".c"), lib or "-lunicorn",
                        "-lm", "-o", exe], check=True)
        def replay(path, packet, export=None, occupancy=0, extra=None):
            run = subprocess.run([exe, ram, path, *([export] if export else []),
                                  *(["--consecutive"] if consecutive else []),
                                  *(["--occupancy",hex(occupancy)] if occupancy else []),
                                  *(["--supplement",extra] if extra else [])],
                                 input=control + packet, stdout=subprocess.PIPE)
            if verbose or run.returncode:
                print(run.stdout.decode(errors="replace"), end="", flush=True)
            run.check_returncode()
            return path.read_bytes()

        data = replay(windows, b"")
        if build:
            words = mapping(Path(sections) if sections else None)
            if pages:
                words += movie_pages(Path(pages))
            observations = []
            supplements = []
            for slot in "ab":
                packet = observer_image(Path(build), slot) + words
                from packer.build_payload import read_elf_syms
                symbols=read_elf_syms(Path(build)/f"gfx100s_pro_slot_{slot}.elf")
                occupancy=symbols.get("g_pro_gate_occupancy",0)
                export = Path(tmp)/("watch-"+slot+".bin")
                extra = Path(tmp)/("extra-"+slot+".bin") if occupancy else None
                if replay(Path(tmp)/("windows-"+slot+".bin"), packet, export, occupancy, extra) != data:
                    raise ValueError("Instrumented snapshot differs from stock in slot " + slot)
                observations.append(export.read_bytes())
                if extra:
                    supplements.append(extra.read_bytes())
            if len(observations[0]) != (1488 if consecutive else 744) or observations[0] != observations[1]:
                raise ValueError("Packaged A/B task 32 observations differ")
            if consecutive:
                check_consecutive(observations[0])
                paired_controls(observations[0])
            if supplements or supplement:
                if (len(supplements)!=2 or supplements[0]!=supplements[1] or
                        len(supplements[0])!=(1632 if consecutive else 816)):
                    raise ValueError("Missing or inconsistent A/B supplemental bytes")
                if supplement:
                    with Path(supplement).open("xb") as f:
                        f.write(supplements[0])
                print("Both slots returned the same type 25/27/28 flag observations.",flush=True)
            if watches:
                with Path(watches).open("xb") as f:
                    f.write(observations[0])
            print("Both packaged observer routes reproduced the stock entry and restore snapshots.",
                  flush=True)
    if len(data) != (4 if consecutive else 2)*576:
        raise ValueError("Unexpected task 32 snapshot length")
    return tuple(data[i:i+576] for i in range(0,len(data),576))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ram", type=Path, help="Zero-based stock 2.13 RAM image")
    parser.add_argument("--include", type=Path, help="Directory containing unicorn/unicorn.h")
    parser.add_argument("--lib", type=Path, help="Path to libunicorn, defaults to -lunicorn")
    parser.add_argument("--capture", type=Path, help="Optional five-state UHD capture directory")
    parser.add_argument("--build", type=Path, help="Run both packaged task 32 observer paths")
    parser.add_argument("--sections", type=Path, help="Saved post-DCI l1 and sections receipts")
    parser.add_argument("--pages", type=Path, help="Saved movie-mode mapped_l1 and both L2 reads")
    parser.add_argument("--consecutive",action="store_true",help="Cold first start and retired second in one guest")
    parser.add_argument("--watches", type=Path, help="New file for three matched watch snapshots per start")
    parser.add_argument("--supplement",type=Path,help="Export matched type 25/27/28 occupancy observations")
    args = parser.parse_args()
    if (args.pages or args.watches or args.supplement) and not args.build:
        parser.error("--pages, --watches and --supplement require --build")
    try:
        control = capture(args.capture) if args.capture else CONTROL
        replay_lifetime(args.ram, args.include, args.lib, control, verbose=True,
                        build=args.build, sections=args.sections, pages=args.pages, watches=args.watches,
                        consecutive=args.consecutive,
                        supplement=args.supplement)
    except (KeyError, OSError, TypeError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
