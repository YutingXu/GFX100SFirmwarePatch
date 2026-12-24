/* SPDX-License-Identifier: GPL-2.0-only
 * Run the merge core and both modes as ARM code on the series of test_stk_modes.c and
 * compare every sample with the host. Counts guest instructions. No firmware image. */
#define main host_main
#include "test_stk_modes.c"
#undef main
#include <unicorn/unicorn.h>

enum { CODE = 0x10000, DATA = 0x100000, STUBS = 0x8000, STACK = 0x80000, PLANE = 0x1000000, WORK = 0x4000000 };
static uint64_t instructions;
static void on_block(uc_engine *u, uint64_t at, uint32_t size, void *p) { (void)u; (void)at; (void)p; instructions += size / 4; }
#define OK(x) do { uc_err e_ = (x); if (e_) { printf("%s: %s\n", #x, uc_strerror(e_)); exit(1); } } while (0)
/* read, stop and clean are three "bx lr". Their work is done here. */
static void on_stub(uc_engine *u, uint64_t at, uint32_t size, void *p) {
    uint32_t r[4], sp, to, one = at == STUBS;
    (void)size; (void)p;
    for (int i = 0; i < 4; ++i) uc_reg_read(u, UC_ARM_REG_R0 + i, &r[i]);
    if (one) {
        static uint8_t buffer[STK_RAW_BYTES];
        uc_reg_read(u, UC_ARM_REG_SP, &sp);
        OK(uc_mem_read(u, sp, &to, 4));
        assert(r[3] <= sizeof buffer && on_read(0, r[1], r[2], r[3], buffer));
        OK(uc_mem_write(u, to, buffer, r[3]));
    }
    uc_reg_write(u, UC_ARM_REG_R0, &one);
}
static void arm(const char *image, uint32_t entry, uint32_t mode, uint32_t frames) {
    static uint8_t code[1 << 18];
    uc_engine *u; uc_hook h1, h2;
    FILE *f = fopen(image, "rb");
    assert(f);
    size_t n = fread(code, 1, sizeof code, f);
    fclose(f);
    const uint32_t bytes = rows * STK_PITCH, stub = 0xe12fff1e, host[4] = { 0, STUBS, STUBS + 4, STUBS + 8 };
    const uint32_t more[6] = { rows, top, WORK, STK_WORK_BYTES, DATA, DATA + 64 };
    OK(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &u));
    OK(uc_mem_map(u, 0, 0x200000, UC_PROT_ALL));
    OK(uc_mem_map(u, PLANE, (bytes + 0xffffu) & ~0xffffu, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_map(u, WORK, (STK_WORK_BYTES + 0xffffu) & ~0xffffu, UC_PROT_READ | UC_PROT_WRITE));
    OK(uc_mem_write(u, CODE, code, n));
    for (uint32_t i = 0; i < 3; ++i) OK(uc_mem_write(u, STUBS + 4 * i, &stub, 4));
    OK(uc_mem_write(u, DATA, host, sizeof host));
    OK(uc_mem_write(u, STACK, more, sizeof more));
    OK(uc_mem_write(u, PLANE, data[0], bytes));
    OK(uc_hook_add(u, &h1, UC_HOOK_BLOCK, (void *)on_block, 0, 1, 0));
    OK(uc_hook_add(u, &h2, UC_HOOK_CODE, (void *)on_stub, 0, STUBS, STUBS + 11));
    const uint32_t regs[6] = { mode, frames, 1, PLANE, STACK, STUBS + 64 };
    for (int i = 0; i < 4; ++i) OK(uc_reg_write(u, UC_ARM_REG_R0 + i, &regs[i]));
    OK(uc_reg_write(u, UC_ARM_REG_SP, &regs[4]));
    OK(uc_reg_write(u, UC_ARM_REG_LR, &regs[5]));
    instructions = 0;
    OK(uc_emu_start(u, entry, STUBS + 64, 0, 0));
    uint32_t result;
    OK(uc_reg_read(u, UC_ARM_REG_R0, &result));
    uint16_t *got = malloc(bytes);
    StkReport told;
    assert(got && result == STK_OK);
    OK(uc_mem_read(u, PLANE, got, bytes));
    OK(uc_mem_read(u, WORK, &told, sizeof told));
    assert(!memcmp(got, plane, bytes) && !memcmp(&told, &report, sizeof told));
    printf("ARM: same %u samples and report as the host, %.1f instructions per sample of the picture and frame\n",
           rows * W, (double)instructions / rows / PIC / frames);
    free(got);
    uc_close(u);
}
/* arm_stk_modes IMAGE ENTRY PAIR FOCUS [rows] */
int main(int argc, char **argv) {
    assert(argc >= 5);
    const uint32_t entry = (uint32_t)strtoul(argv[2], 0, 0), height = argc > 5 ? (uint32_t)atoi(argv[5]) : 965;
    tables();
    pair(16, height, 5); arm(argv[1], entry, (uint32_t)strtoul(argv[3], 0, 0), 3);
    pair(14, height, 0); arm(argv[1], entry, (uint32_t)strtoul(argv[3], 0, 0), 3);
    focus(4, height, 0); arm(argv[1], entry, (uint32_t)strtoul(argv[4], 0, 0), 4);
    puts("PASS stack modes as ARM code");
    return 0;
}
