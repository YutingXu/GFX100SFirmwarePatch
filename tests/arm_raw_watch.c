/* SPDX-License-Identifier: GPL-2.0-only
 * Execute the passive observer in each packaged slot. No pixel banks or
 * cameras mapped. The only writable objects are the stack and report. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
enum { STACK=0x04000000, SP=STACK+4096, END=SP+4, SOURCE=0x02a1d1e0 };
static unsigned record,record_bytes,flip;
#define OK(x) assert((x)==UC_ERR_OK)
static void store(uc_engine *uc,uc_mem_type t,uint64_t a,int n,int64_t v,void *ctx) {
    (void)uc;(void)t;(void)v;(void)ctx;
    assert((a>=STACK && a+n<=SP) || (a>=record && a+n<=record+record_bytes));
}
static void mutate(uc_engine *uc,uc_mem_type t,uint64_t a,int n,int64_t v,void *ctx) {
    (void)t;(void)n;(void)v;(void)ctx;
    /* The producer advances while this copy is being sampled. */
    if (a==SOURCE+40 && flip) {
        unsigned zero=0;
        if (flip==2) OK(uc_mem_write(uc,0x01c9843c,&zero,2));
        else if (flip==3) {
            /* Change only the HDMI RAW setting. Both endpoints are legal. */
            unsigned char mode=2;
            OK(uc_mem_write(uc,0x01c9843d,&mode,1));
        } else if (flip==4) {
            /* Change only the F-Log route within the same HDMI bucket. */
            unsigned char route=6;
            OK(uc_mem_write(uc,0x01c9843c,&route,1));
        } else {
            assert(flip==1);
            OK(uc_mem_write(uc,SOURCE+8,&zero,4));
        }
        flip=0;
    }
}
int main(void) {
    uc_engine *u;
    unsigned meta[5],pc,sp,code,guard=END;
    static unsigned char data[524288];
    assert(fread(meta,sizeof meta,1,stdin)==1 && meta[1]<=sizeof data);
    record=meta[3]; record_bytes=meta[4];
    assert(record_bytes==256 || record_bytes==340 || record_bytes==268);
    OK(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&u));
    OK(uc_ctl_set_cpu_model(u,UC_CPU_ARM_CORTEX_A7));
    OK(uc_mem_map(u,meta[0],sizeof data,UC_PROT_ALL));
    OK(uc_mem_map(u,STACK,8192,UC_PROT_ALL));
    assert(fread(data,meta[1],1,stdin)==1);
    OK(uc_mem_write(u,meta[0],data,meta[1]));
    uc_hook a,b;
    OK(uc_hook_add(u,&a,UC_HOOK_MEM_WRITE,store,0,1,0));
    OK(uc_hook_add(u,&b,UC_HOOK_MEM_READ,mutate,0,SOURCE,SOURCE+43));
    unsigned items;
    while (fread(&items,4,1,stdin)==1) {
        assert(fread(&flip,4,1,stdin)==1);
        while (items--) {
            unsigned addr,len;
            assert(fread(&addr,4,1,stdin)==1 && fread(&len,4,1,stdin)==1);
            assert(len>0 && (addr&4095u)+len<=4096);
            assert(fread(data,len,1,stdin)==1);
            if (uc_mem_read(u,addr,&code,1)!=UC_ERR_OK)
                OK(uc_mem_map(u,addr&~4095u,4096,UC_PROT_READ));
            OK(uc_mem_write(u,addr,data,len));
        }
        sp=SP;
        OK(uc_reg_write(u,UC_ARM_REG_SP,&sp));
        OK(uc_reg_write(u,UC_ARM_REG_LR,&guard));
        OK(uc_emu_start(u,meta[2],END,0,10000));
        OK(uc_reg_read(u,UC_ARM_REG_SP,&sp));
        OK(uc_reg_read(u,UC_ARM_REG_PC,&pc));
        assert(!flip && pc==END && sp==SP);
        OK(uc_mem_read(u,record,data,record_bytes));
        assert(fwrite(data,record_bytes,1,stdout)==1);
    }
    OK(uc_close(u));
    return 0;
}
