/* SPDX-License-Identifier: GPL-2.0-only
 * Autofocus options wired to the stock 2.13 call sites. With an option at 0
 * each function returns exactly what the stock call returns. */
#include "pro_af_options.h"
#include "pro_eye_retry.h"

/* Filled by the packer: one child table per option. */
#ifdef __arm__
__attribute__((used, section(".pro_menu_tables"), aligned(8)))
uint8_t g_pro_af_tables[AFOPT_COUNT][AFOPT_TABLE_BYTES];
#endif

#ifdef GFX_HOST_BUILD
uint32_t stock_param(uint32_t key);
int stock_eye_pair(const uint8_t *, const uint8_t *, uint32_t, uint32_t, uint16_t *);
uint32_t stock_eye_pick(uint32_t, uint32_t, const uint8_t *, const uint16_t *, uint32_t, uint32_t);
#else
#define stock_param    ((uint32_t (*)(uint32_t))0x0129D568u)
#define stock_eye_pair ((int (*)(const uint8_t *, const uint8_t *, uint32_t, uint32_t, uint16_t *))0x025A7A4Cu)
#define stock_eye_pick ((uint32_t (*)(uint32_t, uint32_t, const uint8_t *, const uint16_t *, uint32_t, uint32_t))0x025A35F8u)
#endif

/* Read over USB after a test, never by the camera. */
uint32_t g_pro_af_uses[AFCNT_COUNT];

/* 0x0242A1FC: number of phase samples AF-S needs before it moves the lens. */
uint32_t gfx_af_sweep_samples(uint32_t key) {
    uint32_t stock = stock_param(key), choice = pro_af_option(AFOPT_SWEEP);
    uint32_t limit = choice == 1 ? 4 : choice == 2 ? 3 : stock;
    uint32_t used = stock > limit ? limit : stock;
    g_pro_af_uses[AFCNT_SWEEP]++; g_pro_af_uses[AFCNT_SWEEP_LIMITED] += used != stock;
    g_pro_af_uses[AFCNT_SWEEP_STOCK] = stock; g_pro_af_uses[AFCNT_SWEEP_USED] = used;
    return used;
}

/* 0x025A8E38: second search for one missing eye. */
int gfx_af_eye_pair(const uint8_t *face, const uint8_t *image, uint32_t w, uint32_t h, uint16_t *points) {
    return (pro_af_option(AFOPT_EYE_RETRY) == 1 ? gfx_eye_pair_retry : stock_eye_pair)(face, image, w, h, points);
}

static uint32_t picked(uint32_t eye, uint32_t stock) {
    g_pro_af_uses[AFCNT_EYE_CHOSEN]++; g_pro_af_uses[AFCNT_EYE_OTHER] += eye != stock;
    return g_pro_af_uses[AFCNT_EYE_LAST] = eye;
}

/* 0x025A8A78: automatic eye choice. Stock takes the eye nearest the frame centre.
 * A turned head moves the far eye towards the edge of the face box, so the eye
 * closest to the box centre is the near one. Needs both eyes, a front face and EYE AUTO. */
uint32_t gfx_af_eye_pick(uint32_t w, uint32_t h, const uint8_t *face, const uint16_t *p,
                         uint32_t setting, uint32_t previous) {
    uint32_t stock = stock_eye_pick(w, h, face, p, setting, previous);
    uint32_t choice = pro_af_option(AFOPT_EYE_CHOICE);
    g_pro_af_uses[AFCNT_EYE]++; g_pro_af_uses[AFCNT_EYE_LAST] = stock;
    if ((choice != 1 && choice != 2) || setting != 3 || stock < 1 || stock > 2 || !face || !p ||
        face[16] || !(p[0] | p[1]) || !(p[2] | p[3])) return stock;
    const int16_t *f = (const int16_t *)(const void *)face;
    int32_t fw = ((const uint16_t *)f)[5], fh = ((const uint16_t *)f)[6];
    int32_t ex = p[2] - p[0], ey = p[3] - p[1];            /* eye 1 to eye 2 */
    if (!fw || !fh || fw > 8192 || fh > 8192 || ex*ex + ey*ey == 0) return stock;
    /* Midpoint of the eyes relative to the box centre, along the eye line, doubled. */
    int32_t mx = p[0] + p[2] - 2*f[0] - fw, my = p[1] + p[3] - 2*f[1] - fh;
    int64_t along = (int64_t)mx*ex + (int64_t)my*ey;
    /* Under 4 % of the face width the head is square on. Keep the last choice there. */
    int64_t margin = (int64_t)(fw/12) * ((ex < 0 ? -ex : ex) + (ey < 0 ? -ey : ey));
    if (along > -margin && along < margin) return picked(previous == 1 || previous == 2 ? previous : stock, stock);
    uint32_t near = along > 0 ? 1 : 2;   /* midpoint shifted towards eye 2: eye 1 is nearer the centre */
    return picked(choice == 1 ? near : 3 - near, stock);
}

/* 0x0255C010: how far ahead AF-C predicts, in milliseconds from the last measurement.
 * Stock: max(period, age + lens travel + delay). The rule in later Fujifilm bodies:
 * the time between the last two measurements rounded up to whole periods. */
static struct { uint32_t ctx, last, step; } s_seen[4];
uint32_t g_pro_af_horizon[4];   /* calls, native, used, step */

__attribute__((used)) uint32_t gfx_af_horizon(uint32_t period, uint32_t sum, uint32_t ctx, uint32_t ref) {
    uint32_t native = period > sum ? period : sum, use = native;
    if (pro_af_option(AFOPT_PREDICT) != 1) return native;
    uint32_t selector = ((const uint8_t *)(uintptr_t)ctx)[4], k = (ctx >> 4 ^ ctx >> 12) & 3;
    if ((selector != 1 && selector != 3) || !period || period > 1000 || sum > 5000) return native;
    if (s_seen[k].ctx != ctx) {
        s_seen[k].ctx = ctx; s_seen[k].last = ref; s_seen[k].step = 0;
        return native;                                /* first sight: no history yet */
    }
    if (ref != s_seen[k].last) {
        uint32_t step = ref - s_seen[k].last;
        s_seen[k].last = ref;
        s_seen[k].step = step <= 1000 ? step : 0;     /* a pause or a clock jump clears it */
    }
    uint32_t step = s_seen[k].step;
    if (step) {
        use = step <= period ? period : ((step - 1)/period + 1)*period;
        if (use > native) use = native;               /* never further ahead than stock */
    }
    g_pro_af_horizon[0]++; g_pro_af_horizon[1] = native;
    g_pro_af_horizon[2] = use; g_pro_af_horizon[3] = step;
    return use;
}

#if defined(__arm__)
/* r2 = period, r3 = age + travel + delay, r4 = context, [r11-0xAC] = measurement time.
 * Replaces cmp/movhs/movlo, result in r8. The caller keeps live values in the
 * floating point registers, and gfx_af_horizon uses only integer registers. */
__attribute__((naked)) void gfx_pro_tramp_af_horizon(void) {
    __asm__ volatile(
        "push {r0-r3, r12, lr}\n"
        "mov  r0, r2\n"
        "mov  r1, r3\n"
        "mov  r2, r4\n"
        "ldr  r3, [r11, #-0xac]\n"
        "bl   gfx_af_horizon\n"
        "mov  r8, r0\n"
        "pop  {r0-r3, r12, lr}\n"
        "ldr  pc, 1f\n"
        "1: .word 0x0255c01c\n");
}
#endif
