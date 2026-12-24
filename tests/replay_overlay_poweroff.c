/* SPDX-License-Identifier: GPL-2.0-only
 * Power-off against a Live View overlay. See replay_overlay_poweroff.py.
 * Two tasks run stock's own code: the drawing task's message loop (01281774) and the task that ends drawing
 * (01286A44, the last shutdown step). Only the RTOS calls, the drawing itself and the GL teardown are modelled.
 * With an option from 6 on (FALSE COLOR, EV ZONES) the drawing task also colours the picture while it waits. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#define ok(e) assert((e) == UC_ERR_OK)
enum { MSG = 0x018a4538, END = 0x00470000, SPA = 0x00480000, SPB = 0x00490000, FN = 0x00494000 };
enum { RUN, LOCKED, EMPTY, DELAY, DONE };
static uc_engine *cpu;
static uc_context *home, *task[2];
static struct { uint32_t type, size, body[12]; } fifo[64];
static int head, tail, sem, owner, cur, state[2], timed, frames, stockf, takes[2], gives[2], tries, polls, wakes;
static uint64_t steps, stop_at;
static int stock_frame_at_try, gap, pending, passed, stock_steps, polls0;
static uint32_t given;                                 /* messages that reached stock's loop */
static uint32_t draw_at, tmr = 500000;                 /* colouring: its row loop, and timer 7, which counts down */
static int option = 3, down, passes, rows_cut;
static int free_run;                                   /* 1: only the wait call runs, for the message test */
static int ours_at(uint64_t pc) { return (pc >= 0x00898000 && pc < 0x0089a000) || (pc >= 0x00d00000 && pc < 0x00f20000); }
static uint32_t reg(int id) { uint32_t v; ok(uc_reg_read(cpu, id, &v)); return v; }
static void setreg(int id, uint32_t v) { ok(uc_reg_write(cpu, id, &v)); }
static uint32_t get(uint32_t a) { uint32_t v; ok(uc_mem_read(cpu, a, &v, 4)); return v; }
static void put(uint32_t a, uint32_t v) { ok(uc_mem_write(cpu, a, &v, 4)); }
static void put8(uint32_t a, uint8_t v) { ok(uc_mem_write(cpu, a, &v, 1)); }
static void put16(uint32_t a, int x) { uint16_t v = (uint16_t)x; ok(uc_mem_write(cpu, a, &v, 2)); }
#include "stock_heap.h"
static uint32_t stock(uint32_t fn, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    setreg(UC_ARM_REG_R0, a); setreg(UC_ARM_REG_R1, b); setreg(UC_ARM_REG_R2, c); setreg(UC_ARM_REG_R3, d);
    setreg(UC_ARM_REG_SP, SPA); setreg(UC_ARM_REG_LR, FN);
    ok(uc_emu_start(cpu, fn, FN, 0, 2000000)); return reg(UC_ARM_REG_R0);
}
enum { TICK = 0x0005c104, PENDING = 0x01cbfc9b, SECT = 0x02d6e544, CFG = 0x02d6cd18 };
/* 2.2 ms pass between two reads: a pass ends after one row and goes on later. Faster for the table build. */
static uint32_t slow = 120000;
static void timer(uc_engine *u, uc_mem_type t, uint64_t a, int n, int64_t v, void *p) {
    (void)u; (void)t; (void)n; (void)v; (void)p;
    tmr = (tmr + 540000 - slow) % 540000; put((uint32_t)a, tmr);
}
/* Display tables with a straight tone curve and no gain, as in trace_live_assist.c. */
static void tables(void) {
    static const uint8_t w[10] = {3, 3, 4, 5, 6, 6, 6, 7, 6, 6};
    for (uint32_t i = 0; i < 0x180; i += 4) put(SECT + i, 0);
    put8(SECT + 3, 1); put8(SECT + 5, 1); put8(CFG + 0x142, 0);
    for (uint32_t i = 0; i < 40; i++) put16(SECT + 0x34 + 2 * i, 512);
    for (uint32_t i = 0, x = 0; i < 10; x += 16u << w[i++]) {
        put8(SECT + 0xae + i, w[i]);
        for (uint32_t c = 0xb8; c <= 0x138; c += 0x40)
            for (uint32_t k = 0; k < 4; k++) {
                int v = (int)((x + (16u << w[i]) * k / 3) * 2);
                put16(SECT + c + 2 * (3 * i + k), v > 16383 ? 16383 : v);
            }
    }
}
static void ret(uint32_t r0) { setreg(UC_ARM_REG_R0, r0); setreg(UC_ARM_REG_PC, reg(UC_ARM_REG_LR)); }
static void block(int why) { state[cur] = why; uc_emu_stop(cpu); }
static void send(uint32_t type, uint32_t size, const uint32_t *body) {
    assert(tail - head < 56 && size <= 48);
    fifo[tail & 63].type = type; fifo[tail & 63].size = size;
    memset(fifo[tail & 63].body, 0, 48); memcpy(fifo[tail++ & 63].body, body, size);
}
static void stock_frame(void) {        /* what 01286BD0 sends for the UI task */
    uint32_t b[12] = {0x01813200, 0, 0, 0, 0, 0x01250248};
    send(0x178d, 48, b);
}
static void hook(uc_engine *u, uint64_t pc, uint32_t n, void *p) {
    (void)u; (void)n; (void)p;
    uint32_t a = reg(UC_ARM_REG_R0), b = reg(UC_ARM_REG_R1), c = reg(UC_ARM_REG_R2);
    if (stop_at && steps == stop_at && !(stock_steps && ours_at(pc))) { uc_emu_stop(cpu); return; }      /* this one runs after the switch */
    if (!(stock_steps && ours_at(pc))) steps++;        /* stock_steps: measure time in stock instructions only */
    if (draw_at && pc == draw_at) { passes++; assert(!cur); }
    switch ((uint32_t)pc) {
    case 0x01281784:                                   /* the wait returned to stock. A message goes there unchanged, once and in order */
        if (reg(UC_ARM_REG_R0)) break;
        if ((int)given < head) {
            uint32_t got[12] = {0}; int i = (int)given++ & 63; assert((int)given == head);
            ok(uc_mem_read(cpu, get(MSG + 8), got, fifo[i].size));
            assert(get(MSG) == (fifo[i].type | 0x6a030000) && get(MSG + 4) == fifo[i].size && !memcmp(got, fifo[i].body, fifo[i].size));
        } else assert((get(MSG) & 0xffff) == 0x178d && get(MSG + 12) == 0x018131a0 && !sem && !cur);      /* ours, with the lock */
        if (free_run) uc_emu_stop(cpu);
        break;
    case 0x012b6834:                                   /* take a semaphore */
        assert(a == 0x39);
        if (!b) {
            tries++;
            if (stock_frame_at_try == 1) { stock_frame(); pending = 1; }                  /* stock has just sent a frame */
            if (stock_frame_at_try >= 3) { put8(0x01c924bc, stock_frame_at_try == 3); gap = pending = 1; }   /* it gave the lock back and is about to send */
            stock_frame_at_try = 0;
        }
        if (sem) { sem = 0; owner = cur; takes[cur]++; ret(0); }
        else if (!b) ret((uint32_t)-50);
        else { assert(b == ~0u); block(LOCKED); }
        break;
    case 0x012b6884: assert(a == 0x39 && !sem && owner == cur); sem = 1; gives[cur]++; ret(0); break;
    case 0x012b6ee8:                                   /* the drawing task's mailbox */
        assert(a == 0x6a && b == MSG && !cur);
        if (gap && c) { gap = 0; stock_frame(); put8(0x01c924bc, 0); }                /* the worst moment: just after our look */
        if (head < tail) {
            if (fifo[head & 63].body[0] == 0x01813200) pending = 0;
            put(MSG, fifo[head & 63].type | 0x6a030000); put(MSG + 4, fifo[head & 63].size);
            ok(uc_mem_write(cpu, get(MSG + 8), fifo[head & 63].body, fifo[head & 63].size)); head++;
            ret(0);
        } else if (!c) { polls0++; ret((uint32_t)-50); }
        else if (c == ~0u || timed >= 2) block(EMPTY);
        else { timed++; if (draw_at) put(TICK, get(TICK) + 5); ret((uint32_t)-50); }
        break;
    case 0x012b6c9c: {                                 /* send */
        uint32_t body[12], size = get(b + 4);
        assert(a == 0x6a && size <= 48); ok(uc_mem_read(cpu, get(b + 8), body, size));
        if ((get(b) & 0xffff) == 0x17ff) wakes++;
        send(get(b) & 0xffff, size, body); ret(0); break;
    }
    case 0x012b6094: ret(3); break;
    case 0x012b60a4: polls++; ret(0); block(DELAY); break;
    case 0x012835d0: ret(0); break;                    /* unlinks views */
    case 0x01281d90:                                   /* the frame has the lock: draw nothing, take its own way out */
        assert(!sem && owner == 0);
        if (gap) { gap = 0; stock_frame(); }           /* stock sends while ours is being drawn */
        if (get(MSG + 12) == 0x01813200) stockf++; else { frames++; passed += pending; }
        setreg(UC_ARM_REG_R4, 0); setreg(UC_ARM_REG_PC, 0x01282040); break;
    case 0x01281124: setreg(UC_ARM_REG_R0, 0); setreg(UC_ARM_REG_PC, get(MSG + 12)); break;   /* GL teardown, then the answer */
    case END: state[1] = DONE; uc_emu_stop(cpu); break;
    }
}
static void resume(int who, uint64_t quantum) {
    cur = who; state[who] = RUN; ok(uc_context_restore(cpu, task[who]));
    stop_at = quantum ? steps + quantum : 0;
    uc_err e = uc_emu_start(cpu, reg(UC_ARM_REG_PC), 0xfffffff0, 0, 0);
    if (e) { fprintf(stderr, "stop at %x: %s\n", reg(UC_ARM_REG_PC), uc_strerror(e)); abort(); }
    ok(uc_context_save(cpu, task[who]));
}
static uint8_t shot[4][0x10000]; static uint32_t keep[4], len[4] = {0x1000, 0x1000}; static int kept = 3;      /* put back before every run */
static uint64_t alone; static int alone_frames;
static uint64_t probe = 5000;
static int late;                                       /* frames of ours after the last shutdown step began */
/* Power-off arrives after `at` steps of the drawing task, then the tasks alternate. 1: both finished. */
static int once(uint64_t at, uint64_t quantum, int fn, int stock_at) {
    for (int i = 0; i < kept; i++) ok(uc_mem_write(cpu, keep[i], shot[i], len[i]));
    head = tail = timed = frames = stockf = polls = wakes = tries = 0; sem = 1; owner = -1; steps = 0;
    memset(takes, 0, sizeof takes); memset(gives, 0, sizeof gives); state[0] = state[1] = RUN; stock_frame_at_try = stock_at == 2 ? 0 : stock_at; gap = pending = 0; given = 0; put8(0x01c924bc, 0);
    if (draw_at) { put(TICK, 1000); put8(PENDING, 0); tmr = 500000; }
    if (stock_at == 2) { stock_frame(); pending = 1; }
    ok(uc_context_restore(cpu, home));
    setreg(UC_ARM_REG_SP, SPB); setreg(UC_ARM_REG_R0, 0); setreg(UC_ARM_REG_LR, END);
    setreg(UC_ARM_REG_PC, fn ? FN : 0x01286a44); ok(uc_context_save(cpu, task[1]));
    setreg(UC_ARM_REG_SP, SPA); setreg(UC_ARM_REG_R4, MSG); setreg(UC_ARM_REG_R5, 0x016d7418); setreg(UC_ARM_REG_R6, MSG + 0x100);
    setreg(UC_ARM_REG_R7, 0x016d73d0); setreg(UC_ARM_REG_R8, 0x016d73d0); setreg(UC_ARM_REG_PC, 0x01281774);
    ok(uc_context_save(cpu, task[0]));
    if (at) resume(0, at);
    if (at == probe) { alone = steps; alone_frames = frames; }
    int before = frames;
    if (down) {                                        /* stock's mode change wrote its byte first */
        uint32_t pc = reg(UC_ARM_REG_PC); rows_cut += at && state[0] == RUN && pc >= draw_at && pc < draw_at + 0x200;
        put8(PENDING, 14);
    }
    for (int round = 0; round < 60000 && state[1] != DONE; round++) {
        resume(1, quantum);
        if (state[1] == DONE) break;
        if (state[0] == EMPTY && head == tail) timed = 0;
        resume(0, quantum);
        if (polls > 40 && state[0] == LOCKED) return 0;                       /* the camera hangs */
        if (polls > 4000) return 0;
    }
    if (state[1] != DONE) return 0;
    late += frames - before;
    for (int i = 0; i < 6; i++) { timed = 0; resume(0, 0); if (state[0] == LOCKED) return 0; }   /* the task still answers */
    assert(state[0] == EMPTY && sem == 1 && (int)given == head && head == tail);
    for (int i = 0; i < 2; i++) assert(takes[i] == gives[i]);
    assert(stockf == (stock_at && !stock_frame_at_try));
    return 1;
}
int main(int argc, char **argv) {
    assert(argc == 8 || argc == 13);      /* ram image overlay_state menu_state refresh want_hang overlay_state_end [option gfx_pro_zones_draw gfx_pro_zones_update zones_state its_end] */
    if (argc == 13) option = atoi(argv[8]);
    uint32_t menu = (uint32_t)strtoul(argv[4], 0, 0), refresh = (uint32_t)strtoul(argv[5], 0, 0); int want_hang = atoi(argv[6]);
    const int compare = want_hang == 2;                /* a stock frame is queued, overlays off: what never ends? */
    ok(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu)); ok(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    ok(uc_mem_map(cpu, 0, 0x08000000, UC_PROT_ALL)); ok(uc_mem_map(cpu, 0x3e000000, 0x01000000, UC_PROT_READ));
    static uint8_t b[1 << 20]; FILE *f = fopen(argv[1], "rb"); assert(f); size_t n;
    for (uint32_t a = 0; (n = fread(b, 1, sizeof b, f)); a += (uint32_t)n) ok(uc_mem_write(cpu, a, b, n));
    fclose(f); f = fopen(argv[2], "rb"); assert(f);
    for (uint32_t h[2]; fread(h, 4, 2, f) == 2;) { assert(h[1] <= sizeof b && fread(b, 1, h[1], f) == h[1]); ok(uc_mem_write(cpu, h[0], b, h[1])); }
    fclose(f);
    for (int s = 0; s < 3; s++) ok(uc_context_alloc(cpu, s ? &task[s - 1] : &home));
    ok(uc_context_save(cpu, home));
    /* Fn1 handled just before the power-off step, in the same task: push {r0,lr}; ldr r3,=refresh; blx r3; pop {r0,lr}; ldr pc,=01286a44 */
    const uint32_t fnc[] = {0xe92d4001, 0xe59f3008, 0xe12fff33, 0xe8bd4001, 0xe59ff000, refresh, 0x01286a44};
    ok(uc_mem_write(cpu, FN, fnc, sizeof fnc));
    static const uint32_t s[][2] = {{8, 0x11010}, {0x44, 0x3000400}, {0x150, 0}, {0x154, 0x3e7c4e00}, {0x158, 0x140},
        {0x15c, 0x3000400}, {0x160, 0x2b0000}, {0x164, 0x2aa0400}, {0x168, 0x10001000}, {0x16c, 0}, {0x170, 0}};
    for (unsigned i = 0; i < sizeof s / sizeof *s; i++) put(0x01cb1ce8 + s[i][0], s[i][1]);
    put(0x01cbfc98, 0x103); put(0x01cbfc9c, 0x103); put8(0x01b08a24, 0); put8(0x01c924bc, 0); put8(0x0290aa52, 0);
    put(0x018bca88, 1); put(0x0005c104, 1000); heap_make(stock);
    memset(b, 0, 0x100); ok(uc_mem_write(cpu, MSG, b, 0x100)); put(MSG + 4, 0x30); put(MSG + 8, MSG + 12); put(MSG + 0x40, ~0u); put(MSG + 12, 0x018131a0);
    /* One real overlay frame through the clear hook, so the wait knows an overlay that needs new frames. */
    const uint32_t bx = 0xe12fff1e, root = 0x018131a0; ok(uc_mem_write(cpu, 0x0136ab1c, &bx, 4)); ok(uc_mem_write(cpu, 0x0136ba34, &bx, 4));
    for (int i = 0; i < 2; i++) {                      /* the first one sets up the menu state */
        put(MSG + 12, root); put8(menu + 20 + 42, i && !compare ? option : 0);
        setreg(UC_ARM_REG_R0, 0); setreg(UC_ARM_REG_R1, 0); setreg(UC_ARM_REG_R2, 1024); setreg(UC_ARM_REG_R3, 768); setreg(UC_ARM_REG_SP, SPA);
        ok(uc_emu_start(cpu, 0x01281408, 0x0128140c, 0, 0));
    }
    put(MSG + 12, 0);
    if (argc == 13) {                                  /* the display got two new pictures */
        uc_hook th; ok(uc_mem_map(cpu, 0xfffa9000, 0x1000, UC_PROT_ALL)); ok(uc_mem_map(cpu, 0xfff3c000, 0x1000, UC_PROT_ALL));
        ok(uc_hook_add(cpu, &th, UC_HOOK_MEM_READ, timer, 0, (uint64_t)0xfff3c348, (uint64_t)0xfff3c34b)); tables();
        for (uint32_t i = 0; i < 2; i++) {
            put(0x01cb1ce8 + 0x154, 0x3e7c4e00 + (i ^ 1) * 0x200000);
            setreg(UC_ARM_REG_R0, 0xfffa9184); setreg(UC_ARM_REG_R1, 0); setreg(UC_ARM_REG_SP, SPA);
            ok(uc_emu_start(cpu, 0x0126961c, 0x01269620, 0, 0));
        }
    }
    ok(uc_context_restore(cpu, home));
    uc_hook h; ok(uc_hook_add(cpu, &h, UC_HOOK_CODE, hook, 0, 1ul, 0ul));
    keep[0] = MSG & ~0xfffu; keep[1] = 0x018bc000; keep[2] = (uint32_t)strtoul(argv[3], 0, 0) & ~0xfffu;
    len[2] = (((uint32_t)strtoul(argv[7], 0, 0) + 0xfffu) & ~0xfffu) - keep[2]; assert(len[2] && len[2] <= sizeof shot[2]);
    for (int i = 0; i < 3; i++) ok(uc_mem_read(cpu, keep[i], shot[i], len[i]));
    static const uint64_t quanta[] = {0, 1, 3, 7, 40};
    int total = 0, hang = 0, first = -1, first_q = 0, in_gap = 0; long ours = 0, theirs[5] = {0}, mixed = 0;
    if (compare) {
        int n = 0, lost = 0;
        stock_steps = 1;
        for (int q = 0; q < 5; q++) for (uint64_t at = 0; at <= 900; at++, n++) {
            if (!once(at, quanta[q], 0, 2)) { assert(state[0] == LOCKED && get(MSG + 12) == 0x01813200); lost++; }
            assert(!frames && !tries);
        }
        printf("  a stock frame queued at power-off, overlays off, time in stock instructions: %d arrivals, %d never end\n", n, lost);
        /* Every single instruction as the moment of arrival: where was the drawing task? */
        stock_steps = 0; int in_stock = 0, in_ours = 0; uint32_t lo[3] = {~0u, ~0u, ~0u}, hi[3] = {0}; int each[3] = {0};
        for (uint64_t at = 1; at <= 900; at++) {
            if (once(at, 0, 0, 2)) continue;
            for (int i = 0; i < 3; i++) ok(uc_mem_write(cpu, keep[i], shot[i], len[i]));
            head = tail = timed = 0; given = 0; sem = 1; owner = -1; steps = 0; stock_frame(); state[0] = RUN;
            ok(uc_context_restore(cpu, home)); setreg(UC_ARM_REG_SP, SPA); setreg(UC_ARM_REG_R4, MSG); setreg(UC_ARM_REG_R5, 0x016d7418); setreg(UC_ARM_REG_R6, MSG + 0x100);
            setreg(UC_ARM_REG_R7, 0x016d73d0); setreg(UC_ARM_REG_R8, 0x016d73d0); setreg(UC_ARM_REG_PC, 0x01281774); ok(uc_context_save(cpu, task[0]));
            resume(0, at); uint32_t pc = reg(UC_ARM_REG_PC);
            if (!ours_at(pc)) { in_stock++; continue; }
            int k = pc < 0x0089a000 ? 0 : given ? 2 : 1; in_ours++; each[k]++;
            if (pc < lo[k]) lo[k] = pc;
            if (pc > hi[k]) hi[k] = pc;
        }
        fprintf(stderr, "  arrivals that never end, by where the drawing task was: %d at stock instructions, %d at ours", in_stock, in_ours);
        const char *what[3] = {"call table", "wait hook before the message", "lock hook"};
        for (int k = 0; k < 3; k++) if (each[k]) fprintf(stderr, ", %s %d (%x to %x)", what[k], each[k], lo[k], hi[k]);
        fprintf(stderr, "\n");
        return 0;
    }
    if (want_hang == 3) {                              /* the messages: any type, size and content, several at once */
        srand(1); free_run = 1; long sent = 0, own = 0, looked = 0;
        for (int r = 0; r < 20000; r++) {
            for (int i = 0; i < 3; i++) ok(uc_mem_write(cpu, keep[i], shot[i], len[i]));
            head = tail = timed = tries = polls0 = 0; given = 0; sem = 1; owner = -1; cur = 0; gap = pending = 0; put8(0x0290aa52, 0);
            put8(0x018a4574, 0); memset(takes, 0, sizeof takes); memset(gives, 0, sizeof gives);
            const int at_try = rand() % 3, many = rand() % 6;                /* before the call, or only when we try the lock */
            for (int turn = 0; turn < many + 3; turn++) {
                if (turn == at_try) for (int i = 0; i < many; i++) {
                    uint32_t body[12]; for (int j = 0; j < 12; j++) body[j] = (uint32_t)rand() * 2654435761u;
                    /* frames, the power-off message 178c, its neighbours, our own wake message, anything */
                    static const uint32_t types[] = {0x178d, 0x178c, 0x178b, 0x178e, 0x178f, 0x1790, 0x17ff, 0x140f};
                    send(rand() & 1 ? types[rand() & 7] : (uint32_t)rand() & 0xffff, 4u * (1u + (uint32_t)rand() % 12u), body); sent++;
                }
                if (rand() % 4 == 0 && refresh) {      /* an Fn1 change */
                    ok(uc_context_restore(cpu, home)); setreg(UC_ARM_REG_SP, SPB); setreg(UC_ARM_REG_LR, FN); cur = 1; stop_at = 0;
                    ok(uc_emu_start(cpu, refresh, FN, 0, 0)); cur = 0; sent++;
                }
                ok(uc_context_restore(cpu, home)); setreg(UC_ARM_REG_SP, SPA); setreg(UC_ARM_REG_R0, 0x6a); setreg(UC_ARM_REG_R1, MSG); setreg(UC_ARM_REG_R2, ~0u);
                state[0] = RUN; stop_at = 0; int h0 = head, g0 = (int)given, t0 = tail; timed = 0;
                uc_err e = uc_emu_start(cpu, 0x01281780, 0xfffffff0, 0, 0); assert(!e);
                if (state[0] == EMPTY) { assert(h0 == t0 && head == h0); break; }
                assert(!reg(UC_ARM_REG_R0) && head - h0 == (int)given - g0 && head - h0 <= 1);
                if (head == h0) { own++; assert(h0 == t0 && !sem); ok(uc_context_restore(cpu, home)); }   /* ours only when nothing waited. The next wait gives the lock back */
                else assert(sem);
            }
            looked += polls0;
            while ((int)given < tail) {                /* the rest */
                ok(uc_context_restore(cpu, home)); setreg(UC_ARM_REG_SP, SPA); setreg(UC_ARM_REG_R0, 0x6a); setreg(UC_ARM_REG_R1, MSG); setreg(UC_ARM_REG_R2, ~0u); timed = 0;
                assert(!uc_emu_start(cpu, 0x01281780, 0xfffffff0, 0, 0));
            }
            assert(head == tail && (int)given == tail);
        }
        printf("  %ld messages of any type, up to 5 waiting: each reached stock once, unchanged and in order. %ld frames of ours, only with an empty mailbox (%ld looks)\n", sent, own, looked);
        return !own || !looked;
    }
    if (argc == 13) {
        /* First the tables: every run builds them anew, and power-off comes somewhere in there. */
        keep[3] = (uint32_t)strtoul(argv[11], 0, 0) & ~0xfffu; len[3] = (((uint32_t)strtoul(argv[12], 0, 0) + 0xfffu) & ~0xfffu) - keep[3];
        assert(len[3] && len[3] <= sizeof shot[3]); ok(uc_mem_read(cpu, keep[3], shot[3], len[3])); kept = 4;
        draw_at = (uint32_t)strtoul(argv[9], 0, 0); slow = 540; probe = 5000000; down = 1;
        const uint32_t zones = (uint32_t)strtoul(argv[11], 0, 0), heap_free = get(HEAP_FREE);
        uint64_t built = 0; int inside = 0, runs = 0;
        for (uint64_t lo = 0, hi = 2000000; hi - lo > 50; built = hi) {          /* how long does the build take? */
            uint64_t m = (lo + hi) / 2; (void)once(m, 0, 0, 0);
            if (passes) hi = m; else lo = m;
            passes = 0;
        }
        for (int fn = 0; fn < 2; fn++) for (int q = 0; q < 5; q += 2) for (uint64_t at = 1 + (uint64_t)(fn * 3 + q) * 97; at < built + 5000; at += 997, runs++) {
            if (!once(at, (uint64_t[]){0, 1, 3, 7, 40}[q], fn, 0)) { printf("  hang in the table build, step %d\n", (int)at); return 1; }
            inside += !get(zones + 40);                 /* the tables stayed unfinished */
            assert(get(HEAP_FREE) == heap_free);        /* power-off takes and returns nothing */
        }
        printf("  power-off while the tables are built, %d steps: %d arrivals, 0 hang, %d of them left the tables unfinished\n", (int)built, runs, inside);
        assert(built > 100000 && inside > runs / 2);
        kept = 3; slow = 120000; down = 0; passes = late = 0; probe = 3000000;
        (void)once(probe, 0, 0, 0);                    /* builds the colour table once. It lies outside the state put back */
    }
    /* How far does one run go before the task waits for good? The arrivals below must cover all of it. */
    for (int i = 0; i < 3; i++) ok(uc_mem_write(cpu, keep[i], shot[i], len[i]));
    passes = 0; (void)once(probe, 0, 0, 0); uint64_t span = alone;
    printf("  the drawing task runs %d steps on its own, with %d overlay frames\n", (int)span, alone_frames);
    if (!alone_frames || span >= (draw_at ? 60000 : 1100) || (draw_at && !passes)) { puts("  no overlay frame, so this proves nothing"); return 1; }

    const uint64_t stride = draw_at ? 41 : 1;           /* a coloured row is long: every 41st step, another phase each time */
    if (draw_at) printf("  FALSE COLOR or EV ZONES: %d coloured passes in that time\n", passes);
    passes = rows_cut = 0;
    for (down = 0; down <= !!draw_at; down++)
    for (int fn = 0; fn < 2; fn++) for (int stock_at = 0; stock_at < (want_hang ? 1 : 5); stock_at++) for (int q = 0; q < 5; q++) for (uint64_t at = draw_at ? (uint64_t)(fn * 25 + stock_at * 5 + q) % stride : 0; at <= span + 1; at += stride) {
        put(0x018bdb8c, 0);
        int fine = once(at, quanta[q], fn, stock_at); total++;
        if (!fine && stock_at && state[0] == LOCKED && get(MSG + 12) == 0x01813200) { theirs[stock_at]++; if (stock_at == 4) passed = 0; continue; }   /* stock's own frame: untouched stock hangs there too */
        assert(fine || state[0] == LOCKED);                /* the only accepted way to hang: the drawing task waits for the lock */
        if (!fine) { hang++; if (first < 0) { first = (int)at; first_q = (int)quanta[q]; } }
        if (stock_at == 4) { in_gap += passed; passed = 0; }
        ours += frames; mixed += fine && frames && stockf;
        if (!want_hang && !fine) { printf("  hang: fn %d stock %d quantum %d step %d\n", fn, stock_at, (int)quanta[q], (int)at); return 1; }
    }
    printf("  %d arrivals of power-off: %d hang", total, hang);
    if (hang) printf(" (first at step %d, quantum %d)", first, first_q);
    printf(". %ld overlay frames, %d after the last step began. %ld runs with a stock frame beside ours. %d times ours went before a waiting stock frame\n", ours, late, mixed, passed);
    if (!want_hang) printf("  never ending because a frame of stock's is queued: sent before power-off %ld, sent as we try the lock %ld, about to be sent with stock's flag up %ld, without the flag %ld (the remaining gap, ours went first %d times)\n", theirs[2], theirs[1], theirs[3], theirs[4], in_gap);
    if (draw_at) printf("  %d coloured passes in all, %d times stock's mode byte came inside a row\n", passes, rows_cut);
    if (draw_at && (!passes || !rows_cut)) return 1;
    return want_hang ? !hang : hang || !ours || !mixed || passed;
}
