// SPDX-License-Identifier: GPL-2.0-only
// Run each synthetic test in an independent, zero-initialized address space.
#include <stdio.h>
#include <stdlib.h>
#include <unicorn/unicorn.h>
#include "task_state.h"

enum { BASE = 0x100000, SIZE = 0x800000, STOP = BASE + SIZE - 4 };
static unsigned char image[SIZE];

static void check(uc_err err) {
    if (err) {
        fprintf(stderr, "%s\n", uc_strerror(err));
        exit(2);
    }
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    FILE *file = fopen(argv[1], "rb");
    if (!file) return 2;
    size_t size = fread(image, 1, SIZE, file);
    if (!size || !feof(file)) return 2;
    fclose(file);
    int failures = 0;
    for (int i = 2; i < argc; i++) {
        unsigned entry, id;
        if (sscanf(argv[i], "%u=%x", &id, &entry) != 2) return 2;
        uc_engine *uc;
        check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc));
        check(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A7));
        check(uc_mem_map(uc, BASE, SIZE, UC_PROT_ALL));
        check(uc_mem_write(uc, BASE, image, size));
        unsigned access = 0xf00000, fpu = 1u << 30, sp = STOP - 12, lr = STOP;
        check(uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &access));
        check(uc_reg_write(uc, UC_ARM_REG_FPEXC, &fpu));
        check(uc_reg_write(uc, UC_ARM_REG_SP, &sp));
        check(uc_reg_write(uc, UC_ARM_REG_LR, &lr));
        uc_err status = uc_emu_start(uc, entry, STOP, 0, 50000000);
        unsigned pc, line;
        check(uc_reg_read(uc, UC_ARM_REG_PC, &pc));
        check(uc_reg_read(uc, UC_ARM_REG_R0, &line));
        printf("research %u ", id);
        if (status || pc != STOP || line) {
            printf("FAIL pc=%x r0/check line=%u %s\n", pc, line, uc_strerror(status));
            failures++;
        } else puts("PASS");
        check(uc_close(uc));
    }
    return failures != 0;
}
