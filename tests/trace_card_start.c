/* SPDX-License-Identifier: GPL-2.0-only
 * Runs a built ffinit.bin from its "memory is ready" point against a modelled boot ROM file API and SD host with a card
 * image, then checks what RAM holds when ffboot.bin is entered, or that the starter stopped.
 * trace_card_start FFINIT FFBOOT IMAGE FILE_LBA CASE     Model, not a camera: no timing, no memory setup. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/unicorn.h>
#define check(c) do { uc_err e_ = (c); if (e_) { printf("unicorn: %s line %d\n", uc_strerror(e_), __LINE__); exit(3); } } while (0)
enum { ROM = 0xFFF00000, SRAM = 0xFFF10000, HOST = 0xFFFC4000, MOUNT = 0xFFF023D0, OPEN = 0xFFF02480, READ = 0xFFF025E4, CLOSE = 0xFFF027D8 };
static uc_engine *uc; static uint8_t *img, *want; static long img_n, want_n; static uint32_t lba0;
static uint64_t steps; static uint32_t entered, halted, regs[0x40], buf_at, buf_left, buf_blocks, dma_left, dma_lba, fastblocks, rombytes, writes_mode;
static uint8_t pio[512 * 1100]; static uint32_t pio_n;
/* case switches */
static int missing, dead_host, no_hs, err_at = -1, flip_fast, flip_rom, rom_fail_mount, rom_short, one_bit, size_delta, bad_hs, dma_dead, short_dma;
static uint32_t rd(int r) { uint32_t v; check(uc_reg_read(uc, r, &v)); return v; }
static void wr(int r, uint32_t v) { check(uc_reg_write(uc, r, &v)); }
static void ret(uint32_t v) { wr(UC_ARM_REG_R0, v); wr(UC_ARM_REG_PC, rd(UC_ARM_REG_LR)); }
static uint8_t *file_at(uint32_t off) { return img + (size_t)lba0 * 512 + off; }  /* ROM model: contiguous image only */
static uint32_t filepos; static uint32_t (*lbamap);  /* LBA of each file sector */
static void rom(uc_engine *u, uint64_t pc, uint32_t n, void *a) {
    (void)u; (void)n; (void)a; uint32_t zero = 0, size = (uint32_t)(want_n + size_delta);
    if (pc == MOUNT) { ret(rom_fail_mount ? 1 : 0); }
    else if (pc == OPEN) {
        uint32_t f = rd(UC_ARM_REG_R0);
        if (!missing) { check(uc_mem_write(uc, f + 0x10, &size, 4)); check(uc_mem_write(uc, f + 0x14, &zero, 4)); }
        filepos = 0; ret(missing ? 4 : 0);
    } else if (pc == READ) {
        uint32_t d = rd(UC_ARM_REG_R1), len = rd(UC_ARM_REG_R2), got = rd(UC_ARM_REG_R3), done = 0;
        if (filepos + len > (uint32_t)(want_n + size_delta)) len = (uint32_t)(want_n + size_delta) - filepos;
        if (rom_short && filepos) len /= 2;
        while (done < len) {
            uint32_t s = (filepos + done) / 512, off = (filepos + done) % 512, k = 512 - off; if (k > len - done) k = len - done;
            uint8_t b[512]; memcpy(b, img + (size_t)lbamap[s] * 512 + off, k);
            if (flip_rom && s == 777) b[5] ^= 1;
            check(uc_mem_write(uc, d + done, b, k)); done += k; regs[2] = lbamap[s];
        }
        filepos += done; rombytes += done; check(uc_mem_write(uc, got, &done, 4)); ret(0);
    } else if (pc == CLOSE) ret(0);
    else { printf("  unexpected ROM call %#llx\n", (unsigned long long)pc); exit(3); }
}
static void dma(void) {
    uint32_t to = regs[0], limit = (to | 0x7ffff) + 1;
    while (dma_left && to < limit) {
        if (err_at >= 0 && fastblocks == (uint32_t)err_at) { regs[12] |= 0x8000; dma_left = 0; return; }
        if ((size_t)(dma_lba + 1) * 512 > (size_t)img_n) { regs[12] |= 0x8000; dma_left = 0; return; }
        uint8_t b[512]; memcpy(b, img + (size_t)dma_lba * 512, 512); if (flip_fast && fastblocks == 900) b[100] ^= 0x10;
        if (!(short_dma && fastblocks == 700)) check(uc_mem_write(uc, to, b, 512));
        to += 512; dma_lba++; dma_left--; fastblocks++;
    }
    regs[0] = to; if (!dma_dead) regs[12] |= dma_left ? 8 : 2;
}
static uint64_t in(uc_engine *u, uint64_t o, unsigned n, void *a) {
    (void)u; (void)a;
    if (o == 0x20) { uint32_t v = 0; if (buf_at + 4 <= pio_n) memcpy(&v, pio + buf_at, 4); buf_at += 4;
        if (buf_at % 512 == 0 || buf_at >= pio_n) regs[12] |= buf_at >= pio_n ? 2 : 32; return v; }
    if (o >= 0x100) return 0;
    if (o == 0x2c || o == 0x2d) { regs[11] = (regs[11] & ~2u) | ((regs[11] & 1) << 1); }
    uint32_t v = regs[o >> 2] >> (8 * (o & 3)); return n == 4 ? v : v & ((1u << (8 * n)) - 1);
}
static void out(uc_engine *u, uint64_t o, unsigned n, uint64_t v, void *a) {
    (void)u; (void)a; uint32_t i = (uint32_t)o >> 2, s = 8 * (o & 3), m = n == 4 ? ~0u : ((1u << (8 * n)) - 1) << s, w = ((uint32_t)v << s) & m;
    if (o >= 0x100) return;
    if (i == 12) { regs[12] &= ~w; return; }
    regs[i] = (regs[i] & ~m) | w;
    if (o == 0x2f || (i == 11 && n == 4)) regs[11] &= 0x00ffffff;
    if (o == 0 && dma_left) dma();
    if (o == 0xc) {
        uint32_t cmd = (w >> 24) & 63, cnt = regs[1] >> 16; if (dead_host) return;
        regs[12] |= 1;
        if (cmd == 18 && (w & 1)) { dma_left = cnt; dma_lba = regs[2]; dma(); }
        else if (cmd == 18) { buf_at = 0; pio_n = cnt * 512; assert(pio_n <= sizeof pio); if ((size_t)(regs[2] + cnt) * 512 > (size_t)img_n) { regs[12] |= 0x8000; return; } memcpy(pio, img + (size_t)regs[2] * 512, pio_n); regs[12] |= 32; }
        else if (cmd == 6) { memset(pio, 0, 64); pio[16] = no_hs ? 0xf : 1; if ((regs[2] & 15) == 0) pio[16] = 0; buf_at = 0; pio_n = 64; regs[12] |= 32; writes_mode++; if (bad_hs && (regs[2] & 15) == 1) dead_host = 0; }
        else if (cmd == 12) regs[12] |= 2; else { printf("  command %u\n", cmd); regs[12] |= 0x8000; }
        if (bad_hs && cmd == 18 && (regs[10] & 4)) regs[12] |= 0x8000;  /* card misbehaves at the high-speed clock */
    }
}
static void code(uc_engine *u, uint64_t pc, uint32_t n, void *a) {
    (void)n; (void)a; ++steps;
    if (pc == 0) { entered = 1; uc_emu_stop(u); }
    if (pc == SRAM + 0x4348) { halted = 1; uc_emu_stop(u); }
}
static uint8_t *load(const char *p, long *n) { FILE *f = fopen(p, "rb"); assert(f); fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f); uint8_t *b = malloc((size_t)*n + 4096); assert(fread(b, 1, (size_t)*n, f) == (size_t)*n); fclose(f); return b; }
int main(int c, char **v) {
    assert(c == 6); long ni, nm; uint8_t *fi = load(v[1], &ni); want = load(v[2], &want_n); img = load(v[3], &img_n); lbamap = (uint32_t *)load(v[4], &nm);
    const char *k = v[5];
#define IF(name, stmt) else if (!strcmp(k, name)) { stmt; }
    if (!strcmp(k, "good")) {} IF("missing", missing = 1) IF("no-card", rom_fail_mount = 1) IF("short", size_delta = -4096) IF("long", size_delta = 512)
    IF("dead-host", dead_host = 1) IF("no-high-speed", no_hs = 1) IF("high-speed-fails", bad_hs = 1) IF("one-bit", one_bit = 1) IF("error-mid-read", err_at = 1000)
    IF("flip-on-bus", flip_fast = 1) IF("flip-everywhere", flip_fast = flip_rom = 1) IF("flip-on-card", img[(size_t)lbamap[1200] * 512 + 33] ^= 2)
    IF("rom-read-short", dead_host = rom_short = 1) IF("lost-dma-interrupt", dma_dead = 1) IF("skipped-block", short_dma = 1) else assert(!"case");
    check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc)); check(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A7));
    check(uc_mem_map(uc, 0, 0x2000000, UC_PROT_ALL)); check(uc_mem_map(uc, ROM, 0x10000, UC_PROT_ALL)); check(uc_mem_map(uc, SRAM, 0x20000, UC_PROT_ALL));
    check(uc_mmio_map(uc, HOST, 0x1000, in, NULL, out, NULL)); uint8_t *a5 = malloc(0x2000000); memset(a5, 0xa5, 0x2000000); check(uc_mem_write(uc, 0, a5, 0x2000000));
    check(uc_mem_write(uc, SRAM, fi, (size_t)ni));
    uc_hook h1, h2; check(uc_hook_add(uc, &h1, UC_HOOK_CODE, code, NULL, 1, 0)); check(uc_hook_add(uc, &h2, UC_HOOK_CODE, rom, NULL, ROM, ROM + 0xffff));
    regs[10] = one_bit ? 0 : 2; regs[11] = 0x00000407; regs[13] = 0x00ff0000;
    uc_err e = uc_emu_start(uc, SRAM + 0x4320, 0xfffffffc, 0, 0);
    if (e) { printf("%-20s emulator stopped: %s at %#x\n", k, uc_strerror(e), rd(UC_ARM_REG_PC)); return 1; }
    uint32_t prog[4]; check(uc_mem_read(uc, SRAM + 0xa078, prog, 16)); uint8_t *got = malloc((size_t)want_n); check(uc_mem_read(uc, 0, got, (size_t)want_n)); int same = !memcmp(got, want, (size_t)want_n);
    uc_arm_cp_reg s = {.cp = 15, .crn = 1}; check(uc_reg_read(uc, UC_ARM_REG_CP_REG, &s));
    printf("%-20s %s error %#x | fast %u KB rom %u KB | host mode %#x clock %#x | %.2f M instructions | RAM %s | I-cache %s\n", k, entered ? "STARTED" : "STOPPED", prog[1], fastblocks / 2, rombytes / 1024, regs[10] & 0xff, regs[11] & 0xffff,
           steps / 1e6, same ? "equals file" : "differs", s.val & 0x1000 ? "on" : "off");
    if (entered && !same) { printf("MIXED FIRMWARE STARTED\n"); return 1; }
    return entered ? 0 : 10;
}
