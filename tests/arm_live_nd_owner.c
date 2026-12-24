/* SPDX-License-Identifier: GPL-2.0-only
 * Task 22 replay with an independently scheduled capture completion.
 * No camera access. See replay_live_nd_owner.py for the fixture contract. */
#define main unused_nd_main
#include "arm_live_nd.c"
#undef main

enum { OWNER=CTX+0x500, UNPIN=CLEAN+4 };
enum { BIND_OWNER, HANDOFF, RETIRE, COLLECT };
static uint32_t callbacks[4], retired;

static unsigned invoke(unsigned fn, unsigned b, unsigned c, unsigned d) {
    set(UC_ARM_REG_SP, SP);
    set(UC_ARM_REG_LR, END);
    set(UC_ARM_REG_R0, OWNER);
    set(UC_ARM_REG_R1, b);
    set(UC_ARM_REG_R2, c);
    set(UC_ARM_REG_R3, d);
    run(callbacks[fn-BIND_OWNER],END);
    assert(reg(UC_ARM_REG_SP)==SP);
    return reg(UC_ARM_REG_R0);
}

static void unpin(uc_engine *u,uint64_t pc,uint32_t size,void *arg) {
    (void)arg;
    assert(u==cpu && pc==UNPIN && size==4 && held);
    assert(reg(UC_ARM_REG_R0)==held && reg(UC_ARM_REG_R1)==100+retired);
    assert(reg(UC_ARM_REG_R2)==1 && reg(UC_ARM_REG_R3)==CTX);
    /* The original consumer already replaced the descriptor. */
    assert(get(INPUT+8)==0x50000000 && get(INPUT+24)==0x1234);
    ++retired;
}

static void arm(unsigned stride,unsigned rows) {
    pitch=stride;
    height=rows;
    n=(pitch/2)*height;
    count=2;
    words=(n+1)/2;
    call(ARM,2,0,0);
    snapshot();
    assert(held && trace.sequence_id==held && trace.target==2);
}

static void ticket(unsigned frame,unsigned tag,unsigned cls,unsigned pa) {
    /* Ticket, optional stock proof, generation, tag, descriptor class. */
    unsigned t[]={JOB,input_va,n,pa,0,serial,frame,2,0x197,0,256,1,
                  stock_path ? PROOF : 0,100+frame,tag,cls};
    check(uc_mem_write(cpu,TICKET,t,sizeof t));
    put(JOB+0x2c,tag);
}

static void zero_va(void) {
    unsigned r[8];
    assert(fread(r,4,8,stdin)==8);
    assert(r[0]==1 && r[1]==1 && !r[2] && r[3]==0x89193980);
    assert(r[4]==23616 && r[5]==8754 && r[6]==23616 && r[7]==1);
    arm(r[4],r[5]);
    ticket(0,r[0],r[1],r[3]);
    ProRawBufDesc d={.meta0=r[1],.meta1=r[2],.pa_lo=r[3],.pitch=r[4],
                     .height=r[5],.width_bytes=r[6]};
    check(uc_mem_write(cpu,INPUT,&d,sizeof d));
    put(JOB+PRO_JOB_COMPRESSION_OFF,r[7]);
    assert(!invoke(HANDOFF,TICKET,JOB,0xe91));
    assert(!retired && !cleaned && held && invoke(COLLECT,0,0,0)==PRO_ND_CANCELLED);
    assert(!held && released==1);
}

static void fixed_control(void) {
    /* Idle records establish the map only. The guest supplies the missing
     * active allocation rows and retains them through each stock return. */
    assert(fread(fixed,1,sizeof fixed,stdin)==sizeof fixed && !fixed[0]);
    restore_image(fixed);
    assert(!get(POOL));
    put(L1_PTR,L1);
    put(POOL_MODE,0);
    put(POOL_STATE,9);
    input_va=STOCK_RAW;
    scratch_va=STOCK_SCRATCH;
}

static void owned_frame(unsigned frame) {
    const ProRawBufDesc in={.meta0=1,.meta1=stock_path ? 0 : input_va,.pa_lo=stock_path ? STOCK_RAW : 0x89193980,.pitch=pitch,
                            .width_bytes=pitch,.height=height};
    const ProRawBufDesc out={.meta0=23,.meta1=0x5a,.pa_lo=0x50000000,.pa_hi=1,.pad={0,0,4096}};
    check(uc_mem_write(cpu,INPUT,&in,sizeof in));
    check(uc_mem_write(cpu,OUTPUT,&out,sizeof out));
    if (stock_path) {
        unsigned proof[]={1,1,211,19,0,0,STOCK_SCRATCH,0};
        check(uc_mem_write(cpu,PROOF,proof,sizeof proof));
        /* Measured shape: CPU address 0, input 70 rows into the allocation. */
        pool_row(0,1,1,in.pa_lo-70*pitch,0,2*n);
        put(POOL+36,pitch);
        put(POOL+44,70+height+97);
        pool_row(1,211,19,STOCK_SCRATCH,0,4*words);
        pool_row(2,1,23,out.pa_lo,out.pa_hi,0x1000);
    }
    ticket(frame,1,1,in.pa_lo);
    assert(invoke(HANDOFF,TICKET,JOB,0xe91));
    set(UC_ARM_REG_R5,CTX);
    set(UC_ARM_REG_SP,SP);
    run(0x2306f78,COMPRESS);
    assert(reg(UC_ARM_REG_LR)==SITE+4 && reg(UC_ARM_REG_SP)==SP-88);
    assert(reg(UC_ARM_REG_R0)==JOB && !reg(UC_ARM_REG_R1));
    assert(reg(UC_ARM_REG_R2)==INPUT && reg(UC_ARM_REG_R3)==SP-80);
    assert(get(INPUT+8)==in.pa_lo && held && retired==frame && released==1);
    assert(cleaned==frame);
    put(SP-80+24,0x1234);
    run(COMPRESS,0x2306f80);
    assert(reg(UC_ARM_REG_SP)==SP && get(INPUT+8)==out.pa_lo && get(INPUT+24)==0x1234);
    assert(!invoke(COLLECT,0,0,0));
    assert(!invoke(RETIRE,JOB,99+frame,1) && retired==frame && held);
    assert(invoke(RETIRE,JOB,100+frame,1) && retired==frame+1);
    assert(!invoke(RETIRE,JOB,100+frame,1));
    snapshot();
    assert(trace.accepted==frame+1 && trace.result==(frame ? PRO_ND_COMPLETE : PRO_ND_ACCUMULATING));
}

int main(int argc,char **argv) {
    assert(argc==NSYMS+8);
    int b=argv[2][0]=='b';
    unsigned target=strtoul(argv[3],NULL,0);
    for (unsigned i=0;i<NSYMS;i++) sym[i]=strtoul(argv[4+i],NULL,0);
    for (unsigned i=0;i<4;i++) callbacks[i]=strtoul(argv[4+NSYMS+i],NULL,0);
    check(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&cpu));
    check(uc_ctl_set_cpu_model(cpu,UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu,0,0x5000000,UC_PROT_ALL));
    load(argv[1],0x2306f78,12);
    load(argv[1],0x22f7a10,0x1a0);
    load(argv[1],0x2291610,0x360);
    load(argv[1],0x2313798,232); /* Stock mapped-PA containment predicate. */
    load(b ? "gfx100s_pro_slot_b.bin" : "gfx100s_pro_slot_a.bin",b ? 0xf80000 : 0xe80000,0);
    load("gfx100s_pro_trampolines.bin",0x898000,0);
    load("gfx100s_pro_dispatch_ab.bin",0x899000,0);
    put(0x898ff8,b ? 0x899400 : 0x899000);
    assert(get(SITE)==PRO_ORIG_RECBF_COMPRESS_RAW && target>=0x898000 && target<0x898800);
    put(SITE,0xeb000000|(((target-SITE-8)>>2)&0xffffff));
    const unsigned services[]={0x22f2750,0x22f4a5c,0x2307e50,0x22f4b94};
    for (unsigned i=0;i<4;i++) {
        put(services[i],0xe3a00000);
        put(services[i]+4,BX_LR);
    }
    put(COMPRESS,BX_LR);
    put(CTX,JOB);
    put(JOB+PRO_JOB_DEPTH_OFF,0x7f); /* Representative 16-bit encoding. */
    unsigned ops[]={RESERVE,RELEASE,CLEAN,CTX,UNPIN};
    check(uc_mem_write(cpu,PRODUCER,ops,sizeof ops));
    for (unsigned i=RESERVE;i<=UNPIN;i+=4) put(i,BX_LR);
    uc_hook hook;
    check(uc_hook_add(cpu,&hook,UC_HOOK_CODE,provider,NULL,RESERVE,CLEAN));
    check(uc_hook_add(cpu,&hook,UC_HOOK_CODE,unpin,NULL,UNPIN,UNPIN));
    call(INIT,0,0,0);
    assert(invoke(BIND_OWNER,PRODUCER,0,0));
    /* The rejected job must not touch pixels. Neither plane is mapped yet. */
    zero_va();
    unsigned shape[3];
    assert(fread(shape,4,3,stdin)==3 && shape[2]<=1);
    if (shape[2]) fixed_control();
    assert((shape[0]==512 && shape[1]==96) || (shape[0]==23616 && shape[1]==8754));
    unsigned bytes=shape[0]*shape[1];
    raw=plane(input_va,bytes+4);
    scratch=plane(scratch_va,bytes+4);
    uint16_t *expected=malloc(bytes);
    assert(expected);
    arm(shape[0],shape[1]);
    for (unsigned frame=0;frame<2;frame++) {
        assert(fread(raw,2,n,stdin)==n);
        for (unsigned i=0;i<n;i++)
            expected[i]=frame ? (expected[i]+raw[i]+1u)>>1 : raw[i];
        owned_frame(frame);
        assert(!memcmp(expected,raw,bytes));
    }
    assert(getchar()==EOF && retired==2 && released==2 && !held && cleaned==1);
    printf("Slot %s zero-VA refused, %u samples verified in %s, 2 pins returned after stock copy\n",
           argv[2],n,stock_path ? "fixed stock map" : "private map");
    check(uc_close(cpu));
    free(raw);
    free(scratch);
    free(expected);
}
