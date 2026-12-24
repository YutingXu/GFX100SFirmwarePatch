/* SPDX-License-Identifier: GPL-2.0-only
 * LIVE ND and STAR TRAILS from saved RAFs. See pro_stack_merge.h. */
#include "pro_stack_merge.h"

_Static_assert(STK_EXIF_BYTES + STK_CFA_BYTES + STK_MAX * sizeof(StkInfo) <= STK_HEAD_BYTES, "headers");
_Static_assert(STK_ACTIVE_W % 2 == 0 && STK_ACTIVE_W <= STK_FILE_W, "row");

/* ---- header ---- */

/* A TIFF block. Every read is checked against its end and gives 0 beyond it. */
typedef struct { const uint8_t *at; uint32_t bytes, big; } Tiff;

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t get(const Tiff *t, uint32_t at, uint32_t size) {
    uint32_t v = 0;
    if (at > t->bytes || size > t->bytes - at) return 0;
    for (uint32_t i = 0; i < size; ++i) v |= (uint32_t)t->at[at + i] << 8u * (t->big ? size - 1u - i : i);
    return v;
}
static uint32_t tiff(Tiff *t, const uint8_t *at, uint32_t bytes) {
    t->at = at;
    t->bytes = bytes;
    t->big = bytes > 8u && at[0] == 'M' && at[1] == 'M';
    return bytes > 8u && (t->big || (at[0] == 'I' && at[1] == 'I')) && get(t, 2, 2) == 42u ? get(t, 4, 4) : 0u;
}
/* Place of the values of `tag` in the directory at `dir`. 0: no such tag, or fewer than `least` values. */
static uint32_t find(const Tiff *t, uint32_t dir, uint32_t tag, uint32_t least, uint32_t *type, uint32_t *count) {
    static const uint8_t sizes[] = { 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4 };
    const uint32_t n = dir ? get(t, dir, 2) : 0u;
    for (uint32_t i = 0, e = dir + 2u; i < n && e < t->bytes; ++i, e += 12u) {
        if (get(t, e, 2) != tag) continue;
        *type = get(t, e + 2u, 2);
        *count = get(t, e + 4u, 4);
        if (!*type || *type >= sizeof sizes || *count < least || *count > t->bytes) return 0;
        const uint32_t bytes = *count * sizes[*type], at = bytes <= 4u ? e + 8u : get(t, e + 8u, 4);
        return at && at <= t->bytes && bytes <= t->bytes - at ? at : 0u;
    }
    return 0;
}
static uint32_t number(const Tiff *t, uint32_t dir, uint32_t tag) {
    uint32_t type, count, at = find(t, dir, tag, 1, &type, &count);
    return !at ? 0u : type == 3u ? get(t, at, 2) : type == 4u || type == 13u ? get(t, at, 4) : 0u;
}
static void fraction(const Tiff *t, uint32_t dir, uint32_t tag, uint32_t *to) {
    uint32_t type, count, at = find(t, dir, tag, 1, &type, &count);
    if (at && type == 5u) { to[0] = get(t, at, 4); to[1] = get(t, at + 4u, 4); }
}
static void text(const Tiff *t, uint32_t dir, uint32_t tag, char *to, uint32_t size) {
    uint32_t type, count, at = find(t, dir, tag, 1, &type, &count);
    if (!at || type != 2u) return;
    for (uint32_t i = 0; i + 1u < size && i < count && t->at[at + i]; ++i) to[i] = (char)t->at[at + i];
}

uint32_t pro_stk_cfa_at(const uint8_t *exif) {
    static const char magic[] = "FUJIFILMCCD-RAW ";
    for (uint32_t i = 0; i < 16u; ++i) if (exif[i] != (uint8_t)magic[i]) return 0;
    return be32(exif + 0x64);
}

uint32_t pro_stk_header(const uint8_t *exif, uint32_t exif_bytes, const uint8_t *cfa, uint32_t cfa_bytes,
                        StkInfo *info) {
    uint8_t *z = (uint8_t *)info;
    for (uint32_t i = 0; i < sizeof *info; ++i) z[i] = 0;
    if (exif_bytes < 0x100u) return STK_BAD_FILE;
    const uint32_t base = pro_stk_cfa_at(exif), whole = be32(exif + 0x68), jpeg = be32(exif + 0x54);
    Tiff t;
    uint32_t type, count, dir;
    if (!base || !(dir = tiff(&t, cfa, cfa_bytes)) || !(dir = number(&t, dir, 0xf000))) return STK_BAD_FILE;
    info->width = number(&t, dir, 0xf001);
    info->height = number(&t, dir, 0xf002);
    info->bits = number(&t, dir, 0xf003);
    const uint32_t at = number(&t, dir, 0xf007);
    info->strip_bytes = number(&t, dir, 0xf008);
    if (info->width != STK_FILE_W || info->height != STK_FILE_H || (info->bits != 14u && info->bits != 16u) ||
        !at || at > whole || info->strip_bytes > whole - at || base > 0xffffffffu - whole) return STK_BAD_FILE;
    info->strip = base + at;
    info->packed = info->strip_bytes != (uint32_t)STK_FILE_H * STK_PITCH;
    const uint32_t black = find(&t, dir, 0xf00a, 4, &type, &count);
    for (uint32_t i = 0; black && type == 4u && i < 4u; ++i) info->black[i] = get(&t, black + 4u * i, 4);

    if (jpeg >= exif_bytes - 12u || !(dir = tiff(&t, exif + jpeg + 12u, exif_bytes - 12u - jpeg))) return STK_BAD_FILE;
    text(&t, dir, 0x0110, info->model, sizeof info->model);
    const uint32_t sub = number(&t, dir, 0x8769);
    fraction(&t, sub, 0x829a, info->shutter);
    fraction(&t, sub, 0x829d, info->aperture);
    fraction(&t, sub, 0x920a, info->focal);
    info->iso = number(&t, sub, 0x8827);
    text(&t, sub, 0x9003, info->time, sizeof info->time);
    text(&t, sub, 0xa434, info->lens, sizeof info->lens);
    return STK_OK;
}

static uint32_t same(const void *a, const void *b, uint32_t bytes) {
    const uint8_t *p = a, *q = b;
    while (bytes && *p == *q) { ++p; ++q; --bytes; }
    return !bytes;
}
/* The camera measures black for every photo, so it differs by a few steps within a series
 * (seen: 1026 to 1030 in 14 bit). Up to 1/64 of the level is the same series. */
static uint32_t near_black(const StkInfo *a, const StkInfo *b) {
    for (uint32_t i = 0; i < 4u; ++i) {
        const uint32_t p = a->black[i], q = b->black[i];
        if (!p != !q || (p > q ? p - q : q - p) > 16u << (a->bits - 14u)) return 0;
    }
    return 1;
}
/* One series: one camera, lens and picture size and, if the mode needs it, one exposure. */
static uint32_t fits(const StkInfo *a, const StkInfo *b, uint32_t flags) {
    return a->bits == b->bits && near_black(a, b) &&
           same(a->model, b->model, sizeof a->model) && same(a->lens, b->lens, sizeof a->lens) &&
           same(a->focal, b->focal, sizeof a->focal) &&
           ((flags & STK_MIXED_EXPOSURE) || (a->iso && a->iso == b->iso && a->shutter[1] &&
            same(a->shutter, b->shutter, sizeof a->shutter) && same(a->aperture, b->aperture, sizeof a->aperture)));
}

/* ---- merge ---- */

static uint32_t take(const StkHost *h, uint32_t frame, uint32_t at, uint32_t bytes, void *to) {
    const uint32_t ok = h->read(h->user, frame, at, bytes, to);
    return h->stop(h->user) ? STK_STOPPED : ok ? STK_OK : STK_IO;
}
static uint32_t rows_same(const uint16_t *a, const uint16_t *b, uint32_t rows) {
    for (; rows; --rows, a += STK_FILE_W, b += STK_FILE_W)
        for (uint32_t x = 0; x < STK_ACTIVE_W; ++x) if (a[x] != b[x]) return 0;
    return 1;
}

uint32_t pro_stk_merge(const StkMode *mode, uint32_t count, uint32_t option, uint16_t *plane,
                       uint32_t rows, uint32_t skip_rows, void *work, uint32_t work_bytes,
                       const StkHost *host, uint32_t *touched) {
    uint8_t *ctx = work, *head = ctx + STK_CTX_BYTES, *cfa = head + STK_EXIF_BYTES;
    StkInfo *info = (StkInfo *)(void *)(cfa + STK_CFA_BYTES);
    uint16_t *raw = (uint16_t *)(void *)(ctx + STK_CTX_BYTES + STK_HEAD_BYTES);
    uint32_t error, tall = STK_ROWS;

    *touched = 0;
    if (count < 2u || count > STK_MAX) return STK_BAD_COUNT;
    if (!rows || rows > STK_FILE_H || skip_rows > STK_FILE_H - rows || mode->ctx_bytes > STK_CTX_BYTES || work_bytes < STK_WORK_BYTES)
        return STK_REFUSED;

    if (mode->flags & STK_TALL) {                       /* a sample takes 2 bytes to read and 4 to add up */
        tall = (work_bytes - STK_FIXED_BYTES) / (3u * STK_PITCH) & ~31u;
        if (tall > STK_ROWS_MAX) tall = STK_ROWS_MAX;
    }
    uint32_t *sum = (uint32_t *)(void *)((uint8_t *)raw + (tall + STK_BELOW) * STK_PITCH);

    /* All files must fit together before the first sample changes. */
    for (uint32_t f = 0; f < count; ++f) {
        if ((error = take(host, f, 0, STK_EXIF_BYTES, head))) return error;
        const uint32_t at = pro_stk_cfa_at(head);
        if (!at) return STK_BAD_FILE;
        if ((error = take(host, f, at, STK_CFA_BYTES, cfa))) return error;
        if ((error = pro_stk_header(head, STK_EXIF_BYTES, cfa, STK_CFA_BYTES, &info[f]))) return error;
        if (info[f].packed) return STK_COMPRESSED;
        if (!fits(&info[0], &info[f], mode->flags)) return STK_MISMATCH;
    }
    for (uint32_t i = 0; i < mode->ctx_bytes; ++i) ctx[i] = 0;
    if (mode->begin && mode->begin(ctx, info, count, option) < 0) return STK_REFUSED;

    StkStrip s = { 0, 0, sum, STK_ACTIVE_W, STK_FILE_W, 0, 0, 0, 0, count, skip_rows, rows };
    for (uint32_t pass = 0; pass < mode->passes; ++pass) {
        const uint32_t last = pass + 1u == mode->passes;
        uint32_t enough = 0;
        s.frame = s.y = 0;
        while (!enough && s.y < rows && s.frame < count) {
            uint16_t *here = plane + s.y * STK_FILE_W;
            const uint32_t left = rows - s.y;
            s.rows = left < tall ? left : tall;
            s.below = left - s.rows < STK_BELOW ? left - s.rows : STK_BELOW;
            s.out = here;
            if (!s.frame && (last || !s.y)) {
                /* The plane must hold the file of this name, wherever we look: the first rows
                 * of a pass, then the first row of each strip. This strip is still unchanged. */
                const uint32_t check = s.y ? 1u : s.rows < STK_ROWS ? s.rows : STK_ROWS;
                if ((error = take(host, 0, info[0].strip + (skip_rows + s.y) * STK_PITCH, check * STK_PITCH, raw)))
                    return error;
                if (!rows_same(raw, here, check)) return STK_BAD_PLANE;
            }
            if (!s.frame || !mode->skip || !mode->skip(ctx, s.y, s.frame)) {
                s.raw = here;
                if (s.frame) {
                    s.raw = raw;
                    if ((error = take(host, s.frame, info[s.frame].strip + (skip_rows + s.y) * STK_PITCH,
                                      (s.rows + s.below) * STK_PITCH, raw))) return error;
                }
                if (last) *touched = 1u;
                const int32_t r = mode->strip(ctx, pass, &s);
                if (r < 0) return STK_REFUSED;
                enough = !last && r;
            }
            if (!last) {                                /* one frame after the other */
                if ((s.y += s.rows) >= rows) { s.y = 0; ++s.frame; }
            } else if (++s.frame == count) {            /* one strip after the other */
                s.raw = 0;
                if (mode->finish && mode->finish(ctx, pass, &s) < 0) return STK_REFUSED;
                if (host->clean) host->clean(host->user, here, s.rows * STK_PITCH);
                s.y += s.rows;
                s.frame = 0;
            }
        }
    }
    return STK_OK;
}

/* ---- LIVE ND: the mean ---- */

/* The result keeps the black level of photo 0, which stock takes from its file. So every photo is moved by the
 * difference of its own. A sample of 0 is no picture: the camera fills the edges with it. */
typedef struct { int32_t move[STK_MAX][4], all[4], white; } Black;
static int32_t black_begin(void *ctx, const StkInfo *info, uint32_t count, uint32_t option) {
    Black *b = ctx;
    (void)option;
    b->white = (int32_t)(1u << info[0].bits) - 1;
    for (uint32_t f = 0; f < count; ++f) for (uint32_t i = 0; i < 4u; ++i)
        b->all[i] += b->move[f][i] = (int32_t)info[0].black[i] - (int32_t)info[f].black[i];
    return 0;
}

static int32_t mean_strip(void *ctx, uint32_t pass, const StkStrip *s) {
    (void)ctx; (void)pass;
    for (uint32_t y = 0; y < s->rows; ++y) {
        const uint16_t *raw = s->raw + y * s->stride;
        uint32_t *sum = s->sum + y * s->stride;
        if (!s->frame) for (uint32_t x = 0; x < s->width; ++x) sum[x] = raw[x];
        else for (uint32_t x = 0; x < s->width; ++x) sum[x] += raw[x];
    }
    return 0;
}
static int32_t mean_finish(void *ctx, uint32_t pass, const StkStrip *s) {
    const Black *b = ctx;
    const int32_t most = b->white * (int32_t)s->count;
    (void)pass;
    /* sum < 2^22 and count <= 64, so the high word of this product is the exact quotient. */
    const uint32_t scale = 0xffffffffu / s->count + 1u, half = s->count / 2u;
    for (uint32_t y = 0; y < s->rows; ++y) {
        uint16_t *out = s->out + y * s->stride;
        const uint32_t *sum = s->sum + y * s->stride;
        const int32_t *all = b->all + ((s->y + y + s->top) & 1u) * 2u;
        for (uint32_t x = 0; x < s->width; ++x) {
            int32_t v = (int32_t)sum[x];
            if (v) v += all[x & 1u];
            v = v < 0 ? 0 : v > most ? most : v;
            out[x] = (uint16_t)((uint64_t)((uint32_t)v + half) * scale >> 32);
        }
    }
    return 0;
}
const StkMode pro_stk_mean = { 1, sizeof(Black), black_begin, mean_strip, mean_finish, 0, STK_TALL };

/* ---- STAR TRAILS: the brightest value ---- */

static int32_t bright_strip(void *ctx, uint32_t pass, const StkStrip *s) {
    const Black *b = ctx;
    (void)pass;
    if (!s->frame) return 0;                            /* already in the plane */
    for (uint32_t y = 0; y < s->rows; ++y) {
        const uint16_t *raw = s->raw + y * s->stride;
        uint16_t *out = s->out + y * s->stride;
        const int32_t *move = b->move[s->frame] + ((s->y + y + s->top) & 1u) * 2u;
        for (uint32_t x = 0; x < s->width; ++x) {
            int32_t v = raw[x];
            if (v) v += move[x & 1u];
            if (v > b->white) v = b->white;
            if (v > out[x]) out[x] = (uint16_t)v;
        }
    }
    return 0;
}
const StkMode pro_stk_bright = { 1, sizeof(Black), black_begin, bright_strip, 0, 0, STK_TALL };
