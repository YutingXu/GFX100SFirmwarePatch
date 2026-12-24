/* SPDX-License-Identifier: GPL-2.0-only
 * Disarmed stock-path observations, included from arm_live_nd.c only. */
_Static_assert(sizeof(ProRawJobTrace) == 52, "pre-compression telemetry v2 ABI");
static unsigned watching, watch_steps, watch_writes, max_steps, max_stack;
static uint32_t trace_stack, entry_ip, processor_depth;
static ProRawJobTrace observed;

static void count_trace(uc_engine *uc, uint64_t pc, uint32_t size, void *ctx) {
    (void)uc; (void)size; (void)ctx;
    if (watching) ++watch_steps;
    if (watching && pc == sym[PROCESSOR]) processor_depth = reg(UC_ARM_REG_R1);
    if (watching && pc == sym[RAW_TRAMPOLINE]) entry_ip = reg(UC_ARM_REG_R12);
}

static void watch_trace(uc_engine *uc, uc_mem_type op, uint64_t addr, int size,
                        int64_t value, void *ctx) {
    (void)uc; (void)value; (void)ctx;
    if (!watching) return;
    uint64_t end = addr + size;
    if (op == UC_MEM_WRITE) {
        if (addr >= trace_stack-128 && end <= trace_stack) {
            if (trace_stack-addr > max_stack) max_stack = trace_stack-addr;
            return;
        }
        assert(addr >= sym[JOB_TRACE] && end <= sym[JOB_TRACE]+sizeof observed);
        ++watch_writes;
        return;
    }
    /* Never access a plane, dereference opaque VA metadata, or walk job
     * fields outside the tag, class, address, dimensions and selectors. */
    assert(addr < 0x5000000);
    if (addr >= JOB && addr < JOB+0x10000)
        assert((addr >= JOB+0x2c && end <= JOB+0x2e) ||
               (addr >= INPUT && end <= INPUT+16) ||
               (addr >= INPUT+28 && end <= INPUT+40) ||
               (addr == JOB+PRO_JOB_GEOMETRY_OFF && size == 1) ||
               (addr == JOB+PRO_JOB_COMPRESSION_OFF && size == 1) ||
               (addr == JOB+PRO_JOB_DEPTH_OFF && size == 1));
}

static void emit_trace(const char *dir, const char *slot, const char *suffix) {
    if (!*dir) return;
    char name[4096];
    int n = snprintf(name, sizeof name, "%s/raw-job-%s%s.bin", dir, slot, suffix);
    assert(n > 0 && n < (int)sizeof name);
    FILE *f = fopen(name, "wb");
    assert(f && fwrite(&observed, sizeof observed, 1, f) == 1 && !fclose(f));
}

enum TraceChange { TRACE_OK, TRACE_SKIP, TRACE_WRONG_POINTER, TRACE_WRONG_COMPRESSION };

static void trace_call(const ProRawBufDesc *in, enum TraceChange change) {
    ProLiveNdDgoState before, after;
    const ProRawBufDesc out = {.meta0=0xd4, .meta1=0x5a, .pa_lo=0x45000000, .pa_hi=1};
    check(uc_mem_read(cpu, sym[STATE], &before, sizeof before));
    assert(!before.armed && !before.busy && !before.mode);
    check(uc_mem_read(cpu, sym[JOB_TRACE], &observed, sizeof observed));
    ProRawJobTrace expected = observed;
    check(uc_mem_write(cpu, INPUT, in, sizeof *in));
    check(uc_mem_write(cpu, OUTPUT, &out, sizeof out));
    set(UC_ARM_REG_R5, CTX);
    set(UC_ARM_REG_SP, SP);
    run(0x2306f78, SITE);
    if (change == TRACE_WRONG_POINTER) set(UC_ARM_REG_R2, 0x60000000);
    if (change == TRACE_WRONG_COMPRESSION) set(UC_ARM_REG_R1, !reg(UC_ARM_REG_R1));
    uint32_t original[13];
    for (int i = 0; i < 13; ++i) original[i] = reg(UC_ARM_REG_R0+i);
    trace_stack = reg(UC_ARM_REG_SP);
    watch_writes = watch_steps = 0;
    processor_depth = UINT32_MAX;
    watching = 1;
    run(SITE, COMPRESS);
    watching = 0;
    assert(watch_steps && watch_steps <= 192);
    if (watch_steps > max_steps) max_steps = watch_steps;
    for (int i = 0; i < 13; ++i) {
        /* The AAPCS dispatch table uses ip before entering the hook. */
        assert(reg(UC_ARM_REG_R0+i) == (i == 12 ? entry_ip : original[i]));
    }
    assert(reg(UC_ARM_REG_LR) == SITE+4 && reg(UC_ARM_REG_SP) == trace_stack);
    assert(trace_stack == SP-88 && get(trace_stack) == SP-25);
    assert(get(INPUT+8) == in->pa_lo && get(SP-80+8) == out.pa_lo);
    uint32_t depth = get(JOB+PRO_JOB_DEPTH_OFF)&255u;
    if (change == TRACE_OK || (expected.sequence & 1u))
        assert(processor_depth == (depth != 0x15 && depth != 0x29));
    else assert(processor_depth == 2);
    if (change == TRACE_OK) {
        uint32_t next = expected.sequence+2;
        expected = (ProRawJobTrace){next ? next : 2, (int16_t)get(JOB+0x2c), in->meta0 & 255u,
            in->meta1, in->pa_lo, in->pa_hi, in->pitch, in->width_bytes, in->height, original[1],
            get(JOB+PRO_JOB_GEOMETRY_OFF)&255u, get(JOB+PRO_JOB_COMPRESSION_OFF)&255u, depth};
        assert(watch_writes);
    } else assert(!watch_writes);
    check(uc_mem_read(cpu, sym[JOB_TRACE], &observed, sizeof observed));
    assert(!memcmp(&observed, &expected, sizeof expected));
    check(uc_mem_read(cpu, sym[STATE], &after, sizeof after));
    assert(!memcmp(&before, &after, sizeof before));
    run(COMPRESS, 0x2306f80);
    assert(reg(UC_ARM_REG_SP) == SP && get(INPUT+8) == out.pa_lo);
    ProRawJobTrace after_copy;
    check(uc_mem_read(cpu, sym[JOB_TRACE], &after_copy, sizeof after_copy));
    assert(!memcmp(&after_copy, &observed, sizeof observed));
}

static void check_disarmed_trace(const char *dir, const char *slot) {
    uc_hook memory, code;
    check(uc_hook_add(cpu, &memory, UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                      watch_trace, NULL, 1, 0));
    check(uc_hook_add(cpu, &code, UC_HOOK_CODE, count_trace, NULL, 1, 0));
    check(uc_ctl_flush_tb(cpu));
    check(uc_mem_read(cpu, sym[JOB_TRACE], &observed, sizeof observed));
    assert(!observed.sequence);
    emit_trace(dir, slot, "-empty");
    ProRawBufDesc in = {.meta0=0x98765401, .pa_lo=0x89000000, .pitch=23616,
                        .width_bytes=23616, .height=8754};
    put(JOB+0x2c, 0x11b0001);
    put(JOB+PRO_JOB_GEOMETRY_OFF, 0);
    put(JOB+PRO_JOB_COMPRESSION_OFF, 2);
    trace_call(&in, TRACE_OK);
    emit_trace(dir, slot, "");
    /* Cross every depth selector with both stock compression paths.
     * Observe the normalized argument at the processor and verify the
     * original argument at the stock compressor on each iteration. */
    for (unsigned compression = 1; compression <= 2; ++compression) {
        put(JOB+PRO_JOB_COMPRESSION_OFF, compression);
        for (unsigned depth = 0; depth <= 255; ++depth) {
            put(JOB+PRO_JOB_DEPTH_OFF, depth);
            trace_call(&in, TRACE_OK);
            assert(observed.lossy_selected == (compression == 2));
            assert(observed.depth_selector == depth);
        }
    }
    puts("Verified processor depth and restored stock arguments in all 512 combinations");
    put(JOB+PRO_JOB_DEPTH_OFF, 91);
    trace_call(&in, TRACE_WRONG_POINTER);
    trace_call(&in, TRACE_WRONG_COMPRESSION);
    /* Direct invocation with an unrelated caller must not read even a
     * correctly offset descriptor. These job addresses are unmapped. */
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t address = i == 0 ? 0x60000000 : i == 1 ? 0x60000002 : 0xfffa9000;
        set(UC_ARM_REG_SP, trace_stack);
        set(UC_ARM_REG_LR, i == 0 ? END : SITE+4);
        set(UC_ARM_REG_R0, address);
        set(UC_ARM_REG_R1, 1);
        set(UC_ARM_REG_R2, address+0x38);
        watch_writes = 0;
        watching = 1;
        run(sym[RAW_TRAMPOLINE], COMPRESS);
        watching = 0;
        assert(!watch_writes && reg(UC_ARM_REG_SP) == trace_stack);
    }
    for (unsigned i = 0; i < 10; ++i) {
        ProRawBufDesc bad = in;
        switch (i) {
        case 0: bad.pitch = 0; break;
        case 1: bad.pitch = 24578; break;
        case 2: bad.width_bytes = 23551; break;
        case 3: bad.width_bytes = 23618; break;
        case 4: bad.height = 3; break;
        case 5: bad.height = 8922; break;
        case 6: bad.pa_lo = 0x0ffffffe; break;
        case 7: bad.pa_lo++; break;
        case 8: bad.pa_hi = 16; break;
        case 9: bad.pa_hi = 15; bad.pa_lo = 0xfffffff0; break;
        }
        trace_call(&bad, TRACE_SKIP);
    }
    put(sym[JOB_TRACE], 3); /* Concurrent writer owns the record. */
    trace_call(&in, TRACE_SKIP);
    emit_trace(dir, slot, "-busy");
    put(sym[JOB_TRACE], 0xfffffffe);
    put(JOB+0x2c, 0x54ffff);
    put(JOB+PRO_JOB_COMPRESSION_OFF, 7);
    put(JOB+PRO_JOB_GEOMETRY_OFF, 4);
    in.meta0 = 0x1234ffff;
    in.meta1 = 0xa0000040;
    in.pa_lo = 0xfff00040;
    in.pa_hi = 1;
    in.width_bytes = 23552;
    in.height = 8921;
    trace_call(&in, TRACE_OK);
    assert(observed.sequence == 2 && observed.job_tag == -1 && !observed.lossy_selected);
    emit_trace(dir, slot, "-high");
    put(JOB+0x2c, 0);
    put(JOB+PRO_JOB_COMPRESSION_OFF, 2);
    put(JOB+PRO_JOB_GEOMETRY_OFF, 0);
    check(uc_hook_del(cpu, memory));
    check(uc_hook_del(cpu, code));
    check(uc_ctl_flush_tb(cpu));
    printf("Disarmed pre-compression trace passed. Max %u guest instructions from BL to stock, "
           "%u stack bytes. Only stack and trace writes, no pixel reads or shared-state changes.\n",
           max_steps, max_stack);
}
