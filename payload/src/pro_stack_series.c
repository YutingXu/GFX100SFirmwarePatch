/* SPDX-License-Identifier: GPL-2.0-only
 * The camera side of pro_stack_merge.h, for 2.13. See pro_stack_series.h.
 *
 * - The photos of the series are opened for reading only. Nothing here can write or delete a file.
 * - A series that does not fit changes nothing: the photo is converted as usual, and
 *   pro_ser_notice says why. Once the RAW in memory has changed, a failure ends in stock's own
 *   conversion error, and that RAW is refused until stock loads it again, with the mode off too.
 * - A merge turns its mode off.
 * - The work memory is the place stock keeps for a later step of the same conversion (class 0x23,
 *   264 MB at 0x40000000, always visible to the processor). It comes from stock's allocator without
 *   waiting and goes back before stock's step starts.
 * - No hook on power, battery, heat or sleep. While it waits for the card and before every piece,
 *   the merge reads stock's own marks. It ends when the camera wants to leave Playback, and when
 *   the power switch, shutter button, play button, card or card door is not as it was at the start.
 *   Stock's event loop (0x01F74FEC) notes these before anything else handles the event. */
#include "pro_stack_series.h"
#include "pro_stk_modes.h"
#include "pro_sd_ready.h"
#include "pro_time.h"
#ifdef PRO_CAPTURE_MERGE
#include "pro_capture.h"
#endif

typedef void (*Answer)(int32_t status, uint32_t value);

#if defined(__arm__) && !defined(PRO_HOST_TEST)
#define PHOTO_NAME 0x03B9C8E0u
#define RD(a)   (*(volatile const uint32_t *)(uintptr_t)(a))
#define RD8(a)  (*(volatile const uint8_t *)(uintptr_t)(a))
#define FN(ret, addr, ...) ((ret (*)(__VA_ARGS__))(uintptr_t)(addr))
#define stock_step   FN(uint32_t, 0x022F6240u, uint32_t *, uint32_t)
#define stock_alloc  FN(uint32_t, 0x02293644u, const void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, void *)
#define stock_free   FN(void, 0x0229263Cu, const void *, uint32_t, uint32_t, uint32_t)
#define stock_block  FN(const uint32_t *, 0x02291B7Cu, const void *, uint32_t, uint32_t)
#define stock_empty_cache FN(uint32_t, 0x02312128u, void)
#define stock_key    FN(uint32_t, 0x01158E40u, uint32_t)            /* 1: this key or switch is on. Only reads */
#define stock_quiet  FN(uint32_t, 0x0210098Cu, void)                /* no photo is taken or saved. Only reads */
#define fs_mounted   FN(uint32_t, 0x012B2664u, uint32_t)
#define fs_open      FN(uint32_t, 0x012B30B4u, Answer, const char *, uint32_t)
#define fs_read      FN(void, 0x012B3190u, Answer, uint32_t, uint32_t, void *)
#define fs_close     FN(void, 0x012B3320u, Answer, uint32_t, uint32_t, uint32_t)
#define fs_seek      FN(void, 0x012B33D8u, Answer, uint32_t, uint32_t, uint32_t, uint32_t)
#define JOB(task) ((const uint32_t *)(uintptr_t)(task)[0])
static inline uint16_t *plane_at(uint32_t a) { return (uint16_t *)(uintptr_t)a; }
static void lines_out(void *at, uint32_t bytes) {       /* write back and drop */
    uintptr_t p = (uintptr_t)at & ~(uintptr_t)63u, end = (uintptr_t)at + bytes;
    for (; p < end; p += 64u) __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
#else
#include "camera_model.h"                               /* tests/ only */
#endif

enum { PLACE = 0x23, KIND = 0x21, PLACE_BYTES = 0x10872FC0,
       PIECE = 32 << 10,                                /* one card request. Every build with this group pays for it */
       ANSWER_MS = 10000, FREE_MS = 2000, NAME_MAX = 40 };

ProSerTrace g_pro_ser_trace;
static uint32_t s_chosen;                               /* mode << 8 | option */
static uint32_t s_notice;
uint32_t pro_ser_notice(void) { return __atomic_load_n(&s_notice, __ATOMIC_ACQUIRE); }

/* ---- menu ---- */

uint32_t pro_ser_mode(void) { return __atomic_load_n(&s_chosen, __ATOMIC_ACQUIRE) >> 8; }
/* STAR TRAILS starts at 4 photos in the menu. 2, from an older build, counts as 4: what the menu shows is what runs. */
static uint32_t offered(uint32_t mode, uint32_t option) { return mode == PRO_SER_TRAILS && option == 1u ? 2u : option; }
uint32_t pro_ser_option(uint32_t mode) {
    const uint32_t c = __atomic_load_n(&s_chosen, __ATOMIC_ACQUIRE);
    return c >> 8 == mode ? offered(mode, c & 255u) : 0u;
}
uint32_t pro_ser_select(uint32_t mode, uint32_t option) {
    static const uint8_t most[] = { 0, PRO_SERIES_ND ? PRO_SER_MOST : 0, PRO_SERIES_HDR, 0,
                                    PRO_SERIES_TRAILS ? PRO_SER_MOST : 0, PRO_SERIES_FOCUS ? PRO_SER_MOST : 0 };
    if (mode >= sizeof most || option > most[mode]) return 0;
    __atomic_store_n(&s_chosen, option ? mode << 8 | offered(mode, option) : 0u, __ATOMIC_RELEASE);
    return 1;
}

/* ---- card ---- */

static volatile uint32_t s_done, s_value;
static volatile int32_t s_status;
static void series_answered(int32_t status, uint32_t value) {
    s_status = status;
    s_value = value;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    s_done = 1u;
}

typedef struct {
    char name[NAME_MAX];
    uint32_t number, digits;                            /* of the opened photo, and where its last digit is */
    uint32_t file, open;                                /* handle, frame + 1 */
    uint32_t dead;                                      /* a request without an answer: it may still come */
} Reader;
static Reader s_reader;                                 /* static: a late answer still finds it */

static uint32_t s_keys, s_event, s_leave, s_missing, s_looked;
#ifdef PRO_CAPTURE_MERGE
#define s_capture g_pro_cap.reading                     /* set only while pro_ser_capture runs or watches */
#define s_swap    g_pro_cap.swap
#else
enum { s_capture = 0, s_swap = 0 };
#endif
enum { SHUTTER_KEYS = 3u << 6 };                        /* S1 and S2 in keys() */
static uint32_t keys(void) {
    /* The first six are one group in stock: KEY_POWER, KEY_RING_OFF, _STDBY, _ON, KEY_PLAY_MODE and
     * KEY_REC_MODE. An event of one clears the others. Then S1, S2, KEY_PLAY, both cards, KEY_DOOR. */
    static const uint16_t id[] = { 6, 0x2004, 0x2005, 0x2006, 0x3000, 0x3001, 7, 8, 0x0A, 0x0E, 0x0F, 0x2032 };
    uint32_t on = 0;
    for (uint32_t i = 0; i < sizeof id / sizeof id[0]; ++i) on |= (stock_key(id[i]) & 1u) << i;
    return on;
}
/* The event the camera's menu task has in hand, if it is about power: that says it even when no state changes. */
static uint32_t power_event(void) {
    const uint32_t id = RD(0x01CB6B70u);
    return id == 6u || id == 0x2004u ? id | (RD(0x01CB6B78u) & 0xffffu) << 16 : 0u;
}
static void looked(void) {
    const uint32_t now = pro_steps(), gap = now - s_looked;
    if (gap > g_pro_ser_trace.unseen) g_pro_ser_trace.unseen = gap;
    s_looked = now;
}
/* 1 when the camera leaves Playback, the dial is on movie, or one of these keys has changed. Stays 1. */
static uint32_t leaving(void *user) {
    (void)user;
    looked();
    const uint32_t now = keys();
    /* The button that took the photos may be let go during a capture. Only a new press counts. */
#ifdef PRO_CAPTURE_MERGE
    if (s_capture) s_keys &= now | ~(uint32_t)SHUTTER_KEYS;
    /* The shutter gate keeps a press during a series from stock, so stock never notes it. The gate says it here. */
    if (s_capture && __atomic_load_n(&g_pro_cap.halt, __ATOMIC_ACQUIRE)) s_leave = 1u;
#endif
    if (RD8(0x01CBFC9Bu) || RD8(0x01CC0036u) || (RD(0x01CBF518u) & 0x04000000u) || now != s_keys) s_leave = 1u;
    const uint32_t event = power_event();
    if (event != s_event) { if (event) s_leave = 1u; s_event = event; }
    return s_leave || g_pro_card_stuck;
}
/* Stock has two places for open files on each card (0x00E31AC0 and 0x00F31AC0), and a photo that finds none is lost.
 * So open only when all four are free: a place stays for the photo, whichever card it goes to. Stock sets both tables
 * once at the start (0x012B2280), cards or not, so one that is missing means no. */
static uint32_t places_free(void) {
    static const uint32_t table[] = { 0x00E7D554u, 0x00F7D554u };
    for (uint32_t i = 0; i < 2u; ++i) {
        const uint32_t at = RD(table[i]);
        if (at < 0x1000u || at >= 0x10000000u || at & 3u || RD(at + 0x1Cu) || RD(at + 0x2Cu)) return 0;
    }
    return 1;
}
static void ask(void) {
    s_done = 0;
    s_status = -1;
    s_value = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
/* No request can be called back, and stock sets no sure limit for one: its card driver (0x011EBFBC) tries
 * again for as long as the card starts, and a call is dropped without a word when the 48 places of the card
 * task are full. So the card never writes to a place that stock can hand out again. It writes to s_landing,
 * which is ours for good, and the card task copies each piece from there and asks for the next one. It does
 * so only while the merge is waiting: giving up and copying exclude each other through `owner`. */
enum { NOBODY, CARD, COPY, GIVEN_UP };
static _Alignas(64) uint8_t s_landing[PIECE];
static struct {
    volatile uint32_t owner, halt, pieces;
    uint8_t *to;
    uint32_t file, left, asked;
} s_move;

static void landed(int32_t status, uint32_t value) {    /* card task */
    uint32_t was = CARD;
    if (!__atomic_compare_exchange_n(&s_move.owner, &was, COPY, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    const uint32_t n = s_move.asked;
    if (status || value != n) { series_answered(status ? status : -1, 0); return; }
    lines_out(s_landing, n);                            /* no old line may hide what the card wrote */
    __builtin_memcpy(s_move.to, s_landing, n);
    s_move.to += n;
    s_move.left -= n;
    ++s_move.pieces;
    if (!s_move.left || s_move.halt) { series_answered(0, 0); return; }
    if (s_move.left < PIECE) s_move.asked = s_move.left;
    lines_out(s_landing, s_move.asked);                 /* and none may land on the next piece */
    const uint32_t file = s_move.file, next = s_move.asked;
    __atomic_store_n(&s_move.owner, CARD, __ATOMIC_RELEASE);
    fs_read(landed, file, next, s_landing);
}

/* Wait for the answer even when the camera wants to stop. A read ends after the piece on its way. The limit
 * is for one answer: it starts again with each piece. */
static uint32_t wait(Reader *r) {
    ProLimit limit = pro_limit(ANSWER_MS);
    const uint32_t start = limit.start;
    uint32_t pieces = s_move.pieces;
    while (!s_done) {
        if (leaving(0)) s_move.halt = 1u;
        if (s_move.pieces != pieces) { pieces = s_move.pieces; limit = pro_limit(ANSWER_MS); }
        else if (pro_limit_over(&limit)) {
            uint32_t was = CARD;
            if (__atomic_load_n(&s_move.owner, __ATOMIC_ACQUIRE) == NOBODY ||       /* not a read */
                __atomic_compare_exchange_n(&s_move.owner, &was, GIVEN_UP, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
        }                                               /* being copied right now: that ends by itself */
        pro_pause();
    }
    const uint32_t took = pro_steps() - start;
    if (took > g_pro_ser_trace.longest) g_pro_ser_trace.longest = took;
    if (!s_done) { r->dead = 1u; g_pro_card_stuck = 1u; return 0; }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return s_status == 0;
}
static void shut(Reader *r) {
    if (!r->open || r->dead) return;
    ask();
    fs_close(series_answered, r->file, 0, 0);
    if (wait(r)) pro_card_give();
    else g_pro_card_stuck = 1u;                         /* the file may still be open */
    r->open = 0;
}
static uint32_t show(Reader *r, uint32_t frame) {
    if (r->open == frame + 1u) return 1;
    shut(r);
    const uint32_t drive = (uint8_t)r->name[0];
    if (r->dead || leaving(0) || r->number + frame > 9999u) return 0;
    for (uint32_t i = 0, n = r->number + (s_swap ? 1u - frame : frame); i < 4u; ++i, n /= 10u) r->name[r->digits - i] = (char)('0' + n % 10u);
    if (fs_mounted(drive) != 4u || !pro_sd_mapped(drive) || !(s_capture || stock_quiet()) || !places_free() || !pro_card_take()) return 0;
    ask();
    r->file = fs_open(series_answered, r->name, 0);      /* 0: read only */
    if (!wait(r)) { if (!r->dead) { s_missing = 1u; pro_card_give(); } return 0; }
    if (!r->file) { g_pro_card_stuck = 1u; return 0; }  /* open, but nobody can close it */
    r->open = frame + 1u;
    g_pro_ser_trace.frame = frame;
    return 1;
}
static uint32_t read_part(void *user, uint32_t frame, uint32_t at, uint32_t bytes, void *to) {
    Reader *r = user;
    if (at & 63u || bytes & 3u || !bytes) return 0;     /* s_landing is all ours: the last line may end anywhere */
    if (!show(r, frame)) return 0;
    ask();
    fs_seek(series_answered, r->file, at, 0, 0);
    if (!wait(r) || leaving(0)) return 0;
    s_move.to = to;
    s_move.file = r->file;
    s_move.left = bytes;
    s_move.asked = bytes < PIECE ? bytes : PIECE;
    s_move.halt = s_move.pieces = 0;
    ask();
    lines_out(s_landing, PIECE);
    __atomic_store_n(&s_move.owner, CARD, __ATOMIC_RELEASE);
    fs_read(landed, r->file, bytes < PIECE ? bytes : PIECE, s_landing);
    const uint32_t ok = wait(r);
    g_pro_ser_trace.reads += s_move.pieces;
    g_pro_ser_trace.kbytes += (bytes - s_move.left) >> 10;
    if (r->dead) return 0;                              /* a late answer finds GIVEN_UP, for good */
    __atomic_store_n(&s_move.owner, NOBODY, __ATOMIC_RELEASE);
    return ok && !s_move.left;
}

/* X:\DCIM\nnnaaaaa\aaaannnn.RAF, as stock keeps it for the photo it converts. */
static uint32_t take_name(Reader *r, const volatile char *from) {
    static const char tail[] = ".RAF";
    uint32_t n = 0, dot;
    for (; n < NAME_MAX && from[n]; ++n) r->name[n] = from[n];
    if (n < 13u || n == NAME_MAX) return 0;
    r->name[n] = 0;
    dot = n - 4u;
    if ((r->name[0] != 'A' && r->name[0] != 'B') || r->name[1] != ':' || r->name[2] != '\\' || r->name[dot - 9u] != '\\')
        return 0;
    for (uint32_t i = 0; i < 4u; ++i) if (r->name[dot + i] != tail[i]) return 0;
    r->digits = dot - 1u;
    for (uint32_t i = 0, unit = 1; i < 4u; ++i, unit *= 10u) {
        const uint32_t d = (uint32_t)(uint8_t)r->name[r->digits - i] - '0';
        if (d > 9u) return 0;
        r->number += d * unit;
    }
    return r->number != 0u;
}

/* ---- one conversion ---- */

/* Playback can develop the same RAW again without loading it, for a changed setting or for the
 * save. The plane then still holds what a merge left there. Known by marks in the picture, for as
 * long as stock has not loaded a RAW over it. Every opening of RAW CONVERSION loads (0x04361488). */
enum { CLEAN, MERGED, HALF };
static struct { uint32_t state, chosen, marks; } s_last;

/* About a million samples, at least one in every 97 of each row. */
static uint32_t marks(const uint16_t *plane) {
    uint32_t h = 2166136261u;
    for (uint32_t y = 0, from = 0; y < STK_FILE_H; ++y, from = (from + 31u) % 97u) {
        const uint16_t *row = plane + y * STK_FILE_W;
        for (uint32_t x = from; x < STK_ACTIVE_W; x += 97u) h = (h ^ row[x]) * 16777619u;
    }
    return h;
}
/* The file's samples, as stock loads them: no gap, one place, seen under its own address. */
static uint32_t shape_ok(const uint32_t *d) {
    return d[1] == d[2] && !d[3] && d[4] == d[2] && !d[5] && d[7] == STK_PITCH && d[9] == STK_FILE_H &&
           d[2] >= 0x40000000u && d[2] <= 0x80000000u - STK_FILE_H * STK_PITCH;
}

static const StkMode *mode_of(uint32_t mode) {
    static const StkMode *const modes[] = { 0,
#if PRO_SERIES_ND
        &pro_stk_mean,
#else
        0,
#endif
#if PRO_SERIES_HDR
        &pro_stk_pair,
#else
        0,
#endif
        0,
#if PRO_SERIES_TRAILS
        &pro_stk_bright,
#else
        0,
#endif
#if PRO_SERIES_FOCUS
        &pro_stk_focus,
#endif
    };
    return modes[mode];
}

static uint32_t merge(const uint32_t *job, uint32_t chosen, uint32_t *touched) {
    ProSerTrace *t = &g_pro_ser_trace;
    const uint32_t *d = job + 0x38 / 4;
    Reader *r = &s_reader;
    if (g_pro_card_stuck || r->dead) return PRO_SER_BUSY;       /* some call of ours got no answer: open nothing, change no name */
    r->number = r->open = 0;
    if (!shape_ok(d)) return PRO_SER_SHAPE;
    if (d[6] != (uint32_t)STK_FILE_H * STK_PITCH) return STK_COMPRESSED;
    if (!take_name(r, (const volatile char *)PHOTO_NAME)) return PRO_SER_NAME;
    uint16_t *plane = plane_at(d[2]);
    (void)stock_empty_cache();                          /* the card wrote the plane, look at memory */
    const uint32_t before = marks(plane);

    /* A photo that is still being saved comes first. */
    for (const ProLimit limit = pro_limit(FREE_MS); !pro_card_free() || !places_free();) {
        if (leaving(0)) return STK_STOPPED;
        if (pro_limit_over(&limit)) return PRO_SER_BUSY;
        pro_pause();
    }
    const void *tag = job + 0x2c / 4;
    if (stock_alloc(tag, PLACE, KIND, 0, 1, 4, 0) != 1u) return STK_NO_MEMORY;
    const uint32_t *b = stock_block(tag, PLACE, KIND);
    uint32_t result = STK_NO_MEMORY;
    if (b && !b[3] && b[2] >= 0x10000000u && b[2] <= d[2] - PLACE_BYTES && !(b[2] & 63u)) {
        const StkHost host = { r, read_part, leaving, 0 };
        void *work = plane_at(b[2]);
        result = pro_stk_merge(mode_of(chosen >> 8), t->count, chosen & 255u, plane, STK_FILE_H, 0, work, PLACE_BYTES,
                               &host, touched);
        if (result == STK_REFUSED) t->code = *(const int32_t *)work;
        if (result == STK_STOPPED && !s_leave) result = STK_IO;     /* a missing answer, not the user */
        shut(r);
    }
    /* Everything written goes to memory: the plane for stock's hardware, and nothing of ours may
     * land in this place later, when it belongs to stock again. */
    (void)stock_empty_cache();
    stock_free(tag, PLACE, KIND, 0);                    /* the card never writes here, not even late */
    if (*touched) {
        const uint32_t now = marks(plane);
        if (result != STK_OK && now == before) *touched = 0;        /* it had not come to a change yet */
        else { s_last.marks = now; s_last.chosen = chosen; s_last.state = result == STK_OK ? MERGED : HALF; }
    }
    return result;
}

static uint32_t reason(uint32_t result, uint32_t mode, int32_t code) {
    switch (result) {
        case STK_COMPRESSED: case PRO_SER_SHAPE: return PRO_SER_SAY_PACKED;
        case PRO_SER_NAME: return PRO_SER_SAY_MISSING;
        case STK_IO: return g_pro_card_stuck ? PRO_SER_SAY_RESTART : s_missing ? PRO_SER_SAY_MISSING : PRO_SER_SAY_CARD;
        case PRO_SER_BUSY: return g_pro_card_stuck || s_reader.dead ? PRO_SER_SAY_RESTART : PRO_SER_SAY_BUSY;
        case STK_NO_MEMORY: return PRO_SER_SAY_MEMORY;
        case STK_REFUSED:
            if (PRO_SERIES_HDR && mode == PRO_SER_PAIR && code == PRO_STK_RATIO) return PRO_SER_SAY_LIGHT;
            return mode == PRO_SER_PAIR ? PRO_SER_SAY_NO_PAIR : mode == PRO_SER_FOCUS ? PRO_SER_SAY_NO_FOCUS : PRO_SER_SAY_NO_MATCH;
        default: return PRO_SER_SAY_NO_MATCH;
    }
}

#ifdef PRO_CAPTURE_MERGE
/* ---- during a capture ---- */

uint32_t pro_ser_reason(uint32_t result, uint32_t mode, int32_t code) { return reason(result, mode, code); }
void pro_ser_watch(void) {
    s_capture = 1u;
    s_leave = s_missing = 0;
    s_keys = keys();
    s_event = power_event();
    s_looked = pro_steps();
}
uint32_t pro_ser_leaving(void) { return leaving(0); }

uint32_t pro_ser_capture(const char *first, uint32_t chosen, uint32_t swap, uint16_t *plane, void *work, uint32_t bytes,
                         StkInfo *info, uint32_t *code) {
    ProSerTrace *t = &g_pro_ser_trace;
    Reader *r = &s_reader;
    const uint32_t mode = chosen >> 8, count = 1u << (chosen & 255u);
    uint8_t *head = work, *cfa = head + STK_EXIF_BYTES;
    uint32_t touched = 0, result = STK_IO, at;
    *code = 0;
    if (g_pro_card_stuck || r->dead) return PRO_SER_BUSY;
    __atomic_fetch_add(&t->sequence, 1u, __ATOMIC_ACQ_REL);
    t->mode = mode;
    t->count = count;
    t->code = 0;
    t->touched = t->reads = t->frame = t->longest = t->kbytes = t->unseen = 0;
    t->start = pro_steps();
    s_swap = swap;
    r->number = r->open = 0;
    if (!take_name(r, first)) { result = PRO_SER_NAME; goto out; }
    /* Not pro_card_free: it says no as long as a photo is in work, and the last one waits for us right here.
     * That one opens its files only after this. All places free also means that every photo before it is saved. */
    for (const ProLimit limit = pro_limit(ANSWER_MS); !places_free();) {
        if (leaving(0)) { result = STK_STOPPED; goto out; }
        if (pro_limit_over(&limit)) { result = PRO_SER_BUSY; goto out; }
        pro_pause();
    }
    /* The plane starts as the first photo, like the one that stock loads for a conversion. */
    if (read_part(r, 0, 0, STK_EXIF_BYTES, head)) {
        if (!(at = pro_stk_cfa_at(head))) result = STK_BAD_FILE;
        else if (read_part(r, 0, at, STK_CFA_BYTES, cfa)) {
            result = pro_stk_header(head, STK_EXIF_BYTES, cfa, STK_CFA_BYTES, info);
            if (!result && info->packed) result = STK_COMPRESSED;
            if (!result && !read_part(r, 0, info->strip, (uint32_t)STK_FILE_H * STK_PITCH, plane)) result = STK_IO;
        }
    }
    if (!result) {
        const StkHost host = { r, read_part, leaving, 0 };
        result = pro_stk_merge(mode_of(mode), count, chosen & 255u, plane, STK_FILE_H, 0, work, bytes, &host, &touched);
        if (result == STK_REFUSED) t->code = *(const int32_t *)work;
    }
    shut(r);
    if (s_leave) result = STK_STOPPED;
    else if (result == STK_STOPPED) result = STK_IO;    /* a missing answer, not the user */
out:
    *code = (uint32_t)t->code;
    s_swap = 0;
    t->touched = touched;
    t->result = result;
    t->stop = pro_steps();
    __atomic_fetch_add(&t->sequence, 1u, __ATOMIC_ACQ_REL);
    return result;
}
#endif

uint32_t pro_ser_step(uint32_t *task, uint32_t second) {
    if (RD8(0x02D83A78u) != 6u) return stock_step(task, second);        /* a conversion, not a photo */
    /* Merge only for Playback itself. USB has its own done function, and so has FAST RAW PREVIEW for
     * the save: that one develops the RAW that the preview has merged. */
    uint32_t chosen = 0;
    if (RD(0x02D83CBCu) == 0x0432947Cu) {
        chosen = __atomic_load_n(&s_chosen, __ATOMIC_ACQUIRE);
        __atomic_store_n(&s_notice, 0u, __ATOMIC_RELEASE);
#ifdef PRO_CAPTURE_MERGE
        /* The mode stays on in the DRIVE menu. Only a series that has no result yet is merged here. */
        if (chosen && !pro_cap_open((const volatile char *)PHOTO_NAME, chosen >> 8, chosen & 255u)) chosen = 0;
        s_capture = 0;
#endif
    }
    if (!chosen && s_last.state == CLEAN) return stock_step(task, second);

    ProSerTrace *t = &g_pro_ser_trace;
    const uint32_t *d = JOB(task) + 0x38 / 4;
    uint32_t touched = 0, held = CLEAN;
    __atomic_fetch_add(&t->sequence, 1u, __ATOMIC_ACQ_REL);
    t->code = 0;
    t->reads = t->frame = t->longest = t->kbytes = t->unseen = 0;
    t->start = pro_steps();
    if (s_last.state != CLEAN) {
        if (shape_ok(d)) {
            (void)stock_empty_cache();
            if (marks(plane_at(d[2])) == s_last.marks) held = s_last.state;
        }
        if (held == CLEAN) s_last.state = CLEAN;        /* stock has loaded a RAW since */
        else if (chosen && chosen != s_last.chosen) held = HALF;    /* merged already, but not like this */
        if (held != CLEAN) chosen = s_last.chosen;
    }
    t->mode = chosen >> 8;
    t->count = chosen ? 1u << (chosen & 255u) : 0u;
    if (held == HALF) t->result = PRO_SER_CHANGED;
    else if (held == MERGED) t->result = PRO_SER_AGAIN;
    else if (!chosen) t->result = STK_OK;
    else {
        s_leave = s_missing = 0;
        s_keys = keys();
        s_event = power_event();
        s_looked = pro_steps();
        t->result = merge(JOB(task), chosen, &touched);
        looked();
        if (t->result == STK_OK) {
#ifdef PRO_CAPTURE_MERGE
            pro_cap_merged();
#else
            uint32_t was = chosen;                      /* a merge is done once */
            (void)__atomic_compare_exchange_n(&s_chosen, &was, 0u, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
#endif
        }
    }
    t->stop = pro_steps();
    t->touched = touched;
    const uint32_t result = t->result;
    __atomic_fetch_add(&t->sequence, 1u, __ATOMIC_ACQ_REL);
    if (result == STK_OK || result == PRO_SER_AGAIN) return stock_step(task, second);
    if (s_reader.dead) __atomic_store_n(&s_notice, PRO_SER_SAY_RESTART, __ATOMIC_RELEASE);
    if (touched || result == PRO_SER_CHANGED || result == STK_STOPPED) return 3u;
    __atomic_store_n(&s_notice, reason(result, chosen >> 8, t->code), __ATOMIC_RELEASE);
    return stock_step(task, second);                    /* the RAW is as it was: convert it as usual */
}
