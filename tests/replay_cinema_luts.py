# SPDX-License-Identifier: GPL-2.0-only
"""Check captured cinema LUTs against the production builder on both host and ARM.

Run from a GFX100SFirmwarePatch clone. Takes the completed HLG and series
directories, and any number of local card directories. No hardware access.
"""
from pathlib import Path
import argparse
import struct
import json
import subprocess
import tempfile
import sys
from hashlib import sha256

sys.path.insert(0,str(Path.cwd()))
from packer.menu_builder import Elf32Image
import verify

C_SOURCE = """#include <stdio.h>
#include <stdint.h>
#include "pro_cinema_log_luts.h"
int main(void) {
    uint16_t data[4096*4];
    for (unsigned k=1;k<7;++k) {
        ProCinemaLogProfile p = pro_log_menu_profile(k);
        if(!pro_log_build_hw_3dlut_12b(p, data, 0))return 2;
        if(fputc(p,stdout)==EOF || fwrite(data,1,sizeof(data),stdout)!=sizeof(data))return 3;
    }
    return 0;
}
"""
NAMES = ["", "aces", "log14", "log15", "hlg", "log12", "param"]
SIZE = 32768

def host(exe, contraction):
    subprocess.run(["clang","-std=c11","-O2","-ffp-contract="+contraction,"-I","payload/src",
                    "-x","c","-","payload/src/pro_cinema_log_luts.c","-o",str(exe)],
                    input=C_SOURCE.encode(),check=True)
    data=subprocess.check_output([str(exe)])
    assert len(data)==6*(SIZE+1)
    return {i+1: v for i,v in enumerate(struct.iter_unpack("<B32768s",data))}

def arm(exe, card, expected):
    errors,_ = verify.verify_card_dir(card)
    assert not errors,errors
    package=(card/"ffboot.bin").read_bytes()
    boot=package[verify.HYB2_OFFSET:]
    for slot, base, code in zip("ab",(0xe80000,0xf80000),verify.hyb2_slots(boot)):
        path=card/"_build"/f"gfx100s_pro_slot_{slot}.elf"
        image=path.with_suffix(".bin").read_bytes()
        assert image == code
        elf=Elf32Image(path)
        symbol="pro_log_build_hw_3dlut_12b"
        fn=elf.syms[symbol]
        assert image[fn-base:fn-base+elf.sym_sizes[symbol]] == elf.read_va(fn,elf.sym_sizes[symbol])
        data=subprocess.check_output([str(exe)],input=struct.pack("<III",base,fn,len(image))+image)
        assert len(data)==6*SIZE
        for profile, blob in expected.values():
            assert data[(profile-1)*SIZE:profile*SIZE]==blob, (slot,profile)
    return dict(boot_sha256=sha256(package).hexdigest(), slots=["a","b"], exact_profiles_per_slot=6)

def capture(directory, tables):
    m=json.loads((directory/"manifest.json").read_bytes())
    assert m["complete"] and m["clip"]["stable"]
    menu=m["profile"]
    profile, lut=tables[menu]
    rows={r["name"]:r for r in m["receipts"]}
    address=int(rows["selected-lut"]["address"],16)
    assert address in (0x880000,0x888000)
    def read(name, addr, size):
        r=rows[name]
        assert r["file"]==name+".bin" and int(r["address"],16)==addr
        b=(directory/r["file"]).read_bytes()
        assert len(b)==r["length"]==size and sha256(b).hexdigest()==r["sha256"]
        return b
    selected=read("selected-lut",address,SIZE)
    assert selected==lut
    hits=[]
    for label in ("rec1_", "rec2_"):
        settings=read(label+"-settings",0x89a228,84)
        assert settings[45]==5 and settings[47]==menu
        assert read(label+"br",0x89e100,4)[0]==36
        assert read(label+"mirrors",0x1c9843c,2)==bytes(2)
        assert read(label+"request",0x035059e4,1)[0]==91
        telemetry=struct.unpack("<9I",read(label+"lut",0x89a3c0,36))
        assert telemetry[3:6]==(8+profile,4,address)
        hits.append(telemetry[:3])
    assert all(0<a<b for a,b in zip(*hits))
    return dict(name=NAMES[menu], file=m["clip"]["name"], menu=menu,
                mode=8+profile, slot=4, hit_deltas=[b-a for a,b in zip(*hits)],
                lut_sha256=sha256(selected).hexdigest(), matched_bytes=SIZE)

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("hlg",type=Path)
    parser.add_argument("series",type=Path)
    parser.add_argument("--card",action="append",type=Path,default=[])
    parser.add_argument("--lib",type=Path)
    parser.add_argument("--include",type=Path,default=Path("../fujimod/crates/emulator-cpu-unicorn/vendor/unicorn/include"))
    a=parser.parse_args()
    if not __debug__ or (a.card and not a.lib):parser.error("Use assertions and supply --lib when testing cards")
    with tempfile.TemporaryDirectory() as temp:
        exe=Path(temp)/"builder"
        tables=host(exe,"off")
        assert tables==host(exe,"fast")
        assert set(index for index,lut in tables.values())==set(range(1,7))
        cards=[]
        if a.card:
            subprocess.run(["clang","-std=c11","-O2","-I",str(a.include),
                            str(Path(__file__).with_name("replay_cinema_luts.c")),str(a.lib),
                            "-lm","-pthread","-o",str(exe)],check=True)
            cards=[arm(exe,card,tables) for card in a.card]
        series=json.loads((a.series/"results.json").read_bytes())
        dirs=[a.hlg]+[a.series.parent/(a.series.name+"-"+x["name"]) for x in series]
        records=[capture(d,tables) for d in dirs]
        assert {r["name"] for r in records}==set(NAMES[1:])
        assert len({r["lut_sha256"] for r in records})==len(records)==6
        print(json.dumps(dict(host_fp_modes=["off","fast"],cards=cards,observations=records,
            hit_order=["route","get_ptr","get_count"], matched_bytes=SIZE*len(records),
            scope="Each selected table was read once before recording. Two later records confirm "
                  "the same pointer and advancing counters. These data cannot prove the downstream pixel response."),indent=2))
if __name__=="__main__":main()
