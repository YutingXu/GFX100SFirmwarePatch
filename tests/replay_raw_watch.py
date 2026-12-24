"""Replay saved GFX100S 2.13 movie metadata through the packaged LCD observer.
V3 treats eFlogOut and eModeHdmiRawOut as distinct bytes. Older observers
retain their original v1/v2 expectations for archived firmware tests.
Run with PYTHONPATH=. from the repository root and assertions enabled.
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import verify
from packer.menu_builder import Elf32Image
from trace_movie_pools import SHA256, receipt_reader, verify_recording

MIRROR = 0x01C9843C
ROUTES = ((0, 0), (1, 0), (4, 0), (3, 0), (2, 0),
          (5, 1), (6, 1), (7, 1), (5, 2), (6, 2), (7, 2))
LAYOUTS = (("g_pro_raw_watch", 256), ("g_pro_raw_watch_v2", 340),
           ("g_pro_raw_watch_v3", 268))
SOURCE = 0x02A1D1E0
REC = 0x02F3BDEC
NOTICE = 0x02F3CDC8
SOURCES = [
    ("recorder", REC, 4), ("pool_state", 0x02FECD64, 1), ("first", 0x02FA30C8, 4),
    ("cfg", 0x02F3C878, 64), ("request", 0x035059E4, 1), ("source", SOURCE, 48),
    *((f"notice{i}", NOTICE+i*0x7fe0, 32) for i in range(10)),
]


def frames(ram, path, phase):
    assert len(verify_recording(ram, path, phase)) == 640
    manifest = json.loads((path / "manifest.json").read_bytes())
    for idx in (1, 2):
        get = receipt_reader(path, manifest, f"rec{idx}_")
        sample = {addr: get(key, addr, size) for key, addr, size in SOURCES}
        pair = None
        if any(r["name"] == f"rec{idx}_mirrors" for r in manifest["receipts"]):
            pair = list(get("mirrors", MIRROR, 2))
        src = struct.unpack("<12I", sample[SOURCE])
        start, base = struct.unpack_from("<QQ", sample[SOURCE], 8)
        selected, = [i for i in range(10)
                     if struct.unpack_from("<Q", sample[NOTICE+i*0x7fe0], 8)[0] == start]
        width, height, fps = struct.unpack_from("<3H", sample[0x02F3C878], 20)
        assert (width, height, fps) == (3840 if phase=="cinema_uhd" else 4096, 2160, 2997)
        pitch, span = struct.unpack_from("<II", sample[NOTICE+selected*0x7fe0], 24)
        assert src[6] == src[7]*src[9] and span == pitch*2204 and src[9]==2208
        assert start-base==0x84080 and src[1]+start-base <= 0xffffffff
        yield sample, [width, height, fps, 91, *src[1:11], pitch, span], dict(
            phase=phase, capture=idx, selected_slot=selected, source_va=hex(src[1]),
            source_bank=src[0], physical_base=hex(base), physical_start=hex(start),
            candidate_pixel_va=hex(src[1]+start-base), offset=start-base,
            active_row_bytes=src[8], stride=src[7], rows=src[9], notice_rows=span//pitch,
            notice_count=10, observed_pair=pair, source_sha256=hashlib.sha256(sample[SOURCE]).hexdigest())


def packet(data, flip=False):
    return struct.pack("<II", len(data), flip)+b"".join(
        struct.pack("<II", k, len(v))+v for k, v in data.items())


def verify_routes(ram):
    """Join 2.13 menu 0x599 display keys to the separate commit table."""
    count, menu, keys = struct.unpack_from("<HI12xI", ram, 0x01537672)
    assert (count, menu, keys) == (11, 0x599, 0x015373d0)
    rows = {key: (route, mode) for key, route, mode in
            struct.iter_unpack("<IBBxx", ram[0x01587530:0x01587530+8*count])}
    assert set(rows) == set(range(count))
    order = [struct.unpack_from("<I", ram, keys+8*i)[0] for i in range(count)]
    assert tuple(rows[key] for key in order) == ROUTES


def v3_cases(saved):
    """Generate guest writes and a separate cumulative reference for every record."""
    steps, expected, cases = [], [], []
    header = [0]*4
    buckets = [[0]*20 for _ in range(3)]
    routes = [0]*3

    def add(kind, pair=None, source=3, flip=0):
        sample, fields, info = saved[source]
        if pair is None:
            data = {REC: bytes(4)}
        else:
            route, mode = pair
            data = {**sample, MIRROR: bytes(pair)}
            header[0] += 2
            header[1] = 3
            if pair not in ROUTES:
                header[2] += 1
            elif flip:
                header[3] += 1
            else:
                routes[mode] = route
                b = buckets[mode]
                if kind == "unmatched":
                    data[SOURCE] = bytes(48)
                    fields = [*fields[:4], *([0]*12)]
                    b[3] += 1
                else:
                    b[2] |= 1 << info["selected_slot"]
                if b[0] and b[9:11] != fields[5:7]:
                    b[1] += 1
                b[0] += 1
                b[4:] = fields
        cases.append(dict(kind=kind, pair=pair, input=source if pair is not None else None))
        steps.append(packet(data, flip))
        expected.append(tuple(header + sum(buckets, []) + routes))

    add("idle")
    # Cover near-boundary values and the byte limits, including pairs (1,1)
    # and (2,2) previously mistaken for valid HDMI RAW configuration.
    for route in range(9):
        for mode in range(4):
            if (route, mode) not in ROUTES:
                add("invalid", (route, mode))
    for pair in ((255, 0), (5, 255), (255, 255)):
        add("invalid", pair)
    add("torn_source", (0, 0), flip=1)
    add("torn_route_off", (1, 0), flip=2)
    add("torn_hdmi", (5, 1), flip=3)
    add("torn_route_raw", (5, 1), flip=4)
    for pair in ROUTES:
        for source in range(len(saved)):
            add("injected", pair, source)
    add("stopped")
    add("unmatched", (7, 2))
    for source, (_, _, info) in enumerate(saved):
        pair = info["observed_pair"]
        if pair is None:
            add("fallback", (1, 0), source)
        else:
            assert tuple(pair) in ROUTES, "unexpected setting in recording receipt"
            add("recorded", tuple(pair), source)
    add("stopped")
    assert len(steps) == 84 and expected[-1][:4] == (162, 3, 28, 4)
    return steps, expected, cases


def execute(exe, elf, code, base, saved):
    writer=elf.syms["pro_raw_observe"]
    (version, symbol, size), = [(v, name, n) for v, (name, n) in enumerate(LAYOUTS, 1)
                               if name in elf.syms]
    v2=version==2
    addr=elf.syms[symbol]
    assert elf.sym_sizes[symbol]==size and base<=addr<=base+len(code)-size
    # Verify the linked display hook calls the same observer we exercise.
    hook="gfx_pro_osd_hook_from_lcdc1"
    start=elf.syms[hook]
    calls=[pc for pc in range(start, start+elf.sym_sizes[hook], 4)
           if struct.unpack_from("<I",code,pc-base)[0]==0xeb000000|(((writer-pc-8)//4)&0xffffff)]
    assert len(calls)==1, calls

    def run(steps):
        stdin=struct.pack("<5I",base,len(code),writer,addr,size)+code+b"".join(steps)
        out=subprocess.run([exe],input=stdin,stdout=subprocess.PIPE,check=True).stdout
        assert len(out)==len(steps)*size
        return out, list(struct.iter_unpack(f"<{size//4}I",out))

    if version==3:
        steps, expected, cases = v3_cases(saved)
        out, results = run(steps)
        for i, (record, reference) in enumerate(zip(results, expected, strict=True)):
            assert record == reference, (i, cases[i], record, reference)
        assert results[77]==results[76] and results[83]==results[82]
        return out, hex(calls[0]), size

    # Preserve the exact legacy v1 and v2 serial replay, including the old
    # equal-byte interpretation and v2's fourth unclassified bucket.
    steps=[packet({REC: bytes(4)})]
    last=saved[-1][0]
    steps.append(packet({**last,MIRROR:bytes((3 if v2 else 1,2))}))
    steps.append(packet({MIRROR:b"\x03\x03"}))
    steps.append(packet({MIRROR:b"\x00\x00"}, True))
    for mode in range(3):
        for sample, _, _ in saved:
            steps.append(packet({**sample,MIRROR:bytes([mode]*2)}))
    steps.append(packet({REC:bytes(4)}))
    # A nonmatching start must not be counted as a valid notice.
    steps.append(packet({**last,SOURCE:bytes(48)}))
    if v2:
        # Change the menu during a descriptor read. The pair must stay unpublished.
        steps.append(packet({**last,MIRROR:bytes((1,0))},2))
        for sample,_,info in saved:
            pair=info["observed_pair"] or [1,0]
            assert pair==[1,0], "Expected the ordinary unequal-pair control"
            steps.append(packet({**sample,MIRROR:bytes(pair)}))
        # Keep the old descriptor resident to check stale data on stop.
        steps.append(packet({REC:bytes(4)}))
    out, results = run(steps)
    assert not any(results[0])
    expected=[0]*(size//4-4)
    assert results[1]==(2,version,1,0,*expected) and results[2]==(4,version,2,0,*expected)
    assert results[3]==(6,version,2,1,*expected)
    j=4
    for mode in range(3):
        mask=changes=0
        prev=None
        for n, (_, fields, info) in enumerate(saved,1):
            slot=info["selected_slot"]
            changes+=int(prev is not None and prev!=slot)
            mask|=1<<slot
            prev=slot
            expected[20*mode:20*(mode+1)] = [n,changes,mask,0,*fields]
            assert results[j]==(j*2,version,2,1,*expected), (j,results[j],expected)
            j+=1
    assert results[16]==results[15]
    assert results[17][47]==1 and results[17][62:64]==(0,0)
    if v2:
        assert results[18]==(34,2,3,2,*results[17][4:])
        assert not any(results[18][64:])
        mask=changes=0
        prev=None
        for n,(_,fields,info) in enumerate(saved,1):
            slot=info["selected_slot"]
            changes+=int(prev is not None and prev!=slot)
            mask|=1<<slot
            prev=slot
            assert results[18+n]==(34+2*n,2,3+n,2,*results[17][4:64],
                                   n,changes,mask,0,*fields,1)
        assert results[23]==results[22]
    return out, hex(calls[0]), size


def main():
    p=argparse.ArgumentParser(description=__doc__)
    for name in ("build","stock_ram","uhd","dci","out"):
        p.add_argument(name, type=Path)
    p.add_argument("--include",type=Path)
    p.add_argument("--lib",type=Path)
    a=p.parse_args()
    if not __debug__: p.error("Assertions are required")
    ram=a.stock_ram.read_bytes()
    assert hashlib.sha256(ram).hexdigest()==SHA256
    assert b"eFlogOut" in ram[0x158d904:0x158d924]
    assert b"eModeHdmiRawOut" in ram[0x158d944:0x158d964]
    verify_routes(ram)
    saved=[*frames(ram,a.uhd,"cinema_uhd"),*frames(ram,a.dci,"cinema_dci")]
    errors,_=verify.verify_card_dir(a.build.parent)
    assert not errors, errors
    image=(a.build.parent/"ffboot.bin").read_bytes()
    boot=image[verify.HYB2_OFFSET:]
    slots=verify.hyb2_slots(boot)
    calls={}
    with tempfile.TemporaryDirectory() as tmp:
        exe=Path(tmp)/"watch"
        subprocess.run(["clang","-std=c11","-Wall","-Wextra","-Werror","-O2",
                        *(["-I",a.include] if a.include else []),Path(__file__).with_name("arm_raw_watch.c"),
                        a.lib or "-lunicorn","-o",exe],check=True)
        outputs=[]
        for i,slot in enumerate("ab"):
            name=a.build/f"gfx100s_pro_slot_{slot}"
            code=slots[i]
            assert code==name.with_suffix(".bin").read_bytes()
            output,calls[slot],size=execute(exe,Elf32Image(name.with_suffix(".elf")),code,
                                       0xe80000+i*0x100000,saved)
            outputs.append(output)
        assert outputs[0]==outputs[1]
    if size in (268,340):
        if a.out.suffix.lower() != ".json": p.error("Use a .json output with the v2/v3 observer")
        a.out.with_suffix(".bin").write_bytes(outputs[0])
    report=dict(ffboot_sha256=hashlib.sha256(image).hexdigest(),lcd_observer_call_sites=calls,
                camera_access=False, hdmi_handshake_verified=False, source_pixels_read=False,
                scope="Equal menu pairs injected in the guest. The unclassified controls use the observed pair when present.",
                record_bytes=size,
                inputs=[s[2] for s in saved], notices=40, cases_per_slot=len(outputs[0])//size,
                slots=["a","b"], results_sha256=hashlib.sha256(outputs[0]).hexdigest())
    if size==268:
        report.update(version=3, routes=ROUTES, cases=v3_cases(saved)[2],
                      scope="Pairs are [eFlogOut, eModeHdmiRawOut]. Only recorded cases use both "
                            "receipt bytes. Injected pairs test routing, not HDMI negotiation.")
    a.out.write_text(json.dumps(report,indent=2)+"\n")
    print(f"Both LCD observers matched {report['cases_per_slot']} checks per slot ({size} bytes per record).")


if __name__=="__main__":
    main()
