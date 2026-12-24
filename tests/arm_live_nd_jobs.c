/* SPDX-License-Identifier: GPL-2.0-only
 * Independent 2.13 stock replay. No payload, sensor, DMA or compressor.
 * Inputs are metadata only. Never map a RAW, output or scratch plane. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unicorn/unicorn.h>
#include "task_state.h"

enum { CTX=0x4000000, JOB=CTX+0x10000, INPUT=JOB+0x38, SP=CTX+0x40000,
       RETURN=CTX+0x60000, DEPTH=JOB+0xe90, SELECTOR=JOB+0xc87,
       POOL=0x0399fbd0, CONFIG=0x02a1d6a8, STATUS=CTX+0x200 };
static uc_engine *arm;
static unsigned depth_reads, selector_reads;
#define OK(e) assert((e)==UC_ERR_OK)
static void word(unsigned addr, unsigned x) { OK(uc_mem_write(arm,addr,&x,4)); }
static unsigned read32(unsigned addr) {
    unsigned x;
    OK(uc_mem_read(arm,addr,&x,4));
    return x;
}
static void set(int reg,unsigned x) { OK(uc_reg_write(arm,reg,&x)); }
static unsigned get(int reg) {
    unsigned x;
    OK(uc_reg_read(arm,reg,&x));
    return x;
}
static void load(FILE *ram,unsigned a,size_t len) {
    uint8_t buf[4096];
    assert(len<=sizeof buf && fseek(ram,a,SEEK_SET)==0 && fread(buf,len,1,ram)==1);
    OK(uc_mem_write(arm,a,buf,len));
}
static void run(unsigned start, unsigned end) {
    uc_err err=uc_emu_start(arm,start,end,0,10000);
    if (err || get(UC_ARM_REG_PC)!=end)
        fprintf(stderr,"Failed at %08x from %08x: %s\n",get(UC_ARM_REG_PC),start,uc_strerror(err));
    assert(err==UC_ERR_OK && get(UC_ARM_REG_PC)==end);
}
static void field_read(uc_engine *u,uc_mem_type t,uint64_t a,int n,int64_t v,void *p) {
    (void)u;(void)t;(void)v;(void)p;
    if (a==DEPTH) { assert(n==1); ++depth_reads; }
    if (a==SELECTOR) { assert(n==1); ++selector_reads; }
}

static unsigned accepted(unsigned tag,unsigned cls,unsigned pa,unsigned rows) {
    word(JOB+0x2c,tag);
    word(INPUT,cls);
    word(INPUT+8,pa);
    word(INPUT+36,rows);
    word(STATUS,0);
    set(UC_ARM_REG_SP,SP);
    set(UC_ARM_REG_LR,RETURN);
    set(UC_ARM_REG_R0,0);
    set(UC_ARM_REG_R1,JOB+0x2c);
    set(UC_ARM_REG_R2,INPUT);
    set(UC_ARM_REG_R3,STATUS);
    run(0x02291610,RETURN);
    assert(get(UC_ARM_REG_SP)==SP);
    return get(UC_ARM_REG_R0);
}

int main(int argc,char **argv) {
    assert(argc==2);
    FILE *ram=fopen(argv[1],"rb");
    assert(ram);
    OK(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&arm));
    OK(uc_ctl_set_cpu_model(arm,UC_CPU_ARM_CORTEX_A7));
    OK(uc_mem_map(arm,0,0x05000000,UC_PROT_ALL));
    load(ram,0x022f7abc,0x54); /* argument loads through stock BL */
    load(ram,0x02291610,0x360);
    load(ram,0x022984dc,0xb0);
    load(ram,0x02297b64,0x178);
    load(ram,0x02322a5c,0x28);
    load(ram,0x023236e8,0x18);
    load(ram,0x021e6c40,0x4c);
    fclose(ram);
    /* A prefix of the calibration pool, with a zero terminator after the
     * supplied records. Force the full stock range check in the guest. */
    uint32_t pool[56], descriptor[12];
    assert(fread(pool,sizeof pool,1,stdin)==1 && fread(descriptor,sizeof descriptor,1,stdin)==1);
    assert(fgetc(stdin)==EOF);
    OK(uc_mem_write(arm,POOL,pool,sizeof pool));
    OK(uc_mem_write(arm,INPUT,descriptor,sizeof descriptor));
    word(0x0399b348,0);
    word(0x02fecd64,9);
    word(CTX,JOB);
    const unsigned pa=descriptor[2], pitch=descriptor[7], rows=descriptor[9];
    assert(pa==0x89193980 && pitch==23616 && descriptor[8]==pitch && rows==8754);
    assert(accepted(1,1,pa,8851)==1); /* Exactly the allocation limit. */
    assert(accepted(1,1,pa,8852)==0);
    assert(accepted(1,1,pa+pitch,rows)==1); /* Range alone cannot identify a job. */
    assert(accepted(2,1,pa,rows)==0 && accepted(1,2,pa,rows)==0);
    assert(accepted(1,1,pa,rows)==1);

    uc_hook hook;
    OK(uc_hook_add(arm,&hook,UC_HOOK_MEM_READ,field_read,NULL,SELECTOR,DEPTH));
    /* Reconstruct the caller frame immediately after copying the output
     * descriptor. Neither the job pointer nor output ownership is inferred. */
    word(SP+8+8,0x0d000000);
    word(SP+8+12,1);
    word(SP+8+24,210678336);
    for (unsigned d=0;d<256;d++) for (unsigned s=1;s<=2;s++) {
        unsigned bits=(d==0x15 || d==0x29)?14:16, mode=(bits-12)/2;
        unsigned lossless=s==1;
        unsigned budget=lossless?0:(bits==14?2688:3072);
        selector_reads=depth_reads=0;
        word(DEPTH,0x7f7f7f00u|d);
        word(SELECTOR,0x7f7f7f00u|s);
        word(STATUS+28,0);
        word(STATUS+40,0);
        set(UC_ARM_REG_R4,STATUS);
        set(UC_ARM_REG_R5,JOB);
        run(0x02322a5c,0x02322a84);
        assert(read32(STATUS+28)==(bits | ((bits*3)<<16)));
        run(0x023236e8,0x02323700);
        assert(read32(STATUS+40)==bits);
        set(UC_ARM_REG_R4,CTX);
        set(UC_ARM_REG_R11,SP+84);
        set(UC_ARM_REG_SP,SP);
        run(0x022f7abc,0x02298548); /* Stop after builder, before submit. */
        assert(get(UC_ARM_REG_SP)==SP-96 && selector_reads==1 && depth_reads==3);
        assert(get(UC_ARM_REG_R8)==(s==2)); /* saved r1 in stock wrapper */
        assert(read32(CONFIG)==((mode<<16)|lossless));
        assert(read32(CONFIG+4)==pitch/2 && read32(CONFIG+8)==12288);
        assert(read32(CONFIG+12)==rows && read32(CONFIG+16)==pitch/2 && read32(CONFIG+20)==rows);
        assert(read32(CONFIG+32)==budget && read32(CONFIG+36)==budget);
        assert(read32(CONFIG+40)==210678336 && read32(CONFIG+56)==pa && !read32(CONFIG+60));
        /* The stock mode writer packs the lossless bit and mode separately.
         * Stop on the BL to the register writer. No MMIO is mapped. */
        set(UC_ARM_REG_R0,CONFIG);
        run(0x021e6c40,0x021e6c84);
        assert(get(UC_ARM_REG_R0)==0xfffa2080u);
        assert(get(UC_ARM_REG_R1)==((lossless<<8)|mode));
        uint32_t cfg[20];
        OK(uc_mem_read(arm,CONFIG,cfg,sizeof cfg));
        assert(fwrite(cfg,sizeof cfg,1,stdout)==1);
    }
    OK(uc_close(arm));
    return 0;
}
