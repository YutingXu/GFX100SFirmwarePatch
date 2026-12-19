#include "pro_live_nd_dgo_hook.h"

#if defined(__arm__)
#include "pro_ab_slots.h"
#ifndef PRO_SHARED_STATE
#define PRO_SHARED_STATE __attribute__((section(".pro_shared_state")))
#endif
#else
#ifndef PRO_SHARED_STATE
#define PRO_SHARED_STATE
#endif
#endif

/* =========================================================================
 * GFX100S 2.13 Live ND & Software DGO Real-Capture Hook Implementation
 *
 * Strictly freestanding ARMv7 integer C:
 *   - ZERO NEON (0xF2/F3/F4), ZERO D16..D31/Q8..Q15
 *   - ZERO libc / *UND*, ZERO 64-bit EABI div leaks
 *   - ZERO flash writes, ZERO stock BKUP NVRAM writes
 *   - 100% fail-open stock passthrough when disarmed (default at boot!)
 * ========================================================================= */

#define PRO_MENU_ID_LIVE_ND_IDX 0u

PRO_SHARED_STATE ProLiveNdDgoState g_pro_lnd_dgo_state;
static ProLndDgoOps g_lnd_dgo_ops;

/* Weak defaults so standalone/host compilation links cleanly with 0 *UND* */
__attribute__((weak)) uint32_t gfx_pro_native_menus_get_dual_gain(void) {
    return 0u;
}

__attribute__((weak)) uint32_t gfx_pro_native_menus_get_sw_dgo(void) {
    return 0u;
}

__attribute__((weak)) uint32_t gfx_pro_native_menus_get_val(uint32_t menu_id) {
    (void)menu_id;
    return 0u;
}

/* =========================================================================
 * Freestanding Memory & Cache Helpers (Zero libc, Zero VFP/NEON)
 * ========================================================================= */

static void lnd_zero_u32(uint32_t *dst, uint32_t count) {
    for (uint32_t i = 0u; i < count; i++) {
        dst[i] = 0u;
    }
}

static inline void lnd_copy_raw16(uint16_t *dst, const uint16_t *src, uint32_t num_samples) {
    uint32_t i = 0u;
    for (; i + 4u <= num_samples; i += 4u) {
        dst[i + 0u] = src[i + 0u];
        dst[i + 1u] = src[i + 1u];
        dst[i + 2u] = src[i + 2u];
        dst[i + 3u] = src[i + 3u];
    }
    for (; i < num_samples; i++) {
        dst[i] = src[i];
    }
}

static inline void lnd_default_clean_dcache(const void *va, uint32_t size, void *user) {
    (void)user;
#if defined(__arm__)
    if (!va || size == 0u) return;
    uintptr_t start = (uintptr_t)va & ~(uintptr_t)63u;
    uintptr_t end   = ((uintptr_t)va + (uintptr_t)size + 63u) & ~(uintptr_t)63u;
    for (uintptr_t p = start; p < end; p += 64u) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(p) : "memory"); /* DCCMVAC */
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)va;
    (void)size;
#endif
}

/* Invalidate DMA-written source RAW buffer BEFORE CPU read (wrap-safe;
 * DCCIMVAC on partial head/tail lines so sibling bytes survive, DCIMVAC interior). */
static inline void lnd_inv_dma_src_dcache(void *va, uint32_t size) {
#if defined(__arm__)
    if (!va || size == 0u) return;
    uintptr_t start = (uintptr_t)va;
    uintptr_t last  = start + (uintptr_t)(size - 1u);
    if (last < start) return;
    uintptr_t first_line = start & ~(uintptr_t)63u;
    uintptr_t last_line  = last & ~(uintptr_t)63u;
    uint32_t rem = (uint32_t)((last_line - first_line) >> 6u) + 1u;
    uintptr_t cur = first_line;
    __asm__ volatile("dsb sy" ::: "memory");
    if ((start & 63u) != 0u) {
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(cur) : "memory"); /* DCCIMVAC */
        cur += 64u;
        rem--;
    }
    if (rem > 0u && (((last + 1u) & 63u) != 0u)) {
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(last_line) : "memory"); /* DCCIMVAC */
        rem--;
    }
    while (rem > 0u) {
        __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(cur) : "memory"); /* DCIMVAC */
        cur += 64u;
        rem--;
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)va;
    (void)size;
#endif
}

static inline void lnd_default_unmap_va(void *va, uint32_t size, void *user) {
    (void)user;
#if defined(__arm__)
    if (!va || size == 0u) return;
    uint32_t aln_va = (uint32_t)(uintptr_t)va & ~PRO_LND_SUPERSEC_MASK;
    uint32_t end_off = ((uint32_t)(uintptr_t)va & PRO_LND_SUPERSEC_MASK) + size;
    uint32_t aln_sz = (end_off + PRO_LND_SUPERSEC_MASK) & ~PRO_LND_SUPERSEC_MASK;
    if (aln_sz == 0u || aln_sz > 0x04000000u) return;
    /* Strictly limit L1 teardown to our 3 verified-FREE non-stock Supersection windows */
    uint32_t in_lo = (aln_va >= 0x80000000u && aln_va < 0x86000000u && (uint64_t)aln_va + aln_sz <= 0x86000000ULL);
    uint32_t in_hi = (aln_va >= 0xDC000000u && aln_va < 0xE0000000u && (uint64_t)aln_va + aln_sz <= 0xE0000000ULL);
    if (!in_lo && !in_hi) return;
    volatile uint32_t *ttbr0 = (volatile uint32_t *)(uintptr_t)0x00120000u;
    uint32_t idx0 = aln_va >> 20;
    uint32_t count = aln_sz >> 20;
    for (uint32_t i = 0u; i < count; i++) {
        ttbr0[idx0 + i] = 0u;
    }
    lnd_default_clean_dcache((const void *)(uintptr_t)(0x00120000u + (idx0 << 2)), count << 2, (void *)0);
    __asm__ volatile(
        "mcr p15, 0, %0, c8, c3, 0\n\t" /* TLBIALLIS */
        "dsb sy\n\t"
        "isb sy\n\t"
        :: "r"(0u) : "memory"
    );
#else
    (void)va;
    (void)size;
#endif
}

static inline void *lnd_default_map_pa(uint32_t va_hint, uint32_t pa_lo, uint32_t pa_hi,
                                       uint32_t size, void *user) {
    (void)user;
#if defined(__arm__)
    if (va_hint == 0u || size == 0u || size > PRO_LND_DGO_ARENA_SIZE) {
        return (void *)0;
    }
    /* Real GFX100S 2.13 silicon uses ARMv7 short-descriptor MMU (LPAE=False,
     * TTBR0=0x00120000). Stock 0x00058964 (0x00058A40..0x00058A58) preserves
     * pa_hi != 0 (Supersection bit 18) ONLY when BOTH `va` AND `size` are
     * strict 16 MiB (0x01000000) multiples! Round PA down & size up to 16 MiB
     * and return (va_hint + page_off) so we never hit the silent PA=VA trap. */
    if ((va_hint & PRO_LND_SUPERSEC_MASK) != 0u) {
        return (void *)0;
    }
    /* Reject overlap with stock's dynamic Supersection pool 0x86000000..0xDB000000 */
    if (va_hint >= 0x86000000u && va_hint < 0xDB000000u) {
        return (void *)0;
    }
    uint32_t pa_off  = pa_lo & PRO_LND_SUPERSEC_MASK;
    uint32_t aln_lo  = pa_lo & ~PRO_LND_SUPERSEC_MASK;
    uint32_t aln_sz  = (size + pa_off + PRO_LND_SUPERSEC_MASK) & ~PRO_LND_SUPERSEC_MASK;
    if (aln_sz == 0u || aln_sz > 0x04000000u) {
        return (void *)0; /* Cap per-chunk window strictly <= 64 MiB */
    }
    /* 4 GiB carry guard: 0x00058964 receives a single pa_hi word */
    if (aln_lo > (0xFFFFFFFFu - aln_sz)) {
        return (void *)0;
    }
    if (va_hint < 0x86000000u && (uint64_t)va_hint + aln_sz > 0x86000000ULL) {
        return (void *)0;
    }
    if (va_hint >= 0xDC000000u && (uint64_t)va_hint + aln_sz > 0xE0000000ULL) {
        return (void *)0;
    }
    /* Exact 9-arg ABI verified in stock v2.13 RAM @ 0x000589B8..0x000589D4
     * & callers 0x00058B5C..0x00058B80, 0x012B937C..0x012B93B4:
     *   (va, r1_ignored, pa_lo, pa_hi, size, bit0, bit1, bit2, !bit3).
     *   attr = 3 (cached RW): bit0=1, bit1=1, bit2=0, !bit3=1. */
    typedef int32_t (*lpae_map_fn_t)(uint32_t va, uint32_t r1,
                                     uint32_t pa_lo, uint32_t pa_hi,
                                     uint32_t size,
                                     uint32_t attr_b0, uint32_t attr_b1,
                                     uint32_t attr_b2, uint32_t attr_nb3);
    const uint32_t attr = 3u;
    lpae_map_fn_t fn = (lpae_map_fn_t)(uintptr_t)PRO_ADDR_STOCK_LPAE_MAP;
    if (fn(va_hint, 0u, aln_lo, pa_hi, aln_sz,
           (attr & 1u), ((attr >> 1) & 1u),
           ((attr >> 2) & 1u), (((attr ^ 8u) >> 3) & 1u)) != 0) {
        return (void *)0;
    }
    return (void *)(uintptr_t)(va_hint + pa_off);
#else
    (void)va_hint;
    (void)pa_lo;
    (void)pa_hi;
    (void)size;
    return (void *)0;
#endif
}

static inline uint32_t lnd_default_resolve_raw_in(uint32_t pool_id, void *in_key,
                                                  void *out_desc, void *user) {
    (void)user;
#if defined(__arm__)
    typedef uint32_t (*raw_resolve_fn_t)(uint32_t, void *, void *);
    raw_resolve_fn_t fn = (raw_resolve_fn_t)(uintptr_t)PRO_ADDR_STOCK_RAW_RESOLVE;
    return fn(pool_id, in_key, out_desc);
#else
    (void)pool_id; (void)in_key; (void)out_desc;
    return 0u;
#endif
}

static inline int32_t lnd_default_hcg_switch_sv10(uint32_t use_pair, void *user) {
    (void)user;
#if defined(__arm__)
    typedef int32_t (*eeprom_read_fn_t)(uint32_t idx);
    eeprom_read_fn_t fn = (eeprom_read_fn_t)(uintptr_t)PRO_ADDR_STOCK_EEPROM_READ;
    /* Exact match to 0x024F6970..0x024F6A10:
     *   flag1==1 || flag2==1 -> sxth((eeprom(0x1882) + eeprom(0x1881)) * 10)
     *   else                 -> sxth(eeprom(0x1880) * 10) */
    int32_t sum = use_pair ? (fn(0x1882u) + fn(0x1881u)) : fn(0x1880u);
    return (int32_t)((int16_t)(sum * 10));
#else
    (void)use_pair;
    return 800;
#endif
}

/* Pure-integer pow2 log2 helper: returns shift (1..6) for 2..64, else 0. */
static inline uint32_t lnd_pow2_shift(uint32_t n) {
    switch (n) {
        case 2u:  return 1u;
        case 4u:  return 2u;
        case 8u:  return 3u;
        case 16u: return 4u;
        case 32u: return 5u;
        case 64u: return 6u;
        default:  return 0u;
    }
}

static inline uint32_t lnd_clamp_pow2(uint32_t n) {
    if (n <= 2u)  return 2u;
    if (n <= 4u)  return 4u;
    if (n <= 8u)  return 8u;
    if (n <= 16u) return 16u;
    if (n <= 32u) return 32u;
    return 64u;
}

static inline uint32_t lnd_valid_pa_range(uint64_t pa, uint32_t size) {
    if (pa == 0ULL || size == 0u || size > PRO_LND_DGO_ARENA_SIZE) {
        return 0u;
    }
    if (pa > (0xFFFFFFFFFULL - (uint64_t)size)) {
        return 0u;
    }
    /* Refuse MMIO / NOR / vectors / stock RAM low window */
    if (pa < 0x10000000ULL) {
        return 0u;
    }
    return 1u;
}

/* Pure-integer unsigned reciprocal for Q16 division (zero libgcc/div64 dependency).
 * Computes round(num / den) for 1 <= den <= 65535 using 32-bit unsigned div only. */
static inline uint32_t lnd_u32_div_round(uint32_t num, uint32_t den) {
    if (den == 0u) return 0u;
    return (num + (den >> 1)) / den;
}

/* =========================================================================
 * Lifecycle & Configuration API
 * ========================================================================= */

static void lnd_bind_default_ops(void) {
    g_lnd_dgo_ops.map_pa                = lnd_default_map_pa;
    g_lnd_dgo_ops.unmap_va              = lnd_default_unmap_va;
    g_lnd_dgo_ops.clean_dcache          = lnd_default_clean_dcache;
    g_lnd_dgo_ops.stock_hcg_switch_sv10 = lnd_default_hcg_switch_sv10;
    g_lnd_dgo_ops.user                  = (void *)0;
    /* Publish sentinel LAST with release ordering so concurrent Slot B readers
     * never observe resolve_raw_in != NULL alongside NULL sibling callbacks! */
    __atomic_store_n(&g_lnd_dgo_ops.resolve_raw_in, lnd_default_resolve_raw_in, __ATOMIC_RELEASE);
}

static inline void lnd_ensure_default_ops(void) {
    if (__atomic_load_n(&g_lnd_dgo_ops.resolve_raw_in, __ATOMIC_ACQUIRE) == (void *)0) {
        lnd_bind_default_ops();
    }
}

void gfx_pro_lnd_dgo_init(void) {
    lnd_zero_u32((uint32_t *)(void *)&g_pro_lnd_dgo_state,
                 (uint32_t)(sizeof(g_pro_lnd_dgo_state) / 4u));
    g_pro_lnd_dgo_state.magic        = PRO_LND_DGO_MAGIC;
    g_pro_lnd_dgo_state.armed        = 0u;
    g_pro_lnd_dgo_state.mode         = PRO_LND_DGO_MODE_OFF;
    g_pro_lnd_dgo_state.hcg_override = -1;
    g_pro_lnd_dgo_state.va_src_hint  = PRO_LND_VA_SRC_WIN;
    g_pro_lnd_dgo_state.va_buf0_hint = PRO_LND_VA_BUF0_WIN;
    g_pro_lnd_dgo_state.va_buf1_hint = PRO_LND_VA_BUF1_WIN;
    g_pro_lnd_dgo_state.ob_level     = PRO_IMX461_OB_14B;
    g_pro_lnd_dgo_state.ev_gain_q8   = 1024u; /* +2.0 EV (ISO 100 LCG + ISO 400 HCG) */
    lnd_bind_default_ops();
}

void gfx_pro_lnd_dgo_set_ops(const ProLndDgoOps *ops) {
    if (!ops) {
        lnd_bind_default_ops();
        return;
    }
    g_lnd_dgo_ops.map_pa                = ops->map_pa ? ops->map_pa : lnd_default_map_pa;
    g_lnd_dgo_ops.unmap_va              = ops->unmap_va ? ops->unmap_va : lnd_default_unmap_va;
    g_lnd_dgo_ops.clean_dcache          = ops->clean_dcache ? ops->clean_dcache : lnd_default_clean_dcache;
    g_lnd_dgo_ops.stock_hcg_switch_sv10 = ops->stock_hcg_switch_sv10 ? ops->stock_hcg_switch_sv10 : lnd_default_hcg_switch_sv10;
    g_lnd_dgo_ops.user                  = ops->user;
    __atomic_store_n(&g_lnd_dgo_ops.resolve_raw_in,
                     ops->resolve_raw_in ? ops->resolve_raw_in : lnd_default_resolve_raw_in,
                     __ATOMIC_RELEASE);
}

uint32_t gfx_pro_lnd_dgo_arm_live_nd(uint32_t target_frames_pow2) {
    if (g_pro_lnd_dgo_state.magic != PRO_LND_DGO_MAGIC) {
        gfx_pro_lnd_dgo_init();
    }
    if (__atomic_load_n(&g_pro_lnd_dgo_state.busy, __ATOMIC_ACQUIRE) != 0u) {
        return 0u;
    }
    uint32_t n = lnd_clamp_pow2(target_frames_pow2);
    __atomic_store_n(&g_pro_lnd_dgo_state.mode, PRO_LND_DGO_MODE_LIVE_ND, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.target_frames, n, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.frames_done, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.hcg_override, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.armed, 1u, __ATOMIC_RELEASE);
    return n;
}

uint32_t gfx_pro_lnd_dgo_arm_sw_dgo(uint32_t ev_gain_q8, uint32_t ob_level) {
    if (g_pro_lnd_dgo_state.magic != PRO_LND_DGO_MAGIC) {
        gfx_pro_lnd_dgo_init();
    }
    if (__atomic_load_n(&g_pro_lnd_dgo_state.busy, __ATOMIC_ACQUIRE) != 0u) {
        return 0u;
    }
    if (ev_gain_q8 < 256u) ev_gain_q8 = 1024u;
    if (ev_gain_q8 > 4096u) ev_gain_q8 = 4096u;
    if (ob_level == 0u) ob_level = PRO_IMX461_OB_14B;
    __atomic_store_n(&g_pro_lnd_dgo_state.mode, PRO_LND_DGO_MODE_SW_DGO, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.target_frames, 2u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.frames_done, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.active_hcg_phase, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.ev_gain_q8, ev_gain_q8, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.ob_level, ob_level, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.armed, 1u, __ATOMIC_RELEASE);
    return 1u;
}

uint32_t gfx_pro_lnd_dgo_arm_live_gnd(uint32_t gnd_opt) {
    if (g_pro_lnd_dgo_state.magic != PRO_LND_DGO_MAGIC) {
        gfx_pro_lnd_dgo_init();
    }
    if (__atomic_load_n(&g_pro_lnd_dgo_state.busy, __ATOMIC_ACQUIRE) != 0u) {
        return 0u;
    }
    if (gnd_opt == PRO_LIVE_GND_OFF) {
        gfx_pro_lnd_dgo_disarm();
        return 0u;
    }
    if (gnd_opt > PRO_LIVE_GND_8_HARD) {
        return 0u;
    }
    __atomic_store_n(&g_pro_lnd_dgo_state.mode, PRO_LND_DGO_MODE_LIVE_GND, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.target_frames, gnd_opt, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.frames_done, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.active_hcg_phase, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.hcg_override, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.armed, 1u, __ATOMIC_RELEASE);
    return gnd_opt;
}

void gfx_pro_lnd_dgo_disarm(void) {
    __atomic_store_n(&g_pro_lnd_dgo_state.armed, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.mode, PRO_LND_DGO_MODE_OFF, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.frames_done, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.active_hcg_phase, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_lnd_dgo_state.hcg_override, -1, __ATOMIC_RELEASE);
}

/* =========================================================================
 * Pure-Integer Live ND & Software DGO DSP Kernels (0 NEON, 0 D16..D31, 0 div64)
 * ========================================================================= */

uint32_t pro_live_gnd_gain_q15_for_row(uint32_t row_y, uint32_t total_h, uint32_t gnd_opt) {
    if (total_h < 4u || gnd_opt == PRO_LIVE_GND_OFF || gnd_opt > PRO_LIVE_GND_8_HARD) {
        return 32768u;
    }
    uint32_t min_gain_q15 = 16384u; /* GND2: 1 stop (0.500x) */
    uint32_t is_hard = 0u;
    switch (gnd_opt) {
        case PRO_LIVE_GND_2_SOFT: min_gain_q15 = 16384u; is_hard = 0u; break;
        case PRO_LIVE_GND_4_SOFT: min_gain_q15 =  8192u; is_hard = 0u; break;
        case PRO_LIVE_GND_8_SOFT: min_gain_q15 =  4096u; is_hard = 0u; break;
        case PRO_LIVE_GND_4_HARD: min_gain_q15 =  8192u; is_hard = 1u; break;
        case PRO_LIVE_GND_8_HARD: min_gain_q15 =  4096u; is_hard = 1u; break;
        default: return 32768u;
    }
    uint32_t y_mid = total_h >> 1;
    uint32_t half_band = is_hard ? (total_h / 20u) : ((total_h * 3u) / 10u);
    if (half_band < 2u) half_band = 2u;
    uint32_t y_lo = (y_mid > half_band) ? (y_mid - half_band) : 0u;
    uint32_t y_hi = (y_mid + half_band < total_h) ? (y_mid + half_band) : (total_h - 1u);
    if (row_y <= y_lo) return min_gain_q15;
    if (row_y >= y_hi) return 32768u;

    uint32_t band = y_hi - y_lo;
    if (band == 0u) return 32768u;
    /* Pure 32-bit cubic Hermite smoothstep in Q15 (zero div64, zero NEON, zero VFP).
     * t in [0..256] -> t*t*(768 - 2*t) <= 16,777,216 (fits u32 with 256x headroom). */
    uint32_t t = ((row_y - y_lo) << 8) / band;
    if (t > 256u) t = 256u;
    uint32_t s_q15 = (t * t * (768u - 2u * t) + 256u) >> 9;
    if (s_q15 > 32768u) s_q15 = 32768u;
    return min_gain_q15 + (((32768u - min_gain_q15) * s_q15 + 16384u) >> 15);
}

uint32_t pro_live_gnd_apply_raw16(uint16_t *raw16,
                                  uint32_t start_sample,
                                  uint32_t chunk_samples,
                                  uint32_t row_samples,
                                  uint32_t total_h,
                                  uint32_t ob_level,
                                  uint32_t sat_max,
                                  uint32_t gnd_opt) {
    if (!raw16 || chunk_samples == 0u || row_samples == 0u || total_h == 0u ||
        gnd_opt == PRO_LIVE_GND_OFF || gnd_opt > PRO_LIVE_GND_8_HARD) {
        return 0u;
    }
    const uint32_t ob = ob_level;
    const uint32_t sat = (sat_max > ob) ? sat_max : PRO_IMX461_SAT_14B;

    uint32_t cur_row = start_sample / row_samples;
    uint32_t cur_col = start_sample - cur_row * row_samples;
    uint32_t pos = 0u;
    uint32_t atten_samples = 0u;

    while (pos < chunk_samples) {
        uint32_t run = row_samples - cur_col;
        if (run > (chunk_samples - pos)) {
            run = chunk_samples - pos;
        }
        uint32_t gain_q15 = pro_live_gnd_gain_q15_for_row(cur_row, total_h, gnd_opt);
        if (gain_q15 < 32768u) {
            uint32_t j = 0u;
            for (; j + 4u <= run; j += 4u) {
                uint32_t r0 = (uint32_t)raw16[pos + j + 0u];
                uint32_t r1 = (uint32_t)raw16[pos + j + 1u];
                uint32_t r2 = (uint32_t)raw16[pos + j + 2u];
                uint32_t r3 = (uint32_t)raw16[pos + j + 3u];
                uint32_t s0 = (r0 > ob) ? (ob + (((r0 - ob) * gain_q15 + 16384u) >> 15)) : r0;
                uint32_t s1 = (r1 > ob) ? (ob + (((r1 - ob) * gain_q15 + 16384u) >> 15)) : r1;
                uint32_t s2 = (r2 > ob) ? (ob + (((r2 - ob) * gain_q15 + 16384u) >> 15)) : r2;
                uint32_t s3 = (r3 > ob) ? (ob + (((r3 - ob) * gain_q15 + 16384u) >> 15)) : r3;
                raw16[pos + j + 0u] = (uint16_t)((s0 > sat) ? sat : s0);
                raw16[pos + j + 1u] = (uint16_t)((s1 > sat) ? sat : s1);
                raw16[pos + j + 2u] = (uint16_t)((s2 > sat) ? sat : s2);
                raw16[pos + j + 3u] = (uint16_t)((s3 > sat) ? sat : s3);
            }
            for (; j < run; j++) {
                uint32_t r = (uint32_t)raw16[pos + j];
                uint32_t s = (r > ob) ? (ob + (((r - ob) * gain_q15 + 16384u) >> 15)) : r;
                raw16[pos + j] = (uint16_t)((s > sat) ? sat : s);
            }
            atten_samples += run;
        }
        pos += run;
        cur_col = 0u;
        cur_row++;
    }
    return atten_samples;
}

uint32_t pro_lnd_accum_raw16(const uint16_t *cur_raw16,
                             uint32_t *accum_u32,
                             uint32_t num_samples,
                             uint32_t is_first_frame) {
    if (!cur_raw16 || !accum_u32 || num_samples == 0u) {
        return 0u;
    }
    uint32_t i = 0u;
    if (is_first_frame) {
        for (; i + 4u <= num_samples; i += 4u) {
            accum_u32[i + 0u] = (uint32_t)cur_raw16[i + 0u];
            accum_u32[i + 1u] = (uint32_t)cur_raw16[i + 1u];
            accum_u32[i + 2u] = (uint32_t)cur_raw16[i + 2u];
            accum_u32[i + 3u] = (uint32_t)cur_raw16[i + 3u];
        }
        for (; i < num_samples; i++) {
            accum_u32[i] = (uint32_t)cur_raw16[i];
        }
        return num_samples;
    }

    for (; i + 4u <= num_samples; i += 4u) {
        accum_u32[i + 0u] += (uint32_t)cur_raw16[i + 0u];
        accum_u32[i + 1u] += (uint32_t)cur_raw16[i + 1u];
        accum_u32[i + 2u] += (uint32_t)cur_raw16[i + 2u];
        accum_u32[i + 3u] += (uint32_t)cur_raw16[i + 3u];
    }
    for (; i < num_samples; i++) {
        accum_u32[i] += (uint32_t)cur_raw16[i];
    }
    return num_samples;
}

uint32_t pro_lnd_resolve_raw16_pow2(const uint32_t *accum_u32,
                                    uint16_t *out_raw16,
                                    uint32_t num_samples,
                                    uint32_t frame_count_pow2) {
    uint32_t shift = lnd_pow2_shift(frame_count_pow2);
    if (!accum_u32 || !out_raw16 || num_samples == 0u || shift == 0u) {
        return 0u;
    }
    const uint32_t half = 1u << (shift - 1u);
    uint32_t i = 0u;
    for (; i + 4u <= num_samples; i += 4u) {
        uint32_t v0 = (accum_u32[i + 0u] + half) >> shift;
        uint32_t v1 = (accum_u32[i + 1u] + half) >> shift;
        uint32_t v2 = (accum_u32[i + 2u] + half) >> shift;
        uint32_t v3 = (accum_u32[i + 3u] + half) >> shift;
        out_raw16[i + 0u] = (uint16_t)((v0 > 65535u) ? 65535u : v0);
        out_raw16[i + 1u] = (uint16_t)((v1 > 65535u) ? 65535u : v1);
        out_raw16[i + 2u] = (uint16_t)((v2 > 65535u) ? 65535u : v2);
        out_raw16[i + 3u] = (uint16_t)((v3 > 65535u) ? 65535u : v3);
    }
    for (; i < num_samples; i++) {
        uint32_t v = (accum_u32[i] + half) >> shift;
        out_raw16[i] = (uint16_t)((v > 65535u) ? 65535u : v);
    }
    return frame_count_pow2;
}

uint32_t pro_dgo_fuse_bayer16(const uint16_t *lcg_raw16,
                              const uint16_t *hcg_raw16,
                              uint16_t *dst_raw16,
                              const ProSwDgoParams *p) {
    if (!lcg_raw16 || !hcg_raw16 || !dst_raw16 || !p || p->num_samples == 0u) {
        return 0u;
    }
    const uint32_t n = p->num_samples;
    if (p->ev_gain_q8 <= 256u) {
        lnd_copy_raw16(dst_raw16, lcg_raw16, n);
        return 0u;
    }

    const uint32_t ob      = (uint32_t)p->ob_level;
    const uint32_t sat_max = (p->sat_max > ob) ? (uint32_t)p->sat_max : PRO_IMX461_SAT_14B;
    const uint32_t sig_max = sat_max - ob;
    const uint32_t inv_gain_q16 = lnd_u32_div_round(16777216u, (uint32_t)p->ev_gain_q8); /* 65536*256/ev */

    uint32_t klo = (uint32_t)p->knee_lo;
    uint32_t khi = (uint32_t)p->knee_hi;
    if (klo == 0u || klo >= sig_max) klo = (sig_max * 3u) >> 2;        /* 75% full-well above OB */
    if (khi <= klo || khi > sig_max) khi = (sig_max * 15u) >> 4;       /* 93.75% full-well above OB */
    const uint32_t knee_w = (khi > klo) ? (khi - klo) : 1u;
    /* Scale knee weight into Q8 [0..256] using 32-bit reciprocal (zero div64) */
    const uint32_t inv_knee_q16 = lnd_u32_div_round(256u * 65536u, knee_w);

    uint32_t hl_recovered = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t l_raw = (uint32_t)lcg_raw16[i];
        uint32_t h_raw = (uint32_t)hcg_raw16[i];

        /* Subtract IMX461 optical black pedestal BEFORE scaling so blacks stay neutral */
        uint32_t l_sig = (l_raw > ob) ? (l_raw - ob) : 0u;
        uint32_t h_sig = (h_raw > ob) ? (h_raw - ob) : 0u;

        uint32_t out_sig;
        if (h_sig <= klo) {
            /* Clean shadow / midtone band: pure HCG scaled down by 1/gain */
            out_sig = (h_sig * inv_gain_q16 + 32768u) >> 16;
        } else if (h_sig >= khi) {
            /* Highlight band: pure LCG (zero clipped highlight loss!) */
            out_sig = l_sig;
            hl_recovered++;
        } else {
            /* Smooth linear knee blend between scaled HCG and LCG */
            uint32_t h_sc = (h_sig * inv_gain_q16 + 32768u) >> 16;
            uint32_t w = ((h_sig - klo) * inv_knee_q16 + 32768u) >> 16;
            if (w > 256u) w = 256u;
            out_sig = (h_sc * (256u - w) + l_sig * w + 128u) >> 8;
            hl_recovered++;
        }

        uint32_t out_raw = ob + out_sig;
        dst_raw16[i] = (uint16_t)((out_raw > sat_max) ? sat_max : out_raw);
    }
    return hl_recovered;
}

/* =========================================================================
 * Hook Dispatcher 1: imx461_should_use_hcg (0x024F6964)
 * ========================================================================= */

uint32_t gfx_pro_hook_imx461_hcg(int32_t gain_sv_x10,
                                 uint32_t flag1,
                                 uint32_t flag2,
                                 uint32_t *out_override) {
    (void)flag1;
    (void)flag2;
    if (!out_override) return 0u;

    /* Fast path: strictly stock passthrough when DUAL GAIN menu == AUTO and no active override */
    int32_t explicit_ov = -1;
    uint32_t mode = PRO_LND_DGO_MODE_OFF;
    uint32_t armed = 0u;
    if (g_pro_lnd_dgo_state.magic == PRO_LND_DGO_MAGIC) {
        armed       = __atomic_load_n(&g_pro_lnd_dgo_state.armed, __ATOMIC_ACQUIRE);
        mode        = __atomic_load_n(&g_pro_lnd_dgo_state.mode, __ATOMIC_ACQUIRE);
        explicit_ov = __atomic_load_n(&g_pro_lnd_dgo_state.hcg_override, __ATOMIC_ACQUIRE);
    }

    uint32_t menu_dg = gfx_pro_native_menus_get_dual_gain();
    if (menu_dg == PRO_DUAL_GAIN_AUTO && explicit_ov < 0 &&
        !(armed != 0u && mode == PRO_LND_DGO_MODE_SW_DGO)) {
        return 0u; /* Stock passthrough */
    }

    /* Compute IMX461 safe ISO window relative to camera's calibrated EEPROM switch point */
    uint32_t use_pair = (flag1 == 1u || flag2 == 1u) ? 1u : 0u;
    lnd_ensure_default_ops();
    int32_t t_sv10 = g_lnd_dgo_ops.stock_hcg_switch_sv10(use_pair, g_lnd_dgo_ops.user);
    int32_t min_hcg_sv10 = t_sv10 - PRO_HCG_SV10_MIN_BELOW_T;
    int32_t max_lcg_sv10 = t_sv10 + PRO_HCG_SV10_MAX_ABOVE_T;

    uint32_t want_hcg = 0u;
    if (explicit_ov == 0) {
        want_hcg = 0u;
    } else if (explicit_ov == 1) {
        want_hcg = 1u;
    } else if (menu_dg == PRO_DUAL_GAIN_FORCE_LCG) {
        want_hcg = 0u;
    } else if (menu_dg == PRO_DUAL_GAIN_FORCE_HCG) {
        want_hcg = 1u;
    } else if (armed != 0u && mode == PRO_LND_DGO_MODE_SW_DGO) {
        uint32_t phase = __atomic_load_n(&g_pro_lnd_dgo_state.active_hcg_phase, __ATOMIC_ACQUIRE);
        want_hcg = (phase & 1u);
    } else {
        return 0u;
    }

    /* Safety guards: never force HCG below floor (overexposure) or LCG above ceiling (noise) */
    if (want_hcg != 0u && gain_sv_x10 < min_hcg_sv10) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.hcg_clamped, 1u, __ATOMIC_RELAXED);
        return 0u;
    }
    if (want_hcg == 0u && gain_sv_x10 > max_lcg_sv10) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.hcg_clamped, 1u, __ATOMIC_RELAXED);
        return 0u;
    }

    *out_override = want_hcg;
    if (want_hcg != 0u) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.hcg_forced_hcg, 1u, __ATOMIC_RELAXED);
    } else {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.hcg_forced_lcg, 1u, __ATOMIC_RELAXED);
    }
    return 1u;
}

/* =========================================================================
 * Hook Dispatcher 2: recbfCompressRaw (0x022F7A10)
 * ========================================================================= */

static uint32_t lnd_derive_sample_count(const ProRawBufDesc *desc) {
    if (!desc) return 0u;
    /* Stock RawBufDesc stores either (pitch_bytes, height) or (0, byte_len).
     * Never exceed full IMX461 102 MP Bayer16 footprint! */
    if (desc->pitch > 0u && desc->height > 0u) {
        uint32_t row_samples = desc->pitch >> 1;
        if (row_samples > 0u && row_samples <= PRO_IMX461_FULL_W &&
            desc->height <= PRO_IMX461_FULL_H) {
            return row_samples * desc->height;
        }
    }
    if (desc->height >= 2u && desc->height <= PRO_IMX461_FULL_RAW16_BYTES &&
        (desc->height & 1u) == 0u) {
        return desc->height >> 1;
    }
    return 0u;
}

uint32_t gfx_pro_hook_recbf_compress_raw(void *ctx) {
    if (g_pro_lnd_dgo_state.magic != PRO_LND_DGO_MAGIC ||
        __atomic_load_n(&g_pro_lnd_dgo_state.armed, __ATOMIC_ACQUIRE) == 0u ||
        !ctx) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.last_bypass_cnt, 1u, __ATOMIC_RELAXED);
        return PRO_RECBF_HOOK_PASSTHROUGH;
    }

    uint32_t mode = __atomic_load_n(&g_pro_lnd_dgo_state.mode, __ATOMIC_ACQUIRE);
    if (mode != PRO_LND_DGO_MODE_LIVE_ND &&
        mode != PRO_LND_DGO_MODE_SW_DGO &&
        mode != PRO_LND_DGO_MODE_LIVE_GND) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.last_bypass_cnt, 1u, __ATOMIC_RELAXED);
        return PRO_RECBF_HOOK_PASSTHROUGH;
    }

    /* Non-blocking atomic re-entrancy guard (never spin inside RECC task!) */
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&g_pro_lnd_dgo_state.busy, &expected, 1u, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.last_bypass_cnt, 1u, __ATOMIC_RELAXED);
        return PRO_RECBF_HOOK_PASSTHROUGH;
    }

    uint32_t rc = PRO_RECBF_HOOK_PASSTHROUGH;
    uint32_t job_addr = *(const volatile uint32_t *)ctx;
    if (job_addr < 0x00100000u) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.last_bypass_cnt, 1u, __ATOMIC_RELAXED);
        goto out_unlock;
    }

    /* Populate input uncompressed RawBufDesc @ job+0x698 via stock 0x022918AC FIRST
     * (matches 0x022F7A70..0x022F7A88 verbatim; +0x38 is compressed output, NOT input!) */
    uint32_t pool_id = *(const volatile uint32_t *)(uintptr_t)(job_addr + PRO_JOB_POOL_ID_OFF);
    void *in_key     = (void *)(uintptr_t)(job_addr + PRO_JOB_IN_KEY_OFF);
    ProRawBufDesc *desc = (ProRawBufDesc *)(uintptr_t)(job_addr + PRO_JOB_RAW_IN_DESC_OFF);
    /* Lazy slot-local ops re-bind after an A->B live swap (g_pro_lnd_dgo_state
     * persists in .pro_shared_state while g_lnd_dgo_ops stays slot-local!). */
    lnd_ensure_default_ops();

    if (g_lnd_dgo_ops.resolve_raw_in(pool_id, in_key, desc, g_lnd_dgo_ops.user) != 1u) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.last_bypass_cnt, 1u, __ATOMIC_RELAXED);
        goto out_unlock;
    }

    uint64_t src_pa = ((uint64_t)desc->pa_hi << 32) | (uint64_t)desc->pa_lo;
    uint32_t num_samples = lnd_derive_sample_count(desc);
    if (num_samples == 0u || num_samples > PRO_IMX461_FULL_SAMPLES) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.last_bypass_cnt, 1u, __ATOMIC_RELAXED);
        goto out_unlock;
    }
    uint32_t raw_bytes = num_samples * 2u;
    if (!lnd_valid_pa_range(src_pa, raw_bytes)) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.last_bypass_cnt, 1u, __ATOMIC_RELAXED);
        goto out_unlock;
    }

    uint32_t is_16b = (*(const volatile uint8_t *)(uintptr_t)(job_addr + PRO_JOB_FLAG_16B_OFF) == 2u) ? 1u : 0u;
    uint32_t va_src_h  = g_pro_lnd_dgo_state.va_src_hint;
    uint32_t va_buf0_h = g_pro_lnd_dgo_state.va_buf0_hint;
    uint32_t va_buf1_h = g_pro_lnd_dgo_state.va_buf1_hint;

    /* Chunk in exact 16 MiB Supersection steps (8,388,608 samples/chunk) so
     * every ARMv7 short-descriptor mapping fits inside our 3 verified-FREE
     * windows (0x80000000, 0x82000000, 0xDC000000) with zero stock collision! */
    if (mode == PRO_LND_DGO_MODE_LIVE_ND) {
        uint32_t target = lnd_clamp_pow2(g_pro_lnd_dgo_state.target_frames);
        uint32_t done = g_pro_lnd_dgo_state.frames_done;
        uint32_t processed = 0u;

        while (processed < num_samples) {
            uint32_t chunk_s = num_samples - processed;
            if (chunk_s > PRO_LND_CHUNK_SAMPLES) chunk_s = PRO_LND_CHUNK_SAMPLES;
            uint32_t c_raw_bytes = chunk_s * 2u;
            uint32_t c_acc_bytes = chunk_s * 4u;
            uint64_t c_src_pa   = src_pa + (uint64_t)processed * 2ULL;
            uint64_t c_acc_pa   = PRO_LND_ACCUM_PA + (uint64_t)processed * 4ULL;
            uint64_t c_out_pa   = PRO_LND_OUT_PA + (uint64_t)processed * 2ULL;

            void *src_va = g_lnd_dgo_ops.map_pa(va_src_h, (uint32_t)c_src_pa, (uint32_t)(c_src_pa >> 32),
                                                c_raw_bytes, g_lnd_dgo_ops.user);
            if (!src_va) {
                g_pro_lnd_dgo_state.frames_done = 0u;
                __atomic_add_fetch(&g_pro_lnd_dgo_state.last_map_fail, 1u, __ATOMIC_RELAXED);
                goto out_unlock;
            }
            /* Invalidate stale CPU cache lines before reading SLVS-EC DMA RAW source! */
            lnd_inv_dma_src_dcache(src_va, c_raw_bytes);
            void *accum_va = g_lnd_dgo_ops.map_pa(va_buf0_h, (uint32_t)c_acc_pa, (uint32_t)(c_acc_pa >> 32),
                                                  c_acc_bytes, g_lnd_dgo_ops.user);
            if (!accum_va) {
                g_pro_lnd_dgo_state.frames_done = 0u;
                __atomic_add_fetch(&g_pro_lnd_dgo_state.last_map_fail, 1u, __ATOMIC_RELAXED);
                if (g_lnd_dgo_ops.unmap_va) g_lnd_dgo_ops.unmap_va(src_va, c_raw_bytes, g_lnd_dgo_ops.user);
                goto out_unlock;
            }

            pro_lnd_accum_raw16((const uint16_t *)src_va, (uint32_t *)accum_va, chunk_s, (done == 0u) ? 1u : 0u);

            if (done + 1u >= target) {
                void *out_va = g_lnd_dgo_ops.map_pa(va_buf1_h, (uint32_t)c_out_pa, (uint32_t)(c_out_pa >> 32),
                                                    c_raw_bytes, g_lnd_dgo_ops.user);
                if (out_va) {
                    pro_lnd_resolve_raw16_pow2((const uint32_t *)accum_va, (uint16_t *)out_va, chunk_s, target);
                    lnd_copy_raw16((uint16_t *)src_va, (const uint16_t *)out_va, chunk_s);
                    if (g_lnd_dgo_ops.unmap_va) g_lnd_dgo_ops.unmap_va(out_va, c_raw_bytes, g_lnd_dgo_ops.user);
                } else {
                    pro_lnd_resolve_raw16_pow2((const uint32_t *)accum_va, (uint16_t *)src_va, chunk_s, target);
                }
                g_lnd_dgo_ops.clean_dcache(src_va, c_raw_bytes, g_lnd_dgo_ops.user);
            } else {
                g_lnd_dgo_ops.clean_dcache(accum_va, c_acc_bytes, g_lnd_dgo_ops.user);
            }
            if (g_lnd_dgo_ops.unmap_va) {
                g_lnd_dgo_ops.unmap_va(accum_va, c_acc_bytes, g_lnd_dgo_ops.user);
                g_lnd_dgo_ops.unmap_va(src_va, c_raw_bytes, g_lnd_dgo_ops.user);
            }
            processed += chunk_s;
        }

        g_pro_lnd_dgo_state.last_samples = num_samples;
        done++;
        if (done < target) {
            g_pro_lnd_dgo_state.frames_done = done;
            __atomic_add_fetch(&g_pro_lnd_dgo_state.last_swallow_cnt, 1u, __ATOMIC_RELAXED);
            rc = PRO_RECBF_HOOK_SWALLOW_OK;
        } else {
            g_pro_lnd_dgo_state.frames_done = 0u;
            __atomic_store_n(&g_pro_lnd_dgo_state.armed, 0u, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_lnd_dgo_state.last_resolve_cnt, 1u, __ATOMIC_RELAXED);
            rc = PRO_RECBF_HOOK_PASSTHROUGH; /* Stock writes valid .RAF + JPEG */
        }
    } else if (mode == PRO_LND_DGO_MODE_LIVE_GND) {
        uint32_t gnd_opt = __atomic_load_n(&g_pro_lnd_dgo_state.target_frames, __ATOMIC_ACQUIRE);
        if (gnd_opt == PRO_LIVE_GND_OFF || gnd_opt > PRO_LIVE_GND_8_HARD ||
            desc->pitch < 2u || desc->height < 4u) {
            __atomic_add_fetch(&g_pro_lnd_dgo_state.last_bypass_cnt, 1u, __ATOMIC_RELAXED);
            goto out_unlock;
        }
        uint32_t row_samples = desc->pitch >> 1;
        uint32_t total_h = desc->height;
        uint32_t ob_lvl = g_pro_lnd_dgo_state.ob_level
                              ? g_pro_lnd_dgo_state.ob_level
                              : (is_16b ? PRO_IMX461_OB_16B : PRO_IMX461_OB_14B);
        uint32_t sat_mx = is_16b ? PRO_IMX461_SAT_16B : PRO_IMX461_SAT_14B;
        uint32_t processed = 0u;
        uint32_t total_atten = 0u;

        while (processed < num_samples) {
            uint32_t chunk_s = num_samples - processed;
            if (chunk_s > PRO_LND_CHUNK_SAMPLES) chunk_s = PRO_LND_CHUNK_SAMPLES;
            uint32_t c_raw_bytes = chunk_s * 2u;
            uint64_t c_src_pa = src_pa + (uint64_t)processed * 2ULL;

            void *src_va = g_lnd_dgo_ops.map_pa(va_src_h, (uint32_t)c_src_pa, (uint32_t)(c_src_pa >> 32),
                                                c_raw_bytes, g_lnd_dgo_ops.user);
            if (!src_va) {
                __atomic_add_fetch(&g_pro_lnd_dgo_state.last_map_fail, 1u, __ATOMIC_RELAXED);
                goto out_unlock;
            }
            lnd_inv_dma_src_dcache(src_va, c_raw_bytes);
            total_atten += pro_live_gnd_apply_raw16((uint16_t *)src_va, processed, chunk_s,
                                                    row_samples, total_h, ob_lvl, sat_mx, gnd_opt);
            g_lnd_dgo_ops.clean_dcache(src_va, c_raw_bytes, g_lnd_dgo_ops.user);
            if (g_lnd_dgo_ops.unmap_va) {
                g_lnd_dgo_ops.unmap_va(src_va, c_raw_bytes, g_lnd_dgo_ops.user);
            }
            processed += chunk_s;
        }
        g_pro_lnd_dgo_state.last_samples  = num_samples;
        g_pro_lnd_dgo_state.last_hl_recov = total_atten;
        /* Keep LIVE GND armed across consecutive frames until user sets OFF or leaves DRIVE! */
        __atomic_add_fetch(&g_pro_lnd_dgo_state.last_resolve_cnt, 1u, __ATOMIC_RELAXED);
        rc = PRO_RECBF_HOOK_PASSTHROUGH; /* Stock writes attenuated .RAF + JPEG */
    } else {
        /* PRO_LND_DGO_MODE_SW_DGO: Frame 0 = LCG stash, Frame 1 = HCG dual-gain fuse */
        uint32_t done = g_pro_lnd_dgo_state.frames_done;
        uint32_t total_hl_rec = 0u;
        uint32_t processed = 0u;

        while (processed < num_samples) {
            uint32_t chunk_s = num_samples - processed;
            if (chunk_s > PRO_LND_CHUNK_SAMPLES) chunk_s = PRO_LND_CHUNK_SAMPLES;
            uint32_t c_raw_bytes = chunk_s * 2u;
            uint64_t c_src_pa   = src_pa + (uint64_t)processed * 2ULL;
            uint64_t c_lcg_pa   = PRO_DGO_LCG_PA + (uint64_t)processed * 2ULL;
            uint64_t c_out_pa   = PRO_DGO_OUT_PA + (uint64_t)processed * 2ULL;

            void *src_va = g_lnd_dgo_ops.map_pa(va_src_h, (uint32_t)c_src_pa, (uint32_t)(c_src_pa >> 32),
                                                c_raw_bytes, g_lnd_dgo_ops.user);
            if (!src_va) {
                g_pro_lnd_dgo_state.frames_done = 0u;
                __atomic_store_n(&g_pro_lnd_dgo_state.active_hcg_phase, 0u, __ATOMIC_RELEASE);
                __atomic_add_fetch(&g_pro_lnd_dgo_state.last_map_fail, 1u, __ATOMIC_RELAXED);
                goto out_unlock;
            }
            /* Invalidate stale CPU cache lines before reading SLVS-EC DMA RAW source! */
            lnd_inv_dma_src_dcache(src_va, c_raw_bytes);
            void *lcg_va = g_lnd_dgo_ops.map_pa(va_buf0_h, (uint32_t)c_lcg_pa, (uint32_t)(c_lcg_pa >> 32),
                                                c_raw_bytes, g_lnd_dgo_ops.user);
            if (!lcg_va) {
                g_pro_lnd_dgo_state.frames_done = 0u;
                __atomic_store_n(&g_pro_lnd_dgo_state.active_hcg_phase, 0u, __ATOMIC_RELEASE);
                __atomic_add_fetch(&g_pro_lnd_dgo_state.last_map_fail, 1u, __ATOMIC_RELAXED);
                if (g_lnd_dgo_ops.unmap_va) g_lnd_dgo_ops.unmap_va(src_va, c_raw_bytes, g_lnd_dgo_ops.user);
                goto out_unlock;
            }

            if (done == 0u) {
                lnd_copy_raw16((uint16_t *)lcg_va, (const uint16_t *)src_va, chunk_s);
                g_lnd_dgo_ops.clean_dcache(lcg_va, c_raw_bytes, g_lnd_dgo_ops.user);
            } else {
                ProSwDgoParams dp;
                dp.num_samples = chunk_s;
                dp.ob_level    = (uint16_t)(g_pro_lnd_dgo_state.ob_level
                                            ? g_pro_lnd_dgo_state.ob_level
                                            : (is_16b ? PRO_IMX461_OB_16B : PRO_IMX461_OB_14B));
                dp.sat_max     = (uint16_t)(is_16b ? PRO_IMX461_SAT_16B : PRO_IMX461_SAT_14B);
                dp.ev_gain_q8  = (uint16_t)(g_pro_lnd_dgo_state.ev_gain_q8 ? g_pro_lnd_dgo_state.ev_gain_q8 : 1024u);
                dp.knee_lo     = (uint16_t)g_pro_lnd_dgo_state.knee_lo;
                dp.knee_hi     = (uint16_t)g_pro_lnd_dgo_state.knee_hi;
                dp.reserved    = 0u;

                void *out_va = g_lnd_dgo_ops.map_pa(va_buf1_h, (uint32_t)c_out_pa, (uint32_t)(c_out_pa >> 32),
                                                    c_raw_bytes, g_lnd_dgo_ops.user);
                if (out_va) {
                    total_hl_rec += pro_dgo_fuse_bayer16((const uint16_t *)lcg_va, (const uint16_t *)src_va,
                                                         (uint16_t *)out_va, &dp);
                    lnd_copy_raw16((uint16_t *)src_va, (const uint16_t *)out_va, chunk_s);
                    if (g_lnd_dgo_ops.unmap_va) g_lnd_dgo_ops.unmap_va(out_va, c_raw_bytes, g_lnd_dgo_ops.user);
                } else {
                    total_hl_rec += pro_dgo_fuse_bayer16((const uint16_t *)lcg_va, (const uint16_t *)src_va,
                                                         (uint16_t *)src_va, &dp);
                }
                g_lnd_dgo_ops.clean_dcache(src_va, c_raw_bytes, g_lnd_dgo_ops.user);
            }
            if (g_lnd_dgo_ops.unmap_va) {
                g_lnd_dgo_ops.unmap_va(lcg_va, c_raw_bytes, g_lnd_dgo_ops.user);
                g_lnd_dgo_ops.unmap_va(src_va, c_raw_bytes, g_lnd_dgo_ops.user);
            }
            processed += chunk_s;
        }

        g_pro_lnd_dgo_state.last_samples = num_samples;
        if (done == 0u) {
            g_pro_lnd_dgo_state.frames_done = 1u;
            g_pro_lnd_dgo_state.active_hcg_phase = 1u; /* Next frame requests HCG */
            __atomic_add_fetch(&g_pro_lnd_dgo_state.last_swallow_cnt, 1u, __ATOMIC_RELAXED);
            rc = PRO_RECBF_HOOK_SWALLOW_OK;
        } else {
            g_pro_lnd_dgo_state.last_hl_recov    = total_hl_rec;
            g_pro_lnd_dgo_state.frames_done      = 0u;
            g_pro_lnd_dgo_state.active_hcg_phase = 0u;
            __atomic_store_n(&g_pro_lnd_dgo_state.armed, 0u, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pro_lnd_dgo_state.last_resolve_cnt, 1u, __ATOMIC_RELAXED);
            rc = PRO_RECBF_HOOK_PASSTHROUGH; /* Stock writes fused .RAF + JPEG */
        }
    }

out_unlock:
    __atomic_store_n(&g_pro_lnd_dgo_state.busy, 0u, __ATOMIC_RELEASE);
    return rc;
}

/* =========================================================================
 * ARMv7 Naked Trampolines (Exact ABI & Displaced Prologue Replay)
 * ========================================================================= */

#if defined(__arm__)
__attribute__((naked)) void gfx_pro_tramp_recbf_compress_raw(void) {
    __asm__ volatile(
        "push   {r0-r3, r12, lr}\n\t"
        "bl     gfx_pro_hook_recbf_compress_raw\n\t"
        "cmp    r0, #0\n\t"                   /* 0 = PASSTHROUGH, 1 = SWALLOW_OK */
        "pop    {r0-r3, r12, lr}\n\t"         /* preserves CPSR flags */
        "movne  r0, #0\n\t"                   /* return 0 on SWALLOW_OK */
        "bxne   lr\n\t"
        "push   {r4, r5, r6, r7, r11, lr}\n\t" /* exact 0x022F7A10 displaced insn */
        "ldr    pc, [pc, #-4]\n\t"
        ".word  0x022F7A14\n\t"
    );
}

__attribute__((naked)) void gfx_pro_tramp_imx461_should_use_hcg(void) {
    __asm__ volatile(
        "push   {r0-r3, r12, lr}\n\t"
        "sub    sp, sp, #8\n\t"               /* 8-byte SP aligned! */
        "mov    r3, sp\n\t"                   /* out_override */
        "bl     gfx_pro_hook_imx461_hcg\n\t"
        "cmp    r0, #0\n\t"
        "beq    1f\n\t"
        "ldr    r0, [sp]\n\t"                 /* overridden 0|1 */
        "add    sp, sp, #8\n\t"
        "add    sp, sp, #16\n\t"              /* discard saved r0-r3 */
        "pop    {r12, pc}\n\t"                /* restore r12 & return override in r0! */
        "1:\n\t"
        "add    sp, sp, #8\n\t"
        "pop    {r0-r3, r12, lr}\n\t"
        "push   {r4, r5, r11, lr}\n\t"        /* exact 0x024F6964 displaced insn */
        "ldr    pc, [pc, #-4]\n\t"
        ".word  0x024F6968\n\t"
    );
}
#endif
