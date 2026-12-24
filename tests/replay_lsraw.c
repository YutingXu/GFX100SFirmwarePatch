/* SPDX-License-Identifier: GPL-2.0-only
 * Offline GFX100S 2.13 LSRAW setup worker for replay_lsraw.py.
 * Only the supplied stock code, synthetic descriptors and a recording
 * stub are mapped. Source, destination and peripheral addresses are data.
 * There is no driver invocation, DMA, output buffer or compression model.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "The replay protocol uses little-endian words"
#endif
enum {
    CTX = 0x80000, INPUT = 0x82000, OUTPUT = 0x82100, CONFIG = 0x82200,
    STACK = 0x83c00, RETURN = 0x83f00, WRITER = 0x02322158,
    BUILDER = 0x02297b64, SETUP = 0x021e756c, DRIVER = 0x021e76d8,
    MAX_WRITES = 16
};
static unsigned job;
static uint32_t intents[MAX_WRITES][2], count;

static void fail(const char *message) {
    fprintf(stderr, "LSRAW replay job %u: %s\n", job, message);
    exit(EXIT_FAILURE);
}

static void check(uc_err err) {
    if (err != UC_ERR_OK) fail(uc_strerror(err));
}

static void read_bytes(void *data, size_t size) {
    if (fread(data, 1, size, stdin) != size) fail("truncated input");
}

static void send_bytes(const void *data, size_t size) {
    if (fwrite(data, 1, size, stdout) != size) fail("cannot write result");
}

static void record(uc_engine *cpu, uint64_t pc, uint32_t length, void *ctx) {
    (void)ctx;
    if (pc != WRITER || length != 4 || count >= MAX_WRITES)
        fail("unexpected register writer call");
    check(uc_reg_read(cpu, UC_ARM_REG_R0, &intents[count][0]));
    check(uc_reg_read(cpu, UC_ARM_REG_R1, &intents[count][1]));
    ++count;
}

static uint32_t invoke(uc_engine *cpu, uint32_t entry, uint32_t a, uint32_t b,
                       uint32_t c, uint32_t d) {
    uint32_t sp = STACK, lr = RETURN, pc;
    check(uc_reg_write(cpu, UC_ARM_REG_R0, &a));
    check(uc_reg_write(cpu, UC_ARM_REG_R1, &b));
    check(uc_reg_write(cpu, UC_ARM_REG_R2, &c));
    check(uc_reg_write(cpu, UC_ARM_REG_R3, &d));
    check(uc_reg_write(cpu, UC_ARM_REG_SP, &sp));
    check(uc_reg_write(cpu, UC_ARM_REG_LR, &lr));
    check(uc_emu_start(cpu, entry, RETURN, 0, 2000));
    check(uc_reg_read(cpu, UC_ARM_REG_SP, &sp));
    check(uc_reg_read(cpu, UC_ARM_REG_PC, &pc));
    if (sp != STACK || pc != RETURN) fail("unexpected return or instruction budget exhausted");
    check(uc_reg_read(cpu, UC_ARM_REG_R0, &a));
    return a;
}

static void replay(uc_engine *cpu) {
    static const uint8_t empty[16384] = {0};
    uint32_t in[17], dst[12] = {0}, cfg[20], pointer = CONFIG;
    read_bytes(in, sizeof in);
    if (in[12] || in[13] != 91 || in[14] > 1 ||
        (in[15] != UINT32_MAX && in[15] > 3)) fail("unexpected request or policy");
    dst[2] = 0x40000000;
    dst[6] = 32u << 20;
    check(uc_mem_write(cpu, CTX, empty, sizeof empty));
    check(uc_mem_write(cpu, INPUT, in, 48));
    check(uc_mem_write(cpu, OUTPUT, dst, sizeof dst));
    check(uc_mem_write(cpu, STACK, &pointer, 4));
    check(uc_mem_write(cpu, CTX+0x8d8, &in[12], 1));
    check(uc_mem_write(cpu, CTX+0xe90, &in[13], 1));
    count = 0;
    invoke(cpu, BUILDER, CTX, in[14], INPUT, OUTPUT);
    if (count) fail("builder attempted register writes");
    check(uc_mem_read(cpu, CONFIG, cfg, sizeof cfg));
    if (cfg[14] != in[2] || cfg[15] != in[3] || cfg[16] != dst[2])
        fail("builder changed descriptor addresses");

    /* Preserve the original builder output in cfg. Only the second call
     * sees the explicitly requested mode and block budgets. */
    if (in[15] != UINT32_MAX) {
        check(uc_mem_write(cpu, CONFIG+2, &in[15], 1));
        check(uc_mem_write(cpu, CONFIG+32, &in[16], 4));
        check(uc_mem_write(cpu, CONFIG+36, &in[16], 4));
    }
    uint32_t result = invoke(cpu, SETUP, CONFIG, 0, 0, 0);
    send_bytes(cfg, sizeof cfg);
    send_bytes(&result, sizeof result);
    send_bytes(&count, sizeof count);
    send_bytes(intents, count * sizeof intents[0]);
}

int main(int argc, char **argv) {
    unsigned jobs = 160;
    if (argc == 2 && !strcmp(argv[1], "--pitch-control")) jobs = 176;
    else if (argc != 1) fail("expected only optional --pitch-control");
    uc_engine *cpu;
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    const uint32_t pages[] = { BUILDER & ~4095u, SETUP & ~4095u, 0x021e6000 };
    for (unsigned i = 0; i < 3; ++i) {
        uint8_t page[4096];
        read_bytes(page, sizeof page);
        check(uc_mem_map(cpu, pages[i], sizeof page, UC_PROT_EXEC | UC_PROT_READ));
        /* The driver follows SETUP in the same page. Never copy it in. */
        size_t bytes = pages[i] == (DRIVER & ~4095u) ? DRIVER - pages[i] : sizeof page;
        check(uc_mem_write(cpu, pages[i], page, bytes));
    }
    check(uc_mem_map(cpu, CTX, 16384, UC_PROT_READ | UC_PROT_WRITE));
    check(uc_mem_map(cpu, WRITER & ~4095u, 4096, UC_PROT_READ | UC_PROT_EXEC));
    uint32_t bx_lr = 0xe12fff1e;
    check(uc_mem_write(cpu, WRITER, &bx_lr, sizeof bx_lr));
    uc_hook hook;
    check(uc_hook_add(cpu, &hook, UC_HOOK_CODE, record, NULL, WRITER, WRITER));
    uc_context *clean;
    check(uc_context_alloc(cpu, &clean));
    check(uc_context_save(cpu, clean));
    for (job = 1; job <= jobs; ++job) {
        check(uc_context_restore(cpu, clean));
        replay(cpu);
    }
    if (fgetc(stdin) != EOF || ferror(stdin)) fail("unexpected input after requested jobs");
    if (fflush(stdout)) fail("cannot flush results");
    check(uc_context_free(clean));
    check(uc_close(cpu));
    return EXIT_SUCCESS;
}
