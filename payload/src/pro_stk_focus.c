/* SPDX-License-Identifier: GPL-2.0-only
 * Focus stacking for a series of RAWs in focus order. Integer code, no camera
 * address, no whole frame in memory.
 *
 * Pass 0 measures how sharp each cell of 32 x 32 samples is in every frame and
 * remembers the best one. Cells in which no frame stands out take the frame of
 * their neighbors. The last pass copies each cell from its frame and fades over
 * one cell where two frames meet.
 *
 * Frames are not moved or scaled. The growth of the picture from frame to frame
 * (focus breathing) is measured at the left and right edge and only reported. */
#include "pro_stk_modes.h"

enum { TILE = 32, TW = (STK_FILE_W + TILE - 1) / TILE, TH = (STK_FILE_H + TILE - 1) / TILE,
       CLEAR = 51,                       /* the best is 1.15 times the worst, log2 Q8 */
       PN = 768, PSTEP = 2, PSHIFT = 24, /* edge profiles: pairs of columns, samples, search */
       PROWS = 640 };                    /* above and below the middle of the picture */

typedef struct {
    StkReport report;                    /* first, see pro_stk_modes.h */
    uint32_t width, tw, th, ready;
    uint32_t now, tall;                  /* pass 0: the frame being measured, rows seen of it */
    uint32_t cell[3][TW], col[TW];       /* sharpness of the last three rows of cells, their sum */
    uint16_t best[TW * TH], low[TW * TH]; /* log2 Q8. low is the distance to a clear cell later */
    uint8_t from[TW * TH];               /* the frame of each cell */
    uint8_t line[2][TW];
    uint16_t weight[TW + 1];
    uint32_t edge[2][2][PN];             /* before / now, left / right */
} Focus;

static int32_t begin(void *ctx, const StkInfo *in, uint32_t count, uint32_t option) {
    Focus *f = ctx;
    (void)option;
    (void)in;
    return count < 2u || count > STK_MAX ? pro_stk_refuse(f, PRO_STK_BAD_INPUT) : 0;
}

/* Difference to the neighbors of the same color, in half of the rows. */
static void sharp_row(const uint16_t *p, uint32_t stride, uint32_t width, uint32_t *cell) {
    const uint16_t *up = p - 2u * stride, *down = p + 2u * stride;
    for (uint32_t t = 0; t * TILE < width; ++t) {
        uint32_t x = t ? t * TILE : 2u, end = (t + 1u) * TILE, sum = 0;
        if (end > width - 2u) end = width - 2u;
        for (; x < end; ++x) {
            int32_t c = 2 * p[x], h = c - p[x - 2u] - p[x + 2u], v = c - up[x] - down[x];
            sum += (uint32_t)(h < 0 ? -h : h) + (uint32_t)(v < 0 ? -v : v);
        }
        cell[t] += sum;
    }
}

/* Row y of cells is known once the row below is. Sum over 3 x 3 cells, then compare. */
static void judge(Focus *f, uint32_t y, uint32_t frame, uint32_t rows) {
    uint32_t *col = f->col;
    for (uint32_t x = 0; x < f->tw; ++x) {
        col[x] = f->cell[y % 3u][x];
        if (y) col[x] += f->cell[(y - 1u) % 3u][x];
        if (y + 1u < rows) col[x] += f->cell[(y + 1u) % 3u][x];
    }
    uint16_t *best = f->best + y * f->tw, *low = f->low + y * f->tw;
    uint8_t *from = f->from + y * f->tw;
    for (uint32_t x = 0; x < f->tw; ++x) {
        uint32_t s = col[x] + (x ? col[x - 1u] : 0u) + (x + 1u < f->tw ? col[x + 1u] : 0u);
        s = pro_stk_log2_q8(s);
        if (!frame || s > best[x]) { best[x] = (uint16_t)s; from[x] = (uint8_t)frame; }
        if (!frame || s < low[x]) low[x] = (uint16_t)s;
    }
}

/* Shift of one profile against the other in 1/16 samples, 0x7fffffff when unclear. */
static int32_t shift_q4(const uint32_t *a, const uint32_t *b) {
    uint64_t sa = 0, sb = 0, sum[2 * PSHIFT + 1], best = ~0ull, all = 0;
    int32_t at = 0;
    for (uint32_t i = 0; i < PN; ++i) { sa += a[i] >> 8; sb += b[i] >> 8; }
    const int32_t ma = (int32_t)((uint32_t)sa / PN), mb = (int32_t)((uint32_t)sb / PN);
    for (int32_t s = -PSHIFT; s <= PSHIFT; ++s) {
        uint64_t d = 0;
        for (int32_t i = PSHIFT; i < PN - PSHIFT; ++i) {
            int32_t v = (int32_t)(a[i] >> 8) - ma - (int32_t)(b[i + s] >> 8) + mb;
            d += (uint64_t)((int64_t)v * v);
        }
        sum[s + PSHIFT] = d;
        all += d >> 6;
        if (d < best) { best = d; at = s; }
    }
    if (at == -PSHIFT || at == PSHIFT || best > all) return 0x7fffffff;   /* no clear minimum */
    uint64_t l = sum[at + PSHIFT - 1] - best, r = sum[at + PSHIFT + 1] - best;
    while ((l | r) >> 24) { l >>= 1; r >>= 1; }
    int32_t part = l + r ? ((int32_t)l - (int32_t)r) * 8 / (int32_t)(l + r) : 0;
    return (at * 16 + part) * PSTEP;
}

static void breathing(Focus *f, uint32_t frame) {
    if (frame) {
        int32_t l = shift_q4(f->edge[0][0], f->edge[1][0]), r = shift_q4(f->edge[0][1], f->edge[1][1]);
        if (l != 0x7fffffff && r != 0x7fffffff) {
            f->report.breath_q4 += (r - l) / 2;
            f->report.drift_q4 += (r + l) / 2;
            ++f->report.steps;
        }
    }
    for (uint32_t e = 0; e < 2u; ++e) for (uint32_t i = 0; i < PN; ++i) {
        f->edge[0][e][i] = f->edge[1][e][i];
        f->edge[1][e][i] = 0;
    }
}

static void measure(Focus *f, const StkStrip *s) {
    const uint16_t *p = s->raw;
    for (uint32_t row = 0; row < s->rows; ++row, p += s->stride) {
        const uint32_t y = s->y + row, t = y / TILE;
        if (y % TILE == 0) for (uint32_t x = 0; x < f->tw; ++x) f->cell[t % 3u][x] = 0;
        /* Rows 2, 3, 6, 7 ... of a cell. Both neighbors are then in the same strip. */
        if (y & 2u && y % TILE < TILE - 2u && row + 2u < s->rows + s->below) sharp_row(p, s->stride, s->width, f->cell[t % 3u]);
        if (y + PROWS >= s->height / 2u && y < s->height / 2u + PROWS) {
            const uint16_t *l = p + 256, *r = p + f->width - 256u - PN * PSTEP;
            for (uint32_t i = 0; i < PN; ++i) {
                f->edge[1][0][i] += (uint32_t)l[2u * i] + l[2u * i + 1u];
                f->edge[1][1][i] += (uint32_t)r[2u * i] + r[2u * i + 1u];
            }
        }
        if (y % TILE == TILE - 1u && t) judge(f, t - 1u, s->frame, TH);
    }
    f->tall = s->y + s->rows;
}

/* The picture may end anywhere, so its last cells are judged when the next frame
 * or the last pass begins. */
static void close_frame(Focus *f) {
    const uint32_t frame = f->now, rows = (f->tall + TILE - 1u) / TILE;
    if (!rows) return;
    if (f->tall % TILE && rows > 1u) judge(f, rows - 2u, frame, rows);
    judge(f, rows - 1u, frame, rows);
    f->th = rows;
    breathing(f, frame);
}

/* Cells without a clear frame take the one of the nearest clear cell. Then one odd cell
 * among nine is replaced by the middle one, which works because frames are in focus order. */
static int32_t settle(Focus *f) {
    const uint32_t w = f->tw, h = f->th, n = w * h;
    uint16_t *far = f->low;
    uint8_t *from = f->from;
    f->report.cells = n;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t clear = f->best[i] - f->low[i] >= CLEAR;
        far[i] = clear ? 0u : 0xfff0u;
        f->report.clear += clear;
    }
    if (f->report.clear < n / 200u + 1u) return PRO_STK_NO_FOCUS;
    for (uint32_t pass = 0; pass < 2u; ++pass)
        for (uint32_t k = 0; k < n; ++k) {
            const uint32_t i = pass ? n - 1u - k : k, x = i % w;
            const int32_t s = pass ? 1 : -1;                     /* neighbors already visited */
            const int32_t near[4] = { s, s * (int32_t)w, s * ((int32_t)w + 1), s * ((int32_t)w - 1) };
            for (uint32_t j = 0; j < 4u; ++j) {
                int32_t at = (int32_t)i + near[j];
                if (at < 0 || at >= (int32_t)n) continue;
                uint32_t ax = (uint32_t)at % w;
                if ((ax > x ? ax - x : x - ax) > 1u) continue;   /* around the edge */
                uint32_t d = far[at] + (j < 2u ? 2u : 3u);
                if (d < far[i]) { far[i] = (uint16_t)d; from[i] = from[at]; }
            }
        }
    uint8_t *above = f->line[0], *here = f->line[1];
    for (uint32_t x = 0; x < w; ++x) above[x] = from[x];
    for (uint32_t y = 1; y + 1u < h; ++y) {
        uint8_t *row = from + y * w;
        for (uint32_t x = 0; x < w; ++x) here[x] = row[x];
        for (uint32_t x = 1; x + 1u < w; ++x) {
            uint8_t v[9];
            uint32_t m = 0;
            for (uint32_t u = x - 1u; u <= x + 1u; ++u) { v[m++] = above[u]; v[m++] = here[u]; v[m++] = row[u + w]; }
            for (uint32_t a = 0; a < 5u; ++a) for (uint32_t b = a + 1u; b < 9u; ++b)
                if (v[b] < v[a]) { uint8_t t = v[a]; v[a] = v[b]; v[b] = t; }
            row[x] = v[4];
        }
        uint8_t *t = above; above = here; here = t;
    }
    uint64_t seen = 0;
    for (uint32_t i = 0; i < n; ++i) seen |= 1ull << from[i];
    for (; seen; seen &= seen - 1u) ++f->report.used;
    f->ready = 1;
    return 0;
}

/* The cells above and below picture row y, by their centers, and the weight of the lower. */
static uint32_t between(const Focus *f, uint32_t y, uint32_t *up, uint32_t *low) {
    if (y < TILE / 2) { *up = *low = 0; return 0; }
    y -= TILE / 2;
    *up = y / TILE;
    *low = *up + 1u < f->th ? *up + 1u : *up;
    return y % TILE;
}
static uint32_t needed(const Focus *f, uint32_t y, uint32_t rows, uint32_t frame) {
    uint32_t first, last, unused;
    (void)between(f, y, &first, &unused);
    (void)between(f, y + rows - 1u, &unused, &last);
    if (first >= f->th) return 0;
    for (const uint8_t *p = f->from + first * f->tw, *end = f->from + (last < f->th ? last + 1u : f->th) * f->tw; p < end; ++p)
        if (*p == frame) return 1;
    return 0;
}

/* The weights of all frames add up to 1024 at every sample. */
static void add_row(Focus *f, uint32_t y, uint32_t frame, const uint16_t *raw, uint32_t *sum) {
    uint32_t up, low, k = between(f, y, &up, &low);
    const uint8_t *a = f->from + up * f->tw, *b = f->from + low * f->tw;
    for (uint32_t t = 0; t < f->tw; ++t) f->weight[t] = (uint16_t)((a[t] == frame ? TILE - k : 0u) + (b[t] == frame ? k : 0u));
    f->weight[f->tw] = f->weight[f->tw - 1u];
    for (uint32_t x = 0; x < f->width;) {
        uint32_t t = x < TILE / 2 ? 0u : (x - TILE / 2) / TILE, i = x < TILE / 2 ? 0u : (x - TILE / 2) % TILE;
        uint32_t p = f->weight[t], q = x < TILE / 2 ? p : f->weight[t + 1u];
        uint32_t end = x < TILE / 2 ? TILE / 2 : x + TILE - i;
        if (end > f->width) end = f->width;
        if (!(p | q)) x = end;
        else if (p + q == 2u * TILE) for (; x < end; ++x) sum[x] += (uint32_t)raw[x] << 10;
        else {
            uint32_t w = p * (TILE - i) + q * i;
            for (; x < end; ++x, w += q - p) sum[x] += raw[x] * w;
        }
    }
}

static int32_t strip(void *ctx, uint32_t pass, const StkStrip *s) {
    Focus *f = ctx;
    if (s->width > STK_FILE_W || s->width < 4u * PN || s->height > STK_FILE_H || s->y % TILE || (f->width && f->width != s->width))
        return pro_stk_refuse(f, PRO_STK_BAD_INPUT);
    f->width = s->width;
    f->tw = (s->width + TILE - 1u) / TILE;
    if (!pass) {
        if (s->frame != f->now) { close_frame(f); f->now = s->frame; }
        measure(f, s);
        return 0;
    }
    if (!f->ready) {
        close_frame(f);
        int32_t r = settle(f);
        if (r) return pro_stk_refuse(f, r);
    }
    if (!s->frame) for (uint32_t i = 0; i < s->rows * s->stride; ++i) s->sum[i] = 0;
    if (needed(f, s->y, s->rows, s->frame))
        for (uint32_t row = 0; row < s->rows; ++row)
            add_row(f, s->y + row, s->frame, s->raw + row * s->stride, s->sum + row * s->stride);
    return 0;
}
static int32_t finish(void *ctx, uint32_t pass, const StkStrip *s) {
    (void)ctx; (void)pass;
    for (uint32_t row = 0; row < s->rows; ++row) {
        const uint32_t *in = s->sum + row * s->stride;
        uint16_t *out = s->out + row * s->stride;
        for (uint32_t x = 0; x < s->width; ++x) out[x] = (uint16_t)((in[x] + 512u) >> 10);
    }
    return 0;
}
static int32_t skip(void *ctx, uint32_t y, uint32_t frame) {
    const Focus *f = ctx;
    return f->ready && frame && !needed(f, y, STK_ROWS, frame);
}

const StkMode pro_stk_focus = { 2, sizeof(Focus), begin, strip, finish, skip, 0 };
_Static_assert(sizeof(Focus) <= STK_CTX_BYTES, "focus memory");
