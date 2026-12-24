/* SPDX-License-Identifier: GPL-2.0-only
 * Count just the two Core 0 HYB2 stages of a locally built, verified card.
 * Supply the expected stock words between stages, without simulating NOR.
 * This measures guest instructions, not time. See docs/BOOT_SPEED.md.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>

#ifdef NDEBUG
#error "Run with assertions enabled"
#endif

#define check(call) assert((call) == UC_ERR_OK)
static uc_engine *cpu;
static uint32_t steps, uncached, lights[4], nlights;

static void count(uc_engine *uc, uint64_t pc, uint32_t size, void *arg) {
    (void)uc; (void)pc; (void)size; (void)arg;
    ++steps;
    uc_arm_cp_reg control = {.cp = 15, .crn = 1};
    check(uc_reg_read(cpu, UC_ARM_REG_CP_REG, &control));
    uncached += !(control.val & 0x1000);
}

static void led(uc_engine *uc, uc_mem_type type, uint64_t addr, int size,
                int64_t value, void *arg) {
    (void)uc; (void)type; (void)arg;
    assert(addr == 0xfff41380 && size == 4 && nlights < 4);
    lights[nlights++] = (uint32_t)value;
}

/* The counters of a start with --start-marks: timer 7 stands still at a known value. */
static uint64_t timer(uc_engine *uc, uint64_t offset, unsigned size, void *arg) {
    (void)uc; (void)arg;
    assert(offset == 0x348 && size == 4);
    return 0xfffffff0;
}

static void reg(int id, uint32_t value) {
    check(uc_reg_write(cpu, id, &value));
}

static uint32_t word(uint32_t address) {
    uint32_t value;
    check(uc_mem_read(cpu, address, &value, 4));
    return value;
}

static uint32_t stage(uint32_t start, uint32_t end) {
    uc_arm_cp_reg control = {.cp = 15, .crn = 1};
    check(uc_reg_read(cpu, UC_ARM_REG_CP_REG, &control));
    uint64_t initial = control.val;
    steps = 0;
    check(uc_emu_start(cpu, start, end, 0, 30000000));
    uint32_t pc;
    check(uc_reg_read(cpu, UC_ARM_REG_PC, &pc));
    check(uc_reg_read(cpu, UC_ARM_REG_CP_REG, &control));
    assert(pc == end && control.val == initial);
    return steps;
}

static void check_slot(uint32_t base, const char *path) {
    static uint8_t expected[0x80000], actual[0x80000];
    FILE *f = fopen(path, "rb");
    assert(f);
    memset(expected, 0, sizeof expected);
    size_t n = fread(expected, 1, sizeof expected, f);
    assert(n && fgetc(f) == EOF && !ferror(f));
    fclose(f);
    check(uc_mem_read(cpu, base, actual, sizeof actual));
    assert(!memcmp(expected, actual, sizeof actual));
}

int main(int argc, char **argv) {
    if (argc != 4) {
        fprintf(stderr, "Usage: %s ffboot.bin slot_a.bin slot_b.bin\n", argv[0]);
        return 2;
    }
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu, 0, 0x466c000, UC_PROT_ALL));
    check(uc_mem_map(cpu, 0xfff41000, 4096, UC_PROT_READ | UC_PROT_WRITE));
    check(uc_mmio_map(cpu, 0xfff3c000, 4096, timer, NULL, NULL, NULL));
    uc_hook instructions, gpio;
    check(uc_hook_add(cpu, &instructions, UC_HOOK_CODE, count, NULL, 1, 0));
    check(uc_hook_add(cpu, &gpio, UC_HOOK_MEM_WRITE, led, NULL, 0xfff41000, 0xfff41fff));
    static uint8_t image[0x1e0000];
    FILE *f = fopen(argv[1], "rb");
    assert(f);
    size_t n = fread(image, 1, sizeof image, f);
    assert(n >= 0x40060 && fgetc(f) == EOF && !ferror(f));
    fclose(f);
    check(uc_mem_write(cpu, 0, image, n));
    memset(image, 0xa5, 0x80000);
    check(uc_mem_write(cpu, 0xe80000, image, 0x80000));
    check(uc_mem_write(cpu, 0xf80000, image, 0x80000));
    reg(UC_ARM_REG_SP, 0x1e000);
    reg(UC_ARM_REG_LR, 0x158);
    uint32_t early = stage(0x20000, 0x15dc);

    const uint32_t meta = 0x21000;
    for (unsigned off = 0x28; off <= 0x34; off += 12) {
        uint32_t length = word(meta + off + 4);
        assert(length <= 180);
        check(uc_mem_read(cpu, meta + word(meta + off + 8), image, length));
        check(uc_mem_write(cpu, word(meta + off), image, length));
    }
    uint32_t edits = meta + word(meta + 0x40);
    for (uint32_t i = 0; i < word(meta + 0x10); i++) {
        uint32_t offset = edits + i * 12, old = word(offset + 4);
        check(uc_mem_write(cpu, word(offset), &old, 4));
    }
    reg(UC_ARM_REG_R3, 0x57950);
    uint32_t late = stage(0x20400, 0x57950);
    assert(word(0x206fc) == 1);
    if (word(0x104fc) == 0x314d5442) {
        for (uint32_t a = 0x104fc + 32; a < 0x104fc + 44; a += 4) assert(word(a) == 0xfffffff0);
        assert(!word(0x104fc + 44));
        printf("start marks in place\n");
    }
    check_slot(0xe80000, argv[2]);
    check_slot(0xf80000, argv[3]);
    const uint32_t trace[] = {0x80000, 0x80008, 0x80000, 0x80008};
    assert(!nlights || (nlights == 4 && !memcmp(trace, lights, sizeof trace)));
    printf("HYB2 stage %u, verify/apply %u, total %u instructions, %u LED edges\n",
           early, late, early + late, nlights);
    printf("%u of them with the instruction cache off\n", uncached);
    check(uc_close(cpu));
    return 0;
}
