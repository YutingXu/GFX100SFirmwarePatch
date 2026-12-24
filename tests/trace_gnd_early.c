/* SPDX-License-Identifier: GPL-2.0-only
 * Run with trace_gnd_early.py. Checks the multi-frame hook against the pool,
 * lease and page table words saved on the camera at owner 12. The RAW image
 * is unmapped in every refusal, so any pixel access stops the run. */
#define main unused_mapper_main
#include "arm_live_gnd.c"
#undef main
#include "../payload/src/pro_multiframe.h"

enum { J=0x7fb00000, D=J+0x38, TOK=0x02a32f64, MAP=0x034e1768,
       POOL=0x0399fbd0, SP=0x3010000, BL=0x02304658, YC=0x0229c424,
       VA=0x86000000, AW=11664, AH=8749, SIZE=710+2728+1536 };
static unsigned menu, owned, late, preset=1;
static unsigned ui, tab, sleep_state, confirm;
static uint8_t saved[3][SIZE];
static ProMfTrace t;

static void receive(unsigned va, unsigned len) {
    void *b=malloc(len);
    assert(b && fread(b,len,1,stdin)==1);
    check(uc_mem_write(cpu,va,b,len));
    free(b);
}

static void sample(unsigned index, unsigned increment) {
    const uint8_t *b=saved[index];
    const unsigned src[]={TOK,0x2a330e8,POOL,0x399b348,0x2fecd64,J+0x2c,J+0xe8c,
                          J+0x935,J+0x8cc,J+0x1b34,J+0x53f0,J+0xc8,MAP,0x122000};
    const unsigned sz[]={340,4,224,1,1,60,9,1,14,4,4,48,2728,1536};
    for (unsigned i=0;i<14;i++) {
        check(uc_mem_write(cpu,src[i],b,sz[i]));
        b+=sz[i];
    }
    assert(b==saved[index]+SIZE);
    /* The saved job plus the subsequent menu commit model a second capture.
     * Vary just the handle, including every copy, to exercise freshness. */
    if (increment) {
        put(TOK,get(TOK)+increment);
        for (unsigned i=0;i<13;i++) put(MAP+12+i*32,get(TOK));
    }
    put(J+0x906,2);
    /* The black level stock took from this frame, as at 0x02321EB0: chosen from the job, four words, times 512. */
    put(J+0xd44,(get(J+0xd44)&~0xff00u)|0x100u);
    for (unsigned i=0;i<4;i++) put(J+0xed0+i*4,4096u<<9);
    put(J+0xc87,1);
    put(SP+0x64,get(TOK));
}

static void expect(unsigned result) {
    check(uc_mem_read(cpu,owned,&t,sizeof t));
    if (t.result!=result) fprintf(stderr,"result %u wanted %u\n",t.result,result);
    assert(!(t.sequence&1) && t.result==result);
    assert(!get(trace)); /* The old late mapper stays out of the way. */
}

static void commit(unsigned opt) {
    assert(call(menu,0x7d6,opt,0)==1);
    assert(!get(state+4)); /* The old engine is never armed. */
}

static void dispatch(unsigned early) {
    const unsigned start=early?BL:PRO_ADDR_RECBF_COMPRESS_RAW;
    const unsigned stop=early?YC:PRO_ADDR_STOCK_COMPRESS_RAW;
    const unsigned regs[]={UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3,
                           UC_ARM_REG_R4,UC_ARM_REG_R11,UC_ARM_REG_SP};
    unsigned args[]={J,early?D:0,early?0:D,SP+0x98,0x12345678,SP+0xec,SP};
    unsigned frame[]={0x111,0x222,0x333,5,0x444,1,0,0};
    for (unsigned i=0;i<7;i++) check(uc_reg_write(cpu,regs[i],args+i));
    check(uc_mem_write(cpu,SP,frame,sizeof frame));
    unsigned before[12],after[12];
    check(uc_mem_read(cpu,D,before,sizeof before));
    uc_err err=uc_emu_start(cpu,start,stop,120000000,0);
    unsigned pc,lr;
    check(uc_reg_read(cpu,UC_ARM_REG_PC,&pc));
    check(uc_reg_read(cpu,UC_ARM_REG_LR,&lr));
    if (err || pc!=stop) fprintf(stderr,"from %x failed at %x lr=%x\n",start,pc,lr);
    check(err);
    assert(pc==stop && lr==start+4);
    for (unsigned i=0;i<7;i++) {
        unsigned v;
        check(uc_reg_read(cpu,regs[i],&v));
        assert(v==args[i]);
    }
    for (unsigned i=0;i<8;i++) assert(get(SP+4*i)==frame[i]);
    check(uc_mem_read(cpu,D,after,sizeof after));
    assert(!memcmp(before,after,sizeof before));
}

enum { CTX=0x1b07e7c, MODE=0x1cbfc98, SCR=0x1cc6424, OPEN=0x1b08a24,
       EVENT=0x1cb6b70, STOCK=0x020ac5f8, UI_BL=0x020acb0c };

static void negatives(void) {
    sample(1,0);
    unsigned seq=get(owned);
    dispatch(1);
    assert(get(owned)==seq);
    const unsigned bad[]={D,D+4,D+8,D+12,D+16,D+20,D+24,D+28,D+32,D+36,D+44,
                          J+0x906,J+0x8d8,POOL+56+16,POOL+56+32,POOL+56+36,POOL+56+44,
                          0x399b348,SP+0x64,MAP+8,MAP+12,MAP+12+12*32,MAP,TABLE_PTR,
                          0x122180,0x122180+4*207};
    for (unsigned k=1;k<=5;k++) {
        commit(k);
        for (unsigned i=0;i<sizeof bad/sizeof *bad;i++) {
            sample(1,1);
            unsigned old=get(bad[i]);
            put(bad[i],old^1u);
            dispatch(1);
            put(bad[i],old);
            check(uc_mem_read(cpu,owned,&t,sizeof t));
            if (t.result<PRO_MF_BAD_CALL || t.result>PRO_MF_BAD_MAP) fprintf(stderr,"missed mutation %x\n",bad[i]);
            assert(t.result>=PRO_MF_BAD_CALL && t.result<=PRO_MF_BAD_MAP && !t.changed);
        }
        sample(0,0); dispatch(1); expect(PRO_MF_BAD_SHAPE);   /* owner 10 layout */
        sample(2,0); dispatch(0);                             /* compressor passes through */
    }
    commit(0);
    printf("OFF, options 1..5, owner 10 and %zu changed words refused with no RAW access\n",sizeof bad/sizeof *bad);
}

static unsigned gain_at(unsigned y) {
    unsigned half=preset<4 ? AH*3/10 : AH/20;
    unsigned start=AH/2-half;
    const unsigned low[]={0,16384,8192,4096,8192,4096};
    if (y<=start) return low[preset];
    if (y>=start+2*half) return 32768;
    unsigned n=(y-start)*4096/(2*half);
    unsigned ramp=(unsigned)((((uint64_t)n*n/16*(12288-2*n))/65536+1)/2);
    return low[preset]+((32768-low[preset])*ramp+16384)/32768;
}

static void frame(const char *path) {
    unsigned bytes=HEIGHT*PITCH;
    FILE *f=fopen(path,"rb");
    uint8_t *b;
    assert(f && !posix_memalign((void **)&b,16384,13*SUPER));
    uint16_t *image=(uint16_t *)(b+70*PITCH);
    assert(fread(image,bytes,1,f)==1);
    rewind(f);
    commit(preset);
    sample(1,1);
    check(uc_mem_map_ptr(cpu,VA,13*SUPER,UC_PROT_READ|UC_PROT_WRITE,b));
    dispatch(1);
    expect(PRO_MF_MERGED);
    assert(t.handle==get(TOK) && get(MAP+8)==12 && get(D+4)==VA);
    check(uc_mem_unmap(cpu,VA,13*SUPER));
    sample(2,0);
    dispatch(0);
    unsigned changed=0,touched=0;
    for (unsigned y=0;y<HEIGHT;y++) {
        uint16_t row[WIDTH];
        assert(fread(row,PITCH,1,f)==1);
        unsigned k=(y && y<=AH)?gain_at(y-1):32768;
        if (k<32768) touched+=AW;
        for (unsigned x=0;x<WIDTH;x++) {
            unsigned want=reference(row[x],x<AW?k:32768,4096,65535);
            if (image[y*WIDTH+x]!=want)
                fprintf(stderr,"(%u,%u): input %u wanted %u actual %u\n",
                        x,y,row[x],want,image[y*WIDTH+x]);
            assert(image[y*WIDTH+x]==want);
            changed+=want!=row[x];
        }
    }
    assert(touched && changed && changed<=t.changed && t.changed<=touched);
    printf("Preset %u, %u in filtered rows, %u changed, all %u input samples checked, "
           "margins intact, one edit only\n",preset,touched,changed,WIDTH*HEIGHT);
    fclose(f);
    free(b);
}

int main(int argc,char **argv) {
    assert(argc==2 || argc==4);
    unsigned controls[4];
    assert(fread(controls,sizeof controls,1,stdin)==1);
    ui=controls[0];tab=controls[1];sleep_state=controls[2];confirm=controls[3];
    unsigned h[14];
    assert(fread(h,sizeof h,1,stdin)==1);
    menu=h[0]; state=h[1]; owned=h[2]; trace=h[3]; late=h[4];
    check(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&cpu));
    check(uc_ctl_set_cpu_model(cpu,UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu,0,0x4000000,UC_PROT_ALL));
    check(uc_mem_map(cpu,J,0x10000,UC_PROT_ALL));
    load(argv[1],BL,BL,4);
    load(argv[1],PRO_ADDR_RECBF_COMPRESS_RAW,PRO_ADDR_RECBF_COMPRESS_RAW,4);
    assert(get(BL)==0xebfe5f71 && get(PRO_ADDR_RECBF_COMPRESS_RAW)==PRO_ORIG_RECBF_COMPRESS_RAW);
    put(BL,h[5]); put(PRO_ADDR_RECBF_COMPRESS_RAW,h[6]);
    receive(h[7],h[8]);
    receive(0x898000,4096);
    receive(0x899000,3072);
    unsigned room[2];
    assert(fread(room,sizeof room,1,stdin)==1);
    if (room[1]) receive(room[0],room[1]);
    /* Real 2.13 physical key translation and table. Stub the unrelated
     * 0xD5 status query, then check press, repeat and release separately. */
    load(argv[1],0x119fd68,0x119fd68,0x360);
    load(argv[1],0x1591e24,0x1591e24,0x3c0);
    put(0x129d2d8,0xe3a00000);
    put(0x129d2dc,0xe12fff1e);
    put(0x57e58,0xe3a00001); put(0x57e5c,0xe12fff1e);   /* stock's "which task runs", asked by the shared cancel: 1 */
    assert(call(0x119fd68,22,1,0)==1);
    assert(call(0x119fd68,22,2,0)==0x401);
    assert(call(0x119fd68,22,0,0)==0x801);
    puts("Stock physical OK 22: press 1, repeat 0x401, release 0x801");
    load(argv[1],UI_BL,UI_BL,4);
    put(0x898ff8,h[7]==0xe80000?0x899000:0x899400);
    put(TABLE_PTR,L1);
    assert(fread(saved,sizeof saved,1,stdin)==1 && fgetc(stdin)==EOF);
    negatives();
    if (argc==4) {
        preset=atoi(argv[3]);
        frame(argv[2]);
    }
    check(uc_close(cpu));
    return 0;
}
