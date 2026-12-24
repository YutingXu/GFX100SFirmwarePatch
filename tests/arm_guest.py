# SPDX-License-Identifier: GPL-2.0-only
"""Tiny ctypes binding to the project's own Unicorn build. Offline ARM guest."""
import ctypes as C, os, struct, sys
sys.path.insert(0,os.path.dirname(os.path.abspath(__file__)))
from callback_errors import raise_first
L=C.CDLL(os.environ["GFX_UNICORN_LIB"])
RAM=os.environ["GFX_STOCK_RAM"]
IMG=open(RAM,"rb").read()
R={f"r{i}":66+i for i in range(13)}; R.update(sp=12,lr=10,pc=11,cpsr=3)
END=0x7f00000; STACK=0x7e00000
TASK = int(os.environ.get("GFX_TASK_CPSR", "0x53"), 0)   # a stock task: see tests/task_state.h
for n in ("uc_open","uc_mem_map","uc_mem_write","uc_mem_read","uc_reg_write","uc_reg_read","uc_emu_start","uc_ctl","uc_hook_add","uc_hook_del","uc_context_alloc","uc_context_save","uc_context_restore"): getattr(L,n).restype=C.c_int
L.uc_strerror.restype=C.c_char_p
CB=C.CFUNCTYPE(None,C.c_void_p,C.c_uint64,C.c_uint32,C.c_void_p)
MCB=C.CFUNCTYPE(None,C.c_void_p,C.c_int,C.c_uint64,C.c_int,C.c_int64,C.c_void_p)
class E:
    def __init__(s,limit=0x466c000):
        s.u=C.c_void_p(); s.ck(L.uc_open(1,0,C.byref(s.u)))
        s.ck(L.uc_mem_map(s.u,C.c_uint64(0),C.c_size_t(0x8000000),7))
        s.w(0,IMG[:limit]); s.keep=[]; s.trace=None
    def ck(s,e):
        if e: raise RuntimeError(f"{L.uc_strerror(e).decode()} pc={s.reg('pc') if s.u else 0:#x} lr={s.reg('lr') if s.u else 0:#x}")
    def w(s,a,b): b=bytes(b); s.ck(L.uc_mem_write(s.u,C.c_uint64(a),b,C.c_size_t(len(b))))
    def r(s,a,n):
        b=C.create_string_buffer(n); s.ck(L.uc_mem_read(s.u,C.c_uint64(a),b,C.c_size_t(n))); return b.raw
    def w32(s,a,*v): s.w(a,struct.pack(f"<{len(v)}I",*[x&0xffffffff for x in v]))
    def r32(s,a,n=1):
        v=struct.unpack(f"<{n}I",s.r(a,4*n)); return v[0] if n==1 else v
    def r8(s,a): return s.r(a,1)[0]
    def reg(s,k,v=None):
        x=C.c_uint32(0 if v is None else v&0xffffffff)
        s.ck((L.uc_reg_read if v is None else L.uc_reg_write)(s.u,R[k],C.byref(x)))
        return x.value
    def flush(s): s.ck(L.uc_ctl(s.u,C.c_int(10|1<<30)))     # uc_ctl_flush_tb: Unicorn runs old translations until told
    def hook(s,fn,a=1,b=0,kind=4):
        h=C.c_size_t(); f=(CB if kind==4 else MCB)(fn); s.keep.append(f)
        s.ck(L.uc_hook_add(s.u,C.byref(h),C.c_int(kind),f,None,C.c_uint64(a),C.c_uint64(b))); s.flush(); return h
    def unhook(s,h): s.ck(L.uc_hook_del(s.u,h))
    def stub(s,a,v=0): s.w32(a,0xe3a00000|v,0xe12fff1e); s.flush()
    def start(s,pc,stop,count=2000000):
        if s.reg("cpsr")&0x1ff==0x1d3: s.reg("cpsr",TASK)   # first start of this guest
        e=L.uc_emu_start(s.u,C.c_uint64(pc),C.c_uint64(stop),C.c_uint64(0),C.c_size_t(count)); raise_first(); s.ck(e)
        if s.reg("pc")!=stop: raise RuntimeError(f"budget pc={s.reg('pc'):#x} want {stop:#x}")
    def run(s,pc,stop,*a,**k):
        a=list(a); s.reg("sp",STACK); s.reg("lr",END)
        for i in range(4): s.reg(f"r{i}",a[i] if i<len(a) else 0)
        if len(a)>4: s.w32(STACK,*a[4:])
        s.start(pc,stop,k.get("count",2000000)); return s.reg("r0")
    def call(s,pc,*a,**k): return s.run(pc,END,*a,**k)
