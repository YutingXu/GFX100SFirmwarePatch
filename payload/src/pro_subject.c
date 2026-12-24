/* SPDX-License-Identifier: GPL-2.0-only
 * Bird, animal and vehicle detection inside the stock face task.
 *
 * The face task has priority 7, below phase detection and the image controller (5),
 * movie (3, 5) and lens (3 to 5), so work here waits for them. One detection is cut into
 * about 110 short steps and spread over stock passes: each pass gives it at most
 * SLICE_US, then stock carries on. OFF, and HUMAN without PEOPLE FINDER, open no file and leave the list alone.
 * Any failed check gives AF_TARGET_STOCK, so stock faces and the user's own AF point
 * are always what is left. */
#include "pro_subject.h"
#include "pro_af_target.h"
#include "pro_af_options.h"
#include "pro_sd_ready.h"
#include "pro_native_menus.h"
#include "pro_hil_bridge.h"
#include "pro_room.h"
#include "pro_soft_sleep.h"
#ifdef PRO_PEOPLE
#include "pro_eye.h"
#endif

#define REG8(a)  (*(volatile uint8_t *)(uintptr_t)(a))
#define REG16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))

enum { TRACKS = AF_TARGET_MAX, FOUND = 8, SIDE = 96 };
enum { SLICE_US = 24000, SLICE_STEPS = 64 };              /* per stock pass */
enum { NEXT_MS = 150, SEARCH_MS = 300, STILL_MS = 2000, GAP_MS = 500, HOLD_MS = 1500, IO_MS = 4000, CHECK_MS = 2000 };
enum { PEOPLE_MS = 700, STALE_MS = 1200, ALIVE_MS = 3000, WAIT_MS = 5000 };
enum { SWITCH = 256, AGREE = 2 };                         /* 1/256 logit, detections in a row */
enum { P_AUTO = 1, P_HUMAN, P_BIRD, P_ANIMAL, P_VEHICLE, P_STOCK };
enum { ALL_KINDS = 1u << P_BIRD | 1u << P_ANIMAL | 1u << P_VEHICLE };

typedef struct {
    SnnBox box, base;            /* now, and when the running detection took its picture */
    int32_t vx, vy;              /* 1/1536 of the frame per 256 ms */
    uint32_t seen;
    uint8_t live, hits, miss, matched, kind, other, lost, pad;
    uint8_t patch[64];
#ifdef PRO_PEOPLE
    int16_t ex, ey;              /* its better eye, 1/256 of the box from the corner */
    uint8_t eye;
#endif
} Track;

SubjReport g_pro_subj_report;
/* What SUBJECT HOLD did, read over USB only and written by the face task only: 0 = times a subject was kept that would
 * have been dropped without it, 1 = times another, clearly better subject was refused. */
uint32_t g_pro_subj_hold[2];

/* Large buffers sit in the extra room. The model is shared by both slots, so it is
 * checked again before use, and nothing here is assumed to start as zero. */
static uint8_t s_file[SNN_FILE_MAX] PRO_ROOM_SCRATCH;
static SnnWork s_work PRO_ROOM_BSS;
/* Only the running slot uses these, and forget() after any pause drops what they hold. */
static uint8_t s_now[SIDE * SIDE] PRO_ROOM_SCRATCH, s_then[SIDE * SIDE] PRO_ROOM_SCRATCH;

static uint8_t s_scene[576];
static Track s_track[TRACKS];
static uint8_t s_mode, s_primary, s_busy, s_empty, s_rival, s_people_run, s_file_ok;
static uint32_t s_model_crc, s_bytes, s_last_check, s_last_run, s_last_look, s_last_pass, s_people_seen, s_job_ms, s_job_us;
static uint32_t s_alive;                               /* the last face pass of any kind. The badge reads it */
static uint8_t s_done, s_late;                         /* a detection finished since the choice, detections given up in a row */

#ifdef PRO_PEOPLE
/* HUMAN, only while stock finds no face: PEOPLE.GSC proposes faces (as kind person), then the
 * eye model looks at each one again. Both opinions are added, neither decides alone.
 *
 * s_work has one user at a time. s_busy is 1 from gfx_snn_begin until finish() has copied the
 * boxes out, 2 while faces are checked, then 0. A new detection starts only at 0. All of it
 * runs in the face task, one call after another. */
enum { EYE_FILE_MAX = 18176, CHECKS = 4, FACE_SLACK = 768 };   /* a face up to 3 logits under its cutoff can still be saved by the check */
static uint8_t s_eye_file[EYE_FILE_MAX] PRO_ROOM_BSS;
static struct { SnnBox box[CHECKS]; SnnEye eye[CHECKS]; EyeCrop crop; uint32_t bytes, crc; uint8_t n, at, kept, running, ok, part, tries; } s_eye;
#define LD_FILE (s_eye.part ? s_eye_file : s_file)
#define LD_ROOM (s_eye.part ? (uint32_t)EYE_FILE_MAX : (uint32_t)SNN_FILE_MAX)
#else
#define LD_FILE s_file
#define LD_ROOM SNN_FILE_MAX
#endif

static uint32_t now_ms(void) { return REG32(PRO_HIL_HW_TICK10MS_ADDR) * 10u; }

/* Write back and drop, so the next read sees memory whoever wrote it. */
static void cache_lines(const void *p, uint32_t len) {
    uint32_t a = (uint32_t)(uintptr_t)p & ~63u, end = (uint32_t)(uintptr_t)p + len;
    __asm__ volatile("dsb sy" ::: "memory");
    for (; a < end; a += 64u) __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

/* ---- Model file: one short step per face pass, never a wait ---- */
#define fs_mounted ((uint32_t (*)(uint32_t))0x012B2664u)
#define fs_open    ((uint32_t (*)(void (*)(int32_t, uint32_t), const char *, uint32_t))0x012B30B4u)
#define fs_read    ((int32_t (*)(void (*)(int32_t, uint32_t), uint32_t, uint32_t, void *))0x012B3190u)
#define fs_close   ((int32_t (*)(void (*)(int32_t, uint32_t), uint32_t, uint32_t, uint32_t))0x012B3320u)

enum { LD_IDLE, LD_OPEN, LD_READ, LD_CLOSE };
static struct { uint8_t step, mode, tries, have, dead; uint32_t fh, got, since; } s_ld;
static volatile uint32_t s_io_done, s_io_aux;
static volatile int32_t s_io_status;

static void io_done(int32_t status, uint32_t aux) {
    s_io_status = status;
    s_io_aux = aux;
    __asm__ volatile("dmb sy" ::: "memory");
    s_io_done = 1;
}
static void io_begin(uint32_t step, uint32_t now) {
    s_io_done = 0; s_io_status = -1; s_io_aux = 0;
    s_ld.step = (uint8_t)step; s_ld.since = now;
    __asm__ volatile("dmb sy" ::: "memory");
}
static void because(uint32_t why, uint32_t now) {
    SubjReport *r = &g_pro_subj_report;
    if (r->why != why) { r->why_ms = now; __asm__ volatile("dmb sy" ::: "memory"); r->why = why; }
}
static int task_context(void) {
    uint32_t cpsr;
    __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));
    return ((cpsr & 31u) == 0x13u || (cpsr & 31u) == 0x1fu) && !(cpsr & 0x80u);
}
static int recording(void) {
    return REG16(PRO_SS_FW_LAST_SCR_NO_ADDR) == PRO_SS_SCR_MOVIE_REC ||
           (REG8(PRO_SS_FW_UI_MODE_ADDR) == PRO_SS_UI_MODE_REC && (REG32(PRO_SS_FW_MOVIE_SW_WORD_ADDR) & PRO_SS_FW_MOVIE_SW_BIT));
}
#ifdef PRO_PEOPLE
/* Stock has two places for open files on each card (0x00E31AC0, 0x00F31AC0), and a photo that finds none is lost. HUMAN
 * opens a file only when both are free, so one stays for the photo, whoever else reads the card. A computer could open
 * one while ours is open (stock reads files for it with the same call, 0x021B2F78), so HUMAN also waits while one is
 * connected: 0x03381591 is 1 from the computer's USB setup until the cable is out (0x021B4DE0, 0x021B4F44). Test builds
 * are run by a computer and leave this out. */
static int places_free(uint32_t drive) {
    const uint32_t at = REG32(drive == 'B' ? 0x00F7D554u : 0x00E7D554u);
#ifndef PRO_USB_RUNNER
    if (REG8(0x03381591u)) return 0;
#endif
    return at >= 0x1000u && at < 0x10000000u && !(at & 3u) && !REG32(at + 0x1Cu) && !REG32(at + 0x2Cu);
}
#endif
static void read_more(uint32_t now) {
    io_begin(LD_READ, now);
    fs_read(io_done, s_ld.fh, LD_ROOM - s_ld.got, LD_FILE + s_ld.got);
}
#ifdef PRO_PEOPLE
/* HUMAN: each answer of the card starts the next call, open, read, close. The file never waits for a face pass, because
 * they may pause while a photo is taken, and an open file takes one of the places the photo needs. Stock closes a file
 * from inside an answer too (0x0234CF98). Until s_io_done is set only this function writes s_ch, afterwards only the
 * face task. After a time-out a late answer still closes the file, so the place comes back.
 *
 * Stock's send never waits. With all 48 places of the card's queue taken it drops the call and returns QUEUE_FULL
 * (0x0004F4D0), and then no answer comes. That is only noted here. The face task sends the close, so the card task never
 * tries again itself. While `lost` is set nothing of ours is under way, and s_ch belongs to the face task. */
enum { QUEUE_FULL = -62, AGAIN_MS = 100, RECORD = 58 };
static struct { volatile uint32_t step, got, fh, answers, lost, at; uint32_t room, drive, file[RECORD]; uint8_t *to; uint8_t again; } s_ch;
/* Stock's record of the file behind our handle: 232 bytes, one per place (0x00E3828C), among them its size and where it
 * lies on the card. Only calls with our handle change it while the file is open. A mount starts the handles again from 1,
 * so after one the same number can be a photo, but with another record. */
static const uint32_t *file_record(void) {
    const uint32_t at = s_ch.drive == 'B' ? 0x00F7D000u : 0x00E7D000u, records = REG32(at + 0x584u);
    if (records < 0x1000u || records >= 0x10000000u || (records & 3u)) return 0;
    for (uint32_t i = 0; i < 16u; ++i) {           /* stock's table: 16 times place, handle */
        const uint32_t place = REG32(at + 0x458u + 8u * i);
        if (REG32(at + 0x45Cu + 8u * i) == s_ch.fh) return place - 1u < 2u ? (const uint32_t *)(uintptr_t)(records + (place - 1u) * 0xE00u) : 0;
    }
    return 0;
}
static void io_chain(int32_t status, uint32_t aux);
static void chain_send(void) {
    const uint32_t n = s_ch.answers;
    const int32_t r = s_ch.step == LD_CLOSE ? fs_close(io_chain, s_ch.fh, 0, 0)
                                            : fs_read(io_chain, s_ch.fh, s_ch.room - s_ch.got, s_ch.to + s_ch.got);
    if (r != QUEUE_FULL || s_ch.answers != n) return;     /* sent, or answered at once (0x00E2F924): then r is only what our answer left behind */
    if (s_ch.step == LD_READ) { s_ch.again = 1; s_ch.step = LD_CLOSE; }     /* close it and load it once more */
    const volatile uint32_t *file = file_record();
    for (uint32_t i = 0; i < RECORD; ++i) s_ch.file[i] = file ? file[i] : ~0u;      /* a free record starts with ~0, so without one nothing is ever closed */
    s_ch.at = now_ms();
    __asm__ volatile("dmb sy" ::: "memory");
    s_ch.lost = 1;
}
static int still_ours(void) {
    if (fs_mounted(s_ch.drive) != 4u || !pro_sd_mapped(s_ch.drive)) return 0;
    const volatile uint32_t *file = file_record();
    if (!file || file[0] == ~0u) return 0;
    for (uint32_t i = 0; i < RECORD; ++i) if (file[i] != s_ch.file[i]) return 0;
    return 1;
}
/* Face task, every pass. A file that isn't surely ours any more is left alone, and the card counts as stuck. */
static void chain_again(uint32_t now) {
    if (!s_ch.lost) return;
    __asm__ volatile("dmb sy" ::: "memory");
    if ((int32_t)(now - s_ch.at) < AGAIN_MS) return;
    s_ch.lost = 0;
    if (still_ours()) chain_send();
    else io_done(-1, 0);
}
static void io_chain(int32_t status, uint32_t aux) {
    s_ch.answers++;
    if (s_ch.step == LD_OPEN && !status && aux) { s_ch.fh = aux; s_ch.step = LD_READ; aux = 0; }
    else if (s_ch.step == LD_READ) {
        if (status || !aux || aux > s_ch.room - s_ch.got) { if (status) s_ch.got = 0; aux = 0; }
        else s_ch.got += aux;
        cache_lines(s_ch.to, 16);
        if (!aux || s_ch.got == s_ch.room || (s_ch.got >= 16 && s_ch.got >= ((const SnnHeader *)(const void *)s_ch.to)->bytes)) s_ch.step = LD_CLOSE;
    } else { io_done(status, aux); return; }         /* no file opened, or the close is answered */
    *(volatile uint32_t *)&s_ld.since = now_ms();     /* the card works: the next answer has its full time */
    if (*(volatile uint8_t *)&s_ld.dead) s_ch.step = LD_CLOSE;
    chain_send();
}
static void chain_open(const char *name, uint32_t now) {
    s_ld.got = 0;
    s_ch.got = s_ch.fh = 0; s_ch.room = LD_ROOM; s_ch.to = LD_FILE; s_ch.step = LD_OPEN;
    s_ch.drive = (uint8_t)name[0]; s_ch.lost = 0; s_ch.again = 0;
    cache_lines(LD_FILE, LD_ROOM);
    io_begin(LD_OPEN, now);
    s_ld.fh = fs_open(io_chain, name, 0);
}
#endif
static uint32_t file_kinds(void) {
    const SnnHeader *h = (const SnnHeader *)(const void *)s_file;
    uint32_t k = 0;
    for (unsigned i = 0; i < h->classes; ++i) if (h->kind[i]) k |= 1u << h->kind[i];
    return k;
}
/* got: bytes read. A longer answer is fine, the header says how much belongs to the model. */
static int file_good(uint32_t got) {
    const uint32_t bytes = ((const SnnHeader *)(const void *)s_file)->bytes;
    s_file_ok = got >= bytes && gfx_snn_check(s_file, bytes);
    return s_file_ok;
}

/* Tries, in order: the file of the chosen kind on card 1, card 2, then the general file on
 * each. AUTO takes the general file first, then the bird file. */
static void load_step(uint32_t mode, uint32_t now) {
    static const char path[4][12] = {"BIRD.GSC", "ANIMAL.GSC", "VEHICLE.GSC", "SUBJECT.GSC"};
    SubjReport *r = &g_pro_subj_report;
    if (!task_context()) return;
#ifdef PRO_PEOPLE
    chain_again(now);                              /* also after a time-out: the place must come back */
#endif
    /* A load that is under way still ends and closes its file. */
    if (s_ld.dead || (g_pro_card_stuck && s_ld.step == LD_IDLE && !s_ld.have)) { r->load_error = 1; return; }
    if (s_ld.step != LD_IDLE && !s_io_done) {
        /* A late answer may still write to our buffer, so stop using files for good. */
        if ((int32_t)(now - *(volatile uint32_t *)&s_ld.since) > IO_MS) { s_ld.dead = 1; g_pro_card_stuck = 1u; s_file_ok = 0; r->load_error = 1; }
        return;
    }
    __asm__ volatile("dmb sy" ::: "memory");
    if (s_ld.step == LD_IDLE) s_ld.mode = (uint8_t)mode;
#ifdef PRO_PEOPLE
    /* The eye file follows once the face file is good. It counts its own tries. */
    if (s_ld.step == LD_IDLE && mode == P_HUMAN && s_ld.have) {
        if (s_eye.ok || s_eye.tries >= 2 || recording() || !pro_card_free()) return;
        for (; s_eye.tries < 2; ++s_eye.tries) {
            const uint32_t drive = (uint32_t)'A' + s_eye.tries;
            char name[] = "A:\\MODELS\\EYE.GSC";
            if (fs_mounted(drive) != 4u || !pro_sd_mapped(drive)) continue;
            name[0] = (char)drive;
            if (!places_free(drive) || !pro_card_take()) return;
            s_eye.part = 1;
            chain_open(name, now);
            return;
        }
        if (!r->load_error) r->load_error = 2;          /* a damaged file on one card stays the reason */
        return;
    }
#endif
#ifdef PRO_PEOPLE
    if (s_ld.step == LD_OPEN && s_ch.step == LD_CLOSE) { s_ld.got = s_ch.got; s_ld.step = LD_CLOSE; s_ch.step = LD_IDLE; }     /* HUMAN: all three calls are answered */
#endif
    switch (s_ld.step) {
    case LD_IDLE:
        if (s_ld.have || s_ld.tries >= 4 || !mode || recording() || !pro_card_free()) return;      /* the card is busy with a clip or photos. Asked again on the next pass */
        for (; s_ld.tries < 4; ++s_ld.tries) {
#ifdef PRO_PEOPLE
            if (mode == P_HUMAN && s_ld.tries >= 2) { s_ld.tries = 4; break; }                          /* one file, two cards */
#endif
            uint32_t drive = (uint32_t)'A' + (s_ld.tries & 1u), which = (s_ld.tries < 2) == (mode == P_AUTO) ? 3u : mode == P_AUTO ? 0u : mode - P_BIRD;
#ifdef PRO_PEOPLE
            if (mode == P_HUMAN) which = 0;
#endif
            char name[24] = "A:\\MODELS\\";
            if (which > 3u || fs_mounted(drive) != 4u || !pro_sd_mapped(drive)) continue;
            name[0] = (char)drive;
            for (unsigned i = 0; i < 12; ++i) name[10 + i] = path[which][i];
#ifdef PRO_PEOPLE
            if (mode == P_HUMAN) for (unsigned i = 0; i < 11; ++i) name[10 + i] = "PEOPLE.GSC"[i];
            if (mode == P_HUMAN && !places_free(drive)) return;                                            /* asked again on the next pass */
#endif
            if (!pro_card_take()) return;                                                            /* another file of ours is open. Asked again on the next pass */
            s_ld.got = 0; s_file_ok = 0;
#ifdef PRO_PEOPLE
            if (mode == P_HUMAN) { chain_open(name, now); return; }
#endif
            io_begin(LD_OPEN, now);
            s_ld.fh = fs_open(io_done, name, 0);
            return;
        }
        if (!r->load_error) r->load_error = 2;
        return;
    case LD_OPEN:
        if (s_io_status || !s_ld.fh) {
            if (s_io_status) pro_card_give();
            else g_pro_card_stuck = 1u;                /* open without a handle: nobody can close it */
            s_ld.step = LD_IDLE;
#ifdef PRO_PEOPLE
            if (s_eye.part) { s_eye.part = 0; if (s_ld.mode == mode && ++s_eye.tries >= 2 && !r->load_error) r->load_error = 2; return; }
#endif
            if (s_ld.mode == mode && ++s_ld.tries >= 4 && !r->load_error) r->load_error = 2;        /* no file on either card */
            return;
        }
        cache_lines(LD_FILE, LD_ROOM);
        read_more(now);
        return;
    case LD_READ: {
        uint32_t got = s_io_aux, room = LD_ROOM - s_ld.got;
        if (!s_io_status && got && got <= room) {
            s_ld.got += got;
            cache_lines(LD_FILE, 16);
            if (got < room && (s_ld.got < 16 || s_ld.got < ((const SnnHeader *)(const void *)LD_FILE)->bytes)) { read_more(now); return; }
        } else if (s_io_status) s_ld.got = 0;
        io_begin(LD_CLOSE, now);
        fs_close(io_done, s_ld.fh, 0, 0);
        return;
    }
    default:
        if (s_io_status) g_pro_card_stuck = 1u;    /* the file may still be open. What was read is still good */
        else pro_card_give();
        s_ld.step = LD_IDLE;
#ifdef PRO_PEOPLE
        if (s_ch.again) { s_ch.again = 0; s_eye.part = 0; return; }     /* a read was lost, not the file's fault: open it again */
        if (s_eye.part) {
            const SnnHeader *h = (const SnnHeader *)(const void *)s_eye_file;
            s_eye.part = 0;
            if (s_ld.mode != mode) return;
            cache_lines(s_eye_file, sizeof s_eye_file);
            s_eye.ok = s_ld.got >= SNN_HEADER && s_ld.got >= h->bytes && gfx_snn_check_eye(s_eye_file, h->bytes);
            if (s_eye.ok) { s_eye.bytes = h->bytes; s_eye.crc = h->crc; r->load_error = 0; }
            else { s_eye.tries++; r->load_error = 3; }
            return;
        }
#endif
        if (s_ld.mode != mode) return;             /* the choice changed meanwhile: start over */
        cache_lines(s_file, sizeof s_file);
        if (file_good(s_ld.got) && (file_kinds() & (mode == P_AUTO ? ALL_KINDS : 1u << mode))) {
            s_ld.have = 1; r->load_error = 0; s_last_check = now; s_bytes = s_ld.got;
            s_model_crc = ((const SnnHeader *)(const void *)s_file)->crc;
        } else {
            s_ld.tries++; s_file_ok = 0;
            r->load_error = 3;
        }
    }
}

/* Why nothing is loaded. Asked after load_step, only while something is missing. */
static uint32_t load_why(void) {
    const uint32_t e = g_pro_subj_report.load_error;
    if (s_ld.dead || g_pro_card_stuck || e == 1u) return SUBJ_WHY_CARD_FAULT;
    if (s_ld.step != LD_IDLE) return SUBJ_WHY_LOADING;
    if (e) return e == 2u ? SUBJ_WHY_NO_FILE : SUBJ_WHY_BAD_FILE;
#ifdef PRO_PEOPLE
    if (s_mode == P_HUMAN)
        for (uint32_t d = 'A'; d <= 'B'; ++d) if (fs_mounted(d) == 4u && pro_sd_mapped(d) && !places_free(d)) return SUBJ_WHY_CARD_BUSY;
#endif
    return recording() || !pro_card_free() || g_pro_card_taken ? SUBJ_WHY_CARD_BUSY : SUBJ_WHY_LOADING;
}

/* ---- The preview picture of this pass ---- */
static __attribute__((noinline)) int find_picture(void) {
    SubjReport *r = &g_pro_subj_report;
    uint32_t slot = REG8(0x028ED84Fu), image = REG32(0x03ADE068u);
    if (slot > 1u) return 0;
    uint32_t info = 0x03AD9D84u + 36u*slot;
    uint32_t w = REG16(info + 0x0cu) + 1u, h = REG16(info + 0x0eu) + 1u;
    if (w < SNN_W || h < SNN_H || w > 2048u || h > 1536u || (w & 1u) || (image & 3u) ||
        image < 0x00100000u || image >= 0x80000000u - 2u*w*h) return 0;
    r->image = image; r->width = w; r->height = h; r->format = REG32(info + 0x14u);
    return 1;
}
/* 96x96 samples for following and for noticing movement. */
static void glance(void) {
    uint32_t image = g_pro_subj_report.image, w = g_pro_subj_report.width, h = g_pro_subj_report.height;
    uint8_t *out = s_now;
    for (uint32_t y = 0; y < SIDE; ++y) {
        const uint8_t *row = (const uint8_t *)(uintptr_t)(image + ((2*y + 1)*h/(2*SIDE))*2u*w);
        cache_lines(row, 2u*w);
        for (uint32_t x = 0; x < SIDE; ++x) {
            uint32_t sx = (2*x + 1)*w/(2*SIDE);
            *out++ = row[sx + (sx & ~1u)];         /* bytes repeat as Y0 Y1 Cb Cr, full range */
        }
    }
}
/* Whole frame to 256x144 by exact area: a source pixel is SNN_W x SNN_H units and an
 * output pixel w x h of them, so nothing drifts and flat areas stay flat. */
static __attribute__((noinline)) void shrink(void) {
    const uint32_t image = g_pro_subj_report.image, w = g_pro_subj_report.width, h = g_pro_subj_report.height;
    uint32_t *sum = (uint32_t *)(void *)s_work.window;                  /* free until the first step */
    const uint32_t scale = 0xffffffffu/(w*h) + 1u;
    for (uint32_t y = 0, line = 0, left = SNN_H; y < SNN_H; ++y) {
        for (uint32_t x = 0; x < SNN_W; ++x) sum[x] = 0;
        for (uint32_t need = h; need;) {
            const uint32_t part = need < left ? need : left;
            const uint8_t *s = (const uint8_t *)(uintptr_t)(image + line*2u*w);
            if (left == SNN_H) cache_lines(s, 2u*w);
            uint32_t *d = sum;
            if (5*SNN_W == 2*w) {                   /* 640 wide: five pixels make two */
                const uint32_t f = part*(SNN_W/2);
                for (uint32_t x = 0; x < SNN_W/4; ++x, s += 20, d += 4) {
                    d[0] += f*(2u*s[0] + 2u*s[1] + s[4]);
                    d[1] += f*(s[4] + 2u*s[5] + 2u*s[8]);
                    d[2] += f*(2u*s[9] + 2u*s[12] + s[13]);
                    d[3] += f*(s[13] + 2u*s[16] + 2u*s[17]);
                }
            } else {
                for (uint32_t x = 0, sx = 0, have = SNN_W; x < SNN_W; ++x) {
                    uint32_t acc = 0;
                    for (uint32_t want = w; want;) {
                        uint32_t take = want < have ? want : have;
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
        uint8_t *out = s_work.luma + y*SNN_W;
        for (uint32_t x = 0; x < SNN_W; ++x) {
            uint32_t v = (uint32_t)(((uint64_t)sum[x]*scale + (1u << 31)) >> 32);
            out[x] = (uint8_t)(v > 255u ? 255u : v);
        }
    }
}

/* 1 when the picture is the one last examined. Also remembers it when asked. */
static int same_scene(const uint8_t *look, int remember) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < sizeof s_scene; ++i) {
        uint8_t v = look[(i/24*4 + 2)*SIDE + i%24*4 + 2];
        sum += (uint32_t)__builtin_abs(v - s_scene[i]);
        if (remember) s_scene[i] = v;
    }
    return sum < 2u*sizeof s_scene;
}

/* ---- Subjects over time ---- */
static uint32_t shared(const SnnBox *a, const SnnBox *b) {
    int32_t l = a->x > b->x ? a->x : b->x, t = a->y > b->y ? a->y : b->y;
    int32_t r = a->x+a->w < b->x+b->w ? a->x+a->w : b->x+b->w;
    int32_t d = a->y+a->h < b->y+b->h ? a->y+a->h : b->y+b->h;
    if (r <= l || d <= t) return 0;
    return (uint32_t)((r-l)*(d-t));
}
static uint32_t area(const SnnBox *b) { return (uint32_t)(b->w*b->h); }
static uint32_t iou(const SnnBox *a, const SnnBox *b) {      /* percent */
    uint32_t both = shared(a, b);
    return both/((area(a) + area(b) - both)/100u + 1u);
}
static int overlap(const SnnBox *a, const SnnBox *b) {       /* 30 % of the smaller box */
    uint32_t least = area(a) < area(b) ? area(a) : area(b);
    return shared(a, b)/3u > least/10u;
}
/* 8x8 brightness samples inside a box. */
static void sample(const uint8_t *look, const SnnBox *b, uint8_t *out) {
    for (int32_t i = 0; i < 64; ++i) {
        int32_t x = (b->x + (2*(i & 7) + 1)*b->w/16) >> 4, y = (b->y + (2*(i >> 3) + 1)*b->h/16) >> 4;
        x = x < 0 ? 0 : x > SIDE-1 ? SIDE-1 : x; y = y < 0 ? 0 : y > SIDE-1 ? SIDE-1 : y;
        out[i] = look[y*SIDE + x];
    }
}
static uint32_t differ(const uint8_t *a, const uint8_t *b) {   /* sum over 64 samples */
    uint32_t s = 0;
    for (int i = 0; i < 64; ++i) s += (uint32_t)__builtin_abs(a[i] - b[i]);
    return s;
}
static void place(SnnBox *b, int32_t x, int32_t y) {
    int32_t mx = SNN_UNIT - b->w, my = SNN_UNIT - b->h;
    b->x = (int16_t)(x < 0 ? 0 : x > mx ? mx : x);
    b->y = (int16_t)(y < 0 ? 0 : y > my ? my : y);
}
static int crowded(unsigned k) {
    for (unsigned i = 0; i < TRACKS; ++i)
        if (i != k && s_track[i].live && overlap(&s_track[i].box, &s_track[k].box)) return 1;
    return 0;
}
/* How much a detection differs from a remembered look, allowing 2 pixels of slack. */
static uint32_t unlike(const Track *t, const SnnBox *d) {
    uint32_t low = ~0u;
    uint8_t p[64];
    for (int32_t i = 0; i < 25; ++i) {
        SnnBox at = *d;
        place(&at, d->x + 16*(i%5 - 2), d->y + 16*(i/5 - 2));
        sample(s_then, &at, p);
        uint32_t v = differ(p, t->patch);
        if (v < low) low = v;
    }
    return low >> 6;
}

/* Between detections, move each box with its own brightness pattern. */
static void follow(uint32_t dt) {
    if (!dt || dt > GAP_MS) return;
    for (unsigned k = 0; k < TRACKS; ++k) {
        Track *t = s_track + k;
        if (!t->live) continue;
        SnnBox from = t->box, best = t->box;
        place(&best, from.x + t->vx*(int32_t)dt/256, from.y + t->vy*(int32_t)dt/256);
        const SnnBox guess = best;
        if (!crowded(k)) {                         /* while subjects overlap, coast */
            uint32_t low = ~0u;
            uint8_t p[64];
            int32_t mx = 0, my = 0;
            for (int32_t i = 0; i < 49 + 9; ++i) {     /* 6 pixels each way in steps of 2, then of 1 */
                if (i == 49) mx = (best.x - guess.x)/16, my = (best.y - guess.y)/16;
                int32_t dx = i < 49 ? 2*(i%7 - 3) : mx + (i - 49)%3 - 1;
                int32_t dy = i < 49 ? 2*(i/7 - 3) : my + (i - 49)/3 - 1;
                SnnBox at = guess;
                place(&at, guess.x + 16*dx, guess.y + 16*dy);
                sample(s_now, &at, p);
                uint32_t d = differ(p, t->patch) + 8u*(uint32_t)(__builtin_abs(dx) + __builtin_abs(dy));
                if (d < low) low = d, best = at;
            }
            t->lost = low >= 18u*64u;
            if (t->lost) best = guess;             /* pattern gone: coast */
            t->vx = (3*t->vx + (best.x - from.x)*256/(int32_t)dt)/4;
            t->vy = (3*t->vy + (best.y - from.y)*256/(int32_t)dt)/4;
        }
        t->box = best;
    }
}

/* A finished detection speaks about the picture it started from. Compare it with where the
 * tracks were then, and carry the movement since then over to the new box. */
static void associate(const SnnBox *d, uint32_t n, int hold, uint32_t now) {
    uint32_t used = 0;
    for (unsigned k = 0; k < TRACKS; ++k) s_track[k].matched = 0;
    for (;;) {
        uint32_t top = 0, bt = 0, bd = 0;
        for (uint32_t k = 0; k < TRACKS; ++k) for (uint32_t j = 0; j < n; ++j) {
            Track *t = s_track + k;
            if (!t->live || t->matched || (used >> j & 1u)) continue;
            uint32_t score = iou(&t->base, d + j);
            if (score < (hold ? 15u : 25u)) continue;
            if (hold) {                            /* same place and same look */
                uint32_t off = unlike(t, d + j)*3u;
                score += off < 150u ? 150u - off : 0u;
            }
            if (score > top) top = score, bt = k, bd = j;
        }
        if (!top) break;
        Track *t = s_track + bt;
        SnnBox b = d[bd];
        place(&b, b.x + t->box.x - t->base.x, b.y + t->box.y - t->base.y);
        t->box = b; t->seen = now; t->matched = 1; t->miss = 0; t->lost = 0;
        if (t->hits < 255) t->hits++;
        if (b.kind == t->kind) t->other = 0;       /* a kind must win twice to change */
        else if (++t->other >= 2) t->kind = b.kind, t->other = 0;
        used |= 1u << bd;
    }
    for (uint32_t j = 0; j < n; ++j) {
        if (used >> j & 1u) continue;
        for (unsigned k = 0; k < TRACKS; ++k) {
            Track *t = s_track + k;
            if (t->live) continue;
            __builtin_memset(t, 0, sizeof *t);
#if defined(PRO_PEOPLE) || defined(PRO_SECOND_LOOK)
            __builtin_memcpy(&t->base, d + j, sizeof t->base); __builtin_memcpy(&t->box, d + j, sizeof t->box); t->seen = now; t->live = t->matched = 1; t->kind = d[j].kind;
#else
            t->box = t->base = d[j]; t->seen = now; t->live = t->matched = 1; t->kind = d[j].kind;
#endif
            t->hits = 1;                           /* never enough alone, however high the score */
            sample(s_then, d + j, t->patch);
            break;
        }
    }
    for (unsigned k = 0; k < TRACKS; ++k) {
        Track *t = s_track + k;
        if (!t->live) continue;
        if (!t->matched) {                         /* gone: twice unseen, or unseen and not recognised */
            t->miss++;
            if (t->miss >= (hold ? crowded(k) ? 5 : 3 : 2) || t->hits < AGREE || (!hold && t->lost)) t->live = 0;
            else if (hold && (t->miss >= 2 || t->lost)) g_pro_subj_hold[0]++;
        } else if (!crowded(k)) {                  /* learn the look from the picture it was seen in */
            SnnBox b = t->box;
            place(&b, b.x - (t->box.x - t->base.x), b.y - (t->box.y - t->base.y));
            for (uint32_t j = 0; j < n; ++j) if (iou(d + j, &b) > 60u) { sample(s_then, d + j, t->patch); break; }
        }
    }
}

static void forget(void) {
#ifdef PRO_PEOPLE
    s_eye.n = s_eye.running = 0;
#endif
    for (unsigned k = 0; k < TRACKS; ++k) s_track[k].live = 0;
    s_primary = TRACKS;
    s_empty = s_busy = s_rival = 0;
}
static uint32_t stock(void) {
    g_pro_subj_report.boxes = g_pro_subj_report.owns = 0;
    return AF_TARGET_STOCK;
}

#if defined(PRO_PEOPLE) || defined(PRO_SECOND_LOOK)
static void conclude(const SnnBox *d, uint32_t n, int hold, uint32_t now) {
    SubjReport *r = &g_pro_subj_report;
    associate(d, n, hold, now);
    s_busy = 0; s_last_run = now;
    r->runs++; r->run_us = s_job_us; r->late_ms = now - s_job_ms;
    (void)same_scene(s_then, 1);
    int left = 0;
    for (unsigned k = 0; k < TRACKS; ++k) left |= s_track[k].live;
    s_empty = !left;
}
#endif
#ifdef PRO_SECOND_LOOK
#include "pro_subject_look.inc"
#endif
#ifdef PRO_PEOPLE
/* One short piece of checking the proposed faces. 1 when all are done. */
static int check_faces(int hold, uint32_t now) {
    if (s_eye.at < s_eye.n) {
        const SnnBox b = s_eye.box[s_eye.at];
        if (!s_eye.running) {
            const SubjReport *r = &g_pro_subj_report;
            const EyePicture p = {(const uint8_t *)(uintptr_t)r->image, r->width, r->height, cache_lines};
            if (gfx_eye_crop(&p, &b, s_work.luma, s_work.window, &s_eye.crop)) { gfx_snn_begin(s_eye_file, &s_work); s_eye.running = 1; }
            else s_eye.at++;
            return 0;
        }
        if (!gfx_snn_step(s_eye_file, &s_work)) return 0;
        s_eye.running = 0; s_eye.at++;
        const int32_t both = b.score + gfx_snn_top(s_eye_file, &s_work, SNN_KIND_FACE);
        if (both <= 0) return 0;
        SnnEye e[2], at = {0, 0, 0};
        if (gfx_snn_eyes(s_eye_file, &s_work, 0, e)) {        /* the better eye, as a place inside the box */
            int32_t x, y;
            gfx_eye_place(&s_eye.crop, e, &x, &y);
            x = (x - b.x)*256/b.w; y = (y - b.y)*256/b.h;
            if (x >= 0 && x <= 256 && y >= 0 && y <= 256) at = (SnnEye){(int16_t)x, (int16_t)y, 1};
        }
        s_eye.eye[s_eye.kept] = at;
        s_eye.box[s_eye.kept] = b;
        s_eye.box[s_eye.kept++].score = (int16_t)(both > 32767 ? 32767 : both);
        return 0;
    }
    conclude(s_eye.box, s_eye.kept, hold, now);
    for (unsigned k = 0; k < TRACKS; ++k) {        /* each face just seen takes its eye along */
        Track *t = s_track + k;
        if (!t->live || !t->matched) continue;
        for (uint32_t j = 0; j < s_eye.kept; ++j) {
            const SnnBox *b = s_eye.box + j;
            if (b->w == t->box.w && b->h == t->box.h && b->score == t->box.score && b->cell == t->box.cell) {
                t->eye = s_eye.eye[j].score > 0; t->ex = s_eye.eye[j].x; t->ey = s_eye.eye[j].y;
            }
        }
    }
    return 1;
}
/* Focus goes to the eye when there is one: a box around it, a quarter of the face. */
static AfTarget at_eye(const Track *t) {
    AfTarget a = {t->box.x, t->box.y, t->box.w, t->box.h};
    if (!t->eye) return a;
    /* never under 32 pixels, stock's smallest square, or it would be enlarged past the edge of the picture */
    a.w = (int16_t)(t->box.w > 4*80 ? t->box.w/4 : 80); a.h = (int16_t)(t->box.h > 4*104 ? t->box.h/4 : 104);
    const int32_t x = t->box.x + t->ex*t->box.w/256 - a.w/2, y = t->box.y + t->ey*t->box.h/256 - a.h/2;
    a.x = (int16_t)(x < 0 ? 0 : x > SNN_UNIT - a.w ? SNN_UNIT - a.w : x);
    a.y = (int16_t)(y < 0 ? 0 : y > SNN_UNIT - a.h ? SNN_UNIT - a.h : y);
    return a;
}
#endif
static void finish(uint32_t kinds, int hold, uint32_t now) {
    SubjReport *r = &g_pro_subj_report;
    const SnnHeader *h = (const SnnHeader *)(const void *)s_file;
    SnnBox d[FOUND];
    int32_t point[4];
    for (unsigned k = 0; k < SNN_CLASSES; ++k) {
        r->top[k] = 0;
        if (k < h->classes) { gfx_snn_point(s_file, &s_work, k, point); r->top[k] = point[0] - h->cutoff[k]; }
    }
#ifdef PRO_PEOPLE
    if (s_mode == P_HUMAN) {                       /* copied out, so the eye model may have s_work now */
        s_eye.n = (uint8_t)gfx_snn_boxes(s_file, &s_work, kinds, FACE_SLACK, s_eye.box, CHECKS);
        s_eye.at = s_eye.kept = s_eye.running = 0;
        s_busy = 2;
        return;
    }
#endif
#ifdef PRO_SECOND_LOOK
    if (look_wanted(h)) { look_plan(point, kinds, hold, now); return; }
#endif
    uint32_t n = gfx_snn_boxes(s_file, &s_work, kinds, 0, d, FOUND);    /* strictly above the cutoff */
    associate(d, n, hold, now);
    s_busy = 0; s_last_run = now;
    r->runs++; r->run_us = s_job_us; r->late_ms = now - s_job_ms;
    (void)same_scene(s_then, 1);
    int left = 0;
    for (unsigned k = 0; k < TRACKS; ++k) left |= s_track[k].live;
    s_empty = !left;
}

/* Which track is the target. Only one seen by AGREE detections in a row, each of a new
 * picture, each above the cutoff and in the same place, so a single signal never reaches
 * AF. The present one keeps the role until it is lost, or until
 * another is clearly better in two detections running: nearer the centre for one kind,
 * a higher margin in AUTO. */
static void choose(uint32_t mode, int hold, int fresh) {
    unsigned best = TRACKS;
    int32_t top = 0, held = 0;
    for (unsigned k = 0; k < TRACKS; ++k) {
        const Track *t = s_track + k;
        if (!t->live || t->hits < AGREE) continue;
        int32_t dx = (2*t->box.x + t->box.w - SNN_UNIT)/16, dy = (2*t->box.y + t->box.h - SNN_UNIT)/16;
        int32_t v = 40000 - dx*dx - dy*dy;         /* 21568 or more */
        if (mode == P_AUTO) v += 24*t->box.score;
        if (k == s_primary) held = v;
        if (best == TRACKS || v > top) top = v, best = k;
    }
    if (s_primary >= TRACKS || !s_track[s_primary].live) { s_primary = (uint8_t)best; s_rival = 0; return; }
    if (best == s_primary || top - held < (mode == P_AUTO ? 24*SWITCH : 3000)) { if (fresh) s_rival = 0; return; }
    if (fresh && ++s_rival >= 2) {
        s_rival = 0;
        if (hold) g_pro_subj_hold[1]++; else s_primary = (uint8_t)best;
    }
}

uint32_t gfx_af_target_find(uint32_t mode, uint32_t people, AfTarget out[AF_TARGET_MAX]) {
    SubjReport *r = &g_pro_subj_report;
    const uint32_t chosen = mode;
    s_alive = now_ms();
#ifdef PRO_PEOPLE
    if (mode == P_HUMAN && pro_af_option(AFOPT_PEOPLE) != 1) mode = P_STOCK;        /* PEOPLE FINDER is off: stock alone, no file is opened */
#endif
    if (mode != s_mode) {                          /* a new choice looks at the cards again */
        s_mode = (uint8_t)mode;
        s_ld.have = s_ld.tries = 0; s_people_run = 0; s_file_ok = 0; r->load_error = 0; r->model = 0;
        s_done = s_late = 0; r->why = SUBJ_WHY_LOADING; r->why_ms = s_alive;
        s_people_seen = now_ms() - PEOPLE_MS;
#ifdef PRO_PEOPLE
        s_eye.ok = s_eye.tries = 0;
#endif
#ifdef PRO_SECOND_LOOK
        s_look.slow = 0;
#endif
        forget();
    }
#ifdef PRO_PEOPLE
    if (mode < P_AUTO || mode > P_VEHICLE) {
#else
    if (mode != P_AUTO && (mode < P_BIRD || mode > P_VEHICLE)) {
#endif
        if (s_ld.step != LD_IDLE) load_step(0, now_ms());
        if (r->magic) { r->mode = chosen; r->why = SUBJ_WHY_NONE; (void)stock(); }
#ifdef PRO_SUBJECT_BENCH
        if (!mode && task_context()) gfx_subject_bench(&s_work);
#endif
        return AF_TARGET_STOCK;
    }
    const uint32_t now = now_ms(), start = (uint32_t)gfx_pro_hil_hw_now_us(), dt = now - s_last_pass;
    r->magic = 0x324A4253u; r->mode = mode; r->passes++;
    s_last_pass = now;
    if (dt > GAP_MS) {                             /* stopped for a while: check and start again */
        if (s_busy) { r->dropped++; if (s_late < 3) s_late++; }     /* passes this far apart never finish a detection */
        if (dt > ALIVE_MS) r->why_ms = now;        /* Playback, a menu: that time was no fault of the detector */
#ifdef PRO_PEOPLE
        if (mode == P_HUMAN) s_ld.since = now;     /* nor of the card: an answer has its full time again */
#endif
        forget(); s_last_check = now - CHECK_MS - 1u;
    }
    load_step(mode, now);
#ifdef PRO_PEOPLE
    /* Stock first: with one face from stock its list goes through untouched, at once. */
    if (mode == P_HUMAN) {
        if (people) s_people_seen = now;
        if (people || !s_eye.ok) { because(s_eye.ok ? SUBJ_WHY_STOCK_FACE : load_why(), now); forget(); return stock(); }
        if (now - s_people_seen < PEOPLE_MS) { because(SUBJ_WHY_STOCK_FACE, now); return stock(); }
    }
#endif
    if (!s_ld.have || !s_file_ok) { because(load_why(), now); forget(); return stock(); }                 /* no model: stock faces stay */
    if (now - s_last_check > CHECK_MS && !s_busy) {                             /* still the file that was checked? */
        s_last_check = now;
        if (((const SnnHeader *)(const void *)s_file)->crc != s_model_crc || !file_good(s_bytes)) {
            s_file_ok = 0; r->load_error = 4; because(SUBJ_WHY_BAD_FILE, now); forget(); return stock();
        }
#ifdef PRO_PEOPLE
        if (mode == P_HUMAN && (((const SnnHeader *)(const void *)s_eye_file)->crc != s_eye.crc || !gfx_snn_check_eye(s_eye_file, s_eye.bytes))) {
            s_eye.ok = 0; s_eye.tries = 2; r->load_error = 4; because(SUBJ_WHY_BAD_FILE, now); forget(); return stock();
        }
#endif
    }
    r->model = file_kinds();
    if (!find_picture()) { because(SUBJ_WHY_NO_PICTURE, now); forget(); return stock(); }

    /* AUTO puts people first. Two passes with a face hand over to stock, and the subject
     * comes back only after PEOPLE_MS without one, so a blink does not swap targets. */
    if (mode == P_AUTO) {
        if (people) {
            if (s_people_run < 2) s_people_run++;
            if (s_people_run >= 2 || s_primary >= TRACKS) { s_people_seen = now; forget(); return stock(); }
        } else {
            s_people_run = 0;
            if (now - s_people_seen < PEOPLE_MS) return stock();
        }
    }

    const int hold = pro_af_option(AFOPT_SUBJ_HOLD) == 1;
    const uint32_t kinds = r->model & (mode == P_AUTO ? ALL_KINDS : 1u << mode);
    int any = 0, unsure = 0, fresh = 0;
    for (unsigned k = 0; k < TRACKS; ++k) {
        Track *t = s_track + k;
        if (t->live && now - t->seen > (hold ? HOLD_MS + STALE_MS : STILL_MS + STALE_MS)) t->live = 0;
        any |= t->live; unsure |= t->live && (t->hits < AGREE || t->miss);
    }
    const int due = !s_busy && now - s_last_look >= (any ? NEXT_MS : SEARCH_MS);
    if (due || any) glance();
    if (any) follow(dt);
    if (s_busy && now - s_job_ms > STALE_MS) { s_busy = 0; r->dropped++; if (s_late < 3) s_late++; }    /* too late to be useful: start afresh */
    if (due) {
        s_last_look = now;
        if (now - s_last_run < STILL_MS && r->runs && same_scene(s_now, 0) && !unsure && (any || s_empty)) {
            r->skipped++;                          /* nothing moved: keep the answer, save power */
            for (unsigned k = 0; k < TRACKS; ++k) if (s_track[k].live) s_track[k].seen = now;
        } else {
            shrink();
            __builtin_memcpy(s_then, s_now, sizeof s_then);
            for (unsigned k = 0; k < TRACKS; ++k) s_track[k].base = s_track[k].box;
            gfx_snn_begin(s_file, &s_work);
            s_busy = 1; s_job_ms = now; s_job_us = (uint32_t)gfx_pro_hil_hw_now_us() - start;
        }
    }
#ifdef PRO_SECOND_LOOK
    if (pro_af_option(AFOPT_LOOK) != 1) s_look.slow = 0;
    else if (s_busy) {
        g_pro_subj_look.gap_ms = dt;
        if (dt > g_pro_subj_look.gap_worst_ms) g_pro_subj_look.gap_worst_ms = dt;
    }
    if (s_busy >= LOOK_WAIT) fresh = look_run(kinds, hold, any, now, start);
    else
#endif
    if (s_busy) {
        const uint32_t from = (uint32_t)gfx_pro_hil_hw_now_us();
        int done = 0;
        for (uint32_t i = 0; i < SLICE_STEPS && !done && (uint32_t)gfx_pro_hil_hw_now_us() - start < SLICE_US; ++i)
#ifdef PRO_PEOPLE
        {
            /* cutting out a large face takes about 11 ms in one piece: only in the first half of a pass */
            if (s_busy == 2 && !s_eye.running && s_eye.at < s_eye.n && (uint32_t)gfx_pro_hil_hw_now_us() - start >= SLICE_US/2u) break;
            done = s_busy == 2 ? check_faces(hold, now) : gfx_snn_step(s_file, &s_work);
        }
#else
            done = gfx_snn_step(s_file, &s_work);
#endif
        s_job_us += (uint32_t)gfx_pro_hil_hw_now_us() - from;
#ifdef PRO_PEOPLE
        if (done && s_busy == 1) { finish(kinds, hold, now); fresh = s_busy == 0; }
        else if (done) { r->run_us = s_job_us; fresh = 1; }
#elif defined(PRO_SECOND_LOOK)
        if (done) { finish(kinds, hold, now); fresh = s_busy == 0; }     /* else a closer look follows */
#else
        if (done) { finish(kinds, hold, now); fresh = 1; }
#endif
    }
    if (fresh) { s_done = 1; s_late = 0; }
    because(s_late >= 3 ? SUBJ_WHY_TOO_SLOW : s_done ? SUBJ_WHY_NONE : SUBJ_WHY_STARTING, now);
    choose(mode, hold, fresh);
    /* Before the returns below: a search without a target is often the longest. */
    const uint32_t took = (uint32_t)gfx_pro_hil_hw_now_us() - start;
    if (took > r->worst_us) r->worst_us = took;

    uint32_t n = 0;
    if (s_primary < TRACKS) {
        const Track *t = s_track + s_primary;
        out[n++] = (AfTarget){t->box.x, t->box.y, t->box.w, t->box.h};
        r->best = t->box; r->best.kind = t->kind;
        /* HOLD hands over one subject only, so focus cannot change to a passer-by. */
        for (unsigned k = 0; !hold && k < TRACKS; ++k)
            if (k != s_primary && s_track[k].live && s_track[k].hits >= AGREE)
                out[n++] = (AfTarget){s_track[k].box.x, s_track[k].box.y, s_track[k].box.w, s_track[k].box.h};
    }
#ifdef PRO_PEOPLE
    if (mode == P_HUMAN) {
        if (!n) return stock();
        n = 0;
        out[n++] = at_eye(s_track + s_primary);
        for (unsigned k = 0; !hold && k < TRACKS; ++k)
            if (k != s_primary && s_track[k].live && s_track[k].hits >= AGREE) out[n++] = at_eye(s_track + k);
    }
#endif
    if (!n && mode == P_AUTO) return stock();
    r->boxes = n; r->owns = 1;
    return n;
}

uint32_t gfx_subj_badge(void) {
    const SubjReport *r = &g_pro_subj_report;
#ifdef PRO_PEOPLE
    /* HUMAN is asked only with PEOPLE FINDER on. Each case without a working detector says so. */
    if (gfx_pro_native_menus_get_ai_subject_af() == P_HUMAN) {
        /* The face task may write a time after the clock was read here, so differences are signed. */
        static uint32_t s_asked, s_shown;                                                 /* screen task only: the label is on since */
        const uint32_t now = now_ms(), why = r->why;
        __asm__ volatile("dmb sy" ::: "memory");                                          /* the reason first, then its time: see because() */
        const int32_t waits = (int32_t)(now - r->why_ms), silent = (int32_t)(now - s_alive);
        if (now - s_asked > 1000u) s_shown = now;
        s_asked = now;
        if (silent > ALIVE_MS && now - s_shown > ALIVE_MS) return SUBJ_BADGE_STOPPED;     /* the camera makes no face passes at all */
        if (s_mode != P_HUMAN) return SUBJ_BADGE_LOOKING;                                 /* switched on a moment ago */
        if (why == SUBJ_WHY_NO_FILE || why == SUBJ_WHY_BAD_FILE) return SUBJ_BADGE_NO_MODEL;
        if (why == SUBJ_WHY_CARD_FAULT) return SUBJ_BADGE_STOPPED;
        if (silent > ALIVE_MS) return SUBJ_BADGE_LOOKING;                                 /* just back from Playback or a menu */
        if (why > SUBJ_WHY_CARD_FAULT && waits > WAIT_MS) return SUBJ_BADGE_STOPPED;
        if (why) return SUBJ_BADGE_LOOKING;
    }
#endif
    if (!s_ld.have) return r->load_error ? SUBJ_BADGE_NO_MODEL : SUBJ_BADGE_LOOKING;
    if (!s_file_ok) return SUBJ_BADGE_NO_MODEL;
    if (s_primary < TRACKS && r->owns && r->boxes) return SUBJ_BADGE_FOUND | (uint32_t)s_track[s_primary].kind << 8;
    return SUBJ_BADGE_LOOKING;
}
