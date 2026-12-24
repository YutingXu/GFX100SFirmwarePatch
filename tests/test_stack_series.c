/* SPDX-License-Identifier: GPL-2.0-only
 * Host test of the camera side: card, memory, stop marks and stock's step are modelled.
 *   cc -std=c11 -O2 -DPRO_HOST_TEST -DPRO_SERIES_ND=1 -DPRO_SERIES_TRAILS=1 -I../src -I. test_stack_series.c ../src/pro_stack_{series,merge}.c MODES -o t && ./t */
#ifndef FULL
#define FULL 0                          /* 1: many more places to stop at, several minutes */
#endif
#include "pro_stk_modes.h"
#include "pro_stack_series.h"
#include "pro_time.h"
typedef void (*Answer)(int32_t, uint32_t);
#include "camera_model.h"
#undef pro_card_free
#undef pro_sd_mapped
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#define CHECK(c) do { ++checks; if (!(c)) { printf("line %d: %s\n", __LINE__, #c); ++bad; } } while (0)
static int checks, bad;

enum { FILES = 16, CFA = 0x30000, STRIP = CFA + 2048, PLACE_AT = 0x40000000, PLANE_AT = 0x51000000, PLACE_SIZE = 0x10872FC0 };
enum { PER_PAUSE = 24 };                /* pieces that the card task moves while the merge sleeps once */
extern volatile uint32_t g_pro_card_stuck, g_pro_card_taken;
const char *PHOTO_NAME = "A:\\DCIM\\100_FUJI\\DSCF0998.RAF";
static uint8_t head[FILES][CFA + 4096];
static uint16_t *plane, *place;
static uint32_t taken, freed, steps, opened, at, calls, clock_, emptied, no_memory, busy, mode6 = 6, pending, key, dial, keys_on = 0x211, event, in_use, late_place, no_table, late_photo;
static const uint32_t key_id[] = { 6, 0x2004, 0x2005, 0x2006, 0x3000, 0x3001, 7, 8, 0x0A, 0x0E, 0x0F, 0x2032 };
static uint32_t fail_at, hang_at, stop_at, stop_kind, short_at, seed = 3, missing = 99;
static char last_open[64];
static uint32_t tag_seen, order_ok = 1, done_at = 0x0432947Cu;

static uint16_t sample(uint32_t f, uint32_t x, uint32_t y) {
    uint32_t h = (x * 0x9E3779B1u) ^ (y * 0x85EBCA77u) ^ (f * 0xC2B2AE3Du) ^ seed;
    h ^= h >> 15; h *= 0x2C1B3C6Du; return (uint16_t)(h >> 13);
}
static void be(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void le(uint8_t *p, uint32_t v, int n) { for (int i = 0; i < n; ++i) p[i] = v >> 8 * i; }
static void tag(uint8_t *p, uint32_t t, uint32_t type, uint32_t n, uint32_t v) { le(p, t, 2); le(p + 2, type, 2); le(p + 4, n, 4); le(p + 8, v, 4); }
static void make(uint32_t f) {
    uint8_t *h = head[f], *e = h + 0x94 + 12, *c = h + CFA;
    memset(h, 0, sizeof head[f]);
    memcpy(h, "FUJIFILMCCD-RAW ", 16);
    be(h + 0x54, 0x94); be(h + 0x64, CFA); be(h + 0x68, 2048u + STK_FILE_H * STK_PITCH);
    memcpy(e, "II*\0\10\0\0\0", 8); le(e + 8, 2, 2);
    tag(e + 10, 0x110, 2, 8, 200); tag(e + 22, 0x8769, 4, 1, 60); memcpy(e + 200, "GFX100S", 8);
    le(e + 60, 3, 2); tag(e + 62, 0x829a, 5, 1, 220); tag(e + 74, 0x829d, 5, 1, 228); tag(e + 86, 0x8827, 3, 1, 100);
    le(e + 220, 1, 4); le(e + 224, 30, 4); le(e + 228, 80, 4); le(e + 232, 10, 4);
    memcpy(c, "II*\0\10\0\0\0", 8); le(c + 8, 1, 2); tag(c + 10, 0xf000, 13, 1, 26);
    le(c + 26, 5, 2); tag(c + 28, 0xf001, 4, 1, STK_FILE_W); tag(c + 40, 0xf002, 4, 1, STK_FILE_H); tag(c + 52, 0xf003, 4, 1, 16);
    tag(c + 64, 0xf007, 4, 1, 2048); tag(c + 76, 0xf008, 4, 1, STK_FILE_H * STK_PITCH);
}
/* time: every pause is one step, a card answer comes after two. What an answer asks for comes at once. */
static Answer waiting, lost; static uint32_t answering; static int32_t w_status; static uint32_t w_value, w_due;
uint32_t pro_steps(void) { return clock_; }
void pro_pause(void) {
    ++clock_;
    for (int i = 0; i < PER_PAUSE && waiting && clock_ >= w_due; ++i) { Answer a = waiting; waiting = 0; answering = 1; a(w_status, w_value); answering = 0; }
}
static uint32_t request(Answer a, int32_t status, uint32_t value) {
    CHECK(!waiting);                                    /* one request at a time */
    ++calls;
    if (freed || !taken) if (calls > 0) order_ok = 0;   /* no card use without our memory */
    if (stop_at && calls == stop_at) { if (stop_kind == 0) pending = 14; else if (stop_kind == 1) key = 1; else if (stop_kind == 2) dial = 0x04000000u; else if (stop_kind < 15) keys_on ^= 1u << (stop_kind - 3u); else event = stop_kind == 15 ? 0x08000006u : 0x2004u; }
    if (calls == hang_at) { lost = a; w_value = value; return 0; }
    if (calls == fail_at) status = 5;
    waiting = a; w_status = status; w_value = value; w_due = answering ? clock_ : clock_ + 2;
    return status == 0;
}
/* places 0 and 1 are on card 1, 2 and 3 on card 2. in_use: one of them + 1, from the card request late_place on */
static uint32_t used(uint32_t i) { return in_use == i + 1u && calls >= late_place; }
static uint32_t all_free(void) { return !used(0) && !used(1) && !used(2) && !used(3); }
uint32_t RD(uint32_t a) {
    if (a == 0x01CB6B70u) return event & 0xffffu;
    if (a == 0x01CB6B78u) return event >> 16;
    if (a == 0x00E7D554u) return no_table == 1 ? 0 : 0x2000;       /* card 1, then card 2: two places each */
    if (a == 0x00F7D554u) return no_table == 2 ? 0 : 0x3000;
    if (a == 0x201Cu || a == 0x202Cu || a == 0x301Cu || a == 0x302Cu) return used((a >> 12 & 1u) * 2u + ((a & 0xffu) == 0x2Cu));
    return a == 0x02D83CBCu ? done_at : a == 0x01CBF518u ? dial : 0; }
uint32_t stock_key(uint32_t id) { for (uint32_t i = 0; i < 12; ++i) if (key_id[i] == id) return keys_on >> i & 1u; CHECK(!"key"); return 0; }
uint32_t stock_quiet(void) { return !late_photo || calls < late_photo; }
uint32_t RD8(uint32_t a) { return a == 0x02D83A78u ? mode6 : a == 0x01CBFC9Bu ? pending : a == 0x01CC0036u ? key : 0; }
uint16_t *plane_at(uint32_t a) { return a == PLANE_AT ? plane : a == PLACE_AT ? place : 0; }
uint32_t stock_step(uint32_t *t, uint32_t s) { (void)t; CHECK(!s && (!opened || g_pro_card_stuck || lost) && !waiting && (!taken || freed)); ++steps; return 0; }
uint32_t stock_alloc(const void *t, uint32_t c, uint32_t k, uint32_t n, uint32_t now, uint32_t g, void *d) {
    tag_seen = *(const uint32_t *)t; CHECK(c == 0x23 && k > 0x1e && !n && now == 1 && g == 4 && !d);
    if (no_memory) return 0;
    CHECK(!taken); taken = 1; freed = 0; return 1;
}
void stock_free(const void *t, uint32_t c, uint32_t k, uint32_t n) { CHECK(taken && !freed && (!opened || g_pro_card_stuck) && !waiting && emptied && c == 0x23 && k == 0x21 && !n && *(const uint32_t *)t == tag_seen); freed = 1; }
const uint32_t *stock_block(const void *t, uint32_t c, uint32_t k) { static uint32_t d[12] = { 0, PLACE_AT, PLACE_AT, 0 }; (void)t; (void)c; (void)k; return d; }
uint32_t stock_empty_cache(void) { emptied = 1; return 0; }
void lines_out(void *p, uint32_t n) { (void)p; (void)n; }
uint32_t fs_mounted(uint32_t d) { return d == (uint8_t)PHOTO_NAME[0] ? 4 : 0; }
uint32_t model_mapped(uint32_t d) { return d == (uint8_t)PHOTO_NAME[0]; }
uint32_t model_free(void) { return !busy; }
uint32_t fs_open(Answer a, const char *name, uint32_t mode) {
    CHECK(mode == 0 && !opened);                        /* reading only, one file at a time */
    CHECK(all_free() && stock_quiet());                 /* a place stays for a photo on either card, none is being saved */
    strcpy(last_open, name);
    uint32_t n = (uint32_t)atoi(name + 21);
    CHECK(!strncmp(name, PHOTO_NAME, 21) && !strcmp(name + 25, ".RAF"));
    int here = n >= 998 && n < 998 + FILES && n != missing;
    uint32_t ok = request(a, here ? 0 : 4, 0);
    if (ok) opened = n - 997;
    return ok ? 0x10000000u + n : 0;
}
void fs_close(Answer a, uint32_t h, uint32_t x, uint32_t y) { CHECK(opened && h == 0x10000000u + opened + 997 && !x && !y); if (request(a, 0, 0)) opened = 0; }
void fs_seek(Answer a, uint32_t h, uint32_t lo, uint32_t hi, uint32_t w) { CHECK(opened && h && !hi && !w); at = lo; request(a, 0, 0); }
static void *landing;
void fs_read(Answer a, uint32_t h, uint32_t n, void *to) {
    uint32_t f = opened - 1;
    /* always the same block, and not in stock's memory */
    CHECK(opened && h && n && n <= 32768 && !((uintptr_t)to & 63) && (!landing || to == landing));
    CHECK((uint8_t *)to + n <= (uint8_t *)place || (uint8_t *)to >= (uint8_t *)place + PLACE_SIZE);
    CHECK((uint8_t *)to + n <= (uint8_t *)plane || (uint8_t *)to >= (uint8_t *)plane + STK_FILE_H * STK_PITCH);
    landing = to;
    if (calls + 1 == short_at) { request(a, 0, n - 1); return; }
    if (!request(a, 0, n)) return;
    if (at < STRIP) memcpy(to, head[f] + at, n);
    else for (uint32_t i = 0; i < n / 2; ++i) { uint32_t s = (at - STRIP) / 2 + i; ((uint16_t *)to)[i] = sample(f, s % STK_FILE_W, s / STK_FILE_W); }
    at += n;
}

static uint32_t job[0x1000];
static void load(void) { for (uint32_t y = 0; y < STK_FILE_H; ++y) for (uint32_t x = 0; x < STK_FILE_W; ++x) plane[y * STK_FILE_W + x] = sample(0, x, y); }
static uint32_t untouched(void) { for (uint32_t y = 0; y < STK_FILE_H; ++y) for (uint32_t x = 0; x < STK_FILE_W; ++x) if (plane[y * STK_FILE_W + x] != sample(0, x, y)) return 0; return 1; }
static void quiet(void) {
    fail_at = hang_at = stop_at = short_at = calls = steps = taken = freed = pending = key = dial = busy = no_memory = opened = emptied = 0;
    g_pro_card_stuck = g_pro_card_taken = 0; missing = 99; waiting = 0; order_ok = 1; keys_on = 0x211; event = 0; in_use = late_place = no_table = late_photo = 0;
}
static uint32_t go(void) {
    uint32_t *d = job + 0x38 / 4;
    memset(job, 0, sizeof job);
    job[0x2c / 4] = 77; d[1] = d[2] = d[4] = PLANE_AT; d[6] = STK_FILE_H * STK_PITCH; d[7] = STK_PITCH; d[8] = 23328; d[9] = STK_FILE_H;
    return pro_ser_step(job, 0);
}
int main(void) {
    const ProSerTrace *t = &g_pro_ser_trace;
    plane = aligned_alloc(4096, (size_t)STK_FILE_H * STK_PITCH / 4096 * 4096 + 4096);
    place = aligned_alloc(4096, (size_t)PLACE_SIZE / 4096 * 4096 + 4096);
    for (uint32_t f = 0; f < FILES; ++f) make(f);
    /* menu */
    CHECK(!pro_ser_mode() && pro_ser_select(1, 4) && pro_ser_option(1) == 4 && !pro_ser_option(4));
    CHECK(!pro_ser_select(1, 5) && !pro_ser_select(3, 1) && !pro_ser_select(2, 2) && !pro_ser_select(6, 1) && pro_ser_mode() == 1);
    /* off, another memory mode, or USB: stock's step and nothing else */
    CHECK(pro_ser_select(1, 0) && !pro_ser_mode()); quiet(); CHECK(go() == 0 && steps == 1 && !calls && !taken);
    pro_ser_select(1, 1); mode6 = 7; quiet(); CHECK(go() == 0 && steps == 1 && !calls && !taken); mode6 = 6;
    /* LIVE ND, 2 to 16 photos */
    for (uint32_t o = 1; o <= 4; ++o) {
        pro_ser_select(1, o); quiet(); load();
        CHECK(go() == 0 && t->result == STK_OK && steps == 1 && freed && !opened && !g_pro_card_taken && !g_pro_card_stuck && order_ok);
        CHECK(!pro_ser_mode() && !pro_ser_notice());    /* off again after a merge */
        for (uint32_t y = 0; y < STK_FILE_H; y += 211) for (uint32_t x = 0; x < STK_ACTIVE_W; x += 5) {
            uint32_t s = 0; for (uint32_t f = 0; f < 1u << o; ++f) s += sample(f, x, y);
            if (plane[y * STK_FILE_W + x] != (s + (1u << o) / 2) / (1u << o)) { CHECK(!"mean"); y = STK_FILE_H; break; }
        }
        printf("LIVE ND %u photos: %u card requests, %u MB\n", 1u << o, calls, t->kbytes >> 10);
        uint32_t before = calls;                        /* another setting, or the save: not merged twice */
        taken = freed = 0;
        CHECK(go() == 0 && t->result == PRO_SER_AGAIN && steps == 2 && calls == before);
        pro_ser_select(4, 1);                           /* another mode for a RAW that is merged already */
        CHECK(go() == 3 && t->result == PRO_SER_CHANGED && steps == 2 && calls == before);
        pro_ser_select(4, 0);
    }
    /* the next photo is loaded: nothing is remembered, and the mode is off */
    quiet(); load(); CHECK(go() == 0 && steps == 1 && !calls && !taken && untouched());
    { uint32_t n = t->sequence; CHECK(go() == 0 && steps == 2 && t->sequence == n); }
    /* reloaded after a merge: merged again */
    for (int i = 0; i < 2; ++i) { quiet(); pro_ser_select(1, 1); load(); CHECK(go() == 0 && t->result == STK_OK && calls); }
    /* A series that does not fit: the photo is converted as usual, and the reason is there. The mode stays. */
#define AS_USUAL(want, say) (pro_ser_select(1, 1), go() == 0 && t->result == (want) && steps == 1 && !t->touched && !opened && \
                             (!taken || freed) && untouched() && pro_ser_notice() == (say) && pro_ser_mode() == 1)
    load(); quiet(); no_memory = 1; CHECK(AS_USUAL(STK_NO_MEMORY, PRO_SER_SAY_MEMORY) && !calls);
    quiet(); busy = 1; CHECK(AS_USUAL(PRO_SER_BUSY, PRO_SER_SAY_BUSY) && !calls && !taken);
    /* the photos on card 1, then on card 2: each of the four places in use, at once and before the second file. And a card without a table */
    { static const char *const on[] = { "A:\\DCIM\\100_FUJI\\DSCF0998.RAF", "B:\\DCIM\\100_FUJI\\DSCF0998.RAF" };
      const char *const was = PHOTO_NAME;
      for (uint32_t card = 0; card < 2; ++card) {
          PHOTO_NAME = on[card];
          for (uint32_t i = 1; i <= 4; ++i) {
              quiet(); in_use = i; CHECK(AS_USUAL(PRO_SER_BUSY, PRO_SER_SAY_BUSY) && !calls && !taken);
              quiet(); in_use = i; late_place = 3; CHECK(AS_USUAL(STK_IO, PRO_SER_SAY_CARD) && !g_pro_card_taken && !g_pro_card_stuck && last_open[22] == '9' && last_open[24] == '8');
          }
          for (uint32_t i = 1; i <= 2; ++i) { quiet(); no_table = i; CHECK(AS_USUAL(PRO_SER_BUSY, PRO_SER_SAY_BUSY) && !calls && !taken); }
          quiet(); load(); pro_ser_select(1, 1); CHECK(go() == 0 && steps == 1 && !opened && g_pro_ser_trace.result == STK_OK && last_open[0] == "AB"[card]);
          load(); pro_ser_select(1, 1);                 /* that RAW was merged and the mode is off */
      }
      PHOTO_NAME = was; }
    quiet(); g_pro_card_stuck = 1; CHECK(AS_USUAL(PRO_SER_BUSY, PRO_SER_SAY_RESTART) && !calls && !taken);
    quiet(); late_photo = 3; CHECK(AS_USUAL(STK_IO, PRO_SER_SAY_CARD));
    quiet(); missing = 999; CHECK(AS_USUAL(STK_IO, PRO_SER_SAY_MISSING) && !g_pro_card_taken && !g_pro_card_stuck);
    quiet(); le(head[1] + 0xA0 + 224, 60, 4); CHECK(AS_USUAL(STK_MISMATCH, PRO_SER_SAY_NO_MATCH)); make(1);
    quiet(); le(head[1] + CFA + 84, 134517136, 4); CHECK(AS_USUAL(STK_COMPRESSED, PRO_SER_SAY_PACKED)); make(1);
    static const char *const names[] = { "", "A:\\DCIM\\100_FUJI\\DSCF0998.JPG", "C:\\DCIM\\100_FUJI\\DSCF0998.RAF", "A:\\DCIM\\100_FUJI\\DSCFX998.RAF",
        "A:\\DCIM\\100_FUJI\\DSCF0000.RAF", "A:\\DCIM\\100_FUJI\\DSCF00998.RAF", "DSCF0998.RAF", "A:\\DCIM\\100_FUJI\\0123456789012345678901234567890\\DSCF0998.RAF" };
    const char *good = PHOTO_NAME;
    for (uint32_t i = 0; i < 8; ++i) { quiet(); PHOTO_NAME = names[i]; CHECK(AS_USUAL(PRO_SER_NAME, PRO_SER_SAY_MISSING) && !calls); }
    PHOTO_NAME = good;
    quiet(); CHECK(go() == 0 && t->result == STK_OK && !pro_ser_notice());      /* the reason does not stay */
    /* A card error, a short read, and a stop by each mark and each key, at the card requests of a merge */
    pro_ser_select(1, 1); quiet(); load(); CHECK(go() == 0); const uint32_t all = calls;
    uint32_t half = 0, whole = 0;
    for (uint32_t k = 1; k <= all; k += k < 3 || k > all - 2 ? 1 : all / (FULL ? 97 : 4) + 1) for (uint32_t what = 0; what < 19; ++what) {
        quiet(); load(); pro_ser_select(1, 1);
        *(what == 0 ? &fail_at : what == 1 ? &short_at : &stop_at) = k; stop_kind = what - 2u;
        const uint32_t r = go();
        if (what == 1 && t->result == STK_OK) continue;  /* that request was no read */
        if (k == all && what != 1) { CHECK(freed && !waiting); continue; }      /* everything was read already */
        CHECK(freed && !waiting && t->stop - t->start < 900 && (!g_pro_card_taken || g_pro_card_stuck));
        CHECK(t->result == (what > 1 ? STK_STOPPED : STK_IO) || (what == 0 && t->result == STK_STOPPED && g_pro_card_stuck));
        if (what > 1) CHECK(r == 3 && !steps && calls <= k + PER_PAUSE + 1 && !opened);  /* until the next look, and the close */
        if (t->touched) {
            ++half; CHECK(r == 3 && !steps && !pro_ser_notice() && !untouched());
            /* That RAW is refused with the mode off, until stock loads one again. */
            const uint32_t n = calls;
            quiet(); calls = n; pro_ser_select(1, 0);
            CHECK(go() == 3 && t->result == PRO_SER_CHANGED && !steps && calls == n);
            done_at = 0x00E90000u;                      /* the save of FAST RAW PREVIEW */
            CHECK(go() == 3 && !steps && calls == n);
            done_at = 0x0432947Cu;
            load(); CHECK(go() == 0 && steps == 1 && calls == n && untouched());
        } else {
            ++whole; CHECK(untouched());
            if (what < 2 && !g_pro_card_stuck) CHECK(r == 0 && steps == 1 && pro_ser_notice());
        }
    }
    printf("%u requests of a two-photo merge, %u ends with a changed RAW, %u without\n", all, half, whole);
    /* An old power event, still in hand at the start, is no reason to stop. */
    quiet(); load(); event = 6; pro_ser_select(1, 1); CHECK(go() == 0 && t->result == STK_OK);
    /* the last photo number */
    quiet(); load(); PHOTO_NAME = "A:\\DCIM\\100_FUJI\\DSCF9999.RAF"; pro_ser_select(1, 1); CHECK(!go() == !(steps == 0) && untouched()); PHOTO_NAME = good;
    /* FAST RAW PREVIEW saves with a done function of its own: the merged RAW, not merged again */
    quiet(); load(); pro_ser_select(1, 1); CHECK(go() == 0 && t->result == STK_OK);
    { uint32_t n = calls; done_at = 0x00E90000u; CHECK(go() == 0 && t->result == PRO_SER_AGAIN && steps == 2 && calls == n);
      quiet(); load(); pro_ser_select(1, 1); CHECK(go() == 0 && steps == 1 && !calls && untouched() && pro_ser_mode() == 1); done_at = 0x0432947Cu; }
    /* USB: stock's step, whatever is remembered */
    quiet(); mode6 = 7; pro_ser_select(1, 1); CHECK(go() == 0 && steps == 1 && !calls); mode6 = 6;
    /* A card that gives no answer, to each kind of request. The conversion goes on as usual while the RAW is as it was.
     * Then the answer comes after all, with other data, while stock uses the place for a new photo: nothing there changes,
     * nothing more is asked of the card, and no later conversion opens a file. Each case in a process of its own. */
    pro_ser_select(1, 1); quiet(); load(); CHECK(go() == 0);
    uint32_t late_reads = 0, late_half = 0;
    for (uint32_t k = 1; k <= all; k += k < 6 || k > all - 3 ? 1 : k < 40 ? 7 : all / 4 + 1) {
        fflush(stdout);
        const pid_t child = fork();
        if (!child) {
            bad = 0; landing = 0;
            quiet(); load(); hang_at = k; pro_ser_select(1, 1);
            const uint32_t rc = go(), n = calls, half_done = t->touched;
            CHECK(calls == k && freed && lost && g_pro_card_stuck && pro_ser_notice() == (k == all ? 0 : PRO_SER_SAY_RESTART));
            CHECK(k == all ? rc == 0 && t->result == STK_OK : half_done ? rc == 3 && !steps : rc == 0 && steps == 1 && untouched());
            memset(place, 0xA7, PLACE_SIZE); memset(plane, 0x5C, (size_t)STK_FILE_H * STK_PITCH);
            const uint32_t read = landing != 0 && w_value;
            if (read) memset(landing, 0x11, 32768);
            lost(0, w_value);
            for (int i = 0; i < 50; ++i) pro_pause();
            CHECK(calls == n && !waiting);
            for (size_t i = 0; i < PLACE_SIZE; ++i) if (((uint8_t *)place)[i] != 0xA7) { CHECK(!"place"); break; }
            for (size_t i = 0; i < (size_t)STK_FILE_H * STK_PITCH; ++i) if (((uint8_t *)plane)[i] != 0x5C) { CHECK(!"plane"); break; }
            for (int i = 0; i < 2; ++i) {               /* even when another feature took its mark back */
                load(); steps = 0; pro_ser_select(1, 1); taken = freed = 0;
                CHECK(go() == 0 && steps == 1 && calls == n && !taken && untouched() && pro_ser_notice() == PRO_SER_SAY_RESTART);
                g_pro_card_stuck = 0;
            }
            fflush(stdout);
            _exit(bad ? 1 : read ? (half_done ? 3 : 2) : 0);
        }
        int st = 0;
        CHECK(child > 0 && waitpid(child, &st, 0) == child && WIFEXITED(st) && WEXITSTATUS(st) != 1);
        late_reads += WEXITSTATUS(st) >= 2; late_half += WEXITSTATUS(st) == 3;
    }
    CHECK(late_reads > 3 && late_half);
    printf("late answers: %u to a read, %u of them with a changed RAW\n", late_reads, late_half);
    printf("%d checks, %d failed\n", checks, bad);
    return bad != 0;
}
