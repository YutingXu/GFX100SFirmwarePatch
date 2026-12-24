# SPDX-License-Identifier: GPL-2.0-only
"""Built code on stock 2.13, both slots: stock's bulb clock 0x03C42A68 shows the time left on our timer,
and stock's own time when ours is not running. Copy to tests/ and run as replay_shoot_gate.py."""
import re
import arm_guest
from replay_shoot_gate import Cam,HERE
KEEP=[0x2000+n for n in range(4,12)]
# byte offsets inside ShootGate, from the compiler's own layout
import subprocess,json,os,sys
from pathlib import Path
# as the kit was built: with capture_merge the struct has one timer more, so what follows it stands later
GROUP=['-DPRO_CAPTURE_MERGE=1'] if 'capture_merge' in json.loads(Path(sys.argv[1],'manifest.json').read_text())['features'] else []
src=(HERE/'payload/src/pro_shoot_gate.h').read_text()
def off(name):
    code='#include "pro_shoot_gate.h"\nchar a[__builtin_offsetof(ShootGate,%s)+1];\n'%name
    r=subprocess.run(['clang','--target=armv7a-none-eabi','-ffreestanding',*GROUP,'-S','-o','-','-x','c','-','-I',str(HERE/'payload/src')],input=code,capture_output=True,text=True,check=True)
    return int(re.search(r'\.size\s+a,\s*(\d+)',r.stdout).group(1))-1
MS,FROM,BULB=off('bulb_ms'),off('bulb_from'),off('bulb')
W=[l for l in src.splitlines() if re.search(r'\bbulb\b',l)]; byte='uint8_t' in W[0]
for slot in 'ab':
    c=Cam(slot); e=c.e; g=c.sym['g_shoot_gate']; seen=[]
    e.stub(0x3C42850); e.hook(lambda *a:seen.append((e.reg('r0'),e.reg('r1'),e.reg('r2'),e.reg('r3'))),0x3C42850,0x3C42850)
    e.w(0x03AB7C2C+0x61C,b'\1')
    def show(stock,ms,start,now,bulb):
        e.w32(0x03AB7C2C+0x624,stock); e.w32(g+MS,ms); e.w32(g+FROM,start); e.w32(0x0005C104,now)
        (e.w(g+BULB,bytes([bulb])) if byte else e.w32(g+BULB,bulb))
        seen.clear(); e.reg('sp',arm_guest.STACK)
        for n,v in zip(range(4,12),KEEP): e.reg('r%d'%n,v)
        e.call(0x03C42A68,0x1234567)
        assert e.reg('sp')==arm_guest.STACK and [e.reg('r%d'%n) for n in range(4,12)]==KEEP
        assert len(seen)==1 and seen[0][1:]==(0x1234567,0,0x03AB7C2C),seen
        return seen[0][0]
    assert show(7,0,0,5000,0)==7                              # no timer of ours: stock's time
    assert show(0,60000,1000,1000,1)==60 and show(30,60000,1000,4000,1)==30 and show(60,60000,1000,7000,1)==0
    assert show(0,3600000,0xFFFFFF00,0xFFFFFF00,1)==3600      # clock wraps round
    assert show(1,3600000,0xFFFFFF00,0,1)==3598
    assert show(3700,7200000,1000,371000,1)==3500             # over 60 minutes
    assert show(2,60000,1000,90000,0)==2                      # a later exposure without our timer
    # a stock exposure right after a short one of ours
    assert show(0,3000,5000,5000,1)==3 and show(3,3000,5000,5300,0)==0
    assert show(0,3000,5000,5350,0)==0 and show(1,3000,5000,5450,0)==1 and show(9,3000,5000,6250,0)==9
    assert show(9,3000,7000,7000,1)==3                        # stock's old count at our next start
    assert show(0,3000,7000,7010,1)==3 and show(2,3000,7000,7200,1)==1
    e.w(0x03AB7C2C+0x61C,b'\0'); seen.clear(); e.reg('sp',arm_guest.STACK); e.call(0x03C42A68,1); assert not seen
    print('slot',slot,'pass')
