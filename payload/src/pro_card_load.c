/* SPDX-License-Identifier: GPL-2.0-only
 * See pro_card_load.h. No power or sleep code here: the loader looks at stock's mode bytes between two steps. */
#include "pro_card_load.h"
#include "pro_hw_lut_rawconv.h"
#include "pro_room.h"

#ifdef PRO_CARD_FILES
const uint32_t g_pro_card_reader = 1u;

#ifndef PRO_CARD_SIM                    /* the host test has its own */
#include "pro_sd_ready.h"
#define RD8(a)  (*(const volatile uint8_t *)(uintptr_t)(a))
#define RD16(a) (*(const volatile uint16_t *)(uintptr_t)(a))
#define RD32(a) (*(const volatile uint32_t *)(uintptr_t)(a))
#define TICKS   RD32(0x0005C104u)       /* 10 ms */
#define FENCE() __asm__ volatile("dmb sy" ::: "memory")
#define FS_MOUNTED    ((uint32_t (*)(uint32_t))0x012B2664u)
#define FS_OPEN       ((uint32_t (*)(void (*)(int32_t, uint32_t), const char *, uint32_t))0x012B30B4u)
#define FS_READ       ((void (*)(void (*)(int32_t, uint32_t), uint32_t, uint32_t, void *))0x012B3190u)
#define FS_CLOSE      ((void (*)(void (*)(int32_t, uint32_t), uint32_t, uint32_t, uint32_t))0x012B3320u)
#define FS_SEEK       ((void (*)(void (*)(int32_t, uint32_t), uint32_t, uint64_t, uint32_t))0x012B33D8u)
#define FS_FIND_FIRST ((void (*)(uint32_t, void (*)(int32_t), void *, const char *, const char *))0x012B36E0u)
#define FS_FIND_NEXT  ((void (*)(uint32_t, void (*)(int32_t), void *))0x012B373Cu)
#define MSG_SEND      ((int32_t (*)(uint32_t, const void *))0x012B6C9Cu)                /* never waits */
#define MSG_RECEIVE   ((int32_t (*)(uint32_t, void *, uint32_t))0x012B6EE8u)
#define UI_COMMIT     ((void (*)(uint32_t, uint32_t))0x0215DEBCu)                       /* what stock's menu calls */
#define UI_TAKE_ALL   ((void (*)(uint32_t))0x01195BA0u)     /* take all settings into use, as after a menu choice */
#define UI_FREE       ((uint32_t (*)(void))0x0210098Cu)     /* no photo is being taken or saved */
#define CARD_STUCK    g_pro_card_stuck
#define CARD_FREE     pro_card_free
#define CARD_TAKE     pro_card_take
#define CARD_GIVE     pro_card_give
#endif

enum { TASK = 146, AT_END = 8 };                            /* stock's answer to a read at the end of a file */
enum { MISSING = 6, FULL = 8 };                             /* to an open: no such file or folder, both places taken */
enum { IO_MS = 4000, JOB_MS = 60000, LOST_MS = 70000, TURN_MS = 100, NEWS_MS = 20000 };
enum { PIECE = 8192, SLICE = 2048 };                       /* one read, and the text between two looks at the camera */
enum { OTHER = -100 };                                      /* the choice no longer counts */
enum { FILM = 0x451, MOVIE_FILM = 0x454 };

typedef struct { uint16_t id; uint8_t from, to; uint32_t len; void *data; } Msg;
enum { WAKE = 0x18F7 };                                     /* stock's three start at 0x18F4 */

/* One request for each kind. The UI task writes all but `done` and `rc`. seq is odd during a change. */
typedef struct {
    volatile uint32_t seq, want, done;
    volatile int32_t rc;
    uint32_t last;                                          /* the number of the last request, also after `want` is taken back */
    uint32_t group, value, asked, where;
    char path[24];
} Ask;
static Ask s_ask[PRO_CARD_KINDS];

/* UI task only. */
static uint32_t s_number;
static uint8_t s_using, s_reason[PRO_CARD_KINDS];
static volatile uint8_t s_due;                              /* a request is answered: set by the loader, taken back by the UI task */

/* The load-test task writes it, starts a call and waits. While `busy`, the card task owns it, but for `given_up`. */
static struct {
    volatile uint32_t busy, given_up;
    int32_t status;                                         /* -1: not read */
    uint32_t step, drive, file, offset, len, count, since;
    int32_t opened;                                         /* the answer to the open */
} s_io;
static struct { uint32_t kind, want, since; } s_job;
static uint32_t s_size[PRO_CARD_KINDS];
static char s_text[PRO_CARD_KINDS][PRO_CARD_TEXT], s_path[64];
static ProCubeStream s_cube;
static _Alignas(64) uint8_t s_piece[PIECE], s_entry[192];
/* The table in use and the one to fill. */
enum { LUT_WORDS = PRO_HWLUT_NODE_COUNT * 4u };
static _Alignas(64) uint16_t s_lut_a[LUT_WORDS];
PRO_ROOM_BSS static uint16_t s_lut_b[LUT_WORDS];               /* one here and one in the room: 32 KB each */
static uint16_t *spare_lut(void) { return gfx_pro_hwlut_card_lut() == s_lut_a ? s_lut_b : s_lut_a; }

static uint32_t ms(void) { return TICKS * 10u; }
static void wake(void) {
    Msg m = { WAKE, 0, TASK, 0, 0 };
    (void)MSG_SEND(TASK, &m);
}

/* ---- What the camera is doing ---- */
static uint32_t shooting(uint32_t mode) { return mode == 3u || mode == 5u; }    /* and its menu */

/* Not in Playback, not while the camera changes to it or switches off, not in a clip. */
static uint32_t allowed(void) {
    uint32_t mode = RD8(0x01CBFC98u), next = RD8(0x01CBFC9Bu), clip = RD32(0x02F3BDECu);
    if (!shooting(mode) || (next && !shooting(next))) return 0u;
    if (clip && clip != 0xFFFFFFFFu) return 0u;                                 /* stock's list of open clips */
    return RD16(0x01CC6424u) != 0x208u && !(mode == 3u && (RD32(0x01CBF518u) & 0x04000000u));
}

/* The dial (P, A, S, M, C1 to C6) and the movie switch. */
static uint32_t where(void) { return RD8(0x01CC0AA7u) | (RD32(0x01CBF518u) & 0x04000000u); }

static int32_t stop(void) {
    if (s_ask[s_job.kind].want != s_job.want) return OTHER;
    if (!allowed()) return PRO_HWLUT_SD_ERR_BUSY;
    return ms() - s_job.since > JOB_MS ? PRO_HWLUT_SD_ERR_IO : 0;
}

/* ---- The card ---- */
/* Stock hangs or jumps to nowhere when it is given a card that is gone, so ask right before every call. */
static uint32_t ready(uint32_t drive) { return FS_MOUNTED(drive) == 4u && pro_sd_mapped(drive); }

/* Stock can hold only two files of a card open (0x00E31AC0), and its photo saver needs them: without one it gives the
 * photo up. So only one file of all our features is open at a time (CARD_TAKE), and here never for longer than one piece:
 * open, seek, read, close. Each answer starts the next step in the card task, which also closes the file when nobody waits
 * any more. A handle is never kept: stock numbers them from the start again after every mount.
 * Stock drops a call without a word when the 48 places of the card task's queue are full. Then no answer comes, and
 * nothing of ours uses the card again before a restart. */
enum { OPEN, SEEK, READ, CLOSE, FIND };

static void finish(uint32_t closed) {                       /* closed 0: the file may stay open, so no other one of ours */
    if (closed) CARD_GIVE(); else CARD_STUCK = 1u;
    FENCE();
    s_io.busy = 0u;
    wake();
}

static void next(int32_t status, uint32_t value) {          /* card task */
    uint32_t step = s_io.step;
    if (step == OPEN) {
        s_io.file = status ? 0u : value;                    /* for a missing file stock takes the handle back itself */
        s_io.opened = status ? status : value ? 0 : -1;
        if (!s_io.file) { finish(status != 0); return; }    /* open without a handle: nobody can close it */
    } else if (step == READ) {
        s_io.status = status == AT_END ? 0 : status;
        s_io.count = status ? 0u : value;
    } else if (step == CLOSE) {
        if (status) s_io.status = status;
        finish(!status || !ready(s_io.drive));
        return;
    }
    /* The card is gone. The next mount clears all its open files. */
    if (!ready(s_io.drive)) { s_io.status = -1; finish(1u); return; }
    if (step < READ && !status && !s_io.given_up && !stop()) {
        if (step == OPEN && s_io.offset) {
            s_io.step = SEEK;
            FS_SEEK(next, s_io.file, s_io.offset, 0u);      /* from the start */
        } else {
            s_io.step = READ;
            FS_READ(next, s_io.file, s_io.len, s_piece);
        }
        return;
    }
    s_io.step = CLOSE;
    FS_CLOSE(next, s_io.file, 0u, 0u);
}
static void found(int32_t status) { s_io.status = status; finish(1u); }

static void begin(uint32_t step) {
    s_io.given_up = 0u; s_io.status = -1; s_io.count = 0u; s_io.opened = -1;
    s_io.step = step; s_io.since = ms();
    s_io.busy = 1u;
    FENCE();
}

static void nap(void) {                                     /* until a message comes, or TURN_MS */
    uint8_t data[16];
    Msg m = { 0, 0, 0, 0, data };
    (void)MSG_RECEIVE(TASK, &m, TURN_MS);
}

/* 1 when stock has answered. After IO_MS the job gives up, but the answer may still come and may still write to
 * our memory. So s_io stays busy, and nothing else is read until it does. */
static uint32_t answered(void) {
    while (s_io.busy) {
        if (ms() - s_io.since > IO_MS) { s_io.given_up = 1u; return 0u; }
        nap();
    }
    FENCE();
    return 1u;
}

/* Wait for the right to use the card. Photos and our other features go first. finish() gives it back. */
static int32_t claim(uint32_t drive) {
    int32_t rc;
    while (!(rc = stop())) {
        if (!ready(drive)) return PRO_HWLUT_SD_ERR_IO;      /* or half of a file could come from another card */
        if (CARD_STUCK) return PRO_HWLUT_SD_ERR_BUSY;
        if (CARD_FREE() && CARD_TAKE()) {
            if (ready(drive)) return 0;
            CARD_GIVE();
            return PRO_HWLUT_SD_ERR_IO;
        }
        nap();
    }
    return rc == PRO_HWLUT_SD_ERR_IO ? PRO_HWLUT_SD_ERR_BUSY : rc;  /* a minute of waiting: nothing is wrong with the card */
}

/* The number of bytes, less than `len` only at the end of the file. */
static int32_t read_piece(uint32_t drive, uint32_t offset, uint32_t len) {
    int32_t rc = claim(drive);
    if (rc) return rc;
    pro_hwlut_dcache_clean_inv_range(s_piece, PIECE, 0);
    s_io.drive = drive; s_io.offset = offset; s_io.len = len;
    begin(OPEN);
    uint32_t file = FS_OPEN(next, s_path, 0u);              /* answers also when it returns 0: no free handle */
    if (!answered() || !file) return PRO_HWLUT_SD_ERR_IO;
    /* Clean too: stock copies the last piece of a file with the CPU, so it is only in the cache. */
    pro_hwlut_dcache_clean_inv_range(s_piece, PIECE, 0);
    if ((rc = stop())) return rc;
    if (s_io.opened == MISSING && !offset) return PRO_HWLUT_SD_ERR_NOT_FOUND;
    if (s_io.opened == FULL) return PRO_HWLUT_SD_ERR_BUSY;
    return s_io.status || s_io.count > len ? PRO_HWLUT_SD_ERR_IO : (int32_t)s_io.count;
}

/* ---- The files ---- */
/* `got`: the size of the first piece, which is there already. */
static int32_t read_text(uint32_t kind, uint32_t got) {
    if (got >= PRO_CARD_TEXT) return PRO_CUBE_ERR_UNSUPPORTED_DIM;
    for (uint32_t i = 0u; i < got; ++i) s_text[kind][i] = (char)s_piece[i];
    s_size[kind] = got;
    return got ? 0 : PRO_CUBE_ERR_TRUNCATED;
}

static int32_t read_cube(uint32_t drive, uint32_t got) {
    uint16_t *spare = spare_lut();
    int32_t rc = pro_cube_stream_init(&s_cube, spare);
    for (uint32_t total = got; !rc; total += got) {
        for (uint32_t at = 0u; !rc && at < got; at += SLICE) {
            uint32_t n = got - at;
            if (!(rc = stop())) rc = pro_cube_stream_feed(&s_cube, (const char *)s_piece + at, n < SLICE ? n : SLICE);
        }
        if (rc) return rc;
        if (got < PIECE) {
            if (!total) return PRO_CUBE_ERR_TRUNCATED;
            rc = pro_cube_stream_finish(&s_cube, 0);
            pro_hwlut_dcache_clean_inv_range(spare, sizeof s_lut_a, 0);        /* as for the built-in tables */
            return rc;
        }
        if (total >= PRO_HWLUT_SD_MAX_CUBE_BYTES) return PRO_CUBE_ERR_UNSUPPORTED_DIM;
        int32_t more = read_piece(drive, total, PIECE);
        if (more < 0) return more;
        got = (uint32_t)more;
    }
    return rc;
}

/* The first *.CUB or *.CUBE in LUTS that opens, or the first small *.FLO or *.FLOG in LOG.
 * Stock keeps one search for each card, so another reader may
 * replace ours: every name is checked again. */
static int32_t read_any(uint32_t drive) {
    static char luts[] = "A:\\LUTS", logs[] = "A:\\LOG";
    const uint32_t log = s_job.kind == PRO_CARD_LOG;
    char *dir = log ? logs : luts;
    int32_t rc = PRO_HWLUT_SD_ERR_NOT_FOUND, got;
    dir[0] = (char)drive;
    for (uint32_t i = 0u; i <= PRO_HWLUT_SD_FIND_MAX; ++i) {
        int32_t s = claim(drive);
        if (s) return s;
        for (uint32_t k = 0u; k < sizeof s_entry; ++k) s_entry[k] = 0u;
        s_io.drive = drive;
        begin(FIND);
        if (!i) FS_FIND_FIRST(drive, found, s_entry, dir, log ? "*.FLO*" : "*.CUB*");
        else FS_FIND_NEXT(drive, found, s_entry);
        if (!answered()) return PRO_HWLUT_SD_ERR_IO;
        if (s_io.status) break;
        if (!(log ? pro_hwlut_flog_entry : pro_hwlut_cube_entry)(s_path, sizeof s_path, (char)drive, s_entry)) continue;
        if ((got = read_piece(drive, 0u, log ? PRO_CARD_TEXT : PIECE)) == PRO_HWLUT_SD_ERR_NOT_FOUND) continue;
        rc = got;
        if (!log || got < PRO_CARD_TEXT) break;             /* a .flog of 1024 values: look for one with a formula */
    }
    return rc;
}

static int32_t read_ask(const Ask *a) {
    static const char *const user[3] = { "USER.CUB", "USER.CUBE", "USER.CUB" };
    int32_t rc = PRO_HWLUT_SD_ERR_NO_CARD;
    uint32_t drive = 'A';
    for (; drive <= 'B'; ++drive) {
        if (!ready(drive)) continue;
        rc = PRO_HWLUT_SD_ERR_NOT_FOUND;
        for (uint32_t i = 0u; rc == PRO_HWLUT_SD_ERR_NOT_FOUND && i < (a->path[0] ? 1u : s_job.kind == PRO_CARD_LUT ? 3u : 0u); ++i) {
            int32_t s = stop();
            if (s) return s;
            if (a->path[0]) {
                for (uint32_t k = 0u; k < sizeof a->path; ++k) s_path[3u + k] = a->path[k];
                s_path[1] = ':'; s_path[2] = '\\';
            } else if (!pro_hwlut_build_sd_path(s_path, sizeof s_path, user[i], i == 2u)) continue;
            s_path[0] = (char)drive;
            rc = read_piece(drive, 0u, a->path[0] ? PRO_CARD_TEXT : PIECE);
        }
        if (rc == PRO_HWLUT_SD_ERR_NOT_FOUND && !a->path[0]) rc = read_any(drive);
        if (rc != PRO_HWLUT_SD_ERR_NOT_FOUND) break;
    }
    if (rc < 0) return rc;
    return s_job.kind != PRO_CARD_LUT ? read_text(s_job.kind, (uint32_t)rc) : read_cube(drive, (uint32_t)rc);
}

/* ---- The load-test task ---- */
static uint32_t take(Ask *a) {
    for (uint32_t k = 0u; k < PRO_CARD_KINDS; ++k) {
        Ask *q = &s_ask[k];
        uint32_t seq = q->seq, want = q->want;
        FENCE();
        if (!want || want == q->done || (seq & 1u)) continue;       /* the UI task sends a wake after a change */
        for (uint32_t i = 0u; i < sizeof a->path; ++i) a->path[i] = q->path[i];
        FENCE();
        if (q->seq != seq) continue;
        s_job.kind = k; s_job.want = want; s_job.since = ms();
        return 1u;
    }
    return 0u;
}

static void work(void) {
    static Ask a;                                           /* not on the 3 KB stack */
    while (take(&a)) {
        Ask *q = &s_ask[s_job.kind];
        int32_t rc = s_io.busy ? PRO_HWLUT_SD_ERR_BUSY : stop();
        if (!rc) rc = read_ask(&a);
        if (!rc) rc = stop();
        if (rc == OTHER) continue;                          /* the newer request is next */
        q->rc = rc;
        FENCE();
        q->done = s_job.want;
        FENCE();
        s_due = 1u;                                         /* nobody is called or waited for: see pro_card_apply */
    }
}

uint32_t gfx_pro_card_receive(uint32_t queue, void *msg, uint32_t wait) {
    work();                                                 /* first: a request may be older than this hook */
    uint32_t rc = (uint32_t)MSG_RECEIVE(queue, msg, wait);
    /* Ours: not 0, so stock's loop comes back here at once, through the code that is active then. */
    return rc ? rc : ((const Msg *)msg)->id == WAKE;
}

/* ---- The UI task ---- */
static uint32_t reason(int32_t rc) {
    switch (rc) {
    case PRO_HWLUT_SD_ERR_NO_CARD:      return PRO_CARD_NO_CARD;
    case PRO_HWLUT_SD_ERR_NOT_FOUND:    return PRO_CARD_NO_FILE;
    case PRO_CUBE_ERR_UNSUPPORTED_DIM:  return PRO_CARD_BAD_SIZE;
    case PRO_CUBE_ERR_ARG:
    case PRO_CUBE_ERR_SYNTAX:
    case PRO_CUBE_ERR_OVERFLOW:         return PRO_CARD_BAD_FILE;
    case PRO_CUBE_ERR_TRUNCATED:        return PRO_CARD_CUT_OFF;
    case PRO_HWLUT_SD_ERR_IO:           return PRO_CARD_IO_ERROR;
    default:                            return PRO_CARD_BUSY;
    }
}

uint32_t pro_card_use(uint32_t kind, uint32_t group, uint32_t value, const char *path) {
    Ask *q = &s_ask[kind];
    if (s_using == kind + 1u) {
        if (kind == PRO_CARD_LUT) gfx_pro_hwlut_set_card_lut(spare_lut());
        return 1u;
    }
    q->want = 0u;
    q->seq++;
    FENCE();
    q->group = group; q->value = value; q->asked = ms(); q->where = where();
    uint32_t i = 0u;
    for (; path && path[i] && i + 1u < sizeof q->path; ++i) q->path[i] = path[i];
    for (; i < sizeof q->path; ++i) q->path[i] = 0;
    s_reason[kind] = PRO_CARD_NONE;
    if (!++s_number) ++s_number;
    FENCE();
    q->seq++;
    q->want = q->last = s_number;
    FENCE();
    wake();
    return 0u;
}

const char *pro_card_text(uint32_t kind, uint32_t *len) {
    *len = s_size[kind];
    return s_text[kind];
}

void pro_card_bad(uint32_t kind) { s_reason[kind] = PRO_CARD_BAD_FILE; }

void pro_card_drop(uint32_t kind) {
    if (s_using) return;                                    /* this is the choice itself */
    s_ask[kind].want = 0u;
    s_reason[kind] = PRO_CARD_NONE;
}

void pro_card_asked(uint32_t *number) { for (uint32_t k = 0u; k < PRO_CARD_KINDS; ++k) number[k] = s_ask[k].want; }

/* The files asked for since then no longer count, and those that were on their way still do. */
void pro_card_back(const uint32_t *number) {
    for (uint32_t k = 0u; k < PRO_CARD_KINDS; ++k) {
        Ask *q = &s_ask[k];
        if (q->want == number[k]) continue;
        s_reason[k] = PRO_CARD_NONE;
        q->want = q->last == number[k] ? number[k] : 0u;    /* the request and what was read for it are still there */
        FENCE();
        if (q->want) { s_due = 1u; wake(); }
    }
}
uint32_t pro_card_applying(void) { return s_using; }
uint32_t pro_card_recent(uint32_t kind) { return ms() - s_ask[kind].asked < NEWS_MS; }

uint32_t pro_card_row(uint32_t kind) {
    Ask *q = &s_ask[kind];
    if (!q->want) return s_reason[kind];
    if (q->done == q->want) {
        FENCE();
        int32_t rc = q->rc;
        return rc ? reason(rc) : PRO_CARD_LOADING;          /* read, and in use as soon as the UI task may */
    }
    if (ms() - q->asked <= LOST_MS) return PRO_CARD_LOADING;
    q->want = 0u;                                           /* once the row says no, it stays no */
    return s_reason[kind] = PRO_CARD_BUSY;
}

uint32_t pro_card_due(void) { return s_due; }

/* The UI task, when stock asks for a menu value. A choice in the film lists waits until the menu is closed: stock stores a
 * film of its own with it. Nothing is taken into a photo or a clip, or on the way to Playback or power-off: it waits. */
void pro_card_apply(uint32_t closed) {
    uint32_t left = 0u;
    if (s_using) return;
    s_due = 0u;                                             /* first: the loader may set it again at any time */
    FENCE();
    for (uint32_t k = 0u; k < PRO_CARD_KINDS; ++k) {
        Ask *q = &s_ask[k];
        if (!q->want || q->done != q->want) continue;
        FENCE();
        int32_t rc = q->rc;
        uint32_t film = q->group == FILM || q->group == MOVIE_FILM;
        if (!rc && ((film && !closed) || !allowed() || !UI_FREE())) { left = 1u; continue; }
        if (!rc && q->where != where()) rc = PRO_HWLUT_SD_ERR_BUSY;             /* the dial or the movie switch was turned */
        q->want = 0u;
        s_reason[k] = rc ? (uint8_t)reason(rc) : PRO_CARD_NONE;
        if (rc) continue;
        s_using = (uint8_t)(k + 1u);
        UI_COMMIT(q->group, q->value);
        s_using = 0u;
        if (film) UI_TAKE_ALL(0u);                          /* stock's menu does this itself */
    }
    if (left) s_due = 1u;
}
#else                                   /* no card reader in this build */
const uint32_t g_pro_card_reader = 0u;
uint32_t pro_card_use(uint32_t kind, uint32_t group, uint32_t value, const char *path) {
    (void)kind; (void)group; (void)value; (void)path;
    return 0u;
}
const char *pro_card_text(uint32_t kind, uint32_t *len) { (void)kind; *len = 0u; return ""; }
void pro_card_bad(uint32_t kind) { (void)kind; }
void pro_card_drop(uint32_t kind) { (void)kind; }
void pro_card_asked(uint32_t *number) { (void)number; }
void pro_card_back(const uint32_t *number) { (void)number; }
uint32_t pro_card_applying(void) { return 0u; }
uint32_t pro_card_recent(uint32_t kind) { (void)kind; return 0u; }
uint32_t pro_card_row(uint32_t kind) { (void)kind; return 0u; }
uint32_t pro_card_due(void) { return 0u; }
void pro_card_apply(uint32_t menu_closed) { (void)menu_closed; }
/* The call table names it in every build. Without the hook nobody calls it, and it is stock's own receive. */
uint32_t gfx_pro_card_receive(uint32_t queue, void *msg, uint32_t wait) {
    return ((uint32_t (*)(uint32_t, void *, uint32_t))0x012B6EE8u)(queue, msg, wait);
}
#endif
