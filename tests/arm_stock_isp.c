/* SPDX-License-Identifier: GPL-2.0-only
 * Offline GFX100S 2.13 ISP descriptor regression. See docs/ISP.md. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"

static uc_engine *cpu;
#define check(expr) assert((expr) == UC_ERR_OK)

static void load(FILE *file, uint32_t address, size_t size) {
    static uint8_t bytes[512 * 1024];
    assert(size <= sizeof bytes);
    if (size) {
        assert(fseek(file, address, SEEK_SET) == 0);
        assert(fread(bytes, 1, size, file) == size);
    } else {
        size = fread(bytes, 1, sizeof bytes, file);
        assert(size && fgetc(file) == EOF && !ferror(file));
    }
    check(uc_mem_write(cpu, address, bytes, size));
}

static uint32_t read_word(uint32_t address) {
    uint32_t word;
    check(uc_mem_read(cpu, address, &word, sizeof word));
    return word;
}

static void branch(uint32_t address, uint32_t expected, uint32_t target) {
    assert(read_word(address) == expected);
    int32_t offset = (int32_t)(target - address - 8);
    assert(!(offset & 3) && offset >= -33554432 && offset < 33554432);
    uint32_t instruction = 0xea000000 | ((offset >> 2) & 0xffffff);
    check(uc_mem_write(cpu, address, &instruction, sizeof instruction));
}

static uint32_t run(uint32_t entry, uint32_t end, uint32_t a, uint32_t b) {
    uint32_t sp = 0x4fe0000, pc;
    check(uc_reg_write(cpu, UC_ARM_REG_SP, &sp));
    check(uc_reg_write(cpu, UC_ARM_REG_LR, &end));
    check(uc_reg_write(cpu, UC_ARM_REG_R0, &a));
    check(uc_reg_write(cpu, UC_ARM_REG_R1, &b));
    uc_err result = uc_emu_start(cpu, entry, end, 0, 8000000);
    check(uc_reg_read(cpu, UC_ARM_REG_PC, &pc));
    if (result != UC_ERR_OK || pc != end)
        fprintf(stderr, "ARM start %x halted at %x: %s\n", entry, pc, uc_strerror(result));
    check(result);
    assert(pc == end);
    check(uc_reg_read(cpu, UC_ARM_REG_R0, &a));
    return a;
}

static uint32_t call(uint32_t entry, uint32_t a, uint32_t b) {
    return run(entry, 0x4ff0000, a, b);
}

/* Stand in for the end of stock's film setter, which asks for a new picture. */
static unsigned refreshes;
static void refreshed(uc_engine *uc, uint64_t address, uint32_t size, void *user) {
    (void)uc; (void)address; (void)size; (void)user;
    ++refreshes;
}

static void byte(uint32_t address, uint8_t value) {
    check(uc_mem_write(cpu, address, &value, 1));
}

/* Check stock call edges. We never execute a complete capture job. */
static void check_capture_calls(FILE *ram) {
    static const uint32_t calls[][2] = {
        {0x2306f28, 0x230432c}, {0x2304658, 0x229c424},
        {0x229c928, 0x229ac08}, {0x229ae74, 0x22b1fb8},
        {0x22b205c, 0x22b1868}, {0x22b1fa0, 0x21a67cc},
        {0x22b20ac, 0x21a4298}, {0x22b20b8, 0x218d9a8},
        {0x229c95c, 0x22b7bb4}, {0x22b7c70, 0x22ad244},
        {0x22ad2e0, 0x22ad1f4}, {0x22ad22c, 0x218d8dc},
        {0x22ad290, 0x218d994}, {0x230714c, 0x22f9c60},
    };
    load(ram, 0x23078c0, 256);
    assert(read_word(0x23078c0 + 16 * 4) == 0x2306f20);
    assert(read_word(0x23078c0 + 43 * 4) == 0x2307140);
    for (unsigned i = 0; i < sizeof calls / sizeof *calls; ++i) {
        uint32_t pc = calls[i][0], target = calls[i][1];
        load(ram, pc, 4);
        assert(read_word(pc) == (0xeb000000 | (((target - pc - 8) >> 2) & 0xffffff)));
    }
    for (unsigned mode = 2; mode <= 6; ++mode) {
        uint32_t row = 0x28d986c + 58 * call(0x21a4254, mode, 0);
        assert(!!(read_word(row + 0x38) & 0x20) == (mode <= 4));
    }
}

/* Replay the stock autofocus scan with the row ending at unmapped memory.
 * Descending values exercise the neighbor load and preserve a known maximum
 * in r12 across the dispatch trampoline. */
static void check_pdaf_row(FILE *ram, uint32_t target) {
    const uint32_t row = 0x5000000 - 0x198, fp = 0x4fd0000, ctx = 0x470000;
    const uint32_t invalid[] = {103, 0x80000000, UINT32_MAX};
    load(ram, 0x254a7e0, 0x110);
    branch(0x254a8b4, 0xe3550001, target);
    check(uc_mem_write(cpu, fp - 0x10c, &ctx, 4));
    for (uint32_t i = 0; i < 102; ++i) {
        uint32_t sample = 102 - i;
        check(uc_mem_write(cpu, row + i * 4, &sample, 4));
    }
    for (size_t i = 0; i < 103 + sizeof invalid / sizeof *invalid; ++i) {
        uint32_t n = i < 103 ? (uint32_t)i : invalid[i - 103], valid = n <= 102, lr, sp;
        uint32_t stop = valid ? 0x254a844 : 0x254a874;
        check(uc_mem_write(cpu, ctx - 0xb0, &n, 4));
        check(uc_reg_write(cpu, UC_ARM_REG_R4, &row));
        check(uc_reg_write(cpu, UC_ARM_REG_R11, &fp));
        uint32_t range = run(0x254a8a8, stop, 0xa55a, 0);
        assert(range == (valid ? (n > 1 ? n - 1 : 0) : 0xa55a));
        check(uc_reg_read(cpu, UC_ARM_REG_LR, &lr));
        check(uc_reg_read(cpu, UC_ARM_REG_SP, &sp));
        assert(lr == stop && sp == 0x4fe0000 && read_word(ctx - 0xb0) == n);
    }
    puts("PDAF row scan passed, including 102-word boundary and invalid counts");
}

int main(int argc, char **argv) {
    assert(argc == 12 || argc == 13);
    uint32_t commit = strtoul(argv[5], NULL, 0);
    uint32_t base = commit < 0xf80000 ? 0xe80000 : 0xf80000;
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu, 0, 0x5000000, UC_PROT_ALL));
    check(uc_mem_map(cpu, 0xfff60000, 65536, UC_PROT_READ | UC_PROT_WRITE));
    check(uc_mem_map(cpu, 0xfff90000ULL, 65536, UC_PROT_READ | UC_PROT_WRITE));
    uint32_t access = 0xf00000, fpu = 0x40000000;
    check(uc_reg_write(cpu, UC_ARM_REG_C1_C0_2, &access));
    check(uc_reg_write(cpu, UC_ARM_REG_FPEXC, &fpu));
    FILE *ram = fopen(argv[1], "rb"), *slot = fopen(argv[2], "rb");
    assert(ram && slot);
    load(ram, 0x40000, 131072);  /* with stock's "which task runs", asked by the shared cancel */
    load(ram, 0x11c0000, 131072);
    load(ram, 0x12b0000, 65536);
    load(ram, 0x17f0000, 0x22000);
    load(ram, 0x2180000, 0x80000);
    load(ram, 0x1290000, 65536);
    load(ram, 0x1190000, 65536); /* the custom position in use, asked when a LUT is chosen */
    load(ram, 0x28d0000, 65536);
    check_capture_calls(ram);
    load(slot, base, 0);
    FILE *tramp=fopen(argv[10],"rb"), *dispatch=fopen(argv[11],"rb");
    assert(tramp && dispatch);
    load(tramp,0x898000,0);
    load(dispatch,0x899000,0);
    fclose(tramp);
    fclose(dispatch);
    uint32_t active = base == 0xe80000 ? 0x899000 : 0x899400;
    check(uc_mem_write(cpu,0x898ff8,&active,sizeof active));
    if (argc == 13) check_pdaf_row(ram, strtoul(argv[12], NULL, 0));
    fclose(ram);
    fclose(slot);
    assert(read_word(0x1811c8c) == 4);
    branch(0x219907c, 0xe92d4bf0, strtoul(argv[6], NULL, 0));
    branch(0x11d5e14, 0xe52db004, strtoul(argv[7], NULL, 0));
    branch(0x11d5dd0, 0xe52db004, strtoul(argv[8], NULL, 0));
    branch(0x2199994, 0xe92d4830, strtoul(argv[9], NULL, 0));
    uint32_t back = 0xe12fff1e;                 /* bx lr */
    uc_hook refresh;
    check(uc_mem_write(cpu, 0x23785dc, &back, sizeof back));
    check(uc_hook_add(cpu, &refresh, UC_HOOK_CODE, (void *)refreshed, NULL, 0x23785dcULL, 0x23785dcULL));
    const uint32_t ctx = 0x400000, block = 0x410000, desc = block + 940;
    const uint32_t ee = 0x500000, flags = 0x420000;
    check(uc_mem_write(cpu, 0x18c3cf0, &ee, 4));
    /* Real stock EEPROM getter, controlled mirror values. */
    for (unsigned live = 0; live <= 1; ++live) {
        uint32_t wrapper = live ? 0x2198f30 : 0x21999f0;
        assert(!call(wrapper, ctx, 0));
        byte(ctx + 0x5a, 2);
        assert(call(wrapper, ctx, 0) == 1);
        byte(ctx + 0x5a, 0);
        byte(ee + 0x22034 + live, 1);
        assert(!call(wrapper, ctx, 0));
        byte(ee + 0x25c02, 3);
        assert(call(wrapper, ctx, 0) == 1);
        byte(ee + 0x25c02, 0);
    }
    static uint16_t src[16384], out[16384];
    for (uint32_t look = 32; look < 35; ++look) {
        assert(call(commit, 0x451, look) >= 2);
        assert(refreshes == look - 31);         /* every new look asks for one new picture */
        byte(ee + 0x22034, 0);
        assert(!call(0x21999f0, ctx, 0));
        assert(call(0x2198f30, ctx, 0) == 1);
        byte(ee + 0x22034, 1);
        /* Isolate the RECC bit from the stock mode 2 entry. */
        uint32_t row = 0x28d986c + 58 * call(0x21a4254, 2, 0);
        byte(flags + 0x14, read_word(row + 0x14));
        byte(flags + 0x38, read_word(row + 0x38) & 0x20);
        check(uc_reg_write(cpu, UC_ARM_REG_R3, &ctx));
        call(0x21a3e64, flags, 0);
        call(0x218e4a8, flags, ctx);
        assert((read_word(ctx + 0x20) & 255) == 1);
        byte(block, read_word(ctx + 0x44));
        assert(read_word(block) == 0x20);
        for (int suppress = 1; suppress >= 0; --suppress) {
            byte(ctx + 0x311, suppress);
            /* Execute just the RECC descriptor segment of 0x0218d9a8. */
            check(uc_reg_write(cpu, UC_ARM_REG_R4, &ctx));
            check(uc_reg_write(cpu, UC_ARM_REG_R5, &block));
            run(0x218db28, 0x218db64, 0, 0);
            assert(read_word(desc + 40) == 0x290d2e0);
            check(uc_mem_read(cpu, read_word(0x291d2e0), src, sizeof src));
            assert(src[16380]);
            check(uc_mem_read(cpu, 0x290d2e0, out, sizeof out));
            assert(!memcmp(src, out, sizeof out));
            call(0x218d8dc, block, 0);
            assert(read_word(0x29a1954) & 1);
            byte(0xfff90000, 255);
            call(0x218d994, block, 0);
            assert(read_word(0xfff98000) & 1);
            check(uc_mem_read(cpu, 0xfff90000, out, sizeof out));
            if (suppress) assert((out[0] & 255) == 255);
            else assert(!memcmp(src, out, sizeof out));
        }
        call(0x2198f1c, ctx, block + 900);
        assert(read_word(block + 936) == 0x29152e0);
        check(uc_mem_read(cpu, 0x29152e0, out, sizeof out));
        assert(!memcmp(src, out, sizeof out));
        call(0x11cd8d4, block + 900, 0x2956ce4);
        call(0x11cd8f0, 0x2956ce4, 0);
        check(uc_mem_read(cpu, 0xfff60000, out, sizeof out));
        assert(!memcmp(src, out, sizeof out));
    }
    assert(!call(commit, 0x451, 0));
    assert(refreshes == 4);
    assert(!call(0x21999f0, ctx, 0));
    assert(!call(0x2198f30, ctx, 0));
    call(0x2199980, ctx, desc);
    assert(read_word(0x291d2e0) == 0x17f1c8c);
    /* Stand in for a build-time cube. Only its address is looked at. Without a built-in one its symbol holds two
     * bytes and our own variables follow, so no table is written there. */
    uint32_t present = strtoul(argv[3], NULL, 0), cube = strtoul(argv[4], NULL, 0);
    byte(present, 1);
    call(commit, 0x7d9, 1);
    assert(refreshes == 5);
    assert(!call(0x21999f0, ctx, 0));
    assert(call(0x2198f30, ctx, 0) == 1);
    call(0x2198f1c, ctx, block + 900);
    assert(read_word(0x291d2e0) == cube);
    call(commit, 0x7d9, 2);
    assert(refreshes == 6);
    assert(call(0x21999f0, ctx, 0) == 1);
    call(0x2199980, ctx, desc);
    assert(read_word(0x291d2e0) == cube);
    byte(present, 0);
    assert(!call(0x21999f0, ctx, 0));
    assert(!call(0x2198f30, ctx, 0));
    check(uc_close(cpu));
    printf("%s passed\n", argv[2]);
}
