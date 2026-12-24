/* SPDX-License-Identifier: GPL-2.0-only
 * The card loader against a card that answers late or not at all, a photo saver that needs both open files of the
 * card, and a camera that switches off, opens Playback, starts a clip or loses its card at every single file call. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef void (*Io)(int32_t, uint32_t);
typedef void (*Found)(int32_t);
static uint32_t now, in_ui;                                 /* 10 ms */
static uint32_t mode, next_mode, screen, movie, clip, blocked;
static uint32_t mounted[2];
static uint32_t sim_word(uint32_t a);
static uint32_t sim_mounted(uint32_t drive);
static uint32_t pro_sd_mapped(uint32_t drive);
static uint32_t sim_open(Io cb, const char *path, uint32_t how);
static void sim_read(Io cb, uint32_t file, uint32_t len, void *buf);
static void sim_seek(Io cb, uint32_t file, uint64_t to, uint32_t origin);
static void sim_close(Io cb, uint32_t file, uint32_t a, uint32_t b);
static uint32_t sim_free(void), sim_take(void);
static void sim_give(void);
static uint32_t stuck;
static void sim_first(uint32_t drive, Found cb, void *entry, const char *dir, const char *pattern);
static void sim_next(uint32_t drive, Found cb, void *entry);
static int32_t sim_send(uint32_t queue, const void *msg);
static int32_t sim_receive(uint32_t queue, void *msg, uint32_t wait);
static void sim_commit(uint32_t group, uint32_t value);
static uint32_t took_all, saving, dial = 1;

#define PRO_CARD_SIM 1
#define PRO_CARD_FILES 1
#define RD8(a)  ((uint8_t)sim_word(a))
#define RD16(a) ((uint16_t)sim_word(a))
#define RD32(a) sim_word(a)
#define TICKS now
#define FENCE() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define FS_MOUNTED sim_mounted
#define FS_OPEN sim_open
#define FS_READ sim_read
#define FS_CLOSE sim_close
#define FS_SEEK sim_seek
#define FS_FIND_FIRST sim_first
#define FS_FIND_NEXT sim_next
#define MSG_SEND sim_send
#define MSG_RECEIVE sim_receive
#define UI_FREE sim_free
#define CARD_STUCK stuck
#define CARD_FREE sim_free
#define CARD_TAKE sim_take
#define CARD_GIVE sim_give
#define UI_COMMIT sim_commit
#define UI_TAKE_ALL(x) (++took_all)
#include "../payload/src/pro_card_load.c"

/* ---- the card ---- */
static struct { char path[40]; char *data; uint32_t size, attr; } file[8];
static uint32_t files;
static struct { Io io; Found found; int32_t status; uint32_t count, due, never; void *to; const void *from; } due;
static uint32_t waiting, opened, at, calls, open_file_no, listed, drive_of_file;
static uint32_t number, full, jump, in_card;                /* number: the last handle */
static uint32_t swap;                                       /* when another card is put in: out after 1 s, in after 1.5 s */
static uint32_t mine, other_until;                          /* the mark: held here, held by another feature of ours */
static uint32_t taken, shutter;                             /* places stock holds, and when a photo began */
static uint32_t queue_wakes, menu_open;

/* ---- what happens at which call ---- */
enum { NOTHING, LATE, VERY_LATE, NEVER, PULL, PLAY, POWER, NEXT_PLAY, CLIP, CLIP_SCREEN, MOVIE_MODE, REPLACE, DROP, FAIL, PHOTO, EVENTS, SWAP };
static uint32_t event, event_at, stopped;                   /* stopped: only a close may follow */

/* A photo: 300 ms after the shutter stock opens two files on this card and holds them for 500 ms. */
static uint32_t in_photo(void) { return shutter && now - shutter < 80u; }
static uint32_t sim_free(void) { return !saving && !in_photo(); }
static uint32_t sim_take(void) {
    assert(!in_ui && !in_card && !mine);
    return now < other_until ? 0u : (mine = 1u);
}
static void sim_give(void) { assert(mine && !opened); mine = 0; }
/* No file of ours is open while the loader runs, nor when the photo saver comes for its two places. */
static void check_places(void) {
    if (!in_card && !waiting) assert(!opened);
    if (opened) assert(mine);
    if (in_photo() && now - shutter >= 30u) assert(!opened);
}
static uint32_t sim_word(uint32_t a) {
    switch (a) {
    case 0x01CBFC98u:
        check_places();
        if (jump && !in_card && !--jump) { now += 200u; if (!waiting) number = 0; }  /* no time for 2 s, a new mount */
        return mode;
    case 0x01CC0AA7u: return dial;
    case 0x01CBFC9Bu: return next_mode;
    case 0x01CC6424u: return screen;
    case 0x01CBF518u: return movie ? 0x04000000u : 0u;
    case 0x02F3BDECu: return clip;
    case 0x01CBFFDAu: return blocked;
    }
    assert(!"address");
    return 0u;
}
static uint32_t sim_mounted(uint32_t drive) { assert(drive == 'A' || drive == 'B'); return mounted[drive - 'A'] && !(swap && now - swap >= 100u && now - swap < 150u) ? 4u : 0u; }
static uint32_t pro_sd_mapped(uint32_t drive) { return mounted[drive - 'A']; }

static void other_choice(void) { in_ui = 1; assert(!pro_card_use(PRO_CARD_LUT, 0x7D9u, 1u, 0)); in_ui = 0; }

static void begin_call(uint32_t drive, uint32_t closes) {
    assert(!in_ui && !waiting && mine);                     /* never from the menu, one at a time */
    assert(mounted[drive - 'A']);                           /* stock would hang */
    assert(!stopped || closes);
    check_places();
    memset(&due, 0, sizeof due);
    due.due = now + 1u;
    waiting = 1;
    if (++calls != event_at) return;
    switch (event) {
    case LATE:       due.due = now + 390u; break;
    case VERY_LATE:  due.due = now + 1000u; break;
    case NEVER:      due.never = 1; break;
    case PULL:       mounted[0] = mounted[1] = 0; due.status = -5; opened = 0; stopped = 1; break;
    case PLAY:       mode = 4; stopped = 1; break;
    case POWER:      next_mode = 14; stopped = 1; break;
    case NEXT_PLAY:  next_mode = 4; stopped = 1; break;
    case CLIP:       clip = 0x4000; stopped = 1; break;
    case CLIP_SCREEN: screen = 0x208; stopped = 1; break;
    case MOVIE_MODE: movie = 1; stopped = 1; break;
    case REPLACE:    other_choice(); break;
    case DROP:       in_ui = 1; pro_card_drop(PRO_CARD_LUT); in_ui = 0; stopped = 1; break;
    case FAIL:       due.status = -5; break;
    case PHOTO:      shutter = now; break;
    case SWAP:       swap = now; other_until = now + 300u; break;
    }
}

static uint32_t sim_open(Io cb, const char *path, uint32_t how) {
    assert(!how && !opened && !in_card && sim_free() && (path[0] == 'A' || path[0] == 'B') && path[1] == ':');
    uint32_t i = 0;
    while (i < files && strcmp(file[i].path, path)) ++i;
    begin_call((uint32_t)path[0], 0);
    due.io = cb;
    if (full) { due.status = full == 2u ? 0 : 5; due.count = full == 2u ? 0u : 0x1000u; return 0; }   /* no free handle: 0, and still an answer */
    ++number;
    if (i == files) due.status = 6;                         /* missing: a handle, then an error */
    if (taken >= 2u) due.status = 8;                        /* both places taken: the same */
    if (!due.status) { opened = number; due.count = number; }
    at = 0; open_file_no = i; drive_of_file = (uint32_t)path[0];
    return number;
}
static void sim_read(Io cb, uint32_t f, uint32_t len, void *buf) {
    assert(in_card && f && f == opened && len && len <= 8192u && !((uintptr_t)buf & 63u));
    begin_call(drive_of_file, 0);
    uint32_t left = file[open_file_no].size - at, n = left < len ? left : len;
    due.io = cb;
    if (!left && !due.status) due.status = 8;
    if (due.status) return;
    due.to = buf; due.from = file[open_file_no].data + at; due.count = n;
    at += n;
}
static void sim_seek(Io cb, uint32_t f, uint64_t to, uint32_t origin) {
    assert(in_card && f && f == opened && !origin && to <= file[open_file_no].size);
    begin_call(drive_of_file, 0);
    due.io = cb;
    at = (uint32_t)to;
}
static void sim_close(Io cb, uint32_t f, uint32_t a, uint32_t b) {
    assert(in_card && f && f == opened && !a && !b);        /* the handle is surely ours only in the card task */
    begin_call(drive_of_file, 1);
    due.io = cb;
    opened = 0;
}
static const char *folder;
static void sim_next(uint32_t drive, Found cb, void *entry) {
    begin_call(drive, 0);
    due.found = cb;
    while (listed < files && (file[listed].path[0] != (char)drive || strncmp(file[listed].path + 3, folder, strlen(folder)))) ++listed;
    if (due.status) return;
    if (listed == files) { due.status = 8; return; }
    strcpy(entry, file[listed].path + 3 + strlen(folder));
    ((uint8_t *)entry)[0x30] = (uint8_t)file[listed].attr;
    memcpy((uint8_t *)entry + 0x34, &file[listed].size, 4);
    ++listed;
}
static void sim_first(uint32_t drive, Found cb, void *entry, const char *dir, const char *pattern) {
    uint32_t log = !strcmp(dir + 1, ":\\LOG");
    assert((log || !strcmp(dir + 1, ":\\LUTS")) && dir[0] == (char)drive && !strcmp(pattern, log ? "*.FLO*" : "*.CUB*"));
    folder = log ? "LOG\\" : "LUTS\\";
    listed = 0;
    sim_next(drive, cb, entry);
}

/* ---- the camera ---- */
static void deliver(void) {
    waiting = 0;
    if (due.to) memcpy(due.to, due.from, due.count);
    in_card = 1;
    if (due.io) due.io(due.status, due.count); else due.found(due.status);
    in_card = 0;
}
static int32_t sim_send(uint32_t queue, const void *msg) {
    assert(queue == 146u && ((const Msg *)msg)->id == WAKE && !((const Msg *)msg)->len);
    if (queue_wakes < 48u) ++queue_wakes;
    return 0;
}
static void (*at_event)(void);                              /* after the loader, before the UI task looks */
static int32_t sim_receive(uint32_t queue, void *msg, uint32_t wait) {
    assert(!in_ui && queue == 146u);
    uint32_t end = now + wait / 10u;
    while (!queue_wakes && waiting && !due.never && (wait == ~0u || due.due <= end)) {
        if (due.due > now) now = due.due;
        deliver();
    }
    if (queue_wakes) { --queue_wakes; ((Msg *)msg)->id = WAKE; return 0; }
    if (wait != ~0u && now < end) now = end;
    return -50;                                             /* also ends the endless wait of the task */
}
static uint32_t applied[PRO_CARD_KINDS];
static void sim_commit(uint32_t group, uint32_t value) {
    uint32_t kind = group == 0x7DAu ? PRO_CARD_RECIPE : group == 0x7EBu ? PRO_CARD_LENS : group == 0x7F0u ? PRO_CARD_LOG : PRO_CARD_LUT;
    assert(in_ui && value);
    if (kind == PRO_CARD_LUT || kind == PRO_CARD_LOG) { pro_card_drop(PRO_CARD_LUT); pro_card_drop(PRO_CARD_LOG); }  /* as the menu does before each choice */
    assert(pro_card_use(kind, group, value, kind == PRO_CARD_LUT || kind == PRO_CARD_LOG ? 0 : "X"));
    ++applied[kind];
}

static void ui(void) {                                      /* stock asks for a menu value */
    in_ui = 1;
    if (pro_card_due()) pro_card_apply(!menu_open);
    in_ui = 0;
}
static void loader(void) {                                  /* the loader until it sleeps, then the UI task */
    uint64_t space[4];
    int32_t rc;
    do rc = (int32_t)gfx_pro_card_receive(146u, space, ~0u); while (rc != -50);
    if (at_event && pro_card_due()) at_event();
    ui();
}
static void choose(uint32_t kind, uint32_t group, uint32_t value, const char *path) {
    uint32_t before = now, n = calls;
    in_ui = 1;
    assert(!pro_card_use(kind, group, value, path) && pro_card_row(kind) == PRO_CARD_LOADING);
    assert(now == before && calls == n);
    in_ui = 0;
}
static void quiet(void) {
    mode = 3; next_mode = screen = movie = clip = blocked = 0;
    mounted[0] = 1; mounted[1] = 0; shutter = 0;
    event = event_at = stopped = calls = 0;
}
static void add(const char *path, char *data, uint32_t size) {
    strcpy(file[files].path, path);
    file[files].data = data; file[files].size = size; file[files++].attr = 0;
}
static uint32_t cube(char *out, uint32_t dim, const char *line) {
    uint32_t n = (uint32_t)snprintf(out, 60, "TITLE \"x\"\nLUT_3D_SIZE %u\n", dim), len = (uint32_t)strlen(line);
    for (uint32_t i = 0; i < dim * dim * dim; ++i, n += len) memcpy(out + n, line, len + 1u);
    return n;
}
static uint32_t row(uint32_t kind) { return pro_card_row(kind); }

static const uint16_t *expect;
static uint32_t seen;
static void still_old(void) { assert(gfx_pro_hwlut_card_lut() == expect && row(PRO_CARD_LUT) == PRO_CARD_LOADING); ++seen; }
static void other_dial(void) { dial = 7; }
static void to_movie(void) { movie = 1; }
int main(void) {
    static char red[1700000], green[60000], text[700];
    uint32_t red_size = cube(red, 33, "1.000000 0.000000 0.000000\n"), green_size = cube(green, 16, "0 1 0\n");

    /* Nothing asked: the task does nothing, and stock's own messages pass. */
    quiet();
    loader();
    assert(!calls && !gfx_pro_hwlut_card_lut() && !row(PRO_CARD_LUT));

    /* No card, no file, then a file. */
    mounted[0] = 0;
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader(); ui();
    assert(row(PRO_CARD_LUT) == PRO_CARD_NO_CARD);
    quiet();
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader(); ui();
    assert(row(PRO_CARD_LUT) == PRO_CARD_NO_FILE && !applied[0]);
    add("A:\\LUTS\\USER.CUB", red, red_size);
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0);
    at_event = still_old; loader(); at_event = 0;
    assert(seen == 1);                                      /* the UI task decides when */
    const uint16_t *lut = gfx_pro_hwlut_card_lut();
    assert(applied[0] == 1 && lut && lut[0] == 4095 && !lut[1] && !row(PRO_CARD_LUT) && !took_all && !opened);

    /* From the film list. Stock's menu ends with "take all settings into use". */
    file[0].data = green; file[0].size = green_size;
    expect = lut;
    choose(PRO_CARD_LUT, FILM, 0x23u, 0);
    at_event = still_old; loader(); at_event = 0;
    assert(seen == 2);
    assert(gfx_pro_hwlut_card_lut() != lut && gfx_pro_hwlut_card_lut()[1] == 4095 && took_all == 1);
    lut = gfx_pro_hwlut_card_lut();

    /* Every length that cuts a good file, and sizes around one read. */
    for (uint32_t size = 0; size < green_size - 1u; size += 509u) {
        file[0].size = size;
        choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader(); ui();
        assert(row(PRO_CARD_LUT) == PRO_CARD_CUT_OFF || row(PRO_CARD_LUT) == PRO_CARD_BAD_FILE);
        assert(gfx_pro_hwlut_card_lut() == lut && lut[1] == 4095 && !opened);
    }
    for (uint32_t extra = 0; extra < 3; ++extra) {
        memset(green + green_size, '\n', 40000 - green_size);
        file[0].size = (green_size / 8192u + 1u) * 8192u - 1u + extra;
        choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader(); ui();
        assert(!row(PRO_CARD_LUT) && gfx_pro_hwlut_card_lut()[1] == 4095);
    }

    /* Files that end exactly with a piece. The last seek goes to the end. */
    for (uint32_t pieces = green_size / 8192u; pieces <= green_size / 8192u + 2u; ++pieces) {
        static char even[65536];
        memset(even, '\n', sizeof even);
        memcpy(even, green, green_size);
        file[0].data = even; file[0].size = pieces * 8192u;
        if (green_size > file[0].size) continue;
        quiet();
        choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader(); ui();
        assert(!row(PRO_CARD_LUT) && gfx_pro_hwlut_card_lut()[1] == 4095 && calls == 3u + 4u * pieces);
    }

    /* Each event at each call of a whole job. */
    red_size = cube(red, 17, "1.000000 0.000000 0.000000\n");
    file[0].data = red; file[0].size = red_size;
    quiet();
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader(); ui();
    uint32_t total = calls;
    assert(total > 25u && gfx_pro_hwlut_card_lut()[0] == 4095);
    for (event = LATE; event < EVENTS; ++event) for (uint32_t k = 1; k <= total; ++k) {
        uint32_t what = event;
        quiet();
        lut = gfx_pro_hwlut_card_lut();
        uint32_t before = applied[0], began = now;
        choose(PRO_CARD_LUT, 0x7D9u, 1u, 0);
        event = what; event_at = k;
        loader();
        if (what == PHOTO) { now += 100u; ui(); }           /* the photo is saved first */
        uint32_t closing = k == total, says = row(PRO_CARD_LUT);
        if (what == NEVER) { assert(waiting && now - began < 600u); }
        else assert(!waiting);
        assert(!opened || waiting);                         /* also after a late or bad answer */
        uint32_t left_open = what == FAIL && k % 4u == 3u;  /* the close: the file may still be open */
        assert(stuck == left_open && mine == (waiting || left_open));
        if (what != LATE && what != REPLACE && what != PHOTO) assert(gfx_pro_hwlut_card_lut() == lut);
        switch (what) {
        case LATE: case REPLACE: case PHOTO:
            assert(applied[0] == before + 1u && !row(PRO_CARD_LUT)); break;
        case VERY_LATE: case NEVER:
            assert(row(PRO_CARD_LUT) == PRO_CARD_IO_ERROR && applied[0] == before); break;
        case PULL:
            assert(row(PRO_CARD_LUT) != PRO_CARD_LOADING || closing); break;
        case PLAY: case POWER: case NEXT_PLAY: case CLIP: case CLIP_SCREEN: case MOVIE_MODE:
            assert(says == PRO_CARD_BUSY && applied[0] == before && gfx_pro_hwlut_card_lut() == lut); break;
        case DROP:
            assert(!says && applied[0] == before && gfx_pro_hwlut_card_lut() == lut); break;
        case FAIL:
            assert(row(PRO_CARD_LUT) == PRO_CARD_IO_ERROR && applied[0] == before); break;
        }
        event = what;
        if (what == NEVER) {                                /* the next choice says BUSY and touches nothing */
            quiet();
            uint32_t n = calls;
            choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader(); ui();
            assert(row(PRO_CARD_LUT) == PRO_CARD_BUSY && calls == n && waiting);
            due.never = 0; loader();                        /* the answer comes after all */
            assert(!waiting && !opened);
        }
        if (left_open) {                                    /* nothing of ours opens a file until a restart */
            uint32_t n = calls;
            choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader(); ui();
            assert(row(PRO_CARD_LUT) == PRO_CARD_BUSY && calls == n && mine);
            stuck = mine = 0;
        }
        /* It works again afterwards. */
        quiet();
        choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader(); ui();
        assert(!row(PRO_CARD_LUT) && gfx_pro_hwlut_card_lut()[0] == 4095 && !opened);
        event = what;
    }

    /* A camera that is busy from the start, and one that becomes busy before the UI task gets the event. */
    for (uint32_t m = 0; m < 16; ++m) {
        quiet();
        mode = m;
        choose(PRO_CARD_LUT, 0x7D9u, 1u, 0);
        loader(); ui();
        assert((row(PRO_CARD_LUT) == 0) == (m == 3 || m == 5) && (calls != 0) == (m == 3 || m == 5));
    }
    /* Playback, power-off, a clip or a photo after the last read: the old look stays and the new one waits. */
    for (uint32_t i = 0; i < 6; ++i) {
        quiet();
        expect = gfx_pro_hwlut_card_lut(); seen = 0;
        choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); at_event = still_old;
        uint32_t *busy[] = { &mode, &next_mode, &clip, &screen, &saving, &shutter };
        static const uint32_t to[] = { 4, 14, 0x4000, 0x208, 1, 1 };
        uint64_t space[4];
        while ((int32_t)gfx_pro_card_receive(146u, space, ~0u) != -50) {}
        *busy[i] = i == 5 ? now : to[i];
        for (uint32_t k = 0; k < 40; ++k) { ui(); still_old(); assert(pro_card_due()); }
        saving = 0; at_event = 0;
        if (i < 5) quiet(); else now += 100u;
        ui();
        assert(gfx_pro_hwlut_card_lut() != expect && !row(PRO_CARD_LUT) && !pro_card_due());
    }
    /* A film stored by stock's menu goes with the choice: from the film lists it waits until the menu is closed, others don't. */
    for (uint32_t i = 0; i < 3; ++i) {
        quiet();
        expect = gfx_pro_hwlut_card_lut(); menu_open = 1; mode = 5;
        choose(PRO_CARD_LUT, i == 0 ? FILM : i == 1 ? MOVIE_FILM : 0x7D9u, i < 2 ? 0x23u : 1u, 0); loader();
        if (i < 2) { for (uint32_t k = 0; k < 9; ++k) { ui(); still_old(); } } else assert(gfx_pro_hwlut_card_lut() != expect);
        now += LOST_MS;                                     /* a finished file waits as long as it takes */
        if (i < 2) still_old();
        menu_open = 0; ui();
        assert(gfx_pro_hwlut_card_lut() != expect && !row(PRO_CARD_LUT));
    }

    /* The dial or the movie switch turned: the choice belongs to the other position. */
    for (uint32_t i = 0; i < 4; ++i) {
        quiet();
        lut = gfx_pro_hwlut_card_lut();
        uint32_t group = i & 1u ? FILM : MOVIE_FILM;
        mode = 5; at_event = i < 2 ? other_dial : to_movie;
        choose(PRO_CARD_LUT, group, 0x23u, 0); loader(); at_event = 0;
        assert(gfx_pro_hwlut_card_lut() == lut && row(PRO_CARD_LUT) == PRO_CARD_BUSY);
        dial = 1; movie = 0;
        s_due = 1; ui();
        assert(gfx_pro_hwlut_card_lut() == lut);
    }
    /* The film list of movies. */
    quiet();
    mode = 5; movie = 1;
    uint32_t all = took_all;
    choose(PRO_CARD_LUT, MOVIE_FILM, 0x23u, 0); loader();
    assert(gfx_pro_hwlut_card_lut() != lut && took_all == all + 1u && !row(PRO_CARD_LUT));

    /* A time-out, and only then the answer. The card task closes the file, so stock has both places. */
    for (uint32_t k = 1; k <= total; ++k) {
        quiet();
        choose(PRO_CARD_LUT, 0x7D9u, 1u, 0);
        event = NEVER; event_at = k; loader();
        assert(row(PRO_CARD_LUT) == PRO_CARD_IO_ERROR && waiting);
        uint32_t n = calls;
        due.never = 0; stopped = 1; loader();
        assert(!waiting && !opened && calls <= n + 1u);     /* only the close is left */
        quiet();
        choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader();
        assert(!row(PRO_CARD_LUT) && !opened);
    }
    /* Stock holds both places. */
    quiet();
    taken = 2; lut = gfx_pro_hwlut_card_lut();
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader();
    assert(row(PRO_CARD_LUT) == PRO_CARD_BUSY && gfx_pro_hwlut_card_lut() == lut && !opened && calls == 1);
    taken = 1;                                              /* one is enough */
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader();
    assert(!row(PRO_CARD_LUT));
    taken = 0;
    /* Another feature of ours uses the card: wait for it. After a call of its without an answer, never. */
    quiet();
    other_until = now + 300u;
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader();
    assert(!row(PRO_CARD_LUT) && now > other_until && !mine);
    /* The card is changed while the loader waits for its next piece: never half of each file. */
    for (uint32_t k = 3; k < total; k += 4) {
        quiet();
        lut = gfx_pro_hwlut_card_lut();
        choose(PRO_CARD_LUT, 0x7D9u, 1u, 0);
        event = SWAP; event_at = k; loader();
        assert(row(PRO_CARD_LUT) == PRO_CARD_IO_ERROR && calls == k && gfx_pro_hwlut_card_lut() == lut && !mine);
        swap = other_until = 0;
    }
    quiet();
    other_until = ~0u;
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader();
    assert(row(PRO_CARD_LUT) == PRO_CARD_BUSY && !calls);
    other_until = 0;
    quiet();
    stuck = 1;
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader();
    assert(row(PRO_CARD_LUT) == PRO_CARD_BUSY && !calls);
    stuck = 0;
    /* The task gets no time for two seconds anywhere between two steps, and the card is mounted again. */
    for (uint32_t k = 1; k < 1200; k += 7) {
        quiet();
        choose(PRO_CARD_LUT, 0x7D9u, 1u, 0);
        jump = k; loader(); jump = 0;
        assert(!row(PRO_CARD_LUT) && !opened);
    }
    /* A photo is being saved when the choice is made: the card is left alone until it is done. */
    quiet();
    shutter = now;
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader();
    assert(!row(PRO_CARD_LUT) && now - shutter > 80u);
    /* All 16 handles are taken: an answer still comes, and it is not taken for that of the next call. */
    quiet();
    full = 1;
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader();
    assert(row(PRO_CARD_LUT) == PRO_CARD_IO_ERROR && !waiting && calls == 1);
    /* The same, but opened: nobody can close that file. */
    quiet();
    full = 2;
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader();
    assert(row(PRO_CARD_LUT) == PRO_CARD_IO_ERROR && calls == 1 && stuck && mine);
    stuck = mine = full = 0;
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader();
    assert(!row(PRO_CARD_LUT));

    /* Our message ends the receive call with an error, so stock's loop asks again, through the active slot. */
    {
        Msg m;
        wake();
        assert(gfx_pro_card_receive(146u, &m, ~0u) == 1u && m.id == WAKE);
    }

    quiet();
    /* The task never runs: no LOADING for ever. */
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0);
    now += LOST_MS / 10u + 1u;
    lut = gfx_pro_hwlut_card_lut();
    assert(row(PRO_CARD_LUT) == PRO_CARD_BUSY);
    loader();                                               /* it runs after all: the choice stays refused */
    assert(row(PRO_CARD_LUT) == PRO_CARD_BUSY && gfx_pro_hwlut_card_lut() == lut);

    /* Names: macOS leftovers, a folder and a wrong ending come first. Card B when A has none. */
    quiet();
    files = 0;
    add("A:\\LUTS\\._LOOK.CUB", green, green_size);
    add("A:\\LUTS\\OLD.CUB", green, green_size); file[1].attr = 0x10;
    add("A:\\LUTS\\LOOK.CUBES", green, green_size);
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader(); ui();
    assert(row(PRO_CARD_LUT) == PRO_CARD_NO_FILE);
    add("B:\\LUTS\\LOOK.CUBE", green, green_size);
    mounted[1] = 1;
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0); loader(); ui();
    assert(!row(PRO_CARD_LUT) && gfx_pro_hwlut_card_lut()[1] == 4095);
    mounted[1] = 0;

    /* Texts: 1 to 511 bytes. Three kinds at once do not disturb each other. */
    files = 0;
    memset(text, 'a', sizeof text);
    add("A:\\RECIPES\\RECIPE.TXT", text, 511);
    add("A:\\LENSES\\LENS2.TXT", text, 512);
    add("A:\\LUTS\\USER.CUB", red, red_size);
    choose(PRO_CARD_LUT, 0x7D9u, 1u, 0);
    choose(PRO_CARD_RECIPE, 0x7DAu, 3u, "RECIPES\\RECIPE.TXT");
    choose(PRO_CARD_LENS, 0x7EBu, 2u, "LENSES\\LENS2.TXT");
    loader(); ui();
    uint32_t len;
    assert(!row(0) && !row(1) && row(2) == PRO_CARD_BAD_SIZE && applied[1] == 1 && !applied[2]);
    assert(!memcmp(pro_card_text(PRO_CARD_RECIPE, &len), text, 511) && len == 511);
    file[1].size = 0;
    choose(PRO_CARD_LENS, 0x7EBu, 2u, "LENSES\\LENS2.TXT"); loader(); ui();
    assert(row(2) == PRO_CARD_CUT_OFF);
    file[1].size = 1;
    choose(PRO_CARD_LENS, 0x7EBu, 2u, "LENSES\\LENS2.TXT"); loader(); ui();
    assert(!row(2) && applied[2] == 1);

    /* A log curve: the first small .FLO or .FLOG in LOG. Files with 1024 values, folders and macOS leftovers are passed over. */
    files = 0;
    choose(PRO_CARD_LOG, 0x7F0u, 7u, 0); loader(); ui();
    assert(row(PRO_CARD_LOG) == PRO_CARD_NO_FILE);
    add("A:\\LOG\\._MINE.FLOG", text, 96);
    add("A:\\LOG\\DIR.FLOG", text, 96); file[1].attr = 0x10;
    add("A:\\LOG\\MINE.FLOW", text, 96);
    add("A:\\LOG\\.FLOG", text, 96);
    choose(PRO_CARD_LOG, 0x7F0u, 7u, 0); loader(); ui();
    assert(row(PRO_CARD_LOG) == PRO_CARD_NO_FILE);
    add("A:\\LOG\\BIG.FLOG", text, 600);
    choose(PRO_CARD_LOG, 0x7F0u, 7u, 0); loader(); ui();
    assert(row(PRO_CARD_LOG) == PRO_CARD_BAD_SIZE && !applied[PRO_CARD_LOG]);
    add("A:\\LOG\\mine.flo", text, 96);
    lut = gfx_pro_hwlut_card_lut();
    choose(PRO_CARD_LOG, 0x7F0u, 7u, 0); loader(); ui();
    assert(!row(PRO_CARD_LOG) && applied[PRO_CARD_LOG] == 1 && pro_card_text(PRO_CARD_LOG, &len) && len == 96);
    assert(gfx_pro_hwlut_card_lut() == lut && !opened && !mine);

    /* BACK in a list: what was asked for in it is forgotten. What was on its way before is used after all. */
    uint32_t number_was[PRO_CARD_KINDS];
    in_ui = 1; pro_card_asked(number_was); in_ui = 0;
    choose(PRO_CARD_LOG, 0x7F0u, 7u, 0); in_ui = 1; pro_card_back(number_was); in_ui = 0; loader();
    assert(!row(PRO_CARD_LOG) && applied[PRO_CARD_LOG] == 1 && !pro_card_applying());
    for (uint32_t late = 0; late < 2; ++late) {             /* read before BACK, or only after it */
        uint32_t n = applied[PRO_CARD_LOG];
        choose(PRO_CARD_LOG, 0x7F0u, 7u, 0);
        in_ui = 1; pro_card_asked(number_was); pro_card_drop(PRO_CARD_LOG); in_ui = 0;
        if (!late) loader();
        assert(!row(PRO_CARD_LOG) && applied[PRO_CARD_LOG] == n);
        in_ui = 1; pro_card_back(number_was); in_ui = 0; loader();
        assert(!row(PRO_CARD_LOG) && applied[PRO_CARD_LOG] == n + 1u);
    }
    /* The same row chosen again in the list: that is a new request, and BACK leaves none of them. */
    choose(PRO_CARD_LOG, 0x7F0u, 7u, 0);
    in_ui = 1; pro_card_asked(number_was); in_ui = 0;
    choose(PRO_CARD_LOG, 0x7F0u, 7u, 0);
    in_ui = 1; pro_card_back(number_was); in_ui = 0; loader();
    assert(!row(PRO_CARD_LOG) && applied[PRO_CARD_LOG] == 3);
    puts("card loader passed: every event at every file call, names, sizes, lost and late answers");
    return 0;
}
