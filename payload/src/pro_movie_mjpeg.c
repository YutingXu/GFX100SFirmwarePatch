/* SPDX-License-Identifier: GPL-2.0-only */
/* MJPEG movie recording, Full HD up to 29.97p. RECORD MODE, "MJPEG 422".
 *
 * Stock already makes one JPEG per clip while recording, the 160 x 120 picture
 * in the MOV header. The scaler 0x022A119C turns the recorder's packed 10-bit
 * 4:2:0 picture (0x080802) into packed 8-bit 4:2:2 (0x100402). The JPEG unit
 * reads that and writes a complete file, SOI to EOI. This uses the same two
 * units for every frame at 1920 x 1080.
 *
 *   0x02339D60 before the encoder gets a picture  -> convert it
 *   0x0233DFF4 before the coded frame is copied   -> put a JPEG there instead
 *   0x0233BC48 when the MOV header is written     -> name the track "jpeg"
 *
 * The stock encoder keeps running and still paces the clip. Both buffers lie in
 * the recorder's current one-second chunk: the JPEG at its final place, up to
 * three converted pictures in the last 12.75 MB. The first frame decides for the
 * whole clip. If it fails the clip is stock H.264 or H.265. A later failure
 * repeats the last JPEG, so a clip never mixes formats. After GIVE_UP failures
 * in a row the clip ends the way stock ends one when no buffer is free.
 *
 * Tasks: stock hands pictures to the encoder in recmb_enc and copies coded frames
 * in recmb_add, so a picture may be converted while the one before is compressed.
 * g_pictures passes them on. Everything else in S has one writer, or is atomic.
 *
 * Stock's thumbnail task uses both units on the first picture of every clip, at
 * the same moment as this code. Stock's scaler has no lock and one place for the
 * task to wake, and its JPEG caller notes the task before it has the lock. So:
 *   0x022A12CC, 0x022A1348  the two places that run the scaler -> one at a time
 *   0x0233C37C the thumbnail's scaler call -> refused once a unit is stuck
 * Here both units wake the right task with a flag of its own, every wait and every
 * poll ends, and a unit that can't be reset is not used again until power-off. */
#include <stdint.h>
#include "pro_native_menus.h"
#include "pro_gate_table.h"
#include "pro_movie_limit.h"
#include "pro_movie_raw.h"

#define R8(a)  (*(volatile uint8_t *)(uintptr_t)(a))
#define R16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define R32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define CALL(a, r, ...) ((r (*)(__VA_ARGS__))(uintptr_t)(a))

enum {
    ROW_MJPEG = 7, BLOCK = 0x02D64EC0, SCALER_BUSY = 0x0295457A, JPEG_BUSY = 0x02954518,
    PITCH = 4096, LINES = 1080, PICTURE = 0x440000,   /* converted picture, rounded up */
    PICTURES = 3, TAIL = PICTURES*PICTURE,
    FRAME_MAX = 1600000, FRAME_HIGH = 1200000, FRAME_LOW = 700000,
    CHUNK_MIN = 0x4000000, Q_FIRST = 160, Q_MIN = 96, Q_MAX = 2048,
    SCALER = 0x02954670, JPEG_IRQ = 0x02954520,     /* stock's records of the two units */
    UNIT_OPEN = 1, UNIT_RUNS = 2, UNIT_DONE = 3, JPEG_LOCK = 8,
    READY = 0x4000,         /* our own flag. Stock's recorder tasks wait for 0x02, 0x40 and 0x30, RAW for 0x8000 */
    WAIT_MS = 100, LOCK_MS = 50, POLLS = 20000, GIVE_UP = 3, DEAD_SCALER = 1, DEAD_JPEG = 2,
    STALE = 200             /* 10 ms ticks. A picture whose frame never came */
};

/* Stock picture descriptor, 48 bytes. */
typedef struct { uint32_t a[2]; uint64_t address; uint32_t b[2], size, pitch, width, lines, format, c; } Picture;

/* Stock JPEG job, 0x021E1AF0. The interrupt stores bytes and status. */
typedef struct {
    uint32_t pitch, x, y, width, lines, a[7];
    uint64_t source, b, target;
    uint32_t limit, wanted;
    volatile uint32_t bytes;
    volatile uint8_t status, load_tables, c[2];
    const uint8_t *luma, *chroma;
    uint32_t d[2];
    void (*done)(void);
    uint32_t e;
} Job;
_Static_assert(sizeof(Picture) == 48 && __builtin_offsetof(Picture, format) == 0x28, "picture");
_Static_assert(__builtin_offsetof(Job, source) == 0x30 && __builtin_offsetof(Job, target) == 0x40 &&
               __builtin_offsetof(Job, bytes) == 0x50 && __builtin_offsetof(Job, done) == 0x68, "job");

/* Read over USB after a clip. */
typedef struct {
    uint32_t source, quant, last, bytes;    /* picture being compressed, table scale, last JPEG */
    uint32_t clip, frames, repeats, errors, headers;    /* clip: 1 MJPEG, 2 the stock codec after all */
    uint32_t dropped;                       /* frames that did not fit the chunk */
    uint32_t bad, late;                     /* failures in a row, waits that ran out */
    uint32_t dead;                          /* DEAD_: units that no longer answer to a reset */
    uint32_t ended, skipped;                /* clips ended early, clips that stayed with the stock codec */
    uint32_t over;                          /* this clip is ending, no unit is used any more */
    uint32_t unsized;                       /* RAW clips whose header kept the stock size: not for Playback */
} ProMovieMjpeg;
ProMovieMjpeg g_pro_movie_mjpeg;
#define S g_pro_movie_mjpeg
#define COUNT(x) ((void)__atomic_add_fetch(&(x), 1u, __ATOMIC_RELAXED))

static uint32_t selected(void) {
#ifndef PRO_MJPEG
    return 0u;      /* only the end check below is in this build */
#endif
    return gfx_pro_native_menus_get_val(PRO_MENU_PRO_RECORD_MODE) == ROW_MJPEG &&
           R8(BLOCK) == 44u && R8(BLOCK+0x6c) == 7u && pro_movie_rate((const volatile uint8_t *)(uintptr_t)BLOCK) <= 3u;
}

/* The recorder's current chunk buffer, or 0. */
static uint32_t chunk(uint32_t rec, uint32_t *end) {
    uint32_t c = R32(rec+0x7678), base, size;
    if (!c || R32(c+0x94)) return 0u;
    base = R32(c+0x90); size = R32(c+0xa0);
    if (!base || size < CHUNK_MIN || base+size < base) return 0u;
    *end = (base+size-TAIL) & ~63u;
    return base;
}

#ifdef PRO_MJPEG
/* Converted pictures on their way from recmb_enc to recmb_add. rec 0: free. recmb_enc
 * first empties its own, then fills one that is free or older than STALE. recmb_add empties the one it has used. */
static struct { uint32_t rec, source, at; } g_pictures[PICTURES];
static uint32_t g_missed;           /* pictures in a row that recmb_enc could not convert */
static volatile uint32_t g_scaler_lock, g_scaler_next, g_scaler_task, g_jpeg_task;

static uint32_t ticks10(void) { return R32(0x0005C104u); }

/* recmb_add: the picture that belongs to this frame, or 0. done() gives its place back. */
static uint32_t take(uint32_t rec) {
    for (uint32_t i = 0; i < PICTURES; ++i)
        if (__atomic_load_n(&g_pictures[i].rec, __ATOMIC_ACQUIRE) == rec) return g_pictures[i].source;
    return 0u;
}
/* The file is closed, no task of the clip runs any more. */
static void none_left(void) {
    for (uint32_t i = 0; i < PICTURES; ++i) __atomic_store_n(&g_pictures[i].rec, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_missed, 0u, __ATOMIC_RELAXED);
}
static void done(uint32_t rec) {
    for (uint32_t i = 0; i < PICTURES; ++i)
        if (g_pictures[i].rec == rec) __atomic_store_n(&g_pictures[i].rec, 0u, __ATOMIC_RELEASE);
}

/* The units' drivers call these in their interrupts. */
static void wake(uint32_t task) { if (task) CALL(0x012B65ACu, void, uint32_t, uint32_t)(task, READY); }
static void scaler_ready(void) { wake(g_scaler_task); }
static void jpeg_ready(void) { wake(g_jpeg_task); }
static void clear(void) { CALL(0x012B6674u, void, uint32_t)(~(uint32_t)READY); }     /* keeps the task's other flags */
static void listen(volatile uint32_t *task) { *task = 0u; clear(); *task = CALL(0x012B6094u, uint32_t, void)() & 0xffu; }
/* 1: the unit has answered. */
static uint32_t mjpeg_answered(volatile uint32_t *task) {
    uint32_t got = 0u, late = CALL(0x012B64BCu, uint32_t, uint32_t, uint32_t *, int32_t)(READY, &got, WAIT_MS);
    *task = 0u;
    clear();
    if (late) COUNT(S.late);
    return !late;
}
/* Whose turn it is at the scaler. */
static uint32_t claim(void) {
    uint32_t none = 0u;
    return __atomic_compare_exchange_n(&g_scaler_lock, &none, 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
/* One thumbnail takes four runs in a row, with next to nothing between them. So a turn that ends goes
 * straight to recmb_enc if that waits, and the lock stays taken. */
static void release(void) {
    uint32_t next = __atomic_exchange_n(&g_scaler_next, 0u, __ATOMIC_ACQ_REL);
    if (next) { wake(next); return; }
    __atomic_store_n(&g_scaler_lock, 0u, __ATOMIC_SEQ_CST);
    /* It may have started to wait just before the lock was free. */
    if (__atomic_load_n(&g_scaler_next, __ATOMIC_SEQ_CST) && claim()) release();
}
/* recmb_enc only. */
static uint32_t claim_next(void) {
    uint32_t got = 0u;
    if (claim()) return 1u;
    clear();
    __atomic_store_n(&g_scaler_next, CALL(0x012B6094u, uint32_t, void)() & 0xffu, __ATOMIC_SEQ_CST);
    if (claim()) {      /* freed in between. Nobody else can hand it over now */
        __atomic_store_n(&g_scaler_next, 0u, __ATOMIC_RELEASE);
        return 1u;
    }
    (void)CALL(0x012B64BCu, uint32_t, uint32_t, uint32_t *, int32_t)(READY, &got, LOCK_MS);
    got = !__atomic_exchange_n(&g_scaler_next, 0u, __ATOMIC_ACQ_REL);   /* taken out by release(): it is ours, even when late */
    clear();
    return got;
}
static uint32_t clock(uint32_t which) { return CALL(0x011F7820u, uint32_t, uint32_t, uint32_t)(0u, which); }

/* ---- The scaler, stock 0x022B84E8 with its driver 0x021E5174 to 0x021E5984 ---- */
/* Stock job. Both steps 0x10000: one to one. */
typedef struct {
    uint8_t block, from, to, a[5];
    uint64_t source, b;
    uint32_t pitch, lines, width, c;
    uint64_t target, d;
    uint32_t out_pitch, out_lines, out_width, e[5];
    uint32_t across, f[5], down, g[7];
} Scale;
_Static_assert(sizeof(Scale) == 0x90 && __builtin_offsetof(Scale, target) == 0x28 && __builtin_offsetof(Scale, across) == 0x58 &&
               __builtin_offsetof(Scale, down) == 0x70, "scaler job");

/* Stock polls the same bits without an end, 0x021E5710 and 0x021E5888. */
static uint32_t scaler_idle(void) {
    uint32_t w[4] = {0u};
    for (uint32_t n = POLLS; n; --n) {
        CALL(0x021E6758u, void, uint32_t *)(w);
        if (w[1] & w[3] & 1u) return 1u;
    }
    return 0u;
}
static void scaler_gate(uint32_t on) {
    uint32_t w[3] = {on, 0u, on ? 4u : 0u};
    CALL(0x021E66A8u, uint32_t, uint32_t *)(w);
    CALL(0x021E6700u, uint32_t, uint32_t *)(w);
}
/* Stock 0x021E5900: answer the interrupt, stop, reset. 1: the unit is idle and reset. */
static uint32_t scaler_stop(void) {
    static const uint8_t none[8];
    uint8_t on = 0u;
    uint32_t n = POLLS;
    CALL(0x021E58A4u, void, void)();
    scaler_gate(0u);
    (void)scaler_idle();        /* after a missed answer it is still busy here, so only the state after the reset counts */
    CALL(0x021E59D0u, uint32_t, uint8_t *)(&on);
    do CALL(0x021E59F4u, void, uint8_t *)(&on); while (!(on & 1u) && --n);
    uint32_t good = scaler_idle();
    CALL(0x011E8CA8u, uint32_t, uint32_t)(R32(SCALER+4));
    CALL(0x021E687Cu, uint32_t, const uint8_t *)(none);
    R32(SCALER+0xc) = 0u;
    return n && good;
}

/* One picture. The caller has the claim, and the unit is closed. */
static uint32_t scale(Scale *j, uint32_t clean) {
    static const uint8_t enable[8] = {1u, 1u, 1u, 0u, 0u, 1u}, go = 1u;
    uint32_t ok = 0u, good = 1u, handle;
    R32(SCALER) = 0u;
    if (clock(0x3B0001u)) return 0u;
    R8(SCALER+8) = 1u;
    R8(SCALER_BUSY) = UNIT_OPEN;
    if (!CALL(0x021E56C0u, uint32_t, Scale *)(j)) {
        listen(&g_scaler_task);
        R32(SCALER+0xc) = (uint32_t)(uintptr_t)scaler_ready;
        handle = CALL(0x011E8DE4u, uint32_t, uint32_t)(0xfu);
        if (!CALL(0x011E8BA8u, uint32_t, uint32_t, uint32_t, uint32_t)(handle, 0x021E598Cu, SCALER+4)) {
            CALL(0x021E687Cu, uint32_t, const uint8_t *)(enable);
            R8(SCALER_BUSY) = UNIT_RUNS;
            if (clean) CALL(0x012B92F0u, void, void)();
            __asm__ volatile("dmb" ::: "memory");
            if (scaler_idle()) {
                scaler_gate(1u);
                CALL(0x021E5A18u, uint32_t, const uint8_t *)(&go);
                ok = mjpeg_answered(&g_scaler_task) && R8(SCALER_BUSY) == UNIT_DONE;
            }
            good = scaler_stop();
        }
        g_scaler_task = 0u;
    }
    /* Left as "running", nobody can open it, and stock's own close leaves it alone. */
    if (!good) { (void)__atomic_or_fetch(&S.dead, DEAD_SCALER, __ATOMIC_RELAXED); R8(SCALER_BUSY) = UNIT_RUNS; return 0u; }
    /* An interrupt that was already on its way can still write its state. Let it finish first. */
    if (!ok) (void)CALL(0x012B60A4u, int32_t, uint32_t)(10u);
    (void)clock(0x3B0000u);
    R8(SCALER+8) = 0u;
    R32(SCALER) = 0u;
    R8(SCALER_BUSY) = 0u;
    return ok;
}

/* In place of stock's two calls of 0x022B84E8. 0 is its answer for "not done". */
uint32_t pro_movie_scaler_run(uint32_t rec, const void *from, const void *to, void *job) {
    uint32_t r = 0u, got = 0u;
    /* 500 ms, ours never takes longer than about 150. Stock goes on with the next step after a refusal, so this must not run out. */
    for (uint32_t n = 50u; !(S.dead & DEAD_SCALER) && !(got = claim()) && n; --n)
        (void)CALL(0x012B60A4u, int32_t, uint32_t)(10u);
    if (got) {
        r = CALL(0x022B84E8u, uint32_t, uint32_t, const void *, const void *, void *)(rec, from, to, job);
        release();
    }
    return r;
}
/* In place of the thumbnail's scaler call, seven arguments. Refused, the clip goes without a thumbnail. */
uint32_t pro_movie_thumb_scale(uint32_t rec, const void *p, void *a, void *b, void *c, uint32_t d, uint32_t e) {
    if (S.dead) return 0u;
    return CALL(0x022A119Cu, uint32_t, uint32_t, const void *, void *, void *, void *, uint32_t, uint32_t)(rec, p, a, b, c, d, e);
}

/* recmb_enc, for every picture. */
uint32_t pro_movie_mjpeg_submit(uint32_t rec) {
    const Picture *p = (const Picture *)(uintptr_t)(rec+0x128u);
    uint32_t end, i = 0u, now = ticks10();
    done(rec);      /* a picture whose frame never came must not pass for this one */
    /* Never in a clip that stays with the stock codec: its data may need the tail. */
    if (S.clip != 2u && !S.over && !S.dead && __atomic_load_n(&g_missed, __ATOMIC_RELAXED) < GIVE_UP && selected() &&
        (p->format & 0xffffffu) == 0x080802u && p->width == 3840u && p->lines == LINES && chunk(rec, &end)) {
        static Scale j;
        uint32_t ok = 0u;
        for (; i < PICTURES; ++i) {
            uint32_t r = __atomic_load_n(&g_pictures[i].rec, __ATOMIC_ACQUIRE);
            if (!r || now-g_pictures[i].at > STALE) break;
        }
        if (i < PICTURES && claim_next()) {
            __atomic_store_n(&g_pictures[i].rec, 0u, __ATOMIC_RELEASE);
            end += i*PICTURE;
            j = (Scale){.from = 3u, .source = p->address, .pitch = p->pitch*2u, .lines = LINES, .width = 1920u,
                        .target = end, .out_pitch = PITCH, .out_lines = LINES, .out_width = 1920u, .across = 0x10000u, .down = 0x10000u};
            if (!R8(SCALER_BUSY)) ok = scale(&j, R8(R32(rec+0x7670)+0xa8d) != 1u);
            release();
        }
        if (ok) {
            g_pictures[i].source = end;
            g_pictures[i].at = now;
            __atomic_store_n(&g_pictures[i].rec, rec, __ATOMIC_RELEASE);
            __atomic_store_n(&g_missed, 0u, __ATOMIC_RELAXED);
        } else { COUNT(S.errors); COUNT(g_missed); }    /* a stop or a switch-off may be queued behind many pictures */
    }
    return CALL(0x0233D790u, uint32_t, uint32_t)(rec);
}

/* ---- The JPEG unit, the calls and order of 0x0233C850 ---- */
/* Stock 0x021E1564 polls both bits without an end. 1: the unit is reset. */
static uint32_t jpeg_reset(void) {
    uint32_t w[13] = {0u, 1u}, n = POLLS, m = POLLS;
    uint8_t b[4] = {1u, 0u};
    CALL(0x011FF5F4u, uint32_t, uint32_t *)(w);
    do CALL(0x011FEE80u, void, uint32_t *)(w); while (w[7] != 1u && --n);
    CALL(0x011FED18u, uint32_t, uint32_t *)(w);
    CALL(0x011FEBE0u, uint32_t, uint8_t *)(b);
    do CALL(0x011FEC30u, void, uint8_t *)(b); while (b[0] && --m);
    return n && m;
}

/* recmb_add. One JPEG of S.source. n: its bytes, 0 if it did not fit. Returns 0 if the unit is in use or gave no answer. */
static uint32_t encode(uint32_t rec, uint32_t target, uint32_t *n) {
    static Job j;                           /* the interrupt writes here, so not on the stack */
    static uint8_t luma[64], chroma[64];    /* stock's own tables belong to the thumbnail */
    uint32_t good, ok = 0u;
    *n = 0u;
    if (S.dead || CALL(0x012B6834u, int32_t, uint32_t, int32_t)(JPEG_LOCK, LOCK_MS)) return 0u;
    if (!clock(0x350004u) && !clock(0x100001u)) {
        R8(JPEG_BUSY) = 1u;
        good = jpeg_reset();
        if (good) {
            CALL(0x021CD834u, void, uint32_t, uint8_t *, uint32_t, uint32_t)(0x02706228u, luma, S.quant, 1u);
            CALL(0x021CD834u, void, uint32_t, uint8_t *, uint32_t, uint32_t)(0x027061A8u, chroma, S.quant, 1u);
            j = (Job){.pitch = PITCH/2u, .width = 1920u, .lines = LINES, .source = S.source, .target = target,
                      .limit = FRAME_MAX, .wanted = FRAME_MAX, .load_tables = 1u, .status = 0xffu,
                      .luma = luma, .chroma = chroma, .done = jpeg_ready};
            listen(&g_jpeg_task);
            CALL(0x021E1AF0u, void, Job *)(&j);
            CALL(0x021E16D8u, void, Job *, uint32_t)(&j, R8(R32(rec+0x7670)+0xa8d) != 1u);
            ok = mjpeg_answered(&g_jpeg_task);
            good = jpeg_reset();
            if (R32(JPEG_IRQ)) { CALL(0x011E8CA8u, uint32_t, uint32_t)(R32(JPEG_IRQ)); R32(JPEG_IRQ) = 0u; }
            if (ok && !j.status && j.bytes <= FRAME_MAX) *n = j.bytes;
        }
        if (!good) { (void)__atomic_or_fetch(&S.dead, DEAD_JPEG, __ATOMIC_RELAXED); ok = *n = 0u; }
        R8(JPEG_BUSY) = 0u;
    }
    (void)clock(0x35000Fu);                 /* as 0x021E14F4 */
    (void)clock(0x100000u);
    (void)CALL(0x012B6884u, int32_t, uint32_t)(JPEG_LOCK);
    return ok;
}
#else
/* The symbol list wants every name in every build. Nothing refers to these. */
uint32_t pro_movie_scaler_run(uint32_t rec, const void *from, const void *to, void *job) {
    return CALL(0x022B84E8u, uint32_t, uint32_t, const void *, const void *, void *)(rec, from, to, job);
}
uint32_t pro_movie_thumb_scale(uint32_t rec, const void *p, void *a, void *b, void *c, uint32_t d, uint32_t e) {
    return CALL(0x022A119Cu, uint32_t, uint32_t, const void *, void *, void *, void *, uint32_t, uint32_t)(rec, p, a, b, c, d, e);
}
uint32_t pro_movie_mjpeg_submit(uint32_t rec) { return CALL(0x0233D790u, uint32_t, uint32_t)(rec); }
static void none_left(void) {}
#endif

static uint32_t bounded(uint32_t rec, uint32_t *list, uint32_t length) {
    return pro_movie_chunk_bound(rec, list, length, &S.dropped);
}

/* list: up to five {source, target, length}, ended by source 0. Returns the
 * frame's length for the copy, the chunk's fill count and the size table. */
uint32_t pro_movie_mjpeg_frame(uint32_t rec, uint32_t *list, uint32_t length) {
#ifdef PRO_MOVIE_RAW
    if (pro_movie_raw_frame(rec, list, &length)) return length;
#endif
#ifndef PRO_MJPEG
    return bounded(rec, list, length);      /* without MJPEG only the end check */
#else
    uint32_t first = R32(rec+0x7a0c) == 0u, to = list[1], end, base = 0u, n = 0u;
    if (first) S.clip = S.bad = S.over = 0u;
    if (first ? !selected() : S.clip != 1u) { done(rec); return bounded(rec, list, length); }
    base = chunk(rec, &end);
    S.source = take(rec);
    if (S.source && !S.over && base && !(to & 15u) && to >= base && to+FRAME_MAX+64u <= end) {
        if (first) S.quant = Q_FIRST;
        for (uint32_t i = 0; i < 3u && !n; ++i) {
            if (!encode(rec, to, &n)) break;    /* the unit gave no answer: no second try */
            if (!n || n > FRAME_HIGH) S.quant += S.quant >> (n ? 3 : 1);
            else if (n < FRAME_LOW) S.quant -= S.quant >> 4;
            if (S.quant < Q_MIN) S.quant = Q_MIN;
            if (S.quant > Q_MAX) S.quant = Q_MAX;
        }
    }
    if (S.source) done(rec);
    S.source = 0u;
    if (n) {
        S.last = to; S.bytes = (n+63u) & ~63u; ++S.frames;
        S.clip = 1u; S.bad = 0u; list[0] = 0u;
        return S.bytes;
    }
    COUNT(S.errors);
    if (first) { S.clip = 2u; ++S.skipped; return bounded(rec, list, length); }
    /* From here on no unit is touched, so a stop or a switch-off waits for nothing of ours. */
    if (!S.over && (++S.bad >= GIVE_UP || S.dead)) { S.over = 1u; ++S.ended; pro_movie_end_clip(); }
    list[0] = S.last; list[2] = S.bytes; list[3] = 0u;    /* stock copies the last JPEG again */
    ++S.repeats;
    return bounded(rec, list, S.bytes);
#endif
}

/* In place of the trace call "DMA_S". r7 recorder, r5 length, r11-0x150 the list. */
__asm__(".arm\n.section .text.pro_movie_mjpeg_copy,\"ax\",%progbits\n.global pro_movie_mjpeg_copy\n"
        ".type pro_movie_mjpeg_copy,%function\n.balign 4\npro_movie_mjpeg_copy:\n"
        "push {r4, lr}\n movw r12, #0x52b8\n movt r12, #0x025b\n blx r12\n"
        "mov r0, r7\n sub r1, r11, #0x150\n mov r2, r5\n bl pro_movie_mjpeg_frame\n"
        "mov r5, r0\n pop {r4, pc}\n.size pro_movie_mjpeg_copy, .-pro_movie_mjpeg_copy\n.text\n");

static void word(uint8_t *p, uint32_t v) {
    for (uint32_t i = 0; i < 4u; ++i, v >>= 8) p[i] = (uint8_t)v;
    __asm__ volatile("dsb\n mcr p15, 0, %0, c7, c14, 1\n dsb" :: "r"(p) : "memory");
}

static uint32_t tag(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

#ifdef PRO_MOVIE_RAW
/* Big-endian picture size of the track, both 16.16, 80 bytes after its name tkhd. Playback looks at this size and not at
 * the codec's name (0x0433B59C): with a size of its own list it would give the RAW data to its H.265 decoder.
 * codec: the picture track's stsd. Its own tkhd is the last one before it, whatever the order of the tracks. */
static uint32_t track_size(uint8_t *out, uint8_t *codec, uint32_t size) {
    for (uint8_t *p = codec-88; p >= out+4; --p) {
        if (tag(p) != 0x64686b74u) continue;                             /* tkhd */
        if (p[4]) return 0u;                                             /* version 1 has other places */
        for (uint32_t i = 0; i < 8u; ++i) p[80u+i] = (uint8_t)((i & 3u) > 1u ? 0u : size >> (24u-8u*(i-(i >> 2)*2u)));
        __asm__ volatile("dsb\n mcr p15, 0, %0, c7, c14, 1\n mcr p15, 0, %1, c7, c14, 1\n dsb" :: "r"(p+80), "r"(p+87) : "memory");
        return 1u;
    }
    return 0u;
}
#endif

/* The header was built for the stock codec. Same length, two names changed. */
uint32_t pro_movie_mjpeg_header(uint32_t atoms, uint8_t *out, uint32_t limit) {
    uint32_t r = CALL(0x011ADB08u, uint32_t, uint32_t, uint8_t *, uint32_t)(atoms, out, limit);
    uint32_t jpeg = S.clip == 1u;
    S.clip = S.bad = S.over = 0u;
    none_left();
#ifdef PRO_MOVIE_RAW
    const uint32_t raw = pro_movie_raw_header(), name = raw ? 0x77726667u : jpeg ? 0x6765706au : 0u;   /* gfrw, jpeg */
    if (!name || !out) return r;
#else
    const uint32_t name = 0x6765706au;                                  /* jpeg */
    if (!jpeg || !out) return r;
#endif
    for (uint32_t i = 0x100u; i < 0x400u; ++i) {
        uint8_t *p = out+i;
        if (tag(p) != 0x64737473u) continue;                             /* stsd */
        if (tag(p+16) != 0x31637661u && tag(p+16) != 0x31637668u) break; /* avc1, hvc1 */
        for (uint32_t k = 98u; k < 104u; ++k)
            if (tag(p+k) == 0x43637661u || tag(p+k) == 0x43637668u) word(p+k, 0x65657266u); /* avcC, hvcC: free */
        word(p+16, name);
#ifdef PRO_MOVIE_RAW
        if (raw && !track_size(out, p, raw)) ++S.unsized;
#endif
        ++S.headers;
        break;
    }
    return r;
}
