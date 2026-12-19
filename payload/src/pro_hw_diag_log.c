/*
 * GFX100S 2.13 Real-Hardware Boot / Shutdown / Crash Diagnostic Logger
 *
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Compiled with `-mfpu=vfpv4-d16`: strictly ZERO VFP/NEON data instructions!
 * (Exception handler safely guards `vmrs` reads of MVFR0/MVFR1/FPEXC with CPACR.)
 */

#include "pro_hw_diag_log.h"
#include "pro_ab_slots.h"
#ifndef PRO_SHARED_STATE
#if defined(__arm__)
#define PRO_SHARED_STATE __attribute__((section(".pro_shared_state")))
#else
#define PRO_SHARED_STATE
#endif
#endif
#include "pro_mem_guard.h"

#define DIAG_LCDC1_BASE        0xFFFA9000u
#define DIAG_LCDC1_PIC_HI_OFF  (0x40u / 4u)
#define DIAG_LCDC1_PIC_LO_OFF  (0x44u / 4u)
#define DIAG_LCDC1_PITCH_OFF   (0x50u / 4u)
#define DIAG_LCDC1_SRC_SZ_OFF  (0x54u / 4u)

#if defined(__arm__) && defined(__clang__)
#define DIAG_NO_NEON __attribute__((target("no-neon,no-d32")))
#define DIAG_NOINLINE __attribute__((noinline, target("no-neon,no-d32")))
#else
#define DIAG_NO_NEON
#define DIAG_NOINLINE __attribute__((noinline))
#endif

/* Shared state in NOLOAD `.pro_shared_state` (0x0089A000..0x0089EFFF; immune to A/B swap reset) */
PRO_SHARED_STATE static uint32_t s_diag_init_state; /* 0=uninit, 1=initing, 2=ready */
#if defined(__arm__)
PRO_SHARED_STATE static uint32_t s_crash_claimed;    /* 0=unclaimed, 1=primary faulting core owns 0x0089FA00 */
PRO_SHARED_STATE static uint32_t s_secondary_faults; /* peer-core faults counted without racing on cr->secondary_faults */

static inline uint32_t diag_abgr(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint32_t)a | ((uint32_t)b << 8u) | ((uint32_t)g << 16u) | ((uint32_t)r << 24u);
}

static inline uint32_t diag_read_sctlr(void) {
    uint32_t v;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(v));
    return v;
}

static inline int diag_mmu_dcache_on(uint32_t sctlr) {
    return (sctlr & 0x5u) == 0x5u; /* SCTLR.M | SCTLR.C */
}

DIAG_NOINLINE static void diag_clean_dcache(uint32_t start, uint32_t len) {
    if (len == 0u) return;
    if ((diag_read_sctlr() & 0x4u) == 0u) {
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }
    uint32_t cur = start & ~63u;
    uint32_t end = start + len;
    if (end < start) end = 0xFFFFFFFFu;
    __asm__ volatile("dmb sy" ::: "memory");
    while (cur < end) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(cur) : "memory");
        if (cur >= 0xFFFFFFC0u) break;
        cur += 64u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

/* Compact 5x7 bitmap font for digits 0..9, A..Z, space, ':', '=', '-', '_', '!', '/' */
static const uint8_t k_diag_digits[16][7] = {
    {0x0E,0x11,0x19,0x15,0x13,0x11,0x0E}, /* 0 */
    {0x04,0x06,0x04,0x04,0x04,0x04,0x0E}, /* 1 */
    {0x0E,0x11,0x10,0x08,0x04,0x02,0x1F}, /* 2 */
    {0x1F,0x08,0x04,0x08,0x10,0x11,0x0E}, /* 3 */
    {0x08,0x0C,0x0A,0x09,0x1F,0x08,0x08}, /* 4 */
    {0x1F,0x01,0x0F,0x10,0x10,0x11,0x0E}, /* 5 */
    {0x0C,0x02,0x01,0x0F,0x11,0x11,0x0E}, /* 6 */
    {0x1F,0x10,0x08,0x04,0x02,0x02,0x02}, /* 7 */
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* 8 */
    {0x0E,0x11,0x11,0x1E,0x10,0x08,0x06}, /* 9 */
    {0x0E,0x11,0x11,0x11,0x1F,0x11,0x11}, /* A */
    {0x0F,0x11,0x11,0x0F,0x11,0x11,0x0F}, /* B */
    {0x0E,0x11,0x01,0x01,0x01,0x11,0x0E}, /* C */
    {0x07,0x09,0x11,0x11,0x11,0x09,0x07}, /* D */
    {0x1F,0x01,0x01,0x0F,0x01,0x01,0x1F}, /* E */
    {0x1F,0x01,0x01,0x0F,0x01,0x01,0x01}, /* F */
};

static const uint8_t k_diag_alpha[20][7] = {
    {0x0E,0x11,0x01,0x1D,0x11,0x11,0x1E}, /* G */
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* H */
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* I */
    {0x1C,0x08,0x08,0x08,0x08,0x09,0x06}, /* J */
    {0x11,0x09,0x05,0x03,0x05,0x09,0x11}, /* K */
    {0x01,0x01,0x01,0x01,0x01,0x01,0x1F}, /* L */
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* M */
    {0x11,0x11,0x13,0x15,0x19,0x11,0x11}, /* N */
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* O */
    {0x0F,0x11,0x11,0x0F,0x01,0x01,0x01}, /* P */
    {0x0E,0x11,0x11,0x11,0x15,0x09,0x16}, /* Q */
    {0x0F,0x11,0x11,0x0F,0x05,0x09,0x11}, /* R */
    {0x1E,0x01,0x01,0x0E,0x10,0x10,0x0F}, /* S */
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* T */
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, /* U */
    {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* V */
    {0x11,0x11,0x11,0x15,0x15,0x15,0x0A}, /* W */
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* X */
    {0x11,0x11,0x11,0x0A,0x04,0x04,0x04}, /* Y */
    {0x1F,0x10,0x08,0x04,0x02,0x01,0x1F}, /* Z */
};

static const uint8_t k_diag_punct[6][8] = {
    { '=', 0x00,0x00,0x1F,0x00,0x1F,0x00,0x00 },
    { ':', 0x00,0x06,0x06,0x00,0x06,0x06,0x00 },
    { '-', 0x00,0x00,0x00,0x1F,0x00,0x00,0x00 },
    { '_', 0x00,0x00,0x00,0x00,0x00,0x00,0x1F },
    { '!', 0x04,0x04,0x04,0x04,0x04,0x00,0x04 },
    { '/', 0x10,0x08,0x04,0x04,0x02,0x01,0x00 },
};

DIAG_NOINLINE static const uint8_t *diag_glyph_rows(char ch, uint8_t tmp[7]) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - ('a' - 'A'));
    if (ch >= '0' && ch <= '9') return k_diag_digits[ch - '0'];
    if (ch >= 'A' && ch <= 'F') return k_diag_digits[10 + (ch - 'A')];
    if (ch >= 'G' && ch <= 'Z') return k_diag_alpha[ch - 'G'];
    for (uint32_t i = 0u; i < 6u; i++) {
        if ((char)k_diag_punct[i][0] == ch) return &k_diag_punct[i][1];
    }
    for (int i = 0; i < 7; i++) tmp[i] = 0u;
    return tmp;
}

DIAG_NOINLINE static void diag_fill_rect(
    uint32_t *fb, uint32_t stride, uint32_t w, uint32_t h,
    int x0, int y0, int rw, int rh, uint32_t col
) {
    if (x0 < 0) { rw += x0; x0 = 0; }
    if (y0 < 0) { rh += y0; y0 = 0; }
    if (x0 + rw > (int)w) rw = (int)w - x0;
    if (y0 + rh > (int)h) rh = (int)h - y0;
    if (rw <= 0 || rh <= 0) return;
    for (int y = y0; y < y0 + rh; y++) {
        uint32_t *row = fb + (uint32_t)y * stride + (uint32_t)x0;
        for (int x = 0; x < rw; x++) row[x] = col;
    }
}

DIAG_NOINLINE static void diag_draw_str(
    uint32_t *fb, uint32_t stride, uint32_t w, uint32_t h,
    int x, int y, const char *s, int scale, uint32_t col
) {
    uint8_t tmp[7];
    int cx = x;
    while (*s) {
        const uint8_t *rows = diag_glyph_rows(*s++, tmp);
        for (int r = 0; r < 7; r++) {
            uint8_t bits = rows[r];
            for (int c = 0; c < 5; c++) {
                if ((bits & (1u << c)) != 0u) {
                    diag_fill_rect(fb, stride, w, h, cx + c * scale, y + r * scale, scale, scale, col);
                }
            }
        }
        cx += 6 * scale;
    }
}

DIAG_NOINLINE static char *diag_append_str(char *dst, const char *src) {
    while (*src) *dst++ = *src++;
    *dst = '\0';
    return dst;
}

DIAG_NOINLINE static char *diag_append_hex8(char *dst, uint32_t v) {
    static const char k_hex[] = "0123456789ABCDEF";
    for (int sh = 28; sh >= 0; sh -= 4) {
        *dst++ = k_hex[(v >> (uint32_t)sh) & 0xFu];
    }
    *dst = '\0';
    return dst;
}

DIAG_NOINLINE static void diag_draw_pair(
    uint32_t *fb, uint32_t stride, uint32_t w, uint32_t h,
    int x, int y, const char *l1, uint32_t v1, const char *l2, uint32_t v2, uint32_t col
) {
    char line[48];
    char *p = diag_append_str(line, l1);
    p = diag_append_hex8(p, v1);
    p = diag_append_str(p, l2);
    (void)diag_append_hex8(p, v2);
    diag_draw_str(fb, stride, w, h, x, y, line, 2, col);
}

DIAG_NOINLINE static int diag_get_active_fb(uint32_t *fb_out, uint32_t *stride_out, uint32_t *w_out, uint32_t *h_out) {
    volatile uint32_t *lcdc1 = (volatile uint32_t *)(uintptr_t)DIAG_LCDC1_BASE;
    uint32_t pic_hi = lcdc1[DIAG_LCDC1_PIC_HI_OFF];
    uint32_t pic_lo = lcdc1[DIAG_LCDC1_PIC_LO_OFF];
    uint32_t pitch  = lcdc1[DIAG_LCDC1_PITCH_OFF];
    uint32_t src_sz = lcdc1[DIAG_LCDC1_SRC_SZ_OFF];
    uint32_t stride = pitch & 0xFFFu;
    uint32_t sw     = src_sz & 0xFFFu;
    uint32_t sh     = (src_sz >> 16u) & 0xFFFu;
    if (pic_hi != 0u || !gfx_pro_valid_osd_fb_span(pic_lo, stride, sw, sh)) {
        return 0;
    }
    *fb_out     = pic_lo;
    *stride_out = stride;
    *w_out      = sw;
    *h_out      = sh;
    return 1;
}
#endif /* defined(__arm__) */

DIAG_NO_NEON void gfx_pro_diag_init(void) {
#if defined(__arm__)
    ProDiagRing *ring = (ProDiagRing *)(uintptr_t)PRO_DIAG_RING_ADDR;
    int smp = diag_mmu_dcache_on(diag_read_sctlr());
    if (smp) {
        if (__atomic_load_n(&s_diag_init_state, __ATOMIC_ACQUIRE) == 2u) return;
        for (uint32_t tries = 0u; tries < 1024u; tries++) {
            uint32_t st = __atomic_load_n(&s_diag_init_state, __ATOMIC_ACQUIRE);
            if (st == 2u) return;
            if (st == 1u) { __asm__ volatile("yield" ::: "memory"); continue; }
            if (__atomic_compare_exchange_n(&s_diag_init_state, &st, 1u,
                                            1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                goto do_zero;
            }
        }
        return;
    }
    if (s_diag_init_state != 0u) return;
do_zero:
    {
        uint32_t *w = (uint32_t *)ring;
        for (uint32_t i = 0u; i < (uint32_t)(sizeof(*ring) / 4u); i++) w[i] = 0u;
    }
    __asm__ volatile("dmb sy" ::: "memory");
    if (smp) {
        __atomic_store_n(&ring->magic, PRO_DIAG_RING_MAGIC, __ATOMIC_RELEASE);
        __atomic_store_n(&s_diag_init_state, 2u, __ATOMIC_RELEASE);
    } else {
        ring->magic = PRO_DIAG_RING_MAGIC;
        __asm__ volatile("dsb sy" ::: "memory");
        s_diag_init_state = 2u;
    }
#else
    s_diag_init_state = 2u;
#endif
}

DIAG_NO_NEON void gfx_pro_diag_mark(uint32_t stage, uint32_t arg0, uint32_t arg1) {
#if defined(__arm__)
    if (__atomic_load_n(&s_diag_init_state, __ATOMIC_ACQUIRE) != 2u) {
        gfx_pro_diag_init();
    }
    ProDiagRing *ring = (ProDiagRing *)(uintptr_t)PRO_DIAG_RING_ADDR;
    if (__atomic_load_n(&ring->magic, __ATOMIC_ACQUIRE) != PRO_DIAG_RING_MAGIC) {
        return;
    }
    uint32_t seq = __atomic_fetch_add(&ring->write_seq, 1u, __ATOMIC_RELAXED);
    ProDiagEntry *e = &ring->entries[seq & (PRO_DIAG_RING_CAP - 1u)];
    e->seq   = seq;
    e->stage = stage;
    e->arg0  = arg0;
    e->arg1  = arg1;
    __atomic_store_n(&ring->last_stage, stage, __ATOMIC_RELEASE);
    if (stage == PRO_DIAG_ST_LCDC1_FIRST) {
        __atomic_fetch_add(&ring->lcdc1_hits, 1u, __ATOMIC_RELAXED);
    } else if (stage == PRO_DIAG_ST_DOTLCD_FIRST) {
        __atomic_fetch_add(&ring->dotlcd_hits, 1u, __ATOMIC_RELAXED);
    } else if (stage == PRO_DIAG_ST_PWROFF_ENTER) {
        __atomic_fetch_add(&ring->pwroff_enter_cnt, 1u, __ATOMIC_RELAXED);
    } else if (stage == PRO_DIAG_ST_PWROFF_EXIT) {
        __atomic_fetch_add(&ring->pwroff_exit_cnt, 1u, __ATOMIC_RELAXED);
    }
    diag_clean_dcache(PRO_DIAG_RING_ADDR, 64u);
    diag_clean_dcache((uint32_t)(uintptr_t)e, (uint32_t)sizeof(*e));
#else
    (void)stage; (void)arg0; (void)arg1;
#endif
}

DIAG_NO_NEON void gfx_pro_diag_note_cache_all(void) {
#if defined(__arm__)
    if (__atomic_load_n(&s_diag_init_state, __ATOMIC_ACQUIRE) != 2u) {
        return;
    }
    ProDiagRing *ring = (ProDiagRing *)(uintptr_t)PRO_DIAG_RING_ADDR;
    if (ring->magic == PRO_DIAG_RING_MAGIC) {
        if (diag_mmu_dcache_on(diag_read_sctlr())) {
            __atomic_fetch_add(&ring->cache_all_calls, 1u, __ATOMIC_RELAXED);
        } else {
            ring->cache_all_calls += 1u;
        }
    }
#endif
}

DIAG_NOINLINE void gfx_pro_diag_set_led(uint32_t color) {
#if defined(__arm__)
    volatile uint32_t *gpio14 = (volatile uint32_t *)(uintptr_t)PRO_DIAG_GPIO_P14_BASE;
    uint32_t mask = (PRO_DIAG_LED_RED_BIT | PRO_DIAG_LED_GRN_BIT) << 16u;
    uint32_t val = 0u;
    if ((color & 1u) != 0u) val |= PRO_DIAG_LED_GRN_BIT;
    if ((color & 2u) != 0u) val |= PRO_DIAG_LED_RED_BIT;
    /* Ensure P14.2 & P14.3 are direct GPIO outputs before driving data latch */
    uint32_t funcsel = gpio14[6];
    if ((funcsel & 0x000000F0u) != 0u) {
        gpio14[6] = funcsel & ~0x000000F0u;
    }
    gpio14[3] = 0x00F00000u;
    gpio14[2] = mask | PRO_DIAG_LED_RED_BIT | PRO_DIAG_LED_GRN_BIT;
    gpio14[0] = mask | val;
    gpio14[1] = mask | PRO_DIAG_LED_RED_BIT | PRO_DIAG_LED_GRN_BIT;
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)color;
#endif
}

DIAG_NO_NEON void gfx_pro_diag_draw_shutdown_strip(uint32_t stage) {
#if defined(__arm__)
    uint32_t fb_pa = 0u, stride = 0u, w = 0u, h = 0u;
    if (!diag_get_active_fb(&fb_pa, &stride, &w, &h) || w < 480u || h < 200u) {
        return;
    }
    ProDiagRing *ring = (ProDiagRing *)(uintptr_t)PRO_DIAG_RING_ADDR;
    uint32_t c_all = (ring->magic == PRO_DIAG_RING_MAGIC) ? ring->cache_all_calls : 0u;
    uint32_t seq   = (ring->magic == PRO_DIAG_RING_MAGIC) ? ring->write_seq : 0u;
    uint32_t *fb   = (uint32_t *)(uintptr_t)fb_pa;
    int y0 = (int)h - 28;
    diag_fill_rect(fb, stride, w, h, 8, y0, (int)w - 16, 22, diag_abgr(12, 16, 28, 235));
    char buf[64];
    char *p = diag_append_str(buf, "PRO DIAG ST=");
    p = diag_append_hex8(p, stage);
    p = diag_append_str(p, " CALL=");
    p = diag_append_hex8(p, c_all);
    p = diag_append_str(p, " SEQ=");
    (void)diag_append_hex8(p, seq);
    diag_draw_str(fb, stride, w, h, 16, y0 + 4, buf, 2, diag_abgr(255, 210, 60, 255));
    diag_clean_dcache(fb_pa + (uint32_t)y0 * stride * 4u, 24u * stride * 4u);
#else
    (void)stage;
#endif
}

DIAG_NO_NEON void gfx_pro_hw_exception_handler(uint32_t kind, const uint32_t *regs) {
#if defined(__arm__)
    /* 1. Read system state first (no exclusive ops before checking SCTLR.M|C!) */
    uint32_t sctlr = diag_read_sctlr();
    int smp_atomics = diag_mmu_dcache_on(sctlr);

    /* Claim primary crash ownership across Cores 0-3 so peer faults never clobber 0x0089FA00 */
    uint32_t already_claimed;
    if (smp_atomics) {
        already_claimed = __atomic_exchange_n(&s_crash_claimed, 1u, __ATOMIC_ACQ_REL);
    } else {
        already_claimed = s_crash_claimed;
        s_crash_claimed = 1u;
    }

    ProDiagCrash *cr = (ProDiagCrash *)(uintptr_t)PRO_DIAG_CRASH_ADDR;
    if (already_claimed != 0u) {
        uint32_t sec = smp_atomics
            ? __atomic_add_fetch(&s_secondary_faults, 1u, __ATOMIC_RELAXED)
            : ++s_secondary_faults;
        cr->secondary_faults = sec;
        diag_clean_dcache(PRO_DIAG_CRASH_ADDR + 0x7Cu, 4u);
        for (;;) {
            __asm__ volatile("wfe" ::: "memory");
        }
    }

    /* 2. Instant visual alert on primary faulting core: Rear Status LED -> SOLID RED! */
    gfx_pro_diag_set_led(2u);

    uint32_t mpidr = 0u, dfsr = 0u, dfar = 0u, ifsr = 0u, ifar = 0u, cpacr = 0u, cpsr = 0u;
    uint32_t mvfr0 = 0xDEAD0000u, mvfr1 = 0xDEAD0000u, fpexc = 0u;
    __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));
    __asm__ volatile("mrc p15, 0, %0, c0, c0, 5" : "=r"(mpidr));
    __asm__ volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(dfsr));
    __asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(dfar));
    __asm__ volatile("mrc p15, 0, %0, c5, c0, 1" : "=r"(ifsr));
    __asm__ volatile("mrc p15, 0, %0, c6, c0, 2" : "=r"(ifar));
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 2" : "=r"(cpacr));

    ProDiagRing *ring = (ProDiagRing *)(uintptr_t)PRO_DIAG_RING_ADDR;
    uint32_t ring_ok    = (ring->magic == PRO_DIAG_RING_MAGIC);
    uint32_t last_stage = ring_ok ? ring->last_stage : 0u;
    uint32_t lcdc_hits  = ring_ok ? ring->lcdc1_hits : 0u;
    uint32_t cache_all  = ring_ok ? ring->cache_all_calls : 0u;
    if (ring_ok) {
        if (smp_atomics) {
            __atomic_fetch_add(&ring->fault_count, 1u, __ATOMIC_RELAXED);
        } else {
            ring->fault_count += 1u;
        }
    }

    /* 3. Persist base crash record BEFORE attempting any vmrs (so even a nested UNDEF
     *    on vmrs leaves a complete 'CRSH' dump at 0x0089FA00; magic written LAST!). */
    cr->kind             = kind;
    cr->core_id          = mpidr & 3u;
    cr->fault_pc         = regs ? regs[15] : 0u;
    cr->spsr             = regs ? regs[13] : 0u;
    cr->dfsr             = dfsr;
    cr->dfar             = dfar;
    cr->ifsr             = ifsr;
    cr->ifar             = ifar;
    cr->last_stage       = last_stage;
    cr->lcdc1_hits       = lcdc_hits;
    cr->cache_all_calls  = cache_all;
    for (int i = 0; i < 13; i++) {
        cr->regs[i] = regs ? regs[i] : 0u;
    }
    cr->mvfr0            = mvfr0;
    cr->mvfr1            = mvfr1;
    cr->fpexc            = fpexc;
    cr->cpacr            = cpacr;
    cr->sctlr            = sctlr;
    cr->cpsr             = cpsr;
    cr->secondary_faults = smp_atomics
        ? __atomic_load_n(&s_secondary_faults, __ATOMIC_RELAXED)
        : s_secondary_faults;
    __asm__ volatile("dmb sy" ::: "memory");
    cr->magic            = PRO_DIAG_CRASH_MAGIC;
    diag_clean_dcache(PRO_DIAG_CRASH_ADDR, (uint32_t)sizeof(*cr));

    /* Only read VFP ID/control regs if CPACR grants valid PL1 access (0b01 or 0b11,
     * rejecting reserved 0b10!) to both cp10 & cp11. */
    if (((cpacr >> 20u) & 1u) != 0u && ((cpacr >> 22u) & 1u) != 0u) {
        __asm__ volatile("vmrs %0, fpexc" : "=r"(fpexc));
        __asm__ volatile("vmrs %0, mvfr0" : "=r"(mvfr0));
        __asm__ volatile("vmrs %0, mvfr1" : "=r"(mvfr1));
        cr->mvfr0 = mvfr0;
        cr->mvfr1 = mvfr1;
        cr->fpexc = fpexc;
        diag_clean_dcache(PRO_DIAG_CRASH_ADDR + 0x64u, 12u);
    }

    /* Capture banked SP/LR when interrupted mode was SVC (0x13) for crash banner. */
    uint32_t fault_sp = 0u, fault_lr = 0u;
    if ((cr->spsr & 0x1Fu) == 0x13u) {
        uint32_t saved_cpsr = 0u;
        __asm__ volatile(
            "mrs %0, cpsr\n\t"
            "cpsid if, #0x13\n\t"
            "mov %1, sp\n\t"
            "mov %2, lr\n\t"
            "msr cpsr_c, %0\n\t"
            : "=&r"(saved_cpsr), "=r"(fault_sp), "=r"(fault_lr)
            :
            : "memory"
        );
    }

    /* 4. Render bright-red crash banner directly onto active Rear LCD ABGR8888 OSD FB */
    uint32_t fb_pa = 0u, stride = 0u, w = 0u, h = 0u;
    if (diag_get_active_fb(&fb_pa, &stride, &w, &h) && w >= 480u && h >= 360u) {
        uint32_t *fb = (uint32_t *)(uintptr_t)fb_pa;
        int bx = 24, by = 24, bw = (int)w - 48, bh = 314;
        if (bw > 760) bw = 760;
        diag_fill_rect(fb, stride, w, h, bx, by, bw, bh, diag_abgr(120, 12, 16, 245));
        diag_fill_rect(fb, stride, w, h, bx, by, bw, 4, diag_abgr(255, 70, 70, 255));
        diag_fill_rect(fb, stride, w, h, bx, by + bh - 4, bw, 4, diag_abgr(255, 70, 70, 255));

        const uint32_t c_wht = diag_abgr(255, 255, 255, 255);
        const uint32_t c_ylw = diag_abgr(255, 235, 90, 255);
        char line[48];
        const char *kname = (kind == 0u) ? "UNDEF" : (kind == 1u) ? "SWI" :
                            (kind == 2u) ? "PABT"  : (kind == 3u) ? "DABT" :
                            (kind == 6u) ? "FIQ"   : "EXC";
        char *p = diag_append_str(line, "!! HW FAULT: ");
        p = diag_append_str(p, kname);
        p = diag_append_str(p, " CORE=");
        (void)diag_append_hex8(p, cr->core_id);
        diag_draw_str(fb, stride, w, h, bx + 14, by + 10, line, 2, c_ylw);

        static const char *const k_lbls[12][2] = {
            { "PC=",   " SPSR=" },
            { "DFSR=", " DFAR=" },
            { "IFSR=", " IFAR=" },
            { "M0=",   " M1="   },
            { "R0=",   " R1="   },
            { "R2=",   " R3="   },
            { "R4=",   " R5="   },
            { "R6=",   " R7="   },
            { "R8=",   " R9="   },
            { "R10=",  " R11="  },
            { "SP=",   " LR="   },
            { "ST=",   " CALL=" },
        };
        const uint32_t vals[12][2] = {
            { cr->fault_pc, cr->spsr     },
            { dfsr,         dfar         },
            { ifsr,         ifar         },
            { mvfr0,        mvfr1        },
            { cr->regs[0],  cr->regs[1]  },
            { cr->regs[2],  cr->regs[3]  },
            { cr->regs[4],  cr->regs[5]  },
            { cr->regs[6],  cr->regs[7]  },
            { cr->regs[8],  cr->regs[9]  },
            { cr->regs[10], cr->regs[11] },
            { fault_sp,     fault_lr     },
            { last_stage,   cache_all    },
        };
        for (int i = 0; i < 12; i++) {
            uint32_t col = (i == 3 || i == 11) ? c_ylw : c_wht;
            diag_draw_pair(fb, stride, w, h, bx + 14, by + 32 + i * 22,
                           k_lbls[i][0], vals[i][0], k_lbls[i][1], vals[i][1], col);
        }

        diag_clean_dcache(fb_pa + (uint32_t)by * stride * 4u, (uint32_t)bh * stride * 4u);
    }

    /* 5. Hold solid RED LED with crash banner frozen on screen (zero flash writes) */
    for (;;) {
        __asm__ volatile("wfe" ::: "memory");
    }
#else
    (void)kind;
    (void)regs;
#endif
}
