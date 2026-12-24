/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"

#define OK(x) do { uc_err e = (x); if (e) { fprintf(stderr,"%s: %s\n",#x,uc_strerror(e)); exit(2); } } while(0)
static uint8_t image[0x80000], lut[32768];
enum { OUT=0x00880000, STACK=0x05000000 };
int main(void) {
    unsigned base, fn, length;
    assert(fread(&base,4,1,stdin)==1 && fread(&fn,4,1,stdin)==1 && fread(&length,4,1,stdin)==1);
    assert((base==0xe80000 || base==0xf80000) && base<=fn && fn<base+length &&
           length<=sizeof image && fread(image,length,1,stdin)==1);
    uc_engine *cpu;
    OK(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&cpu));
    OK(uc_ctl_set_cpu_model(cpu,UC_CPU_ARM_CORTEX_A7));
    OK(uc_mem_map(cpu,base,sizeof image,UC_PROT_READ|UC_PROT_EXEC));
    OK(uc_mem_write(cpu,base,image,length));
    OK(uc_mem_map(cpu,OUT,sizeof lut,UC_PROT_READ|UC_PROT_WRITE));
    OK(uc_mem_map(cpu,STACK,0x2000,UC_PROT_READ|UC_PROT_WRITE));
    unsigned access=0xf00000,fpu=0x40000000, zero=0, output=OUT, ret=base+sizeof image-4;
    OK(uc_reg_write(cpu,UC_ARM_REG_C1_C0_2,&access));
    OK(uc_reg_write(cpu,UC_ARM_REG_FPEXC,&fpu));
    for (unsigned profile=1;profile<=6;profile++) {
        unsigned sp=STACK+0x2000,pc,result;
        memset(lut,0xaa,sizeof lut);
        OK(uc_mem_write(cpu,OUT,lut,sizeof lut));
        OK(uc_reg_write(cpu,UC_ARM_REG_SP,&sp));
        OK(uc_reg_write(cpu,UC_ARM_REG_LR,&ret));
        OK(uc_reg_write(cpu,UC_ARM_REG_R0,&profile));
        OK(uc_reg_write(cpu,UC_ARM_REG_R1,&output));
        OK(uc_reg_write(cpu,UC_ARM_REG_R2,&zero));
        OK(uc_emu_start(cpu,fn,ret,2000000,10000000));
        OK(uc_reg_read(cpu,UC_ARM_REG_PC,&pc));
        OK(uc_reg_read(cpu,UC_ARM_REG_R0,&result));
        OK(uc_reg_read(cpu,UC_ARM_REG_SP,&sp));
        assert(pc==ret && result==1 && sp==STACK+0x2000);
        OK(uc_mem_read(cpu,OUT,lut,sizeof lut));
        assert(fwrite(lut,1,sizeof lut,stdout)==sizeof lut);
    }
    OK(uc_close(cpu));
    return 0;
}
