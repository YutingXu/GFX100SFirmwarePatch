/* SPDX-License-Identifier: GPL-2.0-only
 * See emulate_live_nd.py. Stock dispatch and descriptor handling, simulated
 * capture-task leases, stock job bookkeeping and compressor hardware. */
#define _POSIX_C_SOURCE 200112L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "../payload/src/pro_live_nd_dgo_hook.h"

enum { CTX = 0x4000000, JOB = CTX+0x10000, INPUT = JOB+0x38, OUTPUT = JOB+0x698,
       RESERVE = CTX+0x100, RELEASE = RESERVE+4, CLEAN = RELEASE+4, PRODUCER = CTX+0x200,
       TICKET = CTX+0x300, SP = 0x4fe0000, END = 0x4ff0000,
       RAW = 0x10000000, SCRATCH = 0x20000000, BX_LR = 0xe12fff1e,
       SITE = PRO_ADDR_RECBF_COMPRESS_RAW, COMPRESS = PRO_ADDR_STOCK_COMPRESS_RAW };
enum { INIT, MENU, ARM = MENU, VALUE, DISARM = VALUE, BIND, PUBLISH, WORDS, STATE, TRACE, STOCK_PUBLISH, JOB_TRACE,
       RAW_TRAMPOLINE, PROCESSOR, NSYMS };
enum { STOCK_RAW = 0xa0000000u, STOCK_SCRATCH = 0xc0000000u, PROOF = TICKET+64,
       MAPS = 0x34e1768, POOL = 0x399fbd0, POOL_MODE = 0x399b348, POOL_STATE = 0x2fecd64,
       L1_PTR = 0x5b624, L1 = 0x120000, SECTIONS = 0x122180 };
static uc_engine *cpu;
static uint32_t sym[NSYMS];
static uint32_t serial, count, words, pitch, height, n, released, cleaned, held, result;
static uint16_t *raw;
static uint32_t *scratch;
static uint32_t input_va = RAW, scratch_va = SCRATCH;
static uint32_t stock_path, inject_address, inject_word;
static uint32_t pool_lead, pool_tail, descriptor_va = 1;
static ProLiveNdTrace trace;
static ProLiveNdDgoState counters;
#define check(expr) assert((expr) == UC_ERR_OK)
_Static_assert(sizeof(ProLiveNdTrace) == 48, "ND diagnostic layout");

static void load(const char *file, uint32_t va, size_t length) {
    static uint8_t buf[512*1024];
    FILE *f = fopen(file, "rb");
    assert(f && length <= sizeof buf);
    if (length) {
        assert(!fseek(f, va, SEEK_SET) && fread(buf, 1, length, f) == length);
    } else {
        length = fread(buf, 1, sizeof buf, f);
        assert(length && fgetc(f) == EOF && !ferror(f));
    }
    check(uc_mem_write(cpu, va, buf, length));
    fclose(f);
}

static uint32_t get(uint32_t addr) {
    uint32_t v;
    check(uc_mem_read(cpu, addr, &v, 4));
    return v;
}

static void put(uint32_t addr, uint32_t v) {
    check(uc_mem_write(cpu, addr, &v, 4));
}

static uint32_t reg(int id) {
    uint32_t v;
    check(uc_reg_read(cpu, id, &v));
    return v;
}

static void set(int id, uint32_t v) {
    check(uc_reg_write(cpu, id, &v));
}

static void run(uint32_t start, uint32_t end) {
    /* A previous start can be this run's stop address. Drop that translated
     * block so Unicorn observes the new boundary when visiting it again. */
    check(uc_ctl_remove_cache(cpu, end, end+4));
    uc_err e = uc_emu_start(cpu, start, end, n > 256 ? 120000000 : 2000000, 0);
    if (e || reg(UC_ARM_REG_PC) != end)
        fprintf(stderr, "ARM start %x halted at %x, %s\n", start, reg(UC_ARM_REG_PC), uc_strerror(e));
    check(e);
    assert(reg(UC_ARM_REG_PC) == end);
}

static uint32_t call(int fn, uint32_t a, uint32_t b, uint32_t c) {
    set(UC_ARM_REG_SP, SP);
    set(UC_ARM_REG_LR, END);
    set(UC_ARM_REG_R0, a);
    set(UC_ARM_REG_R1, b);
    set(UC_ARM_REG_R2, c);
    run(sym[fn], END);
    assert(reg(UC_ARM_REG_SP) == SP);
    return reg(UC_ARM_REG_R0);
}

static void snapshot(void) {
    check(uc_mem_read(cpu, sym[TRACE], &trace, sizeof trace));
    check(uc_mem_read(cpu, sym[STATE], &counters, sizeof counters));
    assert(!counters.busy && !counters.last_swallow_cnt);
    assert(trace.sequence && !(trace.sequence & 1) && trace.releases == released);
}

/* The only capture-provider stubs. A real capture task must own the planes,
 * acquire jobs, attest exposure and restore its own state on release. */
static void provider(uc_engine *uc, uint64_t pc, uint32_t size, void *user) {
    (void)uc; (void)size; (void)user;
    uint32_t a = reg(UC_ARM_REG_R0), b = reg(UC_ARM_REG_R1);
    assert(!(reg(UC_ARM_REG_SP) & 7) && reg(UC_ARM_REG_R2) == CTX);
    if (pc == RESERVE) {
        assert(!held && a == count);
        held = ++serial;
        cleaned = result = 0;
        uint32_t lease[] = {scratch_va, words, pitch, height};
        check(uc_mem_write(cpu, b, lease, sizeof lease));
        set(UC_ARM_REG_R0, held);
    } else if (pc == CLEAN) {
        assert(held && !cleaned && a == input_va && b == n*2);
        ++cleaned;
    } else {
        assert(pc == RELEASE && held && a == held);
        result = b;
        assert(cleaned == (result == PRO_ND_COMPLETE));
        ++released;
        held = 0;
    }
}

/* Use actual 2.13 instructions to identify the earlier timer and selector
 * interfaces. Neither call supplies an owned sequence of compression jobs. */
static void burst_boundaries(const char *stock) {
    load(stock, 0x22ee26c, 24);
    set(UC_ARM_REG_R6, 97);
    set(UC_ARM_REG_R11, SP);
    run(0x22ee26c, 0x1296c04);
    assert(reg(UC_ARM_REG_R0) == 97 && !reg(UC_ARM_REG_R1));
    assert(reg(UC_ARM_REG_R2) == 0x22c6750 && reg(UC_ARM_REG_R3) == SP-32);
    load(stock, 0x239b8e8, 0x304);
    load(stock, 0x25b76d0, 48); /* stock selector thresholds */
    load(stock, 0x23d5884, 48);
    put(0x1328d8c, 0xe3a00000); /* selector's external mode predicate -> false */
    put(0x1328d90, BX_LR);
    put(0x133c880, BX_LR); /* first request consumer */
    /* The same request ID (21) can carry a zero or a one. A synthetic
     * threshold input of 1400 exercises the stock table's final row. */
    for (unsigned request = 0; request < 3; ++request) {
        set(UC_ARM_REG_SP, SP-160);
        set(UC_ARM_REG_R11, SP);
        put(SP-144, 0xffffffff);
        put(SP-140, request == 2);
        put(SP-140+16, 1400);
        put(SP-140+20, request == 1);
        run(0x23d5884, 0x133c880);
        assert(reg(UC_ARM_REG_R2) == (request == 1 ? 1 : 21));
        run(0x133c880, 0x133c930);
        assert(reg(UC_ARM_REG_R2) == (request == 2));
    }
    puts("Stock timer forwards r6 and callback, selector ID/flag pairs (21,0), (1,0), (21,1)");
}

enum { ODD, FULL, TAIL, HALFWORD };
static void begin(unsigned shift, unsigned layout, int compact, int short_lease) {
    pitch = layout == FULL ? 23616 : layout == ODD ? 34 : 36;
    height = layout == FULL ? 8754 : 9;
    n = pitch/2 * height;
    count = 1u << shift;
    uint32_t required = (n*(count == 2 ? 2 : 3)+3)/4;
    assert(call(WORDS, pitch, height, count) == required);
    words = (compact ? required : n) - short_lease;
    scratch[words] = 0xabcdef12;
    raw[n] = 0xcafe;
    unsigned before = released;
    call(ARM, 1u << shift, 0, 0);
    snapshot();
    assert(trace.sequence_id == serial && trace.target == count);
    assert(trace.required_words == required && trace.scratch_words == words);
    assert(get(sym[STATE]+4) == !short_lease);
    if (short_lease) {
        assert(result == PRO_ND_BAD_LEASE && released == before+1 && !held);
    } else {
        assert(trace.result == PRO_ND_RESERVED && released == before && held);
    }
}

static void offer(unsigned index, unsigned pa, unsigned exposure) {
    uint32_t t[] = {JOB, input_va, n, pa, 1, serial, index, count, exposure, 0, 256, 1};
    check(uc_mem_write(cpu, TICKET, t, sizeof t));
    assert(call(PUBLISH, TICKET, 0, 0));
}

static void pool_row(unsigned i, unsigned tag, unsigned cls, unsigned lo, unsigned hi, unsigned len) {
    uint32_t row[14] = {tag, 0, cls, 0, lo, hi, 0, 0, len};
    check(uc_mem_write(cpu, POOL+56*i, row, sizeof row));
}

static void stock_ticket(unsigned index, unsigned pa) {
    unsigned hi = stock_path == 2, tag = 37+index;
    unsigned scratch_pa = hi ? 0x70000000 : STOCK_SCRATCH;
    uint32_t t[] = {JOB, input_va, n, pa, hi, serial, index, count, 9, 0, 256, 1};
    uint32_t p[] = {tag, 17, 211, 19, hi ? 42u : 0u, hi ? 43u : 0u, scratch_pa, hi};
    check(uc_mem_write(cpu, TICKET, t, sizeof t));
    check(uc_mem_write(cpu, PROOF, p, sizeof p));
    put(JOB+0x2c, tag);
}

static void stock_rows(unsigned frame, unsigned pa) {
    stock_ticket(frame, pa);
    pool_row(0, 37+frame, 17, pa-pool_lead*pitch, stock_path == 2, 2*n);
    put(POOL+36, pitch);
    put(POOL+44, pool_lead+height+pool_tail);
    pool_row(1, 211, 19, get(PROOF+24), get(PROOF+28), words*4);
    pool_row(2, 37+frame, 23, 0x50000000, 1, 0x1000);
}

/* Run task dispatch case 22, both actual descriptor checks and the patched
 * BL through the production A/B trampoline. Observe the compressor arguments
 * before simulating its hardware result, then let stock replace job+0x38. */
static void capture(unsigned pa) {
    uint32_t previous_trace = get(sym[JOB_TRACE]);
    const ProRawBufDesc in = {.pa_lo=pa, .pa_hi=stock_path != 1, .pitch=pitch, .width_bytes=pitch,
                              .height=height, .meta0=17, .meta1=stock_path && descriptor_va ? input_va : 0};
    const ProRawBufDesc out = {.pa_lo=0x50000000, .pa_hi=1, .meta0=23, .meta1=0x5a, .pad={0,0,0x1000}};
    check(uc_mem_write(cpu, INPUT, &in, sizeof in));
    check(uc_mem_write(cpu, OUTPUT, &out, sizeof out));
    set(UC_ARM_REG_R5, CTX);
    set(UC_ARM_REG_SP, SP);
    if (inject_address) {
        /* Invalidate the producer claim after both actual stock checks. */
        run(0x2306f78, SITE);
        uint32_t old = get(inject_address);
        put(inject_address, inject_word);
        run(SITE, COMPRESS);
        put(inject_address, old);
        inject_address = 0;
    } else run(0x2306f78, COMPRESS);
    assert(reg(UC_ARM_REG_LR) == SITE+4 && reg(UC_ARM_REG_SP) == SP-88);
    assert(reg(UC_ARM_REG_R0) == JOB && reg(UC_ARM_REG_R1) == 1);
    assert(reg(UC_ARM_REG_R2) == INPUT && reg(UC_ARM_REG_R3) == SP-80);
    assert(get(SP-88) == SP-25 && get(INPUT+8) == pa && get(SP-80+8) == out.pa_lo);
    ProRawJobTrace metadata;
    check(uc_mem_read(cpu, sym[JOB_TRACE], &metadata, sizeof metadata));
    assert(metadata.sequence == previous_trace+2 && metadata.pa_lo == pa && metadata.pa_hi == in.pa_hi);
    assert(metadata.pitch == pitch && metadata.width_bytes == pitch && metadata.height == height);
    put(SP-80+24, 0x1234);
    run(COMPRESS, 0x2306f80);
    assert(reg(UC_ARM_REG_SP) == SP && reg(UC_ARM_REG_R5) == CTX);
    assert(get(INPUT+8) == out.pa_lo && get(INPUT+24) == 0x1234);
    snapshot();
    assert(scratch[words] == 0xabcdef12 && raw[n] == 0xcafe);
}

static void failures(void) {
    const uint32_t pa = 0x30000000;
    assert(!call(WORDS, 23616, 8753, 2) && !call(WORDS, 24576, 8754, 2));
    begin(3, 0, 1, 1);
    for (unsigned fault = 0; fault < 5; ++fault) {
        begin(1, 0, 1, 0);
        unsigned before = released;
        memset(raw, 0x55, 2*n);
        offer(0, pa, 9);
        capture(pa);
        assert(held && trace.accepted == 1 && counters.last_samples == n);
        memset(raw, 0x88, 2*n);
        if (fault != 0) offer(1, pa, fault == 2 ? 10 : 9);
        if (fault == 3) call(DISARM, 0, 0, 0);
        if (fault == 4) assert(!call(PUBLISH, TICKET, 0, 0));
        capture(fault == 1 ? pa+2 : pa);
        assert(result == (fault == 3 ? PRO_ND_CANCELLED :
                          fault == 2 ? PRO_ND_BAD_FRAME : PRO_ND_BAD_TICKET));
        assert(!held && !cleaned && !counters.armed && released == before+1);
        if (fault < 3) assert(!counters.last_samples);
        for (unsigned j = 0; j < n; ++j) assert(raw[j] == 0x8888);
    }
    puts("Short lease, absent ticket, wrong PA, changed exposure, DRIVE exit and duplicate ticket passed");
}

static void stack(unsigned shift, unsigned layout, int compact) {
    if (layout == HALFWORD) {
        ++raw;
        input_va += 2;
    }
    begin(shift, layout, compact, 0);
    const unsigned before = released, resolved = counters.last_resolve_cnt;
    uint32_t sums[256] = {0};
    uint16_t tile[256];
    for (unsigned frame = 0; frame < count; ++frame) {
        for (unsigned j = 0; j < 256; ++j) {
            tile[j] = j == 0 ? 65535 : j == 1 ? 0 : j == 2 ? frame & 1 :
                (uint16_t)(j*40503u + frame*17863u + (frame+3)*j*j);
            sums[j] += tile[j];
        }
        for (unsigned j = 0; j < n; ++j) raw[j] = tile[j&255];
        uint32_t pa = 0x30000000 + (frame&1)*0x10000000;
        if (stock_path) {
            pa = stock_path == 1 ? input_va : 0x30000000;
            stock_rows(frame, pa);
            assert(call(STOCK_PUBLISH, TICKET, PROOF, 0));
        } else offer(frame, pa, 9);
        capture(pa);
        assert(trace.accepted == frame+1 && trace.pa_lo == pa && trace.pa_hi == (stock_path != 1));
        assert(counters.last_samples == n);
        if (frame+1 < count) {
            assert(trace.result == PRO_ND_ACCUMULATING && held && !cleaned && released == before);
        } else {
            assert(trace.result == PRO_ND_COMPLETE && !held && cleaned == 1 && released == before+1);
            assert(counters.last_resolve_cnt == resolved+1 && !get(sym[STATE]+4));
            for (unsigned j = 0; j < 256; ++j) tile[j] = (sums[j] + count/2)/count;
        }
        for (unsigned j = 0; j < n; ++j) assert(raw[j] == tile[j&255]);
        if (layout == FULL && (frame+1)%8 == 0)
            printf("ND%u verified %u/%u frames\n", count, frame+1, count);
    }
    if (layout == HALFWORD) {
        --raw;
        input_va -= 2;
    }
    printf("ND%u x %u samples, %u scratch bytes, all intermediate and final samples verified\n",
           count, n, words*4);
}

static void *plane(uint32_t va, size_t bytes) {
    void *ptr;
    size_t size = (bytes + 16383u) & ~(size_t)16383u;
    assert(!posix_memalign(&ptr, 16384, size));
    check(uc_mem_map_ptr(cpu, va, size, UC_PROT_READ | UC_PROT_WRITE, ptr));
    return ptr;
}

/* Execute the stock repeated-allocation record writer. The handle is
 * synthetic. This never calls an allocator or changes any physical device. */
static void allocation(uint32_t va, uint32_t lo, uint32_t hi, uint32_t blocks, uint32_t handle) {
    uint32_t record[] = {0, handle, va, 0, lo, hi, blocks, blocks << 24};
    check(uc_mem_write(cpu, CTX+0x400, record, sizeof record));
    set(UC_ARM_REG_SP, SP);
    set(UC_ARM_REG_LR, END);
    set(UC_ARM_REG_R0, CTX+0x400);
    set(UC_ARM_REG_R1, blocks);
    set(UC_ARM_REG_R2, (va >> 24)-0x86);
    run(0x2310e08, END);
}

enum { MAP_IMAGE_SIZE = 2728+5440+224 };
static uint8_t fixed[MAP_IMAGE_SIZE], dynamic[MAP_IMAGE_SIZE];
static unsigned fixed_count, dynamic_count;

static void restore_image(const uint8_t *image) {
    check(uc_mem_write(cpu, MAPS, image, 2728));
    check(uc_mem_write(cpu, SECTIONS, image+2728, 5440));
    check(uc_mem_write(cpu, POOL, image+2728+5440, 224));
    stock_path = image[0] == 2 ? 2 : 1;
}

static void stock_maps(const char *stock, const char *captures) {
    load(stock, 0x2310e08, 104);
    load(stock, 0x2312c9c, 36);
    load(stock, 0x2313798, 232);
    load(stock, 0x27433e0, 48+340);
    put(L1_PTR, L1);
    put(MAPS, 0);
    put(POOL_MODE, 0);
    put(POOL_STATE, 9);
    set(UC_ARM_REG_R4, MAPS);
    run(0x2312c9c, 0x2312cc0);
    check(uc_mem_read(cpu, MAPS, dynamic, 2728));
    dynamic[0] = 2;
    for (unsigned i = 0; i < 2; ++i) {
        unsigned record = 0x27433e0 + 24*i;
        allocation(get(record), get(record+8), get(record+12), get(record+16)>>24, 0);
    }
    /* Synthetic homogeneous fallback for runs without local camera receipts. */
    for (unsigned i = 0; i < 85; ++i)
        for (unsigned j = 0; j < 16; ++j)
            put(SECTIONS+64*i+4*j, ((0x86+i)<<24) | 0x56c12);
    FILE *f = fopen(captures, "rb");
    assert(f);
    uint8_t image[MAP_IMAGE_SIZE];
    check(uc_mem_read(cpu, MAPS, fixed, 2728));
    check(uc_mem_read(cpu, SECTIONS, fixed+2728, 5440));
    size_t len;
    while ((len = fread(image, 1, sizeof image, f))) {
        assert(len == sizeof image);
        if (image[0] == 2) {
            assert(!memcmp(dynamic, image, sizeof dynamic));
            memcpy(dynamic, image, sizeof dynamic);
            ++dynamic_count;
        } else {
            assert(!memcmp(fixed, image, fixed_count ? sizeof fixed : 2728));
            memcpy(fixed, image, sizeof fixed);
            ++fixed_count;
        }
        restore_image(image);
        assert(!get(POOL));
        begin(1, ODD, 1, 0);
        stock_ticket(0, stock_path == 1 ? STOCK_RAW : 0x30000000);
        assert(!call(STOCK_PUBLISH, TICKET, PROOF, 0) && result == PRO_ND_BAD_RAW_MAP);
    }
    assert(feof(f) && !ferror(f));
    fclose(f);
    restore_image(fixed);
    printf("Stock table matches %u fixed and %u dynamic idle snapshots. Empty pools refused.\n",
           fixed_count, dynamic_count);
}

static void stock_failure(uint32_t address, uint32_t bad, uint32_t expected) {
    begin(1, TAIL, 1, 0);
    unsigned before = released, pa = stock_path == 1 ? STOCK_RAW : 0x30000000;
    memset(raw, 0x44, n*2);
    stock_rows(0, pa);
    assert(call(STOCK_PUBLISH, TICKET, PROOF, 0));
    capture(pa);
    assert(trace.accepted == 1 && held);
    memset(raw, 0x88, n*2);
    stock_rows(1, pa);
    assert(call(STOCK_PUBLISH, TICKET, PROOF, 0));
    inject_address = address;
    inject_word = bad;
    capture(pa);
    assert(!held && !cleaned && released == before+1 && result == expected);
    assert(trace.result == expected && !counters.last_samples);
    for (unsigned j = 0; j < n; ++j) assert(raw[j] == 0x8888);
}

/* The stock range check alone accepts a VA skew and a split L1 block.
 * Feed exactly those claims to the adapter and require rejection. */
static void coarse_check(uint32_t va, uint32_t pa) {
    begin(1, TAIL, 1, 0);
    stock_rows(0, pa);
    put(TICKET+4, va);
    set(UC_ARM_REG_SP, SP);
    set(UC_ARM_REG_LR, END);
    set(UC_ARM_REG_R0, va);
    set(UC_ARM_REG_R2, pa);
    set(UC_ARM_REG_R3, 0);
    put(SP, pa+n*2-1);
    put(SP+4, 0);
    run(0x2313798, END);
    assert(reg(UC_ARM_REG_R0) == 1);
    assert(!call(STOCK_PUBLISH, TICKET, PROOF, 0));
    assert(result == PRO_ND_BAD_RAW_MAP && !held && !cleaned);
}

/* No pixel access required. Exercise the last section of a full-size
 * frame even in the small, fast test suite. */
static void check_complete_span(unsigned shift, uint32_t address, uint32_t bad, unsigned error) {
    pitch = 23616;
    height = 8754;
    count = 1u << shift;
    n = pitch/2 * height;
    words = call(WORDS, pitch, height, count);
    unsigned before = released;
    call(ARM, 1u << shift, 0, 0);
    assert(held);
    stock_rows(0, 0x30000000);
    uint32_t old = get(address);
    put(address, bad);
    assert(!call(STOCK_PUBLISH, TICKET, PROOF, 0));
    put(address, old);
    assert(!held && !cleaned && released == before+1 && result == error);
}

/* Shape of all measured jobs: CPU address 0 in the descriptor, input 70 rows
 * into an allocation of 8,921 rows. The CPU view itself is still simulated. */
static void measured_shape(void) {
    static const struct { uint32_t off, value, ok; } edge[] = {
        {0, 0, 1}, {POOL+16, 2, 0}, {POOL+36, 40, 0}, {POOL+44, 70+9-1, 0}, {POOL, 0xffff, 0}, {POOL+8, 16, 0}};
    pool_lead = 70;
    pool_tail = 97;
    descriptor_va = 0;
    input_va = STOCK_RAW+pool_lead*36;
    raw += pool_lead*18;
    for (unsigned i = 0; i < sizeof edge/sizeof *edge; ++i) {
        begin(1, TAIL, 1, 0);
        stock_rows(0, input_va);
        if (edge[i].off == POOL+16) put(POOL+16, get(POOL+16)+edge[i].value); /* part of a row */
        else if (edge[i].off) put(edge[i].off, edge[i].value);
        assert(call(STOCK_PUBLISH, TICKET, PROOF, 0) == edge[i].ok);
        if (edge[i].ok) call(DISARM, 0, 0, 0);
        else assert(result == PRO_ND_BAD_RAW_MAP && !cleaned);
        assert(!held);
    }
    begin(1, TAIL, 1, 0); /* scratch keeps the exact-base rule */
    stock_rows(0, input_va);
    put(POOL+56+16, get(POOL+56+16)-pitch);
    put(POOL+56+36, pitch);
    put(POOL+56+44, 1000);
    assert(!call(STOCK_PUBLISH, TICKET, PROOF, 0) && result == PRO_ND_BAD_SCRATCH_MAP);
    for (unsigned s = 1; s <= 6; ++s) stack(s, TAIL, 1);
    raw -= pool_lead*18;
    input_va = STOCK_RAW;
    pool_lead = pool_tail = 0;
    descriptor_va = 1;
    puts("Measured job shape merged at 70 rows with CPU address 0. Partial rows, pitch, capacity, tag and class refused.");
}

static void stock_cases(const char *stock, const char *captures) {
    stock_path = 1;
    input_va = STOCK_RAW;
    scratch_va = STOCK_SCRATCH;
    stock_maps(stock, captures);
    const unsigned raw_l1 = L1 + (STOCK_RAW>>18), scratch_l1 = L1 + (STOCK_SCRATCH>>18);
    const unsigned raw_map = MAPS+8+(0xa0-0x86)*32, scratch_map = MAPS+8+(0xc0-0x86)*32;
    coarse_check(STOCK_RAW+64, STOCK_RAW);
    if (fixed_count) {
        coarse_check(0x9f000000, 0x9f000000);
        puts("Stock accepted a 64-byte VA skew and the recorded split block. ND declined both.");
    }
    begin(1, TAIL, 1, 0);
    stock_rows(0, STOCK_RAW);
    assert(!call(PUBLISH, TICKET, 0, 0) && result == PRO_ND_BAD_TICKET);
    stock_failure(POOL_MODE, 1, PRO_ND_BAD_RAW_MAP);
    stock_failure(POOL_STATE, 8, PRO_ND_BAD_RAW_MAP);
    stock_failure(POOL, 0xffff, PRO_ND_BAD_RAW_MAP);
    stock_failure(POOL+56, 0, PRO_ND_BAD_SCRATCH_MAP);
    stock_failure(POOL+56+32, 1, PRO_ND_BAD_SCRATCH_MAP);
    stock_failure(JOB+0x2c, 39, PRO_ND_BAD_STOCK_JOB);
    stock_failure(INPUT, 18, PRO_ND_BAD_STOCK_JOB);
    stock_failure(INPUT+4, STOCK_RAW+64, PRO_ND_BAD_STOCK_JOB);
    stock_failure(MAPS, 3, PRO_ND_BAD_RAW_MAP);
    stock_failure(raw_map+16, 0x87000000, PRO_ND_BAD_RAW_MAP);
    stock_failure(scratch_map+28, 16, PRO_ND_BAD_SCRATCH_MAP);
    stock_failure(L1_PTR, 0, PRO_ND_BAD_RAW_MAP);
    stock_failure(raw_l1+60, get(raw_l1+60)^4, PRO_ND_BAD_RAW_MAP);
    stock_failure(scratch_l1+60, 0, PRO_ND_BAD_SCRATCH_MAP);
    begin(1, TAIL, 1, 0);
    stock_rows(0, STOCK_RAW);
    put(PROOF+24, STOCK_RAW+4);
    assert(!call(STOCK_PUBLISH, TICKET, PROOF, 0) && result == PRO_ND_ALIASED_MAPS);
    begin(1, TAIL, 1, 0);
    stock_rows(0, STOCK_RAW);
    assert(call(STOCK_PUBLISH, TICKET, PROOF, 0));
    capture(STOCK_RAW);
    stock_rows(1, STOCK_RAW);
    assert(!call(PUBLISH, TICKET, 0, 0) && result == PRO_ND_BAD_TICKET);
    puts("Fixed maps passed tag, class, capacity, alias, lost slot, L1 and downgrade checks");
    measured_shape();
    stack(3, TAIL, 1);

    /* Dynamic mappings use the actual 2.13 slot writer and high-PA L1
     * constructor. Stub lock/cache services only in the emulator. */
    load(stock, 0x57000, 0x4000);
    load(stock, 0x12b9000, 0x500);
    put(L1_PTR, L1);
    const uint32_t services[] = {0x12b6834, 0x12b6884, 0x12b92f0, 0x12b9054,
                                 0x12b90d4, 0x5921c, 0x49220, 0x59234};
    for (unsigned i = 0; i < sizeof services / sizeof *services; ++i) {
        put(services[i], 0xe3a00000);
        put(services[i]+4, BX_LR);
    }
    restore_image(dynamic);
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t va = i ? STOCK_SCRATCH : STOCK_RAW, lo = i ? 0x70000000 : 0x30000000;
        uint32_t blocks = i ? 19 : 13;
        allocation(va, lo, 1, blocks, 42+i);
        set(UC_ARM_REG_SP, SP);
        set(UC_ARM_REG_LR, END);
        set(UC_ARM_REG_R0, va);
        set(UC_ARM_REG_R2, lo);
        set(UC_ARM_REG_R3, 1);
        put(SP, blocks << 24);
        put(SP+4, 3);
        put(SP+8, 1);
        run(0x12b931c, END);
        assert(!reg(UC_ARM_REG_R0));
    }
    stock_failure(raw_map+4, 0, PRO_ND_BAD_RAW_MAP);
    stock_failure(scratch_map+4, 44, PRO_ND_BAD_SCRATCH_MAP);
    stock_failure(scratch_l1+4, get(scratch_l1+4)^(1u<<20), PRO_ND_BAD_SCRATCH_MAP);
    check_complete_span(1, raw_l1+13*64-4, 0, PRO_ND_BAD_RAW_MAP);
    check_complete_span(3, scratch_l1+19*64-4, 0, PRO_ND_BAD_SCRATCH_MAP);
    check_complete_span(6, scratch_map+18*32+4, 44, PRO_ND_BAD_SCRATCH_MAP);
    stack(3, TAIL, 1);
    puts("Dynamic maps passed handle loss, PA high-bit and final 13th/19th slot checks");
    if (!dynamic_count && fixed_count) restore_image(fixed);
    printf("Stock full-frame fixture selects mode %u with simulated RAW and scratch leases\n", get(MAPS));
}

static unsigned check_descriptor(uint32_t va, uint32_t rows) {
    put(INPUT+4, va);
    put(INPUT+36, rows);
    put(CTX+0x504, 0);
    set(UC_ARM_REG_SP, SP);
    set(UC_ARM_REG_LR, END);
    set(UC_ARM_REG_R0, 0);
    set(UC_ARM_REG_R1, JOB+0x2c);
    set(UC_ARM_REG_R2, INPUT);
    set(UC_ARM_REG_R3, CTX+0x504);
    run(0x2291610, END);
    return reg(UC_ARM_REG_R0);
}

/* Compare the stock bulk identity map with the control exposure, then
 * test the original allocation row and deliberately constructed variants.
 * These idle/active snapshots contain no independent exposure sequence. */
static void control_exposure(const char *stock, const char *capture) {
    FILE *f = fopen(capture, "rb");
    assert(f);
    uint8_t image[MAP_IMAGE_SIZE+40], saved[MAP_IMAGE_SIZE], generated[5440];
    check(uc_mem_read(cpu, MAPS, saved, 2728));
    check(uc_mem_read(cpu, SECTIONS, saved+2728, 5440));
    check(uc_mem_read(cpu, POOL, saved+2728+5440, 224));
    unsigned total = 0;
    size_t len;
    while ((len = fread(image, 1, sizeof image, f))) {
        assert(len == sizeof image && !memcmp(dynamic, image, 2728));
        if (!total) {
            restore_image(dynamic);
            load(stock, 0x2313af8, 40);
            set(UC_ARM_REG_SP, SP);
            run(0x2313af8, 0x2313b20);
            assert(!reg(UC_ARM_REG_R0));
            check(uc_mem_read(cpu, SECTIONS, generated, sizeof generated));
        }
        assert(!memcmp(generated, image+2728, sizeof generated));
        for (unsigned i = MAP_IMAGE_SIZE; i < sizeof image; ++i) assert(!image[i]);
        restore_image(image);
        assert((get(POOL)&65535) == 65535);
        const uint32_t row = POOL+56;
        assert((get(row)&65535) == 1 && (get(row+8)&255) == 1 && !get(row+12));
        assert(get(row+16) == 0x89000000 && !get(row+20) && get(row+32) == 210678336);
        assert(get(row+36) == 23616 && get(row+40) == 23616 && get(row+44) == 8921);
        check(uc_mem_write(cpu, INPUT, image+2728+5440+56+8, sizeof(ProRawBufDesc)));
        put(JOB+0x2c, 1);
        assert(check_descriptor(0, 8921) == 1);
        assert(check_descriptor(0, 8754) == 1);
        assert(!check_descriptor(0, 8922));
        assert(!check_descriptor(0x89000000, 8754));

        /* Synthetic proposal only. Even an exact identity L1 translation
         * does not permit using the PA as a CPU view without an owner. */
        pitch = 23616;
        height = 8754;
        count = 2;
        n = pitch/2 * height;
        words = call(WORDS, pitch, height, count);
        call(ARM, 2, 0, 0);
        assert(held);
        stock_ticket(0, 0x89000000);
        put(TICKET+4, 0x89000000);
        put(TICKET+16, 0);
        put(PROOF, 1);
        put(PROOF+4, 1);
        put(PROOF+16, 0);
        put(PROOF+20, 0);
        put(PROOF+24, STOCK_SCRATCH);
        put(PROOF+28, 0);
        assert(!call(STOCK_PUBLISH, TICKET, PROOF, 0));
        assert(result == PRO_ND_BAD_RAW_MAP && !cleaned && !held);
        ++total;
    }
    assert(feof(f) && !ferror(f));
    fclose(f);
    restore_image(saved);
    if (total) {
        printf("Stock bulk map matched 1360/1360 L1 words across %u control snapshots.\n", total);
        puts("Stock pool accepted VA 0 at 8921 and 8754 rows, rejected 8922 rows and inferred VA.");
        printf("Live ND rejected all %u inferred mappings before touching RAW.\n", total);
    }
}

#include "arm_live_nd_trace.h"

int main(int argc, char **argv) {
    assert(argc == NSYMS+8);
    setbuf(stdout, NULL);
    int b = argv[2][0] == 'b', full = atoi(argv[3]);
    uint32_t target = strtoul(argv[4], NULL, 0);
    for (unsigned i = 0; i < NSYMS; ++i) sym[i] = strtoul(argv[5+i], NULL, 0);
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu, 0, 0x5000000, UC_PROT_ALL));
    burst_boundaries(argv[1]);
    load(argv[1], 0x2306f78, 12);
    load(argv[1], 0x22f7a10, 0x1a0);
    load(argv[1], 0x2291610, 0x360);
    load(b ? "gfx100s_pro_slot_b.bin" : "gfx100s_pro_slot_a.bin", b ? 0xf80000 : 0xe80000, 0);
    load("gfx100s_pro_trampolines.bin", 0x898000, 0);
    load("gfx100s_pro_dispatch_ab.bin", 0x899000, 0);
    put(0x898ff8, b ? 0x899400 : 0x899000);
    assert(get(SITE) == PRO_ORIG_RECBF_COMPRESS_RAW && target >= 0x898000 && target < 0x898800);
    put(SITE, 0xeb000000 | (((target-SITE-8)>>2) & 0xffffff));
    /* External task bookkeeping returns success. The first fixture has an
     * inactive pool monitor. The stock fixtures below enable its full path. */
    const uint32_t services[] = {0x22f2750, 0x22f4a5c, 0x2307e50, 0x22f4b94};
    for (unsigned i = 0; i < 4; ++i) {
        put(services[i], 0xe3a00000);
        put(services[i]+4, BX_LR);
    }
    put(COMPRESS, BX_LR);
    put(CTX, JOB);
    put(JOB+PRO_JOB_COMPRESSION_OFF, 2);
    uint32_t ops[] = {RESERVE, RELEASE, CLEAN, CTX};
    check(uc_mem_write(cpu, PRODUCER, ops, sizeof ops));
    put(RESERVE, BX_LR);
    put(RELEASE, BX_LR);
    put(CLEAN, BX_LR);
    uc_hook hook;
    check(uc_hook_add(cpu, &hook, UC_HOOK_CODE, provider, NULL, RESERVE, CLEAN));
    unsigned max_n = full ? 11808*8754 : 256;
    raw = plane(RAW, max_n*2+4);
    scratch = plane(SCRATCH, max_n*3+8);
    call(INIT, 0, 0, 0);
    check_disarmed_trace(argv[NSYMS+7], argv[2]);
    call(ARM, 2, 0, 0);
    assert(!get(sym[STATE]+4) && !held);
    assert(call(BIND, PRODUCER, 0, 0));
    failures();
    for (unsigned s = 1; s <= 6; ++s) {
        stack(s, ODD, 1);
        stack(s, TAIL, 1);
    }
    stack(3, HALFWORD, 1);
    stack(3, ODD, 0);
    check(uc_mem_map_ptr(cpu, STOCK_RAW, (max_n*2+4+16383u) & ~16383u,
                         UC_PROT_READ|UC_PROT_WRITE, raw));
    check(uc_mem_map_ptr(cpu, STOCK_SCRATCH, (max_n*3+8+16383u) & ~16383u,
                         UC_PROT_READ|UC_PROT_WRITE, scratch));
    stock_cases(argv[1], argv[NSYMS+5]);
    control_exposure(argv[1], argv[NSYMS+6]);
    if (full) {
        stack(1, FULL, 1);
        stack(3, FULL, 1);
        stack(6, FULL, 1);
    }
    check(uc_close(cpu));
    free(raw);
    free(scratch);
    return 0;
}
