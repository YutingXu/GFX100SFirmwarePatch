/* SPDX-License-Identifier: GPL-2.0-only
 * Merge two differently exposed RAWs of one bracket. Integer code, no camera
 * address, no whole frame in memory.
 *
 * Frame 0 is the darker shot. The result keeps its scale, so its highlights stay.
 * Where the brighter shot is below clipping and nothing moved, both are added up
 * and divided by their total exposure, the best average for photon noise.
 *
 * Lamps flicker, each in its own way. So the ratio of two real shots changes from row to row, with
 * the place and with the color (seen: 26 % from top to bottom, blue 10 % off green). Pass 0
 * measures it for each color in blocks of 32 x 144 samples, and the bright shot is matched to the
 * dark one with that. The result keeps the light of frame 0 everywhere. When the cells of a block
 * do not agree on its ratio, the light changed too fast or the scene moved: no merge.
 * Pass 0 also measures the noise. The last pass merges. */
#include "pro_stk_modes.h"

enum { CELL = 8, FULL = 64, CW = STK_FILE_W / CELL, RBINS = 256, NBINS = 128, PBINS = 128, RSTEP = 512,
       MIN_CELLS = 400, ONE = 1 << 14,
       BLOCK_H = 32, BLOCK_W = 144, BC = BLOCK_W / CELL, BROWS = BLOCK_H / CELL,
       BX = STK_FILE_W / BLOCK_W, BY = (STK_FILE_H + BLOCK_H - 1) / BLOCK_H,
       GAIN_MIN = 4710, GAIN_MAX = 65536 };          /* Q12: 1.15 (0.2 EV) to 16 (4 EV) */

typedef struct {
    StkReport report;                    /* first, see pro_stk_modes.h */
    uint32_t other, white, sat, lo, hi, fade;
    uint32_t tried, peaks[PBINS];        /* brightest sample of each cell, upper half of the scale */
    uint32_t iso[2];
    int32_t ob[2][4];                    /* black of the dark and the bright shot by raster position */
    uint32_t recip[FULL + 1];            /* 2^44 / (64 * 4096 + f * ratio) */
    uint32_t inv;                        /* 2^26 / ratio: bright to dark, Q14 */
    uint32_t na;                         /* movement limit na * n * S + nb * n * n, Q8 */
    uint64_t nb;
    uint32_t rhist[RBINS], nhist[2][NBINS];
    uint32_t blocks, row;                /* blocks in a row, rows of blocks that are complete */
    uint32_t agree;                      /* cells of `tried` with the ratio of their block */
    uint32_t sum[2][BX][4];              /* open row of blocks: light of the dark and the bright shot by color */
    uint32_t cell[BROWS][CW][2];         /* the same by cell, all colors. 0: does not count */
    uint16_t ratio[BY][BX][4];           /* bright to dark against the tags, 0 unknown. After solve() the factor
                                          * that turns the bright shot into the light of the dark one x gain. Q14 */
    uint16_t across[BY][4];              /* the ratio of a whole row of blocks, 0 when there is hardly any light */
    uint8_t trust[BY][BX][4];
    uint16_t pace[BY * BROWS];           /* the same ratio by rows of cells, all colors, 0 when few cells count */
    uint16_t line[3][BX][4];
    uint16_t match[CW][4];               /* the factors at two rows of samples */
    uint8_t mask[3][CW], corner[2][CW + 1];
} Pair;

/* Fractions of any size as mantissa and exponent. Only the exposure tags need it. */
typedef struct { uint32_t m; int32_t e; } Num;
static Num num(uint32_t v) {
    Num r = { v, 0 };
    if (v) { uint32_t s = (uint32_t)__builtin_clz(v); r.m <<= s; r.e = -(int32_t)s; }
    return r;
}
static Num mul(Num a, Num b) {
    uint64_t p = (uint64_t)a.m * b.m;
    Num r = { (uint32_t)(p >> 32), a.e + b.e + 32 };
    if (r.m && !(r.m >> 31)) { r.m = (uint32_t)(p >> 31); --r.e; }
    return r;
}
/* There is no C library to divide 64 bits. */
static uint64_t divide(uint64_t n, uint32_t d) {
    uint64_t q = 0, rem = 0;
    for (int32_t i = 63; i >= 0; --i) {
        rem = rem << 1 | (n >> i & 1u);
        q <<= 1;
        if (rem >= d) { rem -= d; q |= 1u; }
    }
    return q;
}

/* Exposure of a against b in Q12: time * ISO / f-number^2. 0 when a tag is missing. */
static uint32_t brighter(const StkInfo *a, const StkInfo *b) {
    if (!a->shutter[0] || !a->shutter[1] || !b->shutter[0] || !b->shutter[1] || !a->iso || !b->iso) return 0;
    Num x = mul(mul(num(a->shutter[0]), num(b->shutter[1])), num(a->iso));
    Num y = mul(mul(num(b->shutter[0]), num(a->shutter[1])), num(b->iso));
    if (a->aperture[0] && a->aperture[1] && b->aperture[0] && b->aperture[1]) {   /* none with an adapted lens */
        Num fa = mul(num(a->aperture[0]), num(b->aperture[1])), fb = mul(num(b->aperture[0]), num(a->aperture[1]));
        x = mul(x, mul(fb, fb));
        y = mul(y, mul(fa, fa));
    }
    int32_t s = 31 - 12 - (x.e - y.e);
    if (s < 0) return ~0u;
    return s > 40 ? 1u : (uint32_t)(divide((uint64_t)x.m << 31, y.m) >> s);
}

static int32_t begin(void *ctx, const StkInfo *in, uint32_t count, uint32_t option) {
    Pair *c = ctx;
    uint32_t best = 0, dimmer = 0;
    (void)option;
    if (count < 2u || (in[0].bits != 14u && in[0].bits != 16u)) return pro_stk_refuse(c, PRO_STK_BAD_INPUT);
    for (uint32_t i = 1; i < count; ++i) {
        uint32_t r = brighter(&in[i], &in[0]);
        if (!r) return pro_stk_refuse(c, PRO_STK_NO_TAGS);
        if (in[i].bits != in[0].bits) return pro_stk_refuse(c, PRO_STK_BAD_INPUT);
        if (r < 4096u * 4096u / GAIN_MIN) dimmer = 1;
        if (r >= GAIN_MIN && r <= GAIN_MAX + GAIN_MAX / 16u && r > best) { best = r; c->other = i; }
    }
    /* Any darker shot in the series would save more highlights than this one. */
    if (dimmer) return pro_stk_refuse(c, PRO_STK_NOT_DARKEST);
    if (!best) return pro_stk_refuse(c, PRO_STK_NO_PAIR);
    c->sat = c->white = (1u << in[0].bits) - 1u;
    for (uint32_t k = 0; k < 2u; ++k) {
        const StkInfo *f = &in[k ? c->other : 0u];
        for (uint32_t i = 0; i < 4u; ++i) {
            if (!f->black[i] || f->black[i] > c->sat / 8u) return pro_stk_refuse(c, PRO_STK_BAD_INPUT);
            c->ob[k][i] = (int32_t)f->black[i];
        }
        c->iso[k] = f->iso < 50u ? 50u : f->iso > 102400u ? 102400u : f->iso;
    }
    c->report.used = c->other;
    c->report.nominal_q12 = best;
    return 0;
}

/* First guess for the variance of one sample: shot * signal + read. Shot is about
 * 1.25 steps of a 16-bit file per ISO 100, read about 5 steps plus some gain noise.
 * Both are estimates that pass 0 corrects from the picture itself. */
static uint32_t shot_q8(const Pair *c, uint32_t k) {
    uint32_t v = c->iso[k] * 16u / 5u;
    return c->white > 16383u ? v : v / 4u + 1u;
}
static uint32_t read_q4(const Pair *c, uint32_t k) {
    uint32_t i = c->iso[k] / 20u, v = 400u + i * i * 16u / 25u;
    return c->white > 16383u ? v : v / 16u + 2u;      /* + 2: rounding to 14 bits */
}

/* Texture against expected noise in one cell of one shot. */
static void noise_cell(Pair *c, const uint16_t *p, uint32_t stride, uint32_t k, uint32_t signal) {
    uint32_t e = 0;
    for (uint32_t y = 0; y < CELL; ++y, p += stride)
        for (uint32_t x = 0; x < CELL; ++x) {
            int32_t d = 2 * p[x] - p[(int32_t)x - 2] - p[x + 2u];
            e += (uint32_t)(d < 0 ? -d : d);
        }
    /* E = 64 * 0.8 * sqrt(6 * variance), so E^2 = 15729 * variance. signal is 64 samples. */
    uint64_t want = ((uint64_t)shot_q8(c, k) * signal >> 10) + read_q4(c, k);          /* Q4 */
    int32_t t = (int32_t)(pro_stk_log2_q8((uint64_t)e * e) - pro_stk_log2_q8(want * 983u)) / 32 + 32;
    ++c->nhist[k][t < 0 ? 0 : t >= NBINS ? NBINS - 1 : t];
}

/* A row of blocks is complete: its ratios, and how many of its cells agree with them. */
static void close_row(Pair *c) {
    if (c->row >= BY) return;
    for (uint32_t k = 0; k < 4u; ++k) {                          /* dark blocks count here: together they say something */
        uint32_t d = 0, b = 0;
        for (uint32_t x = 0; x < c->blocks; ++x) { d += c->sum[0][x][k] >> 7; b += c->sum[1][x][k] >> 7; }
        const uint32_t t = d >= c->white / 32u && b / 64u < d ? (uint32_t)divide((uint64_t)b << 26, d) / c->report.nominal_q12 : 0u;
        c->across[c->row][k] = (uint16_t)(t < ONE / 2 || t > ONE * 3 / 2 ? 0u : t);
    }
    for (uint32_t x = 0; x < c->blocks; ++x) {
        uint32_t d = 0, b = 0;
        for (uint32_t k = 0; k < 4u; ++k) {
            /* Below 2^27: up to 40 cells of 16 samples. A mean below about a 600th of the scale says nothing. */
            const uint32_t sd = c->sum[0][x][k], sb = c->sum[1][x][k], w = sd / (2u * c->white);
            uint32_t t = 0;
            if (sd >= c->white && sb / 64u < sd) t = (uint32_t)divide((uint64_t)sb << 26, sd) / c->report.nominal_q12;
            if (t < ONE / 2 || t > ONE * 3 / 2) t = 0;
            c->ratio[c->row][x][k] = (uint16_t)t;
            c->trust[c->row][x][k] = (uint8_t)(!t ? 0u : w > 31u ? 32u : w + 1u);
            c->sum[0][x][k] = c->sum[1][x][k] = 0;
            d += sd;
            b += sb;
        }
        c->sum[0][x][0] = b / 64u > d / 64u ? (uint32_t)divide((uint64_t)d << 14, b) : 0u;    /* bright to dark, Q14 */
    }
    for (uint32_t v = 0; v < BROWS; ++v) for (uint32_t u = 0; u < CW; ++u) {
        const uint32_t d = c->cell[v][u][0], b = c->cell[v][u][1], x = u / BC;
        if (!d) continue;
        c->cell[v][u][0] = 0;
        ++c->tried;
        const uint32_t m = c->sum[0][x < c->blocks ? x : c->blocks - 1u][0];
        if (!m) continue;
        const int32_t e = (int32_t)d - (int32_t)((uint64_t)b * m >> 14);
        /* 4 % for the light inside of the block, and three times the noise of the cell. var is that of 64 samples, Q4. */
        const uint32_t vd = ((uint64_t)shot_q8(c, 0) * d >> 4) + 64u * read_q4(c, 0) > 0xffffffffull ? 0xffffffffu
                          : (uint32_t)((uint64_t)shot_q8(c, 0) * d >> 4) + 64u * read_q4(c, 0);
        const uint64_t vb = ((uint64_t)shot_q8(c, 1) * b >> 4) + 64u * read_q4(c, 1);
        const uint64_t var = vd + ((vb * m >> 14) * m >> 14), part = d / 25u;
        if ((uint64_t)((int64_t)e * e) <= part * part + (9u * var >> 4)) ++c->agree;
    }
    for (uint32_t x = 0; x < c->blocks; ++x) c->sum[0][x][0] = 0;
    ++c->row;
}

/* Every other cell, on a grid that moves so no column pattern is favored. */
static void measure(Pair *c, const StkStrip *s) {
    const uint32_t *od = (const uint32_t *)c->ob[0], *ob = (const uint32_t *)c->ob[1];
    const uint32_t span = c->sat - od[0], low = span / 128u * 64u, top = ob[0] + span / 4u * 3u;
    const uint32_t half = c->white > 16383u ? 8u : 6u;                  /* half the scale in PBINS steps */
    c->blocks = s->width / BLOCK_W;                                     /* the last one takes the rest */
    for (uint32_t y = 0; y + CELL <= s->rows; y += CELL) {
        const uint32_t v = (s->y + y) / CELL;
        uint32_t rowd = 0, rowb = 0, count = 0;
        for (uint32_t u = v & 1u; (u + 1u) * CELL <= s->width; u += 2u) {
            const uint16_t *d = s->out + y * s->stride + u * CELL, *b = s->raw + y * s->stride + u * CELL;
            uint32_t sd[4] = { 0, 0, 0, 0 }, sb[4] = { 0, 0, 0, 0 }, peak = 0, alld = 0, allb = 0;
            for (uint32_t w = 0; w < CELL; ++w) {
                const uint16_t *p = d + w * s->stride, *q = b + w * s->stride;
                const uint32_t k = ((s->top + w) & 1u) * 2u;            /* the colors of this row */
                uint32_t d0 = 0, d1 = 0, b0 = 0, b1 = 0;
                for (uint32_t x = 0; x < CELL; x += 2u) {
                    const uint32_t q0 = q[x], q1 = q[x + 1u];
                    d0 += p[x]; d1 += p[x + 1u]; b0 += q0; b1 += q1;
                    if (q0 > peak) peak = q0;
                    if (q1 > peak) peak = q1;
                }
                sd[k] += d0; sd[k + 1u] += d1; sb[k] += b0; sb[k + 1u] += b1;
            }
            if (peak > c->white / 2u) ++c->peaks[(peak - c->white / 2u - 1u) >> half];
            if (peak > top) continue;
            const uint32_t x = u / BC < c->blocks ? u / BC : c->blocks - 1u;
            for (uint32_t k = 0; k < 4u; ++k) {
                sd[k] = sd[k] > 16u * od[k] ? sd[k] - 16u * od[k] : 0u;
                sb[k] = sb[k] > 16u * ob[k] ? sb[k] - 16u * ob[k] : 0u;
                c->sum[0][x][k] += sd[k];
                c->sum[1][x][k] += sb[k];
                alld += sd[k];
                allb += sb[k];
            }
            if (!(v & 1u) && u && (u + 2u) * CELL <= s->width) {
                noise_cell(c, d, s->stride, 0, alld);
                noise_cell(c, b, s->stride, 1, allb);
            }
            if (alld < low || allb < low) continue;
            c->cell[v % BROWS][u][0] = alld;
            c->cell[v % BROWS][u][1] = allb;
            rowd += alld >> 7;
            rowb += allb >> 7;
            ++count;
            /* allb < 2^22, and alld is at least a 128th of the scale. */
            int32_t bin = (int32_t)((allb << 10) / (alld >> 2) * RSTEP / c->report.nominal_q12) - RSTEP + RBINS / 2;
            if (bin >= 0 && bin < RBINS) ++c->rhist[bin];
        }
        const uint32_t t = count >= 64u ? (uint32_t)divide((uint64_t)rowb << 26, rowd) / c->report.nominal_q12 : 0u;
        c->pace[v] = (uint16_t)(t < 2u * ONE ? t : 0u);
        if (v % BROWS == BROWS - 1u) close_row(c);
    }
    if (s->y + s->rows == s->height && s->height / CELL % BROWS) close_row(c);
}

/* A value into its place in a sorted list. */
static void sort_in(uint16_t *v, uint32_t n, uint16_t t) {
    for (; n && v[n - 1u] > t; --n) v[n] = v[n - 1u];
    v[n] = t;
}
/* Each block takes the middle one of the nine ratios around it in its row. A lamp changes the light over a wide
 * part of the row, bit by bit, and this follows. What moved changes a few blocks, or it is an eighth or more off
 * the middle of the whole row. It must not pass for light, so such a block takes the ratio of the row. */
static void only_light(Pair *c, uint32_t y) {
    uint16_t v[BX];
    for (uint32_t x = 0; x < c->blocks; ++x) for (uint32_t k = 0; k < 4u; ++k) c->line[2][x][k] = c->ratio[y][x][k];
    for (uint32_t k = 0; k < 4u; ++k) {
        uint32_t n = 0;
        for (uint32_t x = 0; x < c->blocks; ++x) if (c->trust[y][x][k]) sort_in(v, n++, c->line[2][x][k]);
        if (n < 9u) continue;
        const uint32_t mid = v[n / 2u];
        c->across[y][k] = (uint16_t)mid;
        for (uint32_t x = 0; x < c->blocks; ++x) {
            const uint32_t reach = x < 4u ? x : c->blocks - 1u - x < 4u ? c->blocks - 1u - x : 4u;     /* the same to both sides */
            if (!c->trust[y][x][k]) continue;
            n = 0;
            for (uint32_t u = x - reach; u <= x + reach; ++u) if (c->line[2][u][k]) sort_in(v, n++, c->line[2][u][k]);
            const uint32_t t = ((uint32_t)v[(n - 1u) / 2u] + v[n / 2u]) / 2u;
            if ((t > mid ? t - mid : mid - t) > ONE / 8) c->trust[y][x][k] = 0;
            c->ratio[y][x][k] = (uint16_t)t;
        }
    }
}

/* Average of the ratios with the blocks around, by how much light they had, and then the factors.
 * A block in the dark or in the clipped sky has the ratio of its row: little of it is used. */
static void settle(Pair *c) {
    static const uint8_t bell[3] = { 1, 2, 1 };
    const uint32_t all = (uint32_t)divide((uint64_t)c->report.gain_q12 << 14, c->report.nominal_q12);
    uint32_t last[4] = { all, all, all, all };
    for (uint32_t y = 0; y < c->row; ++y) only_light(c, y);
    for (uint32_t y = 0; y < c->row; ++y) {
        for (uint32_t x = 0; x < c->blocks; ++x) for (uint32_t k = 0; k < 4u; ++k) {
            c->line[y % 2u][x][k] = c->ratio[y][x][k];           /* as measured, for this row and the next */
        }
        for (uint32_t k = 0; k < 4u; ++k) if (c->across[y][k]) last[k] = c->across[y][k];
        for (uint32_t x = 0; x < c->blocks; ++x) for (uint32_t k = 0; k < 4u; ++k) {
            uint32_t sum = last[k], m = 1;                       /* little weight, unless there is nothing else */
            for (uint32_t j = y ? 0u : 1u; j < 3u && y + j <= c->row; ++j) for (uint32_t i = x ? 0u : 1u; i < 3u && x + i <= c->blocks; ++i) {
                const uint32_t w = (uint32_t)bell[i] * bell[j] * c->trust[y + j - 1u][x + i - 1u][k];
                sum += w * (j == 2u ? c->ratio[y + 1u] : c->line[(y + j + 1u) % 2u])[x + i - 1u][k];
                m += w;
            }
            c->ratio[y][x][k] = (uint16_t)(sum / m);
        }
    }
    for (uint32_t y = 0; y < c->row; ++y) for (uint32_t x = 0; x < c->blocks; ++x) for (uint32_t k = 0; k < 4u; ++k) {
        const uint32_t m = (uint32_t)divide((uint64_t)c->report.gain_q12 << 28, c->ratio[y][x][k] * c->report.nominal_q12);
        c->ratio[y][x][k] = (uint16_t)(m > 32767u ? 32767u : m);     /* not higher: merge_row() multiplies it by a sample, in 32 bits with sign */
    }
}
/* The factors at row y of the picture, on straight lines between the middles of the blocks. */
static void match_at(Pair *c, uint32_t y, uint32_t cells) {
    uint32_t a = 0, k = 0, b;
    if (y > BLOCK_H / 2) { a = (y - BLOCK_H / 2) / BLOCK_H; k = (y - BLOCK_H / 2) % BLOCK_H; }
    if (a + 1u >= c->row) { a = c->row - 1u; k = 0; }
    b = k ? a + 1u : a;
    for (uint32_t x = 0; x < c->blocks; ++x) for (uint32_t i = 0; i < 4u; ++i)
        c->line[2][x][i] = (uint16_t)((c->ratio[a][x][i] * (BLOCK_H - k) + c->ratio[b][x][i] * k) / BLOCK_H);
    for (uint32_t n = 0, l = 0, f = 0; n < cells; ++n) {        /* f: half cells from the middle of block l */
        const uint16_t *p = c->line[2][l], *q = c->line[2][l + 1u < c->blocks ? l + 1u : l];
        for (uint32_t i = 0; i < 4u; ++i) c->match[n][i] = (uint16_t)((p[i] * (2u * BC - f) + q[i] * f) / (2u * BC));
        if (2u * n + 2u < BC) continue;
        f = 2u * n + 3u - BC - 2u * BC * l;
        if (f >= 2u * BC) { ++l; f -= 2u * BC; }
        if (l >= c->blocks) { l = c->blocks - 1u; f = 0; }
    }
}

static uint32_t quantile(const uint32_t *h, uint32_t n, uint32_t quarters) {
    uint32_t sum = 0, at = 0, i = 0;
    for (; i < n; ++i) sum += h[i];
    for (i = 0; i + 1u < n && (at += h[i]) * 4u < sum * quarters; ++i) { }
    return i;
}
/* The smooth quarter of the cells shows the noise. Q8, a quarter to eight. */
static uint32_t noise_scale(const uint32_t *h) {
    int32_t t = (int32_t)quantile(h, NBINS, 1) - 32;
    t = (t < -16 ? -16 : t > 24 ? 24 : t) + 16;
    return ((256u + 32u * (uint32_t)(t & 7)) << (t >> 3)) >> 2;
}

/* Where the sensor clips when that is below the end of the scale: many cells pile up at one
 * peak, with few just below and few above. Hot pixels stand above it and do not pile up. */
static uint32_t clip_level(const Pair *c) {
    uint32_t above = 0;
    for (uint32_t i = PBINS - 1u; i > 3u; above += c->peaks[i--]) {
        const uint32_t pile = c->peaks[i] + c->peaks[i - 1u];
        if (pile < 64u || pile < 4u * (c->peaks[i - 2u] + c->peaks[i - 3u]) || pile < 4u * above) continue;
        return i >= PBINS - 2u ? c->white : c->white / 2u + 1u + ((i - 1u) << (c->white > 16383u ? 8 : 6));
    }
    return c->white;
}

/* A lamp changes whole rows. How far these are from the middle of the rows one block above and below, on
 * average, Q14. The blocks can follow up to about 1 %. Seen: 0.2 to 0.4 %. */
static uint32_t unsteady(const Pair *c) {
    uint32_t sum = 0, n = 0;
    for (uint32_t v = BROWS; v + BROWS < BY * BROWS; ++v) {
        const int32_t a = c->pace[v - BROWS], m = c->pace[v], b = c->pace[v + BROWS], e = 2 * m - a - b;
        if (!a || !m || !b) continue;
        sum += (uint32_t)(e < 0 ? -e : e) / 2u;
        ++n;
    }
    return n ? sum / n : 0u;
}

static int32_t solve(Pair *c) {
    uint32_t in = 0, near = 0, sum = 0, mid = quantile(c->rhist, RBINS, 2);
    for (uint32_t i = 0; i < RBINS; ++i) in += c->rhist[i];
    for (uint32_t i = mid > 4u ? mid - 4u : 0u; i <= mid + 4u && i < RBINS; ++i) { near += c->rhist[i]; sum += c->rhist[i] * i; }
    /* The usable cells must have a ratio near the one in the file tags, most of them that of their block. */
    if (in < MIN_CELLS || in * 4u < c->tried || c->agree * 2u < c->tried) return PRO_STK_RATIO;
    if (unsteady(c) > ONE / 100) return PRO_STK_RATIO;
    uint32_t at = (sum * 16u + near / 2u) / near + 8u;                                 /* middle of the bin, Q4 */
    uint32_t gain = (uint32_t)((uint64_t)c->report.nominal_q12 * (at + 16u * (RSTEP - RBINS / 2)) >> 13);
    c->report.gain_q12 = gain;
    if (gain < 4096u + 200u) return PRO_STK_RATIO;

    c->sat = clip_level(c);
    const uint32_t ob = (uint32_t)c->ob[1][0], span = c->sat - ob;
    c->lo = ob + span / 4u * 3u;
    c->hi = ob + span / 16u * 15u;
    c->fade = (FULL << 16) / (c->hi - c->lo);
    for (uint32_t f = 0; f <= FULL; ++f) c->recip[f] = (uint32_t)divide(1ull << 44, FULL * 4096u + f * gain);
    c->inv = (1u << 26) / gain;
    settle(c);

    /* n squares of 2 x 2 samples with the dark sum S. A square differs by noise with the
     * variance 4 * (shot * S / 4n + read). The limit is twice the expected sum of
     * differences, squared: 4 * 0.64 * n^2 * that = 2.56 * shot * n * S + 10.24 * read * n^2. */
    uint32_t n0 = noise_scale(c->nhist[0]), n1 = noise_scale(c->nhist[1]);
    /* One sensor, one law. What is above the lower of the two is texture, not noise. */
    const uint32_t both = n0 < n1 ? n0 : n1;
    uint64_t shot = ((uint64_t)shot_q8(c, 0) * both + ((uint64_t)shot_q8(c, 1) * both * c->inv >> 14)) >> 8;
    uint64_t read = ((uint64_t)read_q4(c, 0) * both + (((uint64_t)read_q4(c, 1) * both * c->inv >> 14) * c->inv >> 14)) >> 8;
    c->na = (uint32_t)(shot * 655u >> 8);
    c->nb = read * 164u;
    c->report.noise_q8[0] = n0;
    c->report.noise_q8[1] = n1;
    return 0;
}

/* 0 where both shots show the same, 64 where they do not. */
static void find_moved(Pair *c, const StkStrip *s, uint32_t y0, uint32_t rows, uint8_t *m) {
    const int32_t od = c->ob[0][0] + c->ob[0][1] + c->ob[0][2] + c->ob[0][3];
    const uint32_t hi = c->hi, stride = s->stride, width = s->width, low = (s->top & 1u) * 2u;     /* the colors of the upper row */
    const uint16_t *d = s->out + y0 * stride, *b = s->raw + y0 * stride;
    match_at(c, s->y + y0 + CELL / 2, width / CELL);
    for (uint32_t x = 0; x < width; x += CELL, ++m) {
        uint32_t e = 0, n = 0, z[4], ob = 8192u;
        for (uint32_t i = 0; i < 4u; ++i) {                      /* bright to dark. Four samples stay below 2^32 */
            z[i] = c->match[x / CELL][i ^ low] * c->inv >> 14;
            if (z[i] > 16383u) z[i] = 16383u;                    /* not higher: 4 samples times this just fit 32 bits */
            ob += (uint32_t)c->ob[1][i ^ low] * z[i];
        }
        const int32_t back = od - (int32_t)(ob >> 14);
        int32_t sum = 0;
        for (uint32_t y = 0; y + 2u <= rows; y += 2u) {
            const uint16_t *p = d + y * stride + x, *q = p + stride, *r = b + y * stride + x, *t = r + stride;
            for (uint32_t u = 0; u < CELL; u += 2u) {
                uint32_t k0 = r[u], k1 = r[u + 1u], k2 = t[u], k3 = t[u + 1u];
                if (k0 >= hi || k1 >= hi || k2 >= hi || k3 >= hi) continue;
                int32_t a = p[u] + p[u + 1u] + q[u] + q[u + 1u];
                int32_t v = a - (int32_t)((k0 * z[0] + k1 * z[1] + k2 * z[2] + k3 * z[3]) >> 14) - back;
                e += (uint32_t)(v < 0 ? -v : v);
                sum += a;
                ++n;
            }
        }
        *m = 0;
        if (!n) continue;                /* all clipped, so frame 0 is taken anyway */
        sum -= (int32_t)n * od;
        uint32_t s = sum > 0 ? (uint32_t)sum : 0u, slack = (s >> 6) + 2u * n;       /* 1.5 % and rounding */
        uint64_t limit = ((uint64_t)c->na * (n * s) >> 8) + (c->nb * (n * n) >> 8) + (uint64_t)slack * slack;
        uint64_t got = (uint64_t)e * e;
        if (got <= limit) continue;
        uint64_t over = got - limit, all = 3u * limit;
        if (over >= all) { *m = FULL; continue; }
        while (all >> 25) { over >>= 1; all >>= 1; }
        *m = (uint8_t)((uint32_t)over * FULL / (uint32_t)all);
    }
}

/* The largest of the four cells around each corner, so a moved cell is left out whole
 * and its neighbors fade. */
static void corners(const uint8_t *a, const uint8_t *b, uint32_t n, uint8_t *out) {
    uint32_t left = 0;
    for (uint32_t i = 0; i <= n; ++i) {
        uint32_t here = i < n ? (a[i] > b[i] ? a[i] : b[i]) : 0u;
        out[i] = (uint8_t)(here > left ? here : left);
        left = here;
    }
}

static inline __attribute__((always_inline)) uint16_t mix(int32_t x, uint32_t recip, int32_t ob, uint32_t white) {
    int32_t v;
#ifdef __arm__
    __asm__("smmulr %0, %1, %2" : "=r"(v) : "r"(x), "r"(recip));
#else
    v = (int32_t)(((int64_t)x * (int32_t)recip + 0x80000000ll) >> 32);
#endif
    v += ob;
#ifdef __arm__
    __asm__("usat %0, #16, %0" : "+r"(v));
#else
    v = v < 0 ? 0 : v;
#endif
    return (uint16_t)((uint32_t)v > white ? white : (uint32_t)v);
}

static void merge_row(const Pair *c, uint16_t *o, const uint16_t *b, const uint16_t *twin, uint32_t n, uint32_t row, uint32_t v) {
    const uint32_t odd = (row & 1u) * 2u, lo = c->lo, hi = c->hi, white = c->white;
    const int32_t d0 = c->ob[0][odd], d1 = c->ob[0][odd + 1u], b0 = c->ob[1][odd], b1 = c->ob[1][odd + 1u];
    const uint16_t (*z)[4] = c->match;
    const uint8_t *up = c->corner[0], *down = c->corner[1];
    for (uint32_t i = 0; i < n; ++i, b += CELL, twin += CELL, o += CELL) {
        const int32_t z0 = z[i][odd], z1 = z[i][odd + 1u];       /* the bright shot x these: the light of the dark one x gain */
        uint32_t p = up[i] * (8u - v) + down[i] * v, q = up[i + 1u] * (8u - v) + down[i + 1u] * v;
        if (p + q == 16u * FULL) continue;                       /* frame 0 as it is */
        uint32_t bright = 0;                                     /* top bit: a sample is above lo */
        for (uint32_t u = 0; u < CELL; ++u) bright |= (lo - b[u]) | (lo - twin[u]);
        if (!(p | q | bright >> 31)) {
            const uint32_t r = c->recip[FULL];
            for (uint32_t u = 0; u < CELL; u += 2u) {
                o[u] = mix((o[u] - d0 + (((b[u] - b0) * z0 + 8192) >> 14)) * FULL, r, d0, white);
                o[u + 1u] = mix((o[u + 1u] - d1 + (((b[u + 1u] - b1) * z1 + 8192) >> 14)) * FULL, r, d1, white);
            }
            continue;
        }
        for (uint32_t u = 0; u < CELL; u += 2u) {
            uint32_t f = FULL - ((p * (7u - u) + q * (u + 1u) + 32u) >> 6), top = b[u];
            if (b[u + 1u] > top) top = b[u + 1u];
            if (twin[u] > top) top = twin[u];
            if (twin[u + 1u] > top) top = twin[u + 1u];
            if (top >= hi) continue;
            if (top > lo) f = f * ((hi - top) * c->fade >> 16) >> 6;
            const uint32_t r = c->recip[f];
            o[u] = mix(FULL * (o[u] - d0) + (int32_t)f * (((b[u] - b0) * z0 + 8192) >> 14), r, d0, white);
            o[u + 1u] = mix(FULL * (o[u + 1u] - d1) + (int32_t)f * (((b[u + 1u] - b1) * z1 + 8192) >> 14), r, d1, white);
        }
    }
}

static void merge(Pair *c, const StkStrip *s) {
    const uint32_t n = s->width / CELL, stride = s->stride;
    uint8_t *prev = c->mask[0], *cur = c->mask[1], *next = c->mask[2];
    uint16_t *out = s->out;
    if (!s->y) for (uint32_t i = 0; i < n; ++i) prev[i] = 0;     /* else the last cells of the strip above */
    find_moved(c, s, 0, s->rows < CELL ? s->rows : CELL, cur);
    for (uint32_t y = 0; y < s->rows; y += CELL) {
        uint32_t end = y + CELL < s->rows ? y + CELL : s->rows, left = s->rows + s->below - end;
        for (uint32_t i = 0; i < n; ++i) { c->report.moved += cur[i] >= FULL / 2; next[i] = 0; }
        c->report.cells += n;
        /* Before this row of cells is written, look at the one below. */
        if (left >= 2u) find_moved(c, s, end, left < CELL ? left : CELL, next);
        corners(prev, cur, n, c->corner[0]);
        corners(cur, next, n, c->corner[1]);
        for (uint32_t row = y; row < end; ++row) {
            const uint16_t *b = s->raw + row * stride;
            if (!(row & 1u)) match_at(c, s->y + row + 1u, n);
            /* The other two colors for the clipping check. A last row takes them from above, a single one has none. */
            const uint16_t *twin = row + 1u < s->rows + s->below && !(row & 1u) ? b + stride : row ? b - stride : b;
            merge_row(c, out + row * stride, b, twin, n, s->y + s->top + row, ((row - y) >> 1) * 2u + 1u);
        }
        uint8_t *t = prev; prev = cur; cur = next; next = t;
    }
    if (prev != c->mask[0]) for (uint32_t i = 0; i < n; ++i) c->mask[0][i] = prev[i];
}

/* The ratio is settled at the first strip of the last pass, before anything is written. */
static int32_t strip(void *ctx, uint32_t pass, const StkStrip *s) {
    Pair *c = ctx;
    if (pass && !c->inv) {                               /* in the first call: no sample has changed yet */
        const int32_t r = solve(c);
        if (r) return pro_stk_refuse(c, r);
    }
    if (s->frame != c->other) return 0;
    if (s->width > STK_FILE_W || s->width & 7u || !s->out || !s->raw) return pro_stk_refuse(c, PRO_STK_BAD_INPUT);
    if (!pass) { measure(c, s); return 0; }
    merge(c, s);
    return 0;
}
static int32_t skip(void *ctx, uint32_t y, uint32_t frame) { (void)y; return frame != ((Pair *)ctx)->other; }

const StkMode pro_stk_pair = { 2, sizeof(Pair), begin, strip, 0, skip, STK_MIXED_EXPOSURE };
_Static_assert(sizeof(Pair) <= STK_CTX_BYTES, "pair memory");
