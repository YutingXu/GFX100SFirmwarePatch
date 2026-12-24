/* SPDX-License-Identifier: GPL-2.0-only */
/* Run via emulate_live_gnd.py. Real stock wrapper and table constructor,
 * simulated OS/cache services and synthetic VA backing. No device access. */
#define _POSIX_C_SOURCE 200112L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "../payload/src/pro_live_nd_dgo_hook.h"

static uc_engine *cpu;
static uint32_t arm, hook, state, owners, trace, calls;
static ProGndMapTrace log_data;
static FILE *trace_stream;
_Static_assert(sizeof(ProGndMapTrace) == 172, "GND trace decoder ABI");
static ProLiveNdDgoState counters;
enum { JOB = 0x2600000, DESC = JOB + 0x38, L1 = 0x120000, TABLE_PTR = 0x5b624,
       LOCK = 0x12b6834, UNLOCK = 0x12b6884, SUPER = PRO_LND_SUPERSEC_BYTES,
       WIDTH = 11808, PITCH = WIDTH * 2, HEIGHT = 8754 };
static const uint32_t window[] = {PRO_LND_VA_SRC_WIN, PRO_LND_VA_BUF0_WIN, PRO_LND_VA_BUF1_WIN};
static const uint32_t blocks[] = {2, 4, 5};
static const uint32_t rows[] = {0, 6983, 6992, 6992, 4813, 4813};
static const ProRawBufDesc full = {.pa_lo=0x20000000, .pa_hi=1, .pitch=PITCH,
                                   .width_bytes=PITCH, .height=HEIGHT};
static enum { NORMAL, BEFORE_MAP, MAP_ERROR, AFTER_MAP, LOST_FIRST, RELEASE_ERROR, NOT_CLEAR } fault;

static void check(uc_err err) {
    if (err) {
        fprintf(stderr, "Unicorn error %s\n", uc_strerror(err));
        exit(1);
    }
}

static uint32_t entry(unsigned i, unsigned index) {
    assert(i < 3 && index < blocks[i]*16);
    return L1 + (window[i] >> 18) + 4*index;
}

static void put(uint32_t addr, uint32_t word) {
    check(uc_mem_write(cpu, addr, &word, 4));
}

static uint32_t get(uint32_t addr) {
    uint32_t word;
    check(uc_mem_read(cpu, addr, &word, 4));
    return word;
}

static void check_clear(void) {
    for (unsigned i = 0; i < 3; ++i) {
        assert(!get(owners + 8*i) && !get(owners + 8*i + 4));
        for (unsigned j = 0; j < 16*blocks[i]; ++j) assert(!get(entry(i, j)));
    }
}

static void load(const char *file, uint32_t offset, uint32_t va, uint32_t len) {
    FILE *f = fopen(file, "rb");
    assert(f && !fseek(f, offset, SEEK_SET));
    void *bytes = malloc(len);
    assert(bytes);
    size_t size = fread(bytes, 1, len, f);
    assert(size && (size == len || (!offset && feof(f))));
    check(uc_mem_write(cpu, va, bytes, size));
    free(bytes);
    fclose(f);
}

static uint32_t call(uint32_t fn, uint32_t a, uint32_t b, uint32_t c) {
    uint32_t sp = 0x3010000, end = 0x3020000, pc;
    check(uc_reg_write(cpu, UC_ARM_REG_LR, &end));
    check(uc_reg_write(cpu, UC_ARM_REG_SP, &sp));
    check(uc_reg_write(cpu, UC_ARM_REG_R0, &a));
    check(uc_reg_write(cpu, UC_ARM_REG_R1, &b));
    check(uc_reg_write(cpu, UC_ARM_REG_R2, &c));
    check(uc_emu_start(cpu, fn, end, 120000000, 0));
    check(uc_reg_read(cpu, UC_ARM_REG_PC, &pc));
    assert(pc == end);
    check(uc_reg_read(cpu, UC_ARM_REG_R0, &a));
    return a;
}

/* Stock 0x12b931c obtains lock 77 and releases it separately per call.
 * Inject contention only in the emulator, at those two service boundaries. */
static void service(uc_engine *uc, uint64_t pc, uint32_t size, void *unused) {
    (void)uc; (void)size; (void)unused;
    if (pc == LOCK) {
        ++calls;
        put(LOCK+8, (calls == 2 && (fault == MAP_ERROR || fault == RELEASE_ERROR)) ? -50 : 0);
    } else if (calls == 1 && fault == BEFORE_MAP) put(entry(1, 17), 2);
    else if (calls == 2 && fault == AFTER_MAP) put(entry(1, 31), 2);
    else if (calls == 2 && fault == LOST_FIRST) put(entry(0, 5), 2);
    else if (calls == 2 && fault == NOT_CLEAR) put(entry(0, 1), 2);
}

static void capture(unsigned mode, const ProRawBufDesc *d) {
    calls = 0;
    check(uc_mem_write(cpu, DESC, d, sizeof(*d)));
    assert(call(arm, mode, 0, 0) == mode);
    assert(call(hook, JOB, 1, DESC) == PRO_RECBF_HOOK_PASSTHROUGH);
    check(uc_mem_read(cpu, state, &counters, sizeof(counters)));
    assert(!counters.busy && !counters.last_swallow_cnt);
    if (trace && mode) {
        check(uc_mem_read(cpu, trace, &log_data, sizeof(log_data)));
        assert(log_data.sequence && !(log_data.sequence & 1) && log_data.option == mode);
        assert(log_data.pa_lo == d->pa_lo && log_data.pa_hi == d->pa_hi);
        assert(log_data.pitch == d->pitch && log_data.width_bytes == d->width_bytes);
        assert(log_data.height == d->height);
        if (trace_stream) assert(fwrite(&log_data, sizeof log_data, 1, trace_stream) == 1);
        if (d->height == HEIGHT)
            assert(log_data.rows == rows[mode] && log_data.required == rows[mode] * PITCH);
    }
}

/* No RAW memory is mapped for failure cases. Any pixel access is an error. */
static void bypass(unsigned mode) {
    uint32_t failures = counters.last_map_fail, skips = counters.last_bypass_cnt;
    uint32_t resolved = counters.last_resolve_cnt;
    capture(mode, &full);
    assert(!counters.last_samples && !counters.last_hl_recov);
    assert(counters.last_map_fail == failures+1 && counters.last_bypass_cnt == skips+1);
    assert(counters.last_resolve_cnt == resolved);
    if (trace) assert(log_data.result == PRO_GND_MAP_BYPASS);
}

static void occupied(void) {
    for (unsigned mode = 1; mode <= 5; ++mode) {
        for (unsigned i = 0; i < 3; ++i) {
            /* Either Hard mode can now tolerate a busy first or second
             * window at this alignment. Verify those below with real pixels. */
            if (trace && mode >= 4 && i < 2) continue;
            put(entry(i, 0), 2);
            bypass(mode);
            if (trace) assert(!calls && log_data.windows[i].blocked == 1);
            assert(get(entry(i, 0)) == 2);
            put(entry(i, 0), 0);
            check_clear();
        }
    }
    printf("%u busy-window bypasses, no RAW access or foreign entry changes\n",
           counters.last_bypass_cnt);
}

/* Uniform synthetic flat field. A signal of 32768 above black makes the
 * expected output exactly black + the Q15 gain. */
static unsigned gain(unsigned y, unsigned mode) {
    const unsigned low[] = {0, 16384, 8192, 4096, 8192, 4096};
    unsigned half = mode < 4 ? HEIGHT*3/10 : HEIGHT/20;
    unsigned start = HEIGHT/2 - half;
    if (y <= start) return low[mode];
    if (y >= start + 2*half) return 32768;
    unsigned t = (y-start)*4096/(2*half);
    unsigned ramp = (unsigned)((((uint64_t)t*t/16*(12288-2*t))/65536+1)/2);
    return low[mode]+((32768-low[mode])*ramp+16384)/32768;
}

static unsigned reference(unsigned value, unsigned k, unsigned black, unsigned ceiling) {
    if (k == 32768 || value <= black) return value;
    unsigned level = black + ((value - black) * k + 16384) / 32768;
    return level > ceiling ? ceiling : level;
}

/* Real decoded samples, simulated exclusive windows. Stop at the stock
 * compressor entry. The actual descriptor and lossless flag must survive. */
static void replay_plane(const char *file, unsigned trampoline, int legacy) {
    const unsigned offset = 70 * PITCH, bytes = HEIGHT * PITCH;
    const unsigned mode = PRO_LIVE_GND_2_SOFT;
    ProRawBufDesc d = full;
    d.meta0 = 1;
    d.pa_lo = 0x89000000 + offset;
    d.pa_hi = 0;
    assert(d.pa_lo == 0x89193980);
    uint16_t *raw;
    assert(!posix_memalign((void **)&raw, 16384, offset+bytes));
    memset(raw, 0x5a, offset);
    uint16_t *pixels = raw + offset/2;
    FILE *f = fopen(file, "rb");
    assert(f && fread(pixels, bytes, 1, f) == 1 && fgetc(f) == EOF);
    rewind(f);
    unsigned start = 0;
    for (unsigned i = 0; i < 3; ++i) {
        assert(start + blocks[i]*SUPER <= offset + bytes);
        check(uc_mem_map_ptr(cpu, window[i], blocks[i]*SUPER, UC_PROT_READ|UC_PROT_WRITE,
                             raw + start/2));
        start += blocks[i]*SUPER;
    }
    put(JOB+PRO_JOB_COMPRESSION_OFF, 1);
    put(JOB+PRO_JOB_DEPTH_OFF, 91); /* Representative stock 16-bit choice. */
    check(uc_mem_write(cpu, DESC, &d, sizeof d));
    assert(call(arm, mode, 0, 0) == mode);
    const int regs[] = {UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
                        UC_ARM_REG_SP, UC_ARM_REG_LR};
    const uint32_t args[] = {JOB, 0, DESC, 0x3000000, 0x3010000, PRO_ADDR_RECBF_COMPRESS_RAW + 4};
    for (unsigned i = 0; i < 6; ++i) check(uc_reg_write(cpu, regs[i], args+i));
    check(uc_emu_start(cpu, trampoline, PRO_ADDR_STOCK_COMPRESS_RAW, 120000000, 0));
    uint32_t value;
    check(uc_reg_read(cpu, UC_ARM_REG_PC, &value));
    assert(value == PRO_ADDR_STOCK_COMPRESS_RAW);
    for (unsigned i = 0; i < 6; ++i) {
        check(uc_reg_read(cpu, regs[i], &value));
        assert(value == args[i]);
    }
    check(uc_mem_read(cpu, state, &counters, sizeof counters));
    assert(!counters.busy && counters.last_samples == WIDTH*HEIGHT &&
           counters.last_hl_recov == WIDTH*rows[mode] && counters.last_resolve_cnt == 1);
    for (unsigned i = 0; i < offset/2; ++i) assert(raw[i] == 0x5a5a);
    unsigned different = 0, clipped = 0, errors = 0;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        uint16_t row[WIDTH];
        assert(fread(row, sizeof row, 1, f) == 1);
        unsigned k = gain(y, mode);
        for (unsigned x = 0; x < WIDTH; ++x) {
            unsigned proper = reference(row[x], k, 4096, 65535);
            unsigned prior = reference(row[x], k, 1024, 16383);
            unsigned actual = pixels[y*WIDTH+x];
            assert(actual == (legacy ? prior : proper));
            errors += actual != proper;
            different += prior != proper;
            clipped += prior == 16383 && proper > 16383;
        }
    }
    assert(different && errors == (legacy ? different : 0));
    printf("Lossless GND2, %u samples, %u errors against 16-bit reference, "
           "%u differ between paths, %u at old ceiling with higher 16-bit output\n",
           WIDTH*HEIGHT, errors, different, clipped);
    for (unsigned i = 0; i < 3; ++i)
        check(uc_mem_unmap(cpu, window[i], blocks[i]*SUPER));
    check_clear();
    fclose(f);
    free(raw);
}

static void process(unsigned mode, unsigned busy, unsigned index, unsigned offset,
                    unsigned n0, unsigned n1, unsigned n2) {
    const unsigned mapped[] = {n0, n1, n2};
    ProRawBufDesc d = full;
    d.pa_lo = 0xff000000 + offset;  /* carry into high word inside the first window */
    uint32_t failures = counters.last_map_fail, skips = counters.last_bypass_cnt;
    uint32_t resolved = counters.last_resolve_cnt;
    if (busy < 3) put(entry(busy, index), 2);
    if (!trace) {
        assert(busy < 3);
        capture(mode, &d);
        assert(counters.last_map_fail == failures+1 && counters.last_bypass_cnt == skips+1);
        assert(counters.last_resolve_cnt == resolved && !counters.last_samples);
        assert(get(entry(busy, index)) == 2);
        put(entry(busy, index), 0);
        check_clear();
        printf("Mode %u bypassed on occupied window %u, L1 word %u\n", mode, busy+1, index+1);
        return;
    }
    uint16_t *raw;
    assert(!posix_memalign((void **)&raw, 16384, 11*SUPER));
    for (unsigned i = 0; i < 11*SUPER/2; ++i) raw[i] = 36864;
    unsigned bytes = 0, count = 0;
    for (unsigned i = 0; i < 3; ++i) {
        if (!mapped[i]) continue;
        check(uc_mem_map_ptr(cpu, window[i], mapped[i]*SUPER, UC_PROT_READ|UC_PROT_WRITE,
                             raw + bytes/2));
        bytes += mapped[i]*SUPER;
        ++count;
    }
    capture(mode, &d);
    assert(calls == 2*count && log_data.result == PRO_GND_MAP_APPLIED);
    assert(counters.last_map_fail == failures && counters.last_bypass_cnt == skips);
    assert(counters.last_samples == WIDTH*HEIGHT && counters.last_hl_recov == WIDTH*rows[mode]);
    assert(counters.last_resolve_cnt == resolved+1);
    for (unsigned i = 0; i < bytes/2; ++i) {
        unsigned expected = i < offset/2 ? 36864 : 4096 + gain((i-offset/2)/WIDTH, mode);
        assert(raw[i] == expected);
    }
    for (unsigned i = 0; i < 3; ++i) {
        ProGndWindowTrace *w = &log_data.windows[i];
        assert(w->stock_len == mapped[i]*SUPER);
        if (!mapped[i]) continue;
        assert(w->status == PRO_GND_MAPPED && w->release == PRO_GND_RELEASED);
        check(uc_mem_unmap(cpu, window[i], mapped[i]*SUPER));
    }
    free(raw);
    if (busy < 3) {
        assert(log_data.windows[busy].blocked == index+1);
        assert(get(entry(busy, index)) == 2);
        put(entry(busy, index), 0);
    }
    check_clear();
    printf("Mode %u verified %u affected samples in %u windows\n",
           mode, counters.last_hl_recov, count);
    fflush(stdout);
}

static void failures(void) {
    ProGndWindowTrace *w = log_data.windows;
    put(TABLE_PTR, 0);
    bypass(2);
    assert(!calls && w[0].status == PRO_GND_WRONG_TABLE && w[0].mismatch == UINT32_MAX);
    put(TABLE_PTR, L1);
    fault = BEFORE_MAP;
    bypass(2);
    assert(calls == 2 && !w[1].blocked && w[1].status == PRO_GND_BUSY && w[1].mismatch == 18);
    assert(w[0].release == PRO_GND_RELEASED && get(entry(1, 17)) == 2);
    put(entry(1, 17), 0);
    check_clear();
    fault = MAP_ERROR;
    bypass(2);
    assert(calls == 3 && w[1].status == PRO_GND_STOCK_ERROR && w[1].map_rc == -50);
    assert(!w[1].release && w[0].release == PRO_GND_RELEASED);
    check_clear();
    fault = AFTER_MAP;
    bypass(2);
    assert(calls == 3 && w[1].status == PRO_GND_POST_MISMATCH && w[1].mismatch == 32);
    assert(w[1].observed == 2 && w[1].expected != 2 && !w[1].release);
    assert(get(entry(1, 31)) == 2 && w[0].release == PRO_GND_RELEASED);
    for (unsigned i = 0; i < 64; ++i) put(entry(1, i), 0);
    check_clear();
    fault = LOST_FIRST;
    bypass(2);
    assert(calls == 5 && w[0].status == PRO_GND_LOST && w[0].release == PRO_GND_NOT_OWNED);
    assert(w[0].mismatch == 6 && get(entry(0, 5)) == 2);
    for (unsigned i = 0; i < 32; ++i) put(entry(0, i), 0);
    check_clear();
    const ProRawBufDesc small = {.pa_lo=0x20000000, .pitch=8, .width_bytes=8, .height=4};
    check(uc_mem_map(cpu, window[0], 4096, UC_PROT_ALL));
    fault = RELEASE_ERROR;
    capture(1, &small);
    assert(calls == 2 && w[0].release == PRO_GND_RELEASE_ERROR && w[0].release_rc == -50);
    for (unsigned i = 0; i < 16; ++i) put(entry(0, i), 0);
    check_clear();
    fault = NOT_CLEAR;
    capture(1, &small);
    assert(calls == 2 && w[0].release == PRO_GND_NOT_CLEARED && get(entry(0, 1)) == 2);
    put(entry(0, 1), 0);
    check_clear();
    check(uc_mem_unmap(cpu, window[0], 4096));
    fault = NORMAL;
    puts("Table base, late contention, stock errors, validation and ownership loss passed");
}

int main(int argc, char **argv) {
    assert(argc == 9 || argc == 10 || argc == 12);
    if (argc == 10) {
        trace_stream = fopen(argv[9], "wb");
        assert(trace_stream);
    }
    arm = strtoul(argv[4], NULL, 0);
    hook = strtoul(argv[5], NULL, 0);
    state = strtoul(argv[6], NULL, 0);
    owners = strtoul(argv[7], NULL, 0);
    trace = strtoul(argv[8], NULL, 0);
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu, 0, 0x3100000, UC_PROT_ALL));
    load(argv[1], 0x57000, 0x57000, 0x4000);
    load(argv[1], 0x12b9000, 0x12b9000, 0x500);
    load(argv[2], 0, strtoul(argv[3], NULL, 0), 0x80000);
    put(TABLE_PTR, L1);
    const uint32_t services[] = {LOCK, UNLOCK, 0x12b92f0, 0x12b9054, 0x12b90d4,
                                 0x5921c, 0x49220, 0x59234};
    for (unsigned i = 0; i < sizeof(services)/sizeof(*services); ++i) {
        put(services[i], 0xe3a00000);   /* mov r0, #0 */
        put(services[i]+4, 0xe12fff1e); /* bx lr */
    }
    put(LOCK, 0xe59f0000); /* ldr r0, [pc] */
    uc_hook h;
    check(uc_hook_add(cpu, &h, UC_HOOK_CODE, service, NULL, LOCK, LOCK));
    check(uc_hook_add(cpu, &h, UC_HOOK_CODE, service, NULL, UNLOCK, UNLOCK));
    if (argc == 12) {
        replay_plane(argv[9], strtoul(argv[10], NULL, 0), atoi(argv[11]));
        check(uc_close(cpu));
        return 0;
    }
    occupied();
    /* Replay these exact seven blocked layouts on both old and new slots. */
    const unsigned max_offset = 10*SUPER - rows[3]*PITCH;
    process(1, 0, 31, 2, 1, 4, 5);
    process(2, 1, 63, 2, 2, 3, 5);
    process(3, 0, 19, max_offset, 1, 4, 5);
    process(4, 0, 0, SUPER-2, 0, 4, 4);
    process(4, 1, 0, 2, 2, 0, 5);
    process(5, 0, 0, 2, 0, 4, 3);
    process(5, 1, 0, 2, 2, 0, 5);
    if (trace) {
        /* One halfword over capacity must fail before the first map. */
        ProRawBufDesc d = full;
        d.pa_lo = 0xff000000 + max_offset + 2;
        put(entry(0, 19), 2);
        capture(3, &d);
        assert(!calls && !counters.last_samples && log_data.result == PRO_GND_MAP_BYPASS);
        assert(get(entry(0, 19)) == 2);
        put(entry(0, 19), 0);
        check_clear();
        process(3, 3, 0, SUPER-2, 2, 4, 5);
        failures();
    }
    uint32_t failures_before = counters.last_map_fail, skips_before = counters.last_bypass_cnt;
    capture(0, &full);
    assert(!calls && !counters.armed && counters.last_map_fail == failures_before);
    assert(counters.last_bypass_cnt == skips_before);
    check(uc_close(cpu));
    if (trace_stream) assert(!fclose(trace_stream));
    return 0;
}
