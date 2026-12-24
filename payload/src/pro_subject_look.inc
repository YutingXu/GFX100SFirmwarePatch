/* SPDX-License-Identifier: GPL-2.0-only
 * SECOND LOOK, part of pro_subject.c. Off by default, and then nothing here runs.
 *
 * The first look sees the whole picture at 256x144. Where that is not enough, the same network looks once more at
 * 70 % of the picture each way, so the subject is 1.4 times larger. The new score and the first look's best score
 * inside that part are added, and only the sum is compared with a cutoff, one that was set for such sums.
 *
 *   Where: on the followed subject. Without one, at the camera's own AF box. Without a box, at the first look's best guess.
 *   When:  the first look found nothing at that place, and its best score is above the file's limit. Under it a closer
 *          look practically never helped.
 *   Time:  the first look's last pass and the closer look's first are never the same stock pass, and both share its
 *          SLICE_US. Three closer looks in a row slower than LOOK_MS pause it until the setting or the subject changes.
 *   Lost:  nothing. What the first look finds by itself always stays, so ON never misses a subject that OFF finds. A subject
 *          cut by the edge of the crop can score far lower there, so the closer look has no veto.
 *   Never: with a file without the extra cutoffs (BIRD), in HUMAN, or while a movie is recorded.
 *
 * A subject still needs AGREE detections in a row to reach AF. The picture is cut from the live preview into the same
 * work memory, so there is no new buffer. */
enum { LOOK_WAIT = 3, LOOK_RUN = 4, LOOK_MS = 600, LOOK_SLOW = 3 };     /* the first two are values of s_busy */
typedef struct { uint32_t x, y, w, h; } Crop;                          /* preview pixels, left edge even */

/* 7/10 of a w x h picture around a point in 1536ths, moved inside the picture. */
static void look_crop(int32_t x, int32_t y, uint32_t w, uint32_t h, Crop *c) {
    c->w = w*7/10; c->h = h*7/10;
    int32_t l = x*(int32_t)w/SNN_UNIT - (int32_t)(c->w/2), t = y*(int32_t)h/SNN_UNIT - (int32_t)(c->h/2);
    const int32_t ml = (int32_t)(w - c->w), mt = (int32_t)(h - c->h);
    c->x = (uint32_t)(l < 0 ? 0 : l > ml ? ml : l) & ~1u;
    c->y = (uint32_t)(t < 0 ? 0 : t > mt ? mt : t);
}
/* A box found in the crop, as a place in the whole picture. */
static void look_back(SnnBox *b, const Crop *c, uint32_t w, uint32_t h) {
    const uint32_t l = (c->x*SNN_UNIT + (uint32_t)b->x*c->w)/w, r = (c->x*SNN_UNIT + (uint32_t)(b->x + b->w)*c->w)/w;
    const uint32_t t = (c->y*SNN_UNIT + (uint32_t)b->y*c->h)/h, d = (c->y*SNN_UNIT + (uint32_t)(b->y + b->h)*c->h)/h;
    b->x = (int16_t)l; b->w = (int16_t)(r - l < 16u ? 16u : r - l);
    b->y = (int16_t)t; b->h = (int16_t)(d - t < 16u ? 16u : d - t);
    if (b->x > SNN_UNIT - b->w) b->x = (int16_t)(SNN_UNIT - b->w);
    if (b->y > SNN_UNIT - b->h) b->y = (int16_t)(SNN_UNIT - b->h);
}
/* The crop to 256x144 by exact area, as shrink() does it for the whole picture. sum: SNN_W free words. */
static __attribute__((noinline)) void look_shrink(const uint8_t *image, uint32_t w, const Crop *c, uint32_t *sum, uint8_t *luma) {
    const uint32_t scale = 0xffffffffu/(c->w*c->h) + 1u;
    for (uint32_t y = 0, line = 0, left = SNN_H; y < SNN_H; ++y) {
        for (uint32_t x = 0; x < SNN_W; ++x) sum[x] = 0;
        for (uint32_t need = c->h; need;) {
            const uint32_t part = need < left ? need : left;
            const uint8_t *s = image + (c->y + line)*2u*w + 2u*c->x;
            if (left == SNN_H) cache_lines(s, 2u*c->w);
            uint32_t *d = sum;
            if (4*c->w == 7*SNN_W) {                /* 448 of 640: seven pixels make four */
                const uint32_t f = part*(SNN_W/4);
                for (uint32_t x = 0; x < SNN_W/8; ++x, s += 28, d += 8) {
                    d[0] += f*(4u*s[0] + 3u*s[1]);
                    d[1] += f*(s[1] + 4u*s[4] + 2u*s[5]);
                    d[2] += f*(2u*s[5] + 4u*s[8] + s[9]);
                    d[3] += f*(3u*s[9] + 4u*s[12]);
                    d[4] += f*(4u*s[13] + 3u*s[16]);
                    d[5] += f*(s[16] + 4u*s[17] + 2u*s[20]);
                    d[6] += f*(2u*s[20] + 4u*s[21] + s[24]);
                    d[7] += f*(3u*s[24] + 4u*s[25]);
                }
            } else {
                for (uint32_t x = 0, sx = 0, have = SNN_W; x < SNN_W; ++x) {
                    uint32_t acc = 0;
                    for (uint32_t want = c->w; want;) {
                        const uint32_t take = want < have ? want : have;
                        acc += take*s[sx + (sx & ~1u)];
                        want -= take; have -= take;
                        if (!have) { have = SNN_W; ++sx; }
                    }
                    d[x] += part*acc;
                }
            }
            need -= part; left -= part;
            if (!left) { left = SNN_H; ++line; }
        }
        for (uint32_t x = 0; x < SNN_W; ++x) {
            const uint32_t v = (uint32_t)(((uint64_t)sum[x]*scale + (1u << 31)) >> 32);
            *luma++ = (uint8_t)(v > 255u ? 255u : v);
        }
    }
}

SubjLook g_pro_subj_look;
static struct { SnnBox first[FOUND]; Crop crop; int32_t x, y, part; uint32_t since, us; uint8_t n, place, slow; } s_look;

/* The camera's AF box, as a place in the picture. Stock counts steps from the middle, X to the right up to 12 and Y up to 8
 * upwards, the same for every grid (0x0228D4F8). A step is 3.5 % of the width. Only these AF modes have a box (0x012DD39C):
 * not 1 and 4 (AF-S), nor 8 (AF-C) or above. Read in stock's code, not yet compared with a camera, so the raw bytes are in
 * the report. */
static int look_box(int32_t *x, int32_t *y) {
    static const uint8_t from[6] = {0x22, 0x46, 0x47, 0x48, 0x49, 0x28};
    uint8_t *a = g_pro_subj_look.af;
    for (unsigned i = 0; i < sizeof from; ++i) a[i] = REG8(0x01C97F00u + from[i]);
    const int32_t X = (int8_t)a[1], Y = (int8_t)a[2];
    if (a[0] > 7u || !(0xEDu >> a[0] & 1u) || X < -12 || X > 12 || Y < -8 || Y > 8) return 0;
    *x = SNN_UNIT/2 + X*54; *y = SNN_UNIT/2 - Y*72;
    return 1;
}
static int look_wanted(const SnnHeader *h) {
    SubjLook *l = &g_pro_subj_look;
    if (pro_af_option(AFOPT_LOOK) != 1) return 0;
    l->magic = 0x314C4253u;
    l->usable = h->classes == 1 && h->cutoff[1] != 32767 && h->cutoff[2] != 32767 && h->cutoff[3] != 32767;
    if (l->usable && s_look.slow >= LOOK_SLOW) l->usable = 2;
    return l->usable == 1 && !recording();
}
static uint32_t look_us(void) { return (uint32_t)gfx_pro_hil_hw_now_us(); }

/* The first look is finished. Answer with it, or plan the closer one. */
static void look_plan(const int32_t point[4], uint32_t kinds, int hold, uint32_t now) {
    const SnnHeader *h = (const SnnHeader *)(const void *)s_file;
    SubjLook *l = &g_pro_subj_look;
    const uint32_t w = g_pro_subj_report.width, ht = g_pro_subj_report.height;
    const Track *t = s_primary < TRACKS && s_track[s_primary].live ? s_track + s_primary : 0;
    int32_t bx = 0, by = 0;
    const int box = look_box(&bx, &by);
    if (t) { s_look.place = LOOK_AT_TARGET; s_look.x = t->base.x + t->base.w/2; s_look.y = t->base.y + t->base.h/2; }
    else if (box) { s_look.place = LOOK_AT_BOX; s_look.x = bx; s_look.y = by; }
    else { s_look.place = LOOK_AT_GUESS; s_look.x = point[1]*3/512; s_look.y = point[2]/96; }
    Crop c;
    look_crop(s_look.x, s_look.y, w, ht, &c);
    /* before gfx_snn_boxes, which uses the scores up */
    s_look.part = gfx_snn_inside(s_file, &s_work, 0, (int32_t)(c.x*SNN_UNIT/w), (int32_t)(c.y*SNN_UNIT/ht),
                                 (int32_t)((c.x + c.w)*SNN_UNIT/w), (int32_t)((c.y + c.h)*SNN_UNIT/ht));
    s_look.n = (uint8_t)gfx_snn_boxes(s_file, &s_work, kinds, 0, s_look.first, FOUND);
    l->first++; l->first_us = s_job_us;
    int enough = 0;
    for (uint32_t j = 0; j < s_look.n; ++j) {
        const SnnBox *b = s_look.first + j;
        enough |= t ? iou(&t->base, b) >= (hold ? 15u : 25u)
                    : s_look.x >= b->x && s_look.x <= b->x + b->w && s_look.y >= b->y && s_look.y <= b->y + b->h;
    }
    if (enough || point[0] <= h->cutoff[3]) {
        if (enough) l->enough++; else l->low++;
        conclude(s_look.first, s_look.n, hold, now);
        return;
    }
    s_look.crop = c;
    s_look.since = s_job_ms = now;                 /* a time limit of its own, however long the first look took */
    s_busy = LOOK_WAIT;                            /* the next stock pass starts it */
}

/* No closer look after all: the first look answers, as it would have without this setting. */
static int look_leave(int hold, uint32_t now) { conclude(s_look.first, s_look.n, hold, now); return 1; }

/* One stock pass of the closer look. 1 when it has answered. seen: s_now holds this pass's picture. */
static int look_run(uint32_t kinds, int hold, int seen, uint32_t now, uint32_t start) {
    SubjLook *l = &g_pro_subj_look;
    SubjReport *r = &g_pro_subj_report;
    const SnnHeader *h = (const SnnHeader *)(const void *)s_file;
    if (pro_af_option(AFOPT_LOOK) != 1 || recording()) return look_leave(hold, now);      /* switched off or a movie begun half way */
    if (now - s_look.since > LOOK_MS) {
        l->dropped++;
        if (s_look.slow < LOOK_SLOW) s_look.slow++;
        return look_leave(hold, now);
    }
    const uint32_t from = look_us();
    l->passes++;
    if (s_busy == LOOK_WAIT) {
        /* A newer picture than the first look's: go where the subject is now, and let the answer speak about this one. */
        if (s_look.place == LOOK_AT_TARGET && s_primary < TRACKS && s_track[s_primary].live) {
            const SnnBox *b = &s_track[s_primary].box;
            s_look.x = b->x + b->w/2; s_look.y = b->y + b->h/2;
        }
        const Crop *c = &s_look.crop;
        look_crop(s_look.x, s_look.y, r->width, r->height, &s_look.crop);
        l->crop[0] = (uint16_t)c->x; l->crop[1] = (uint16_t)c->y; l->crop[2] = (uint16_t)c->w; l->crop[3] = (uint16_t)c->h;
        if (!seen) glance();
        look_shrink((const uint8_t *)(uintptr_t)r->image, r->width, c, (uint32_t *)(void *)s_work.window, s_work.luma);
        __builtin_memcpy(s_then, s_now, sizeof s_then);
        for (unsigned k = 0; k < TRACKS; ++k) s_track[k].base = s_track[k].box;
        gfx_snn_begin(s_file, &s_work);
        s_busy = LOOK_RUN; s_job_ms = s_look.since = now; s_look.us = 0;
        l->crop_us = look_us() - from;
        if (l->crop_us > l->crop_worst_us) l->crop_worst_us = l->crop_us;
    }
    int done = 0;
    for (uint32_t i = 0; i < SLICE_STEPS && !done && look_us() - start < SLICE_US; ++i) done = gfx_snn_step(s_file, &s_work);
    if (done) {
        const uint32_t place = s_look.place;
        const int32_t cut = h->cutoff[place == LOOK_AT_GUESS ? 2 : 1], more = h->cutoff[0] + s_look.part - cut;
        int32_t point[4];
        SnnBox d[FOUND];
        gfx_snn_point(s_file, &s_work, 0, point);
        l->part = s_look.part; l->sum = point[0] + s_look.part; l->cutoff = cut; l->place = place;
        uint32_t n = gfx_snn_boxes(s_file, &s_work, kinds, more, d, FOUND);      /* sum strictly above the cutoff */
        for (uint32_t j = 0; j < n; ++j) {
            const int32_t s = d[j].score + more;
            d[j].score = (int16_t)(s > 32767 ? 32767 : s);
            look_back(d + j, &s_look.crop, r->width, r->height);
        }
        l->looks[place]++; l->hits[place] += n != 0;
        /* What the first look found by itself stays, unless the closer look found the same one better. */
        for (uint32_t i = 0, own = n; i < s_look.n && n < FOUND; ++i) {
            int twice = 0;
            for (uint32_t j = 0; j < own; ++j) twice |= overlap(d + j, s_look.first + i);
            if (!twice) __builtin_memcpy(d + n++, s_look.first + i, sizeof *d);
        }
        s_look.slow = 0;
        l->look_ms = now - s_look.since;
        if (l->look_ms > l->look_worst_ms) l->look_worst_ms = l->look_ms;
        const uint32_t took = look_us() - from;
        l->look_us = s_look.us + took; s_job_us += took;
        conclude(d, n, hold, now);
    } else { const uint32_t took = look_us() - from; s_look.us += took; s_job_us += took; }
    l->pass_us = look_us() - start;
    if (l->pass_us > l->pass_worst_us) l->pass_worst_us = l->pass_us;
    return done;
}
