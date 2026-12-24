/* SPDX-License-Identifier: GPL-2.0-only
 * What does stock's last Clarity step do to a pixel? Test twins only (--clarity-probe).
 *
 * Stage 102 mixes the photo with its blur on the signal processor and takes 2.5 of the 3.8 s. Its program
 * cannot be read. So for one photo, and only after the Mac has armed it, small pieces of the photo, the blur and
 * the result are copied into our own record once stock's step is done. The Mac finds the rule from them.
 *
 * Picture memory is only read. It is this photo's own: blocks 10, 21 and 20 and the table's block, held by stock
 * until this call returns. Stock's step runs first, once, with its own arguments, so the photo is an ordinary one. */
#include "pro_clarity_probe.h"
#include "pro_memory.h"

/* Code and record in one place behind everything else, so the rest of the twin keeps every byte and address. */
#define LAST_CODE __attribute__((section(".pro_clarity_probe"), noinline))
#define LAST_DATA __attribute__((section(".pro_clarity_probe_data"), aligned(64)))
LAST_DATA ProClarityProbe g_pro_clarity_probe = { .magic = PRO_CLP_MAGIC, .bytes = sizeof(ProClarityProbe) };
#define P g_pro_clarity_probe

#define CLP_STOCK(f, a, b, o, t) ((uint32_t (*)(void *, const uint32_t *, const uint32_t *, const uint32_t *, uint32_t))(uintptr_t)0x022BA47Cu)(f, a, b, o, t)
extern uint64_t gfx_pro_hil_hw_now_us(void);
#define CLP_NOW() ((uint32_t)gfx_pro_hil_hw_now_us())

enum { BLOCK = 1u << 24, STOCK_OWNER = 21 };

/* `words` words at pa + at, which must lie in one 16 MB block. */
LAST_CODE static uint32_t copy_out(uint64_t pa, uint32_t at, uint32_t *to, uint32_t words) {
    const uint32_t in = at & (BLOCK - 1u);
    ProMemBlock b = { pa + (at - in), BLOCK, 0 };
    ProMemWindow w;
    if (in + words * 4u > BLOCK || (at & 3u)) return PRO_CLP_PLACE;
    if (!pro_mem_open(0, &b, BLOCK, STOCK_OWNER, &w)) return PRO_CLP_MAP;
    const volatile uint32_t *v = (const volatile uint32_t *)(uintptr_t)w.va + in / 4u;
    for (uint32_t x = 0; x < words; ++x) to[x] = v[x];
    pro_mem_close(0, &b, BLOCK, &w);
    return PRO_CLP_IDLE;
}

/* Replaces the call at 0x022A1700. */
LAST_CODE uint32_t gfx_pro_clarity_probe(void *frame, const uint32_t *photo, const uint32_t *blur, const uint32_t *out, uint32_t table) {
    if (P.arm != PRO_CLP_ARM) return CLP_STOCK(frame, photo, blur, out, table);
    P.arm = 0;
    P.photos++;
    P.state = PRO_CLP_RUNNING;
    P.sp = (uint32_t)(uintptr_t)__builtin_frame_address(0);
    P.clarity = ((const uint8_t *)frame)[0x5E6A];
    const uint32_t *const d[3] = { photo, blur, out };
    uint32_t state = PRO_CLP_IDLE;
    /* 12288 x 9216, two bytes a pixel, from the start of a 16 MB block, for all three. */
    for (uint32_t i = 0; i < 3; ++i) {
        P.pa[2 * i] = d[i][2]; P.pa[2 * i + 1] = d[i][3];
        P.size[i] = photo[7 + i];
        if (d[i][7] != PRO_CLP_LINE || d[i][8] != PRO_CLP_LINE || d[i][9] != PRO_CLP_LINES || (d[i][2] & (BLOCK - 1u))) state = PRO_CLP_SIZE;
    }
    P.pa[6] = table; P.pa[7] = photo[3];
    const uint32_t start = CLP_NOW();
    const uint32_t ret = CLP_STOCK(frame, photo, blur, out, table);
    const uint32_t back = CLP_NOW();
    P.us = back - start;
    if (!state) state = copy_out((uint64_t)P.pa[7] << 32 | (table & ~(BLOCK - 1u)), table & (BLOCK - 1u), (uint32_t *)(void *)P.table, 64);
    for (uint32_t k = 0; k < PRO_CLP_PIECES && !state; ++k) {
        const uint32_t line = P.piece[k].line, word = P.piece[k].word;
        if (line >= PRO_CLP_LINES || word > PRO_CLP_LINE / 4u - PRO_CLP_WORDS) { state = PRO_CLP_PLACE; break; }
        for (uint32_t i = 0; i < 3 && !state; ++i)
            state = copy_out((uint64_t)P.pa[2 * i + 1] << 32 | P.pa[2 * i], line * PRO_CLP_LINE + word * 4u, P.out[k][i], PRO_CLP_WORDS);
    }
    P.us_after = CLP_NOW() - back;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    P.state = state ? state : PRO_CLP_DONE;
    return ret;
}
