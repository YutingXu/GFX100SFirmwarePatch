/* SPDX-License-Identifier: GPL-2.0-only
 * Isolated 2.13 ARM paths. This test never sends sensor commands. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#include "task_state.h"
#include "movie_startup.h"

enum {
    STATE = 0x0337a4e0, SHADOW = 0x02feded0, SLOTS = 0x028dfc4c,
    EEPROM = 0x04000000, CTX = 0x04100000, PACKET = 0x04101000,
    SCRATCH = 0x04102000, PARAMS = 0x04103000, END = 0x04ff0000,
    WIDE = (16 << 16) | 9, TALL = (4 << 16) | 3,
    IMAGE = 0x033cf4e8, RESIZER = 0x02fe1070, JOB = RESIZER+0xb8,
    DRIVER = 0x033708e0, FACTORS = 0x032c0168, FRAMES = 0x035059b8,
    CURRENT = FRAMES+0xa000+0xaa0, SETTINGS = FRAMES+0x12000,
    MODE1 = 1, MODE2 = 2, FRAME = 3
};

static uc_engine *cpu;
static int have_correction;
#define check(expr) assert((expr) == UC_ERR_OK)

static uint32_t word(uint32_t address) {
    uint32_t value;
    check(uc_mem_read(cpu, address, &value, 4));
    return value;
}

static void store(uint32_t address, uint32_t value, unsigned len) {
    assert(len == 1 || len == 4);
    check(uc_mem_write(cpu, address, &value, len));
}

static uint32_t reg(int number) {
    uint32_t value;
    check(uc_reg_read(cpu, number, &value));
    return value;
}

static void set_reg(int number, uint32_t value) {
    check(uc_reg_write(cpu, number, &value));
}

static uint64_t address64(uint32_t p) {
    return word(p) | (uint64_t)word(p+4) << 32;
}

static uint32_t resume(uint32_t start, uint32_t stop) {
    /* Start a new translation block when a prior stop became an entry. */
    if (stop != END) check(uc_ctl_flush_tb(cpu));
    uc_err result = uc_emu_start(cpu, start, stop, 0, 200000);
    uint32_t pc = reg(UC_ARM_REG_PC);
    if (result != UC_ERR_OK || pc != stop)
        fprintf(stderr, "ARM %08x stopped at %08x (lr %08x, %s)\n",
                start, pc, reg(UC_ARM_REG_LR), uc_strerror(result));
    check(result);
    assert(pc == stop);
    return reg(UC_ARM_REG_R0);
}

static uint32_t invoke(uint32_t start, uint32_t stop, uint32_t a, uint32_t b,
                       uint32_t c, uint32_t d) {
    uint32_t sp = END - 65536, lr = END;
    check(uc_reg_write(cpu, UC_ARM_REG_SP, &sp));
    check(uc_reg_write(cpu, UC_ARM_REG_LR, &lr));
    check(uc_reg_write(cpu, UC_ARM_REG_R0, &a));
    check(uc_reg_write(cpu, UC_ARM_REG_R1, &b));
    check(uc_reg_write(cpu, UC_ARM_REG_R2, &c));
    check(uc_reg_write(cpu, UC_ARM_REG_R3, &d));
    return resume(start, stop);
}

#define call(addr,a,b,c,d) invoke(addr, END, a,b,c,d)

typedef struct {
    uint32_t x, y, h, w;
} Rect;

static Rect rectangle(uint32_t addr) {
    Rect r;
    check(uc_mem_read(cpu, addr, &r, sizeof r));
    return r;
}

static void expect_rect(Rect r, unsigned w, unsigned h, unsigned x, unsigned y) {
    assert(r.w == w && r.h == h && r.x == x && r.y == y);
}

typedef struct {
    unsigned kind, geom, aspect, secondary;
    Rect input, source, window, active, relative, path;
} Geometry;

static Geometry geometry(unsigned request) {
    Geometry g;
    assert(call(0x2398e1c, request, 0, 0, 0));
    g.kind = call(0x23991c8, request, 0, 0, 0);
    g.geom = call(0x23996b0, request, 0, 0, 0);
    call(0x23999d8, request, SCRATCH, 0, 0);
    g.aspect = word(SCRATCH);
    call(0x2398e44, request, SCRATCH, 0, 0);
    g.input = rectangle(SCRATCH);
    call(0x2399e2c, request, SCRATCH, 0, 0);
    g.source = rectangle(SCRATCH);
    call(0x239a0d0, request, SCRATCH, 0, 0);
    g.window = rectangle(SCRATCH);
    call(0x239a17c, request, 0, SCRATCH, 0);
    g.active = rectangle(SCRATCH);
    call(0x239a17c, request, 1, SCRATCH, 0);
    g.relative = rectangle(SCRATCH);
    call(0x2367dc0, request, 0, SCRATCH, 0);
    g.secondary = word(0x2d6cce4) & 255;
    g.path = rectangle(SCRATCH);
    return g;
}

/* Stock descriptor IDs 0..208. ID 209 is a sentinel in 0x02206d3c. */
static void census(void) {
    unsigned movie = 0, tall = 0, large = 0, full = 0, exact = 0, bins[6] = {0};
    unsigned native = 0, bigpath = 0;
    for (unsigned id = 0; id < 209; ++id) {
        Geometry g = geometry(id);
        if (g.kind == 3) {
            assert(g.input.w == 11776 && g.aspect == WIDE && id >= 91 && id <= 121);
            movie++;
        }
        if (g.aspect != TALL) continue;
        tall++;
        if (g.relative.w < 2880 || g.relative.h < 2160) continue;
        large++;
        full += g.input.w == 11776;
        assert(g.kind < 6);
        bins[g.kind]++;
        if (g.relative.w == 3882 && g.relative.h == 2912) {
            exact++;
            assert((id >= 1 && id <= 60) || id == 160 || id == 161);
            if (g.active.w == 3882 && g.active.h == 2912) {
                native++;
                assert(id == 161 && g.kind == 2 && g.secondary == 0);
            } else {
                assert(g.input.w == 11776 && g.input.h == 8858);
                assert(g.active.w == 11648 && g.active.h == 8736);
            }
            if (g.path.w >= 3840 && g.path.h >= 2880) {
                bigpath++;
                assert(!g.kind && (g.secondary == 23 || g.secondary == 24));
            }
        }
    }
    printf("209 requests, %u class 3 (all 11776 wide, 16:9), %u 4:3, "
           "%u 4:3 >=2880x2160 (%u 11776 wide), %u 4:3 3882x2912\n",
           movie, tall, large, full, exact);
    printf("  qualifying 4:3 by class: %u %u %u %u %u %u\n",
           bins[0], bins[1], bins[2], bins[3], bins[4], bins[5]);
    printf("  %u full-resolution inputs, %u secondary >=3840x2880, "
           "%u native 3882x2912 (161)\n", full, bigpath, native);
    assert(movie == 31 && tall == 170 && large == 62 && exact == 62);
    assert(full == 61 && bigpath == 18 && native == 1);
    assert(bins[0] == 18 && bins[1] == 42 && bins[2] == 2);
}

static Rect crop(unsigned request, unsigned aspect) {
    store(PARAMS, request, 1);
    store(PARAMS+0x18, aspect, 4);
    store(PARAMS+0x1c, 1, 1);
    call(0x239a608, PARAMS, SCRATCH, 0, 0);
    return rectangle(SCRATCH+16);
}

static Rect centered(unsigned request, unsigned aspect, unsigned sx, unsigned sy) {
    store(PARAMS+0x54, aspect, 4);
    store(PARAMS+0x60, sy, 4);
    store(PARAMS+0x64, sx, 4);
    call(0x238b4c0, SCRATCH, request, PARAMS+0x40, PARAMS+0x60);
    Rect r = rectangle(SCRATCH+8);
    printf("  stock center %u:%u via %u,%u in %ux%u => %ux%u+%u+%u\n",
           aspect >> 16, aspect & 65535, sx, sy, word(SCRATCH+4), word(SCRATCH),
           r.w, r.h, r.x, r.y);
    return r;
}

/* Stock resize queue job 0x1644. Supply a synthetic, already centered
 * two-byte raster. No conversion from sensor samples is implied. */
static void resize(unsigned request, Rect src, unsigned w, unsigned h) {
    uint32_t saved = word(IMAGE);
    store(IMAGE, request, 1);
    const uint32_t input[] = {0x10000000, 0, 0, src.w, src.w, src.h};
    const uint32_t output[] = {0x12000000, 0, 0, w, w, h};
    check(uc_mem_write(cpu, SCRATCH, input, sizeof input));
    check(uc_mem_write(cpu, SCRATCH+64, output, sizeof output));
    unsigned msg = invoke(0x2515f34, 0x25648a0, 0, SCRATCH, SCRATCH+64, 0);
    assert(msg == 0x1644 && reg(UC_ARM_REG_R2) == 0x94);
    /* Bridge only the OS message transport to a single empty stock queue. */
    unsigned char data[0x94];
    check(uc_mem_read(cpu, reg(UC_ARM_REG_R1), data, sizeof data));
    store(RESIZER+0xa8, 0, 4);
    store(RESIZER+8, msg, 4);
    check(uc_mem_write(cpu, RESIZER+20, data, sizeof data));
    assert(word(0x0285f698) == msg && word(0x0285f69c) == 0x2564654);
    unsigned init = invoke(word(0x0285f69c), 0x12905c4, 0, 0, 0, 0);
    assert(word(JOB) == input[0] && word(JOB+8) == output[0]);
    /* Skip the driver initialization, run both parameter builders and
     * stop before submitting to the device. */
    assert(reg(UC_ARM_REG_LR) == 0x238d500);
    unsigned rc = resume(0x238d500, 0x238d724);
    unsigned desc = resume(0x238d724, 0x1291324);
    assert(desc == DRIVER && word(DRIVER+0x3c) == FACTORS);
    assert(init == (request == 91 ? 1u : 2u) && rc == 0);
    assert(word(desc+8)+1 == src.w && word(desc+12)+1 == src.h);
    assert(word(desc+16) == 0 && word(desc+20) == 0);
    assert(word(desc+24)+1 == src.w && word(desc+28)+1 == src.h);
    assert(word(desc+32)+1 == w && word(desc+36)+1 == h);
    assert(word(desc+48) == 2*src.w && word(desc+52) == 2*w);
    assert(!word(FACTORS) && !word(FACTORS+4));
    assert(word(FACTORS+8) == (src.w-1)*4096/(w-1));
    assert(word(FACTORS+12) == (src.h-1)*4096/(h-1));
    assert(word(FACTORS+16) == (src.w == w ? 224u : 168u));
    printf("  resize(init=%u rc=%u) %ux%u+%u+%u span %ux%u => %ux%u "
           "strides %u,%u pre %u,%u steps %u,%u block %u\n", init, rc,
           word(DRIVER+8)+1, word(DRIVER+12)+1, word(DRIVER+16), word(DRIVER+20),
           word(DRIVER+24)+1, word(DRIVER+28)+1, word(DRIVER+32)+1,
           word(DRIVER+36)+1, word(DRIVER+48), word(DRIVER+52),
           word(FACTORS), word(FACTORS+4), word(FACTORS+8), word(FACTORS+12),
           word(FACTORS+16));
    store(IMAGE, saved, 1);
}

static void setup_geometry(unsigned request) {
    Geometry g = geometry(request);
    Rect input = g.input, window = g.window, active = g.active, relative = g.relative;
    unsigned aspect = g.aspect;
    printf("request %u geometry %u class %u aspect %u:%u input %ux%u "
           "window %ux%u+%u+%u active %ux%u+%u+%u relative %ux%u+%u+%u\n",
           request, g.geom, g.kind, aspect >> 16, aspect & 65535, input.w, input.h,
           window.w, window.h, window.x, window.y, active.w, active.h, active.x,
           active.y, relative.w, relative.h, relative.x, relative.y);
    printf("  source %ux%u+%u+%u\n", g.source.w, g.source.h, g.source.x, g.source.y);
    assert(!call(0x220809c, 0x10000000, 0, request, SCRATCH));
    assert(word(SCRATCH+16) == ((input.w+127) & ~127u) * 2);
    assert(word(SCRATCH+24) == word(SCRATCH+16) * input.h);
    printf("  frame pitch=%u bytes=%u half-axes=%u+%u,%u+%u\n",
           word(SCRATCH+16), word(SCRATCH+24), word(SCRATCH+8) & 65535,
           word(SCRATCH+8) >> 16, word(SCRATCH+12) & 65535, word(SCRATCH+12) >> 16);
    unsigned mode = call(0x2296420, 0, request, 0, 0);
    call(0x239a484, request, 0, SCRATCH, 0);
    Rect rec = rectangle(SCRATCH+4);
    printf("  recf mode=%u rectangle=%ux%u+%u+%u", mode, rec.w, rec.h, rec.x, rec.y);
    printf("  secondary table[%u]=%ux%u\n", g.secondary, g.path.w, g.path.h);
    store(CTX, request, 1);
    store(CTX+0x28, aspect, 4);
    invoke(0x2367f84, 0x23680a8, CTX, SCRATCH, 0, 0);
    uint32_t fp = reg(UC_ARM_REG_R11);
    Rect a = rectangle(fp - 0x64), b = rectangle(fp - 0x34);
    printf("  scaled %ux%u+%u+%u via %u,%u => %ux%u+%u+%u\n",
           a.w, a.h, a.x, a.y, word(fp-0x20), word(fp-0x24), b.w, b.h, b.x, b.y);
    resume(0x23680a8, END);
    Rect packed = {word(SCRATCH)&65535, word(SCRATCH+4)&65535,
                   word(SCRATCH+4)>>16, word(SCRATCH)>>16};
    printf("  packed %ux%u+%u+%u\n", packed.w, packed.h, packed.x, packed.y);
    Rect w = crop(request, WIDE), t = crop(request, TALL);
    printf("  aspect 16:9 => %ux%u+%u+%u, 4:3 => %ux%u+%u+%u\n",
           w.w,w.h,w.x,w.y,t.w,t.h,t.x,t.y);
    if (request == 91 || request == 95) {
        unsigned start = request == 91 ? 318 : 196;
        expect_rect(g.source, 3888, 2236, 16, start);
        expect_rect(window, 3887, 2208, 16, start+30);
        expect_rect(active, 3868, 2176, 26, start+46);
        expect_rect(relative, 3868, 2176, 10, 46);
        assert(mode == 4 && !memcmp(&rec, &window, sizeof rec));
        assert(g.secondary == (request == 91 ? 21u : 22u));
        expect_rect(w, 3866, 2174, 11, 47);
        expect_rect(t, 2901, 2175, 493, 46);
        expect_rect(b, 3861, 2170, 13, 49);
        expect_rect(packed, 3860, 2170, 12, 49);
    } else {
        /* Full HD is a counterexample to treating recf alone as a movie gate. */
        assert(mode == 0 && rec.w == 0 && rec.h == 0);
    }
    if (request == 161) {
        expect_rect(input, 3968, 2956, 0, 0);
        expect_rect(g.source, 3888, 2940, 1174, 16);
        expect_rect(window, 3887, 2912, 16, 44);
        expect_rect(active, 3882, 2912, 1184, 44);
        expect_rect(relative, 3882, 2912, 10, 28);
        expect_rect(t, 3881, 2910, 10, 29);
        expect_rect(w, 3880, 2182, 11, 393);
        expect_rect(packed, 1286, 965, 1306, 1001);
        assert(g.geom == 30 && g.path.w == 1288 && g.path.h == 966);
        assert(call(0x2399dd4, request, 0, 0, 0) == 1);
        assert(call(0x239aff8, request, 0, 0, 0) == 0);
        assert(call(0x2509fec, request, 0, 0, 0) == 0);
        assert(active.x+active.w > input.w && relative.x+relative.w > g.source.w);
        /* Invert the integer truncation at 0x02387074 for an isolated crop.
         * These values are test inputs, not a camera-supplied preset. */
        unsigned sx = (3840*10000 + relative.w-1) / relative.w;
        unsigned sy = (2880*10000 + relative.h-1) / relative.h;
        Rect src = centered(request, TALL, sx, sy);
        expect_rect(src, 3840, 2880, 21, 16);
        assert(relative.x+src.x+src.w <= g.source.w && relative.y+src.y+src.h <= g.source.h);
        assert(active.x+src.x+src.w > input.w);
        printf("  source-relative +%u+%u, absolute x end %u > input %u\n",
               relative.x+src.x, relative.y+src.y, active.x+src.x+src.w, input.w);
        resize(request, src, 3840, 2880);
        resize(request, src, 2880, 2160);
    }
    if (request == 91)
        resize(request, (Rect){0,0,2160,3840}, 3840, 2160);
}

static uint32_t frame_request(unsigned initial, unsigned aspect) {
    store(FRAMES+0x2c, initial, 1);
    store(FRAMES+0x101a2, aspect, 4);
    store(SETTINGS+0x58f, 1, 1);
    invoke(0x24cec28, 0x24daa98, 0, 0, 0, 0);
    assert((word(CURRENT) & 255) == initial);
    for (unsigned i = 1; i <= 3; ++i)
        assert((word(CURRENT - i*0x37c) & 255) == initial);
    assert((word(CURRENT+0x298) & 255) == initial);
    assert(word(CURRENT+0x2b0) == aspect);
    if (initial == 161)
        assert(word(STATE+0xf4) == 588);
    return resume(0x24daa98, 0x2509964);
}

static void image_request(unsigned initial, unsigned aspect) {
    /* Skip exposure operations. Inspect the argument at the ISP handoff,
     * then run the first request update, before other parameter updates. */
    invoke(0x24d58dc, 0x24d5a10, 0, 0, 0, 0);
    unsigned image = resume(0x24d5a20, 0x235e8c4);
    assert((word(image) & 255) == initial);
    assert(word(image+0x28) == aspect);
    resume(0x235e8c4, 0x2379be8);
    assert((word(IMAGE) & 255) == initial);
    unsigned group = call(0x235c33c, initial, 0, 0, 0);
    unsigned selector = call(0x235c36c, initial, 0, 0, 0);
    unsigned flags = call(0x235c39c, initial, 0, 0, 0);
    if (initial == 161)
        assert(group == 7 && selector == 22 && flags == 0x80);
    else
        assert(group == 1 && selector == 15 && flags == 0x100);
    Rect r = crop(initial, aspect);
    printf("  frame %u ISP %u aspect %u:%u subgroup=%u selector=%u flags=0x%x "
           "aspect crop %ux%u+%u+%u\n", word(CURRENT)&255, word(IMAGE)&255,
           aspect>>16, aspect&65535, group, selector, flags, r.w, r.h, r.x, r.y);
}

static void dispatch(unsigned initial, unsigned final, unsigned aspect, unsigned route) {
    store(STATE+2, 91, 1);
    store(IMAGE, 91, 1);
    store(IMAGE+0x28, WIDE, 4);
    store(PACKET+9, initial, 1);
    unsigned transition = call(0x24feb3c, 1, initial, 0, 0);
    assert(transition == (initial == 161));
    unsigned packet = route == FRAME ? frame_request(initial, aspect) :
                      invoke(0x24f2268, 0x2509964, route, PACKET, CTX, 0);
    assert((word(packet + 9) & 255) == initial);
    unsigned caller = reg(UC_ARM_REG_LR);
    assert(caller == (route != MODE2 ? 0x250a950u : 0x24feeacu));
    unsigned cached = reg(route != MODE2 ? UC_ARM_REG_R8 : UC_ARM_REG_R5);
    assert(cached == (route == MODE2 ? 3-transition : transition));
    /* Model the previous build's byte write at this instruction only. */
    store(packet+9, final, 1);
    uc_context *saved;
    check(uc_context_alloc(cpu, &saved));
    check(uc_context_save(cpu, saved));
    assert(resume(0x2509964, 0x2509984) == final);
    /* Skip physical timing, run the stock shadow copy and stop before gain I/O.
     * Restore the caller registers while keeping the guest memory writes. */
    resume(0x2509988, 0x24fce5c);
    assert((word(STATE+2) & 255) == final);
    check(uc_context_restore(cpu, saved));
    check(uc_context_free(saved));
    unsigned decision;
    if (route != MODE2) {
        resume(caller, 0x2509e50);
        decision = word(STATE) & 255;
    } else {
        decision = resume(caller, 0x24feeb8);
    }
    assert(decision == (route == MODE2 ? 6 : 3-transition));
    unsigned slot = call(0x25097c0, final, 0, 0, 0) / 510;
    assert(slot == (final == 161 ? 8u : 5u));
    for (unsigned i = 0; i < 255; ++i) {
        uint32_t offset = i * 8;
        assert(word(SHADOW + offset) == word(SLOTS + 2040*slot + offset));
    }
    /* Reconstruct the two little-endian words in slot registers 6..9. */
    unsigned first = word(SHADOW+0x2c) | (word(SHADOW+0x34) << 8);
    unsigned lines = word(SHADOW+0x3c) | (word(SHADOW+0x44) << 8);
    assert(first == (final == 161 ? 83u : 1143u));
    assert(lines == (final == 161 ? 2912u : 2208u));
    printf("%s previous 91 request %u -> %u transition=%u cached=%u decision=%u "
           "S%02u words=%u,%u\n", route == FRAME ? "frame" :
           (route == MODE1 ? "mode1" : "mode2"), initial, final, transition, cached,
           decision, slot, first, lines);
    if (route == FRAME) image_request(initial, aspect);
}

/* Independent stock movie path. Allocator objects and the queue context
 * live in guest scratch RAM. Physical addresses are never dereferenced. */
enum {
    REC = 0x04200000, INFO = 0x04220000, MESSAGE = 0x04240000,
    POOL = 0x04250000, RINGS = 0x04260000, WORK = 0x04270000,
    RAW = REC+0x38, PICTURE = REC+0x128, PROC = REC+0x7888,
    OUTPUT = REC+0x7908, META = REC+0xc388, SCALE = META+0xa8,
    RESZ = META+0xe8, FRAME_FP = END-65536,
    POOL_MODE = 0x02fecd64, ROW4 = 0x02736aa8,
    UHD_WIDTH = 0x175a530 + 4*(8*8+2), UHD_HEIGHT = UHD_WIDTH+0x300
};

#include "recorder_slots.h"

static void live_view_control(void) {
    /* Both request-127 snapshots have these words in the ISP image and
     * pending request. Only the fields used by 0x02367f84 are supplied. */
    const uint32_t params[] = {7, 16, 8, 0, 0, (3u << 16) | 2};
    store(IMAGE, 127, 1);
    store(IMAGE+0x28, params[5], 4);
    const uint32_t blank[5] = {0};
    check(uc_mem_write(cpu, IMAGE+0x14, blank, sizeof blank));
    call(0x2367f84, IMAGE, SCRATCH, 0, 0);
    assert(word(SCRATCH) == 0x05060004 && word(SCRATCH+4) == 0x035a0047);
    check(uc_mem_write(cpu, IMAGE+0x14, params, sizeof params));
    call(0x2367f84, IMAGE, SCRATCH, 0, 0);
    assert(word(SCRATCH) == 0x04fe0008 && word(SCRATCH+4) == 0x03550049);
    printf("control 127 3:2 zero fields 1286x858+4+71, "
           "observed fields 1278x853+8+73\n");
    const uint32_t uhd[] = {2, 16, 8, 0, 0, WIDE};
    store(IMAGE, 91, 1);
    check(uc_mem_write(cpu, IMAGE+0x14, uhd, sizeof uhd));
    call(0x2367f84, IMAGE, SCRATCH, 0, 0);
    assert(word(SCRATCH) == (3852u << 16 | 16) && word(SCRATCH+4) == (2166u << 16 | 51));
    printf("control 91 16:9 observed fields %ux%u+%u+%u\n", word(SCRATCH)>>16,
           word(SCRATCH+4)>>16, word(SCRATCH)&65535, word(SCRATCH+4)&65535);
    store(IMAGE+0x28, 0x110009, 4);
    call(0x2367f84, IMAGE, SCRATCH, 0, 0);
    assert(word(SCRATCH) == (3852u << 16 | 16) && word(SCRATCH+4) == (2039u << 16 | 114));
    puts("control 91 17:9 observed fields 3852x2039+16+114");
    store(IMAGE+0x28, WIDE, 4);
}

/* Seed only the empty ring state. The stock allocator at 0x022941cc
 * chooses, maps and copies its 48-byte descriptors from the directory. */
static void allocate(unsigned type, unsigned count, unsigned dst,
                     unsigned pitch, unsigned capacity) {
    unsigned ring = RINGS+64*type;
    unsigned dir = 0x02734da0+8*(33*(word(POOL_MODE)&255)+type);
    assert(word(dir) == count);
    store(0x02d88a6c+4*type, ring, 4);
    store(ring+8, 0, 4);
    store(ring+12, 0, 4);
    store(ring+16, count, 4);
    for (unsigned n = 0; n < count; n++) {
        unsigned row = word(dir+4)+48*n;
        assert(word(row+0x18) == capacity && word(row+0x1c) == pitch);
    }
    assert(call(0x22941cc, type, 0, dst-8, 0) == 1);
    assert((word(dst-8)&65535) == 1 && word(dst+0x30) == 1);
    assert(address64(dst+8) == address64(word(dir+4)+8));
    assert(word(dst+0x18) == capacity && word(dst+0x1c) == pitch);
}

static void recorder_pools(void) {
    /* Finish on mode 3 so the replay uses the captured processing list. */
    for (unsigned mode = 8; mode >= 3; mode--) {
        store(POOL_MODE, mode, 1);
        allocate(25, 10, WORK+8, 8192, 0x12de000);
        allocate(27, 8, PROC, 18432, 0x4968000);
        allocate(28, 22, OUTPUT, 11008, 0x16ad000);
    }
    assert(word(WORK+8+0x24) == 2240);
    assert(word(PROC+0x24) == 4176 && word(OUTPUT+0x24) == 2160);
    for (unsigned mode = 4; mode <= 7; ++mode) {
        unsigned p = call(0x2295d1c, mode, 0, 0, 0);
        assert(p == ROW4 + (mode-4)*0x120);
        assert(word(p+0x28) == 3887 && word(p+0x2c) == 2208);
        assert(word(p+0x100) == 3868 && word(p+0x104) == 2176);
        assert(word(p+0x108) == 20 && word(p+0x110) == 32);
    }
    puts("movie pools 3..8 pitch x capacity in full rows "
         "raw 8192x2415 processing 18432x4176 output 11008x2160");
}

/* 0x0232c6c8 uses a separate flag to choose 91 or 95. Inspect the
 * argument, then let the stock code build all ten entries in each list. */
static void recorder_addresses(unsigned request) {
    store(0x01b1e286, request == 95, 1);
    assert(invoke(0x232c6c8, 0x22964c4, POOL, 0, 0, 0) == request);
    resume(0x22964c4, 0x232c71c);
    unsigned raw = reg(UC_ARM_REG_R11)-0x94;
    assert(word(raw+16) == 8192);
    assert(word(raw+8) == (request == 91 ? 0x03a204fe : 0x03df04c1));
    assert(word(raw+12) == 0x07970797);
    printf("recorder %u initial pool axes %08x/%08x\n", request, word(raw+8), word(raw+12));
    resume(0x232c71c, END);
    assert(word(POOL+0x400) == 10);
    for (unsigned i = 0; i < 10; ++i) {
        uint64_t base = address64(0x027445b8+8*i);
        unsigned entry = POOL+16*i;
        assert(address64(entry) == base+0x84080);
        assert(word(entry+8) == 0x12de000-0x84080);
        assert(address64(entry+0x200) == address64(0x02744568+8*i));
        assert(word(entry+0x208) == 0xa10000);
        if (i < 8) assert(address64(0x027445b8+8*(i+2)) == base+0x12de000);
    }
    assert(address64(POOL) == address64(WORK+8+8)+0x84080);
    assert(2208*8192 <= word(POOL+8) && 2912*8192 > word(POOL+8));
    printf("recorder %u 10 raw slots, start +0x84080, %u bytes available, "
           "2912 rows exceed by %u bytes\n", request, word(POOL+8),
           2912*8192-word(POOL+8));
}

static uc_context *save_regs(void) {
    uc_context *saved;
    check(uc_context_alloc(cpu, &saved));
    check(uc_context_save(cpu, saved));
    return saved;
}

static void restore_regs(uc_context *saved) {
    check(uc_context_restore(cpu, saved));
    check(uc_context_free(saved));
}

static void recorder_input(unsigned request, int private_row) {
    /* Recreate the 0x126e raw notification from the stock slot and pitch.
     * INFO+0xbc is passed on the stack. Its byte +0x21 is the request. */
    store(MESSAGE, 0x126e, 4);
    store(MESSAGE+16, INFO, 4);
    store(INFO+8, word(POOL), 4);
    store(INFO+12, word(POOL+4), 4);
    store(INFO+0x18, word(WORK+8+0x1c), 4);
    store(INFO+0xdd, request, 1);
    invoke(0x232df88, 0x2313d20, REC, MESSAGE, 0, 0);
    uc_context *saved = save_regs();
    /* The native 0x022950B8 containment lookup and 0x02313880 PA to VA
     * translation precede this point. Its stack copy has both addresses. */
    unsigned frame = reg(UC_ARM_REG_R11)-0x54;
    assert(address64(frame+8) == address64(POOL));
    assert(address64(frame+0x10) == address64(WORK+8+0x10));
    assert(word(frame+4) == word(WORK+8+4));
    resume(0x2313d20, 0x2313d44);
    assert(word(reg(UC_ARM_REG_R11)+8) == INFO+0xbc);
    /* Skip unrelated exposure and calibration fields. */
    set_reg(UC_ARM_REG_R6, REC+0x4000);
    if (request == 161 && !private_row) {
        unsigned error = resume(0x2314f24, 0x22964b8);
        assert(error == 0x027372d0 && reg(UC_ARM_REG_R1) == 0);
        assert(word(REC+0x4020) == 161);
        puts("recorder 161 reaches recfGetCmosMode error before a row is selected");
        restore_regs(saved);
        return;
    }
    if (private_row) {
        /* Only the row selector sees a movie alias. Leave the notice, the
         * geometry request and the correction-case selector at 161. */
        resume(0x2314f24, 0x2314f40);
        assert(reg(UC_ARM_REG_R1) == 161);
        set_reg(UC_ARM_REG_R1, linked_active ? route.row_request : 91);
        assert(resume(0x2314f40, 0x22967bc) == 0x027372e4);
        assert(word(REC+0x4020) == 161 && word(REC+0xe90) == 161);
        resume(0x22967bc, 0x2314f64); /* stock fallback after stubbed logging */
        assert(word(REC+0xe94) == 5);
        puts("guest row selection only: 161 still fails recfGetCorrectCaseFmS, fallback 5");
    } else {
        resume(0x2314f24, 0x2314f64);
    }
    assert(word(REC+0xe8c) == 4 && word(REC+0xe90) == request);
    restore_regs(saved);
    resume(0x232e104, 0x232e170);
    assert(address64(reg(UC_ARM_REG_R11)-0x4c) == address64(WORK+8+8));
    resume(0x232e170, 0x232e1a0);
    assert(address64(RAW+8) == address64(POOL));
    unsigned pitch = word(WORK+8+0x1c);
    assert(word(RAW+0x1c) == pitch && word(RAW+0x20) == 3887*2);
    unsigned lines = word(ROW4+0x2c);
    assert(word(RAW+0x24) == lines && word(RAW+0x18) == pitch*lines);
    assert(word(REC+0x830) == word(ROW4+0x10) && word(REC+0x834) == word(ROW4+0x14));
    printf("message 0x126e request %u row 4 raw 3887x%u pitch %u active %ux%u\n",
           request, lines, pitch, word(REC+0x830), word(REC+0x834));
}

/* Check the separate fixed UHD branch with a disjoint synthetic destination.
 * Skip the ISP calculation and the hardware completion at 0x0229c2b8. */
static void direct_uhd(void) {
    const unsigned dst = WORK+0x100, base = 0x14100000;
    store(dst+8, base, 4);
    store(dst+0x1c, 8192, 4);
    store(dst+0x28, 0x20001, 4);
    store(REC+0xcda, 5, 1);
    store(FRAME_FP, 0, 4);
    store(FRAME_FP+4, 0, 4);
    store(FRAME_FP+8, 1, 4);
    invoke(0x229be90, 0x229c0e8, REC, RAW, dst, 0);
    set_reg(UC_ARM_REG_R0, 1);
    resume(0x229c2bc, END);
    assert(word(dst+0x20) == 2*3840 && word(dst+0x24) == 2160);
    assert(address64(dst+8) == base+24*8192+24*2);
    puts("direct branch 0x0229c324 UHD 3840x2160+24+24, pitch 8192");
}

static void movie_task(void) {
    set_reg(UC_ARM_REG_R9, REC);
    set_reg(UC_ARM_REG_R10, MESSAGE);
    set_reg(UC_ARM_REG_R11, FRAME_FP);
    set_reg(UC_ARM_REG_SP, FRAME_FP-0x140);
    resume(0x23386a0, 0x23386ac);
    assert(word(FRAME_FP-0xfc) == 0x80802);
}

static uint32_t movie_handler(unsigned index, unsigned event, unsigned address) {
    assert((word(0x02746bd8+2*index)&65535) == event);
    unsigned handler = word(0x023387c0+4*index);
    assert(handler == address);
    return handler;
}

/* First slot of the 0x129e RECC path. Intercept the ISP and processing
 * device calls and bridge completion, preserving the real descriptor math. */
static void process_frame(unsigned lines) {
    store(REC+0xcda, 1, 1);
    store(REC+0x1b34, WORK+0x1000, 4);
    store(WORK+0x1000+0x2af8, WORK+0x4000, 4);
    unsigned format = call(0x12d9bd4, 1, 1, 0, 0);
    assert(format == 0x80802);
    store(PROC+0x28, format, 4);
    store(OUTPUT+0x28, format, 4);
    store(MESSAGE+12, 0, 4);
    movie_task();
    resume(movie_handler(8, 0x129e, 0x2338e64), 0x2338e90);
    resume(0x2338ebc, 0x229c8ac);
    assert(address64(0x02a1d1e0+8) == address64(RAW+8));
    assert(word(0x02a1d1e0+0x24) == lines);
    assert(word(reg(UC_ARM_REG_R11)-0x3c) == word(RAW+0x1c));
    assert((word(reg(UC_ARM_REG_R11)-0x4c)&255) == word(REC+0xe94));
    /* Probe the correction selector and the first two calibration offsets.
     * Only a verified capture can supply the enable and coordinate values. */
    uc_context *correction = save_regs();
    unsigned request = word(REC+0xe90), kind = word(REC+0xe94);
    assert((request == 161 && kind == 5) || (request == 91 && kind == 12) ||
           (request == 95 && kind == 13));
    unsigned bits = resume(0x229c8ac, 0x229c8b0);
    assert(bits == (request == 161 ? 14u : 12u));
    unsigned first = resume(0x229c8b0, 0x21d3ee8);
    unsigned second = resume(0x21d3ee8, 0x21d3f14);
    assert(first == (request == 161 ? 0x25f42u : 0x25fe8u) && second == first+2);
    assert(resume(0x21d3f14, 0x21ddb40) == 0x25f40);
    printf("correction request %u case %u value %u mirror +%x/+%x",
           request, kind, bits, first, second);
    if (have_correction) {
        assert(resume(0x21ddb40, 0x21ddb44) == 1);
        unsigned accepted = resume(0x21ddb44, 0x21d3f24);
        assert(accepted == (request != 161));
        printf(", playback enable 1, coordinate check %u\n", accepted);
    } else {
        puts(", enable unknown");
    }
    /* Unwind only the diagnostic probe, then resume at the device boundary. */
    restore_regs(correction);
    resume(0x229c71c, 0x229c95c);
    set_reg(UC_ARM_REG_R0, 1);
    resume(0x229c960, 0x2338fa8);
    assert(address64(PICTURE+8) == address64(PROC+8));
    assert(word(PICTURE+0x1c) == 18432 && word(PICTURE+0x20) == 3888*2);
    assert(word(PICTURE+0x24) == lines && word(PICTURE+0x28) == 0x04080802);
    assert(word(PICTURE+0x1c)*lines <= word(PICTURE+0x18));
    printf("message 0x129e ARM descriptor 3888x%u pitch 18432, correction case %u\n",
           lines, word(REC+0xe94));
}

/* Optional offline export. The source argument lives on the guest stack
 * and must be sampled before the driver and queue reuse that stack. */
static FILE *resize_export;
static ProGateOutput allocations[4][2];
static unsigned resize_slot, resize_startup;

static void export_words(const char *name, const uint32_t *p, size_t count) {
    fprintf(resize_export, ",\"%s\":[", name);
    for (size_t i = 0; i < count; ++i) fprintf(resize_export, "%s%u", i ? "," : "", p[i]);
    fputc(']', resize_export);
}

static void export_memory(const char *name, uint32_t address, size_t count) {
    uint32_t words[20];
    assert(count <= sizeof words / sizeof *words);
    check(uc_mem_read(cpu, address, words, 4*count));
    export_words(name, words, count);
}

/* Reproduce the old output-only override by changing only the guest's
 * width/height lookup cells. For the tall-input experiment, start at the
 * YC boundary, with a hypothetical valid 2912-line frame. The crop is in
 * half-pixel units relative to the static window, never raw coordinates. */
enum { STOCK_YC, TEST_YC, GENERATED_YC, GENERATED_CONTROL, GENERATED_ACTIVE };
static void movie_resize(unsigned w, unsigned h, unsigned source, int wrong_input) {
    int active = source == GENERATED_ACTIVE;
    int generated = source == GENERATED_YC || source == GENERATED_CONTROL || active;
    int tall = source == TEST_YC || source == GENERATED_YC || active;
    int dci = w == 4096;
    assert(((word(REC+0x8da)&255) == 7) == dci);
    unsigned char saved_row[24], saved_output[48];
    check(uc_mem_read(cpu, ROW4+0x100, saved_row, sizeof saved_row));
    check(uc_mem_read(cpu, OUTPUT, saved_output, sizeof saved_output));
    unsigned capacity = word(OUTPUT+0x18);
    assert(word(UHD_WIDTH) == 3840 && word(UHD_HEIGHT) == 2160);
    /* Only the isolated control runs supply dimensions to the table.
     * Linked jobs get both values from the normal firmware dispatch. */
    if (!dci && !linked_active) {
        store(UHD_WIDTH, w, 4);
        store(UHD_HEIGHT, h, 4);
    }
    if (source == TEST_YC) {
        /* Static request 161 window and active origins from geometry 30.
         * The dynamic x result from 0x0239a17c still disagrees. */
        const unsigned geometry30 = 0x0275b60c+30*58;
        unsigned x = (word(geometry30+28)&65535) - (word(geometry30+20)&65535) + 21;
        unsigned y = (word(geometry30+30)&65535) - (word(geometry30+22)&65535) + 16;
        assert(x == 24 && y == 16);
        store(ROW4+0x100, 3840, 4);
        store(ROW4+0x104, 2880, 4);
        store(ROW4+0x108, 2*x, 4);
        store(ROW4+0x110, 2*y, 4);
    }
    unsigned lines = tall && !wrong_input ? 2912 : 2208;
    if (!generated) {
        unsigned char yc[48];
        check(uc_mem_read(cpu, PROC, yc, sizeof yc));
        check(uc_mem_write(cpu, PICTURE, yc, sizeof yc));
        store(PICTURE+0x24, lines, 4);
    } else {
        assert(word(PICTURE+0x24) == lines && address64(PICTURE+8) == address64(PROC+8));
        assert(word(PICTURE+0x20) == 3888*2 && word(PICTURE+0x28) == 0x04080802);
    }
    assert(word(PICTURE+0x1c)*lines <= word(PICTURE+0x18));
    movie_task();
    /* 0x129f calculates metadata. The allocator was run above. */
    resume(movie_handler(9, 0x129f, 0x2339044), 0x2339080);
    if (source == GENERATED_CONTROL && !dci && word(REC+0x878) == 3860) {
        /* The presence of 4:3 metadata alone does not make the crop fit.
         * Replay just this alternative in the stock 2208-line context. */
        assert(!(word(REC+0x8d8)&255));
        assert(word(REC+0x868) == 3868 && word(REC+0x86c) == 2901);
        assert(word(REC+0x87c) == 2895);
        uc_context *saved = save_regs();
        store(REC+0x8d8, 4, 1);
        resume(0x2339094, 0x229f61c);
        unsigned crop = reg(UC_ARM_REG_R11)-0x34;
        assert(word(crop) == 20 && word(crop+4) == 32);
        assert(word(crop+8) == 3868 && word(crop+12) == 2176);
        puts("4:3 metadata ignored at +8cc=0x2c +8d9=8 even with +8d8=4");
        restore_regs(saved);
        saved = save_regs();
        store(REC+0x8cc, 0, 1);
        resume(0x2339094, 0x229f61c);
        assert(word(crop) == 28 && word(crop+4) == 38);
        assert(word(crop+8) == 3860 && word(crop+12) == 2895);
        assert(resume(0x229f61c, 0x229e6bc) == 0x02737380);
        puts("guest +8cc=0 +8d8=4 selects 3860x2895+14+19 on 2208 lines -> RSZ_RANGE_ERROR");
        store(REC+0x8cc, 0x2c, 1);
        store(REC+0x8d8, 0, 1);
        restore_regs(saved);
    }
    if (wrong_input) {
        assert(resume(0x2339094, 0x229e6bc) == 0x02737380);
        puts("3840x2880 crop on original 2208-line source reaches RSZ_RANGE_ERROR");
        goto restore;
    }
    assert(resume(0x2339094, 0x229f6a0) == 1);
    resume(0x229f6a0, 0x23391c4);
    unsigned width = active ? 3882 : tall ? 3840 : 3868;
    unsigned height = active ? 2912 : tall ? 2880 : dci ? 2040 : 2176;
    unsigned dx = word(SCALE+8), dy = word(SCALE+12);
    assert(dx == (width-1)*4096/(w-1) && dy == (height-1)*4096/(h-1));
    assert(word(OUTPUT+0x20) == w*2 && word(OUTPUT+0x24) == h);
    assert(word(OUTPUT+0x18) == h*11008);
    if (capacity == 11008u*2880) {
        assert(generated && tall && h == 2880 && word(OUTPUT+0x18) == capacity);
    } else {
        assert(capacity == 11008u*2160);
        assert((word(OUTPUT+0x18) > capacity) == (h > 2160));
    }
    /* 0x12a0 calls the native movie resizer with the saved metadata. */
    resume(movie_handler(10, 0x12a0, 0x2339228), 0x2339248);
    resume(0x233924c, 0x23392a4);
    resume(0x23392fc, 0x22b7fd8);
    unsigned src = reg(UC_ARM_REG_R2);
    assert(address64(src+8) == address64(PROC+8));
    assert(word(src+0x30) == (active ? 6u : tall ? 48u : 20u));
    assert(word(src+0x34) == (active ? 0u : dci ? 168u : 32u));
    assert(word(src+0x38) == width && word(src+0x3c) == height);
    assert(reg(UC_ARM_REG_R3) == OUTPUT && word(reg(UC_ARM_REG_SP)) == RESZ);
    uint32_t src_words[16];
    int exporting = resize_export && generated && tall;
    if (exporting) check(uc_mem_read(cpu, src, src_words, sizeof src_words));
    uc_context *saved = save_regs();
    resume(0x22b7fd8, 0x128f474);
    set_reg(UC_ARM_REG_R0, 0);
    assert(resume(0x22b8040, 0x12904f8) == RESZ);
    assert(word(RESZ) == 3 && word(RESZ+4) == 3 && word(RESZ+0x48) == SCALE);
    assert(word(RESZ+0x10)+1 == 3888 && word(RESZ+0x14)+1 == lines);
    assert(word(RESZ+0x28)+1 == w && word(RESZ+0x2c)+1 == h);
    assert(word(RESZ+0x38) == 2*18432 && word(RESZ+0x3c) == 2*11008);
    uint32_t driver_words[20], scale_words[16];
    if (exporting) {
        check(uc_mem_read(cpu, RESZ, driver_words, sizeof driver_words));
        check(uc_mem_read(cpu, SCALE, scale_words, sizeof scale_words));
    }
    restore_regs(saved);
    printf("movie %s %ux%u => %ux%u Q12 %u,%u, slot %u/%u",
           generated ? "ARM-generated YC" : tall ? "synthetic tall YC" : "stock YC",
           width, height, w, h,
           dx, dy, word(OUTPUT+0x18), capacity);
    /* No simulated success or encoder handoff for an over-capacity job. */
    if (word(OUTPUT+0x18) > capacity) {
        puts(" overflow");
        goto restore;
    }
    set_reg(UC_ARM_REG_R0, 1);
    resume(0x229fcc0, 0x2339360);
    assert(address64(PICTURE+8) == address64(OUTPUT+8));
    /* Dispatch one 0x12ac message. 0x023386a0 supplies the format check. */
    resume(movie_handler(18, 0x12ac, 0x2339cc4), 0x2339cd4);
    unsigned arg = resume(0x2339cd8, 0x1202154);
    assert(word(arg) == REC && address64(arg+8) == address64(OUTPUT+8));
    if (exporting) {
        fprintf(resize_export, "{\"version\":1,\"startup\":%u,\"mode\":%u,\"slot\":%u,"
                "\"request\":%u,\"capacity\":%u,\"scale_address\":%u",
                resize_startup, word(POOL_MODE)&255, resize_slot, word(REC+0xe90), capacity, SCALE);
        export_memory("raw", RAW, 12);
        export_memory("crop", ROW4+0x100, 6);
        export_words("source", src_words, 16);
        export_words("scale", scale_words, 16);
        export_words("driver", driver_words, 20);
        export_memory("output", OUTPUT, 12);
        export_memory("queue", arg, 4);
        assert(fputs("}\n", resize_export) >= 0);
    }
    printf(" MVE address 0x%llx\n", (unsigned long long)address64(arg+8));
restore:
    if (!linked_active) {
        store(UHD_WIDTH, 3840, 4);
        store(UHD_HEIGHT, 2160, 4);
    }
    check(uc_mem_write(cpu, OUTPUT, saved_output, sizeof saved_output));
    check(uc_mem_write(cpu, ROW4+0x100, saved_row, sizeof saved_row));
}

/* Construct a private candidate from the stock geometry records. Each
 * 24-byte field set contains width, height, left, right, top and bottom.
 * Keep the UHD storage envelope around the new static window. This is
 * hypothetical storage in Unicorn, independent of the physical rings. */
static void recorder_geometry(unsigned geometry, unsigned pitch) {
    uint16_t g[29];
    check(uc_mem_read(cpu, 0x0275b60c + 58*geometry, g, sizeof g));
    unsigned w = g[12], h = g[13], aw = g[16], ah = g[17];
    unsigned x = g[14] - g[10], y = g[15] - g[11];
    assert(w == 3887 && x+aw <= w && y+ah <= h);
    uint32_t active[6] = {aw, ah, 0, 0, 0, 0};
    uint32_t field[6] = {w, h, x, w-x-aw, y, h-y-ah};
    assert(pitch/2 >= w+64);
    uint32_t envelope[6] = {pitch/2, h+132, x+64, pitch/2-aw-x-64, y+66, h-ah-y+66};
    check(uc_mem_write(cpu, ROW4+0x10, active, sizeof active));
    for (unsigned i = 0; i < 4; i++)
        check(uc_mem_write(cpu, ROW4+0x28+24*i, field, sizeof field));
    check(uc_mem_write(cpu, ROW4+0x88, envelope, sizeof envelope));
    check(uc_mem_write(cpu, ROW4+0xb8, field, sizeof field));
    Rect center = {0,0,ah,aw};
    if (geometry == 30) {
        center = centered(161, TALL, (3840*10000+aw-1)/aw, (2880*10000+ah-1)/ah);
        expect_rect(center, 3840, 2880, 21, 16);
    }
    unsigned width = center.w, height = center.h;
    unsigned left = x+center.x, top = y+center.y;
    uint32_t crop[6] = {width, height, left*2, (w-left-width)*2, top*2, (h-top-height)*2};
    check(uc_mem_write(cpu, ROW4+0x100, crop, sizeof crop));
}

static void trace_row(uc_engine *engine, uc_mem_type type, uint64_t address,
                      int size, int64_t value, void *opaque) {
    (void)engine;
    (void)type;
    (void)value;
    uint8_t *used = opaque;
    assert(address >= ROW4 && address+size <= ROW4+0x120);
    for (int i = 0; i < size; ++i) used[(address-ROW4+i)/4] = 1;
}

static void geometry_gate(uc_engine *engine, uint64_t address, uint32_t size, void *opaque) {
    (void)engine;
    assert(address == 0x239a3ac && size == 4);
    if (reg(UC_ARM_REG_R5) != (linked_active ? route.request : 161u)) return;
    assert(reg(UC_ARM_REG_R3) == (linked_active ? route.geometry_id : 30u));
    ++*(unsigned *)opaque;
    set_reg(UC_ARM_REG_PC, 0x239a3b0); /* guest-only fallthrough for geometry 30 */
}

/* The active RAW offset changes the column parity. Run the stock helper
 * before applying the additional active-relative crop in the guest. */
static void recorder_phase(unsigned request) {
    enum { OFFSET = WORK+0xb00, PHASE = OFFSET+8, DST = OFFSET+0x40 };
    store(FRAME_FP, OFFSET, 4);
    call(0x2297034, REC, RAW, DST, PHASE);
    unsigned x = word(OFFSET), y = word(OFFSET+4);
    int full_field = request == 161 && word(ROW4+0x100) == 3882;
    unsigned dx = request == 161 && !full_field ? 21 : 0;
    unsigned dy = request == 161 && !full_field ? 16 : 0;
    assert(x == (request == 161 ? 3u : 10u) && y == (request == 161 ? 0u : 16u));
    assert(word(REC+0x8a0) == 1 && !word(REC+0x8a4));
    assert(word(PHASE) == ((1+x)&1) && word(PHASE+4) == (y&1));
    unsigned parity = (word(PHASE)+dx)&1;
    assert(parity == (unsigned)!full_field && !((word(PHASE+4)+dy)&1));
    assert(word(ROW4+0x108) == 2*(x+dx) && word(ROW4+0x110) == 2*(y+dy));
    printf("recorder %u active offset %u,%u phase 1,0 -> %u,%u, "
           "crop offset %u,%u parity %u,0\n", request, x, y,
           word(PHASE), word(PHASE+4), x+dx, y+dy, parity);
}

static void recorder_pointer(unsigned dst, uint64_t base) {
    store(dst, (uint32_t)base, 4);
    store(dst+4, base>>32, 4);
    invoke(0x22964c4, 0x22964f8, linked_active ? route.request : 161, dst, 0, 0);
    assert(reg(UC_ARM_REG_R1) == 161);
    set_reg(UC_ARM_REG_R1, linked_active ? route.row_request : 91);
    resume(0x22964f8, END);
}

/* Type 28 is a separate ring. Repartition only the original contiguous
 * extent in this private guest. Keep the high address bits on mode 3.
 * The authoritative allocation is recorded before the resize code mutates
 * the output descriptor's byte count. */
static void tall_output(unsigned dir, unsigned original, const ProGatePlan *plan) {
    enum { TABLE = WORK+0x6000, COUNT = 16, STRIDE = 11008*2880,
           STOCK = 11008*2160, EXTENT = STOCK*22 };
    uint32_t d[12];
    uint64_t base = address64(original+8);
    assert(word(dir) == 22 && word(dir+4) == original);
    for (unsigned i = 0; i < 22; ++i) {
        uint32_t row = original+48*i;
        assert(address64(row+8) == base+i*STOCK);
        assert(address64(row+16) == address64(row+8));
        assert(word(row+4) == word(row+8) && word(row+24) == STOCK);
        assert(word(row+28) == 11008 && word(row+32) == 8192 && word(row+36) == 2160);
    }
    assert(EXTENT / STRIDE == COUNT && EXTENT % STRIDE == 15851520);
    for (unsigned i = 0; i < COUNT; ++i) {
        uint64_t start = base + i*STRIDE;
        assert(!(start & 4095) && start+STRIDE <= base+EXTENT);
        check(uc_mem_read(cpu, original+i*48, d, sizeof d));
        d[1] = d[2] = d[4] = (uint32_t)start;
        d[3] = d[5] = start>>32;
        d[6] = STRIDE;
        d[9] = 2880;
        if (plan) assert(plan->output_count == COUNT && !memcmp(plan->output[i],d,sizeof d));
        check(uc_mem_write(cpu, TABLE+i*48, plan ? plan->output[i] : d, sizeof d));
    }
    store(dir, COUNT, 4);
    store(dir+4, TABLE, 4);
    allocate(28, COUNT, OUTPUT, 11008, STRIDE);
    /* Probe both boundaries of all 16 descriptors via stock PA lookup. */
    for (unsigned i = 0; i < COUNT; ++i) {
        uint64_t start = base+i*STRIDE, last = start+STRIDE-1;
        assert(call(0x22950b8, (uint32_t)start, start>>32, 28, 0) == TABLE+48*i);
        assert(call(0x22950b8, (uint32_t)last, last>>32, 28, 0) == TABLE+48*i);
    }
    uint64_t end = base+COUNT*STRIDE;
    assert(!call(0x22950b8, (uint32_t)end, end>>32, 28, 0));
    assert(address64(OUTPUT+8) == base && word(OUTPUT+36) == 2880);
    printf("guest type28 mode %u base 0x%llx 22 -> 16 slots, each %u, unused %u\n",
           word(POOL_MODE)&255, (unsigned long long)base, STRIDE, EXTENT % STRIDE);
}

static void recorder_candidate(int source_pitch, unsigned mode, int full, unsigned index,
                               const MovieStartup *startup) {
    enum { BASE = 0x06000000, TABLE = WORK+0x7000,
           ADDR = WORK+0x900,
           SELECTOR = 0x028de98c+12*161+4 };
    assert(mode == 3 || mode == 6);
    assert(!full || source_pitch);
    assert(!startup || source_pitch);
    int full_field = startup && startup->geometry[0x100/4] == 3882;
    const uint32_t directory = 0x2734da0 + 8*(33*mode + 25);
    const uint32_t output_dir = directory + 3*8, output_list = word(output_dir+4);
    store(POOL_MODE, mode, 1);
    const ProGatePlan *plan = startup ? linked_plan(mode, full_field, full ? 1 : 2) : NULL;
    prepare_linked_job(plan);
    allocate(25, 10, WORK+8, 8192, 0x12de000);
    allocate(27, 8, PROC, 18432, 0x4968000);
    allocate(28, 22, OUTPUT, 11008, 0x16ad000);
    recorder_addresses(91);
    /* Deliver both allocations before choosing a sensor input. */
    if (plan) {
        assert(!memcmp(plan->geometry, startup->geometry, sizeof plan->geometry));
        assert(!memcmp(plan->raw, startup->slots, sizeof plan->raw));
        assert(plan->width == (full ? 3840u : 2880u) && plan->height == (full ? 2880u : 2160u));
        if (!full) {
            uint32_t rows[22][12];
            check(uc_mem_read(cpu, output_list, rows, sizeof rows));
            assert(plan->output_count == 22 && !memcmp(rows,plan->output,sizeof rows));
        }
    }
    if (plan && full) tall_output(output_dir, output_list, plan);
    if (plan) {
        ProGateOutput *out = &allocations[2*(mode==6)+full_field][!full];
        ProGateOutput observed = {.pool=mode, .selection=full ? 1u : 2u,
                                  .active_field=full_field, .count=word(output_dir)};
        assert(observed.count==plan->output_count && observed.count<=PRO_GATE_OUTPUT_MAX);
        check(uc_mem_read(cpu,word(output_dir+4),observed.slots,48*observed.count));
        assert(!memcmp(observed.slots,plan->output,sizeof observed.slots));
        if (index) assert(!memcmp(out,&observed,sizeof observed));
        else *out=observed;
        bind_linked_job(startup, out);
    }
    unsigned request = linked_active ? route.request : 161u;
    unsigned selector = linked_active ? route.coordinate_selector : 0;
    /* Keep the source and active-area readers in the same coordinate
     * system for the entire experiment. Only request 161 is changed. */
    assert((word(SELECTOR)&255) == 0x40);
    store(SELECTOR, selector, 1);
    Geometry fixed = geometry(request);
    expect_rect(fixed.source, 3888, 2940, 16, 16);
    expect_rect(fixed.active, 3882, 2912, 19, 44);
    expect_rect(fixed.relative, 3882, 2912, 3, 28);
    expect_rect(fixed.window, 3887, 2912, 16, 44);
    call(0x2399ed0, request, 1, SCRATCH, SCRATCH+4);
    assert((word(SCRATCH)&65535) == 1 && (word(SCRATCH+4)&65535) == 1);
    assert(!call(0x220809c, BASE, 0, request, SCRATCH));
    uint32_t pitch = source_pitch ? word(SCRATCH+16) : 8192;
    uint32_t bytes = pitch*3072, offset = pitch*66 + 128;
    uint32_t axes[2] = {word(SCRATCH+8), word(SCRATCH+12)};
    assert(axes[0] == 0x05c005cc && axes[1] == 0x07e80798);
    assert(word(SCRATCH+16) == 7936 && word(SCRATCH+24) == 7936*2956);
    assert((4*bytes <= 5*0x12de000) == source_pitch);
    uint8_t original[0x120], control[0x120];
    check(uc_mem_read(cpu, ROW4, original, sizeof original));
    /* The same derivation must reconstruct all bytes used for stock UHD. */
    for (unsigned id = 4; id <= 5; id++) {
        recorder_geometry(id, 8192);
        check(uc_mem_read(cpu, ROW4, control, sizeof control));
        assert(!memcmp(original, control, sizeof original));
    }

    /* Selecting a movie row alone cannot create the taller descriptor. */
    recorder_input(161, 1);
    assert(word(RAW+0x24) == 2208 && word(REC+0x834) == 2176);
    puts("guest alias without geometry still generates 2208 lines");
    recorder_geometry(30, 8192);
    assert(word(ROW4+0x10) == 3882 && word(ROW4+0x14) == 2912);
    assert(word(ROW4+0x108) == 48 && word(ROW4+0x110) == 32);
    /* Run the real descriptor calculation against the old reservation.
     * Stop before any job could consume the out-of-range descriptor. */
    recorder_input(161, 1);
    assert(word(RAW+0x18) - word(POOL+8) == 4612224);
    puts("guest 161 original raw slot short by 4612224 bytes, processing skipped");

    if (source_pitch) recorder_geometry(30, pitch);
    if (startup) {
        /* Check the independently constructed compact row from both startup
         * passes before using its margins in the recorder. */
        assert(startup->mode == mode);
        uint32_t expected[0x120/4];
        check(uc_mem_read(cpu, ROW4, expected, sizeof expected));
        expected[0x8c/4] = 2996;
        expected[0x9c/4] = 18;
        expected[0xf4/4] = expected[0xfc/4] = 16;
        if (full_field) {
            uint32_t bounds[] = {fixed.active.w, fixed.active.h,
                2*(fixed.active.x-fixed.window.x), 2*(fixed.window.x+fixed.window.w-
                fixed.active.x-fixed.active.w), 0, 0};
            assert(fixed.active.y==fixed.window.y && fixed.active.h==fixed.window.h);
            memcpy(expected+0x100/4, bounds, sizeof bounds);
        }
        assert(!memcmp(expected, startup->geometry, sizeof expected));
        check(uc_mem_write(cpu, ROW4, startup->geometry, sizeof expected));
        assert(2996*pitch + 0x92938 <= bytes);
    }
    /* Replay the exact paired layout from trace_movie_pools. The 8192
     * comparison remains a single hypothetical slot outside the banks. */
    const unsigned count = source_pitch ? 8 : 1;
    assert(index < count);
    uint32_t descriptor[12];
    assert(word(directory) == 10 && word(directory+4) == 0x02725320);
    for (unsigned i = 0; i < count; ++i) {
        check(uc_mem_read(cpu, word(directory+4)+48*i, descriptor, sizeof descriptor));
        uint64_t bank = address64(word(directory+4)+48*(i&1)+8);
        uint64_t start = source_pitch ? bank + (i/2)*bytes : BASE;
        if (source_pitch) {
            assert(bank == (i&1 ? 0x101000000ull : 0xbaf9c000ull));
            assert(start+bytes <= bank+5*0x12de000);
            assert(descriptor[0] == start>>31);
        }
        descriptor[1] = descriptor[2] = descriptor[4] = (uint32_t)start;
        descriptor[3] = descriptor[5] = start>>32;
        descriptor[6] = bytes;
        descriptor[7] = descriptor[8] = pitch;
        descriptor[9] = 3072;
        if (startup)
            assert(!memcmp(descriptor, startup->slots[i], sizeof descriptor));
        check(uc_mem_write(cpu, TABLE+48*i, startup ? startup->slots[i] : descriptor, sizeof descriptor));
    }
    store(directory, count, 4);
    store(directory+4, TABLE, 4);
    allocate(25, count, WORK+8, pitch, bytes);
    for (unsigned i = 0; i < index; ++i) assert(call(0x22941cc, 25, 0, WORK, 0) == 1);
    const unsigned selected = TABLE+48*index;
    const uint64_t base = address64(selected+8), end = base+bytes;
    const uint32_t va = index&1 ? 0xd3000000u + (uint32_t)(base-0x101000000ull) : (uint32_t)base;
    assert(address64(WORK+16) == base && word(WORK+12) == va);
    assert(call(0x22950b8, (uint32_t)base, base>>32, 25, 0) == selected);
    assert(call(0x22950b8, (uint32_t)(end-1), (end-1)>>32, 25, 0) == selected);
    assert(call(0x22950b8, (uint32_t)end, end>>32, 25, 0) ==
           (index+2 < count ? selected+96 : 0));
    uint8_t used[0x120/4] = {0};
    uc_hook trace;
    check(uc_hook_add(cpu, &trace, UC_HOOK_MEM_READ, trace_row, used, ROW4, ROW4+0x11f));
    /* Compute the pointer from request 161, aliasing only the call to
     * recfGetCmosMode. Bypass the separate hard-coded ten-slot producer. */
    recorder_pointer(ADDR, base);
    assert(word(ADDR+8) == 0xffea0016 && !word(ADDR+12));
    puts("guest row alone leaves empty rectangle, recorder axes ffea0016/00000000");
    unsigned passes = 0;
    uc_hook gate;
    check(uc_hook_add(cpu, &gate, UC_HOOK_CODE, geometry_gate, &passes, 0x239a3ac, 0x239a3ac));
    store(SELECTOR, 0x40, 1); /* Negative control using dynamic x. */
    call(0x239a484, 161, 0, SCRATCH, 0);
    expect_rect(rectangle(SCRATCH+4), 3887, 2912, 16, 44);
    expect_rect(rectangle(SCRATCH+20), 3882, 2912, 1184, 44);
    store(SELECTOR, selector, 1);
    call(0x239a484, request, 0, SCRATCH, 0);
    Rect active = rectangle(SCRATCH+20);
    expect_rect(active, 3882, 2912, 19, 44);
    unsigned x = active.x+21, y = active.y+16;
    if (full_field) {
        assert(active.x+active.w <= 3968 && active.y+active.h <= 2956);
        puts("guest active x 1184 -> 19, entire field 3882x2912+19+44 within 3968x2956");
    } else {
        assert(x == 40 && y == 60 && x+3840 <= 3968 && y+2880 <= 2956);
        puts("guest active x 1184 -> 19, centered crop 3840x2880+40+60 within 3968x2956");
    }
    recorder_pointer(ADDR, base);
    assert(address64(ADDR) == base+offset && word(ADDR+16) == pitch);
    assert(word(ADDR+8) == 0x059a05c6 && word(ADDR+12) == 0x07970797);
    printf("request 161 axes source %08x/%08x recorder %08x/%08x\n",
           axes[0], axes[1], word(ADDR+8), word(ADDR+12));
    if (startup) {
        const uint32_t *published = startup->published[index];
        const uint32_t *frame = startup->frame[index];
        assert(frame[0] == index && frame[6] == pitch);
        assert(frame[2] == published[0] && frame[3] == published[1]);
        assert(frame[2] == word(ADDR) && frame[3] == word(ADDR+4));
        assert(published[2] == bytes-offset);
        check(uc_mem_write(cpu, POOL, published, 12));
        printf("Startup handoff %s mode %u slot %u output %ux%u verified\n",
               full_field ? "active" : "center", mode, index, full ? 3840 : 2880, full ? 2880 : 2160);
    } else {
        store(POOL, word(ADDR), 4);
        store(POOL+4, word(ADDR+4), 4);
        store(POOL+8, bytes-offset, 4);
    }
    recorder_input(request, 1);
    check(uc_hook_del(cpu, gate));
    assert(passes == 4 && word(REC+0x81c) == 3887 && word(REC+0x820) == 2868);
    recorder_phase(request);
    printf("guest geometry 30 gate passes %u, context %u,%u\n", passes,
           word(REC+0x81c), word(REC+0x820));
    assert(address64(RAW+8)+word(RAW+0x18) <= end);
    assert(word(RAW+0x24) == 2912 && word(ROW4+0x8c)*pitch <= bytes);
    assert(word(RAW+4) == va && address64(RAW+0x10) == base);
    printf("guest mode %u RAW %u/%u base 0x%llx VA 0x%x\n",
           mode, index+1, count, (unsigned long long)base, va);
    printf("guest type25 %u bytes, offset %u, raw %u, tail %u\n", bytes, offset,
           word(RAW+0x18), word(POOL+8)-word(RAW+0x18));
    if (full && !plan) tall_output(output_dir, output_list, NULL);
    /* Invalidate any stale output from earlier control cases. No helper
     * writes the descriptor after this point. */
    uint8_t poison[48];
    memset(poison, 0xa5, sizeof poison);
    check(uc_mem_write(cpu, PICTURE, poison, sizeof poison));
    process_frame(2912);
    resize_slot = index;
    resize_startup = startup != NULL;
    movie_resize(plan ? plan->width : (full ? 3840 : 2880),
                 plan ? plan->height : (full ? 2880 : 2160),
                 full_field ? GENERATED_ACTIVE : GENERATED_YC, 0);
    assert(address64(PICTURE+8) == address64(output_list+8));
    assert(word(PICTURE+0x24) == (full ? 2880u : 2160u));
    finish_linked_job();
    check(uc_hook_del(cpu, trace));
    assert(used[0x88/4] && used[0x90/4] && used[0x98/4]);
    assert(!used[0x8c/4] && !used[0x9c/4]);
    printf("guest row 4 words read");
    for (unsigned i = 0; i < sizeof used; ++i)
        if (used[i]) printf(" +%03x", i*4);
    puts("");

    check(uc_mem_write(cpu, ROW4, original, sizeof original));
    store(SELECTOR, 0x40, 1);
    store(directory, 10, 4);
    store(directory+4, 0x02725320, 4);
    store(output_dir, 22, 4);
    store(output_dir+4, output_list, 4);
    call(0x239a484, 161, 0, SCRATCH, 0);
    expect_rect(rectangle(SCRATCH+4), 0, 0, 0, 0);
    recorder_pools();
    recorder_addresses(91);
    recorder_input(91, 0);
    recorder_phase(91);
    process_frame(2208);
    movie_resize(3840, 2160, GENERATED_CONTROL, 0);
}

static void recorder(const MovieStartup *snapshots) {
    live_view_control();
    recorder_pools();
    store(0x23221c8, 0xe12fff1e, 4); /* Trace logging. */
    store(REC+0x8cc, 0x2c, 1);
    store(REC+0x8d9, 8, 1);
    store(REC+0x8da, 7, 1);
    store(REC+0xd46, 8, 1);
    /* Both late captures have an eight-pixel width reduction. Supply
     * that product. Its individual mirror and multiplier are unobserved. */
    unsigned margin = EEPROM + call(0x129d25c, 0x254, 0, 0, 0);
    unsigned prior = word(margin)&255;
    store(margin, 8, 1);
    store(REC+0xe18, 1, 1);
    recorder_addresses(91);
    recorder_input(91, 0);
    assert(word(REC+0x83c) == 2901 && word(REC+0x844) == 2895);
    process_frame(2208);
    movie_resize(4096, 2160, GENERATED_CONTROL, 0);
    store(REC+0x8da, 2, 1);
    recorder_input(91, 0);
    assert(word(REC+0x83c) == 2175 && word(REC+0x844) == 2171);
    process_frame(2208);
    movie_resize(3840, 2160, GENERATED_CONTROL, 0);
    store(REC+0xe18, 0, 1);
    store(margin, prior, 1);
    recorder_addresses(95);
    recorder_input(95, 0);
    process_frame(2208);
    recorder_addresses(91);
    recorder_input(161, 0);
    recorder_input(91, 0);
    direct_uhd();
    process_frame(2208);
    movie_resize(3840, 2160, GENERATED_CONTROL, 0);
    movie_resize(2880, 2160, STOCK_YC, 0);
    movie_resize(3840, 2880, STOCK_YC, 0);
    movie_resize(2880, 2160, TEST_YC, 1);
    movie_resize(2880, 2160, TEST_YC, 0);
    movie_resize(3840, 2880, TEST_YC, 0);
    movie_resize(3840, 2160, STOCK_YC, 0);
    recorder_candidate(0, 3, 0, 0, NULL);
    load_recorder_slot();
    for (unsigned mode = 3; mode <= 6; mode += 3) {
        for (unsigned variant = 0; variant < (snapshots ? 2u : 1u); ++variant) {
            const MovieStartup *startup = snapshots ? &snapshots[2*(mode==6)+variant] : NULL;
            if (startup) assert(startup->geometry[0x100/4] == (variant ? 3882u : 3840u));
            for (unsigned i = 0; i < 8; ++i)
                for (int full = 0; full <= 1; ++full)
                    recorder_candidate(1, mode, full, i, startup);
        }
    }
    /* Replay the next RAW slot in the other bank, as in the UHD capture. */
    assert(call(0x22941cc, 25, 0, WORK, 0) == 1);
    assert(address64(WORK+16) == 0x101000000ull);
    for (unsigned i = 0; i < 3; ++i)
        store(POOL+4*i, word(POOL+16+4*i), 4);
    recorder_input(91, 0);
    process_frame(2208);
    const uint32_t observed[12] = {
        2, 0xd3000000, 0x01084080, 1, 0x01000000, 1,
        8192*2208, 8192, 3887*2, 2208, 0x20001, 0
    };
    for (unsigned i = 0; i < 12; ++i) assert(word(0x02a1d1e0+4*i) == observed[i]);
    puts("UHD 91 second-bank source 0x101084080 matches all 48 captured bytes");
}

/* Replay the context allocation independently of the private Open Gate
 * buffers. The first slot of each empty ring is a controlled choice. */
static void recorder_context(void) {
    enum { ROOT = 0x02f3bde8, CFG = ROOT+16, SESSION = 0x78fc6000,
           CLONE = 0x78c06000, TASK_PTR = 0x02d6a994, FALLBACK = 0x02a37ea0 };
    check(uc_mem_map(cpu, 0x78b06000, 8192, UC_PROT_READ | UC_PROT_WRITE));
    check(uc_mem_map(cpu, CLONE, 63*65536, UC_PROT_READ | UC_PROT_WRITE));
    const unsigned services[] = {0x12b6834, 0x12b6884, 0x12e40f4};
    for (unsigned i = 0; i < sizeof services / sizeof *services; ++i) {
        store(services[i], 0xe3a00000, 4); /* successful RTOS service */
        store(services[i]+4, 0xe12fff1e, 4);
    }
    for (unsigned mode = 3; mode <= 8; ++mode) {
        for (unsigned type = 0; type < 2; ++type) {
            unsigned dir = 0x02734da0 + 8*(33*mode+type);
            unsigned count = type ? 3 : 60, base = type ? SESSION : CLONE;
            assert(word(dir) == count);
            for (unsigned i = 0; i < count; ++i) {
                unsigned slot = word(dir+4) + 48*i;
                assert(address64(slot+8) == base+65536*i && word(slot+0x18) == 65536);
            }
        }
    }
    call(0x2294b78, 6, 0, 0, 0);
    assert(call(0x2294cbc, 0, 0, 0, 0) == 6);
    store(ROOT+4, ROOT+8, 4); /* observed recording session pointer */
    store(0x02f8cc88, UINT32_MAX, 4);
    store(0x02f8cc8c, UINT32_MAX, 4);
    store(0x02fdb750, UINT32_MAX, 4);
    store(0x02fdb754, UINT32_MAX, 4);
    store(FRAME_FP-0x28, 0, 4);
    set_reg(UC_ARM_REG_R11, FRAME_FP);
    set_reg(UC_ARM_REG_SP, FRAME_FP-0x100);
    resume(0x2331430, 0x2331594);
    assert(word(0x02fa30c8) == SESSION && reg(UC_ARM_REG_R4) == SESSION);
    assert(word(SESSION+0x7670) == CFG);
    assert(word(0x02f8cc8c)+0x16430 == 0x02fa30c8);
    /* Normal UHD/DCI HEVC selector 4 is the 29.97p recorder rate. */
    const uint8_t br[3] = {0, 0x10, 6};
    check(uc_mem_write(cpu, EEPROM+0x8e86, br, sizeof br));
    const unsigned aspects[] = {7, 2};
    for (unsigned i = 0; i < 2; ++i) {
        unsigned aspect = aspects[i];
        store(SESSION+0xc8c0, 8u | (aspect << 8) | (1u << 16), 4);
        store(SESSION+0x8da, aspect, 1);
        store(SESSION+0x8e2, 4, 1);
        store(SESSION+0x8e3, 4, 1);
        store(SESSION+0xcdc, 3, 1);
        store(CFG+0xa8d, 0, 1);
        call(0x233d554, SESSION, 0, 0, 0);
        unsigned width = aspect == 7 ? 4096 : 3840;
        assert(word(CFG+0xa94) == (2160u << 16 | width));
        assert((word(CFG+0xa98)&65535) == 2997 && word(CFG+0xa9c) == 406847488);
        set_reg(UC_ARM_REG_R4, SESSION);
        resume(0x233b3c0, 0x233b4cc);
        const uint32_t expected[] = {0x1df851, 3, 406847488, 1, 70000000, 0, 2};
        for (unsigned i = 0; i < sizeof expected / sizeof *expected; ++i)
            assert(word(0x2a4482c+4*i) == expected[i]);
        printf("stock %ux2160 session %08x config %08x Q16 %08x bps %u cap %u\n",
               width, SESSION, CFG, word(0x2a4482c), word(CFG+0xa9c), word(0x2a4483c));
    }
    /* The per-frame path copies the session and clears its three links. */
    for (unsigned i = 0; i < 2; ++i) {
        unsigned frame = CLONE + 0x10000*i;
        store(FRAME_FP-0x20, i, 4);
        set_reg(UC_ARM_REG_R11, FRAME_FP);
        set_reg(UC_ARM_REG_SP, FRAME_FP-0x100);
        set_reg(UC_ARM_REG_R4, 0);
        assert(resume(0x233267c, 0x23327b8) == frame);
        assert(word(0x02fdb7b8 + 0x68*i) == frame);
        assert(!word(frame+0x7670) && !word(frame+0x7674) && !word(frame+0x7678));
        assert(word(frame+0xc8c0) == word(SESSION+0xc8c0));
    }
    assert(word(0x02fdb750) == 0x02fdb760);
    /* The task saves the static address but dispatches using message[0]. */
    invoke(0x2338674, 0x23386b8, 0, 0, 0, 0);
    unsigned fp = reg(UC_ARM_REG_R11);
    assert(word(fp-0x11c) == FALLBACK);
    store(word(fp-0x28), word(0x02fdb820), 4);
    resume(0x23386bc, 0x23386dc);
    resume(0x2338754, 0x2338758);
    assert(word(TASK_PTR) == 0x78c16000 && reg(UC_ARM_REG_R9) == word(TASK_PTR));
    assert(!word(FALLBACK+0x7670));
    printf("stock task fallback %08x, message and r9 %08x, clone config link cleared\n",
           FALLBACK, word(TASK_PTR));
}

/* Resolve each request's own correction branch. Never substitute a control
 * case for request 161. Stop before pixel or hardware access. */
static void correction_controls(void) {
    if (!have_correction) return;
    static const uint8_t cases[][3] = {
        {1, 8, 16}, {21, 5, 14}, {41, 2, 12}, {61, 11, 12},
        {81, 12, 12}, {86, 14, 12}, {91, 12, 12}, {95, 13, 12},
        {107, 14, 12}, {161, 5, 14}
    };
    const unsigned arg = WORK + 0xa00;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        unsigned request = cases[i][0];
        unsigned kind = call(0x22965ac, request, 0, 0, 0);
        unsigned value = call(0x21dda7c, kind, 0, 0, 0);
        assert(kind == cases[i][1] && value == cases[i][2]);
        store(arg, kind, 1);
        store(arg+0x16, value, 1);
        unsigned accepted = invoke(0x21d3e90, 0x21d3f24, arg, 0, 0, 0);
        assert(accepted == (kind >= 12));
        printf("correction control req=%u case=%u parameter=%u coordinate_check=%u\n",
               request, kind, value, accepted);
    }
}

int main(int argc, char **argv) {
    assert(argc >= 2 && argc <= 4);
    setbuf(stdout, NULL);
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &cpu));
    check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(cpu, 0, 0x5000000, UC_PROT_ALL));
#if UC_API_MAJOR > 2 || UC_API_MINOR >= 1
    /* Packed aspect at 0x03515b5a requires unaligned DDR word loads. */
    uc_arm_cp_reg control = {.cp = 15, .crn = 1};
    check(uc_reg_read(cpu, UC_ARM_REG_CP_REG, &control));
    control.val |= 1;
    check(uc_ctl_tlb_mode(cpu, UC_TLB_VIRTUAL));
    check(uc_reg_write(cpu, UC_ARM_REG_CP_REG, &control));
#endif
    FILE *file = fopen(argv[1], "rb");
    assert(file);
    uint8_t buffer[65536];
    for (unsigned i = 0; i < 0x2a00000; i += sizeof buffer) {
        assert(fread(buffer, 1, sizeof buffer, file) == sizeof buffer);
        check(uc_mem_write(cpu, i, buffer, sizeof buffer));
    }
    fclose(file);
    store(0x18c3cf0, EEPROM, 4);
    MovieStartup snapshots[4];
    if (argc == 4) {
        file = fopen(argv[3], "rb");
        assert(file && fread(snapshots, sizeof snapshots, 1, file) == 1 && fgetc(file) == EOF);
        fclose(file);
        assert(snapshots[0].mode == 3 && snapshots[1].mode == 3);
        assert(snapshots[2].mode == 6 && snapshots[3].mode == 6);
    }
    if (argc >= 3 && strcmp(argv[2], "-")) {
        file = fopen(argv[2], "rb");
        assert(file && fread(buffer, 1, 196, file) == 196 && fgetc(file) == EOF);
        fclose(file);
        check(uc_mem_write(cpu, EEPROM+0x25f40, buffer, 196));
        have_correction = 1;
    }
    /* Omit tracing, error reporting, standby and RTOS synchronization. */
    store(0x12c637c, 0xe12fff1e, 4);
    store(0x25b52b8, 0xe12fff1e, 4);
    store(0x2311548, 0xe12fff1e, 4);
    store(0x250b1f8, 0xe12fff1e, 4);
    store(0x1328a9c, 0xe12fff1e, 4);
    store(0x1328ee4, 0xe12fff1e, 4);
    store(0x1328f1c, 0xe12fff1e, 4);
    store(0x237b484, 0xe12fff1e, 4);
    census();
    setup_geometry(91);
    setup_geometry(95);
    setup_geometry(161);
    setup_geometry(111);
    for (unsigned route = MODE1; route <= FRAME; ++route) {
        dispatch(91, 91, WIDE, route);
        dispatch(91, 161, WIDE, route);
        if (route == FRAME) dispatch(161, 161, WIDE, route);
        dispatch(161, 161, TALL, route);
    }
    const char *export_path = getenv("GFX_OPEN_GATE_EXPORT");
    if (export_path && *export_path) {
        resize_export = fopen(export_path, "w");
        assert(resize_export);
    }
    recorder(argc == 4 ? snapshots : NULL);
    if (linked.base) {
        assert(linked_frames==64 && !linked_active);
        printf("ARM slot %08x, %u encoder submissions using linked dimension hooks\n",
               linked.base,linked_frames);
    }
    const char *output_path = getenv("GFX_OPEN_GATE_OUTPUTS");
    if (output_path && *output_path) {
        assert(argc == 4 && getenv("GFX_OPEN_GATE_PLANS"));
        FILE *alloc = fopen(output_path, "wb");
        assert(alloc && fwrite(allocations,sizeof allocations,1,alloc)==1 && !fclose(alloc));
    }
    if (resize_export) {
        assert(fclose(resize_export) == 0);
        resize_export = NULL;
    }
    correction_controls();
    recorder_context();
    check(uc_close(cpu));
}
