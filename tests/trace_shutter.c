/* SPDX-License-Identifier: GPL-2.0-only
 * Real 2.13 UI decode, recording dispatch, rule tables and planner. Only
 * private emulated RAM, with input, clock and job services below. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "pro_shutter_release.h"

#define check(x) assert((x) == UC_ERR_OK)
enum { UI = 0x1cb6b70, STACK = 0x4fe0000, END = 0x4ff0000,
       FLAGS = 0x38f15c8, STRIDE = 0x1478, SCRATCH = 0x3998a0c };
static uc_engine *cpu;
static unsigned steps, forwards, posts, comparisons, optional, primary;

static void store(uint32_t addr, uint32_t value) {
    check(uc_mem_write(cpu, addr, &value, 4));
}
static uint32_t load(uint32_t addr) {
    uint32_t v;
    check(uc_mem_read(cpu, addr, &v, 4));
    return v;
}
static void reg(int id, uint32_t v) { check(uc_reg_write(cpu, id, &v)); }
static uint32_t get(int id) {
    uint32_t v;
    check(uc_reg_read(cpu, id, &v));
    return v;
}
static void timer(uint32_t us) {
    store(0x5c104, us/10000);
    store(0xfff3c34c, 539999);
    store(0xfff3c348, 539999 - 54*(us%10000));
}
static void observe(uc_engine *uc, uint64_t pc, uint32_t size, void *user) {
    (void)uc; (void)size; (void)user;
    ++steps;
    switch (pc) {
    case 0x1327e54: case 0x132a4c4: assert(!"unexpected GPIO or settle delay"); break;
    case 0x20ac5f8: ++forwards; break;
    case 0x22d56a4:
        assert((load(get(UC_ARM_REG_R0)) & 65535) == 0x1158);
        ++posts;
        break;
    case 0x22d4ea4: ++comparisons; break;
    case 0x22d4214: ++optional; break;
    case 0x22d46b8: ++primary; break;
    case 0x22cc3d4: timer(131234); break;
    }
}
static void run(uint32_t start, uint32_t end) {
    reg(UC_ARM_REG_SP, STACK);
    reg(UC_ARM_REG_LR, END);
    reg(UC_ARM_REG_R11, STACK+128);
    steps = 0;
    uc_err err = uc_emu_start(cpu, start, end, 0, 2000000);
    if (err || get(UC_ARM_REG_PC) != end) {
        fprintf(stderr, "%x stopped at %x, expected %x: %s\n",
                start, get(UC_ARM_REG_PC), end, uc_strerror(err));
        exit(1);
    }
}
static void event(uint32_t raw) {
    unsigned prior = forwards;
    store(UI, raw); store(UI+4, 0); store(UI+8, 0);
    reg(UC_ARM_REG_R0, 0); reg(UC_ARM_REG_R5, UI); reg(UC_ARM_REG_R6, 0);
    run(0x20acaac, 0x20acb10);
    assert(forwards == prior+1 && load(UI) == (raw & ~0xc00) && load(UI+8) == (raw & 0xc00));
}

static ProShutterTrace snapshot(void) {
    ProShutterTrace s = {0};
    if (TRACE_ADDR) check(uc_mem_read(cpu, TRACE_ADDR, &s, sizeof s));
    return s;
}

static void input_and_dispatch(unsigned slot) {
    store(0x1c96924, 0);
    store(0x1cbfc98, 3); store(0x1cbf518, 0); store(0x1cc6424, 0x102);
    ProShutterTrace old = snapshot();
    for (unsigned enabled = 0; enabled < 2; ++enabled) {
        reg(UC_ARM_REG_R0, enabled);
        run(slot ? SET_SLEEP_b : SET_SLEEP_a, END);
        timer(100000); event(7); event(0x407); event(0x807);
        timer(400000); event(1);
    }
    store(0x1cbfc98, 4); event(7); event(8);
    store(0x1cbfc98, 3); store(0x1cbf518, 1u<<26); event(7); event(8);
    store(0x1cbf518, 0); store(0x1cc6424, 0x208); event(8);
    store(0x1cc6424, 0x102);
    timer(108500); event(7); timer(110200); event(8);
    timer(110500); event(0x408); event(0x808); event(0x807);
    if (TRACE_ADDR) {
        ProShutterTrace s = snapshot();
        assert(s.magic == 0x31524853 && s.s2_count == old.s2_count+1 && s.s2_us == 110200);
    }
    /* Actual message construction and BL, observe the argument at the stock target. */
    unsigned prior = posts;
    timer(120500);
    run(0x22bab34, 0x22bab64);
    assert(posts == prior+1);
    /* TSK recording dispatcher, initialized state and an empty job. Simulate a
     * change of primary flag in the device-dependent mode selection service. */
    store(0x3995088, 0x1158); store(0x2d6f838, 1);
    store(0x2d6f83c, 0); store(0x2d6f840, 0); store(0x2d6f844, 0);
    for (unsigned i = 0; i < STRIDE; i += 4) store(FLAGS+i, 0);
    store(0x38ec5b8, 0x4000000);
    timer(130000);
    comparisons = optional = primary = 0;
    reg(UC_ARM_REG_R0, 0);
    run(0x22bce1c, 0x22c0788);
    assert(comparisons && primary);
    if (TRACE_ADDR) {
        ProShutterTrace s = snapshot();
        assert(s.request_count == old.request_count+1 && s.request_us == 120500);
        assert(s.dispatch_count == old.dispatch_count+1 && s.dispatch_us == 130000);
        assert(s.dispatch_duration_us == 1234);
        assert(s.comparisons - old.comparisons == (ACCELERATED ? comparisons : 0));
        assert(s.merges - old.merges == (ACCELERATED ? optional+primary : 0));
    }
    puts("S1, release, sleep on/off, S2, repeats, movie, playback and 0x1158 dispatch passed");
}

/* Compare all output bytes, including unchanged padding, dependency order,
 * per-job bits, counts and both stock scratch lists. No planner stubs. */
typedef struct { uint8_t job[STRIDE], temp[136]; } Plan;
enum { PAIRS = 36*35/2, CASES = 6*(37+PAIRS) + 67 };
static Plan golden[CASES];
static unsigned stock_steps[CASES];

static void plan(unsigned n, int baseline) {
    uint32_t id = (n & 1) ? 127 : 0, addr = FLAGS + id*STRIDE;
    Plan result;
    memset(&result, 0xa5, sizeof result);
    uint32_t flags[3] = {0, 0, 0};
    if (n < 6*37) {
        unsigned mode = n/37, group = n%37;
        if (mode < 5) flags[0] |= 1u << mode;
        if (group < 36) {
            uint32_t bit = load(0x273e010 + 8*group);
            assert(bit < 67);
            flags[bit/32] |= 1u << (bit%32);
        }
    } else if (n < 6*(37+PAIRS)) {
        unsigned index = n - 6*37, mode = index / PAIRS;
        if (mode < 5) flags[0] |= 1u << mode;
        unsigned pair = index % PAIRS, first = 0;
        while (pair >= 35-first) {
            pair -= 35-first;
            ++first;
        }
        uint32_t a = load(0x273e010 + 8*first);
        uint32_t b = load(0x273e010 + 8*(first+1+pair));
        assert(a < 67 && b < 67);
        flags[a/32] |= 1u << (a%32);
        flags[b/32] |= 1u << (b%32);
    } else {
        unsigned bit = n - 6*(37+PAIRS);
        flags[0] = (1u << (bit%5)) | (1u << 6) | (1u << 10);
        flags[bit/32] |= 1u << (bit%32);
    }
    memcpy(result.job, flags, sizeof flags);
    check(uc_mem_write(cpu, addr, result.job, sizeof result.job));
    check(uc_mem_write(cpu, SCRATCH, result.temp, sizeof result.temp));
    reg(UC_ARM_REG_R0, id);
    for (int k=4; k<=10; ++k) reg(UC_ARM_REG_R0+k, 0xabcd0000u+k);
    run(0x22d3ff4, END);
    assert(get(UC_ARM_REG_SP) == STACK && get(UC_ARM_REG_R11) == STACK+128);
    for (int k=4; k<=10; ++k) assert(get(UC_ARM_REG_R0+k) == 0xabcd0000u+k);
    check(uc_mem_read(cpu, addr, result.job, sizeof result.job));
    check(uc_mem_read(cpu, SCRATCH, result.temp, sizeof result.temp));
    if (baseline) {
        golden[n] = result;
        stock_steps[n] = steps;
    } else if (memcmp(&result, &golden[n], sizeof result)) {
        fprintf(stderr, "Plan mismatch at case %u\n", n);
        exit(1);
    }
}

static void compare_flags(void) {
    for (unsigned i = 0; i <= 96; ++i) {
        for (unsigned j = 0; j < 3; ++j) {
            store(STACK+16+4*j, 0xaaaaaaaa);
            store(STACK+32+4*j, 0xaaaaaaaa ^ (i/32 == j ? 1u << (i%32) : 0));
        }
        reg(UC_ARM_REG_R0, STACK+16); reg(UC_ARM_REG_R1, STACK+32); reg(UC_ARM_REG_R2, 67);
        run(0x22d4ea4, 0x22d4ea8);
        assert(get(UC_ARM_REG_R0) == (i >= 67));
    }
}

static void setup(const char *path, int baseline) {
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu, 0, 0x5000000, UC_PROT_ALL));
    check(uc_mem_map(cpu, 0xfff3c000, 4096, UC_PROT_ALL));
    reg(UC_ARM_REG_C1_C0_2, 0xf00000); reg(UC_ARM_REG_FPEXC, 0x40000000);
    FILE *in = fopen(path, "rb");
    assert(in);
    uint8_t buf[65536];
    for (unsigned addr=0, n; (n=fread(buf, 1, sizeof buf, in)); addr+=n)
        check(uc_mem_write(cpu, addr, buf, n));
    assert(!ferror(in));
    fclose(in);
    if (baseline) {
        store(0x22d417c, 0xe30c3330);
        store(0x22d4214, 0xe30e3010);
        store(0x22d46b8, 0xe30e3010);
        store(0x22d4ea4, 0xeb00f5cf);
    }
    /* Unrelated task services, frame allocation, ready checks and I/O. */
    const uint32_t stubs[] = {
        0x20ac5f8, 0x117aa64, 0x211f320, 0x211f354, 0x22d56a4, 0x22dd6bc,
        0x22e0d9c, 0x22e0dd0, 0x22de250, 0x22c694c, 0x22c63bc, 0x22cae8c, 0x22d34a8,
        0x12ce4e8, 0x22e0034, 0x22cb1ec, 0x22cb310, 0x22d67d8, 0x22cafc8,
        0x22d3504, 0x22d8058, 0x22ddc8c, 0x22cc3d4, 0x22d49f0, 0x22ddc10
    };
    for (unsigned k=0; k<sizeof stubs/sizeof *stubs; ++k) {
        store(stubs[k], 0xe3a00000); store(stubs[k]+4, 0xe12fff1e);
    }
    const uint32_t alloc[] = {0xe3a02000, 0xe5802000, 0xe3a02604, 0xe5812000, 0xe12fff1e};
    const uint32_t mode[] = {0xe59f0008, 0xe3a01001, 0xe5801000, 0xe12fff1e, FLAGS};
    check(uc_mem_write(cpu, 0x22cefd0, alloc, sizeof alloc));
    check(uc_mem_write(cpu, 0x22e4a60, mode, sizeof mode));
    uc_hook hook;
    check(uc_hook_add(cpu, &hook, UC_HOOK_CODE, observe, NULL, 1, 0));
}

int main(int argc, char **argv) {
    assert(argc == 2);
    for (int slot = -1; slot < 2; ++slot) {
        setup(argv[1], slot < 0);
        store(0x898ff8, slot == 1 ? 0x899400 : 0x899000);
        compare_flags();
        if (slot >= 0) input_and_dispatch(slot);
        uint64_t before = 0, after = 0;
        optional = primary = 0;
        for (unsigned k=0; k<CASES; ++k) {
            plan(k, slot < 0);
            before += stock_steps[k];
            after += steps;
        }
        assert(optional && primary);
        if (slot >= 0) {
            printf("Slot %c: %d identical plans, %u optional + %u primary scans, "
                   "%llu -> %llu ARM instructions\n", 'A'+slot, CASES, optional, primary,
                   (unsigned long long)before, (unsigned long long)after);
            assert(ACCELERATED ? after < before : after == before);
        }
        check(uc_close(cpu));
    }
}
