"""Check passive post-save JPEG fields against a saved RAW job and compression receipt."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct


def require(ok, message):
    if not ok:
        raise ValueError(message)


def receipt(path, refs=None):
    """Return numeric metadata only. Never resolve pointers from a capture."""
    suffix = "-jobfields.json"
    require(path.name.endswith(suffix), "Expected a jobfields receipt")
    if refs is None:
        refs = path.with_name(path.name[:-len(suffix)] + "-refs.json")
    require(refs.name.endswith("-refs.json"), "Expected a matching refs receipt")
    stem = refs.name[:-len("-refs.json")]
    source = json.loads(path.read_bytes())
    ref = json.loads(refs.read_bytes())
    trace = json.loads(refs.with_name(stem + "-post-trace.json").read_bytes())
    base = source["base"]
    require(base == "0x7fb00000" and int(source["l1"], 0) == 0x7f056c16 and
            source["stable"] is True and source["first"] == source["last"] and
            ref["table"] == [base, base] and ref["job"] == trace["job"],
            "Unstable or unrelated job slot")

    def saved(label, size):
        item = trace[label + "_source"]
        name = f"{stem}-post-{label}.bin"
        require(item["file"] == name, "Unexpected trace filename")
        data = refs.with_name(name).read_bytes()
        require(len(data) == size and hashlib.sha256(data).hexdigest() == item["sha256"],
                f"Bad {label} trace digest")
        return struct.unpack("<" + str(size//4) + "I", data)

    job = saved("job", 52)
    watch = saved("lsraw", 96)
    require(job[0] and not job[0] % 2 and job[0] == ref["job"]["sequence"] and
            job[1:4] == (1, 1, 0) and job[4] + (job[5] << 32) == int(ref["job"]["raw_address"], 0)
            and job[6:] == (23616, 23616, 8754, 0, 0, 1, 1), "Unexpected pre-compression RAW job")
    require(watch[0] == job[0] == trace["lsraw"]["seq"] and
            watch[1] == 1 and watch[2] == trace["lsraw"]["calls"] and watch[5] and watch[6] and
            watch[12:16] == (11808, 8754, 11808, 12288) and watch[17] == 1 and
            0 < watch[7] <= watch[20], "Invalid lossless compression receipt")
    values = {}
    for offset, text in source["first"].items():
        start, data = int(offset, 0), bytes.fromhex(text)
        require(0 <= start < start + len(data) <= 0x7680, "Out-of-range receipt")
        for pos, value in enumerate(data, start):
            require(values.setdefault(pos, value) == value, "Inconsistent overlapping ranges")

    def read(addr, size=1):
        return int.from_bytes(bytes(values[i] for i in range(addr, addr+size)), "little")

    require(read(0x38) == 2 and read(0x40, 8) == read(0x48, 8) and
            read(0x40, 8) != job[4] + (job[5] << 32) and read(0x50, 4) == watch[7] and
            (read(0x54, 4), read(0x58, 4), read(0x5c, 4)) == (*job[6:8], 8921) and
            read(0x54, 4) * read(0x5c, 4) == watch[20] and
            read(0xe90) == job[12], "Post-save descriptor does not match the RAW strip")
    require(read(0x41a8, 4) == 0x86000000 and read(0x41b0, 8) == 0x169000000 and
            read(0x41b8, 4) > 0 and read(0x41c8, 12) == 0, "Expected one JPEG fragment")
    # Only the observed routing flags are transferred to the isolated job.
    # Replace the nonzero diagnostic pointer with a boolean. No camera
    # address or filename enters the replay from this receipt.
    flags = [(0x8c8, 0), (0x8ca, 0), (0x8cc, 0x23), (0x906, 2), (0x935, 0),
             (0x958, 0), (0x959, 1), (0x416f, 0), (0x4171, 0), (0x4194, 1),
             (0x4195, 1), (0x4197, 0), (0x4198, 0), (0x5424, 1), (0x5e6a, 5)]
    require(all(read(offset) == expected for offset, expected in flags) and
            read(0xe64, 4) == 0 and read(0x53f4, 4) == 1, "Unrecognized save route")
    complete = 0x3fd4 in values and 0xcd9 in values
    if complete:
        require(read(0x3fd4, 4) and not read(0xcd9), "Unrecognized diagnostic branch")
    file_number = None
    if 0x5141 in values or 0x4330 in values:
        def name(start):
            return bytes(values[i] for i in range(start, start+48)).split(b"\0", 1)[0]
        stem = name(0x5141)
        require(re.fullmatch(rb"B:\\DCIM\\[0-9]{3}_FUJI\\DSCF[0-9]{4}", stem)
                and name(0x4330) == stem + b".JPG", "JPEG alias did not match the saved name")
        file_number = int(stem[-4:])
        require(read(0x8d8) == 0 and read(0xc87) == 1, "Unexpected alias flags")
        flags.extend([(0x8d8, 0), (0xc87, 1)])
    return dict(sequence=job[0], strip_bytes=watch[7], jpeg_bytes=read(0x41b8, 4),
                raw_class=job[2], saved_class=read(0x38), route=read(0x4195),
                complete=complete, file_number=file_number, flags=flags)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fields", type=Path, nargs="+")
    parser.add_argument("--refs", type=Path, help="Explicit trace for the first passive read")
    parser.add_argument("--files", type=Path, help="Optional complete card filename-to-size listing for this series")
    args = parser.parse_args()
    items = [(path, receipt(path, args.refs if i == 0 else None)) for i, path in enumerate(args.fields)]
    items.sort(key=lambda pair: pair[1]["sequence"])
    if args.files:
        files = json.loads(args.files.read_bytes())
        stems = sorted(k[:-4] for k in files if re.fullmatch(r"DSCF[0-9]{4}\.JPG", k))
        require(len(stems) == len(items) and len(files) == 2*len(stems), "Expected one pair per job")
        for i, (stem, (_, item)) in enumerate(zip(stems, items)):
            require(item["sequence"] == items[0][1]["sequence"] + 2*i and
                    item["file_number"] in (None, int(stem[-4:])) and
                    files[stem+".JPG"] == item["jpeg_bytes"] and
                    files[stem+".RAF"] > item["strip_bytes"], "Card listing differs from job series")
            item.update(jpeg=stem+".JPG", raf_minus_strip=files[stem+".RAF"]-item["strip_bytes"])
    for path, item in items:
        item.pop("flags")
        print(path.name, json.dumps(item))


if __name__ == "__main__":
    main()
