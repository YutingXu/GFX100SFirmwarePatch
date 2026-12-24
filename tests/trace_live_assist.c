/* SPDX-License-Identifier: GPL-2.0-only
 * See trace_live_assist.py. The stock clear, colour, receive and lock
 * calls are recorded instead of run. All other code is the linked ARM build. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "../payload/src/pro_live_assist.h"
#include "../payload/src/pro_live_zones.h"

enum { CLEAR = 0x01281408, VIDEO = 0x0126961c, WAIT = 0x01281780, LOCK = 0x01281d8c, MSG = 0x018a4538, SP = 0x00480000, SH = 0x01cb1ce8,
       BUF = 0x3e7c4e00, W = 1024, H = 768, ROW = 0x02ab3994,
       SECT = 0x02d6e544, CFG = 0x02d6cd18 };
#define LCDC 0xfffa9000u
#define TMR 0xfff3c348u
#define PENDING 0x01cbfc9bu
#define ok(e) assert((e) == UC_ERR_OK)
static uc_engine *cpu;
static uint32_t state, assist, zones, theme;
static uint64_t insns;
static struct { int x, y, w, h, c, rgb; } box[2048];
static int nbox, rgb, colour, colour_calls, last_colour_ptr;
static uint8_t panel[1000][1300];
static struct { uint32_t reg, value; } wr[64];
static int nwr;
static int off_at, recv_ret[8], nrecv, recv_seen, recv_timeout[8];
static uint32_t recv_lr;
static int lock_free = 1, tries, waits, posts, wakes, looks, look_ret = -50, busy_at_try;

static uint32_t reg(int id) { uint32_t v; ok(uc_reg_read(cpu, id, &v)); return v; }
static void setreg(int id, uint32_t v) { ok(uc_reg_write(cpu, id, &v)); }
static uint32_t get(uint32_t a) { uint32_t v; ok(uc_mem_read(cpu, a, &v, 4)); return v; }
static void put(uint32_t a, uint32_t v) { ok(uc_mem_write(cpu, a, &v, 4)); }
static void put8(uint32_t a, uint8_t v) { ok(uc_mem_write(cpu, a, &v, 1)); }
static void put16(uint32_t a, int x) { uint16_t v = (uint16_t)x; ok(uc_mem_write(cpu, a, &v, 2)); }
static void val(int id, int v) { put8(state + 20 + id, (uint8_t)v); }
static ProAssistState st(void) { ProAssistState s; ok(uc_mem_read(cpu, assist, &s, sizeof s)); return s; }

#include "stock_heap.h"
static uint32_t stock(uint32_t fn, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    setreg(UC_ARM_REG_R0, a); setreg(UC_ARM_REG_R1, b); setreg(UC_ARM_REG_R2, c); setreg(UC_ARM_REG_R3, d);
    setreg(UC_ARM_REG_SP, SP); setreg(UC_ARM_REG_LR, 0x00494000);
    ok(uc_emu_start(cpu, fn, 0x00494000, 0, 2000000)); assert(reg(UC_ARM_REG_PC) == 0x00494000);
    return reg(UC_ARM_REG_R0);
}
/* In stock's heap our code writes only into its own block. Stock's allocator writes the rest. */
static void heap_write(uc_engine *u, uc_mem_type t, uint64_t a, int n, int64_t v, void *p) {
    (void)u; (void)t; (void)v; (void)p;
    uint32_t pc = reg(UC_ARM_REG_PC), at = get(zones + 44);
    if (pc >= 0x00040000 && pc < 0x00057000) return;
    if (at) assert(a >= at && a + (uint32_t)n <= at + 100992);
}
/* TEXT, LOCKED, WARN, ALERT and ACTIVE of docs/DESIGN_SYSTEM.md, and what Starlight makes of them. */
static const int k_role[5][2] = {{0xffffff, 0xb35948 /* stock's own white */}, {0x00ff00, 0xff765c}, {0xe8a800, 0xf45642},
                                 {0xff0000, 0xe03026}, {0x8cc8ff, 0xb03026}};
static void step(uc_engine *u, uint64_t pc, uint32_t n, void *p) { (void)u; (void)pc; (void)n; (void)p; insns++; }
static void ret(uint32_t r0) { setreg(UC_ARM_REG_R0, r0); setreg(UC_ARM_REG_PC, reg(UC_ARM_REG_LR)); }
/* Timer 7 counts down. `slow` counts pass between two reads of it. */
static uint32_t tmr = 100000, slow = 540;
/* The code asks whether to go on right after such a read. widest: instructions between two of them. */
static int checks, down_at; static uint64_t last_check, widest, down_since, longest;
static void timer(uc_engine *u, uc_mem_type t, uint64_t a, int n, int64_t v, void *p) {
    (void)u; (void)t; (void)a; (void)n; (void)v; (void)p;
    tmr = (tmr + 540000 - slow) % 540000; put(TMR, tmr);
    if (checks++ && insns - last_check > widest) widest = insns - last_check;
    last_check = insns;
    if (checks == down_at) { put8(PENDING, 14); down_since = insns; }
}
/* Reads of the live picture. After `cut` of them stock starts to leave Live View. */
static int nread, cut, cut_to;
static void reads(uc_engine *u, uc_mem_type t, uint64_t a, int n, int64_t v, void *p) {
    (void)u; (void)t; (void)a; (void)n; (void)v; (void)p;
    if (++nread == cut) put8(PENDING, (uint8_t)cut_to);
}
static void stub(uc_engine *u, uint64_t pc, uint32_t n, void *p) {
    (void)u; (void)n; (void)p;
    uint32_t a = reg(UC_ARM_REG_R0), b = reg(UC_ARM_REG_R1), c = reg(UC_ARM_REG_R2), d = reg(UC_ARM_REG_R3);
    assert(!(reg(UC_ARM_REG_SP) & 7));
    if (pc == 0x0136ab1c) {
        float f[4];
        assert(a == 0x1121 && b == 4);
        ok(uc_mem_read(cpu, c, f, 16));
        rgb = (int)(f[0] * 255 + .5f) << 16 | (int)(f[1] * 255 + .5f) << 8 | (int)(f[2] * 255 + .5f);
        const int alpha = (int)(f[3] * 255 + .5f);
        assert(!alpha || alpha == 255 || (!rgb && (alpha == 0x66 || alpha == 0xa6)));  /* only the backing lets light through */
        colour = !alpha ? 0 : alpha == 0x66 ? 1 : alpha == 0xa6 ? 2 : 9;    /* 9: not a role, so a picture colour or Starlight */
        for (int i = 0; alpha == 255 && i < 5; i++) if (rgb == k_role[i][0]) colour = i + 3;
        colour_calls++; last_colour_ptr = (int)c;
        ret(0);
    } else if (pc == 0x0136ba34) {
        assert(nbox < 2048);
        box[nbox].x = (int)a; box[nbox].y = (int)b; box[nbox].w = (int)c; box[nbox].h = (int)d; box[nbox].rgb = rgb; box[nbox++].c = colour;
        assert((int)a >= 0 && (int)b >= 0 && a + c <= 1280 && b + d <= 960);
        for (uint32_t y = b; y < b + d; y++) memset(&panel[y][a], colour, c);
        ret(0);
    } else if (pc == 0x012b6ee8) {
        if (!c) {                                      /* a look without waiting, only with the lock */
            assert(a == 106 && b == 0x018a4538 && !lock_free); looks++;
            if (!look_ret) put(MSG, 0x1234);
            ret((uint32_t)look_ret); return;
        }
        assert(a == 106 && b == 0x018a4538 && recv_seen < nrecv);
        if (down_since) { if (insns - down_since > longest) longest = insns - down_since; down_since = 0; }
        recv_lr = reg(UC_ARM_REG_LR);
        recv_timeout[recv_seen] = (int)c;
        put(0x0005c104, get(0x0005c104) + 10);
        if (off_at && recv_seen + 1 == off_at) { put8(PENDING, 14); lock_free = tries = nread = 0; }
        ret((uint32_t)recv_ret[recv_seen++]);
    } else if (pc == 0x012b6834) {
        assert(a == 0x39 && (!b || b == ~0u));
        if (b) waits++; else { tries++; if (busy_at_try) put8(0x01c924bc, 1); }
        assert(lock_free || !b);                       /* the task may never wait for a taken lock */
        ret(lock_free ? 0 : (uint32_t)-50); lock_free = 0;
    } else if (pc == 0x012b6884) {
        assert(a == 0x39 && !lock_free); lock_free = 1; posts++; ret(0);
    } else {
        assert(pc == 0x012822c0 && a == 0x17ff && b == 48); wakes++; ret(0);
    }
}
static void io(uc_engine *u, uc_mem_type t, uint64_t a, int n, int64_t v, void *p) {
    (void)u; (void)t; (void)p;
    assert(n == 4 && nwr < 64);
    wr[nwr].reg = (uint32_t)a - LCDC; wr[nwr++].value = (uint32_t)v;
}

static uint64_t run(uint32_t site, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    insns = 0;
    setreg(UC_ARM_REG_R0, r0); setreg(UC_ARM_REG_R1, r1); setreg(UC_ARM_REG_R2, r2); setreg(UC_ARM_REG_R3, r3);
    setreg(UC_ARM_REG_SP, SP);
    for (int i = 4; i < 12; i++) setreg(UC_ARM_REG_R0 + i, 0x1000u + (uint32_t)i);
    uc_err e = uc_emu_start(cpu, site, site + 4, 0, 20000000);
    if (e) fprintf(stderr, "stop %x: %s\n", reg(UC_ARM_REG_PC), uc_strerror(e));
    ok(e);
    assert(reg(UC_ARM_REG_PC) == site + 4 && reg(UC_ARM_REG_SP) == SP);
    for (int i = 4; i < 12; i++) assert(reg(UC_ARM_REG_R0 + i) == 0x1000u + (uint32_t)i);
    return insns;
}
/* The wait gave stock a frame message and holds the lock. Run the step's lock call: it must pass. */
static int took(void) {
    uint32_t type = get(MSG) & 0xffff, root = get(0x018a4544);
    put(MSG, 0);
    if (type != 0x178d) { assert(lock_free); return 0; }
    assert(!lock_free && get(MSG + 4) == 48 && root && get(0x018a4558) == 0x01250248);
    for (int i = 1; i < 7; i++) assert(i == 5 || !get(0x018a4544 + 4 * (uint32_t)i));
    for (uint32_t i = 0; i < 16; i += 4) assert(get(0x018a4560 + i) == 0x51000000 + i);
    assert((get(0x018a4570) & 0xffff) == 0x0207);
    int n = waits; run(LOCK, 0, 0, 0, 0); assert(waits == n && !lock_free);
    lock_free = 1;                                     /* the end of the step gives it back */
    run(LOCK, 0, 0, 0, 0); assert(waits == n + 1 && !lock_free); lock_free = 1;   /* a stock frame waits as before */
    return 1;
}
static uint64_t clear(int w, int h) {
    nbox = colour = colour_calls = last_colour_ptr = 0;
    memset(panel, 99, sizeof panel);
    put(0x0005c104, get(0x0005c104) + 20);
    uint64_t n = run(CLEAR, 0, 0, (uint32_t)w, (uint32_t)h);
    assert(nbox && box[0].w == w && box[0].h == h && box[0].c == 0);
    assert(!colour_calls || last_colour_ptr == 0x018a4680);
    return n;
}
static void video(void) { nwr = 0; run(VIDEO, LCDC + 0x184, 0x1234, 0, 0); }
static uint32_t out(uint32_t r) { uint32_t v = ~0u; for (int i = 0; i < nwr; i++) if (wr[i].reg == r) v = wr[i].value; return v; }
static int at(int x, int y) { return panel[H - 1 - y][x]; }
static int count(int c) { int n = 0; for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) n += panel[y][x] == c; return n; }

static void all_off(void) {
    static const int id[] = {12, 30, 40, 41, 42, 43, 44, 45};
    for (unsigned i = 0; i < sizeof id / sizeof *id; i++) val(id[i], 0);
}
static void live_view(void) {
    static const uint32_t s[][2] = {{8, 0x11010}, {0x44, 0x3000400}, {0x150, 0}, {0x154, BUF}, {0x158, 0x140},
        {0x15c, 0x3000400}, {0x160, 0x2b0000}, {0x164, 0x2aa0400}, {0x168, 0x10001000}, {0x16c, 0}, {0x170, 0}};
    for (unsigned i = 0; i < sizeof s / sizeof *s; i++) put(SH + s[i][0], s[i][1]);
    put(0x01cbfc98, 0x103); put(0x01cbfc9c, 0x103);
    put8(0x01b08a24, 0);
}
/* 0: grey ramp. 1: random vertical and horizontal detail moved by (dx, dy). */
static void picture(int kind, int dx, int dy) {
    static uint8_t r[768 * 2560];
    for (int y = 0; y < 768; y++)
        for (int x = 0; x < 1280; x++) {
            int v = x < 1024 ? x / 4 : 0;
            if (kind) v = 60 + (((x + dx + 64) / 8 * 2654435761u >> 9) & 63) + (((y + dy + 64) / 8 * 2246822519u >> 9) & 63);
            r[y * 2560 + (x >> 1) * 4 + (x & 1)] = (uint8_t)v;    /* Y0 Y1 Cb Cr */
            r[y * 2560 + (x >> 1) * 4 + 2 + (x & 1)] = x & 1 ? 200 : 60;
        }
    ok(uc_mem_write(cpu, BUF, r, sizeof r));
}
static void level(int roll, int pitch) { put(0x018798d0 + 0x18, (uint32_t)roll); put(0x018798d0 + 0x4c, (uint32_t)pitch); }
static void focus(int idx, int lens, int subj, int conf) {
    uint32_t r = ROW + (uint32_t)((idx + 199) % 200) * 0xab8;
    put(0x02ab3980, 0x53544352); put16(0x02ab3986, idx);
    put16(r + 0x44, lens); put16(r + 0x46, 2500); put16(r + 0x38, 64);
    put16(r + 0xa94, subj); put16(r + 0xa96, 1800); put16(r + 0xa3c, conf);
}
/* Display tables with a straight tone curve and no gain: level is light. */
static void tables(int film) {
    static const uint8_t w[10] = {3, 3, 4, 5, 6, 6, 6, 7, 6, 6};
    for (uint32_t i = 0; i < 0x180; i += 4) put(SECT + i, 0);
    put8(SECT + 3, 1); put8(SECT + 5, 1); put8(CFG + 0x142, (uint8_t)film);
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
static ProZoneState zs(void) { ProZoneState s; ok(uc_mem_read(cpu, zones, &s, sizeof s)); return s; }
static uint32_t yuv(uint32_t rgb8) {
    int r = rgb8 >> 16 & 255, g = rgb8 >> 8 & 255, b8 = rgb8 & 255;
    int cb = 128 + ((-43 * r - 85 * g + 128 * b8) >> 8), cr = 128 + ((128 * r - 107 * g - 21 * b8) >> 8);
    return (uint32_t)((77 * r + 150 * g + 29 * b8 + 128) >> 8) | (uint32_t)(cb > 255 ? 255 : cb) << 16 | (uint32_t)(cr > 255 ? 255 : cr) << 24;
}
/* Colour of the map at level v of the ramp picture. */
static uint32_t mapped(int v) {
    uint32_t p = get(out(0x168) + 96 * 512 + (uint32_t)(v & ~1) * 2);
    return v & 1 ? p >> 8 & 255 : p & 0xffff00ff;
}
/* One UI frame, new pictures on the display, then the message wait makes the map. New tables bring one more frame. */
static uint64_t show(int w, int h) {
    clear(w, h);
    put(SH + 0x154, BUF + 0x200000); video(); put(SH + 0x154, BUF); video();
    nrecv = 1; recv_seen = 0; recv_ret[0] = 0; tries = 0; checks = 0;
    uint32_t was = zs().builds;
    uint64_t c = run(WAIT, 106, 0x018a4538, 0xffffffffu, 0);
    if (was != zs().builds) clear(w, h);
    return c;
}
static int seen_rgb(int want) { int n = 0; for (int i = 1; i < nbox; i++) n += box[i].rgb == want; return n; }
static void report(const char *n, uint64_t c) { printf("  %-22s %7llu instructions, %3d rectangles\n", n, (unsigned long long)c, nbox - 1); }

int main(int argc, char **argv) {
    assert(argc > 10);
    const uint32_t raw = (uint32_t)strtoul(argv[9], 0, 0);   /* 0: built without RAW movies */
    const uint32_t refresh = (uint32_t)strtoul(argv[8], 0, 0);
    state = (uint32_t)strtoul(argv[4], 0, 0); assist = (uint32_t)strtoul(argv[5], 0, 0);
    zones = (uint32_t)strtoul(argv[6], 0, 0); theme = (uint32_t)strtoul(argv[7], 0, 0);
    ok(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    ok(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    ok(uc_mem_map(cpu, 0, 0x08000000, UC_PROT_ALL));
    ok(uc_mem_map(cpu, 0x3e000000, 0x01000000, UC_PROT_READ));
    ok(uc_mem_map(cpu, LCDC, 0x1000, UC_PROT_READ | UC_PROT_WRITE));
    ok(uc_mem_map(cpu, TMR & ~0xfffu, 0x1000, UC_PROT_READ));
    static uint8_t b[1 << 20];
    FILE *f = fopen(argv[1], "rb");
    assert(f);
    size_t n;
    for (uint32_t a = 0; (n = fread(b, 1, sizeof b, f)); a += (uint32_t)n) ok(uc_mem_write(cpu, a, b, n));
    fclose(f);
    f = fopen(argv[2], "rb"); assert(f);
    for (uint32_t h[2]; fread(h, 4, 2, f) == 2;) {
        assert(h[1] <= sizeof b && fread(b, 1, h[1], f) == h[1]);
        ok(uc_mem_write(cpu, h[0], b, h[1]));
    }
    fclose(f);
    uc_hook h;
    ok(uc_hook_add(cpu, &h, UC_HOOK_CODE, step, 0, 1, 0));
    const uint32_t stubs[] = {0x0136ab1c, 0x0136ba34, 0x012b6ee8, 0x012b6834, 0x012b6884, 0x012822c0};
    for (int i = 0; i < 6; i++) ok(uc_hook_add(cpu, &h, UC_HOOK_CODE, stub, 0, stubs[i], stubs[i]));
    ok(uc_hook_add(cpu, &h, UC_HOOK_MEM_READ, timer, 0, TMR, TMR + 3));
    ok(uc_hook_add(cpu, &h, UC_HOOK_MEM_READ, reads, 0, BUF, BUF + 768 * 2560 - 1));
    ok(uc_hook_add(cpu, &h, UC_HOOK_MEM_WRITE, io, 0, LCDC, LCDC + 0xfff));
    ok(uc_hook_add(cpu, &h, UC_HOOK_MEM_WRITE, heap_write, 0, HEAP, HEAP + HEAP_SIZE - 1));
    printf("Slot %s\n", argv[3]);
    heap_make(stock); const uint32_t heap_free = get(HEAP_FREE);
    put(0x0005c104, 1000);
    put(0x018a4540, 0x018a4544); put(0x018a4574, 0); put(0x018bca88, 1); put(0x018bcaa8, 7); put8(0x018bdb8d, 2);
    for (uint32_t i = 0; i < 16; i += 4) put(0x018bca94 + i, 0x51000000 + i);
    live_view(); level(0, 0); picture(0, 0, 0);
    ok(uc_mem_write(cpu, 0x0552803a, "GF50mmF3.5 R LM WR", 19));

    /* Everything off: the stock call, the same arguments, nothing else. */
    clear(W, H); all_off();
    report("all off, frame", clear(W, H));
    assert(nbox == 1 && !colour_calls && !st().frames);
    video(); assert(nwr == 1 && wr[0].reg == 0x184 && wr[0].value == 0x1234);
    printf("  %-22s %7llu instructions\n", "all off, commit", (unsigned long long)insns);
    nrecv = 1; recv_seen = 0; recv_ret[0] = 0;
    run(WAIT, 106, 0x018a4538, 0xffffffffu, 0);
    assert(recv_seen == 1 && recv_timeout[0] == -1 && recv_lr == WAIT + 4 && !tries && !waits && !posts);
    run(LOCK, 0, 0, 0, 0); assert(waits == 1 && !tries); lock_free = 1;

    /* Surround: every state recorded after Setup and half press. */
    val(41, 1);
    for (int s = 1; s <= 5; s++) {
        put8(0x01cbfc9d, (uint8_t)s);
        uint64_t c = clear(W, H);
        if (s == 1) report("SURROUND 65:24", c);
        assert(nbox > 5 && at(512, 384) == 0 && at(512, 60) == 1 && at(512, 700) == 1);
        assert(at(512, 20) == 0 && at(512, 740) == 0);              /* outside the picture */
        assert(count(3) > 4000);
    }
    /* A finished picture is not asked for again. */
    nrecv = 3; recv_seen = 0; recv_ret[0] = recv_ret[1] = -50; recv_ret[2] = 0;
    run(WAIT, 106, 0x018a4538, 0xffffffffu, 0);
    assert(recv_seen == 3 && recv_timeout[0] == 500 && !took() && !tries);
    /* Composed too early after Setup: asked for once Live View is ready. */
    put(0x018a4544, 0x018131a0);
    put8(0x01b08a24, 1); clear(W, H); assert(nbox == 1);
    recv_seen = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(!took() && !tries);
    put8(0x01b08a24, 0);
    put8(0x01c924bc, 1); recv_seen = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(!took() && !tries);
    put8(0x01c924bc, 0);
    nrecv = 2; recv_seen = 0; recv_ret[0] = -50; recv_ret[1] = 0;
    run(WAIT, 106, 0x018a4538, 0xffffffffu, 0);
    assert(recv_seen == 1 && get(0x018a4544) == 0x018131a0 && took());
    /* No frame while a mode change or power-off is coming, while the lock is taken, or without drawing. */
    for (int m = 1; m <= 0x12; m++) { put8(0x01cbfc9b, (uint8_t)m); tries = recv_seen = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(!took() && !tries); }
    put8(0x01cbfc9b, 0);
    lock_free = tries = recv_seen = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0);
    assert(tries == 1 && recv_seen == 2 && (get(MSG) & 0xffff) != 0x178d); lock_free = 1;
    put(0x018bca88, 0); recv_seen = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(!took()); put(0x018bca88, 1);
    /* Stock's interface has a frame under way, 01C924BC. It raised the flag just before we got the lock: no frame,
     * the lock goes back, the mailbox is left alone. While the flag stays up our overlay only stops refreshing. */
    busy_at_try = 1; looks = posts = tries = 0; nrecv = 2; recv_seen = 0; recv_ret[0] = -50; recv_ret[1] = 0;
    run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(tries == 1 && posts == 1 && !looks && recv_seen == 2 && !took()); busy_at_try = 0;
    for (int i = 0; i < 1000; i++) { recv_seen = tries = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(recv_seen == 2 && !tries && !looks && lock_free && !took()); }
    put8(0x01c924bc, 0); recv_seen = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(recv_seen == 1 && looks == 1 && took());
    /* Stock sent something in between: the lock goes back and stock's message goes first. */
    looks = posts = recv_seen = look_ret = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0);
    assert(looks == 1 && posts == 1 && lock_free && get(MSG) == 0x1234); look_ret = -50; put(MSG, 0);
    /* A frame that stock did not start: the next wait gives the lock back. */
    recv_seen = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(!lock_free); put(MSG, 0); posts = 0;
    recv_seen = 1; recv_ret[1] = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(posts == 1 && lock_free);
    /* Fn1: the caller takes no lock, the next wait starts the frame. */
    tries = waits = 0; setreg(UC_ARM_REG_LR, WAIT + 4); setreg(UC_ARM_REG_SP, SP); ok(uc_emu_start(cpu, refresh, WAIT + 4, 0, 100000));
    assert(wakes == 1 && !tries && !waits); recv_seen = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(!recv_seen && took());
    /* Playback, video plane off, other sizes: stock only. */
    put8(0x01cbfc98, 4); clear(W, H); assert(nbox == 1); live_view();
    put(SH + 8, 0x11000); clear(W, H); assert(nbox == 1); live_view();
    clear(640, 480); assert(nbox == 1);
    clear(1280, 960); assert(nbox == 1);                            /* the panel is 1024 by 768 now */
    for (int v = 1; v <= 8; v++) { val(41, v); clear(W, H); assert(nbox <= 40 && at(512, 384) == 0); }
    all_off();

    /* Desqueeze. Factor times height stays the stock height. */
    static const int hh[5] = {682, 510, 454, 378, 340};
    for (int v = 1; v <= 4; v++) {
        val(30, v); clear(W, H); video();
        assert(wr[0].reg == 0x184 && wr[0].value == 0x1234 && nwr == 4);
        int y = (int)(out(0x174) >> 16), nh = (int)(out(0x178) >> 16), step_y = (int)(out(0x17c) >> 16);
        assert(nh == hh[v] && (out(0x178) & 0xfff) == 1024 && (out(0x17c) & 0xffff) == 0x1000);
        assert(abs(2 * y + nh - (2 * 43 + 682)) <= 2 && abs(nh * step_y / 4096 - 682) <= 2);
    }
    put8(0x01b08a24, 1); video(); assert(nwr == 1); put8(0x01b08a24, 0);
    val(30, 0); clear(W, H); video(); assert(nwr == 1);

    /* Tele window on the free overlay plane. */
    for (int v = 1; v <= 2; v++) {
        val(43, v); clear(W, H);
        if (v == 1) report("DIRECTORS PIP", 0);
        video();
        printf("  %-22s %7llu instructions\n", "PIP, commit", (unsigned long long)insns);
        uint32_t src = out(0x13c), dst = out(0x144), pos = out(0x140), sw = src & 0xfff, shh = src >> 16;
        assert((dst & 0xfff) == PRO_PIP_W && dst >> 16 == PRO_PIP_H && out(0x138) == 0x140 && out(0x160) == 0xff);
        assert((pos & 0xfff) + PRO_PIP_W + PRO_PIP_GAP == 1024 && (pos >> 16) + PRO_PIP_H + PRO_PIP_GAP == 43 + 682);
        assert(v == 2 ? sw == 160 && shh == 108 : sw >= 224 && sw <= 230 && shh >= 150 && shh <= 156);
        uint32_t off = out(0x134) - BUF, row = off / 2560, col = off % 2560 / 2;
        assert(!(out(0x134) & 7) && abs((int)(col + sw / 2) - 512) <= 32 && abs((int)(row + shh / 2) - 341) <= 2);
        assert(out(8) & 0x100);
        assert(at(700, 700) == 3 || count(3) > 1500);
    }
    put(SH + 8, 0x11110); video(); assert(nwr == 1);                /* stock wants the plane */
    live_view(); put(SH + 0x154, 0); video(); assert(nwr == 1);
    live_view(); val(43, 3); clear(W, H); report("35/50/80 FRAMES", 0); assert(count(5) > 1000);
    all_off(); clear(W, H);

    /* Scopes on a known ramp. */
    static const char *const sn[] = {"", "WAVEFORM", "VECTORSCOPE", "HISTOGRAM", "CLIPPED AREAS", "ALL SCOPES"};
    for (int v = 1; v <= 5; v++) {
        val(42, v);
        uint64_t c = clear(W, H);
        report(sn[v], c);
        int by = H * 5 / 6;
        if (v == 1) {
            assert(at(72 + 1, by - 3) == 4 || at(72 + 1, by - 5) == 4);     /* black at the left */
            assert(at(72 + 253, by - 129) == 4);                          /* white at the right */
            assert(at(72 + 125, by - 120) == 2);
        }
        if (v == 2) assert(count(7) == 16 && at(72 + 2 + 30, by - 130 + 26) == 7);  /* Cb 60, Cr 200 */
        if (v == 3) assert(at(72 + 128, by - 60) == 3 && at(72 + 60, by - 60) == 3); /* flat */
        if (v == 4) assert(count(7) > 1000 && count(6) > 1000 && at(512, 384) == 0);
    }
    uint32_t s0 = st().samples;
    nrecv = 2; recv_seen = 0; recv_ret[0] = -50; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0);
    assert(took() && recv_timeout[0] == 160);
    put(SH + 0x154, 0x100); clear(W, H); assert(st().samples == s0);          /* bad buffer: no sample */
    live_view(); put(SH + 0x158, 0x3ff0); clear(W, H); assert(st().samples == s0);
    live_view(); all_off(); clear(W, H);

    /* Motion: sign, size and rest. */
    val(45, 2); val(40, 3);
    picture(1, 0, 0);
    for (int i = 0; i < 24; i++) clear(W, H);
    assert(st().move_ok == 3 && !st().dx_q4 && !st().dy_q4 && st().steady > 8 && !st().yaw_cdeg);
    assert(at(8 + 100, 43 + 6) == 4);                                 /* steady frame */
    picture(1, 5, -3); uint64_t c = clear(W, H);
    ProAssistState g = st();
    printf("  picture moved 5, -3: measured %.2f, %.2f pixels, pan %.2f degrees\n", g.dx_q4 / 16., g.dy_q4 / 16., g.yaw_cdeg / 100.);
    assert(abs(g.dx_q4 - 5 * 16) <= 12 && abs(g.dy_q4 + 3 * 16) <= 12 && !g.steady);
    assert(abs(g.yaw_cdeg - 24) <= 5);
    report("STABILITY + PAN", c);
    val(45, 0); report("PAN", clear(W, H));
    val(40, 0); val(45, 1); report("STABILITY", clear(W, H));
    nrecv = 2; recv_seen = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(took() && recv_timeout[0] == 100);
    ok(uc_mem_write(cpu, 0x0552803a, "GF32-64mmF4", 12));
    val(45, 0); val(40, 3); clear(W, H); assert(nbox == 1); val(40, 0);          /* zoom: no angle known */
    ok(uc_mem_write(cpu, 0x0552803a, "GF50mmF3.5 R LM WR", 19));

    /* Converging lines from the level sensor. */
    val(44, 1); level(0, 0); report("KEYSTONE GUIDE", clear(W, H));
    int straight = 0; for (int i = 1; i < nbox; i++) straight += box[i].c == 4;
    assert(straight > 10);
    level(0, 100); clear(W, H);
    int top = 0, bottom = 0;
    for (int x = 512; x < W; x++) { if (at(x, 60) == 5) top = x; if (at(x, 710) == 5) bottom = x; }
    printf("  tilted 10 degrees: right line at %d top, %d bottom\n", top, bottom);
    assert(top && bottom && top < bottom);
    level(0, 3500); clear(W, H);                                       /* 10 degrees down */
    for (int x = 512; x < W; x++) { if (at(x, 60) == 5) top = x; if (at(x, 710) == 5) bottom = x; }
    assert(top > bottom);
    val(44, 2); level(0, 100); clear(W, H); assert(nbox > 3);
    level(-1, -1); clear(W, H); assert(nbox == 1);
    level(0, 0); all_off();

    /* Manual focus. Larger position is nearer. */
    val(12, 2); put8(0x01c97f22, 2); clear(W, H); assert(nbox == 1);         /* AF-S: hidden */
    put8(0x01c97f22, 0);
    int idx = 10;
    focus(idx, 1000, 2000, 95); c = clear(W, H); report("MF GUIDE + DIST.", c);
    int left = 0, right = 0;
    for (int i = 1; i < nbox; i++) if (box[i].h < 40 && box[i].c == 3) { if (box[i].x < 440 && box[i].x > 400) left++; if (box[i].x > 580 && box[i].x < 640) right++; }
    printf("  subject nearer: defocus %d/16 depth, %d mm lens, %d mm subject, left %d right %d\n", st().defocus_q4, st().lens_mm, st().subject_mm, left, right);
    assert(st().focus_ok && st().defocus_q4 > 0 && left > right);
    for (int i = 0; i < 20; i++) { focus(++idx, 2000, 1000, 95); clear(W, H); }
    assert(st().defocus_q4 < 0);
    for (int i = 0; i < 40; i++) { focus(++idx, 1500, 1503, 95); clear(W, H); }
    assert(abs(st().defocus_q4) <= 24 && at(512, H * 288 / 768) == 4);
    for (int i = 0; i < 8; i++) { focus(++idx, 1500, 65535, 3); clear(W, H); }
    assert(!st().focus_ok);                                             /* weak signal */
    focus(++idx, 1500, 1600, 95); clear(W, H); assert(st().focus_ok);
    for (int i = 0; i < 6; i++) clear(W, H);
    assert(!st().focus_ok);                                             /* old row */
    assert(nbox > 1 && nbox <= 4);                                       /* sharpness bar instead */
    report("MF, sharpness only", 0);
    all_off(); clear(W, H); assert(nbox == 1);

    /* False colour and EV zones on a ramp, with level equal to light. */
    static const char *const zn[] = {"FALSE COLOR", "EV ZONES"};
    static const uint32_t ev[13] = {0x1c1638, 0x3a2470, 0x3f3fb4, 0x2a70d6, 0x2a98c0, 0x2c9682, 0x60c850,
                                    0xb4cc3c, 0xead03a, 0xf09c2c, 0xe86a34, 0xd8324e, 0xe070c0};
    tables(0); picture(0, 0, 0); live_view();
    for (int v = 6; v <= 7; v++) {
        val(42, v); nread = 0;
        c = clear(W, H); report(zn[v - 6], c);
        assert(!nread && !st().zone && nbox == 1);          /* a UI frame never reads the picture or builds tables */
        assert(zs().block && get(HEAP_FREE) == heap_free - 101000 && !(zs().builds - (uint32_t)(v - 6)));
        widest = 0;
        c = show(W, H); printf("  %-22s %7llu instructions\n", "  picture", (unsigned long long)c); assert(nread);
        printf("  %-22s %7llu instructions\n", "  longest step", (unsigned long long)widest); assert(widest < 12000);
        c = clear(W, H); report("  next frame", c);
        assert(st().zone == v && zs().known && zs().builds == (uint32_t)(v - 5) && zs().grey_in >= 1355 && zs().grey_in <= 1367);
        assert(at(512, 300) == 0 && nbox < 200);
        video(); printf("  %-22s %7llu instructions\n", "  commit", (unsigned long long)insns);
        assert(wr[0].reg == 0x184 && nwr == 6 && !out(0x164) && !(out(0x168) & 63) && out(0x16c) == 64);
        assert(out(0x170) == (192 << 16 | 256) && out(0x17c) == ((192 << 12) / 682 << 16 | 0x400));
        assert(out(0x178) == ~0u && out(0x174) == ~0u);                    /* place and size stay stock */
        assert(zs().grey == 42);
        if (v == 6) {
            assert(mapped(0) == yuv(0x2438c8) && mapped(254) == yuv(0xe02890) && mapped(42) == yuv(0x4cc24c));
            assert(mapped(150) == (0x80800000 | 150) && mapped(244) == yuv(0xf0b020) && mapped(84) == yuv(0xd8a07c));
            assert(seen_rgb(0x4cc24c) == 1 && seen_rgb(0xe02890) == 1);
        } else {
            assert(mapped(42) == yuv(ev[6]) && mapped(84) == yuv(ev[7]) && mapped(170) == yuv(ev[8]) && mapped(20) == yuv(ev[5]));
            assert(mapped(10) == yuv(ev[4]) && mapped(254) == yuv(0xffffff));
            for (int i = 0; i < 13; i++) assert(seen_rgb((int)ev[i]) == 1);
        }
    }
    /* The picture refreshes from the message wait, without asking for a UI frame. */
    show(W, H); uint32_t drawn = zs().frames;
    nrecv = 2; recv_seen = 0; recv_ret[0] = -50; recv_ret[1] = 0;
    run(WAIT, 106, 0x018a4538, 0xffffffffu, 0);              /* a simulated wait takes 100 ms */
    printf("  %-22s %7llu instructions\n", "  refresh in the wait", (unsigned long long)insns);
    assert(!took() && !tries && recv_timeout[0] == 50 && zs().frames == drawn + 2);
    show(W, H); drawn = zs().frames; put(0x0005c104, get(0x0005c104) - 9);
    recv_seen = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(zs().frames == drawn && !took());  /* not due */
    /* New camera tables: the legend is out of date, so one UI frame is asked for. */
    show(W, H); tables(1);
    nrecv = 3; recv_seen = 0; recv_ret[0] = recv_ret[1] = -50; recv_ret[2] = 0;
    run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(took() && zs().curve == 1);
    tables(0); show(W, H);
    /* No new picture on the display for over 0.3 s: the old one is not read. */
    put(0x0005c104, get(0x0005c104) + 40); nread = 0; recv_seen = 0;
    run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(!nread);
    /* Leaving Live View: 4 Playback, 5 Setup, 7 network, 13 sleep, 14 and 15 power-off. The
     * pending mode stops the reading within one row, the map and every frame request, while
     * the mode byte still says 3. */
    static const int leave[] = {4, 5, 7, 13, 14, 15};
    for (unsigned i = 0; i < sizeof leave / sizeof *leave; i++) {
        show(W, H); drawn = zs().frames;
        nread = 0; cut = 1000; cut_to = leave[i]; recv_seen = 0;
        run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); cut = 0;
        assert(nread >= 1000 && nread <= 1000 + 512 && zs().frames == drawn);
        video(); assert(nwr == 1);                                          /* the plain picture */
        nread = 0; recv_seen = 0; lock_free = tries = 0; recv_ret[0] = -50; recv_ret[1] = -50; recv_ret[2] = 0;
        nrecv = 3; if (leave[i] >= 13) { nrecv = 1; recv_ret[0] = 0; }
        run(WAIT, 106, 0x018a4538, 0xffffffffu, 0);
        assert(!nread && !tries && recv_timeout[0] == (leave[i] >= 13 ? -1 : 500));  /* from 13: the stock wait */
        clear(W, H); assert(nbox == 1 && !nread && !st().zone);
        lock_free = 1; put8(PENDING, 0);
    }
    /* Power-off at every point where the code asks, while the tables are built and the rows are coloured. */
    val(42, 7); longest = 0; int asked;
    tables(1); show(W, H);                              /* the first read of the timer is the start, the others are checks */
    for (down_at = 0, asked = 1; down_at <= asked; down_at++) {
        tables(down_at & 1); show(W, H); if (!down_at) { asked = checks; continue; }
        assert(checks == down_at + (down_at == 1) || (checks < down_at && !(get(PENDING & ~3u) >> 24))); lock_free = 1; put8(PENDING, 0);
        if (down_at == 8 || down_at == 60 || down_at == 105) {              /* back in Live View it goes on */
            const int k = down_at; down_at = 0; show(W, H); down_at = k;
            assert(zs().ready && zs().curve == (uint32_t)(down_at & 1)); }
    }
    down_at = 0; tables(0); show(W, H);
    printf("  %-22s %7llu instructions, at %d points\n", "  power-off to stop", (unsigned long long)longest, asked);
    assert(asked > 250 && longest && longest < 6000);
    /* Memory. Held while the option is on, also in a menu and while stock leaves. Off: given back in Live View once
     * the display has left the copy. */
    show(W, H); video(); assert(out(0x16c) == 64);
    uint32_t block = zs().block; assert(block && get(HEAP_FREE) == heap_free - 101000 && out(0x168) > block && out(0x168) + 98304 <= block + 100992);
    val(42, 0); clear(W, H); assert(!st().zone && zs().block == block);     /* the display still reads it */
    clear(W, H); assert(zs().block == block);
    video(); assert(nwr == 1); put(0x0005c104, get(0x0005c104) - 20); clear(W, H); assert(zs().block == block);
    static const int away[] = {4, 5, 13, 14, 15};
    for (unsigned i = 0; i < 5; i++) { put8(PENDING, (uint8_t)away[i]); clear(W, H); assert(zs().block == block); }
    put8(PENDING, 0); put8(0x01b08a24, 1); clear(W, H); assert(zs().block == block); put8(0x01b08a24, 0);
    clear(W, H); assert(!zs().block && get(HEAP_FREE) == heap_free);
    uint32_t whole = heap_take(stock, heap_free - 8); assert(get(HEAP_FREE) <= 8 && !stock(0x00050d00, 1, whole, 0, 0));   /* in one piece */
    for (unsigned i = 0; i < 5; i++) {                  /* nothing is taken either while stock leaves */
        val(42, 6); put8(PENDING, (uint8_t)away[i]); clear(W, H); nrecv = 1; recv_seen = 0; recv_ret[0] = 0;
        run(WAIT, 106, 0x018a4538, 0xffffffffu, 0); assert(!zs().block && get(HEAP_FREE) == heap_free);
    }
    put8(PENDING, 0); show(W, H); block = zs().block; assert(block && st().zone == 6);
    /* The other slot finds the block this one left, and this one sees that the other gave it back. */
    put(zones + 44, 0); show(W, H); assert(zs().block == block && get(HEAP_FREE) == heap_free - 101000 && st().zone == 6);
    put(block, 0); assert(!stock(0x00050d00, 1, block, 0, 0)); clear(W, H); assert(zs().block && !st().zone && !zs().ready);
    show(W, H); assert(st().zone == 6 && get(HEAP_FREE) == heap_free - 101000);
    /* Too little memory, or not the heap we know: the picture stays, the legend says "--". */
    val(42, 0); clear(W, H); video(); clear(W, H); assert(!zs().block);
    uint32_t hold = heap_take(stock, heap_free - 100992 - 131072 + 64);
    for (int i = 0; i < 2; i++) {
        val(42, 7); nread = 0; show(W, H); assert(nbox == 4 && !nread && !zs().block && !st().zone && recv_timeout[0] == 500);
        video(); assert(nwr == 1);
        if (!i) { assert(!stock(0x00050d00, 1, hold, 0, 0)); put(HEAP_CTRL + 0x1c, 768004); }
    }
    put(HEAP_CTRL + 0x1c, HEAP_SIZE); assert(get(HEAP_FREE) == heap_free); show(W, H); assert(st().zone == 7 && zs().block);
    /* The power-off starts during the wait. The next wait is the stock one and asks for nothing. */
    static const int ask[][2] = {{42, 7}, {42, 1}, {45, 1}, {44, 1}, {41, 1}};
    for (unsigned i = 0; i < sizeof ask / sizeof *ask; i++) {
        val(42, 0); val(ask[i][0], ask[i][1]); show(W, H);
        nrecv = 2; recv_seen = 0; recv_ret[0] = -50; recv_ret[1] = 0; off_at = 1; nread = 0;
        run(WAIT, 106, 0x018a4538, 0xffffffffu, 0);
        assert(recv_seen == 2 && recv_timeout[1] == -1 && !tries && !nread);
        off_at = 0; lock_free = 1; put8(PENDING, 0); val(ask[i][0], 0);
    }
    /* Slow memory: a pass stops at 4 ms and the next one goes on from there. The map counts as
     * new only when it is complete. 13500 timer counts a row are 0.25 ms, so 192 rows take 48 ms. */
    val(42, 7); show(W, H); drawn = zs().frames; slow = 13500;
    int passes = 0;
    for (; zs().frames == drawn; passes++) {
        assert(passes < 20);
        put(SH + 0x154, BUF + 0x200000); video(); put(SH + 0x154, BUF); video();
        nread = 0; nrecv = 1; recv_seen = 0; recv_ret[0] = 0; run(WAIT, 106, 0x018a4538, 0xffffffffu, 0);
    }
    printf("  %-22s %7d passes\n", "  slow memory", passes); assert(passes >= 12 && passes <= 14); slow = 540;
    /* The tele window shows the plain picture on top of the map. */
    val(43, 2); show(W, H); video(); assert(out(0x134) - BUF < 768 * 2560 && out(8) & 0x100 && out(0x16c) == 64); val(43, 0);
    val(30, 2); show(W, H); video(); assert(out(0x178) == (454 << 16 | 1024) && out(0x17c) == ((192 << 12) / 454 << 16 | 0x400)); val(30, 0);
    show(W, H); put(0x0005c104, get(0x0005c104) + 61); video(); assert(nwr == 1);   /* old copy: the real picture */
    show(W, H); put8(0x01b08a24, 1); video(); assert(nwr == 1); clear(W, H); assert(!st().zone); put8(0x01b08a24, 0);
    /* Middle grey follows the active curve. Unusable tables: level only, and "--". */
    tables(1); show(W, H); assert(zs().known && zs().curve == 1 && abs((int)zs().grey - 117) <= 1);
    tables(2); show(W, H); assert(zs().known && zs().curve == 2 && abs((int)zs().grey - 97) <= 1);
    put8(SECT + 0xae, 9); show(W, H); video(); assert(!zs().known && nbox == 4 && mapped(150) == (0x80800000 | 150));
    val(42, 6); show(W, H); video(); assert(mapped(0) == yuv(0x2438c8) && mapped(116) == (0x80800000 | 116));
    /* Starlight turns every mark red and keeps the strip. */
    tables(0); put8(theme + 1, 1);
    show(W, H); clear(W, H); assert(seen_rgb(0xe02890) == 1 && seen_rgb(0xb35948) > 10 /* stock Starlight white */);
    val(42, 5); val(41, 1); val(44, 1); val(45, 2); val(40, 3); clear(W, H);
    unsigned met = 0;
    for (int i = 1; i < nbox; i++) {
        int k = 0;
        if (box[i].c <= 2) { assert(!box[i].rgb); continue; }
        while (k < 5 && box[i].rgb != k_role[k][1]) k++;
        assert(k < 5); met |= 1u << k;
    }
    assert((met & 0x17) == 0x17);
    put8(theme + 1, 0); clear(W, H);
    for (int i = 1; i < nbox; i++) assert(box[i].c >= 1 && box[i].c <= 7);     /* every mark has a role */
    /* The linked pro_live_tint() copies themselves, for each role and any opacity. */
    static const uint32_t in[7] = {0xffffff, 0xc3c3c3, 0x8cc8ff, 0x00ff00, 0xe8a800, 0xff0000, 0},
                          red[7] = {0xb35948, 0x884336, 0xb03026, 0xff765c, 0xf45642, 0xe03026, 0};
    int full = 0;
    for (int k = 10; k < argc; k++)
        for (int on = 0; on < 2; on++) {
            put8(theme + 1, (uint8_t)on);
            for (int i = 0; i < 7; i++)
                for (uint32_t a = 0; a < 256; a += 51) {
                    setreg(UC_ARM_REG_R0, in[i] << 8 | a); setreg(UC_ARM_REG_SP, SP); setreg(UC_ARM_REG_LR, 0x00494000);
                    ok(uc_emu_start(cpu, strtoul(argv[k], 0, 0), 0x00494000, 0, 10000));
                    uint32_t got = reg(UC_ARM_REG_R0);
                    /* A source that only ever asks for white, pro_message.c, has a copy without an argument. */
                    if (!on && !i && !a && got == 0xffffffff) { on = 2; goto next; }
                    if (got != ((on ? red : in)[i] << 8 | a)) { printf("tint copy %s, theme %d, %06x: %08x\n", argv[k], on, in[i], got); abort(); }
                    full += on && i == 6 && a == 255;
                }
        next:;
        }
    printf("  %-22s %7d copies, 7 roles, both themes\n", "tint", full); assert(full >= 4);
    put8(theme + 1, 1);
    put8(theme + 1, 0); all_off(); clear(W, H); assert(nbox == 1 && !st().zone); video(); assert(nwr == 1);

    /* Viewfinder: 1280 by 960 overlay. The picture as the emulated camera leaves it, then filling the panel. */
    picture(0, 0, 0);
    for (int full = 0; full < 2; full++) {
        live_view(); put(SH + 0x44, 960 << 16 | 1280); put(SH + 0x160, 0);
        put(SH + 0x164, full ? 960 << 16 | 1280 : 768 << 16 | 1024); put(SH + 0x168, full ? 0x0ccd0ccd : 0x10001000);
        clear(1280, 960); assert(nbox == 1);
        for (int v = 1; v <= 7; v++) {
            val(42, v); show(1280, 960); assert(nbox > 3);
            for (int i = 1; i < nbox && v != 4; i++)          /* all in the 5/4 strip, 800 rows down */
                assert(box[i].x >= 90 && box[i].x + box[i].w <= 960 && 960 - box[i].y <= 800 && box[i].y + box[i].h <= 960 - 600);
        }
        video(); assert(out(0x17c) == (full ? (192 << 12) / 960 << 16 | (256 << 12) / 1280 : 0x04000400));
        val(42, 0); val(43, 2); clear(1280, 960); video();
        assert(out(0x144) == (full ? 270u << 16 | 400 : 216u << 16 | 320));
        assert(out(0x140) == (full ? (960u - 270 - 30) << 16 | (1280 - 400 - 30) : (768u - 216 - 24) << 16 | (1024 - 320 - 24)));
        assert(box[1].w == (full ? 404 : 324) && box[1].x == (int)(out(0x140) & 0xfff) - 2);
        assert(960 - box[1].y - box[1].h == (int)(out(0x140) >> 16) - 2);
        for (int v = 1; v <= 4; v++) {
            val(30, v); clear(1280, 960); video();
            assert(abs(960 - box[1].y - box[1].h - ((int)(out(0x140) >> 16) - 2)) <= 1);
        }
        val(30, 0); val(43, 3); clear(1280, 960); assert(nbox > 10);
        val(43, 0); val(41, 1); clear(1280, 960); assert(nbox == 17 || nbox > 5); val(41, 0);
        val(12, 2); focus(++idx, 1000, 2000, 95); clear(1280, 960); assert(nbox > 20); val(12, 0);
        clear(1280, 960); assert(nbox == 1); video(); assert(nwr == 1);
    }
    live_view(); clear(W, H); assert(nbox == 1);

    /* RAW 2.3K and 3K: a line around the part of a 16:9 picture it records. */
    if (raw) {
        static const uint32_t mode[][2] = {{0, 44}, {0x6c, 8}, {0x6e, 1}, {0x70, 2}, {0x573, 0}};
        uint8_t old[0x574]; ok(uc_mem_read(cpu, 0x02d64ec0, old, sizeof old));
        for (unsigned i = 0; i < 5; i++) put8(0x02d64ec0 + mode[i][0], (uint8_t)mode[i][1]);
        put(SH + 0x160, 0x600000); put(SH + 0x164, 0x2400400);           /* 1024 x 576 at row 96 */
        val(24, 8); clear(W, H); assert(nbox == 1);                          /* RAW 4K: nearly the whole picture, no line */
        val(24, 10); clear(W, H); assert(nbox == 5);
        put8(0x02d64f2e, 3); clear(W, H); assert(nbox == 5); put8(0x02d64f2e, 1);
        val(24, 9); uint64_t cost = clear(W, H); report("RAW 2.3K LINE", cost); assert(nbox == 5);
        int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        for (int x = 1; x < W; x++) { if (at(x, 384) == 5 && at(x - 1, 384) != 5) { if (!x0) x0 = x + 2; else x1 = x; } }
        for (int y = 1; y < H; y++) { if (at(512, y) == 5 && at(512, y - 1) != 5) { if (!y0) y0 = y + 2; else y1 = y; } }
        printf("  RAW 2.3K line: columns %d to %d, rows %d to %d of the picture\n", x0, x1, y0 - 96, y1 - 96);
        assert(abs(x0 * 3868 - 782 * 1024) <= 3868 && abs(x1 * 3868 - (782 + 2304) * 1024) <= 2 * 3868);     /* in 3868 x 2176 */
        assert(abs((y0 - 96) * 2176 - 440 * 576) <= 2176 && abs((y1 - 96) * 2176 - (440 + 1296) * 576) <= 2 * 2176);
        put8(0x02d64f2e, 2); clear(W, H); assert(nbox == 5);                 /* 24p */
        put8(0x02d64f2e, 3); clear(W, H); assert(nbox == 5);                 /* 25p */
        put8(0x02d64f2e, 4); clear(W, H); assert(nbox == 5);                 /* 29.97p */
        put8(0x02d64f2e, 5); clear(W, H); assert(nbox == 1);                 /* 50p: a stock clip */
        put8(0x02d64f2e, 0); clear(W, H); assert(nbox == 1);                 /* code 0, 20p */
        put8(0x02d64f2e, 1);
        for (unsigned i = 0; i < 5; i++) {                                   /* any other setting: no line */
            put8(0x02d64ec0 + mode[i][0], 6 + (mode[i][1] == 6) - 5 * (i == 4)); clear(W, H); assert(nbox == 1);
            put8(0x02d64ec0 + mode[i][0], (uint8_t)mode[i][1]);
        }
        put(raw, 2); clear(W, H); assert(nbox == 1); put(raw, 0);            /* the clip became a stock one */
        put8(0x02d64f81, 6); clear(W, H); assert(nbox == 1);                 /* digital stabiliser: another crop */
        put8(0x02d64f81, 5); clear(W, H); assert(nbox == 5);                 /* sensor and lens only */
        live_view(); clear(W, H); assert(nbox == 1);                         /* not a 16:9 picture */
        val(24, 0); ok(uc_mem_write(cpu, 0x02d64ec0, old, sizeof old)); clear(W, H); assert(nbox == 1);
    }
    puts("  passed");
    ok(uc_close(cpu));
    return 0;
}
