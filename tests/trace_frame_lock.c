/* SPDX-License-Identifier: GPL-2.0-only
 * Every frame's lock call, 01281D8C: stock's BL against the installed one, for frames that are not ours. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#define ok(e) assert((e) == UC_ERR_OK)
enum { SITE = 0x01281d8c, SP = 0x00470000 };
static uc_engine *cpu;
typedef struct { uint32_t reg[17], n, call[8][7]; uint8_t stack[512]; } Seen;
static Seen *now; static uint32_t result; static int waited;
static const int ids[17] = {UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8,
    UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR};
static uint32_t reg(int id) { uint32_t v; ok(uc_reg_read(cpu, id, &v)); return v; }
static void hook(uc_engine *u, uint64_t pc, uint32_t n, void *p) {
    (void)u; (void)n; (void)p;
    if (pc == 0x00055258 || pc == 0x00056e6c || pc == 0x012b590c) {      /* the kernel's wait, and stock's two error reports */
        assert(now->n < 8);
        uint32_t *c = now->call[now->n++]; c[0] = (uint32_t)pc;
        for (int i = 0; i < 4; i++) c[1 + i] = reg(ids[i]);
        c[5] = reg(UC_ARM_REG_SP); c[6] = reg(UC_ARM_REG_LR);
        uint32_t r = pc == 0x55258 ? result : 0; ok(uc_reg_write(cpu, UC_ARM_REG_R0, &r));
        if (pc == 0x55258) waited++;
        ok(uc_reg_write(cpu, UC_ARM_REG_PC, &c[6]));
    }
}
static void run(uint32_t word, uint32_t seed, Seen *s) {
    memset(s, 0, sizeof *s); now = s;
    ok(uc_mem_write(cpu, SITE, &word, 4)); ok(uc_ctl_flush_tb(cpu));
    uint8_t fill[512]; for (int i = 0; i < 512; i++) fill[i] = (uint8_t)(seed * 7 + (uint32_t)i * 13);
    ok(uc_mem_write(cpu, SP - 512, fill, 512));
    uint32_t flags = task_cpsr() | (seed & 15) << 28; ok(uc_reg_write(cpu, UC_ARM_REG_CPSR, &flags));      /* first: it selects sp and lr */
    for (int i = 0; i < 15; i++) {
        uint32_t v = i == 13 ? SP - 128 : 0x91000000u * (seed | 1) + (uint32_t)i * 0x01010101u;
        ok(uc_reg_write(cpu, ids[i], &v));
    }
    uc_err e = uc_emu_start(cpu, SITE, SITE + 4, 0, 10000);
    if (e || reg(UC_ARM_REG_PC) != SITE + 4) { fprintf(stderr, "stop at %x: %s\n", reg(UC_ARM_REG_PC), uc_strerror(e)); abort(); }
    for (int i = 0; i < 17; i++) s->reg[i] = reg(ids[i]);
    ok(uc_mem_read(cpu, SP - 512, s->stack, 512));
}
int main(int argc, char **argv) {
    assert(argc == 6);      /* ram image menu_state own hook_word */
    uint32_t menu = (uint32_t)strtoul(argv[3], 0, 0), own = (uint32_t)strtoul(argv[4], 0, 0), ours = (uint32_t)strtoul(argv[5], 0, 0);
    ok(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu)); ok(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7)); ok(uc_mem_map(cpu, 0, 0x08000000, UC_PROT_ALL));
    static uint8_t b[1 << 20]; FILE *f = fopen(argv[1], "rb"); assert(f); size_t n;
    for (uint32_t a = 0; (n = fread(b, 1, sizeof b, f)); a += (uint32_t)n) ok(uc_mem_write(cpu, a, b, n));
    fclose(f); f = fopen(argv[2], "rb"); assert(f);
    for (uint32_t h[2]; fread(h, 4, 2, f) == 2;) { assert(h[1] <= sizeof b && fread(b, 1, h[1], f) == h[1]); ok(uc_mem_write(cpu, h[0], b, h[1])); }
    fclose(f);
    uc_hook h; ok(uc_hook_add(cpu, &h, UC_HOOK_CODE, hook, 0, 1ul, 0ul));
    static const uint32_t results[] = {0, (uint32_t)-50, (uint32_t)-18, (uint32_t)-1, 7};
    static Seen a, c; int cases = 0; uint8_t zero = 0;
    /* 01CBFC98 is the current mode, 01CBFC9B the one stock is changing to. 13 to 15 are power-off and sleep. */
    for (uint32_t mode = 0; mode < 0x20; mode++) for (uint32_t next = 0; next < 0x20; next++) for (int on = 0; on < 2; on++) for (unsigned r = 0; r < 5; r++) {
        uint8_t m = (uint8_t)mode, x = (uint8_t)next, v = on ? 3 : 0;
        ok(uc_mem_write(cpu, 0x01cbfc98, &m, 1)); ok(uc_mem_write(cpu, 0x01cbfc9b, &x, 1)); ok(uc_mem_write(cpu, menu + 20 + 42, &v, 1));
        ok(uc_mem_write(cpu, own, &zero, 1));
        result = results[r]; uint32_t seed = mode * 131 + next * 7 + (uint32_t)on * 3 + r; int w = waited;
        run(0xeb000672, seed, &a); run(ours, seed, &c); assert(waited == w + 2);
        assert(a.n >= 1 && (r < 2) == (a.n == 1) && a.call[0][1] == 0x39 && a.call[0][2] == ~0u && !a.reg[0]);
        uint32_t ip = c.reg[12]; c.reg[12] = a.reg[12];           /* any call may change ip */
        if (memcmp(&a, &c, sizeof a)) {
            for (int i = 0; i < 17; i++) if (a.reg[i] != c.reg[i]) printf("  register %d: stock %08x, ours %08x\n", i, a.reg[i], c.reg[i]);
            printf("  differs: mode %x next %x on %d result %d\n", mode, next, on, (int)results[r]); return 1;
        }
        assert(ip == 0x0128375c); cases++;
    }
    printf("  %d frames that are not ours: 32 x 32 modes, overlays off and on, lock given, refused and failed. Same call, wait, result, registers, flags and stack as stock, only ip differs\n", cases);
    uint8_t one = 1; ok(uc_mem_write(cpu, own, &one, 1)); int w = waited; run(ours, 5, &c); ok(uc_mem_read(cpu, own, &one, 1));
    assert(waited == w && !one && !c.reg[0] && c.reg[13] == SP - 128);
    for (int i = 4; i < 12; i++) assert(c.reg[i] == 0x91000000u * 5 + (uint32_t)i * 0x01010101u);
    run(ours, 6, &c); assert(waited == w + 1);
    puts("  a frame of ours passes once without a wait, the next one waits again");
    return 0;
}
