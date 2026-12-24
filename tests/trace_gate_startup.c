/* SPDX-License-Identifier: GPL-2.0-only
 * Offline, isolated ARM guest. Reuse the checked recorder fixture helpers.
 * No transport, firmware file changes, physical buffers or device I/O. */
#include <stdlib.h>
#pragma clang diagnostic push
/* Renaming the original main removes C's implicit return 0 for that entry only. */
#pragma clang diagnostic ignored "-Wreturn-type"
#define main unused_movie_pools_main
#include "trace_movie_pools.c"
#undef main
#pragma clang diagnostic pop
#include "movie_startup.h"

enum { ROW4 = 0x02736aa8, TASK36 = 0x02338674, RECV = 0x012b6ee8,
       META = 0x041f0000, SOURCE = 0x04200000, SCRATCH_END = 0x92938,
       RAW_SIZE = 0x12de000, WIDE_SIZE = RAW_SIZE + 704*8192 };
static const unsigned inputs[] = {0x01b1e245,0x01b1e24e,0x01b1e634,0x01b1e64a,0x01b1def2};
struct plan {
    const char *name;
    unsigned raw, stride, pitch, rows, right, bottom, full_field;
};
static const struct plan plans[] = {
    {"stock-UHD",   10, RAW_SIZE, 8192, 2340, 64,64,0},
    {"S03-center",  10, RAW_SIZE, 8192, 2340, 64,64,0},
    {"S08-compact",  8, CAPACITY, 7936, 2996, 16,16,0},
    {"S08-active",   8, CAPACITY, 7936, 2996, 16,16,1},
    {"S08-wide",     6, WIDE_SIZE,8192, 3044, 64,64,0},
};
static struct trace {
    const struct plan *p;
    unsigned received, ack, comparisons, border[2], scratch, calibrated, copies;
    unsigned held[33], acquired[33], released[33], stage, hand[33][10];
    unsigned last;
    uint8_t selector[5];
    uint32_t border_cmd[40][6];
} t;

static void arrays(unsigned dest, const unsigned *v, unsigned n) {
    check(uc_mem_write(cpu,dest,v,n*sizeof *v));
}

static void install_plan(const struct plan *p, unsigned list) {
    unsigned d = dir(25);
    assert(word(d)==10 && word(d+4)==list);
    if (p == plans) return;
    if (p->raw==10) {
        unsigned width=3840, left=(3888-width)/2;
        unsigned center[] = {width,2160,left*2,(3887-left-width)*2,48,48};
        arrays(ROW4+0x100,center,6);
        return;
    }
    unsigned a[] = {3882,2912,0,0,0,0}, f[] = {3887,2912,3,2,0,0};
    unsigned e[] = {p->pitch/2,p->rows,67,p->pitch/2-3882-67,66,p->rows-2912-66};
    /* The half-pixel margins here describe the full 3887 x 2912 field. */
    unsigned crop[] = {3840,2880,48,46,32,32}, active[] = {3882,2912,6,4,0,0};
    arrays(ROW4+0x10,a,6);
    for (unsigned j=0; j<4; ++j) arrays(ROW4+0x28+24*j,f,6);
    arrays(ROW4+0xb8,f,6);
    arrays(ROW4+0x88,e,6);
    arrays(ROW4+0x100,p->full_field ? active : crop,6);
    set(ROW4+0xf4,p->right);
    set(ROW4+0xfc,p->bottom);
    for (unsigned i=0; i<p->raw; ++i) {
        unsigned row=PRIVATE_ROWS+48*i;
        uint64_t bank=pa(list+48*(i%2)+8), base=bank+(i/2)*p->stride;
        assert(!(base & 8191) && base+p->stride<=bank+5*RAW_SIZE);
        copy_guest(row,list+48*i,48);
        set(row+4,base);
        check(uc_mem_write(cpu,row+8,&base,8));
        check(uc_mem_write(cpu,row+16,&base,8));
        set(row+24,p->stride);
        set(row+28,p->pitch);
        set(row+32,p->pitch);
        set(row+36,p->stride==CAPACITY ? 3072 : p->rows);
    }
    set(d,p->raw);
    set(d+4,PRIVATE_ROWS);
    if (p->stride == CAPACITY && getenv("GFX_OPEN_GATE_PLANS")) {
        const ProGatePlan *a=linked_plan(word(MODE)&255,p->full_field,1);
        const ProGatePlan *b=linked_plan(word(MODE)&255,p->full_field,2);
        uint32_t expected[72], ring[8][12];
        check(uc_mem_read(cpu,ROW4,expected,sizeof expected));
        check(uc_mem_read(cpu,PRIVATE_ROWS,ring,sizeof ring));
        assert(!memcmp(expected,a->geometry,sizeof expected) && !memcmp(expected,b->geometry,sizeof expected));
        assert(!memcmp(ring,a->raw,sizeof ring) && !memcmp(ring,b->raw,sizeof ring));
        check(uc_mem_write(cpu,ROW4,a->geometry,sizeof a->geometry));
        check(uc_mem_write(cpu,PRIVATE_ROWS,a->raw,sizeof a->raw));
    }
}

static void end_call(void) {
    set_reg(UC_ARM_REG_R0,0);
    set_reg(UC_ARM_REG_PC,reg(UC_ARM_REG_LR));
}

static void fill_request(unsigned ptr) {
    const struct plan *p=t.p;
    uint64_t addr=pa(ptr);
    unsigned pitch=word(ptr+8), width=word(ptr+12), rows=word(ptr+16);
    unsigned k=t.stage==2 ? 25 : t.border[0]<4*p->raw ? 25 : 27;
    unsigned i=t.stage==2 ? t.scratch/2 : t.border[k==27]/4;
    assert(t.held[k] && i<t.held[k]);
    unsigned row=slot(k,i);
    uint64_t base=pa(row+16);
    assert(addr>=base && width && rows && pitch);
    uint64_t end=addr+width+(uint64_t)(rows-1)*pitch;
    if (t.stage==2) {
        assert(t.held[25]==i+1 && t.held[30]==1);
        unsigned offset=(t.scratch&1)?0x50aa0:0xec00;
        assert(addr==base+p->pitch*p->rows+offset);
        assert(pitch==0x41e98 && width==pitch && rows==1);
        ++t.scratch;
        assert(end<=base+p->stride);
    } else {
        assert(t.held[25]==p->raw && t.held[27]==8);
        assert(pitch==word(row+28) && end<=base+word(row+24));
        if (k==25) {
            assert(t.border[0]<40);
            check(uc_mem_read(cpu,ptr,t.border_cmd[t.border[0]],24));
            unsigned total=(3887+64+p->right)*2, h=word(ROW4+0x44);
            unsigned n=t.border[0]%4;
            unsigned starts[]={2*pitch,(66+h)*pitch,2*pitch,2*pitch+7902};
            unsigned sizes[]={total,total,128,p->right*2};
            unsigned heights[]={64,p->bottom,h+64+p->bottom,h+64+p->bottom};
            assert(addr==base+starts[n] && width==sizes[n] && rows==heights[n]);
            assert((addr-base)%pitch+width<=pitch);
        }
        ++t.border[k==27];
    }
}

static void inspect_copy(unsigned dest, unsigned src, unsigned size) {
    const struct plan *p=t.p;
    unsigned i=t.copies/2, j=t.copies%2;
    assert(t.stage==2 && i<t.held[25] && size==0x3fffc && src==SOURCE);
    unsigned start=word(t.hand[25][i]+12);
    unsigned offset=p->pitch*p->rows+(j?0x51f88:0x100e8);
    assert(start && dest==start+offset);
    assert(offset+size<=p->stride);
    ++t.copies;
}

static void startup_hook(uc_engine *uc,uint64_t pc,uint32_t size,void *ctx) {
    (void)ctx;
    assert(cpu==uc && size==4);
    unsigned a=reg(UC_ARM_REG_R0), b=reg(UC_ARM_REG_R1), c=reg(UC_ARM_REG_R2);
    unsigned d=reg(UC_ARM_REG_R3), sp=reg(UC_ARM_REG_SP);
    if (!t.p) return; /* Pristine count checks and paired publisher run independently. */
    switch(pc) {
    case 0x233723c: case 0x23374bc:
        assert(a==t.selector[0] && b==t.selector[1]);
        t.stage=pc==0x233723c?1:2;
        return;
    case 0x23372b0: case 0x2337510:
        /* Only for a private directory, substitute equality at the compare.
         * R6 and all subsequent allocation and release loops see the real count. */
        assert(a==t.p->raw && reg(UC_ARM_REG_R6)==a);
        if (a!=10) {
            assert(word(dir(25)+4)==PRIVATE_ROWS && (a==8 || a==6));
            set_reg(UC_ARM_REG_R0,10);
        }
        ++t.comparisons;
        return;
    case 0x2294cdc:
        assert((a==25 || a==27 || a==30) && !b && !c && t.held[a]<word(dir(a)));
        t.hand[a][t.held[a]++]=d;
        assert(t.stage==1 ? a!=30 : a!=27);
        ++t.acquired[a];
        return;
    case 0x2294ed0: {
        unsigned k=(word(a)>>16)&255;
        assert((k==25||k==27||k==30) && t.held[k]);
        unsigned i=word(dir(k))-t.held[k];
        assert(t.hand[k][i]==a && (word(a)&65535)==i+1);
        assert(pa(a+24)==pa(slot(k,i)+16) && word(a+56)==1);
        --t.held[k];
        ++t.released[k];
        return;
    }
    case 0x22b8990: fill_request(a); break;
    case 0x22b9a7c: {
        unsigned lengths[]={0x5fd000,0x8000,512,256};
        uint64_t addr=a|((uint64_t)b<<32);
        assert(t.held[30]==1 && t.calibrated<4 && word(sp)==lengths[t.calibrated]);
        assert(addr==pa(slot(30,0)+16)+t.last);
        t.last+=word(sp);
        assert(t.last<=word(slot(30,0)+24));
        ++t.calibrated;
        break;
    }
    case 0x22aabac:
        /* Model the unavailable calibration source pointers. */
        assert(a==3 && word(sp+12)==0x2a2c2e4 && word(sp+16)==0x2a2c3b4);
        set(word(sp+12)+0x7c,SOURCE);
        set(word(sp+16)+0x7c,SOURCE);
        break;
    case 0x12b9fbc:
        if (reg(UC_ARM_REG_LR)!=0x22ab09c && reg(UC_ARM_REG_LR)!=0x22ab0c8) return;
        inspect_copy(a,b,c);
        break;
    case SEND:
        if (a==36) {
            assert(!t.received && (word(b)&0xff00ffff)==0x24001296);
            ++t.received;
            assert(word(b+4)==24 && word(b+8)==b+12);
            copy_guest(META,b,36);
            assert(!word(META+12) && !(word(META+16)&255) && word(META+20)==0x232e3e0);
            for (unsigned i=0;i<5;i++) assert((word(META+24+i)&255)==t.selector[i]);
        } else {
            assert(a==32 && (word(b)&0xff00ffff)==0x2000126a);
            assert(word(b+4)==48 && (word(word(b+8)+12)&65535)==247);
            ++t.ack;
        }
        break;
    case 0x2311548:
        fprintf(stderr,"Unexpected stock assert %08x at %08x\n",a,reg(UC_ARM_REG_LR));
        abort();
    default: abort();
    }
    end_call();
}

static void dispatch(const struct plan *p, const uint8_t *selectors) {
    memset(&t,0,sizeof t);
    t.p=p;
    memcpy(t.selector,selectors,5);
    for(unsigned i=0;i<5;i++) check(uc_mem_write(cpu,inputs[i],selectors+i,1));
    assert(!call(0x2330914,0,0,0,0) && t.received==1);
    run(TASK36,RECV,36,0,0,0);
    unsigned receive=reg(UC_ARM_REG_R1);
    copy_guest(receive,META,36);
    set(receive+8,receive+12);
    uc_err err=uc_emu_start(cpu,0x23386bc,RECV,0,500000);
    if (err || reg(UC_ARM_REG_PC)!=RECV)
        fprintf(stderr,"dispatch %s PC %08x LR %08x\n",uc_strerror(err),reg(UC_ARM_REG_PC),reg(UC_ARM_REG_LR));
    check(err);
    assert(reg(UC_ARM_REG_PC)==RECV && t.ack==1 && t.stage==2);
    for(unsigned k=25;k<=30;++k) {
        assert(!t.held[k] && t.acquired[k]==t.released[k]);
        assert(!word(word(RINGS+4*k)+12));
    }
    if (selectors[0]==8) {
        assert(t.comparisons==2 && t.acquired[25]==p->raw*2 && t.acquired[27]==8);
        assert(t.acquired[30]==1 && t.calibrated==4 && t.last==0x605300);
        assert(t.border[0]==p->raw*4 && t.border[1]==(selectors[3]==1?32:0));
        assert(t.scratch==2*p->raw && t.copies==2*p->raw);
    } else {
        assert(!t.comparisons && !t.acquired[25] && !t.acquired[27] && !t.acquired[30]);
    }
}


static void export_startup(FILE *file, unsigned mode) {
    MovieStartup snapshot = {.mode=mode};
    assert(word(dir(25))==8 && word(VECTOR)==8 && word(DELIVERY_PA+0x400)==8);
    check(uc_mem_read(cpu,ROW4,snapshot.geometry,sizeof snapshot.geometry));
    for (unsigned i=0;i<8;++i) {
        const unsigned frame=word(VECTOR+4+4*i);
        assert(frame==FRAME0+i*FRAME_BYTES && word(frame)==i);
        check(uc_mem_read(cpu,slot(25,i),snapshot.slots[i],sizeof snapshot.slots[i]));
        check(uc_mem_read(cpu,DELIVERY_PA+16*i,snapshot.published[i],sizeof snapshot.published[i]));
        check(uc_mem_read(cpu,frame,snapshot.frame[i],sizeof snapshot.frame[i]));
        assert(pa(frame+8)==pa(DELIVERY_PA+16*i) && word(frame+24)==PITCH);
    }
    assert(fwrite(&snapshot,sizeof snapshot,1,file)==1);
}

static void open_startup_guest(const char *ram) {
    setbuf(stdout,NULL);
    check(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&cpu));
    check(uc_ctl_set_cpu_model(cpu,UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu,0,0x5000000,UC_PROT_ALL));
    check(uc_mem_map(cpu,0x78b06000,8192,UC_PROT_READ|UC_PROT_WRITE));
    FILE *f=fopen(ram,"rb"); assert(f);
    uint8_t buf[65536];
    for(unsigned i=0;i<0x2a00000;i+=sizeof buf) {
        assert(fread(buf,1,sizeof buf,f)==sizeof buf);
        check(uc_mem_write(cpu,i,buf,sizeof buf));
    }
    fclose(f);
    unsigned services[]={0x12b6834,0x12b6884,0x12e40f4,0x12b8e88,0x12b6094,
                         0x23221c8,0x12c9144,0x129d648,0x129d2d8,0x25b52b8};
    for(unsigned j=0;j<sizeof services/sizeof services[0];++j) {
        set(services[j],0xe3a00000);
        set(services[j]+4,0xe12fff1e);
    }
    set(0x399b348,5);
    unsigned hooks[]={0x233723c,0x23374bc,0x23372b0,0x2337510,0x2294cdc,0x2294ed0,
                      0x22b8990,0x22b9a7c,0x22aabac,0x12b9fbc,SEND,0x2311548};
    for(unsigned j=0;j<sizeof hooks/sizeof hooks[0];++j) {
        uc_hook hook;
        check(uc_hook_add(cpu,&hook,UC_HOOK_CODE,startup_hook,NULL,hooks[j],hooks[j]));
    }
}

#ifndef GATE_STARTUP_ENTRY
#define GATE_STARTUP_ENTRY main
#endif
int GATE_STARTUP_ENTRY(int argc,char **argv) {
    assert(argc==3);
    open_startup_guest(argv[1]);
    FILE *results=fopen(argv[2],"wb");
    assert(results);
    uint8_t buf[65536];
    uint8_t row[0x120];
    check(uc_mem_read(cpu,ROW4,row,sizeof row));
    uint8_t selectors[5], other[5]={7,4,3,0,1}, yc[5]={8,4,3,1,1};
    const uint8_t measured[5]={8,4,3,0,1};
    assert(fread(selectors,1,5,stdin)==5 && !memcmp(measured,selectors,5));
    /* Reject the earlier 3044-row layout by arithmetic before submitting
     * any image jobs. The compact case keeps the same slot allocation. */
    unsigned needed=(3887+2*64)*2, bytes=3044*7936+SCRATCH_END;
    assert(needed==8030 && bytes-CAPACITY==378168 && bytes-0x1794000==34104);
    printf("Previous S08 layout needs %u bytes per border row and %u per slot, short by %u and %u.\n",
           needed,bytes,needed-7936,bytes-CAPACITY);
    puts("S08 uses private counts in both startup comparisons. The stock code requires 10.");
    puts("Image fills, calibration copies, task delivery and device completion are simulated.");
    uint32_t baseline[40][6], guard_size;
    assert(fread(&guard_size,4,1,stdin)==1 && guard_size && guard_size<=sizeof buf);
    assert(fread(buf,1,guard_size,stdin)==guard_size && getchar()==EOF);
    check(uc_mem_write(cpu,GUARD,buf,guard_size));
    for(unsigned mode=3;mode<=8;++mode) {
        t.p=NULL;
        call(0x2294b78,mode,0,0,0);
        unsigned entry=dir(25),list=word(entry+4);
        for(unsigned j=0;j<sizeof plans/sizeof plans[0];++j) {
            const struct plan *p=&plans[j];
            install_plan(p,list);
            call(0x2294b78,mode,0,0,0);
            t.p=NULL;
            counts(25,10,0x233723c,0x23372cc);
            counts(25,10,0x23374bc,0x233752c);
            unsigned used=p->pitch*p->rows+SCRATCH_END;
            assert(used<=p->stride && 2*(3887+64+p->right)<=p->pitch);
            assert(66+word(ROW4+0x44)+p->bottom<=p->rows);
            assert((p->raw/2)*p->stride<=5*RAW_SIZE);
            if (j==0 || p->stride==CAPACITY) dispatch(p,other);
            dispatch(p,selectors);
            if (!j) memcpy(baseline,t.border_cmd,sizeof baseline);
            if (p->raw==10) assert(!memcmp(baseline,t.border_cmd,sizeof baseline));
            printf("mode %u %-12s slots %u pitch %u extent %u rows %u remaining %u "
                   "acquired and released RAW %u YC %u type30 %u fills %u scratch %u copies %u\n",
                   mode,p->name,p->raw,p->pitch,p->stride,p->rows,p->stride-used,
                   t.acquired[25],t.acquired[27],t.acquired[30],t.border[0],t.scratch,t.copies);
            if (p->stride==CAPACITY && p->bottom==16) {
                t.p=NULL;
                /* No image buffers are mapped. Test publication and frame
                 * callbacks against the same rows and after both releases. */
                paired_publication(mode);
                if (mode==3 || mode==6) export_startup(results,mode);
                puts("Compact plan also passes prior 8-slot publisher and both lookups.");
            }
            if (mode==6) dispatch(p,yc);
            set(entry,10); set(entry+4,list);
            check(uc_mem_write(cpu,ROW4,row,sizeof row));
        }
        t.p=NULL;
        call(0x2294b78,mode,0,0,0);
        dispatch(plans,selectors);
        assert(!memcmp(baseline,t.border_cmd,sizeof baseline));
    }
    puts("Restored all stock rows and rings. 0x1296 dispatched both startup passes,"
         " released every handle and posted 0x126a.");
    assert(!fclose(results));
    check(uc_close(cpu));
    return 0;
}

