/* SPDX-License-Identifier: GPL-2.0-only
 * Isolated GFX100S 2.13 recorder directory, address publisher and consumers.
 * No DMA, physical frame memory, transport or persistent firmware writes. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"

enum {
    DIRECTORY = 0x02734da0, RINGS = 0x02d88a6c, MODE = 0x02fecd64,
    RAW_LIST = 0x027445b8, AUX_LIST = 0x02744568, RAW_OFFSET = 0x84080,
    HANDLE = 0x042b0000, PUBLISHED = 0x042c0000, END = 0x04ff0000
};

static uc_engine *cpu;
#define check(expr) assert((expr) == UC_ERR_OK)
static uint32_t word(unsigned p) {
    uint32_t v;
    check(uc_mem_read(cpu, p, &v, 4));
    return v;
}
static uint64_t pa(unsigned p) {
    return word(p) | ((uint64_t)word(p+4) << 32);
}
static void set(unsigned p, uint32_t v) {
    check(uc_mem_write(cpu, p, &v, 4));
}
static unsigned dir(unsigned type) {
    return DIRECTORY + 8*(33*(word(MODE)&255) + type);
}
static unsigned slot(unsigned type, unsigned i) {
    return word(dir(type)+4) + 48*i;
}
static uint32_t reg(int id) {
    uint32_t r;
    check(uc_reg_read(cpu, id, &r));
    return r;
}
static uint32_t run(unsigned start, unsigned stop, unsigned a, unsigned b,
                    unsigned c, unsigned d) {
    unsigned sp = END-0x10000, lr = END;
    check(uc_reg_write(cpu, UC_ARM_REG_SP, &sp));
    check(uc_reg_write(cpu, UC_ARM_REG_LR, &lr));
    check(uc_reg_write(cpu, UC_ARM_REG_R0, &a));
    check(uc_reg_write(cpu, UC_ARM_REG_R1, &b));
    check(uc_reg_write(cpu, UC_ARM_REG_R2, &c));
    check(uc_reg_write(cpu, UC_ARM_REG_R3, &d));
    uc_err result = uc_emu_start(cpu, start, stop, 0, 500000);
    if (result != UC_ERR_OK || reg(UC_ARM_REG_PC) != stop)
        fprintf(stderr, "ARM %08x stopped at %08x LR %08x (%s) expected %08x\n",
                start, reg(UC_ARM_REG_PC), reg(UC_ARM_REG_LR), uc_strerror(result), stop);
    check(result);
    assert(reg(UC_ARM_REG_PC) == stop);
    return reg(UC_ARM_REG_R0);
}
#define call(start,a,b,c,d) run(start,END,a,b,c,d)

static unsigned find_slot(unsigned type, uint64_t address) {
    return call(0x22950b8, (uint32_t)address, address>>32, type, 0);
}

static uint32_t cpu_address(uint64_t address) {
    return call(0x2313880, (uint32_t)address, address>>32, 1, 0);
}

/* Use the stock public wrappers with nonblocking allocation and no waiters.
 * The stock mode setter selects FIFO (25/26) or free-slot search (27/28). */
static void exercise(unsigned type) {
    unsigned ring = word(RINGS+4*type);
    unsigned n = word(dir(type));
    assert(n && n <= 22 && n == call(0x2295080,type,0,0,0));
    assert(word(ring+16) == n && (word(ring)&255) == (type==27 || type==28));
    for (unsigned cycle=0; cycle<2; ++cycle) {
        for (unsigned i=0; i<n; ++i) {
            unsigned h = HANDLE+64*i, row = slot(type,i);
            assert(call(0x2294cdc,type,1,0,h) == 1);
            assert((word(h)&0xffffff) == (type<<16 | (i+1)));
            assert(word(h+56) == 1 && word(ring+12) == i+1);
            for (unsigned j=0; j<48; j+=4)
                if (j != 4) assert(word(h+8+j) == word(row+j));
            uint64_t base = pa(row+16), end = base+word(row+24);
            assert(find_slot(type,base) == row && find_slot(type,end-1) == row);
            assert(find_slot(type,end) != row);
            assert(word(h+12) == cpu_address(base));
            if (type == 25) {
                uint32_t va = (i&1) ? 0xd3000000u + (uint32_t)(base-0x101000000ull)
                                    : (uint32_t)base;
                assert(word(h+12) == va && cpu_address(end-1) == va+word(row+24)-1);
                assert(find_slot(25,base+RAW_OFFSET) == row);
                if (i&1) assert(!find_slot(25,(uint32_t)base+RAW_OFFSET));
            }
        }
        assert(call(0x2294cdc,type,1,0,HANDLE+64*n) == 0);
        assert(word(ring+12) == n);
        for (unsigned i=0; i<n; ++i) {
            unsigned h = HANDLE+64*i;
            assert(call(0x2294ed0,h,0,0,0) == 1);
            assert((word(h)&0xffff) == 0 && word(ring+12) == n-i-1);
        }
    }
}

/* Enter FILL and R1Init with selector 8. For the YC comparison alone,
 * start at its count read, skipping unrelated RAW allocation. */
static void counts(unsigned type, unsigned expected, unsigned start, unsigned after) {
    unsigned stop = word(dir(type)) == expected ? after : 0x2311548;
    check(uc_ctl_flush_tb(cpu));
    set(END-0x10000,0);
    unsigned r = run(start,stop,8,0,0,0);
    assert(r == (stop == after ? expected : type==25 ? 0x2746e9c : 0x2746ebc));
}

/* Replay both frame consumers up to their unchecked descriptor loads.
 * Stop short of the actual load even when a stale PA has no owner. */
static void consumers(int matched, unsigned offset) {
    enum { MESSAGE = 0x04280000, INFO = MESSAGE+256, REC = 0x04290000 };
    set(MESSAGE,0x126e);
    set(MESSAGE+16,INFO);
    unsigned missing = 0, stale = 0, n = word(dir(25));
    unsigned published = word(PUBLISHED+0x410);
    assert(published == (matched ? n : 10));
    for (unsigned i=0; i<published; ++i) {
        uint64_t raw = pa(PUBLISHED+0x10+16*i);
        check(uc_mem_write(cpu,INFO+8,&raw,8));
        unsigned row = find_slot(25,raw);
        assert(run(0x232df88,0x232e018,REC,MESSAGE,0,0) == row);
        uint32_t fp = END-0x20000, frame = INFO;
        check(uc_reg_write(cpu,UC_ARM_REG_R11,&fp));
        check(uc_reg_write(cpu,UC_ARM_REG_R6,&frame));
        assert(run(0x2334ae4,0x2334af4,0,0,0,0) == row);
        if (!row) ++missing;
        else if (pa(row+16)+offset != raw) ++stale;
        if (matched) assert(row == slot(25,i));
    }
    if (matched) assert(!missing && !stale);
    else {
        assert(missing == (n == 6 ? 2u : 0u));
        assert(stale+missing == (offset == RAW_OFFSET ? 8u : 10u));
    }
}

static void publish(unsigned mode, unsigned request) {
    set(0x1b1e284, (request == 95) << 16);
    call(0x232cf20,PUBLISHED,0,0,0);
    assert(pa(PUBLISHED) == 0x8d000000 && word(PUBLISHED+8) == 0xda80000);
    assert(word(PUBLISHED+0x618) == 16);
    if (mode <= 1) {
        assert(word(PUBLISHED+0x410) == 8);
        for (unsigned i=0; i<8; ++i) {
            unsigned p = PUBLISHED+0x10+16*i;
            assert(pa(p) == 0x8d000000u+0x1b50000*i && word(p+8) == 0x1b50000);
            assert(pa(p+0x200) == 0x9aa80000u+0xa10000*i && word(p+0x208) == 0xa10000);
        }
        return;
    }
    /* Deliberately identical after changing the allocation directory. */
    assert(word(PUBLISHED+0x410) == 10);
    for (unsigned i=0; i<10; ++i) {
        unsigned p = PUBLISHED+0x10+16*i;
        assert(pa(p) == pa(RAW_LIST+8*i)+RAW_OFFSET && word(p+8) == 0x12de000-RAW_OFFSET);
        assert(pa(p+0x200) == pa(AUX_LIST+8*i) && word(p+0x208) == 0xa10000);
    }
    for (unsigned i=0; i<16; ++i) {
        unsigned p = PUBLISHED+0x418+16*i;
        assert(pa(p) == pa(slot(29,i)+16) && word(p+8) == word(slot(29,i)+24));
    }
}

/* The stock setup task clears two lists, builds the pool, builds a separate
 * array of frame-info pointers, and sends a 96-byte command to task 74.
 * Use its own addresses inside Unicorn. No physical frames are mapped. */
enum {
    COMMAND = 0x02d78090, CONTROL = 0x0329fda8, TABLE = CONTROL+0x48,
    FRAME0 = 0x02f3cdc8, FRAME_BYTES = 0x7fe0, SEND = 0x012b6c9c,
    PRIVATE_ROWS = 0x042d0000, NOTICE = 0x042e0000, CONFIG = NOTICE+0x100,
    PRIVATE_PA = NOTICE+0x200, PRIVATE_GEOM = NOTICE+0x300,
    VECTOR = 0x02a7ceec, DELIVERY_PA = 0x02a7cf48,
    GUARD = 0x042f0000, PITCH = 7936, OFFSET = 66*PITCH+128, CAPACITY = 3072*PITCH
};

static void set_reg(int r, uint32_t value) {
    check(uc_reg_write(cpu,r,&value));
}

static void copy_guest(unsigned dest, unsigned src, unsigned size) {
    uint8_t data[0x620];
    assert(size <= sizeof data);
    check(uc_mem_read(cpu,src,data,size));
    check(uc_mem_write(cpu,dest,data,size));
}

typedef struct {
    unsigned lists, frames, rows, capacities, count, info_count, end;
} Inputs;

/* Supply a private list, adjusted loop limits, capacity and pitch to stock
 * ARM code. The stock functions still compute and store every address.
 * No instruction or original list is edited. */
static void candidate_inputs(uc_engine *engine, uint64_t pc, uint32_t size, void *arg) {
    Inputs *seen = arg;
    assert(engine == cpu && size == 4);
    switch (pc) {
        case 0x232c6fc:
            assert(reg(UC_ARM_REG_R5) == RAW_LIST && reg(UC_ARM_REG_R6) == AUX_LIST);
            set_reg(UC_ARM_REG_R5,PRIVATE_PA);
            ++seen->lists;
            break;
        case 0x232c700:
            assert(reg(UC_ARM_REG_R8) == PRIVATE_PA+80);
            set_reg(UC_ARM_REG_R8,PRIVATE_PA+64);
            ++seen->frames;
            break;
        case 0x2296500:
            assert(reg(UC_ARM_REG_R0) == 0x02736aa8);
            set_reg(UC_ARM_REG_R0,PRIVATE_GEOM);
            ++seen->rows;
            break;
        case 0x232c73c:
            assert(reg(UC_ARM_REG_R3) == 0x12de000-OFFSET);
            set_reg(UC_ARM_REG_R3,CAPACITY-OFFSET);
            ++seen->capacities;
            break;
        case 0x232c760:
            assert(reg(UC_ARM_REG_R3) == 10);
            set_reg(UC_ARM_REG_R3,8);
            ++seen->count;
            break;
        case 0x23306dc:
            assert(reg(UC_ARM_REG_R3) == 10);
            set_reg(UC_ARM_REG_R3,8);
            ++seen->info_count;
            break;
        case 0x23306fc:
            assert(reg(UC_ARM_REG_R0) == CONTROL+4+40);
            set_reg(UC_ARM_REG_R0,CONTROL+4+32);
            ++seen->end;
            break;
    }
}

/* Bridge the command to the two stock setter calls and their stock
 * getters. A synthetic local handle (slot 0, revision 0, fields 45/47)
 * models a pre-existing writable/readable pair. Both banks are tested.
 * No hardware access or synchronization occurs between these windows. */
static void bank_copies(void) {
    enum { OBJECTS=0x01a2f3dc, CONTROL_BLOCK=0x02c46be8, DELIVERY=0x02a7cdd0 };
    set(CONTROL_BLOCK+16,0xff0000);
    set(OBJECTS+12,0);
    set(OBJECTS+24+44,0x03000300);
    for (unsigned bank=0; bank<2; ++bank) {
        unsigned vector=0x01a436ec+0x1e20*bank;
        /* Deliberately make the global default point at the opposite bank.
         * A valid handle can override it. An absent handle must fall back. */
        set(OBJECTS+8,bank^1);
        set(OBJECTS+20,bank);
        assert(call(0x134f3c8,0,0,0,0) == (bank^1));
        assert(call(0x1346e9c,UINT32_MAX,0,0,0) == 0x01a43718+0x1e20*(bank^1));
        set(vector,UINT32_MAX);
        set(vector+44+0x410,UINT32_MAX);
        set_reg(UC_ARM_REG_R5,COMMAND);
        set_reg(UC_ARM_REG_R6,CONTROL_BLOCK);
        run(0x2409074,0x2409094,0,0,0,0);
        for (unsigned j=0; j<44; j+=4) assert(word(vector+j) == word(COMMAND+0x1c+j));
        for (unsigned j=0; j<0x620; j+=4) assert(word(vector+44+j) == word(TABLE+j));
        assert(call(0x1346e9c,0xff0000,0,0,0) == vector+44);
        set_reg(UC_ARM_REG_R4,DELIVERY);
        set_reg(UC_ARM_REG_R5,CONTROL_BLOCK);
        set_reg(UC_ARM_REG_R11,END-0x20000);
        run(0x2408374,0x24083c0,0,0,0,0);
        for (unsigned j=0; j<44; j+=4)
            assert(word(DELIVERY+0x11c+j) == word(vector+j));
        for (unsigned j=0; j<0x408; j+=4)
            assert(word(DELIVERY+0x178+j) == word(TABLE+16+j));
    }
}

static void setup_command(unsigned mode, int candidate_plan) {
    assert((word(MODE)&255) == mode);
    unsigned n = candidate_plan ? 8 : 10;
    Inputs seen = {0};
    uc_hook hooks[3];
    if (candidate_plan) {
        for (unsigned i=0; i<n; ++i) copy_guest(PRIVATE_PA+8*i,slot(25,i)+16,8);
        copy_guest(PRIVATE_GEOM,0x02736aa8,0x120);
        set(PRIVATE_GEOM+0x88,PITCH/2);
        check(uc_hook_add(cpu,&hooks[0],UC_HOOK_CODE,candidate_inputs,&seen,0x232c6fc,0x232c760));
        check(uc_hook_add(cpu,&hooks[1],UC_HOOK_CODE,candidate_inputs,&seen,0x2296500,0x2296500));
        check(uc_hook_add(cpu,&hooks[2],UC_HOOK_CODE,candidate_inputs,&seen,0x23306dc,0x23306fc));
    }
    check(uc_ctl_flush_tb(cpu));
    /* Caller selector 6 and empty ancillary state are controlled inputs. */
    assert(run(0x2267f4c,SEND,6,CONFIG,0,0) == 74);
    unsigned head = reg(UC_ARM_REG_R1), body = word(head+8);
    assert((word(head)&0xff00ffff) == 0x4a001448 && word(head+4) == 96);
    if (candidate_plan) {
        for (unsigned i=0; i<3; ++i) check(uc_hook_del(cpu,hooks[i]));
        assert(seen.lists == 1 && seen.frames == 1 && seen.rows == n &&
               seen.capacities == n && seen.count == 1 && seen.info_count == 1 && seen.end == 1);
    }
    /* Bridge only the RTOS transfer. Resume task 74 with the copied message.
     * 0x023aade0 selects its destination via table[2] and copies the body. */
    enum { QUEUE = 0x337ab18 };
    assert(word(0x275c1f0+8) == COMMAND);
    copy_guest(QUEUE+4,head,8);
    set(QUEUE+12,QUEUE+16);
    copy_guest(QUEUE+16,body,96);
    set_reg(UC_ARM_REG_R5,QUEUE);
    set_reg(UC_ARM_REG_R6,UINT32_MAX);
    run(0x23aadb4,0x23a3908,0,0,0,0);
    assert(reg(UC_ARM_REG_R0) == 2);
    for (unsigned k=0; k<96; k+=4) assert(word(COMMAND+k)==word(QUEUE+16+k));
    assert(word(COMMAND+8) == 0x2267e84 && word(COMMAND+0x48) == TABLE);
    assert(word(COMMAND+0x1c) == n && word(CONTROL+4) == n && word(TABLE+0x410) == n);
    assert(pa(TABLE) == 0x8d000000 && word(TABLE+8) == 0xda80000 && word(TABLE+0x618)==16);
    for (unsigned i=0; i<10; ++i) {
        unsigned p = TABLE+16*i;
        if (i >= n) {
            assert(!word(COMMAND+0x20+4*i) && !pa(p+16) && !word(p+24));
            assert(!pa(p+0x210) && !word(p+0x218));
            continue;
        }
        unsigned info = word(COMMAND+0x20+4*i);
        assert(info == FRAME0+i*FRAME_BYTES && word(info+0x78) == info+4048);
        unsigned offset = candidate_plan ? OFFSET : RAW_OFFSET;
        assert(pa(p+16) == pa(slot(25,i)+16)+offset);
        assert(word(p+24) == word(slot(25,i)+24)-offset);
        assert(pa(p+0x210) == pa(slot(26,i)+16) && word(p+0x218) == 0xa10000);
    }
    for (unsigned i=0; i<16; ++i) assert(pa(TABLE+0x418+16*i) == pa(slot(29,i)+16));
    bank_copies();
}

/* The acquisition step is synthetic. Re-enter at the published callback,
 * which creates 0x126e and passes a pointer-sized body to task 32. */
static void post_frame(unsigned info) {
    assert(run(word(COMMAND+8),SEND,23,info,0,0) == 32);
    unsigned head = reg(UC_ARM_REG_R1);
    assert((word(head)&0xff00ffff) == 0x2000126e && word(head+4) == 4);
    assert(word(head+8) == head+16 && word(head+16) == info);
    copy_guest(NOTICE,head,20);
    set(NOTICE+8,NOTICE+16);
}

static void callback(unsigned index, int reduced) {
    unsigned info = word(VECTOR+4+4*index);
    set(info,index);
    copy_guest(info+8,DELIVERY_PA+16*index,8);
    set(info+24,reduced ? PITCH : 8192);
    post_frame(info);
}

static void replay_saved(const uint8_t *frames, unsigned size) {
    if (!size) return;
    for (unsigned pos=0; pos<size; pos+=32) {
        unsigned i = pos/32%10, info=word(VECTOR+4+4*i);
        check(uc_mem_write(cpu,info,frames+pos,32));
        assert(word(info) == i && pa(info+8) == pa(DELIVERY_PA+16*i));
        post_frame(info);
        assert(run(0x232df88,0x232e018,0x04290000,NOTICE,0,0) == slot(25,i));
        set_reg(UC_ARM_REG_R11,END-0x20000);
        set_reg(UC_ARM_REG_R6,word(NOTICE+16));
        assert(run(0x2334ae4,0x2334af4,0,0,0,0) == slot(25,i));
    }
    printf("%u saved frame metadata records resolve through the stock callback and both lookup sites.\n",
           size/32);
}

static unsigned guard(unsigned mode) {
    return call(GUARD,NOTICE,mode,0,0);
}

static void invalid_notices(unsigned mode, unsigned i) {
    unsigned info = FRAME0+i*FRAME_BYTES;
    unsigned row = slot(25,i), p = DELIVERY_PA-16+16*i;
    const uint32_t faults[][2] = {
        {NOTICE,0x2000126d}, {NOTICE+4,8}, {NOTICE+8,0xfffffff0},
        {NOTICE+16,0}, {NOTICE+16,info+4}, {NOTICE+16,FRAME0+8*FRAME_BYTES},
        {NOTICE+16,0xfffffff0}, {info+8,word(info+8)+128},
        {info+8,word(row+16)}, {info+8,word(row+16)+CAPACITY},
        {info+12,word(info+12)^1}, {info+24,8192}, {COMMAND+0x1c,10},
        {COMMAND+0x20+4*i,0xfffffff0}, {COMMAND+0x48,0xfffffff0},
        {dir(25),10}, {dir(25)+4,0xfffffff0}, {row+16,word(row+16)+8192},
        {row+24,CAPACITY-1}, {row+28,8192}, {row+36,3071},
        {DELIVERY_PA+0x400,10}, {DELIVERY_PA+16*8,1}, {p+24,CAPACITY-OFFSET-1},
        {info,i^1}, {VECTOR,10}, {VECTOR+4+4*i,0xfffffff0}, {VECTOR+36,1},
        {p+16,word(p+16)+128}, {p+0x210,word(p+0x210)+1}
    };
    _Static_assert(sizeof faults/sizeof faults[0] == 30, "update per-mode fault count");
    for (unsigned j=0; j<sizeof faults/sizeof faults[0]; ++j) {
        unsigned addr = faults[j][0], saved = word(addr);
        assert(saved != faults[j][1]);
        set(addr,faults[j][1]);
        assert(!guard(mode));
        set(addr,saved);
    }
    assert(!guard(mode+1) && !call(GUARD,0xfffffff0,mode,0,0));
    assert(guard(mode) == row);
}

/* Check every notice through both real lookup sites. The guard runs
 * separately and in isolation, never as a hook on the stock image. */
static void paired_publication(unsigned mode) {
    setup_command(mode,1);
    /* Discard input staging, as observed in the UHD metadata receipts.
     * The ARM guard must rely on the copies, never the old pointer target. */
    uint8_t empty[0x620] = {0};
    check(uc_mem_write(cpu,TABLE,empty,sizeof empty));
    check(uc_mem_write(cpu,CONTROL,empty,52));
    for (unsigned i=0; i<8; ++i) {
        callback(i,1);
        unsigned expected = guard(mode);
        assert(expected == slot(25,i));
        invalid_notices(mode,i);
        assert(run(0x232df88,0x232e018,0x04290000,NOTICE,0,0) == expected);
        set_reg(UC_ARM_REG_R11,END-0x20000);
        set_reg(UC_ARM_REG_R6,word(NOTICE+16));
        assert(run(0x2334ae4,0x2334af4,0,0,0,0) == expected);
    }
}

/* Change one guest directory entry to a private list. Compare the unmodified
 * publisher with the separate paired publication experiment. */
static void candidate(unsigned mode, unsigned type, unsigned n, unsigned lines,
                      unsigned stride, unsigned pitch) {
    unsigned entry = dir(type), count = word(entry), list = word(entry+4);
    unsigned scratch = 0x042d0000;
    assert(n < count && (type == 25 || type == 28));
    for (unsigned i=0; i<n; ++i) {
        uint64_t address;
        assert(fread(&address,8,1,stdin) == 1);
        unsigned p = scratch+48*i;
        for (unsigned j=0; j<48; j+=4) set(p+j,word(list+48*i+j));
        assert((address>>31) == word(p));
        set(p+4,(uint32_t)address);
        check(uc_mem_write(cpu,p+8,&address,8));
        check(uc_mem_write(cpu,p+16,&address,8));
        set(p+24,stride);
        set(p+28,pitch);
        if (type == 25) set(p+32,pitch);
        set(p+36,lines);
    }
    set(entry,n);
    set(entry+4,scratch);
    call(0x2294b78,mode,0,0,0);
    exercise(type);
    if (type == 25) {
        counts(25,10,0x233723c,0x23372cc);
        counts(25,10,0x23374bc,0x233752c);
        publish(mode,91);
        publish(mode,95);
        unsigned offset = 66*pitch + 128;
        consumers(0,offset);
        /* Positive control with matched synthetic notices, without touching
         * the publisher or its source tables. Only PA lookup is exercised. */
        set(PUBLISHED+0x410,n);
        for (unsigned i=0; i<n; ++i) {
            unsigned p = PUBLISHED+0x10+16*i;
            uint64_t address = pa(slot(type,i)+16)+offset;
            check(uc_mem_write(cpu,p,&address,8));
            set(p+8,stride-offset);
            assert(find_slot(type,address+pitch*(pitch==7936?2956:lines)-1) == slot(type,i));
        }
        consumers(1,offset);
        if (pitch == PITCH) {
            paired_publication(mode);
            printf("ARM mode %u paired 8-slot publisher and callback passed. "
                   "256 invalid notices or table faults rejected before consumers.\n",mode);
        }
    }
    set(entry,count);
    set(entry+4,list);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    setbuf(stdout,NULL);
    check(uc_open(UC_ARCH_ARM,UC_MODE_ARM,&cpu));
    check(uc_ctl_set_cpu_model(cpu,UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu,0,0x5000000,UC_PROT_ALL));
    check(uc_mem_map(cpu,0x78b06000,8192,UC_PROT_READ|UC_PROT_WRITE));
    FILE *f = fopen(argv[1],"rb");
    assert(f);
    uint8_t chunk[65536];
    for (unsigned i=0; i<0x2a00000; i+=sizeof chunk) {
        assert(fread(chunk,1,sizeof chunk,f) == sizeof chunk);
        check(uc_mem_write(cpu,i,chunk,sizeof chunk));
    }
    fclose(f);
    unsigned guard_size, saved_size;
    uint8_t saved_frames[2*20*32];
    assert(fread(&guard_size,4,1,stdin)==1 && guard_size && guard_size<=sizeof chunk);
    assert(fread(&saved_size,4,1,stdin)==1 && saved_size<=sizeof saved_frames && !(saved_size%640));
    assert(fread(chunk,1,guard_size,stdin) == guard_size);
    check(uc_mem_write(cpu,GUARD,chunk,guard_size));
    assert(fread(saved_frames,1,saved_size,stdin)==saved_size);
    set(0x399b348,5);
    /* Model RTOS semaphore success and disable logging. */
    set(0x25b52b8,0xe12fff1e);
    const unsigned services[] = {0x12b6834,0x12b6884,0x12e40f4,0x12b8e88,0x12b6094};
    for (unsigned i=0; i<sizeof services/sizeof services[0]; ++i) {
        set(services[i],0xe3a00000);
        set(services[i]+4,0xe12fff1e);
    }
    for (unsigned mode=0; mode<9; ++mode) {
        if (mode == 2) continue;
        call(0x2294b78,mode,0,0,0);
        assert(call(0x2294cbc,0,0,0,0) == mode);
        publish(mode,91);
        if (mode<=1) continue;
        publish(mode,95);
        consumers(1,RAW_OFFSET);
        setup_command(mode,0);
        if (mode == 6) replay_saved(saved_frames,saved_size);
        for (unsigned i=0; i<10; ++i) {
            callback(i,0);
            assert(!guard(mode));
        }
        for (unsigned type=25; type<=29; ++type) exercise(type);
        counts(25,10,0x233723c,0x23372cc);
        counts(25,10,0x23374bc,0x233752c);
        counts(27,8,0x23372e4,0x233730c);
        set(dir(27),7);
        counts(27,8,0x23372e4,0x233730c);
        set(dir(27),8);
        uint32_t plan[5];
        for (unsigned i=0; i<5; ++i) {
            assert(fread(plan,4,5,stdin) == 5);
            candidate(mode,plan[0],plan[1],plan[2],plan[3],plan[4]);
        }
        printf("ARM mode %u stock and reduced rings passed two fill/full/release cycles. "
               "Both RAW count errors reached. Stale notices at both lookups "
               "(8/10 at 8192, 10/10 at 7936), 2 NULLs for n=6. Matched PA controls pass.\n",mode);
    }
    assert(getchar() == EOF);
    puts("Stock and guest 0x1448 messages, both setter banks, 0x408-byte delivery copy "
         "and 0x126e callback verified in all six movie modes.");
    check(uc_close(cpu));
}
