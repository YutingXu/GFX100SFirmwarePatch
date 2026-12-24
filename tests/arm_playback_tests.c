/* SPDX-License-Identifier: GPL-2.0-only
 * Launch the four packaged menu entry points in an isolated Cortex-A7.
 * The guest has no sensor, filesystem, device mappings or transport. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "pro_trial.h"
#include "pro_native_menus.h"

enum { STACK=0x04000000, SP=STACK+0x2000, END=SP+0x100,
       PRED=0x2170f44, GET=0x21697e4, GATE=0x215b650, COMMIT=0x215debc };
static uc_engine *cpu;
static unsigned base,status,menu,lo=SP,strict,insns,max_cost;
static unsigned allowed[5][2], allowed_count;
#define check(x) assert((x)==UC_ERR_OK)

static uint32_t word(uint32_t p) {
    uint32_t v;
    check(uc_mem_read(cpu,p,&v,sizeof v));
    return v;
}
static void wrote(uc_engine *uc, uc_mem_type t, uint64_t p, int n, int64_t v, void *ctx) {
    (void)uc;(void)t;(void)v;(void)ctx;
    if (p>=STACK && p+n<=SP) {
        if (p<lo) lo=p;
        return;
    }
    for (unsigned i=0;i<allowed_count;++i)
        if (p>=allowed[i][0] && p+n<=allowed[i][1]) return;
    /* Parent catalog queries use the regular 128-byte menu guard. */
    if (!strict && p>=0x89f980 && p+n<=0x89fa00) return;
    fprintf(stderr,"Unexpected write %08llx size %d\n",(unsigned long long)p,n);
    assert(0);
}
static void count(uc_engine *engine, uint64_t pc, uint32_t size, void *user) {
    (void)engine;(void)pc;(void)size;(void)user;
    ++insns;
}
static uint32_t invoke(unsigned entry,unsigned a,unsigned b,unsigned c) {
    unsigned sp=SP,pc=END,flags=0,after=0,lr=END;
    check(task_enter(cpu));
    check(uc_reg_read(cpu,UC_ARM_REG_CPSR,&flags));
    check(uc_reg_write(cpu,UC_ARM_REG_SP,&sp));
    check(uc_reg_write(cpu,UC_ARM_REG_LR,&lr));
    check(uc_reg_write(cpu,UC_ARM_REG_R0,&a));
    check(uc_reg_write(cpu,UC_ARM_REG_R1,&b));
    check(uc_reg_write(cpu,UC_ARM_REG_R2,&c));
    insns=0;
    uc_err err=uc_emu_start(cpu,entry,END,0,10000000);
    check(uc_reg_read(cpu,UC_ARM_REG_PC,&pc));
    check(uc_reg_read(cpu,UC_ARM_REG_SP,&sp));
    check(uc_reg_read(cpu,UC_ARM_REG_CPSR,&after));
    if (err || pc!=END || sp!=SP)
        fprintf(stderr,"Entry %x args %x/%x/%x stopped at %x sp %x, %s\n",
                entry,a,b,c,pc,sp,uc_strerror(err));
    assert(!err && pc==END && sp==SP && !((flags^after)&0xffu));
    if (insns>max_cost) max_cost=insns;
    check(uc_reg_read(cpu,UC_ARM_REG_R0,&a));
    return a;
}
static unsigned result(unsigned group) {
    return invoke(GET,TRIAL_FIRST+group,0,0);
}
static unsigned commit(unsigned group, unsigned selection) {
    invoke(COMMIT,TRIAL_FIRST+group,selection,0);
    return insns;
}
static ProTrialRecord read_record(unsigned group) {
    ProTrialRecord r;
    check(uc_mem_read(cpu,status+group*sizeof r,&r,sizeof r));
    assert(!(r.sequence&1));
    return r;
}
static unsigned options[TRIAL_GROUPS];
static void test_parent(unsigned playback) {
    uint32_t entries=word(playback+20);
    unsigned seen=0;
    for (unsigned i=0;i<40;++i) {
        unsigned id=word(entries+8*i);
        if (id==0x7ffffffe) break;
        if (id<TRIAL_PARENT || id>=TRIAL_PARENT+TRIAL_GROUPS) continue;
        unsigned group=id-TRIAL_PARENT;
        assert(!(seen&(1u<<group)));
        seen |= 1u<<group;
        assert(!invoke(PRED,9,id,0));
        assert(!invoke(GATE,1,9,id));
        invoke(COMMIT,9,id,0);
        unsigned table=word(entries+8*i+4);
        assert(word(table)==107 && word(table+4)==TRIAL_FIRST+group);
        assert(word(table+16)==playback);
        unsigned ent=word(table+20),j=0;
        while (word(ent+8*j)!=0x7ffffffe) {
            assert(j<TRIAL_ACTIONS+4 && word(ent+8*j)==j && !word(ent+8*j+4));
            ++j;
        }
        assert(j>=4);
        options[group]=j-4;
        assert(!result(group) && !read_record(group).sequence);
    }
    assert(seen==(1u<<TRIAL_GROUPS)-1);
}

/* Change only the emulator's read-only table image between invocations.
 * A fault must be isolated to the affected actions, then clear on re-run. */
static void bad_table(unsigned addr,unsigned bits,unsigned group) {
    uint32_t old=word(addr), bad=old^1;
    check(uc_mem_write(cpu,addr,&bad,sizeof bad));
    commit(TRIAL_ALL,1);
    ProTrialRecord all=read_record(TRIAL_ALL), row=read_record(group);
    unsigned groups=(1u<<TRIAL_ALL)-1,actions=(1u<<options[group])-1;
    assert(result(TRIAL_ALL)==3 && all.result==2 && all.tested==groups && all.passed==(groups^(1u<<group)));
    assert(result(group)==options[group]+3 && row.result==2);
    assert(row.tested==actions && row.passed==(actions^bits));
    assert(all.detail[group/2][(group%2)*4+2]==row.passed);
    check(uc_mem_write(cpu,addr,&old,sizeof old));
    commit(TRIAL_ALL,1);
    assert(result(TRIAL_ALL)==2 && read_record(TRIAL_ALL).passed==groups);
    assert(result(group)==options[group]+2 && read_record(group).passed==actions);
    printf("Table fault %x failed mask %02x, recovered on rerun\n",addr,bits);
}
static void test_children(const char *filename) {
    ProTrialRecord snapshot[TRIAL_GROUPS];
    uint8_t before[sizeof(ProNativeMenuState)],after[sizeof before];
    check(uc_mem_read(cpu,menu,before,sizeof before));
    strict=1;
    unsigned total=0;
    for (unsigned group=0;group<TRIAL_GROUPS;++group) {
        unsigned g=TRIAL_FIRST+group,n=options[group];
        for (unsigned item=0;item<=n+4;++item) {
            assert(invoke(PRED,g,item,0)==(item<=n+1?0u:item<=n+3?1u:3u));
            for (unsigned m=1;m<=3;++m)
                assert(invoke(GATE,m,g,item)==(m==1 && item<=n+1));
        }
        commit(group,n+2);commit(group,n+3);commit(group,~0u);
        assert(!read_record(group).sequence);
        for (unsigned i=1;i<=n;++i) {
            unsigned cost=commit(group,i);
            ProTrialRecord r=read_record(group);
            printf("group %u action %u outcome %u instructions %u data", group,i,r.result,cost);
            for (unsigned j=0;j<8;++j) printf(" %u",r.detail[i-1][j]);
            puts("");
            assert(r.version==TRIAL_VERSION && r.group==group && r.count==n);
            assert(r.sequence==2*i && r.last==i && r.result==1);
            assert(r.tested==((1u<<i)-1u) && r.passed==r.tested && result(group)==n+2);
            ++total;
        }
        unsigned cost=commit(group,n+1);
        snapshot[group]=read_record(group);
        assert(snapshot[group].result==1 && snapshot[group].last==n+1);
        assert(snapshot[group].passed==(1u<<snapshot[group].count)-1u);
        assert(result(group)==n+2);
        if (group==TRIAL_ALL) printf("Run All %u instructions\n",cost);
    }
    FILE *fp=fopen(filename,"wb");
    assert(fp);
    for (unsigned i=0;i<TRIAL_GROUPS;++i) {
        ProTrialRecord current=read_record(i);
        if (i<TRIAL_ALL) {
            assert(current.sequence==snapshot[i].sequence+2 && current.passed==snapshot[i].passed);
            assert(!memcmp(current.detail,snapshot[i].detail,sizeof current.detail));
            const unsigned *ref=&snapshot[TRIAL_ALL].detail[i/2][(i%2)*4];
            assert(ref[0]==current.sequence && ref[1]==current.tested);
            assert(ref[2]==current.passed && ref[3]==0);
        }
        assert(fwrite(&current,sizeof current,1,fp)==1);
    }
    assert(!fclose(fp));
    bad_table(0x027254f4,3,TRIAL_MOVIE);              /* A RAW descriptor word the 4:3 table changes. */
    bad_table(0x0275b60c+2*58+24,4,TRIAL_MOVIE);       /* S03 width. */
    bad_table(0x028dc99c+55*64+0x2c,24,TRIAL_MOVIE);   /* FHD clock. */
    bad_table(0x028dc99c+27*64+0x2c,7,TRIAL_MOVIE);    /* UHD clock. */
    bad_table(0x02298544,255,TRIAL_LSRAW);
    bad_table(0x022b94e0,255,TRIAL_LSRAW);
    bad_table(0x021e7740,255,TRIAL_LSRAW);
    commit(TRIAL_MOVIE,1);
    assert(!result(TRIAL_ALL) && result(TRIAL_MOVIE)==options[TRIAL_MOVIE]+2);
    commit(TRIAL_ALL,0);
    for (unsigned i=0;i<TRIAL_GROUPS;++i) {
        ProTrialRecord cleared=read_record(i);
        assert(!result(i) && !cleared.passed && !cleared.tested && !cleared.last);
    }
    check(uc_mem_read(cpu,menu,after,sizeof after));
    assert(!memcmp(before,after,sizeof before));
    printf("Slot %x, %u actions, all groups and reset passed, peak stack %u bytes, max %u instructions\n",
           base,total,SP-lo,max_cost);
}
#include "arm_lsraw_watch.h"

int main(int argc,char **argv) {
    setbuf(stdout,NULL);
    assert(argc==3);
    unsigned info[4];
    assert(fread(info,sizeof info,1,stdin)==1);
    base=info[0];status=info[2];menu=info[3];
    assert(fread(&allowed_count,sizeof allowed_count,1,stdin)==1);
    assert(allowed_count==4 || allowed_count==5);
    assert(fread(allowed,sizeof *allowed,allowed_count,stdin)==allowed_count);
    for (unsigned i=0;i<allowed_count;++i)
        assert((allowed[i][0]>=base && allowed[i][1]<=base+info[1]) ||
               (allowed[i][0]>=0xda0000 && allowed[i][1]<=0xe20000));
    check(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&cpu));
    check(uc_ctl_set_cpu_model(cpu,UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu,0x860000,0x40000,UC_PROT_ALL));
    check(uc_mem_map(cpu,base,0x80000,UC_PROT_ALL));
    check(uc_mem_map(cpu,0xda0000,0x80000,UC_PROT_ALL)); /* Extra room, docs/ROOM.md. */
    /* Stock's "which task runs" says none, so the shared cancel stays out. tests/replay_menu_cancel.py covers it. */
    check(uc_mem_map(cpu,0x57000,4096,UC_PROT_READ|UC_PROT_EXEC));
    const unsigned task[]={0xe3a00000,0xe12fff1e};
    check(uc_mem_write(cpu,0x57e58,task,sizeof task));
    check(uc_mem_map(cpu,STACK,0x3000,UC_PROT_ALL));
    check(uc_mem_map(cpu,0x1526000,4096,UC_PROT_ALL));
    check(uc_mem_map(cpu,0x2150000,0x30000,UC_PROT_ALL));
    check(uc_mem_map(cpu,0x2298000,4096,UC_PROT_READ));
    check(uc_mem_map(cpu,0x22b9000,4096,UC_PROT_READ));
    check(uc_mem_map(cpu,0x21e7000,4096,UC_PROT_READ));
    check(uc_mem_map(cpu,0x2720000,0x40000,UC_PROT_READ));
    check(uc_mem_map(cpu,0x28d0000,0x10000,UC_PROT_READ));
    unsigned access=0xf00000,fpu=0x40000000;
    check(uc_reg_write(cpu,UC_ARM_REG_C1_C0_2,&access));
    check(uc_reg_write(cpu,UC_ARM_REG_FPEXC,&fpu));
    unsigned rec[2];
    static unsigned char data[0x80000];
    for (;;) {
        assert(fread(rec,sizeof rec,1,stdin)==1);
        if (!rec[1]) break;
        assert(rec[1]<=sizeof data && fread(data,rec[1],1,stdin)==1);
        if (uc_mem_write(cpu,rec[0],data,rec[1])!=UC_ERR_OK) {
            /* One page of stock movie tables. */
            assert(!(rec[0]&4095) && rec[1]==4096);
            check(uc_mem_map(cpu,rec[0],4096,UC_PROT_READ));
            check(uc_mem_write(cpu,rec[0],data,rec[1]));
        }
    }
    uc_hook a,b;
    check(uc_hook_add(cpu,&a,UC_HOOK_MEM_WRITE,wrote,NULL,1,0));
    check(uc_hook_add(cpu,&b,UC_HOOK_CODE,count,NULL,1,0));
    test_parent(FUJI_TBL_PLAYBACK_ADDR);
    test_children(argv[1]);
    check(uc_hook_del(cpu,a));
    check(uc_hook_del(cpu,b));
    test_still(argv[2]);
    check(uc_close(cpu));
    return 0;
}
