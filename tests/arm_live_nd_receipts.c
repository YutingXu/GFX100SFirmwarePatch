/* SPDX-License-Identifier: GPL-2.0-only
 * Execute ordinary ND selections and Playback actions without any capture
 * provider, stock task, DMA, card reader, RAW image or scratch allocation. */
#define main unused_live_nd_main
#include "arm_live_nd.c"
#undef main
#include "../payload/src/pro_trial.h"

int main(int argc, char **argv) {
    assert(argc == 11);
    const int b = argv[1][0] == 'b';
    /* Reuse the generic guest's address table. This run supplies neither
     * a producer binder nor a publish callback. */
    enum { ARM_ND = PUBLISH };
    const int ids[] = {INIT, MENU, VALUE, WORDS, STATE, TRACE, ARM_ND};
    for (unsigned i = 0; i < sizeof ids / sizeof *ids; ++i)
        sym[ids[i]] = strtoul(argv[2+i], NULL, 0);
    const unsigned records = strtoul(argv[9], NULL, 0);
    const unsigned job = strtoul(argv[10], NULL, 0);
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    /* A missing stock service or framebuffer access faults the guest. */
    unsigned base = b ? 0xf80000 : 0xe80000;
    check(uc_mem_map(cpu, base, 0x80000, UC_PROT_ALL));
    check(uc_mem_map(cpu, 0x860000, 0x40000, UC_PROT_READ | UC_PROT_WRITE));
    check(uc_mem_map(cpu, SP-0x4000, 0x4000, UC_PROT_READ | UC_PROT_WRITE));
    check(uc_mem_map(cpu, END, 0x1000, UC_PROT_EXEC));
    load(b ? "gfx100s_pro_slot_b.bin" : "gfx100s_pro_slot_a.bin", base, 0);
    load("gfx100s_pro_shared_state.bin", 0x89a000, 0);
    call(INIT, 0, 0, 0);
    assert(!get(sym[TRACE]) && !get(job));
    /* The eight commands include the six ND strengths, DGO and GND. */
    assert(call(MENU, TRIAL_FIRST+TRIAL_RAW, 9, 0));
    ProTrialRecord r;
    check(uc_mem_read(cpu, records+TRIAL_RAW*sizeof r, &r, sizeof r));
    assert(r.sequence && !(r.sequence & 1) && r.group == TRIAL_RAW && r.version == 4);
    assert(r.tested == 255 && r.passed == 255 && r.last == 9 && r.result == 1);
    assert(!get(sym[TRACE]) && !get(job));
    assert(fwrite(r.detail, sizeof r.detail, 1, stdout) == 1);
    for (unsigned opt = 1; opt <= 6; ++opt) {
        unsigned target = 1u << opt;
        assert(!call(ARM_ND, target, 0, 0));
        snapshot();
        assert(trace.result == PRO_ND_NO_PRODUCER && trace.target == target);
        assert(!trace.accepted && !trace.sequence_id && !trace.releases);
        assert(!counters.armed && !counters.mode && !get(job));
        uint32_t bytes = 4 * call(WORDS, 23616, 8754, target);
        assert(fwrite(&bytes, sizeof bytes, 1, stdout) == 1);
        assert(fwrite(&trace, sizeof trace, 1, stdout) == 1);
    }
    check(uc_close(cpu));
    return 0;
}
