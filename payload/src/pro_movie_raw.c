/* SPDX-License-Identifier: GPL-2.0-only
 * Compressed RAW movies. RECORD MODE: RAW 4K to 25p, RAW 3K and RAW 2.3K to 29.97p.
 *
 * The recorder reads each sensor frame from one of ten buffers, 3887 x 2208
 * samples of 16 bits, and gives the buffer back at 0x023392B4. The unit that
 * compresses still RAW files (0x021E7270 to 0x021E74D4) is not used by any
 * recorder step. So:
 *
 *   0x023392B4 the recorder is done with a sensor buffer -> keep it for now
 *   0x0233DFF4 before a coded frame is copied -> compress the oldest kept
 *              buffer to where that frame would go, then give the buffer back
 *   0x0233BC48 when the MOV header is written -> name the track "gfrw", give it the RAW size
 *   0x024D4C74 the sensor's buffers are set up again -> forget those we hold
 *
 * Only with a 4K 16:9 setting. Full HD has no such ring of sensor buffers.
 * RAW 4K (3840 x 2166) and RAW 3K are compressed more, to about 84 and 56 MB/s at every rate.
 * If the card falls behind, their pictures get smaller step by step before stock's buffers are full.
 * They run in four tasks: 0x26 (recmb_rsz) gives buffers back, 0x2B (recmb_adds)
 * stores pictures, 0x2C (recmb_mdia) writes the header, and the sensor's task sets
 * the buffers up. So each can come while another is in the middle, also on another core:
 *   - the list of kept buffers and the state of the clip change only under S.lock,
 *     stock's lock for a few instructions. Nothing waits or calls stock inside it
 *   - a buffer leaves the list before it is compressed and is given back by the
 *     task that compressed it. S.busy names it; nobody else gives it back
 *   - buffers are given back after the lock, from a copy of the numbers
 * The stock encoder keeps running and paces the clip. Sound, index, large files and the stop for
 * a slow card stay stock. A sample in the file is a 64-byte ProRawFrame and then
 * the bytes a still RAF would hold for a picture of that size. tools/movie_raw.py
 * turns the clip into DNG files. No player shows it.
 *
 * The first frame decides for the clip. If it fails the clip is a stock one.
 * A later failure writes a ProRawFrame with no picture. */
#include <stdint.h>
#ifdef PRO_MOVIE_RAW
#include "pro_movie_raw.h"
#include "pro_movie_limit.h"
#include "pro_native_menus.h"
#include "pro_hil_bridge.h"

#define R8(a)  (*(volatile uint8_t *)(uintptr_t)(a))
#define R32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define CALL(a, r, ...) ((r (*)(__VA_ARGS__))(uintptr_t)(a))

enum {
    ROW_4K = 8, ROW_2K = 9, ROW_3K = 10, BLOCK = 0x02D64EC0, ENGINE = 0x02954680,
    RING_USED = 0x035059C0, RING_COUNT = 0x02DA5730, RING_ROWS = 0x03440E90,
    PITCH = 8192, ROW_BYTES = 7774, LINES = 2208, SLOTS = 10,
    KEEP = 3,               /* sensor buffers held at most, of ten */
    IDLE = 8,               /* after this many frames without a session the clip is over */
    GIVE_UP = 4,            /* failures in a row before the unit is left alone */
    GIVE_UP_CLIP = 8,       /* the same for a whole clip: each can cost the recorder 200 ms */
    LOCK = 10,              /* stock's lock for the unit */
    RESET_US = 10000, RESET_TRIES = 10000,      /* the unit's reset, at most */
    LOST = 0xffffffff,      /* S.busy: the ring was set up again, the buffer isn't ours any more */
    READY = 0x8000,         /* our own event flag. The recorder waits for 0x02, 0x40 and 0x30: the card's answers are 0x10 and 0x20 */
    AHEAD = 4,              /* pictures between stock's question for room and the copy, at most */
    SECOND_KIB = 32,        /* for each picture its share of the sound and what stock writes for every second, at most 600 KB */
    BUDGET = 2304,          /* bytes for 768 x 6 samples, 4 bits a sample */
    BUDGET_MIN = 1440,      /* 2.5 bits: below this pictures of a noisy scene get worse, not much smaller */
    BUDGET_SLOW = 1152,     /* 2 bits, only while the card is behind */
    SECONDS_USED = 0x02FCF948,  /* stock's count of its eight one-second buffers in use: 0x0232FDD0 up, 0x0232DD18 down */
    DEPTH_16 = 2, WAIT_MS = 100, MAGIC = 0x57524647 /* GFRW */
};
enum { CLOSED = 0, OPEN = 2, DONE = 4, FAILED = 5 };       /* states of the unit's driver */

/* Stock job for the unit, 0x021E756C. */
typedef struct {
    uint8_t lossless, a, depth, b;
    uint32_t pitch, coded, rows, width, height, c[2], budget[2], limit;
    uint32_t d[3];
    uint64_t source, target;
    void (*done)(void);
    uint32_t e;
} Job;
typedef struct { uint8_t ok, a[23]; uint32_t bytes; uint8_t over, b[7]; } Result;
_Static_assert(__builtin_offsetof(Job, budget) == 0x20 && __builtin_offsetof(Job, limit) == 0x28 &&
               __builtin_offsetof(Job, source) == 0x38 && __builtin_offsetof(Job, done) == 0x48, "job");
_Static_assert(__builtin_offsetof(Result, bytes) == 0x18 && __builtin_offsetof(Result, over) == 0x1c, "result");

/* In the file before every frame. Little endian. */
typedef struct {
    uint32_t magic;
    uint16_t version, head;
    uint16_t width, height, x, y;           /* place in the 3887 x 2208 sensor frame */
    uint32_t bytes;                         /* compressed picture after this record, 0 = none */
    uint32_t frame, sensor;                 /* number in the clip, number of the sensor frame */
    int32_t lead;                           /* sensor frames this one is ahead of the stock picture */
    uint32_t us;                            /* time in the unit */
    uint16_t budget, slot;
    uint32_t c[6];
} ProRawFrame;
_Static_assert(sizeof(ProRawFrame) == 64, "frame record");

/* Read over USB after a clip. */
typedef struct {
    uint32_t clip, open;                    /* clip: 1 RAW, 2 the stock codec after all */
    uint32_t frames, missing, errors, headers;
    uint32_t sensor, skipped, held;         /* sensor frames seen, given back unused, held now */
    uint32_t bytes, last_us, max_us, why;   /* why: line of the last failure */
    uint32_t bad, idle;                     /* the unit's failures in a row, sensor frames without a session in a row */
    int32_t lead;
    uint32_t row;                           /* RECORD MODE of the clip */
    uint32_t failed;                        /* pictures the unit failed on in this clip */
    struct { uint64_t address; uint32_t slot, sensor; } keep[KEEP];
    uint32_t number[SLOTS];
    uint32_t live, task;                    /* live: a RAW clip is running, no sensor frame without a session since */
    uint32_t lock;                          /* stock's short lock, 0 free */
    uint32_t busy;                          /* buffer being compressed, its number + 1 */
    uint32_t broken;                        /* the unit did not finish a reset: not used again before a restart */
    uint32_t ordinary;                      /* clips that became ordinary ones although RAW was set */
    uint32_t file, put;                     /* the file being recorded, the KiB it needs up to now */
    uint32_t budget, fps;                   /* for the next picture of this clip, pictures a second */
    uint32_t used, slow;                    /* most one-second buffers in use, pictures made smaller for the card */
    ProRawFrame record __attribute__((aligned(64)));
} ProMovieRaw;
ProMovieRaw g_pro_movie_raw;
#define S g_pro_movie_raw
#define FAIL() (S.why = __LINE__, ++S.errors, 0u)

/* Stock's lock for short work between cores, 0x012B8F14 and 0x012B8F60. No interrupt and no other task on this core meanwhile. */
static uint32_t lock(void) { return CALL(0x012B8F14u, uint32_t, volatile uint32_t *)(&S.lock); }
__attribute__((noinline)) static void unlock(uint32_t old) { CALL(0x012B8F60u, void, volatile uint32_t *, uint32_t)(&S.lock, old); }

/* Buffers to give back after the lock. */
typedef struct { uint32_t n, slot[KEEP]; } Back;

/* Lock held. The oldest kept buffer leaves the list. */
static void drop_oldest(Back *b) {
    if (S.held > KEEP) S.held = 0u;
    if (!S.held) return;
    if (b->n < KEEP) b->slot[b->n++] = S.keep[0].slot;
    --S.held;
    for (uint32_t i = 0; i < S.held; ++i) S.keep[i] = S.keep[i+1];
}

static void drop_all(Back *b) { while (S.held) { drop_oldest(b); ++S.skipped; } }

static void give_back(uint32_t slot) { CALL(0x0239E1ECu, void, uint32_t)(slot); }

/* Not under the lock: stock sends a message. */
__attribute__((noinline)) static void send(const Back *b) {
    for (uint32_t i = 0; i < b->n; ++i) {
        uint32_t row = RING_ROWS+64u*b->slot[i];
        if (R8(RING_USED) == 1u && R32(RING_COUNT) == SLOTS && R8(row+0x38u)) give_back(b->slot[i]);
    }
}

/* What each row records, as places in the sensor frame. Widths are whole 768 blocks, heights whole
 * groups of six rows, corners even so the colour order stays. All three share one centre.
 * rates: how many of the stock rate codes are allowed from 1 on. 1 is 23.98p, 2 is 24p, 3 is 25p, 4 is 29.97p
 * (stock's names, 0x0102DFDC, 0 is 20p). */
/* RAW 4K has six lines more than UHD: a size of Playback's own list would give the RAW data to its H.265 decoder. */
#define LINES_4K 2166
_Static_assert(LINES_4K != 2160, "3840 x 2160 is a size Playback has");
/* budget: bytes for 768 x 6 samples, 2304 is 4 bits a sample and 1824 is 3.17. most: bytes a picture may have before the
 * next one gets a smaller budget, 0 = the budget stays. Both are for 24p and shrink at faster rates, so that the card
 * gets the same: 84 MB/s for a V90 card, 56 for a V60 card. */
static const struct { uint16_t w, h, x, y, rates, budget; uint32_t most; } k_area[] = {
    {3840, LINES_4K, 24, 20, 3, 1824, 3500000}, {2304, 1296, 792, 456, 4, BUDGET, 0}, {3072, 1728, 408, 240, 4, 1824, 2350000},
};

static uint32_t wanted(void) {
    uint32_t v = gfx_pro_native_menus_get_val(PRO_MENU_PRO_RECORD_MODE);
    return v >= ROW_4K && v <= ROW_3K && k_area[v-ROW_4K].rates;
}

uint32_t pro_movie_raw_ordinary(uint32_t *state) {
    *state = S.broken ? 2u : S.clip == 2u;
    return S.ordinary;
}

/* Pictures a second of the rate that is set. */
static uint32_t fps(void) { uint32_t r = R8(BLOCK+0x6e); return r == 4u ? 30u : r == 3u ? 25u : 24u; }

/* 4K 16:9 at a rate of the table. +0x573 at 1 records Full HD instead. */
static uint32_t chosen(void) {
    uint32_t v = gfx_pro_native_menus_get_val(PRO_MENU_PRO_RECORD_MODE);
    return v >= ROW_4K && v <= ROW_3K && R8(BLOCK) == 44u && R8(BLOCK+0x6c) == 8u && R8(BLOCK+0x573) != 1u &&
           R8(BLOCK+0x6e)-1u < k_area[v-ROW_4K].rates && R8(BLOCK+0x70) == 2u ? v : 0u;
}

/* The same with the sensor's ten movie buffers in use. */
static uint32_t selected(void) {
    uint32_t v = chosen();
    return v && R8(RING_USED) == 1u && R32(RING_COUNT) == SLOTS ? v : 0u;
}

/* The live picture is the stock UHD crop, 3868 x 2176 at (10, 16) of the sensor frame. RAW 4K keeps
 * 99.3 % of it and gets no line. Not while a clip falls back to the stock codec, and not with the
 * digital stabiliser (+0xc1 at 6): stock then shows a crop 1.104 times tighter that also moves, 0x0236C14C. */
uint32_t pro_movie_raw_line(int w, int h, int *x, int *y, int *lw, int *lh) {
    int off = w*9-h*16;
    uint32_t v = chosen();
    if (S.clip == 2u || off > w/8 || off < -(w/8) || v < ROW_2K || R8(BLOCK+0xc1) == 6u) return 0u;
    v -= ROW_4K;
    *x = w*(k_area[v].x-10)/3868; *lw = w*k_area[v].w/3868;
    *y = h*(k_area[v].y-16)/2176; *lh = h*k_area[v].h/2176;
    return 1u;
}

uint32_t pro_movie_raw_rate(void) {
    static const uint16_t k[] = {680, 310, 460};        /* `most`, or 5 % above 4 bits, and the sound */
    uint32_t v = chosen();
    return v ? k[v-ROW_4K]*(k_area[v-ROW_4K].most ? 24u : fps())/24u : 0u;
}

/* Bytes a picture may have. Real pictures start above the budget. */
static uint32_t largest(uint32_t v) { return k_area[v-ROW_4K].w/768u*(k_area[v-ROW_4K].h/6u)*(BUDGET+BUDGET/4u); }

/* Do n more pictures fit into the file? Its limit is the card's free space when it began. 2 MiB stay for the index. */
static uint32_t file_room(uint32_t file, uint32_t put, uint32_t v, uint32_t n) {
    uint32_t most = R32(file+0x123bcu) << 22 | R32(file+0x123b8u) >> 10;
    return put+n*(largest(v)/1024u+SECOND_KIB)+2048u <= most;
}

/* In place of stock's two calls of 0x0233305C before each picture: 0 ends the clip as a full card does. Stock asks with the
 * length of its own coded picture, and counts a second only once the card has it. A second that doesn't fit then is dropped
 * as a whole, 0x0233B91C. Ours counts its own pictures, and those between this question and the copy. */
uint32_t pro_movie_raw_space(uint32_t rec) {
    uint32_t file = R32(rec+0x7674u), next = selected(), v, put, old = lock();    /* the copy can start a clip meanwhile */
    v = S.clip == 1u && S.live ? S.row : S.clip == 2u ? 0u : next;
    put = S.live && S.file == file ? S.put : 0u;
    unlock(old);
    if (v && !file_room(file, put, v, AHEAD)) return 0u;
    return CALL(0x0233305Cu, uint32_t, uint32_t)(rec);
}

/* In place of the stock call that gives a sensor buffer back. */
void pro_movie_raw_keep(uint32_t slot, uint32_t rec) {
    const volatile uint32_t *p = (const volatile uint32_t *)(uintptr_t)(rec+0x38u);
    const uint32_t session = R32(rec+0x7670u);
    const uint32_t fits = slot < SLOTS && selected() && p[7] == PITCH && p[8] == ROW_BYTES && p[9] == LINES && p[3] <= 1u && !(p[2] & 15u);
    const uint64_t address = (uint64_t)p[3] << 32 | p[2];
    uint32_t kept = 0u;
    Back b = {0u};
    uint32_t old = lock();
    ++S.sensor;
    if (slot < SLOTS) S.number[slot] = S.sensor;
    /* Stock can't hand out a buffer we hold. If it does, the ring was set up again. */
    for (uint32_t i = 0; i < S.held && i < KEEP; ++i) if (S.keep[i].slot == slot) S.held = 0u;
    if (S.busy == slot+1u) S.busy = LOST;
    /* Only frames of a recording have a session. Those after the stop wait for the last coded pictures. */
    if (!session) {
        S.live = 0u;
        /* clip and open stay: the last coded pictures and the header can come later than this */
        if (++S.idle >= IDLE) { drop_all(&b); if (S.clip == 2u) S.clip = 0u; }
    } else {
        if (S.idle) drop_all(&b);               /* a new clip: nothing of the last one */
        S.idle = 0u;
        if (S.clip == 2u || !fits) drop_all(&b);
        else {
            if (S.held+(S.busy != 0u) >= KEEP) { drop_oldest(&b); ++S.skipped; }
            S.keep[S.held].address = address;
            S.keep[S.held].slot = slot;
            S.keep[S.held++].sensor = S.sensor;
            kept = 1u;
        }
    }
    unlock(old);
    send(&b);
    if (!kept) give_back(slot);
}

/* In place of stock's call of 0x024D3588 in 0x024D4C38: a mode change sets the ring up again and clears its use counts.
 * Nothing is ours any more, and the numbers must not go back: they belong to new frames. */
void pro_movie_raw_ring(void) {
    uint32_t old = lock();
    S.held = 0u;
    if (S.busy) S.busy = LOST;
    unlock(old);
    CALL(0x024D3588u, void, void)();
}

/* r0 slot, r9 recorder. */
__asm__(".arm\n.section .text.pro_movie_raw_release,\"ax\",%progbits\n.global pro_movie_raw_release\n"
        ".type pro_movie_raw_release,%function\n.balign 4\npro_movie_raw_release:\n"
        " mov r1, r9\n b pro_movie_raw_keep\n.size pro_movie_raw_release, .-pro_movie_raw_release\n.text\n");

/* The 54 MHz counter and 10 ms count the still RAW observer reads. */
static uint32_t now(void) {
    uint32_t t, c;
    do { t = R32(PRO_HIL_HW_TICK10MS_ADDR); c = R32(PRO_HIL_HW_TMR7_CUR_ADDR); } while (t != R32(PRO_HIL_HW_TICK10MS_ADDR));
    return t*10000u+(PRO_HIL_HW_TMR7_54MHZ_RELOAD-c)/54u;
}

/* The unit's driver calls this, in its interrupt. */
static void ready(void) { if (S.task) CALL(0x012B65ACu, void, uint32_t, uint32_t)(S.task, READY); }

static void clear(void) { CALL(0x012B6674u, void, uint32_t)(~(uint32_t)READY); }     /* keeps the task's other flags */

static void listen(void) { S.task = 0u; clear(); S.task = CALL(0x012B6094u, uint32_t, void)() & 0xffu; }

static void raw_wait(void) {
    uint32_t got = 0u;
    (void)CALL(0x012B64BCu, uint32_t, uint32_t, uint32_t *, int32_t)(READY, &got, WAIT_MS);
    S.task = 0u;
    clear();
}

/* Stock's open, 0x021E7270, without its own wait for lock 10: that has no time limit, and a photo may have the unit.
 * The same five instructions, then stock's code after the lock call. unit_free() holds the lock by then. Close gives it back. */
int32_t pro_movie_raw_open(void (*done)(void));
__asm__(".arm\n.section .text.pro_movie_raw_open,\"ax\",%progbits\n.global pro_movie_raw_open\n"
        ".type pro_movie_raw_open,%function\n.balign 4\npro_movie_raw_open:\n"
        " push {r4, r5, r6, r7, fp, lr}\n add fp, sp, #0x14\n sub sp, sp, #0x10\n mov r6, r0\n"
        " movw r12, #0x7294\n movt r12, #0x021e\n bx r12\n.size pro_movie_raw_open, .-pro_movie_raw_open\n.text\n");

/* Stock's job start 0x021E76D8 and close 0x021E74D4 without their own call of the reset 0x021E7228: it waits for the unit
 * with no time limit. reset() does that first, then stock goes on after its call, with the same registers and frame. */
int32_t pro_movie_raw_start(Job *job, uint32_t flag);
void pro_movie_raw_close(void);
__asm__(".arm\n.section .text.pro_movie_raw_start,\"ax\",%progbits\n.global pro_movie_raw_start\n"
        ".type pro_movie_raw_start,%function\n.balign 4\npro_movie_raw_start:\n"
        " push {r4, r5, r6, r7, fp, lr}\n add fp, sp, #0x14\n sub sp, sp, #0x10\n mov r5, r1\n mov r7, r0\n"
        " movw r12, #0x7728\n movt r12, #0x021e\n bx r12\n.size pro_movie_raw_start, .-pro_movie_raw_start\n"
        ".section .text.pro_movie_raw_close,\"ax\",%progbits\n.global pro_movie_raw_close\n"
        ".type pro_movie_raw_close,%function\n.balign 4\npro_movie_raw_close:\n"
        " push {r4, r5, fp, lr}\n add fp, sp, #0xc\n"
        " movw r12, #0x7504\n movt r12, #0x021e\n bx r12\n.size pro_movie_raw_close, .-pro_movie_raw_close\n.text\n");

/* The unit's reset, 0x021E7228, with a limit. */
static uint32_t reset(void) {
    uint8_t bits[4] = {1u, 0u, 0u, 0u};
    uint32_t begin = now(), tries = RESET_TRIES;
    if (S.broken) return 0u;
    CALL(0x021E68CCu, void, uint8_t *)(bits);
    do CALL(0x021E694Cu, void, uint8_t *)(bits); while (bits[0] && --tries && now()-begin < RESET_US);
    if (!bits[0]) return 1u;
    S.broken = 1u;
    return FAIL();
}

static uint32_t unit_free(void) {
    if (S.broken || R8(ENGINE) != CLOSED || CALL(0x012B6834u, int32_t, uint32_t, int32_t)(LOCK, 0)) return 0u;
    if (R8(ENGINE) == CLOSED) return 1u;
    CALL(0x012B6884u, int32_t, uint32_t)(LOCK);
    return 0u;
}

/* The budget a clip begins with, and may go back to. */
static uint32_t full_budget(uint32_t a, uint32_t f) { return k_area[a].most ? k_area[a].budget*24u/f & ~15u : k_area[a].budget; }

/* The budget after a picture of n bytes, 0 = lost. Noise can make a picture larger than its budget. */
static uint32_t next_budget(uint32_t b, uint32_t a, uint32_t f, uint32_t n) {
    const uint32_t full = full_budget(a, f), most = k_area[a].most*24u/f;
    if (!most) return full;
    if (!n) b = b*3u/4u;
    else if (n > most) b = b*(most >> 8)/(n >> 8);
    else b += ((full-b)/16u+15u) & ~15u;    /* back within about a second */
    b &= ~15u;
    return b < BUDGET_MIN ? BUDGET_MIN : b > full ? full : b;
}

/* The card is behind: more than three of the eight one-second buffers wait or fill. Stock ends the clip when it needs a
 * ninth. From the fourth on pictures get smaller, down to 2 bits a sample, and larger again once the card has caught up. */
static uint32_t slow_budget(uint32_t b, uint32_t a, uint32_t f, uint32_t used) {
    const uint32_t full = full_budget(a, f);
    uint32_t cap;
    if (!k_area[a].most || used <= 3u || used > 8u) return b;       /* above 8: not stock's count */
    cap = (full-(full-BUDGET_SLOW)*((used > 7u ? 7u : used)-3u)/4u) & ~15u;
    return b < cap ? b : cap;
}

/* A RAW clip stays on the card it began on. Stock goes on with the other card when the first is full, and the seconds it
 * counts with belong to its own bit rate. The other card gets no frames, 0x02331FA4, and the clip no more than this card has,
 * 0x02333650. Before every picture: a card change fills these numbers in again (0x02333F4C). */
static void one_card(uint32_t rec) {
    uint32_t s = R32(rec+0x7670u), at = s ? R8(s+0xad8u) : 2u, own;
    if (at > 1u) return;                /* both cards at once: stock's own choice */
    R32(s+(at ? 0xac8u : 0xaccu)) = 0u;
    own = R32(s+(at ? 0xaccu : 0xac8u));
    if (!own) own = 1u;                 /* stock takes a total of 0 for no limit */
    if (R32(s+0xac4u)-1u >= own) R32(s+0xac4u) = own;
}

/* One picture through the unit, the calls and order of 0x022B944C. Returns its bytes, or 0. Lock 10 is ours.
 * A function of its own, so that no address of a stock call is kept on the stack: the build check reads every call. */
__attribute__((noinline)) static uint32_t compress(uint32_t rec, uint64_t source, uint32_t target, uint32_t w, uint32_t h, uint32_t budget, uint32_t limit) {
    Job j = {.depth = DEPTH_16, .pitch = PITCH/2u, .coded = w, .rows = h, .width = w, .height = h,
             .budget = {budget, budget}, .limit = limit, .source = source, .target = target,
             .done = ready};
    Result r = {.ok = 0u};
    uint32_t bytes = 0u, begin = now();
    listen();
    if (pro_movie_raw_open(ready)) FAIL();
    raw_wait();
    if (R8(ENGINE) == OPEN) {
        if (reset()) {
            listen();
            if (pro_movie_raw_start(&j, R8(R32(rec+0x7670u)+0xa8du) != 1u)) FAIL();
            raw_wait();
        }
        if (R8(ENGINE) == DONE && !CALL(0x021E7360u, int32_t, Result *)(&r) && r.ok == 1u && !r.over && r.bytes <= limit)
            bytes = r.bytes;
        else FAIL();
    } else FAIL();
    R8(ENGINE) = FAILED;        /* its interrupt starts nothing from here on */
    (void)reset();              /* a job that never ended is stopped here and can't write later */
    pro_movie_raw_close();
    S.last_us = now()-begin;
    if (S.last_us > S.max_us) S.max_us = S.last_us;
    return bytes;
}

/* list: up to five {source, target, length}, ended by source 0. */
uint32_t pro_movie_raw_frame(uint32_t rec, uint32_t *list, uint32_t *length) {
    uint32_t frame = R32(rec+0x7a0cu), c = R32(rec+0x7678u), to = list[1], slot = R32(rec+0x7a04u);
    uint32_t n = 0u, room, a, budget, used, v = frame ? 0u : selected(), fresh, have, ours, raw, fits, sensor = 0u, from = 0u, file = R32(rec+0x7674u);
    uint64_t address = 0u;
    ProRawFrame *f = &S.record;
    Back b = {0u};
    uint32_t old = lock();
    /* A new clip, whatever the last one left. With live set it is the next file of a split clip. */
    fresh = !frame && !(S.clip == 1u && S.live);
    if (fresh) {
        S.open = 0u; S.live = v != 0u; S.clip = v ? 1u : 0u; S.row = v;
        S.fps = fps(); S.budget = v ? full_budget(v-ROW_4K, S.fps) : 0u; S.used = S.slow = 0u;
        if (!v && wanted()) { S.clip = 2u; ++S.ordinary; }      /* RAW is set, but not at this size or rate */
        S.frames = S.missing = S.errors = S.skipped = S.max_us = S.why = S.bad = S.failed = 0u;
    }
    if (!frame || S.file != file) { S.file = file; S.put = 0u; }
    if (S.clip != 1u) { drop_all(&b); unlock(old); send(&b); return 0u; }
    a = S.row-ROW_4K;
    used = R32(SECONDS_USED);
    if (used <= 8u && used > S.used) S.used = used;
    budget = slow_budget(S.budget, a, S.fps, used);
    if (budget != S.budget) ++S.slow;
    have = S.held != 0u;
    if (have) {     /* ours alone from here */
        address = S.keep[0].address; from = S.keep[0].slot; sensor = S.keep[0].sensor;
        S.busy = from+1u;
        drop_oldest(&b); b.n = 0u;
        S.lead = slot < SLOTS ? (int32_t)(sensor-S.number[slot]) : 0;
    }
    unlock(old);
    fits = file_room(file, S.put, S.row, 1u);
    if (!fits) pro_movie_end_clip();        /* pro_movie_raw_space ends it before that */
    room = R32(c+0x90u)+R32(c+0xa0u)-to;
    if (room > R32(c+0xa0u)) room = 0u;
    *f = (ProRawFrame){.magic = MAGIC, .version = 1u, .head = 64u, .width = k_area[a].w, .height = k_area[a].h,
                       .x = k_area[a].x, .y = k_area[a].y, .frame = frame, .budget = (uint16_t)budget};
    if (have) {
        uint32_t limit = largest(S.row);
        f->sensor = sensor; f->slot = (uint16_t)from; f->lead = S.lead;
        /* A unit in use, by the last photo, is no failure of the unit: this picture is left out, the next one tried. */
        if (!(to & 15u) && room >= limit+128u && fits && S.bad < GIVE_UP && S.failed < GIVE_UP_CLIP && unit_free()) {
            n = compress(rec, address+f->y*(uint32_t)PITCH+f->x*2u, to+64u, f->width, f->height, budget, limit);
            S.budget = next_budget(budget, a, S.fps, n);
            if (n) S.bad = 0u; else { ++S.bad; ++S.failed; }
        } else (void)FAIL();
    } else (void)FAIL();
    old = lock();
    ours = have && S.busy == from+1u;
    S.busy = 0u;
    if (have && !ours) { n = 0u; (void)FAIL(); }       /* the ring was set up again meanwhile: the picture can be half a new one */
    if (!n && fresh) { S.clip = 2u; S.live = 0u; ++S.ordinary; drop_all(&b); }
    else { S.open = 1u; if (n) ++S.frames; else ++S.missing; }
    raw = S.clip == 1u;
    unlock(old);
    if (raw) one_card(rec);
    send(&b);
    if (ours) { b.n = 1u; b.slot[0] = from; send(&b); }
    if (!n && fresh) return 0u;
    f->bytes = n; f->us = S.last_us; S.bytes = n;
    if (room < 64u) { list[0] = 0u; *length = 0u; return 1u; }
    for (uint32_t i = 0; i < 64u; i += 32u)
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"((uint8_t *)f+i) : "memory");
    __asm__ volatile("dsb" ::: "memory");
    list[0] = (uint32_t)(uintptr_t)f; list[2] = 64u; list[3] = 0u;      /* stock copies the record */
    *length = 64u+((n+63u) & ~63u);
    S.put += (*length+1023u)/1024u+SECOND_KIB;
    return 1u;
}

uint32_t pro_movie_raw_header(void) {
    Back b = {0u};
    uint32_t old = lock(), a = S.row-ROW_4K, raw = S.clip == 1u && S.open && a < 3u ? (uint32_t)k_area[a].w << 16 | k_area[a].h : 0u;
    drop_all(&b);       /* not the one being compressed */
    S.open = 0u;
    if (S.clip == 2u) S.clip = 0u;
    unlock(old);
    send(&b);
    if (raw) ++S.headers;
    return raw;
}

uint32_t pro_movie_raw_broken(void) { return S.broken; }

/* Stock's only calls of 0x022B944C and 0x022B9668, the two photo steps that use the unit: RAW compression, and reading such a RAW
 * for a conversion. Both wait for the unit's reset without a limit. While it hangs they aren't called. The callers have cleared
 * their result before, so stock goes on as after a unit that would not open: error 0x0B or 0x0C of its own. */
uint32_t pro_movie_raw_pack(uint32_t rec, uint32_t job) { return S.broken ? 0u : CALL(0x022B944Cu, uint32_t, uint32_t, uint32_t)(rec, job); }
uint32_t pro_movie_raw_unpack(uint32_t rec, uint32_t job) { return S.broken ? 0u : CALL(0x022B9668u, uint32_t, uint32_t, uint32_t)(rec, job); }
#else
/* The symbol list wants the names in every build. Nothing refers to them. */
uint32_t g_pro_movie_raw;
void pro_movie_raw_release(uint32_t slot) { ((void (*)(uint32_t))(uintptr_t)0x0239E1ECu)(slot); }
uint32_t pro_movie_raw_space(uint32_t rec) { return ((uint32_t (*)(uint32_t))(uintptr_t)0x0233305Cu)(rec); }
void pro_movie_raw_ring(void) { ((void (*)(void))(uintptr_t)0x024D3588u)(); }
uint32_t pro_movie_raw_pack(uint32_t rec, uint32_t job) { return ((uint32_t (*)(uint32_t, uint32_t))(uintptr_t)0x022B944Cu)(rec, job); }
uint32_t pro_movie_raw_unpack(uint32_t rec, uint32_t job) { return ((uint32_t (*)(uint32_t, uint32_t))(uintptr_t)0x022B9668u)(rec, job); }
#endif
