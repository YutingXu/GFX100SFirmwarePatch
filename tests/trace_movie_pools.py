"""Audit GFX100S 2.13 recorder reservations and replay stock ring consumers offline."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
from dataclasses import asdict, dataclass, replace
import hashlib
from itertools import combinations
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


SHA256 = "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
DIRECTORY = 0x02734DA0
RAW_OFFSET = 0x84080
RAW_PITCH = 8192
RAW_BANKS = ((0xBAF9C000, 0xC0DF2000), (0x101000000, 0x106E56000))
MOVIE_MODES = range(3, 9)
CAPTURE_RANGES = {
    "movie_directory": {
        "movie_dirs": (0x027350B8, 1584),
        "descriptor0": (0x02724AE0, 15888), "descriptor1": (0x0272B710, 96),
        "descriptor2": (0x0272D570, 144), "descriptor3": (0x0272D660, 48),
        "descriptor4": (0x02733EA0, 288), "descriptor5": (0x027356E8, 3024),
        "rec_rows": (0x02736868, 1728), "rec_bases": (0x02744568, 160),
        "s08_table": (0x028DFC4C + 8*2040, 2040),
    },
    "movie_static": {"pool_dirs": (0x02734DA0, 2640), "allocs": (0x02725320, 1536),
                     "rec_bases": (0x02744568, 160), "rec_rows": (0x02736868, 1728)},
    "prevnext": {"rec_bases": (0x02744568, 160), "rec_rows": (0x02736868, 1728)},
    "lvroutes": {"movie_dirs": (0x027350B8, 1584), "movie_raw": (0x02725320, 1536),
                 "movie_proc": (0x02727FC0, 384)},
}


def verify_capture(ram, path):
    manifest = json.loads((path / "manifest.json").read_bytes())
    receipts = manifest.get("receipts", manifest.get("ranges", []))
    verified = set()
    for key, (start, size) in CAPTURE_RANGES[manifest["phase"]].items():
        receipt, = [r for r in receipts if r["name"] == key]
        data = (path / f"{key}.bin").read_bytes()
        if (int(receipt["address"], 0) != start or receipt["length"] != size
                or receipt["file"] != f"{key}.bin" or len(data) != size
                or hashlib.sha256(data).hexdigest() != receipt["sha256"]
                or data != ram[start:start+size]):
            raise ValueError(f"Wrong {key} receipt or bytes")
        print(f"Verified {key} {size} bytes from {path.name} (individual receipt only)")
        if key.startswith("descriptor"):
            verified.update(range(start, start+size, 48))
    if manifest["phase"] == "movie_directory":
        entries = [s.descriptor for mode in MOVIE_MODES for s in read_mode(ram, mode)[1]]
        if len(entries) != 956 or len(verified) != 406 or set(entries) != verified:
            raise ValueError("Camera ranges do not cover exactly the movie descriptors")
        print("Camera readback matches all 406 distinct descriptors and 956 references")


@dataclass(frozen=True)
class Slot:
    kind: int
    index: int
    descriptor: int
    region: int
    base: int
    size: int
    pitch: int
    width_bytes: int
    lines: int

    @property
    def end(self):
        return self.base + self.size

    def key(self):
        return f"{self.kind}/{self.index}"


def overlaps(a, b):
    return a.base < b.end and b.base < a.end


def check_disjoint(slots):
    ordered = sorted(slots, key=lambda s: s.base)
    for left, right in zip(ordered, ordered[1:]):
        assert left.end <= right.base, f"collision {left.key()} and {right.key()}"


def read_mode(ram, mode):
    slots, directory = [], []
    for kind in range(33):
        count, ptr = struct.unpack_from("<II", ram, DIRECTORY + 8*(mode*33+kind))
        directory.append(dict(kind=kind, count=count, ptr=ptr))
        if not ptr:
            # A count with a null list (types 2..15) is not address space.
            continue
        assert 0 < count <= 160 and 0x02720000 <= ptr < ptr+48*count <= DIRECTORY+0x1600
        for i in range(count):
            p = ptr+48*i
            region, low, address, second, size, pitch, width, lines, _, _ = struct.unpack_from(
                "<IIQQ6I", ram, p)
            assert address == second and low == address & 0xffffffff
            assert size and address + size <= 1 << 36
            assert not (address | size) & 4095
            assert pitch >= width and size >= pitch*lines
            slots.append(Slot(kind, i, p, region, address, size, pitch, width, lines))
    check_disjoint(slots)
    return directory, slots


def spans(slots):
    """Merge only adjacent reservations belonging to the same pool."""
    out = []
    for slot in sorted(slots, key=lambda s: s.base):
        if out and out[-1][1] == slot.base:
            out[-1] = out[-1][0], slot.end
        else:
            out.append((slot.base, slot.end))
    return tuple(out)


def align(n, alignment):
    return (n+alignment-1) // alignment * alignment


def layout(slots, kind, lines, count, source_pitch=False):
    pool = [s for s in slots if s.kind == kind]
    banks = spans(pool)
    offset, alignment = (RAW_OFFSET, 8192) if kind == 25 else (0, 4096)
    need = pool[0].pitch*lines + offset
    pitch = pool[0].pitch
    width = pool[0].width_bytes
    if source_pitch:
        # The geometry-30 experiment in trace_open_gate.c uses 3072 TOTAL
        # rows including the prefix. Test this independently in both banks.
        assert kind == 25 and lines == 3072
        pitch = width = 7936
        offset = 66*pitch+128
        need = lines*pitch
        assert offset + 2956*pitch <= need
        assert offset + (2912+66)*pitch <= need
    stride = align(need, alignment)
    # Exact upper bound includes a potentially unpadded final slot.
    assert sum((end-start+stride-need)//stride for start, end in banks) == count
    result = []
    for i in range(count):
        first, limit = banks[i % len(banks)]
        base = first + i//len(banks)*stride
        assert base % alignment == 0 and base+stride <= limit
        assert base >> 31 == pool[i].region == (base+stride-1) >> 31
        assert (base+offset) % 128 == 0
        result.append(replace(pool[i], base=base, size=stride, lines=lines, pitch=pitch,
                              width_bytes=width, descriptor=0))
    check_disjoint([s for s in slots if s.kind != kind]+result)
    return result


def stale_addresses(slots, result):
    old = [s for s in slots if s.kind == 25]
    owners = []
    for s in old:
        p = s.base+RAW_OFFSET
        owner = next((r for r in result if r.base <= p < r.end), None)
        owners.append(None if owner is None else owner.index)
    assert sum(r.base in {s.base for s in old} for r in result) == 2
    return owners


def inspect_movie(ram, mode, slots):
    pool = {kind: [s for s in slots if s.kind == kind] for kind in range(33)}
    assert len(slots) == (176 if mode == 8 else 156)
    for kind, count, size, pitch, lines in (
            (25, 10, 0x12DE000, 8192, 2240), (26, 10, 0xA10000, 23552, 384),
            (27, 8, 0x4968000, 18432, 4176), (28, 22, 0x16AD000, 11008, 2160),
            (29, 16, 0x72C000, 6336, 1088)):
        assert len(pool[kind]) == count
        assert {(s.size, s.pitch, s.lines) for s in pool[kind]} == {(size, pitch, lines)}
    assert spans(pool[25]) == RAW_BANKS
    assert all(s.base % 8192 == 0 for s in pool[25])
    assert all(s.base >> 31 == s.region for s in pool[25]+pool[26])
    assert all(pool[25][i+2].base == pool[25][i].end for i in range(8))
    assert pool[22][-1].end == RAW_BANKS[0][0]
    for i, (_, end) in enumerate(RAW_BANKS):
        assert end == pool[26][i].base
    for kind, addr in [(25, 0x027445B8), (26, 0x02744568)]:
        assert tuple(s.base for s in pool[kind]) == struct.unpack_from("<10Q", ram, addr)
        assert [s.region for s in pool[kind]] == [1, 2]*5
    if mode == 8:
        assert len(pool[31]) == len(pool[32]) == 10
        assert pool[27][-1].end == pool[31][0].base
        assert pool[29][-1].end == pool[32][0].base

    # The common published header also describes this extent in movie modes.
    # The matching 8+8 list from modes 0/1 cannot simply be transplanted.
    header = Slot(-1, 0, 0, 1, 0x8D000000, 0xDA80000, 0, 0, 0)
    aux = replace(header, base=header.end, size=8*0xA10000)
    assert header.size == 8*0x1B50000 and header.end == 0x9AA80000
    check_disjoint(slots+[header])
    assert [s.key() for s in slots if overlaps(s, aux)] == ["22/4"]

    # Low-word comparisons manufacture aliases across the 4 GiB boundary.
    aliases = [(a.key(), b.key()) for a, b in combinations(slots, 2)
               if overlaps(replace(a, base=a.base & 0xffffffff),
                           replace(b, base=b.base & 0xffffffff))]
    assert any("25/0" in pair for pair in aliases)
    raw = [layout(slots, 25, h, n) for h, n in [(2912, 8), (2940, 8), (2956, 6)]]
    raw.append(layout(slots, 25, 3072, 8, source_pitch=True))
    output = layout(slots, 28, 2880, 16)
    retained = [s for s in slots if s.kind not in (25, 28)]
    for plan in raw:
        check_disjoint(retained+plan+output+[header])
    print(f"Mode {mode} {len(slots)} descriptors, zero PA overlaps, "
          f"{len(aliases)} false aliases with high words discarded")
    return raw+[output], aliases


def alternate_modes(ram):
    # Independent copies of the 8-slot header layout also appear here.
    for p in (0x027456C8, 0x02745838):
        for i in range(8):
            assert struct.unpack_from("<QQ", ram, p+16*i) == (0x8D000000+i*0x1B50000, 0x1B50000)
    for mode in range(3):
        directory, slots = read_mode(ram, mode)
        assert directory[25]["count"] == directory[26]["count"] == 0
        collisions = [s.key() for s in slots
                      if any(s.base < end and s.end > start for start, end in RAW_BANKS)]
        assert collisions == (["17/0", "17/1"] if mode < 2 else [])
    print("Modes 0/1 type 17 reuses the high RAW bank. Mode changes need ownership handoff.")


def limits(ram):
    row = struct.unpack_from("<72I", ram, 0x02736AA8)
    assert row[0] == 4 and row[34:40] == (4096, 2340, 74, 154, 82, 82)
    top, bottom = row[38]-row[26], row[39]-row[27]
    assert top == bottom == 66 and row[35] == top+row[23]+bottom
    assert row[34]*2 == RAW_PITCH
    assert RAW_OFFSET == top*RAW_PITCH + (row[36]-row[24])*row[3]//row[2]
    size = 5*0x12DE000
    assert all(end-start == size for start, end in RAW_BANKS)
    for h, gap in [(2912, 1302528), (2940, 385024), (2956, -139264)]:
        need = h*RAW_PITCH+RAW_OFFSET
        stride = align(need, RAW_PITCH)
        assert size-4*stride == gap and need*5 > size
        print(f"RAW {h} need {need}, aligned stride {stride:#x}, "
              f"4-slot bank slack {gap:+d}, unpadded {size-4*need:+d}")
    assert size//4//8192*8192 == 0x1794000
    assert (0x1794000-RAW_OFFSET)//8192 == 2951
    assert 0x1794000-2956*8192 == 0x7C000
    assert size//((2912+top+bottom)*8192) == 3
    assert size//align(RAW_OFFSET+(2912+bottom)*8192,8192) == 3
    assert size-4*3072*7936 == 1400832 and size-4*3072*8192 < 0
    assert 22*0x16AD000-16*11008*2880 == 15851520
    assert 66*7936+128 == 0x7FE80 and 3072*7936 == 0x1740000
    print("7936 x 3072 total rows, stride 0x1740000, offset 0x7fe80, "
          "4 per bank with 1400832 bytes left per bank.")
    print("Conditional symmetric 66-row margins need 3044 rows, 3/bank. "
          "The 7936 pitch permits 2956 at 4/bank.")
    print("Stock 27 accommodates 4176 rows. Stock 28 has 2160 rows. "
          "Repacked 28 allows 16 x 2880, 15851520 bytes left.")


def receipt_reader(path, manifest, prefix=""):
    def get(key, addr, size):
        name = prefix+key
        item, = [r for r in manifest["receipts"] if r["name"] == name]
        data = (path / f"{name}.bin").read_bytes()
        if (int(item["address"], 0) != addr or item["length"] != size
                or item["file"] != f"{name}.bin" or len(data) != size
                or hashlib.sha256(data).hexdigest() != item["sha256"]):
            raise ValueError(f"Bad receipt for {name}")
        return data
    return get


def verify_banks(get, addresses, selected):
    """Compare both bank prefixes and the downstream copy to independent stock data."""
    vector = struct.pack("<11I", 10, *(0x2F3CDC8+i*0x7FE0 for i in range(10)))
    starts = b"".join(struct.pack("<QQ", base+RAW_OFFSET, 0x12DE000-RAW_OFFSET)
                      for base in addresses)
    header = struct.pack("<QQ", 0x8D000000, 0xDA80000)
    count = struct.pack("<I", 10)
    assert get("bank", 0x1A2F3E4, 4) == struct.pack("<I", selected)
    assert get("bank0", 0x1A436EC, 220) == vector+header+starts
    assert get("bank0_n", 0x1A43B28, 4) == count
    assert get("bank1", 0x1A4550C, 220) == bytes(220)
    assert get("bank1_n", 0x1A45948, 4) == bytes(4)
    assert get("vector", 0x2A7CEEC, 44) == (bytes(44) if selected else vector)
    assert get("starts", 0x2A7CF48, 160) == (bytes(160) if selected else starts)
    assert get("count", 0x2A7D348, 4) == (bytes(4) if selected else count)


def verify_playback(ram, path):
    manifest = json.loads((path / "manifest.json").read_bytes())
    assert manifest["phase"] == "downstream"
    get = receipt_reader(path, manifest)
    addresses = struct.unpack_from("<10Q", ram, 0x027445B8)
    verify_banks(get, addresses, selected=1)
    assert get("recorder", 0x2F3BDEC, 4) == b"\xff"*4
    for i, base in enumerate(addresses):
        info = get(f"notice{i}", 0x2F3CDC8+i*0x7FE0, 32)
        assert struct.unpack_from("<IIQ", info) == (i, 0, base+RAW_OFFSET)
    print("Playback bank 1 selected, downstream empty. Bank 0 and ten old frame starts persist.")


def verify_contexts(get, addresses):
    """Each read is independent. A moving source may differ from both contexts."""
    first, = struct.unpack("<I", get("first", 0x2FA30C8, 4))
    message, = struct.unpack("<I", get("message", 0x2D6A994, 4))
    slots = []
    for name, addr in (("source", 0x2A1D1E0), ("s0_ctx_raw", first+56), ("f_ctx_raw", message+56)):
        region, va, start, base, *geometry = struct.unpack("<IIQQ6I", get(name, addr, 48))
        index = addresses.index(base)
        assert region == 1+index%2 and start == base+RAW_OFFSET
        assert va == (base if region == 1 else 0xD3000000+base-0x101000000)
        assert geometry == [0x1140000, 8192, 7774, 2208, 0x20001, 0]
        slots.append(index)
    return slots


def verify_recording(ram, path, phase):
    """Check only the named metadata receipts from the saved three-snapshot run."""
    manifest = json.loads((path / "manifest.json").read_bytes())
    assert manifest["phase"] == phase
    addresses = struct.unpack_from("<10Q", ram, 0x027445B8)
    frames = bytearray()
    for stage in range(3):
        get = receipt_reader(path, manifest, f"rec{stage}_")
        assert get("request", 0x35059E4, 1) == (b"\x5b" if stage else b"\x72")
        assert get("pool_mode", 0x399B348, 1) == b"\x05"
        assert get("pool_state", 0x2FECD64, 1) == b"\x06"
        assert get("objects", 0x329FDA8, 52) == bytes(52)
        assert get("published", 0x329FDF0, 160) == bytes(160)
        assert get("published_n", 0x32A0200, 4) == bytes(4)
        q = struct.unpack("<24I", get("queue74", 0x2D78090, 96))
        assert q[:3] == (0x2267DE4, 0x2267EB8, 0x2267E84)
        assert q[7] == 10 and q[18] == 0x329FDF0
        for i, base in enumerate(addresses):
            assert q[8+i] == 0x2F3CDC8+i*0x7FE0
            data = get(f"notice{i}", q[8+i], 32)
            if i == 0:
                assert get("assembly", q[8], 192)[:32] == data
            if stage:
                assert struct.unpack("<IIQ4I", data) == (
                    i, 0, base+RAW_OFFSET, 0x04500450, 0x07970797, 8192, 0x1138000)
                frames.extend(data)
            else:
                assert data == bytes(32)
        if phase == "cinema_dci":
            verify_banks(get, addresses, selected=0)
            print(f"DCI rec{stage} bank 0 and downstream each match all ten addresses and sizes.")
        slots = verify_contexts(get, addresses) if stage else []
        print(f"{phase} rec{stage} command 0x1448 count 10, sampled staging bytes zero, "
              f"{10 if stage else 0}/10 matching notices, source/first/message slots {slots}")
    return frames


def build_notice_check(directory):
    """Compile one freestanding ARM function. Reject unresolved code relocations."""
    obj = directory / "guard.o"
    source = Path(__file__).with_name("trace_movie_pools_guest.c")
    subprocess.run(["clang", "--target=armv7-none-eabi", "-mcpu=cortex-a7", "-marm",
                    "-mfloat-abi=soft", "-O2", "-ffreestanding", "-std=c11",
                    "-Wall", "-Wextra", "-Werror", "-c", source, "-o", obj], check=True)
    elf = obj.read_bytes()
    assert elf[:6] == b"\x7fELF\x01\x01" and struct.unpack_from("<HH", elf, 16) == (1, 40)
    start, = struct.unpack_from("<I", elf, 32)
    width, count = struct.unpack_from("<HH", elf, 46)
    assert width == 40
    sections = [struct.unpack_from("<10I", elf, start+width*i) for i in range(count)]
    idx, = [i for i, s in enumerate(sections) if s[2] & 4 and s[5]]
    section = sections[idx]
    assert not any(s[1] in (4, 9) and s[7] == idx for s in sections)
    symbols, = [s for s in sections if s[1] == 2]
    table = elf[symbols[4]:symbols[4]+symbols[5]]
    funcs = [(v, n) for _, v, n, kind, _, sec in struct.iter_unpack("<IIIBBH", table)
             if sec == idx and kind & 15 == 2]
    assert funcs == [(0, section[5])]
    return elf[section[4]:section[4]+section[5]]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ram", type=Path)
    parser.add_argument("--include", type=Path)
    parser.add_argument("--lib", type=Path)
    parser.add_argument("--json", type=Path, help="Save descriptor, alias and layout inventory")
    parser.add_argument("--capture", type=Path, action="append", default=[],
                        help="Check movie_directory, movie_static, prevnext or lvroutes. Repeatable.")
    parser.add_argument("--uhd", type=Path,
                        help="Check rec0..2 from a saved queue74/ten-notice UHD run")
    parser.add_argument("--dci", type=Path, help="Check a saved DCI run with both bank receipts")
    parser.add_argument("--downstream", type=Path, help="Check saved Playback bank receipts")
    parser.add_argument("--static-only", action="store_true", help="No compilation or Unicorn")
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run without -O so the regression assertions are active")
    ram = args.ram.read_bytes()
    if hashlib.sha256(ram).hexdigest() != SHA256:
        parser.error("Unexpected stock RAM SHA256. See docs/JPEG_WRITER.md")
    for path in args.capture:
        verify_capture(ram, path)
    if args.downstream:
        verify_playback(ram, args.downstream)
    frames = b""
    if args.uhd:
        frames += verify_recording(ram, args.uhd, "cinema_uhd")
    if args.dci:
        frames += verify_recording(ram, args.dci, "cinema_dci")
    limits(ram)
    alternate_modes(ram)
    report = {"sha256": SHA256, "modes": {}}
    plans = bytearray()
    distinct = set()
    for mode in MOVIE_MODES:
        directory, slots = read_mode(ram, mode)
        distinct.update(s.descriptor for s in slots)
        results, aliases = inspect_movie(ram, mode, slots)
        record = {"directory": directory, "stock": [asdict(s) for s in slots],
                  "false_low32_aliases": aliases, "guest_only": []}
        for result in results:
            first = result[0]
            plans += struct.pack("<5I", first.kind, len(result), first.lines, first.size, first.pitch)
            item = {"bases": [s.base for s in result], "kind": first.kind,
                    "lines": first.lines, "stride": first.size, "pitch": first.pitch}
            for s in result:
                plans += struct.pack("<Q", s.base)
            if first.kind == 25:
                item["offset"] = 66*first.pitch+128
                item["original_pointer_owners"] = stale_addresses(slots, result)
            record["guest_only"].append(item)
        report["modes"][mode] = record
    assert len(distinct) == 406
    print("406 distinct descriptor records across 956 references. "
          "All RAW and output candidate pairs disjoint from retained reservations.")
    if args.json:
        args.json.write_text(json.dumps(report, indent=2)+"\n")
    if args.static_only:
        print("Static checks only. ARM consumers skipped.")
        return
    sys.stdout.flush()
    includes = ["-I", args.include] if args.include else []
    with tempfile.TemporaryDirectory() as temp:
        exe = Path(temp) / "trace_movie_pools"
        subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", *includes,
                        Path(__file__).with_suffix(".c"), args.lib or "-lunicorn",
                        "-lm", "-o", exe], check=True)
        guard = build_notice_check(Path(temp))
        print(f"ARM notice check {len(guard)} bytes, SHA256 {hashlib.sha256(guard).hexdigest()}",
              flush=True)
        subprocess.run([exe, args.ram], check=True,
                       input=struct.pack("<II", len(guard), len(frames))+guard+frames+plans)


if __name__ == "__main__":
    main()
