/* SPDX-License-Identifier: GPL-2.0-only
 * See trace_lcdc1.py. Only the guest has a simulated LCDC1 register file. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "../payload/src/pro_mem_guard.h"

enum { SITE = 0x126946c, WRITE32 = 0x5af90, CONTEXT = 0x04010000 };
#define LCDC 0xfffa9000u
#define check(expr) assert((expr) == UC_ERR_OK)
static uc_engine *cpu;
static uint32_t osd, guard, osd_sp, guard_sp, writes, realign, corrected_sp;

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

static uint32_t reg(int id) {
    uint32_t value;
    check(uc_reg_read(cpu, id, &value));
    return value;
}

static void put(uint32_t addr, uint32_t value) {
    check(uc_mem_write(cpu, addr, &value, 4));
}

static uint32_t get(uint32_t addr) {
    uint32_t value;
    check(uc_mem_read(cpu, addr, &value, 4));
    return value;
}

static void entered(uc_engine *uc, uint64_t pc, uint32_t size, void *user) {
    (void)uc; (void)size; (void)user;
    assert(writes == 1);
    if (pc == realign) {
        assert(!corrected_sp && !osd_sp);
        corrected_sp = reg(UC_ARM_REG_R0);
        assert(!(reg(UC_ARM_REG_SP) & 7) && reg(UC_ARM_REG_SP) + 4 == corrected_sp);
    } else if (pc == osd) {
        assert(!osd_sp);
        osd_sp = reg(UC_ARM_REG_SP);
    } else {
        assert(pc == guard && !guard_sp && reg(UC_ARM_REG_R0) == PRO_GUARD_SLOT_LCDC1);
        guard_sp = reg(UC_ARM_REG_SP);
    }
}

static void written(uc_engine *uc, uc_mem_type type, uint64_t addr, int size,
                    int64_t value, void *user) {
    (void)uc; (void)type; (void)user;
    assert(writes < 2 && addr == LCDC + 0x54 + 4*writes && size == 4);
    assert((uint32_t)value == get(CONTEXT + 0x44 + 4*writes));
    ++writes;
}

static void replay(uint32_t sp, int baseline) {
    const unsigned slot = PRO_GUARD_SLOT_LCDC1;
    ProGuardTelem before, after;
    check(uc_mem_read(cpu, PRO_GUARD_TELEM_ADDR, &before, sizeof before));
    osd_sp = guard_sp = writes = corrected_sp = 0;
    check(uc_reg_write(cpu, UC_ARM_REG_SP, &sp));
    for (int i = 4; i <= 11; ++i) {
        uint32_t value = CONTEXT + i - 4;
        check(uc_reg_write(cpu, UC_ARM_REG_R0+i, &value));
    }
    put(sp, 0x13579bdf);
    put(sp+4, 0x2468ace0);
    /* Run the stock argument loads, BL, dispatch, actual OSD and guard, then
     * the next stock argument loads and unmodified write32. */
    uc_err e = uc_emu_start(cpu, SITE-12, SITE+20, 0, 1000000);
    if (e) fprintf(stderr, "Stop at 0x%x, %s\n", reg(UC_ARM_REG_PC), uc_strerror(e));
    check(e);
    assert(reg(UC_ARM_REG_PC) == SITE+20 && reg(UC_ARM_REG_LR) == SITE+20);
    assert(reg(UC_ARM_REG_SP) == sp && get(sp) == 0x13579bdf && get(sp+4) == 0x2468ace0);
    for (int i = 4; i <= 11; ++i) assert(reg(UC_ARM_REG_R0+i) == (uint32_t)(CONTEXT + i - 4));
    assert(writes == 2 && osd_sp == (baseline ? sp : sp & ~7u));
    assert(guard_sp && (guard_sp & 7) == (osd_sp & 7));
    check(uc_mem_read(cpu, PRO_GUARD_TELEM_ADDR, &after, sizeof after));
    assert(after.active_hook_depth == 0 && !after.reject_total);
    assert(after.hook_enter_cnt[slot] == before.hook_enter_cnt[slot]+1);
    unsigned warning = after.stack_warn - before.stack_warn;
    printf("SP 0x%x -> OSD 0x%x -> guard 0x%x -> restored 0x%x, warnings +%u\n",
           sp, osd_sp, guard_sp, reg(UC_ARM_REG_SP), warning);
    assert(warning == (sp < 0x40000 || (baseline && (sp & 4))));
    if (realign) {
        unsigned adjusted = !!(sp & 4);
        assert(!baseline && after.version == 2);
        assert(corrected_sp == (adjusted ? sp : 0));
        assert(after.lcdc1_realign_count == before.lcdc1_realign_count + adjusted);
        assert(after.lcdc1_last_realign_sp == (adjusted ? sp : before.lcdc1_last_realign_sp));
        assert(!after.stack_alignment_mask);
        assert(after.stack_range_mask == (before.stack_range_mask | (warning << slot)));
    }
}

/* Independently exercise the warning masks, including a simultaneous range
 * and alignment failure. Keep these synthetic calls out of the display path. */
static void check_masks(uint32_t leave) {
    ProGuardTelem t;
    const uint32_t sp[] = {0x88dfc, 0x3fffc, 0x88df8};
    const uint32_t slots[] = {PRO_GUARD_SLOT_MENU, PRO_GUARD_SLOT_EYE_AF, PRO_GUARD_SLOT_LCDC1};
    const uint32_t stop = 0x401000;
    for (unsigned i = 0; i < 3; i++) {
        uint32_t start = sp[i], slot = slots[i];
        for (int enter = 1; enter >= 0; --enter) {
            check(uc_reg_write(cpu, UC_ARM_REG_R0, &slot));
            check(uc_reg_write(cpu, UC_ARM_REG_LR, &stop));
            check(uc_reg_write(cpu, UC_ARM_REG_SP, &start));
            check(uc_emu_start(cpu, enter ? guard : leave, stop, 0, 100000));
            assert(reg(UC_ARM_REG_PC) == stop && reg(UC_ARM_REG_SP) == start);
        }
    }
    check(uc_mem_read(cpu, PRO_GUARD_TELEM_ADDR, &t, sizeof t));
    assert(t.stack_alignment_mask == 5 && t.stack_range_mask == 3);
    assert(!t.active_hook_depth && !t.reject_total && t.stack_warn == 4);
    assert(t.lcdc1_realign_count == 3 && t.lcdc1_last_realign_sp == 0x3fffc);
    puts("Verified 3 display corrections, independent alignment and range masks, balanced exits");
}

int main(int argc, char **argv) {
    assert(argc == 10);
    int b = argv[2][0] == 'b', baseline = atoi(argv[3]);
    uint32_t target = strtoul(argv[4], NULL, 0);
    osd = strtoul(argv[5], NULL, 0);
    guard = strtoul(argv[6], NULL, 0);
    realign = strtoul(argv[8], NULL, 0);
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu, 0, 0x5000000, UC_PROT_ALL));
    check(uc_mem_map(cpu, LCDC, 4096, UC_PROT_READ | UC_PROT_WRITE));
    check(uc_mem_map(cpu, 0xfff3c000u, 4096, UC_PROT_READ));
    load(argv[1], SITE-12, 32);
    load(argv[1], WRITE32, 24);
    load(b ? "gfx100s_pro_slot_b.bin" : "gfx100s_pro_slot_a.bin", b ? 0xf80000 : 0xe80000, 0);
    load("gfx100s_pro_trampolines.bin", 0x898000, 0);
    load("gfx100s_pro_dispatch_ab.bin", 0x899000, 0);
    put(0x898ff8, b ? 0x899400 : 0x899000);
    assert(get(SITE) == 0xebb7c6c7 && target >= 0x898000 && target < 0x898800);
    put(SITE, 0xeb000000 | (((target-SITE-8)>>2) & 0xffffff));
    put(CONTEXT+0x44, 0x03000400);
    put(CONTEXT+0x48, 0x00080010);
    put(0x01b08a24, 1); /* Stock menu open so the OSD skips drawing. */
    put(strtoul(argv[7], NULL, 0), 1); /* Already past the first-frame diagnostic. */
    uc_hook h, guard_trace;
    check(uc_hook_add(cpu, &h, UC_HOOK_CODE, entered, NULL, osd, osd));
    check(uc_hook_add(cpu, &guard_trace, UC_HOOK_CODE, entered, NULL, guard, guard));
    if (realign) check(uc_hook_add(cpu, &h, UC_HOOK_CODE, entered, NULL, realign, realign));
    check(uc_hook_add(cpu, &h, UC_HOOK_MEM_WRITE, written, NULL, LCDC+0x54, LCDC+0x5b));
    printf("Slot %s\n", argv[2]);
    replay(0x88df8, baseline);
    replay(0x88dfc, baseline);
    replay(0x88e04, baseline);
    replay(0x88e00, baseline);
    replay(0x3fff8, baseline); /* Low SP must still warn, even when aligned. */
    replay(0x3fffc, baseline);
    if (realign) {
        check(uc_hook_del(cpu, guard_trace));
        check_masks(strtoul(argv[9], NULL, 0));
    }
    check(uc_close(cpu));
    return 0;
}
