"""Replay all Playback tests through the four hooks in the actual card image."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from packer.menu_builder import Elf32Image, TRIAL_GROUPS, TRIAL_PARENT, TRIAL_FIRST
import verify

PLAYBACK = 0x01526030
MENU = 0x00860000


def check_names(data, entries, props):
    def word(p):
        assert MENU <= p <= MENU+len(data)-4
        return struct.unpack_from("<I",data,p-MENU)[0]

    def title(p):
        start = word(p)-MENU
        assert 0 <= start < len(data)
        return data[start:data.index(0,start)].decode("ascii")

    found = set()
    for i in range(40):
        value = word(entries+8*i)
        if value == 0x7ffffffe:
            break
        g = value-TRIAL_PARENT
        if not 0 <= g < len(TRIAL_GROUPS):
            continue
        assert g not in found
        found.add(g)
        label, actions = TRIAL_GROUPS[g]
        assert title(props+48*i+4) == label
        child = word(entries+8*i+4)
        assert word(child+4) == TRIAL_FIRST+g
        labels = word(child+24)
        for j,(short,long) in enumerate(actions,1):
            assert title(labels+48*j+4)==short and title(labels+48*j+8)==long
        for j,expected in enumerate(("RUN","PASS","FAIL"),len(actions)+1):
            assert title(labels+48*j+4)==expected
    assert len(found)==len(TRIAL_GROUPS)


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("ram",type=Path)
    ap.add_argument("build",type=Path)
    ap.add_argument("--out",type=Path,required=True)
    ap.add_argument("--lib",type=Path)
    ap.add_argument("--include",type=Path)
    args=ap.parse_args()
    if not __debug__:
        ap.error("Requires Python assertions")
    ram=args.ram.read_bytes()
    if hashlib.sha256(ram).hexdigest()!="b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48":
        ap.error("Expected the zero-based GFX100S 2.13 RAM image")
    card=args.build.parent
    errors,_=verify.verify_card_dir(card)
    if errors:
        raise ValueError(errors)
    manifest=json.loads((card/"manifest.json").read_bytes())
    if manifest.get("feature_tests") is not True:
        ap.error("Build with --feature-tests --keep-build")
    boot=(card/"ffboot.bin").read_bytes()[verify.HYB2_OFFSET:]
    header=struct.unpack_from("<20I",boot)
    slots=verify.hyb2_images(boot)
    bases=(verify.SLOT_A_BASE,verify.SLOT_B_BASE,*verify.ROOM_BASES)
    regions={}
    for i in range(header[5]):
        va,size,pos=struct.unpack_from("<3I",boot,header[17]+12*i)
        if not verify.SLOT_B_BASE <= va < verify.SLOT_B_BASE + verify.SLOT_CAP_BYTES:
            regions[va]=boot[pos:pos+size]
    for entry in manifest["regions"]:
        va=int(entry["address"],0)
        if va in bases:
            block=slots[bases.index(va)]
        else:
            block=regions[va]
        assert len(block)==entry["size"] and hashlib.sha256(block).hexdigest()==entry["sha256"]
    regions[PLAYBACK]=ram[PLAYBACK:PLAYBACK+32]
    for lo,hi in ((0x2720000,0x2760000),(0x28d0000,0x28e0000)):
        regions[lo]=ram[lo:hi]
    # The movie table words of every set, all stock while Playback has the movie pools closed.
    src=Path(__file__).resolve().parents[1]/"payload/src"
    words="".join(p.read_text() for p in (src/"pro_gate_words.inc",*sorted(src.glob("pro_movie_words_*.inc"))))
    for a in {int(a,16)&~4095 for a in re.findall(r"\{(0x\w+)u",words)}:
        if not any(lo<=a<lo+len(b) for lo,b in regions.items()):
            regions[a]=ram[a:a+4096]
    edit={}
    for i in range(header[4]):
        va,old,new=struct.unpack_from("<3I",boot,header[16]+12*i)
        assert ram[va:va+4]==struct.pack("<I",old)
        edit[va]=new
    for addr in (0x02298544,0x022b94e0,0x021e7740):
        assert addr not in edit
        regions[addr]=ram[addr:addr+4]
    for addr in (PLAYBACK+20,PLAYBACK+24,0x2170f44,0x21697e4,0x215b650,0x215debc):
        regions[addr]=struct.pack("<I",edit[addr])
    check_names(regions[MENU],edit[PLAYBACK+20],edit[PLAYBACK+24])
    src=Path(__file__).resolve()
    results=[]
    still=[]
    with tempfile.TemporaryDirectory() as tmp:
        exe=Path(tmp)/"trials"
        subprocess.run(["clang","-O2","-std=c11","-Wall","-Wextra","-Werror",
                        *(["-I",args.include] if args.include else []),
                        "-I",src.parents[1]/"payload/src",src.with_name("arm_playback_tests.c"),
                        args.lib or "-lunicorn","-o",exe],check=True)
        for index,name in enumerate("ab"):
            base=0xe80000+index*0x100000
            code=slots[index]
            size=len(code)
            path=args.build/f"gfx100s_pro_slot_{name}"
            assert code==path.with_suffix(".bin").read_bytes()
            elf=Elf32Image(path.with_suffix(".elf"))
            syms=elf.syms
            room=verify.ROOM_BASES[index]
            addresses={**regions,base:code,**({room:slots[2+index]} if slots[2] else {}),0x898ff8:struct.pack("<I",0x899000+1024*index)}
            stream=struct.pack("<4I",base,size,syms["g_pro_trial_results"],syms["g_pro_menu_state"])
            scratch = (("g_pro_trial_scratch",) if "g_pro_trial_scratch" in syms
                       else ("still_work", "trial_layout"))
            allowed = ("g_pro_trial_results", "trial_busy", *scratch, "burst_work")
            stream+=struct.pack("<I",len(allowed))
            for symbol in allowed:
                addr,length=syms[symbol],elf.sym_sizes[symbol]
                assert length and (base<=addr<addr+length<=base+size or
                                   slots[2] and room<=addr<addr+length<=room+verify.ROOM_CAP_BYTES)
                stream+=struct.pack("<2I",addr,addr+length)
            stream+=b"".join(struct.pack("<II",addr,len(b))+b for addr,b in addresses.items())
            file=Path(tmp)/f"trials-{name}.bin"
            watch=Path(tmp)/f"lsraw-watch-{name}.bin"
            assert elf.sym_sizes["g_pro_lsraw_watch"]==96
            stream+=bytes(8)+struct.pack("<3I",syms["g_pro_lsraw_watch"],syms["g_fmt_telem"],
                                          syms["gfx_pro_lsraw_observe_submit"])
            for start,length in ((0x02297b64,0x178),(0x022984dc,0xb0)):
                block=bytearray(ram[start:start+length])
                for addr,new in edit.items():
                    if start<=addr<start+length:
                        struct.pack_into("<I",block,addr-start,new)
                stream+=block
            subprocess.run([exe,file,watch],input=stream,check=True)
            still.append(watch.read_bytes())
            results.append(file.read_bytes())
    assert results[0]==results[1] and len(results[0])==288*len(TRIAL_GROUPS)
    args.out.mkdir(parents=True,exist_ok=True)
    assert still[0]==still[1] and len(still[0])==96
    (args.out/"lsraw-watch.bin").write_bytes(still[0])
    for name,data in zip("ab",results):
        (args.out/f"trials-{name}.bin").write_bytes(data)
    entries=[]
    for i,(group,actions) in enumerate(TRIAL_GROUPS):
        for j,(short,label) in enumerate(actions):
            fields=struct.unpack_from("<8I",results[0],i*288+32+32*j)
            entries.append(dict(group=group,option=j+1,name=short,test=label,status="pass",detail=fields))
    (args.out/"trials.json").write_text(json.dumps({
        "evidence":"Cortex-A7 emulation with 2.13 mode tables and private samples. No camera access.",
        "ffboot_sha256":hashlib.sha256((card/"ffboot.bin").read_bytes()).hexdigest(),
        "slots":["a","b"],"tests":entries},indent=2)+"\n")
    print(f"All {len(entries)} Playback actions matched on A/B and the card labels are present.")


if __name__=="__main__":
    main()
