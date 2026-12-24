/* SPDX-License-Identifier: GPL-2.0-only
 * Included by arm_playback_tests.c. Separate guest run with the real still
 * wrapper and parameter builder. Only memset and the original submit service
 * are stubs. No driver instructions or pixel memory are mapped. */
#include "pro_lsraw_watch.h"
#include "pro_hil_bridge.h"

enum { STILL=0x022984dc, PARAM=0x02297b64, SUBMIT_BL=0x02298560,
       SUBMIT=0x022b944c, CLEAR=0x012ba1b4, CONFIG=0x02a1d6a8, RESULT=0x02a1d680,
       CTX=0x80000, INPUT=0x81000, OUTPUT=0x81100, ERROR_BYTE=0x81200 };
static unsigned watch_addr,fmt_calls,submit_calls,clear_calls,rc,ok,produced,duration;
static unsigned ls_low,clock_bad,ls_entry,entered,lossy,ls_pitch_bytes;
static void put32(unsigned addr,unsigned value) {
    check(uc_mem_write(cpu,addr,&value,4));
}
static unsigned getreg(int reg) {
    unsigned v;
    check(uc_reg_read(cpu,reg,&v));
    return v;
}
static void clock_at(unsigned time) {
    put32(PRO_HIL_HW_TICK10MS_ADDR,time/10000u);
    put32(PRO_HIL_HW_TMR7_RELOAD_ADDR,clock_bad?0u:539999u);
    put32(PRO_HIL_HW_TMR7_CUR_ADDR,539999u-time%10000u*54u);
}
static void service(uc_engine *uc,uint64_t pc,uint32_t length,void *ctx) {
    (void)length;(void)ctx;
    unsigned r0=getreg(UC_ARM_REG_R0),r1=getreg(UC_ARM_REG_R1);
    assert(!(getreg(UC_ARM_REG_SP)&7));
    if (pc==CLEAR) {
        assert(!clear_calls++ && r0==RESULT && !r1 && getreg(UC_ARM_REG_R2)==36);
        for (unsigned i=0;i<36;i+=4) put32(RESULT+i,0);
    } else if (pc==ls_entry) {
        assert(!entered++ && r0==CTX && r1==SP-40);
        assert(getreg(UC_ARM_REG_LR)==SUBMIT_BL+4);
    } else {
        assert(pc==SUBMIT && !submit_calls++ && clear_calls==1);
        assert(r0==CTX && r1==SP-40 && word(r1)==CONFIG && word(r1+4)==RESULT);
        assert(!word(RESULT) && !word(RESULT+24));
        assert((word(CONFIG)&0xffffff)==((lossy?1u:2u)<<16)+(1-lossy));
        assert(word(CONFIG+4)==ls_pitch_bytes/2 && word(CONFIG+8)==12288);
        assert(word(CONFIG+16)==11808 && word(CONFIG+20)==8754);
        assert(word(CONFIG+32)==(lossy?2688u:0u) && word(CONFIG+36)==word(CONFIG+32));
        assert(word(CONFIG+40)==150000000 && word(CONFIG+56)==0x40000000);
        assert(word(CONFIG+64)==0x60000000);
        put32(RESULT,ok);
        put32(RESULT+24,produced);
        clock_at(19453+duration);
        check(uc_reg_write(uc,UC_ARM_REG_R0,&rc));
    }
}

static void still_writes(uc_engine *uc,uc_mem_type type,uint64_t addr,int n,int64_t val,void *ctx) {
    (void)uc;(void)type;(void)val;(void)ctx;
    if (addr>=STACK && addr+n<=SP) {
        if (addr<ls_low) ls_low=addr;
        return;
    }
    if (addr>=watch_addr && addr+n<=watch_addr+sizeof(ProLsrawWatch)) return;
    if (addr==fmt_calls && n==4) return;
    if (addr>=CONFIG && addr+n<=CONFIG+80 && !entered && !submit_calls) return;
    if (submit_calls && ((addr==OUTPUT+24 && n==4) || (addr==ERROR_BYTE && n==1))) return;
    fprintf(stderr,"Unexpected still write %llx at %x\n",(unsigned long long)addr,getreg(UC_ARM_REG_PC));
    assert(0);
}

static void test_still(const char *path) {
    uint32_t info[3];
    uint8_t builder[0x178],wrapper[0xb0];
    assert(fread(info,sizeof info,1,stdin)==1);
    watch_addr=info[0]; fmt_calls=info[1]; ls_entry=info[2];
    assert(fread(builder,sizeof builder,1,stdin)==1);
    assert(fread(wrapper,sizeof wrapper,1,stdin)==1);
    assert(getchar()==EOF);
    check(uc_mem_map(cpu,PARAM&~4095u,4096,UC_PROT_READ|UC_PROT_EXEC));
    check(uc_mem_protect(cpu,STILL&~4095u,4096,UC_PROT_READ|UC_PROT_EXEC));
    check(uc_mem_protect(cpu,SUBMIT&~4095u,4096,UC_PROT_READ|UC_PROT_EXEC));
    check(uc_mem_map(cpu,CLEAR&~4095u,4096,UC_PROT_READ|UC_PROT_EXEC));
    check(uc_mem_map(cpu,CONFIG&~4095u,4096,UC_PROT_READ|UC_PROT_WRITE));
    check(uc_mem_map(cpu,CTX,8192,UC_PROT_READ|UC_PROT_WRITE));
    check(uc_mem_map(cpu,PRO_HIL_HW_TICK10MS_ADDR&~4095u,4096,UC_PROT_READ));
    check(uc_mem_map(cpu,PRO_HIL_HW_TMR7_CUR_ADDR&~4095u,4096,UC_PROT_READ));
    check(uc_mem_write(cpu,PARAM,builder,sizeof builder));
    check(uc_mem_write(cpu,STILL,wrapper,sizeof wrapper));
    put32(SUBMIT,0xe12fff1e);
    put32(CLEAR,0xe12fff1e);
    uc_hook a,b,c,d;
    check(uc_hook_add(cpu,&a,UC_HOOK_CODE,service,NULL,CLEAR,CLEAR));
    check(uc_hook_add(cpu,&b,UC_HOOK_CODE,service,NULL,SUBMIT,SUBMIT));
    check(uc_hook_add(cpu,&c,UC_HOOK_CODE,service,NULL,ls_entry,ls_entry));
    check(uc_hook_add(cpu,&d,UC_HOOK_MEM_WRITE,still_writes,NULL,1,0));
    unsigned src[12]={0,0,0x40000000,0,0,0,0,0,23616,8754,0,0};
    put32(SP,ERROR_BYTE);
    put32(OUTPUT+8,0x60000000);
    ls_low=SP;
    /* First replay with the stock BL, then use the serialized card hook.
     * For each, drive identical return, size, status and clock fixtures. */
    unsigned hook=word(SUBMIT_BL);
    assert((hook>>24)==0xeb && hook!=0xeb0083b9);
    for (unsigned pass=0;pass<2;++pass) {
        put32(SUBMIT_BL,pass?hook:0xeb0083b9);
        check(uc_ctl_remove_cache(cpu,STILL,STILL+sizeof wrapper));
        for (unsigned i=0;i<6;++i) {
            lossy=i&1u;
            /* Match the captured lossless still's active width and pitch,
             * including the successful first call. Keep the old synthetic
             * pitch on the second call, which supplies the saved ABI fixture. */
            ls_pitch_bytes=i==1?24576u:23616u;
            src[6]=ls_pitch_bytes*8754;
            src[7]=ls_pitch_bytes;
            check(uc_mem_write(cpu,INPUT,src,sizeof src));
            put32(CTX+0xe90,lossy?21:91);
            put32(OUTPUT+24,150000000);
            put32(ERROR_BYTE,0xffffff55u);
            ok=i!=2;
            rc=i!=3;
            produced=i==4?150000001u:lossy?54000000u:98600000u;
            duration=lossy?31450:67291;
            clock_bad=i==5;
            clock_at(19453);
            submit_calls=clear_calls=entered=0;
            unsigned sp=SP,end=END;
            check(uc_reg_write(cpu,UC_ARM_REG_SP,&sp));
            check(uc_reg_write(cpu,UC_ARM_REG_LR,&end));
            unsigned args[]={CTX,lossy,INPUT,OUTPUT};
            for (int j=0;j<4;++j) check(uc_reg_write(cpu,UC_ARM_REG_R0+j,&args[j]));
            for (int j=4;j<=11;++j) {
                unsigned canary=0x12345600u+j;
                check(uc_reg_write(cpu,UC_ARM_REG_R0+j,&canary));
            }
            uc_err err=uc_emu_start(cpu,STILL,END,0,10000);
            if (err) fprintf(stderr,"Still at %08x: %s\n",getreg(UC_ARM_REG_PC),uc_strerror(err));
            assert(!err && getreg(UC_ARM_REG_PC)==END && getreg(UC_ARM_REG_SP)==SP);
            assert(getreg(UC_ARM_REG_R0)==1 && clear_calls==1 && submit_calls==1 && entered==pass);
            for (int j=4;j<=11;++j) assert(getreg(UC_ARM_REG_R0+j)==0x12345600u+j);
            assert(word(ERROR_BYTE)==(0xffffff00u|(ok?0:11)) && word(OUTPUT+24)==produced);
            ProLsrawWatch s;
            check(uc_mem_read(cpu,watch_addr,&s,sizeof s));
            if (!pass) { assert(!s.seq); continue; }
            assert(s.seq==2*(i+1) && s.version==1 && s.calls==i+1);
            assert(s.stock_return==rc && s.result_ok_byte==ok && s.last_bytes==produced);
            assert(s.width==11808 && s.height==8754 && s.coded_width==12288);
            assert(s.pitch_lanes==ls_pitch_bytes/2);
            if (!i) assert(s.successes==1 && s.pitch_lanes==11808 && s.coded_width>s.pitch_lanes);
            assert(s.mode==(lossy?1u:2u) && s.lossless==!lossy && s.capacity==150000000);
            assert(s.budget_even==(lossy?2688u:0u) && s.budget_even==s.budget_odd);
            assert(s.clock_valid==!clock_bad && s.last_us==(clock_bad?0:duration));
            assert(s.max_us==67291 && s.min_us==(i?31450u:67291u) && s.max_bytes==98600000u);
            assert(s.successes==(i<2?i+1:i==5?3:2) && s.failures==s.calls-s.successes);
            assert(s.lossless_calls==(i+2)/2 && s.lossy_calls==(i+1)/2);
            if (i==1) {
                FILE *f=fopen(path,"wb");
                assert(f && fwrite(&s,sizeof s,1,f)==1 && !fclose(f));
            }
        }
    }
    printf("Still LSRAW %x, 6 original + 6 monitored calls, one submission each, "
           "stock results preserved, simulated clock, peak stack %u bytes\n",base,SP-ls_low);
}
