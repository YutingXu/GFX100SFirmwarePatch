# SPDX-License-Identifier: GPL-3.0-only
"""Check static AF relationships in already decoded application pairs. No device I/O."""
import argparse
import hashlib
import json
from pathlib import Path
import struct


def signed(x, bits):
    sign = 1 << (bits-1)
    return (x & (sign-1)) - (x & sign)


def require(test, step):
    if not test:
        raise ValueError(f"Unsupported AF application layout at {step}")


class App:
    def __init__(self, data):
        require(len(data) >= 32, "header")
        self.base, size, entry = struct.unpack_from("<3Q", data, 8)
        require(self.base % 4096 == size % 4 == 0 and size <= len(data)
                and self.base <= entry < self.base+size, "initialized extent")
        self.data = data[:size]

    def word(self, p):
        require(p >= 0 and p+4 <= len(self.data) and p % 4 == 0, "instruction")
        return struct.unpack_from("<I", self.data, p)[0]

    def address(self, p):
        # Adjacent ADRP and unshifted ADD with the same base register.
        a, b = self.word(p), self.word(p+4)
        require(a & 0x9f000000 == 0x90000000 and b & 0xffc00000 == 0x91000000
                and a & 31 == b >> 5 & 31, "address pair")
        pages = signed((a >> 5 & 0x7ffff) << 2 | (a >> 29 & 3), 21)
        return (p & ~4095) + pages*4096 + (b >> 10 & 4095)

    def reference(self, literal):
        require(self.data.count(literal) == 1, f"unique {literal!r}")
        target = self.data.index(literal)
        hits = []
        for i, (u,) in enumerate(struct.iter_unpack("<I", self.data)):
            if u & 0xffc00000 == 0x91000000 and (u >> 10 & 4095) == target & 4095 and i:
                p = 4*i-4
                a = self.word(p)
                if a & 0x9f000000 == 0x90000000 and a & 31 == u >> 5 & 31:
                    if self.address(p) == target:
                        hits.append(p)
        require(len(hits) == 1, f"address reference for {literal!r}")
        return hits[0]

    def task(self, name):
        target = self.reference(name.encode()+bytes(1))
        ids = []
        for p in range(max(4, target-4096), target, 4):
            u = self.word(p)
            if u & 0xff00001f == 0x54000000 and p+4*signed(u >> 5, 19) == target:
                compare = self.word(p-4)
                require(compare & 0xffc003ff == 0x7100001f, "task name switch")
                ids.append(compare >> 10 & 4095)
        require(len(ids) == 1, name)
        return ids[0]

    def immediate(self, p, register):
        u = self.word(p)
        require(u & 0xffe0001f == 0x52800000 | register, "MOVZ")
        return u >> 5 & 65535

    def call(self, p, app):
        u = self.word(p)
        require(u >> 26 == 0x25, "direct call")
        dest = self.base + p + 4*signed(u, 26) - app.base
        app.word(dest)
        return dest


def signature(app, start, count):
    """Comparison only. Ignore address-page fields and direct call displacements."""
    digest = hashlib.sha256()
    for p in range(start, start+4*count, 4):
        u = app.word(p)
        if u & 0x9f000000 == 0x90000000:
            u &= 0x9f00001f
        elif u >> 26 == 0x25:
            u &= 0xfc000000
        elif (u & 0xffc00000 == 0x91000000 or u & 0x3b000000 == 0x39000000):
            if p > start and app.word(p-4) & 0x9f000000 == 0x90000000:
                u &= 0xffc003ff
        digest.update(struct.pack("<I", u))
    return digest.hexdigest()


def audit(first, second):
    """A narrow check of the six layouts in AF_MEASUREMENTS.md. Offsets are bytes."""
    task, lens = first.task("TSK_DIRECT_AF"), first.task("TSK_LENSDC")
    name = second.reference(b"directaf\0")
    entry = second.address(name+72)
    require(second.immediate(name+16, 0) == second.immediate(name+44, 0) ==
            second.immediate(entry+0x3b8, 24) == task, "registration and dispatch")
    events = [second.immediate(entry+offset, reg) for offset, reg in
              ((1000, 1), (1012, 1), (56, 21), (956, 19))]
    require(events == list(range(events[0], events[0]+4)), "four event IDs")
    helper = second.call(entry+0x224, second)
    duration = second.call(entry+0x170, first)
    low = first.immediate(duration+4, 1)
    high = first.word(duration+8)
    require(high & 0xffe0001f == 0x72a00001, "duration constant")
    lens_path = second.call(entry+0x240, first)
    require(first.immediate(lens_path+0x64, 0) == first.immediate(lens_path+0xe4, 0)
            == lens and first.call(lens_path+0x68, first) == first.call(lens_path+0xe8, first),
            "lens task calls")
    start = second.reference(b"CHASE_POSITION_X(")
    end = second.reference(b"\tCHASE_INIT_TRACKER_StartTime:")
    require(start < end < start+16384, "chase labels")
    words = [second.word(p) for p in range(start, end, 4)]
    loads = [4*(u >> 10 & 4095) for u in words if u & 0xffc00000 == 0xb9400000]
    return dict(direct_task=task, lens_task=lens, dispatch_offset=hex(entry),
                events=events, helper_offset=hex(helper), lens_path_offset=hex(lens_path),
                duration_limit=low + ((high >> 5 & 65535) << 16),
                interpolation_sha256=signature(second, helper, 74),
                dispatcher_sha256=signature(second, entry, 277),
                payload_bytes=first.immediate(lens_path+0xc8, 1),
                chase_words=len(words), chase_csel=sum(u & 0xffe00c00 == 0x1a800000 for u in words),
                chase_load_offsets=[v for v in loads if 1320 <= v <= 1332])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pair", type=Path, nargs=2, help="decoded first and second components")
    args = parser.parse_args()
    print(json.dumps(audit(*(App(p.read_bytes()) for p in args.pair)), indent=2))
