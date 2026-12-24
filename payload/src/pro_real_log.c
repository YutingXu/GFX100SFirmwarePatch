/* SPDX-License-Identifier: GPL-2.0-only
 * See pro_real_log.h.
 *
 * Tone curve, from the end of stock's 0x0219B05C: three times 31 points of 14 bits at +0, +62 and +124, ten section
 * sizes at +186. A section is 16 << size steps of the 8192 and a cubic Bezier curve of four points, and it shares its
 * end points with its neighbours. Stock's points, read with the published F-Log formula, say how much light each step
 * stands for. Our end points lie on the profile's curve and the inner ones follow its slope. So no table of the camera
 * is needed here, and both of stock's F-Log variants work. Against its formula OpenLog-12, 14 and Parametric are
 * within 0.5 of 1023, OpenLog-15 within 1.4, ACEScct within 3.4 (tests/test_real_log.c). */
#include "pro_real_log.h"
#include "pro_native_menus.h"

const uint8_t k_pro_real_log_size[10] = { 2, 2, 3, 4, 5, 6, 6, 6, 7, 7 };      /* fine in the shadows */

static float exp2_of(float x) {
    int32_t whole = (int32_t)(x + (x >= 0.0f ? 0.5f : -0.5f));
    if (whole < -100) return 0.0f;
    if (whole > 100) whole = 100;
    float t = (x - (float)whole) * 0.69314718f;             /* at most 0.35 */
    float p = 1.0f + t * (1.0f + t * (0.5f + t * (0.16666667f + t * (0.041666667f + t * (0.0083333333f + t * 0.0013888889f)))));
    union { uint32_t u; float f; } two = { (uint32_t)(whole + 127) << 23 };
    return p * two.f;
}

/* The published F-Log formula, from signal to light. 0.18 is middle grey. */
static float flog_light(float y) {
    float x = y >= 0.100537775f ? (exp2_of((y - 0.790453f) * (3.3219281f / 0.344676f)) - 0.009468f) * (1.0f / 0.555556f)
                                : (y - 0.092864f) * (1.0f / 8.735631f);
    return x > 0.0f ? x : 0.0f;
}

static float file_curve(const ProSdLogProfile *p, float x) {        /* as pro_cinema_log_luts.c reads the same numbers */
    static const float base[3] = { 0.30103f, 1.0f, 0.69314718f };
    if (x < p->cut) return p->gain * x + p->offset;
    return p->c * pro_log_fast_log2f(p->a * x + p->b) * base[p->log_base] + p->d;
}

static float signal(uintptr_t use, float light) {
    if (use < PRO_LOG_COUNT) return pro_log_eval_oetf((ProCinemaLogProfile)use, light);
    float y = file_curve((const ProSdLogProfile *)use, light);
    return y < 0.0f ? 0.0f : y > 1.0f ? 1.0f : y;
}

uint32_t pro_real_log_fits(const ProSdLogProfile *p) {
    const float code = 1.0f / 1023.0f;
    if (!p || !p->valid || p->kind != PRO_LOG_SD_KIND_PARAM || p->log_base > PRO_LOG_BASE_LN) return 0u;
    if (!(p->a > 0.0f && p->c > 0.0f && p->cut >= 0.0f && p->cut <= 0.18f && p->a * p->cut + p->b > 1e-6f)) return 0u;
    if (!(p->a < 1e6f && p->c < 100.0f && p->b < 1e6f && p->d > -100.0f && p->d < 100.0f)) return 0u;
    if (p->cut > 0.0f) {                                    /* the straight part: rising, and no step where it ends */
        float step = file_curve(p, p->cut) - (p->gain * p->cut + p->offset);
        if (!(p->gain > 0.0f && step > -code && step < 4.0f * code)) return 0u;
    }
    float black = file_curve(p, 0.0f), grey = file_curve(p, 0.18f), sky = file_curve(p, 1.8f);
    if (!(black >= 0.0f && grey > black + 0.05f && sky > grey + 0.05f && sky <= 1.0f)) return 0u;
    black = black * 1023.0f - (float)p->black_code_10b;
    grey = grey * 1023.0f - (float)p->mid_grey_10b;
    return black > -2.0f && black < 2.0f && grey > -2.0f && grey < 2.0f;
}

typedef struct { const uint16_t *k; const uint8_t *size; uintptr_t use; } Curve;

static float light_at(const Curve *c, float x) {
    float from = 0.0f;
    uint32_t s = 0u;
    for (; s < 9u && x > from + (float)(16u << c->size[s]); ++s) from += (float)(16u << c->size[s]);
    float u = (x - from) / (float)(16u << c->size[s]), v = 1.0f - u;
    const uint16_t *k = c->k + 3u * s;
    return flog_light((v * v * (v * (float)k[0] + 3.0f * u * (float)k[1]) +
                       u * u * (3.0f * v * (float)k[2] + u * (float)k[3])) * (1.0f / 16383.0f));
}
static float at(const Curve *c, float x) { return signal(c->use, light_at(c, x)) * 16383.0f; }

uint32_t pro_real_log_takes(const uint16_t *flog, const uint8_t *size) {
    Curve c = { flog, size, 0u };
    uint32_t sum = 0u;
    for (uint32_t i = 0u; i < 10u; ++i) {
        if (size[i] > 9u) return 0u;
        sum += 16u << size[i];
    }
    if (sum != 8192u) return 0u;
    for (uint32_t i = 0u; i < 31u; ++i) if (flog[i] > 16383u || (i && flog[i] < flog[i - 1u])) return 0u;
    float top = light_at(&c, 8192.0f);
    return top > 1.0f && top < 16.0f && light_at(&c, 0.0f) < 0.005f;
}

static uint16_t whole(float v, float low, float high) {
    v = v > high ? high : v;
    return (uint16_t)((v < low ? low : v) + 0.5f);
}

void pro_real_log_points(uintptr_t use, const uint16_t *flog, const uint8_t *size, uint16_t *out) {
    Curve c = { flog, size, use };
    float from = 0.0f, b = at(&c, 0.0f);
    out[0] = whole(b, 0.0f, 16383.0f);
    for (uint32_t s = 0u; s < 10u; ++s) {
        float h = (float)(16u << k_pro_real_log_size[s]), to = from + h, e = h * (1.0f / 64.0f);
        float a = b;
        b = at(&c, to);
        if (b < a) b = a;                                   /* a file may drop by less than a code where its straight part ends */
        /* The slope just inside each end, because a curve may have a corner at the other side. A third of h / (2 e) is 32 / 3.
         * Four rising points make a rising curve, so both inner ones stay between the ends and in order. */
        out[3u * s + 1u] = whole(a + (4.0f * at(&c, from + e) - 3.0f * a - at(&c, from + 2.0f * e)) * (32.0f / 3.0f), a, b);
        out[3u * s + 2u] = whole(b - (3.0f * b - 4.0f * at(&c, to - e) + at(&c, to - 2.0f * e)) * (32.0f / 3.0f), (float)out[3u * s + 1u], b);
        out[3u * s + 3u] = whole(b, 0.0f, 16383.0f);
        from = to;
    }
}

void pro_real_log_matrix(const int16_t own[9], int16_t m[9]) {
    int16_t t[9];
    for (uint32_t r = 0u; r < 3u; ++r) {
        int32_t sum = 0;
        for (uint32_t c = 0u; c < 3u; ++c) {
            int32_t v = own[3u * r] * m[c] + own[3u * r + 1u] * m[3u + c] + own[3u * r + 2u] * m[6u + c];
            v = (v + (v >= 0 ? 512 : -512)) / 1024;
            t[3u * r + c] = (int16_t)(v < -4096 ? -4096 : v > 4095 ? 4095 : v);
            sum += v;
        }
        if (sum > 1021 && sum < 1027) t[4u * r] = (int16_t)(t[4u * r] + 1024 - sum);       /* rounding: keep grey exact */
    }
    for (uint32_t i = 0u; i < 9u; ++i) m[i] = t[i];
}

#if defined(__arm__) || defined(PRO_REAL_LOG_SIM)
#ifndef PRO_REAL_LOG_SIM
#define CLIP     (*(const volatile uint32_t *)0x02F3BDECu)  /* the open clip, or 0 or all ones */
#define IN_MOVIE (*(const volatile uint32_t *)0x01CBF518u & 0x04000000u)
#define F_LOG    (fuji_stock_log() == 1u)
/* Service settings 181, 0x218CD and 0x218CE put other curves in F-Log's place. */
#define SERVICE  (((uint32_t (*)(uint32_t))0x0129D568u)(181u) == 1u || ((uint32_t (*)(uint32_t))0x0129D568u)(0x218CDu) == 1u || \
                  ((uint32_t (*)(uint32_t))0x0129D2D8u)(0x218CEu) == 1u)
#endif
extern const ProSdLogProfile *gfx_pro_hwlut_user_log(void);

static uintptr_t chosen(void) {
    uint32_t v = gfx_pro_native_menus_get_val(PRO_MENU_FLOG2_GAMUT);
    if (!pro_real_log_value(v)) return 0u;
    if (v != PRO_LOG_MENU_USER) return (uintptr_t)pro_log_menu_profile(v);
    const ProSdLogProfile *file = gfx_pro_hwlut_user_log();
    return pro_real_log_fits(file) ? (uintptr_t)file : 0u;
}

/* What a clip starts with, it keeps: the profile of the last picture before it. Only a picture outside a clip writes it. */
static uintptr_t s_use;
/* Signal of middle grey in that picture, 0 to 16383, and 0 for F-Log's own. Worked out here once per change of the
 * profile, so that the drawing task (FALSE COLOR, EV ZONES) only reads a number. */
static uint32_t s_grey;
static uint32_t in_clip(void) { uint32_t clip = CLIP; return clip && clip != 0xFFFFFFFFu; }

/* 1 is F-Log. A RAW conversion and an HDR photo use the byte for other things, but never in movie mode. */
uintptr_t pro_real_log_now(const uint8_t *cfg) {
    if (!in_clip()) {
        uintptr_t use = chosen();
        if (use >= PRO_LOG_COUNT || use != __atomic_load_n(&s_use, __ATOMIC_ACQUIRE))      /* a file's place can hold a new one */
            __atomic_store_n(&s_grey, use ? (uint32_t)(signal(use, 0.18f) * 16383.0f) : 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&s_use, use, __ATOMIC_RELEASE);
    }
    return cfg[0x142] == 1u && cfg[0x59] && IN_MOVIE && F_LOG && !SERVICE ? __atomic_load_n(&s_use, __ATOMIC_ACQUIRE) : 0u;
}

/* Both or neither: matrix and curve ask the same question about the same two blocks of stock's. */
static uint32_t takes(uintptr_t use, const uint8_t *ccm, const uint8_t *tone) {
    if (!use || !ccm[0]) return 0u;
    for (uint32_t c = 0u; c < 3u; ++c)
        if (!pro_real_log_takes((const uint16_t *)(const void *)(tone + 62u * c), tone + 186u)) return 0u;
    return 1u;
}

void pro_real_log_ccm(uintptr_t use, uint8_t *ccm, const uint8_t *tone) {
    if (use < PRO_LOG_COUNT && takes(use, ccm, tone))       /* a file's curve goes with F-Log's own matrix */
        pro_real_log_matrix(pro_log_get_spec((ProCinemaLogProfile)use)->ccm_q10, (int16_t *)(void *)(ccm + 2u));
}

void pro_real_log_tone(uintptr_t use, const uint8_t *ccm, uint8_t *tone) {
    uint16_t t[31];
    if (!takes(use, ccm, tone)) return;
    for (uint32_t c = 0u; c < 3u; ++c) {
        uint16_t *k = (uint16_t *)(void *)(tone + 62u * c);
        pro_real_log_points(use, k, tone + 186u, t);
        for (uint32_t i = 0u; i < 31u; ++i) k[i] = t[i];
    }
    for (uint32_t i = 0u; i < 10u; ++i) tone[186u + i] = k_pro_real_log_size[i];
}

uint32_t pro_real_log_grey(void) {
    uint32_t grey = IN_MOVIE && F_LOG ? __atomic_load_n(&s_grey, __ATOMIC_ACQUIRE) : 0u;
    return grey ? grey : 7520u;
}
#endif
