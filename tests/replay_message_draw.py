# SPDX-License-Identifier: GPL-2.0-only
"""Built code on stock 2.13, both slots: a box comes and goes with the pictures that stock draws, and the UI loop
is stock's own again. Stock's drawing calls are stand-ins that note what they are asked for. Copy to tests/, run
as replay_shoot_gate.py."""
import arm_guest
import json
from replay_shoot_gate import CARD, Cam
ORIGIN=0x03A25164; LEFT=(ORIGIN,0x03A2F338,0x03A2F33C,0x03A2F350,0x03A2F354)     # stock's drawing library: origin, scale, turn, clip
LOOK=90          # instructions of a picture with nothing to say, the hook included. Stock redraws Live View 8 times a second
KEEP=[0x2000+n for n in range(4,12)]
STOP=20*4                                                    # g_pro_mf_trace.stop in a tree without the frame modes
NOT=(0x12CB064,0x1296C04,0x1296E74,0x12B6834,0x2123E70)      # event, timer start and stop, wait, redraw request
for slot in 'ab':
    c=Cam(slot,False); e=c.e; log=[]; bad=[]
    def note(a,n):
        e.stub(a)
        def f(*x):
            if n in ('box','text'): assert e.r32(ORIGIN)==0 and e.r(0x03A2F338,8)==bytes(8)==e.r(0x03A2F350,8)     # not what the view left
            sp=e.reg('sp'); log.append((n,[e.reg('r%d'%i) for i in range(4)]+[e.r32(sp+4*i) for i in range(7)]+[e.r(e.reg('r3'),64) if n=='text' else b'']))
        e.hook(f,a,a)
    for a in NOT: e.stub(a); e.hook(lambda *x,a=a:bad.append(hex(a)),a,a)
    assert e.r32(0x01F3EE8C)==0xEB079467
    note(0x03BF4464,'box'); note(0x03BF3DD4,'font'); note(0x03FCA5F4,'colour'); note(0x03BF3008,'text'); OWN_TEST=e.r(0x03BFE118,8); e.stub(0x03BFE118,1)
    e.w(0x01CBFC98,b'\3'); e.w32(0x0005C104,7000)
    def draw():
        log.clear(); e.w(0x03AB7CB1,b'\1'); e.reg('sp',arm_guest.STACK)
        for n,v in zip(range(4,12),KEEP): e.reg('r%d'%n,v)
        e.start(0x03BFEEDC,0x03BFEEEC); assert not bad,bad
        assert e.reg('sp')==arm_guest.STACK and [e.reg('r%d'%n) for n in range(4,12)]==KEEP
        s=''
        if log:
            assert [n for n,_ in log] in (['box','font','colour','text','font'],['box','font','colour','text','font']*2)
            for i in range(0,len(log),5):                        # a second row only for CLARITY SPEED
                row=10+2*(i//5); b=log[i][1]; assert b[:4]==[1,row,32,row+1] and b[4]==12 and b[6]==0xCC,b
                t=log[i+3][1][-1]; s+='/'*bool(i)+t[:t.index(0)].decode(); x,y=log[i+3][1][1:3]; assert 0<x<320 and 24*(row-1)<=y<24*(row+1)
        assert e.r(0x03AB7CB1,1)[0]==bool(log)
        return s
    tick=lambda n:e.w32(0x0005C104,e.r32(0x0005C104)+n)
    assert draw()==''
    if 'g_pro_mf_lost' in c.sym:                             # with the frame modes
        lost=c.sym['g_pro_mf_lost']
        e.w32(lost,1,4,9); assert draw()=='PHOTO 4 OF 9 LOST'; tick(399); assert draw(); tick(1); assert draw()==''
        e.w32(lost,2,5,9); e.w(0x01CBFC98,b'\5'); assert draw()==''; e.w(0x01CBFC98,b'\3'); assert draw()=='PHOTO 5 OF 9 LOST'
        tick(500); assert draw()==''
        e.w32(lost+20,1); assert draw()=='LIVE ND STOPPED'; tick(400); assert draw()==''      # the last field: missed
    else:                                                    # LIVE GND only: mode 3, results 7, 8 and 9
        g=c.sym['g_pro_mf_trace']
        def gnd(seq,result,changed=0,kind=2): e.w32(g+4,3,0,result); e.w32(g+14*4,kind); e.w32(g+18*4,changed); e.w32(c.sym['g_pro_mf_trace']+STOP,e.r32(0x0005C104)); e.w32(g,seq)
        S='LIVE GND SKIPPED'
        gnd(2,9); assert draw()==S; tick(399); assert draw()==S; tick(1); assert draw()==''
        gnd(4,2); assert draw()==''; tick(301); gnd(5,9); assert draw()==''; e.w32(g,6); assert draw()==S; tick(400); assert draw()==''
        gnd(8,7); assert draw()==S; tick(100); gnd(10,7); assert draw()==S; tick(300); assert draw()==''; gnd(12,7); assert draw()==''  # one per series
        tick(400); gnd(14,8); assert draw()==S; tick(400); assert draw()==''
        gnd(16,5); assert draw()==S; tick(400); assert draw()==''                                               # drive
        tick(400); gnd(20,6); assert draw()==S; tick(400); assert draw()==''                                      # 12 bits, or no black level
        tick(400); gnd(22,6,0,0); assert draw()==''; tick(400); gnd(22+2,5,0,0); assert draw()==''         # playback develops a file
        e.w32(0x0005C104,e.r32(0x0005C104)+400); gnd(26,9); e.w32(g+STOP,e.r32(0x0005C104)+1); assert draw()==S; tick(400); assert draw()==''
        P='LIVE GND INCOMPLETE'                                                                      # result 9 with rows changed: every time
        gnd(28,9,5); assert draw()==P; tick(100); gnd(30,9,0); assert draw()==P; tick(300); assert draw()==''
        gnd(32,9,5); assert draw()==P; tick(400); assert draw()==''; gnd(34,2,5); assert draw()==''  # a finished gradient changes rows too
        tick(400); gnd(36,8,5); assert draw()==P; tick(400); assert draw()==''                     # low memory was lost half way
        tick(400); gnd(38,9,0); assert draw()==S; tick(100); gnd(40,9,5); assert draw()==P; tick(400); assert draw()==''
    if 'mjpeg' in json.loads((CARD/'manifest.json').read_text())['features']:
        s=c.sym['g_pro_movie_mjpeg']; DEAD,ENDED,SKIPPED=s+48,s+52,s+56
        e.w32(SKIPPED,1); assert draw()=='MJPEG SKIPPED'; tick(400); assert draw()==''
        e.w32(ENDED,1); assert draw()=='MJPEG STOPPED'; tick(400); assert draw()==''
        e.w32(DEAD,1); e.w32(ENDED,2); assert draw()=='RESTART THE CAMERA'; tick(400); assert draw()==''
        e.w32(DEAD,0)
    if 'clarity_ahead' in json.loads((CARD/'manifest.json').read_text())['features']:
        m=c.sym['g_pro_clarity_mix']; GAVE_UP,FAILED=m+24,m+96; row=c.sym['g_pro_menu_state']+20+8
        e.call(c.sym['gfx_pro_native_menus_get_val'],8); was=e.r(row,1); tick(2000)
        BOX='PHOTO UNFINISHED/RESTART THE CAMERA'
        for on in (0,3):                                                                           # whatever the row says
            e.w(row,bytes([on])); assert e.call(c.sym['gfx_pro_native_menus_get_val'],8)==(on==3)
            e.w32(GAVE_UP,1+on); assert draw()==''                                                 # gave up, but nothing lost
            e.w32(FAILED,1+on)
            for a,v in ((0x01CC6424,0x112),(0x01CC6424,0x508),(0x01CC6424,0x509),(0x01CC6424,0x208),(0x01CBF518,1<<26)):
                keep=e.r32(a); e.w32(a,v); assert draw()=='',hex(v); e.w32(a,keep)                 # storing, movie
            assert draw()==BOX; tick(400); assert draw()==''
            e.w32(FAILED,3+on); assert draw()==BOX; tick(400); assert draw()==''
        e.w(row,was); e.w32(GAVE_UP,0)
    e.call(c.sym['gfx_pro_msg_fn'],0,1); assert bad==['0x2123e70']; bad.clear()
    assert draw()=='SCREENSHOT SAVED' and e.call(c.sym['gfx_pro_msg_box_shown'])==1 and not bad
    tick(300); assert e.call(c.sym['gfx_pro_msg_box_shown'])==1 and bad==['0x2123e70']; bad.clear()
    assert e.call(c.sym['gfx_pro_msg_box_shown'])==0 and draw()==''
    # Live View's own way (0x03BFEF04): after the view has drawn. Nothing over a stock warning.
    e.stub(0x03C0608C)
    def view():
        log.clear(); e.w(0x03AB7D04,b'\x55'); e.w(0x03AB7CB1,b'\0'); e.reg('sp',arm_guest.STACK)
        for n,v in zip(range(4,12),KEEP): e.reg('r%d'%n,v)
        for i,a in enumerate(LEFT): e.w32(a,0x00A80077+i)
        e.start(0x03BFF3D0,0x03BFF2A8); assert not bad,bad
        assert [e.r32(a) for a in LEFT]==[0x00A80077+i for i in range(5)]     # given back
        assert e.reg('sp')==arm_guest.STACK and [e.reg('r%d'%n) for n in range(4,12)]==KEEP and e.r(0x03AB7D04,1)==b'\0'
        return [n for n,_ in log]
    assert view()==[]
    e.call(c.sym['gfx_pro_msg_fn'],0,1); bad.clear(); assert view()==['box','font','colour','text','font']
    for a,v in ((0x01CBFCA3,b'\x2c'),(0x03AB7CBD,b'\1'),(0x01CBFC98,b'\5')):
        keep=e.r(a,1); e.w(a,v); assert view()==[],hex(a); e.w(a,keep)
    assert view(); tick(300); assert view()==[]
    # The cost of one pass, and what it touches. Stock redraws the view about 8 times a second. Its own test, 0x03BFE118, runs for real here, on the screen of Live View, 0x36.
    ran=[]; wrote=[]; ours=[(int(r['address'],16),int(r['address'],16)+r['size']) for r in json.loads((CARD/'manifest.json').read_text())['regions']]
    ours+=[(0x00DA0000,0x00E20000),(0x03BFF3D0,0x03BFF3E4)]; own=lambda a:any(x<=a<y for x,y in ours)
    e.w(0x03BFE118,OWN_TEST); e.w(0x03AB7F1C,b'\x36\0'); e.hook(lambda _u,at,*_:ran.append(at)); e.hook(lambda _u,_t,at,*_:wrote.append(at),kind=2048)
    def cost():
        ran.clear(); wrote.clear(); was=e.r(0x03AB7CB1,1); e.w(0x03AB7CB1,b'\0'); got=view(); e.w(0x03AB7CB1,was)
        stock=sorted({at for at in ran if not own(at)}); out=[at for at in wrote if not own(at) and not arm_guest.STACK-0x4000<=at<arm_guest.STACK+64 and at!=0x03AB7D04]
        return got,len(ran),stock,out
    tick(5000); got,n,stock,out=cost(); assert got==[] and out==[] and n<=LOOK and stock==[],(got,n,[hex(x) for x in out]); most=n
    # The first look after a change goes to its end once, then it is quiet again. No wait, lock, message or memory call of stock in it.
    inside=lambda at:0x03BFE118<=at<0x03BFE36C or 0x03C430D0<=at<0x03C43100 or 0x03C05B24<=at<0x03C05C80
    seq=c.sym['g_pro_mf_trace']; e.w32(seq,e.r32(seq)+2); got,once,stock,out=cost(); assert got==[] and once<600 and all(map(inside,stock)),(once,[hex(x) for x in stock if not inside(x)])
    got,n,stock,out=cost(); assert n==most and stock==[]
    # Any other mode of stock, or a change of mode under way (Playback, power switch, sleep): only our own test runs, nothing is drawn
    e.call(c.sym['gfx_pro_msg_fn'],0,1); bad.clear(); assert view()                                  # a box is due all the time
    for at,ok in ((0x01CBFC98,3),(0x01CBFC9B,0),(0x01CBFFDA,0)):
        for v in range(256):
            if v==ok: continue
            e.w(at,bytes([v])); got,n,stock,out=cost(); assert got==[] and stock==[] and out==[] and n<130,(hex(at),v,got,n,stock,out)
        e.w(at,bytes([ok]))
    assert view(); print('slot',slot,'nothing due:',most,'instructions a pass, once after a change:',once,'; a box due in another mode:',n)
    print('slot',slot,'pass')
