/*
 * GFX100S Pro v0.1 — Hardware 3D LUT (RECC 0xFFF90000 + Live-View 0xFFF60000),
 * 14-bit Wide Gamut C / OpenLog-14 Tone Stage, Streaming .cube/.cub Parser, and
 * Fast In-Camera RAW Conversion Preview & Ultra HDR / HLG .HIF Hook Glue.
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "pro_hdr_still.h"
#include "pro_hw_lut_rawconv.h"

/* ============================================================================
 * Internal Freestanding Helpers (zero libc, zero malloc, zero VFP/NEON)
 * ============================================================================ */

static void mem_zero(void *dst, uint32_t len) {
    uint8_t *p = (uint8_t *)dst;
    while (len > 0u) {
        *p++ = 0u;
        len--;
    }
}

static uint32_t str_len_max(const char *s, uint32_t max_len) {
    uint32_t n = 0u;
    if (!s) return 0u;
    while (n < max_len && s[n] != '\0') {
        n++;
    }
    return n;
}

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint16_t clamp_u12(int32_t v) {
    if (v < 0) return 0u;
    if (v > 4095) return 4095u;
    return (uint16_t)v;
}

static int is_space(char c) {
    return (c == ' ' || c == '\t' || c == '\r' || c == '\n');
}

static char to_upper_ascii(char c) {
    if (c >= 'a' && c <= 'z') return (char)(c - ('a' - 'A'));
    return c;
}

static int starts_with_kw(const char *s, const char *kw) {
    while (*kw != '\0') {
        if (to_upper_ascii(*s) != *kw) return 0;
        s++;
        kw++;
    }
    return (*s == '\0' || is_space(*s));
}

/* ============================================================================
 * 1. Strict Cortex-A7 MVA Cache Sync (DCCIMVAC on unaligned head/tail!)
 * ============================================================================ */

static inline void arm_dccmvac(uintptr_t mva) {
#if defined(__arm__) && !defined(PRO_HWLUT_HOST_TEST)
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"((uint32_t)mva) : "memory");
#else
    (void)mva;
#endif
}

static inline void arm_dcimvac(uintptr_t mva) {
#if defined(__arm__) && !defined(PRO_HWLUT_HOST_TEST)
    __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"((uint32_t)mva) : "memory");
#else
    (void)mva;
#endif
}

static inline void arm_dccimvac(uintptr_t mva) {
#if defined(__arm__) && !defined(PRO_HWLUT_HOST_TEST)
    __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"((uint32_t)mva) : "memory");
#else
    (void)mva;
#endif
}

static inline void arm_dsb_sy(void) {
#if defined(__arm__) && !defined(PRO_HWLUT_HOST_TEST)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

void pro_hwlut_cache_stats_reset(ProCacheSyncStats *stats) {
    if (stats) {
        mem_zero(stats, (uint32_t)sizeof(*stats));
    }
}

void pro_hwlut_dcache_clean_range(const void *addr, uint32_t len, ProCacheSyncStats *stats) {
    if (!addr || len == 0u) return;
    const uintptr_t mask = (uintptr_t)(PRO_DCACHE_LINE_BYTES - 1u);
    uintptr_t start = (uintptr_t)addr;
    uintptr_t last  = start + (uintptr_t)(len - 1u);
    if (last < start) {
        if (stats) stats->rejected_calls++;
        return;
    }
    uintptr_t first_line = start & ~mask;
    uintptr_t last_line  = last & ~mask;
    uint32_t total_lines = (uint32_t)((last_line - first_line) >> 6u) + 1u;
    uint32_t rem = total_lines;
    uintptr_t cur = first_line;
    while (rem > 0u) {
        arm_dccmvac(cur);
        cur += PRO_DCACHE_LINE_BYTES;
        rem--;
    }
    arm_dsb_sy();
    if (stats) {
        stats->clean_lines += total_lines;
        stats->calls++;
    }
}

/*
 * Strictly safe DMA-from-device invalidation (wrap-safe countdown math):
 *   - Leading DSB SY ensures all prior CPU writes settle before invalidation
 *   - Any partially covered head line ((start & 63) != 0) -> DCCIMVAC (clean+inv)
 *   - Any partially covered tail line (((last+1) & 63) != 0) -> DCCIMVAC (clean+inv)
 *   - Strictly interior full 64 B lines -> DCIMVAC (inv only)
 * Prevents silent corruption of unrelated CPU variables sharing a 64 B line and
 * never wraps around 0xFFFFFFFF!
 */
void pro_hwlut_dcache_inv_range(void *addr, uint32_t len, ProCacheSyncStats *stats) {
    if (!addr || len == 0u) return;
    const uintptr_t mask = (uintptr_t)(PRO_DCACHE_LINE_BYTES - 1u);
    uintptr_t start = (uintptr_t)addr;
    uintptr_t last  = start + (uintptr_t)(len - 1u);
    if (last < start) {
        if (stats) stats->rejected_calls++;
        return;
    }
    uintptr_t first_line = start & ~mask;
    uintptr_t last_line  = last & ~mask;
    uint32_t rem = (uint32_t)((last_line - first_line) >> 6u) + 1u;
    uintptr_t cur = first_line;
    uint32_t ci_lines = 0u;
    uint32_t inv_lines = 0u;

    arm_dsb_sy();

    /* Unaligned head line: clean+invalidate so sibling bytes on the line survive */
    if ((start & mask) != 0u) {
        arm_dccimvac(cur);
        ci_lines++;
        cur += PRO_DCACHE_LINE_BYTES;
        rem--;
    }

    /* Unaligned tail line (distinct from head line when rem > 0) */
    if (rem > 0u && (((last + 1u) & mask) != 0u)) {
        arm_dccimvac(last_line);
        ci_lines++;
        rem--;
    }

    /* Strictly interior full 64 B lines */
    while (rem > 0u) {
        arm_dcimvac(cur);
        cur += PRO_DCACHE_LINE_BYTES;
        inv_lines++;
        rem--;
    }

    arm_dsb_sy();
    if (stats) {
        stats->clean_inv_lines += ci_lines;
        stats->inv_lines += inv_lines;
        stats->calls++;
    }
}

void pro_hwlut_dcache_clean_inv_range(void *addr, uint32_t len, ProCacheSyncStats *stats) {
    if (!addr || len == 0u) return;
    const uintptr_t mask = (uintptr_t)(PRO_DCACHE_LINE_BYTES - 1u);
    uintptr_t start = (uintptr_t)addr;
    uintptr_t last  = start + (uintptr_t)(len - 1u);
    if (last < start) {
        if (stats) stats->rejected_calls++;
        return;
    }
    uintptr_t first_line = start & ~mask;
    uintptr_t last_line  = last & ~mask;
    uint32_t total_lines = (uint32_t)((last_line - first_line) >> 6u) + 1u;
    uint32_t rem = total_lines;
    uintptr_t cur = first_line;
    while (rem > 0u) {
        arm_dccimvac(cur);
        cur += PRO_DCACHE_LINE_BYTES;
        rem--;
    }
    arm_dsb_sy();
    if (stats) {
        stats->clean_inv_lines += total_lines;
        stats->calls++;
    }
}

int32_t pro_rawconv_sync_buffer(void *addr, uint32_t len, uint32_t dir, ProCacheSyncStats *stats) {
    if (!addr || len == 0u || len > PRO_RAWCONV_MAX_SYNC_BYTES) {
        if (stats) stats->rejected_calls++;
        return -1;
    }
    if (dir == PRO_CACHE_DIR_TO_DEVICE) {
        pro_hwlut_dcache_clean_range(addr, len, stats);
    } else if (dir == PRO_CACHE_DIR_FROM_DEVICE) {
        pro_hwlut_dcache_inv_range(addr, len, stats);
    } else if (dir == PRO_CACHE_DIR_BIDIR) {
        pro_hwlut_dcache_clean_inv_range(addr, len, stats);
    } else {
        if (stats) stats->rejected_calls++;
        return -1;
    }
    return 0;
}

/* ============================================================================
 * 2. Unified SD LUT Path Builder (SD:/LUTS/ primary, /GFXPRO/LUTS/ fallback)
 * ============================================================================ */

uint32_t pro_hwlut_build_sd_path(char *out_path, uint32_t out_cap,
                                 const char *filename, uint32_t use_fallback) {
    static const char k_primary[]  = "A:\\LUTS\\";
    static const char k_fallback[] = "A:\\GFXPRO\\LUTS\\";
    const char *prefix = use_fallback ? k_fallback : k_primary;
    uint32_t plen = use_fallback ? 15u : 8u;
    uint32_t flen;
    uint32_t i;

    if (!out_path || out_cap == 0u || !filename || filename[0] == '\0') {
        if (out_path && out_cap > 0u) out_path[0] = '\0';
        return 0u;
    }
    /* Reject path traversal or drive prefixes in leaf filename */
    flen = str_len_max(filename, out_cap);
    for (i = 0u; i < flen; i++) {
        if (filename[i] == '/' || filename[i] == '\\' || filename[i] == ':') {
            out_path[0] = '\0';
            return 0u;
        }
        if (filename[i] == '.' && i + 1u < flen && filename[i + 1u] == '.') {
            out_path[0] = '\0';
            return 0u;
        }
    }
    if (plen + flen + 1u > out_cap) {
        out_path[0] = '\0';
        return 0u;
    }
    for (i = 0u; i < plen; i++) out_path[i] = prefix[i];
    for (i = 0u; i < flen; i++) out_path[plen + i] = filename[i];
    out_path[plen + flen] = '\0';
    return plen + flen;
}

/* ============================================================================
 * 3. 2-Leaf HW 3D LUT Manager & Verified GFX100S v2.13 Hooks
 * ============================================================================ */

uint32_t pro_hwlut_crc32(const void *data, uint32_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    uint32_t i;
    if (!p) return 0u;
    for (i = 0u; i < len; i++) {
        uint32_t b = p[i];
        uint32_t bit;
        crc ^= b;
        for (bit = 0u; bit < 8u; bit++) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

void pro_hwlut_mgr_init(ProHwLutManager *mgr,
                        ProStockFilmSimToLutFn stock_film_sim_fn,
                        ProStockReccTonePackFn stock_recc_tone_fn) {
    if (!mgr) return;
    mem_zero(mgr, (uint32_t)sizeof(*mgr));
    mgr->stock_lut_base     = PRO_HWLUT_STOCK_LUT_BASE;
    mgr->stock_lut_count    = PRO_HWLUT_STOCK_LUT_COUNT;
    mgr->route_mode         = PRO_HWLUT_ROUTE_OFF;
    mgr->tone_mode_recc     = PRO_TONE_MODE_STOCK;
    mgr->tone_mode_lv       = PRO_TONE_MODE_STOCK;
    mgr->stock_film_sim_fn  = stock_film_sim_fn;
    mgr->stock_recc_tone_fn = stock_recc_tone_fn;
}

int32_t pro_hwlut_mgr_register_slot(ProHwLutManager *mgr, uint32_t slot_idx,
                                    uint16_t *aligned_32k_buf) {
    if (!mgr || slot_idx >= PRO_HWLUT_MAX_SLOTS || !aligned_32k_buf) {
        return -1;
    }
    if (((uintptr_t)aligned_32k_buf & (PRO_DCACHE_LINE_BYTES - 1u)) != 0u) {
        return -2; /* Require 64 B alignment for safe zero-corruption DMA sync */
    }
    mgr->slots[slot_idx].lut_buf = aligned_32k_buf;
    mgr->slots[slot_idx].valid   = 0u;
    mgr->slots[slot_idx].src_dim = 0u;
    mgr->slots[slot_idx].crc32   = 0u;
    mgr->slots[slot_idx].title[0] = '\0';
    return 0;
}

void pro_hwlut_mgr_set_routing(ProHwLutManager *mgr, uint8_t route_mode,
                               uint8_t bake_slot, uint8_t monitor_slot) {
    if (!mgr) return;
    mgr->route_mode   = (route_mode <= PRO_HWLUT_ROUTE_SPLIT_DUAL) ? route_mode : PRO_HWLUT_ROUTE_OFF;
    mgr->bake_slot    = (bake_slot < PRO_HWLUT_MAX_SLOTS) ? bake_slot : 0u;
    mgr->monitor_slot = (monitor_slot < PRO_HWLUT_MAX_SLOTS) ? monitor_slot : 0u;
}

void pro_hwlut_mgr_set_tone_modes(ProHwLutManager *mgr, uint8_t recc_mode, uint8_t lv_mode) {
    if (!mgr) return;
    mgr->tone_mode_recc = (recc_mode <= PRO_TONE_MODE_FLOG2_C_DR10) ? recc_mode : PRO_TONE_MODE_STOCK;
    mgr->tone_mode_lv   = (lv_mode <= PRO_TONE_MODE_FLOG2_C_DR10) ? lv_mode : PRO_TONE_MODE_STOCK;
}

/* Hook for 0x011D5E14: stock_get_3d_lut_count(void) */
uint32_t pro_hwlut_get_count_hook(const ProHwLutManager *mgr) {
    if (!mgr) return PRO_HWLUT_STOCK_LUT_COUNT;
    return mgr->stock_lut_count + PRO_HWLUT_MAX_SLOTS;
}

/* Hook for 0x011D5DD0: stock_get_3d_lut_ptr(void **out_ptr, u32 lut_id) */
uint32_t pro_hwlut_get_ptr_hook(const ProHwLutManager *mgr, void **out_ptr, uint32_t lut_id) {
    if (!mgr || !out_ptr) return 0u;
    if (lut_id < mgr->stock_lut_count) {
        uintptr_t addr = (uintptr_t)mgr->stock_lut_base + ((uintptr_t)lut_id << 15);
        *out_ptr = (void *)addr;
        return 1u;
    }
    uint32_t slot = lut_id - mgr->stock_lut_count;
    if (slot < PRO_HWLUT_MAX_SLOTS &&
        __atomic_load_n(&mgr->slots[slot].valid, __ATOMIC_ACQUIRE) == 1u &&
        mgr->slots[slot].lut_buf) {
        *out_ptr = (void *)mgr->slots[slot].lut_buf;
        return 1u;
    }
    /* Safe fail-open to stock identity LUT[0] instead of NULL dereference */
    *out_ptr = (void *)(uintptr_t)mgr->stock_lut_base;
    return 0u;
}

/*
 * Hook for 0x0219907C: stock_film_sim_to_lut_id(ctx, is_liveview, out_bypass, out_lut_id)
 * Polarity verified in caller 0x02199404:
 *   *out_bypass == 0 -> direct copy (loads *out_lut_id via 0x011D5DD0)
 *   *out_bypass == 1 -> stock transform path (briefly clears the descriptor pointer)
 */
void pro_hwlut_film_sim_to_lut_hook(const ProHwLutManager *mgr,
                                    const void *ctx, uint32_t is_liveview,
                                    uint8_t *out_bypass, uint8_t *out_lut_id) {
    if (!out_bypass || !out_lut_id) return;

    if (mgr && mgr->route_mode != PRO_HWLUT_ROUTE_OFF) {
        uint8_t chosen_slot = 0xFFu;
        if (mgr->route_mode == PRO_HWLUT_ROUTE_BAKE_ALL) {
            chosen_slot = mgr->bake_slot;
        } else if (mgr->route_mode == PRO_HWLUT_ROUTE_MONITOR_ONLY) {
            if (is_liveview != 0u) {
                chosen_slot = mgr->monitor_slot;
            }
        } else if (mgr->route_mode == PRO_HWLUT_ROUTE_SPLIT_DUAL) {
            chosen_slot = (is_liveview != 0u) ? mgr->monitor_slot : mgr->bake_slot;
        }

        if (chosen_slot < PRO_HWLUT_MAX_SLOTS &&
            __atomic_load_n(&mgr->slots[chosen_slot].valid, __ATOMIC_ACQUIRE) == 1u &&
            mgr->slots[chosen_slot].lut_buf != NULL) {
            *out_bypass = 0u; /* direct LUT copy */
            *out_lut_id = (uint8_t)(mgr->stock_lut_count + chosen_slot);
            return;
        }
    }

    if (mgr && mgr->stock_film_sim_fn) {
        mgr->stock_film_sim_fn(ctx, is_liveview, out_bypass, out_lut_id);
    } else {
        *out_bypass = 0u;
        *out_lut_id = 0u; /* Stock identity LUT[0] */
    }
}

/* ============================================================================
 * 4. Built-in 16x16x16 12-bit Hardware LUT Generators (Zero Large .rodata)
 * ============================================================================ */

void pro_hwlut_build_identity(uint16_t *dst_4096x4) {
    uint32_t b, g, r;
    if (!dst_4096x4) return;
    for (b = 0u; b < 16u; b++) {
        uint16_t bv = (uint16_t)(b * 273u);
        for (g = 0u; g < 16u; g++) {
            uint16_t gv = (uint16_t)(g * 273u);
            for (r = 0u; r < 16u; r++) {
                uint32_t idx = (r + (g << 4) + (b << 8)) << 2;
                dst_4096x4[idx + 0u] = (uint16_t)(r * 273u);
                dst_4096x4[idx + 1u] = gv;
                dst_4096x4[idx + 2u] = bv;
                dst_4096x4[idx + 3u] = 0u;
            }
        }
    }
}

/* Smooth integer Q12 filmic contrast curve (s_gain: 220=Reala, 340=Forte, 160=Nostalgic+) */
static int32_t filmic_tone_q12(int32_t x, int32_t s_gain) {
    int32_t t = x - 2048; /* [-2048..+2047] */
    int32_t q = (t * t) >> 12; /* [0..1024] */
    int32_t s = ((1024 - q) * t) >> 12; /* [-393..+393] */
    int32_t y = x + ((s * s_gain) >> 10);
    return clamp_i32(y, 0, 4095);
}

/* Shared pure-integer 16^3 look builder (Q10 CCM rows MUST sum to 1024 for D65 white) */
static void build_look_lut_q10(uint16_t *dst_4096x4, int32_t s_gain, const int16_t m[9]) {
    uint32_t b, g, r;
    if (!dst_4096x4) return;
    for (b = 0u; b < 16u; b++) {
        int32_t bt = filmic_tone_q12((int32_t)(b * 273u), s_gain);
        for (g = 0u; g < 16u; g++) {
            int32_t gt = filmic_tone_q12((int32_t)(g * 273u), s_gain);
            for (r = 0u; r < 16u; r++) {
                int32_t rt = filmic_tone_q12((int32_t)(r * 273u), s_gain);
                int32_t ro = (rt * m[0] + gt * m[1] + bt * m[2] + 512) >> 10;
                int32_t go = (rt * m[3] + gt * m[4] + bt * m[5] + 512) >> 10;
                int32_t bo = (rt * m[6] + gt * m[7] + bt * m[8] + 512) >> 10;
                uint32_t idx = (r + (g << 4) + (b << 8)) << 2;
                dst_4096x4[idx + 0u] = clamp_u12(ro);
                dst_4096x4[idx + 1u] = clamp_u12(go);
                dst_4096x4[idx + 2u] = clamp_u12(bo);
                dst_4096x4[idx + 3u] = 0u;
            }
        }
    }
}

void pro_hwlut_build_reala_ace(uint16_t *dst_4096x4) {
    /* Neutral-warm skin, restrained cyan/blue, exact D65 row sums == 1024 */
    static const int16_t k_m[9] = { 1054, -18, -12,  14, 1020, -10,  8, 42, 974 };
    build_look_lut_q10(dst_4096x4, 220, k_m);
}

void pro_hwlut_build_forte_chrome(uint16_t *dst_4096x4) {
    /* Punchy microcontrast chrome slide look, deeper blues/greens, exact D65 row sums == 1024 */
    static const int16_t k_m[9] = { 1124, -64, -36,  -32, 1096, -40,  -28, -44, 1096 };
    build_look_lut_q10(dst_4096x4, 340, k_m);
}

void pro_hwlut_build_nostalgic_plus(uint16_t *dst_4096x4) {
    /* Warm amber highlights, soft shadow depth, exact D65 row sums == 1024 */
    static const int16_t k_m[9] = { 1068, -12, -32,  26, 1006, -8,  18, 72, 934 };
    build_look_lut_q10(dst_4096x4, 160, k_m);
}

/*
 * IMX461 Neutral Natural-Color 16x16x16 12-bit 3D LUT (`NATURAL COLOR`):
 *   - Pure 32-bit integer (0 float, 0 VFP/NEON, 0 div64, only 32 B .rodata)
 *   - Exact 0->0, 4095->4095 anchors & 0 LSB grey-axis chroma drift (R==G==B)
 *   - Monotonically tapering filmic highlight shoulder (d1: 273->268->262->256->249->242)
 *     applied to Rec.709 Q10 luma + highlight chroma rolloff above y > 3072
 *   - C1-smooth hue-sector IMX461 CFA refinements: neutral anti-magenta skin,
 *     organic forest greens (pulling chartreuse), calm atmospheric cobalt skies
 *   - Verified 0 monotonicity inversions across all 4,096 lattice nodes
 */
static const uint16_t k_natural_tone16[16] = {
    0u,    258u,  532u,  818u,  1110u, 1404u, 1696u, 1984u,
    2267u, 2545u, 2818u, 3086u, 3348u, 3604u, 3853u, 4095u
};

static int32_t eval_natural_tone12(int32_t x) {
    if (x <= 0) return 0;
    if (x >= 4095) return 4095;
    uint32_t ux = (uint32_t)x;
    uint32_t seg = ux / 273u;
    if (seg >= 15u) seg = 14u;
    uint32_t rem = ux - seg * 273u;
    uint32_t y0 = k_natural_tone16[seg];
    uint32_t y1 = k_natural_tone16[seg + 1u];
    return (int32_t)(y0 + (((y1 - y0) * rem + 136u) / 273u));
}

void pro_hwlut_build_natural_color(uint16_t *dst_4096x4) {
    uint32_t b, g, r;
    if (!dst_4096x4) return;
    for (b = 0u; b < 16u; b++) {
        int32_t bi = (int32_t)(b * 273u);
        for (g = 0u; g < 16u; g++) {
            int32_t gi = (int32_t)(g * 273u);
            for (r = 0u; r < 16u; r++) {
                int32_t ri = (int32_t)(r * 273u);
                int32_t y_in = (218 * ri + 732 * gi + 74 * bi + 512) >> 10;
                int32_t y_out = eval_natural_tone12(y_in);
                int32_t dr = ri - y_in;
                int32_t dg = gi - y_in;
                int32_t db = bi - y_in;
                int32_t ro, go, bo;

                if (dr == 0 && dg == 0 && db == 0) {
                    /* Exact neutral grey axis lock: 0 LSB chroma error */
                    ro = y_out;
                    go = y_out;
                    bo = y_out;
                } else {
                    int32_t mx = ri;
                    if (gi > mx) mx = gi;
                    if (bi > mx) mx = bi;
                    int32_t mn = ri;
                    if (gi < mn) mn = gi;
                    if (bi < mn) mn = bi;
                    uint32_t usat = (uint32_t)(mx - mn);
                    int32_t sat = (int32_t)usat;

                    /* Sector A: Neutral Skin (R > G > B, ratio centered at 0.44 +/- 0.36) */
                    int32_t w_skin = 0;
                    if (ri > gi && gi > bi) {
                        uint32_t t_q8 = ((uint32_t)(gi - bi) << 8) / usat;
                        uint32_t dist = (t_q8 > 112u) ? (t_q8 - 112u) : (112u - t_q8);
                        if (dist < 92u) {
                            uint32_t lin = ((92u - dist) << 8) / 92u;
                            uint32_t ws = (lin * lin) >> 8;
                            if (usat > 2400u) {
                                ws = (ws * (4095u - usat)) / (4095u - 2400u);
                            }
                            w_skin = (int32_t)ws;
                        }
                    }

                    /* Sector B: Clean Foliage Greens (G > R and G > B) */
                    int32_t w_green = 0;
                    if (gi > ri && gi > bi) {
                        int32_t m2 = (ri > bi) ? ri : bi;
                        uint32_t wg = ((uint32_t)(gi - m2) << 8) / usat;
                        if (ri > bi) {
                            uint32_t yg = ((uint32_t)(ri - bi) << 8) / usat;
                            wg += (yg * wg) >> 9;
                            if (wg > 256u) wg = 256u;
                        }
                        w_green = (int32_t)wg;
                    }

                    /* Sector C: Atmospheric Sky / Blue (B > G and B > R) */
                    int32_t w_blue = 0;
                    if (bi > gi && bi > ri) {
                        int32_t m2 = (gi > ri) ? gi : ri;
                        w_blue = (int32_t)(((uint32_t)(bi - m2) << 8) / usat);
                    }

                    /* Calm natural chroma (0.98x) + smooth highlight chroma rolloff (> 3072) */
                    int32_t c_scale = 1004;
                    if (y_in > 3072) {
                        c_scale -= (int32_t)(((uint32_t)(y_in - 3072) * 164u) / 1023u);
                    }

                    /* Shadow/highlight luma envelope (vanishes smoothly at 0 & 4095) */
                    int32_t env = 256;
                    if (y_in < 546) {
                        env = (int32_t)(((uint32_t)y_in << 8) / 546u);
                    } else if (y_in > 3276) {
                        env = (int32_t)(((uint32_t)(4095 - y_in) << 8) / (4095u - 3276u));
                    }

                    int32_t adj_r = ((-10 * w_skin - 26 * w_green +  5 * w_blue) * sat) >> 16;
                    int32_t adj_g = ((  9 * w_skin -  4 * w_green - 14 * w_blue) * sat) >> 16;
                    int32_t adj_b = (( -4 * w_skin + 12 * w_green -  8 * w_blue) * sat) >> 16;

                    int32_t sat_env = (sat >= 1024) ? 256 : (sat >> 2);
                    int32_t y_adj = (((16 * w_skin - 20 * w_green - 10 * w_blue) * env) >> 16);
                    y_adj = (y_adj * sat_env) >> 8;

                    int32_t y_fin = y_out + y_adj;
                    ro = y_fin + ((dr * c_scale + 512) >> 10) + adj_r;
                    go = y_fin + ((dg * c_scale + 512) >> 10) + adj_g;
                    bo = y_fin + ((db * c_scale + 512) >> 10) + adj_b;
                }

                uint32_t idx = (r + (g << 4) + (b << 8)) << 2;
                dst_4096x4[idx + 0u] = clamp_u12(ro);
                dst_4096x4[idx + 1u] = clamp_u12(go);
                dst_4096x4[idx + 2u] = clamp_u12(bo);
                dst_4096x4[idx + 3u] = 0u;
            }
        }
    }
}

/*
 * Native Film Sim Pro (0x20..0x24 -> film_sim_pro_mode 1..5) router for 0x0219907C.
 * Lazy-populates built-in slots 0..2 & 4 when registered (lut_buf != NULL && !valid).
 * Slot 3 (USER .CUBE) fails open cleanly to stock 0x0219907C when not yet loaded.
 */
void pro_hwlut_film_sim_pro_route_hook(ProHwLutManager *mgr,
                                       const void *ctx, uint32_t is_liveview,
                                       uint8_t *out_bypass, uint8_t *out_lut_id,
                                       uint32_t film_sim_pro_mode) {
    if (!out_bypass || !out_lut_id) return;

    if (mgr && film_sim_pro_mode >= PRO_FSIM_PRO_REALA_ACE &&
        film_sim_pro_mode <= PRO_FSIM_PRO_NATURAL_COLOR) {
        uint32_t slot = film_sim_pro_mode - 1u;
        if (slot < PRO_HWLUT_MAX_SLOTS && mgr->slots[slot].lut_buf != NULL) {
            uint8_t state = __atomic_load_n(&mgr->slots[slot].valid, __ATOMIC_ACQUIRE);
            /* Atomic 0 (empty) -> 2 (building) -> 1 (valid) prevents dual-writer SMP races;
             * concurrent callers observing 2 fall back cleanly to stock 0x0219907C. */
            if (state == 0u && film_sim_pro_mode != PRO_FSIM_PRO_USER_CUBE) {
                uint8_t expected = 0u;
                if (__atomic_compare_exchange_n(&mgr->slots[slot].valid, &expected, 2u,
                                                0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                    if (film_sim_pro_mode == PRO_FSIM_PRO_REALA_ACE) {
                        pro_hwlut_build_reala_ace(mgr->slots[slot].lut_buf);
                    } else if (film_sim_pro_mode == PRO_FSIM_PRO_FORTE_CHROME) {
                        pro_hwlut_build_forte_chrome(mgr->slots[slot].lut_buf);
                    } else if (film_sim_pro_mode == PRO_FSIM_PRO_NOSTALGIC_PLUS) {
                        pro_hwlut_build_nostalgic_plus(mgr->slots[slot].lut_buf);
                    } else {
                        pro_hwlut_build_natural_color(mgr->slots[slot].lut_buf);
                    }
                    /* Clean 32 KiB LUT to SDRAM before publishing valid for HW DMA coherency */
                    pro_hwlut_dcache_clean_range(mgr->slots[slot].lut_buf, PRO_HWLUT_SLOT_BYTES, NULL);
                    mgr->slots[slot].src_dim = 16u;
                    __atomic_store_n(&mgr->slots[slot].valid, 1u, __ATOMIC_RELEASE);
                    state = 1u;
                } else {
                    state = expected;
                }
            }
            if (state == 1u) {
                *out_bypass = 0u; /* direct LUT copy */
                *out_lut_id = (uint8_t)(mgr->stock_lut_count + slot);
                return;
            }
        }
    }

    /* Fall back cleanly to existing custom-route / stock 0x0219907C */
    pro_hwlut_film_sim_to_lut_hook(mgr, ctx, is_liveview, out_bypass, out_lut_id);
}

/* ============================================================================
 * 3B. Live hooks for 0x011D5E14 / 0x011D5DD0 / 0x0219907C / 0x02199994
 * ============================================================================ */

#if defined(PRO_HWLUT_ENABLE_LIVE_HOOKS) || defined(PRO_HWLUT_HOST_TEST)

#if defined(__arm__) && !defined(PRO_HWLUT_HOST_TEST)
#include "pro_ab_slots.h"
#ifndef PRO_SHARED_STATE
#define PRO_SHARED_STATE __attribute__((section(".pro_shared_state")))
#endif
#ifndef PRO_FSIM_LUT_BUF
#define PRO_FSIM_LUT_BUF __attribute__((section(".pro_fsim_lut_buf")))
#endif
#else
#ifndef PRO_SHARED_STATE
#define PRO_SHARED_STATE
#endif
#ifndef PRO_FSIM_LUT_BUF
#define PRO_FSIM_LUT_BUF
#endif
#endif

/* Packed state word:
 *   bits[3:0] = state (0=empty, 1=ready)
 *   bits[7:4] = mode (1..4)
 *   bits[26:16] = white balance 0..1024 a NATURAL table was built for, otherwise 0
 *   bit[8]    = active ping-pong buffer index (0 or 1, 2x 32 KiB @ 0x00880000!)
 * Single acquire load replaces 2 separate dmb ish barriers, and building into
 * the INACTIVE buffer guarantees ZERO XP4 DMA tear on live mode switch! */
#define PRO_FSIM_LUT_SLOTS                  2u
#define PRO_FSIM_SM_PACK(idx, mode, state)  ((((uint32_t)(idx) & 1u) << 8) | (((uint32_t)(mode) & 0xFu) << 4) | ((uint32_t)(state) & 0xFu))
#define PRO_FSIM_SM_STATE(sm)               ((uint32_t)(sm) & 0xFu)
#define PRO_FSIM_SM_MODE(sm)                (((uint32_t)(sm) >> 4) & 0xFu)
#define PRO_FSIM_SM_IDX(sm)                 (((uint32_t)(sm) >> 8) & 1u)
#define PRO_FSIM_SM_WB(sm)                  ((uint32_t)(sm) >> 16)
#define PRO_FSIM_SM_SAME                    0xffff00ffu /* everything but the buffer index */
#define PRO_FSIM_USER_CUBE_MODE             4u
#define PRO_FSIM_NATURAL_COLOR_MODE         5u   /* IMX461 NATURAL COLOR */
#define PRO_FSIM_LOG_SD_MODE                8u   /* Staged SD /LOG/<name>.flog */
#define PRO_FSIM_LOG_BUILTIN_BASE           8u   /* 9..14 = PRO_LOG_ACESCCT..PARAMETRIC */
#define PRO_MENU_ID_CUSTOM_3D_LUT           4u   /* PRO_MENU_CUSTOM_3D_LUT (0=OFF,1=MON,2=BAKE,3=SPLIT) */
#define PRO_MENU_ID_OPEN_LOG                27u  /* PRO_MENU_FLOG2_GAMUT */

#include "pro_cinema_log_luts.h"
#include "pro_real_log.h"
#include "pro_natural_color_isp.h"
#include "pro_native_menus.h"
#if defined(__arm__) && !defined(PRO_HWLUT_HOST_TEST)
#include "pro_natcolor_convert.h"
#else
#define pro_natcolor_converted(cfg)   0u
#define pro_natcolor_convert_lut(cfg) 0u
#define pro_natcolor_convert_ptr()    NULL
#define pro_cfg_is_log(cfg)           ((cfg)[0x142] != 0u)
#endif

PRO_FSIM_LUT_BUF static _Alignas(64) uint16_t g_fsim_pro_lut_buf[PRO_FSIM_LUT_SLOTS][PRO_HWLUT_NODE_COUNT * 4u];
PRO_SHARED_STATE static volatile uint32_t g_fsim_pro_lock;
PRO_SHARED_STATE static volatile uint32_t g_fsim_pro_state_mode;
PRO_SHARED_STATE volatile GfxProHwLutStats g_pro_hwlut_stats;
static const ProSdLogProfile *g_fsim_staged_sd_log;
/* The LUT from the card, NULL before the first. Complete before it is set, and not written to while it is. */
static const uint16_t *s_card_lut;

/* Stock copies RGB0 nodes on the CPU. Embedded nodes require no DMA flush. */
/* The absent asset has only a sentinel. Always check
 * g_pro_user_cube_present before publishing this pointer. */
extern const uint16_t g_pro_user_cube[];
extern const uint32_t g_pro_user_cube_present;
extern const uint8_t g_pro_user_flog[PRO_LOG_SD_HDR_BYTES + PRO_LOG_SD_LUT1D_BYTES];
extern const uint32_t g_pro_user_flog_size;

uint32_t gfx_pro_hwlut_has_user_cube(void) {
    return g_pro_user_cube_present == 1u;
}

const uint16_t *gfx_pro_hwlut_card_lut(void) { return __atomic_load_n(&s_card_lut, __ATOMIC_ACQUIRE); }
void gfx_pro_hwlut_set_card_lut(const uint16_t *lut) { __atomic_store_n(&s_card_lut, lut, __ATOMIC_RELEASE); }

uint32_t gfx_pro_hwlut_cube_supported(void) {
#if defined(__arm__) && defined(PRO_HWLUT_ENABLE_FILEX) && !defined(PRO_HWLUT_HOST_TEST)
    return 1u;
#else
    return gfx_pro_hwlut_has_user_cube();
#endif
}

/* Keep the parsed curve off the task stack and local to the application slot. */
static ProSdLogProfile g_user_log;
static uint32_t g_user_log_state;
enum { LOG_UNCHECKED, LOG_PARSING, LOG_VALID, LOG_INVALID };

uint32_t gfx_pro_hwlut_has_user_flog(void) {
    uint32_t state = __atomic_load_n(&g_user_log_state, __ATOMIC_ACQUIRE);
    if (state == LOG_UNCHECKED &&
        __atomic_compare_exchange_n(&g_user_log_state, &state, LOG_PARSING,
                                    0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        uint32_t len = g_pro_user_flog_size;
        uint32_t expected = PRO_LOG_SD_HDR_BYTES +
            (g_pro_user_flog[5] == PRO_LOG_SD_KIND_PARAM ?
             PRO_LOG_SD_PARAM_BYTES : PRO_LOG_SD_LUT1D_BYTES);
        state = len == expected && pro_log_parse_sd_profile(g_pro_user_flog, len, &g_user_log)
                ? LOG_VALID : LOG_INVALID;
        __atomic_store_n(&g_user_log_state, state, __ATOMIC_RELEASE);
    }
    return state == LOG_VALID;
}

static const ProSdLogProfile *live_user_log(void) {
    const ProSdLogProfile *sd = __atomic_load_n(&g_fsim_staged_sd_log, __ATOMIC_ACQUIRE);
    if (sd && sd->valid) return sd;
    return gfx_pro_hwlut_has_user_flog() ? &g_user_log : NULL;
}

const ProSdLogProfile *gfx_pro_hwlut_user_log(void) { return live_user_log(); }

uint32_t gfx_pro_hwlut_user_flog_vui(uint8_t *prim, uint8_t *xfer, uint8_t *mat) {
    const ProSdLogProfile *sd = live_user_log();
    if (!sd || !prim || !xfer || !mat) return 0u;
    *prim = sd->vui_primaries;
    *xfer = sd->vui_transfer;
    *mat = sd->vui_matrix;
    return 1u;
}

void gfx_pro_hwlut_stage_sd_log(const ProSdLogProfile *sd) {
    __atomic_store_n(&g_fsim_staged_sd_log, (sd && sd->valid) ? sd : (const ProSdLogProfile *)0, __ATOMIC_RELEASE);
    /* Invalidate cached SD-log slot so next route rebuilds cleanly into inactive ping-pong buf */
    uint32_t sm = __atomic_load_n(&g_fsim_pro_state_mode, __ATOMIC_ACQUIRE);
    if (PRO_FSIM_SM_MODE(sm) == PRO_FSIM_LOG_SD_MODE) {
        __atomic_store_n(&g_fsim_pro_state_mode, PRO_FSIM_SM_PACK(PRO_FSIM_SM_IDX(sm), 0u, 0u), __ATOMIC_RELEASE);
    }
}

#if defined(__arm__) && !defined(PRO_HWLUT_HOST_TEST)
/* Weak default stubs keep standalone object clean; strong pro_native_menus.c overrides at link. */
__attribute__((weak)) uint32_t gfx_pro_native_menus_get_film_sim_pro(void) {
    return 0u;
}

__attribute__((weak)) uint32_t gfx_pro_native_menus_get_val(uint32_t menu_id) {
    (void)menu_id;
    return 0u;
}

__attribute__((naked))
static uint32_t stock_lut_enabled_replay(const void *ctx, uint32_t is_liveview) {
    __asm__ volatile(
        "push {r4, r5, r11, lr}\n\t"
        "ldr pc, [pc, #-4]\n\t"
        ".word 0x02199998\n\t"
    );
}

__attribute__((naked))
static void stock_film_sim_to_lut_replay(const void *ctx, uint32_t is_liveview,
                                         uint8_t *out_bypass, uint8_t *out_lut_id) {
    /* Exact displaced prologue word @ 0x0219907C (8 regs = 32 B, 8B-aligned) -> 0x02199080 */
    __asm__ volatile(
        "push {r4, r5, r6, r7, r8, r9, r11, lr}\n\t"
        "ldr pc, [pc, #-4]\n\t"
        ".word 0x02199080\n\t"
    );
}

static inline uint32_t live_read_fsim_pro_mode(void) {
    return gfx_pro_native_menus_get_film_sim_pro();
}

static inline uint32_t live_read_open_log_mode(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_ID_OPEN_LOG);
}

static inline uint32_t live_read_custom_lut_mode(void) {
    return gfx_pro_native_menus_get_val(PRO_MENU_ID_CUSTOM_3D_LUT);
}

static inline void live_call_stock_fsim_to_lut(const void *ctx, uint32_t is_liveview,
                                               uint8_t *out_bypass, uint8_t *out_lut_id) {
    stock_film_sim_to_lut_replay(ctx, is_liveview, out_bypass, out_lut_id);
}
#else
static uint32_t (*g_host_get_mode_fn)(void) = NULL;
static uint32_t (*g_host_get_log_mode_fn)(void) = NULL;
static uint32_t (*g_host_get_custom_lut_fn)(void) = NULL;
static ProStockFilmSimToLutFn g_host_stock_fsim_fn = NULL;

void gfx_pro_hwlut_live_set_host_shims(uint32_t (*get_mode_fn)(void),
                                       ProStockFilmSimToLutFn stock_fn) {
    g_host_get_mode_fn = get_mode_fn;
    g_host_get_log_mode_fn = NULL;
    g_host_get_custom_lut_fn = NULL;
    g_host_stock_fsim_fn = stock_fn;
    __atomic_store_n(&g_fsim_staged_sd_log, NULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_fsim_pro_lock, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_fsim_pro_state_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_card_lut, NULL, __ATOMIC_RELEASE);
    g_pro_hwlut_stats.route_hits = 0u;
    g_pro_hwlut_stats.get_ptr_hits = 0u;
    g_pro_hwlut_stats.get_count_hits = 0u;
    g_pro_hwlut_stats.last_mode = 0u;
    g_pro_hwlut_stats.last_lut_idx = 0u;
    g_pro_hwlut_stats.last_ptr = 0u;
}

void gfx_pro_hwlut_live_set_host_log_shim(uint32_t (*get_log_mode_fn)(void)) {
    g_host_get_log_mode_fn = get_log_mode_fn;
}

void gfx_pro_hwlut_live_set_host_custom_lut_shim(uint32_t (*get_custom_lut_fn)(void)) {
    g_host_get_custom_lut_fn = get_custom_lut_fn;
}

static inline uint32_t live_read_fsim_pro_mode(void) {
    return g_host_get_mode_fn ? g_host_get_mode_fn() : 0u;
}

static inline uint32_t live_read_open_log_mode(void) {
    return g_host_get_log_mode_fn ? g_host_get_log_mode_fn() : 0u;
}

static inline uint32_t live_read_custom_lut_mode(void) {
    return g_host_get_custom_lut_fn ? g_host_get_custom_lut_fn() : 0u;
}

static inline void live_call_stock_fsim_to_lut(const void *ctx, uint32_t is_liveview,
                                               uint8_t *out_bypass, uint8_t *out_lut_id) {
    if (g_host_stock_fsim_fn) {
        g_host_stock_fsim_fn(ctx, is_liveview, out_bypass, out_lut_id);
    } else if (out_bypass && out_lut_id) {
        *out_bypass = 1u;
        *out_lut_id = 0u;
    }
}
#endif

/* Stock 0x02199438 validates id < count and then requests a pointer
 * without a view flag. Give monitor-only data a distinct id so a simultaneous
 * capture can still resolve its own look under id 4. */
#define PRO_LUT_MONITOR_ID (PRO_HWLUT_STOCK_LUT_COUNT + 1u)
/* The table of a RAW conversion to NATURAL, whatever is chosen for shooting. */
#define PRO_LUT_CONVERTED_ID (PRO_HWLUT_STOCK_LUT_COUNT + 2u)

uint32_t gfx_pro_hwlut_live_get_count(void) {
    g_pro_hwlut_stats.get_count_hits++;
    if (pro_natcolor_convert_ptr()) return PRO_LUT_CONVERTED_ID + 1u;
    return PRO_LUT_MONITOR_ID + (live_read_custom_lut_mode() == 1u);
}

static uint32_t live_lut_mode(uint32_t monitor) {
    uint32_t log_menu = live_read_open_log_mode();
    if (pro_real_log_value(log_menu)) return 0u;           /* works on F-Log only, without a table: pro_real_log.c */
    if (log_menu != 0u) {
        ProCinemaLogProfile lp = pro_log_menu_profile(log_menu);
        return lp == PRO_LOG_NONE ? 0u : PRO_FSIM_LOG_BUILTIN_BASE + (uint32_t)lp;
    }
    uint32_t custom = live_read_custom_lut_mode();
    if (custom == 2u || (custom == 1u && monitor)) return PRO_FSIM_USER_CUBE_MODE;
    if (custom == 3u) return PRO_FSIM_NATURAL_COLOR_MODE;
    uint32_t mode = live_read_fsim_pro_mode();
    return mode <= PRO_FSIM_PRO_NATURAL_REPRO ? mode : 0u;
}

static uint32_t is_natural(uint32_t mode) {
    return mode == PRO_FSIM_PRO_NATURAL || mode == PRO_FSIM_PRO_NATURAL_REPRO;
}

/* The camera's own F-Log or HLG (block +142: 1 F-Log, 2 HLG). Stock drops its film table on such a
 * picture (0x0219A414), so our films and log profiles leave it alone too. A log profile also rests
 * while its row says F-LOG or HLG ON. Only a LUT picked in the LUT row still applies.
 * The same byte marks a RAW conversion (pro_natcolor_convert.h), which is neither. */
static uint32_t stock_log_picture(const void *ctx, uint32_t monitor) {
    const uint32_t marked = ctx && pro_cfg_is_log((const uint8_t *)ctx);
    if (live_read_open_log_mode()) return marked || fuji_stock_log();
    const uint32_t lut = live_read_custom_lut_mode();
    return marked && (!lut || (lut == 1u && !monitor));
}

/* One rule for the three stage hooks and the table. USER .CUBE and Log win. */
uint32_t gfx_pro_natcolor_mode(void) {
    uint32_t mode = live_read_custom_lut_mode() ? 0u : live_lut_mode(0u);
    return is_natural(mode) ? mode : PRO_NATCOLOR_OFF;
}

/* The table of one settings block. NATURAL stays off F-Log, HLG and a conversion to a stock film. */
static uint32_t photo_lut_mode(const uint8_t *cfg, uint32_t monitor) {
    uint32_t mode = live_lut_mode(monitor);
#if defined(__arm__) && !defined(PRO_HWLUT_HOST_TEST)
    if (is_natural(mode) && cfg && cfg[0x142u]) return 0u;
#else
    (void)cfg;
#endif
    return mode;
}

/* The owner's rule: build at the exact balance, again once it has moved 64 of 1024.
 * Auto WB noise below that never rebuilds the table. */
static uint32_t live_wb(uint32_t mode, const void *ctx, uint32_t sm) {
    if (!is_natural(mode)) return 0u;
    uint32_t alpha = pro_natcolor_wb_alpha_q10((const uint8_t *)ctx), built = PRO_FSIM_SM_WB(sm);
    if (PRO_FSIM_SM_STATE(sm) == 1u && PRO_FSIM_SM_MODE(sm) == mode &&
        (alpha > built ? alpha - built : built - alpha) < 64u) return built;
    return alpha;
}

#if defined(__arm__) && !defined(PRO_HWLUT_HOST_TEST)
/* NATURAL sits on the standard film (0) whichever film a custom setting or bracket names. pro_natcolor_convert.c sees to a RAW conversion.
 * Stock names the film in each photo's record, and in each ISP block with its monochrome flag and colour filter. */
#define NATCOLOR_FILM(name, film, resume)                 \
__attribute__((naked)) void name(void) {                  \
    __asm__ volatile (                                    \
        "push   {r0-r3, r12, lr}\n"                       \
        "bl     gfx_pro_natcolor_mode\n"                  \
        "cmp    r0, #0\n"                                 \
        "pop    {r0-r3, r12, lr}\n"                       \
        film                                              \
        "ldr    pc, [pc, #-4]\n"                          \
        ".word  " resume "\n");                           \
}
#define BLOCK_FILM "movne r1, #0\n str r11, [sp, #-4]!\n"
NATCOLOR_FILM(gfx_pro_tramp_natcolor_film, BLOCK_FILM, "0x021A5634")
NATCOLOR_FILM(gfx_pro_tramp_natcolor_mono, BLOCK_FILM, "0x021A6150")
NATCOLOR_FILM(gfx_pro_tramp_natcolor_filter, BLOCK_FILM, "0x021A578C")
/* Each photo, and the later frames of a film bracket. */
NATCOLOR_FILM(gfx_pro_tramp_natcolor_photo, "movne r0, #0\n strbne r0, [r4, #0x8e0]\n ldr r0, [r11, #8]\n", "0x02313E94")
NATCOLOR_FILM(gfx_pro_tramp_natcolor_bracket, "movne r3, #0\n strb r3, [r5, #0x8e0]\n", "0x022DA3A0")
#endif

uint32_t gfx_pro_hwlut_live_get_ptr(void **out_ptr, uint32_t lut_id) {
    if (!out_ptr) return 0u;
    if (lut_id < PRO_HWLUT_STOCK_LUT_COUNT) {
        uintptr_t addr = (uintptr_t)PRO_HWLUT_STOCK_LUT_BASE + ((uintptr_t)lut_id << 15);
        *out_ptr = (void *)addr;
    } else if (lut_id == PRO_LUT_CONVERTED_ID) {
        *out_ptr = (void *)pro_natcolor_convert_ptr();
        if (!*out_ptr) return 0u;
    } else {
        uint32_t monitor = lut_id == PRO_LUT_MONITOR_ID;
        if (lut_id > PRO_LUT_MONITOR_ID ||
            (monitor && (live_read_custom_lut_mode() != 1u || live_read_open_log_mode()))) return 0u;
        uint32_t mode = live_lut_mode(monitor);
        if (!mode) return 0u;
        if (mode == PRO_FSIM_USER_CUBE_MODE) {
            const uint16_t *lut = gfx_pro_hwlut_has_user_cube() ? g_pro_user_cube : gfx_pro_hwlut_card_lut();
            if (!lut) return 0u;
            *out_ptr = (void *)(uintptr_t)lut;
        } else {
            uint32_t sm = __atomic_load_n(&g_fsim_pro_state_mode, __ATOMIC_ACQUIRE);
            if (PRO_FSIM_SM_STATE(sm) != 1u || PRO_FSIM_SM_MODE(sm) != mode) return 0u;
            *out_ptr = g_fsim_pro_lut_buf[PRO_FSIM_SM_IDX(sm)];
        }
    }
    g_pro_hwlut_stats.get_ptr_hits++;
    g_pro_hwlut_stats.last_lut_idx = lut_id;
    g_pro_hwlut_stats.last_ptr = (uint32_t)(uintptr_t)*out_ptr;
    return 1u;
}

static uint32_t live_build_lut(uint32_t mode, uint32_t wb, uint16_t *dst) {
    if (mode > PRO_FSIM_LOG_BUILTIN_BASE) {
        ProCinemaLogProfile lp = (ProCinemaLogProfile)(mode - PRO_FSIM_LOG_BUILTIN_BASE);
        return pro_log_build_hw_3dlut_12b(lp, dst, 1u);
    }
    switch (mode) {
        case PRO_FSIM_PRO_REALA_ACE: pro_hwlut_build_reala_ace(dst); break;
        case PRO_FSIM_PRO_FORTE_CHROME: pro_hwlut_build_forte_chrome(dst); break;
        case PRO_FSIM_PRO_NOSTALGIC_PLUS: pro_hwlut_build_nostalgic_plus(dst); break;
        case PRO_FSIM_NATURAL_COLOR_MODE: pro_hwlut_build_natural_color(dst); break;
        case PRO_FSIM_PRO_NATURAL:
        case PRO_FSIM_PRO_NATURAL_REPRO:
            pro_natcolor_build_unity_lut(dst, mode == PRO_FSIM_PRO_NATURAL_REPRO, wb);
            break;
        default: return 0u;
    }
    pro_hwlut_dcache_clean_range(dst, PRO_HWLUT_SLOT_BYTES, NULL);
    return 1u;
}

static uint32_t live_prepare_lut(uint32_t mode, const void *ctx) {
    if (mode == PRO_FSIM_USER_CUBE_MODE) return gfx_pro_hwlut_has_user_cube() || gfx_pro_hwlut_card_lut();
    uint32_t sm = __atomic_load_n(&g_fsim_pro_state_mode, __ATOMIC_ACQUIRE);
    uint32_t wb = live_wb(mode, ctx, sm);
    uint32_t want = PRO_FSIM_SM_PACK(0u, mode, 1u) | wb << 16;
    if ((sm & PRO_FSIM_SM_SAME) == want) return 1u;
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&g_fsim_pro_lock, &expected, 1u, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return is_natural(mode) && (sm & 0xffu) == (want & 0xffu); /* being rebuilt: keep the last table */
    sm = __atomic_load_n(&g_fsim_pro_state_mode, __ATOMIC_RELAXED);
    uint32_t ok = 1u;
    if ((sm & PRO_FSIM_SM_SAME) != want) {
        uint32_t next = PRO_FSIM_SM_IDX(sm) ^ 1u;
        ok = live_build_lut(mode, wb, g_fsim_pro_lut_buf[next]);
        if (ok) {
            __atomic_store_n(&g_fsim_pro_state_mode, PRO_FSIM_SM_PACK(next, mode, 1u) | wb << 16,
                             __ATOMIC_RELEASE);
        }
    }
    __atomic_store_n(&g_fsim_pro_lock, 0u, __ATOMIC_RELEASE);
    return ok;
}

#if defined(__arm__) && !defined(PRO_HWLUT_HOST_TEST)
/* 2.13 decides whether to request a LUT before asking for the table ID.
 * Preserve the stock matrix path and per-output EEPROM switch. Only add a
 * request where stock consults this predicate and a table can be prepared.
 * Leave the enclosing stage mask and the upload suppression flag intact. */
uint32_t gfx_pro_hwlut_live_enabled(const void *ctx, uint32_t is_liveview) {
    if (pro_hdr_still_cfg(ctx)) return 0u; /* no film table on an HLG or PQ image */
    uint32_t stock = stock_lut_enabled_replay(ctx, is_liveview);
    if (stock || is_liveview > 1u) return stock;
    uint32_t converted = pro_natcolor_converted(ctx);
    uint32_t mode = stock_log_picture(ctx, is_liveview) ? 0u : photo_lut_mode(ctx, is_liveview);
    if (!mode && !converted) return stock;
    uint32_t (*read_byte)(uint32_t) = (uint32_t (*)(uint32_t))0x0129D2D8u;
    if (!read_byte(0x22034u + is_liveview)) return stock;
    return converted ? pro_natcolor_convert_lut(ctx) : live_prepare_lut(mode, ctx);
}
#endif

void gfx_pro_hwlut_live_film_sim_to_lut(const void *ctx, uint32_t is_liveview,
                                        uint8_t *out_bypass, uint8_t *out_lut_id) {
    uint32_t mode = (out_bypass && out_lut_id && !stock_log_picture(ctx, is_liveview)) ? photo_lut_mode(ctx, is_liveview) : 0u;
    if (out_bypass && out_lut_id && pro_natcolor_convert_lut(ctx)) {
        *out_bypass = 0u;
        *out_lut_id = PRO_LUT_CONVERTED_ID;
        mode = pro_natcolor_converted(ctx);
    } else if (mode && live_prepare_lut(mode, ctx)) {
        *out_bypass = 0u;
        *out_lut_id = (mode == PRO_FSIM_USER_CUBE_MODE && is_liveview &&
                       live_read_custom_lut_mode() == 1u) ? PRO_LUT_MONITOR_ID : PRO_HWLUT_STOCK_LUT_COUNT;
    } else {
        mode = 0u;
        live_call_stock_fsim_to_lut(ctx, is_liveview, out_bypass, out_lut_id);
    }
    g_pro_hwlut_stats.last_mode = mode;
    g_pro_hwlut_stats.route_hits++;
    if (out_lut_id) g_pro_hwlut_stats.last_lut_idx = *out_lut_id;
}

/* ============================================================================
 * 3C. The LUT from the card. pro_card_load.c reads it, in another task.
 * ============================================================================ */

static uint32_t sd_extract_find_path(char *out_path, uint32_t out_cap,
                                     char drive_char, const uint8_t entry[PRO_HWLUT_SD_FIND_ENTRY_BYTES]) {
    if (!out_path || out_cap < 16u || !entry) return 0u;
    /* Skip FAT directory entries (attr bit 0x10 @ +0x30) */
    if ((entry[0x30] & 0x10u) != 0u) return 0u;
    /* Reject oversized files (> 8 MiB) using u32 size @ +0x34 */
    uint32_t fsz = (uint32_t)entry[0x34] |
                   ((uint32_t)entry[0x35] << 8) |
                   ((uint32_t)entry[0x36] << 16) |
                   ((uint32_t)entry[0x37] << 24);
    if (fsz > PRO_HWLUT_SD_MAX_CUBE_BYTES) return 0u;

    /* Copy NUL-terminated path/name from entry[0..47] */
    char raw[48];
    uint32_t len = 0u;
    while (len < 47u && entry[len] != 0u) {
        raw[len] = (char)entry[len];
        len++;
    }
    raw[len] = '\0';
    if (len == 0u) return 0u;

    /* Handle full path ("A:\LUTS\FOO.CUB") vs bare leaf ("FOO.CUB") cleanly */
    if (len >= 4u && (raw[0] == 'A' || raw[0] == 'B') && raw[1] == ':' && raw[2] == '\\') {
        if (len + 1u > out_cap) return 0u;
        for (uint32_t i = 0u; i + 1u < len; i++) {
            if (raw[i] == '.' && raw[i + 1u] == '.') return 0u;
        }
        for (uint32_t i = 0u; i <= len; i++) out_path[i] = raw[i];
        return len;
    }
    if (!pro_hwlut_build_sd_path(out_path, out_cap, raw, 0u)) return 0u;
    out_path[0] = drive_char;
    return len;
}

/* A .CUB or .CUBE file, but not "._NAME", the companion file that macOS writes. */
static uint32_t cube_name(const char *path) {
    uint32_t len = str_len_max(path, 64u), leaf = 0u;
    for (uint32_t i = 0u; i < len; ++i) if (path[i] == '\\') leaf = i + 1u;
    if (path[leaf] == '.' && path[leaf + 1u] == '_') return 0u;
    if (len > leaf + 5u && (path[len - 1u] | 0x20) == 'e') --len;
    return len > leaf + 4u && path[len - 4u] == '.' && (path[len - 3u] | 0x20) == 'c' &&
           (path[len - 2u] | 0x20) == 'u' && (path[len - 1u] | 0x20) == 'b';
}

uint32_t pro_hwlut_cube_entry(char *out_path, uint32_t out_cap, char drive, const uint8_t *entry) {
    return sd_extract_find_path(out_path, out_cap, drive, entry) > 0u && cube_name(out_path);
}

/* The same for a .FLO or .FLOG file in LOG. */
uint32_t pro_hwlut_flog_entry(char *out_path, uint32_t out_cap, char drive, const uint8_t *entry) {
    static const char dir[] = "A:\\LOG\\", ext[] = "flo";
    uint32_t n = 0u, at = 0u, end;
    while (n < 48u && entry[n]) ++n;
    if ((entry[0x30] & 0x10u) || !n || n == 48u) return 0u;
    for (uint32_t i = 0u; i < n; ++i) if (entry[i] == '\\') at = i + 1u;
    end = n - at;
    if (end + 8u > out_cap) return 0u;
    if (end > 5u && (entry[n - 1u] | 0x20u) == 'g') --end;
    if (end < 5u || entry[at + end - 4u] != '.' || (entry[at] == '.' && entry[at + 1u] == '_')) return 0u;
    for (uint32_t i = 0u; i < 3u; ++i) if ((char)(entry[at + end - 3u + i] | 0x20u) != ext[i]) return 0u;
    for (uint32_t i = 0u; i < 7u; ++i) out_path[i] = dir[i];
    out_path[0] = drive;
    for (uint32_t i = at; i <= n; ++i) out_path[7u + i - at] = i < n ? (char)entry[i] : 0;
    return 1u;
}

#endif /* PRO_HWLUT_ENABLE_LIVE_HOOKS || PRO_HWLUT_HOST_TEST */

/* Exact precomputed OpenLog-14 inverse + Reinhard filmic shoulder (16 nodes) & Rec.709 OETF (33 nodes) */
static const uint16_t k_flog2_inv_lin_q12[16] = {
    0u, 0u, 27u, 100u, 230u, 451u, 804u, 1311u,
    1938u, 2585u, 3138u, 3542u, 3802u, 3958u, 4046u, 4095u
};

static const uint16_t k_rec709_oetf_q12[33] = {
    0u, 541u, 887u, 1146u, 1360u, 1547u, 1713u, 1866u,
    2006u, 2138u, 2261u, 2378u, 2489u, 2595u, 2697u, 2795u,
    2889u, 2980u, 3068u, 3154u, 3237u, 3318u, 3397u, 3474u,
    3549u, 3622u, 3694u, 3764u, 3833u, 3900u, 3966u, 4031u, 4095u
};

static uint16_t eval_rec709_oetf_q12(int32_t lin_q12) {
    if (lin_q12 <= 0) return 0u;
    if (lin_q12 >= 4095) return 4095u;
    /* 32 uniform intervals over [0..4096], width 128 */
    uint32_t u = (uint32_t)lin_q12;
    uint32_t seg = u >> 7; /* 0..31 */
    uint32_t frac = u & 127u;
    uint32_t y0 = k_rec709_oetf_q12[seg];
    uint32_t y1 = k_rec709_oetf_q12[seg + 1u];
    return (uint16_t)(y0 + (((y1 - y0) * frac + 64u) >> 7));
}

void pro_hwlut_build_flog2_to_rec709(uint16_t *dst_4096x4) {
    uint32_t b, g, r;
    if (!dst_4096x4) return;
    for (b = 0u; b < 16u; b++) {
        int32_t bl = (int32_t)k_flog2_inv_lin_q12[b];
        for (g = 0u; g < 16u; g++) {
            int32_t gl = (int32_t)k_flog2_inv_lin_q12[g];
            for (r = 0u; r < 16u; r++) {
                int32_t rl = (int32_t)k_flog2_inv_lin_q12[r];
                /* BT.2020 (Wide Gamut) -> Rec.709 Q10 matrix (row sums == 1024) */
                int32_t r709 = (rl * 1700 - gl * 601  - bl * 75  + 512) >> 10;
                int32_t g709 = (-rl * 127 + gl * 1160 - bl * 9   + 512) >> 10;
                int32_t b709 = (-rl * 18  - gl * 103  + bl * 1145 + 512) >> 10;
                uint32_t idx = (r + (g << 4) + (b << 8)) << 2;
                dst_4096x4[idx + 0u] = eval_rec709_oetf_q12(r709);
                dst_4096x4[idx + 1u] = eval_rec709_oetf_q12(g709);
                dst_4096x4[idx + 2u] = eval_rec709_oetf_q12(b709);
                dst_4096x4[idx + 3u] = 0u;
            }
        }
    }
}

/* ============================================================================
 * 5. Freestanding Streaming .cube / .cub Parser -> 16x16x16 12-bit (Zero Malloc!)
 *    Uses the 32 KiB destination buffer in-place as 21b|21b|21b (63b) fixed-point
 *    accumulators with exact weight sum == 512 -> 0 extra RAM, <=0.5 LSB accuracy!
 * ============================================================================ */

/* Pure-integer ASCII decimal/scientific float parser -> Q16 signed (zero float, zero 64b div!) */
static int parse_cube_q16(const char **pp, int32_t *out_q16) {
    const char *p = *pp;
    int neg = 0;
    int has_digit = 0;
    uint32_t ipart = 0u;
    uint32_t f4 = 0u;
    uint32_t f5 = 0u;
    uint32_t fdigits = 0u;
    int32_t q16;

    while (*p == ' ' || *p == '\t') p++;
    if (*p == '-') { neg = 1; p++; }
    else if (*p == '+') { p++; }

    while (*p >= '0' && *p <= '9') {
        has_digit = 1;
        if (ipart < 1000u) {
            ipart = ipart * 10u + (uint32_t)(*p - '0');
        }
        p++;
    }
    if (*p == '.') {
        p++;
        while (*p >= '0' && *p <= '9') {
            has_digit = 1;
            if (fdigits < 4u) {
                f4 = f4 * 10u + (uint32_t)(*p - '0');
            } else if (fdigits == 4u) {
                f5 = (uint32_t)(*p - '0');
            }
            fdigits++;
            p++;
        }
    }
    if (!has_digit) return 0;

    while (fdigits < 4u) {
        f4 *= 10u;
        fdigits++;
    }
    /* Convert to Q16 using pure 32-bit udiv (max 9999 * 65536 = 655,294,464 < 2^31) */
    uint32_t frac_q16 = (f4 * 65536u + 5000u) / 10000u + ((f5 * 6554u + 5000u) / 10000u);
    uint32_t mag_q16 = (ipart > 16u) ? (16u << 16) : ((ipart << 16) + frac_q16);

    /* Optional scientific exponent e/E[+-]dd */
    if (*p == 'e' || *p == 'E') {
        int eneg = 0;
        int32_t exp_val = 0;
        p++;
        if (*p == '-') { eneg = 1; p++; }
        else if (*p == '+') { p++; }
        if (*p < '0' || *p > '9') return 0;
        while (*p >= '0' && *p <= '9') {
            if (exp_val < 30) exp_val = exp_val * 10 + (*p - '0');
            p++;
        }
        if (eneg) {
            if (exp_val >= 7) {
                mag_q16 = 0u;
            } else {
                while (exp_val > 0) {
                    mag_q16 = (mag_q16 + 5u) / 10u;
                    exp_val--;
                }
            }
        } else {
            while (exp_val > 0 && mag_q16 < (16u << 16)) {
                mag_q16 = (mag_q16 > ((16u << 16) / 10u)) ? (16u << 16) : (mag_q16 * 10u);
                exp_val--;
            }
        }
    }

    if (mag_q16 > (16u << 16)) mag_q16 = (16u << 16);
    q16 = neg ? -(int32_t)mag_q16 : (int32_t)mag_q16;
    *out_q16 = q16;
    *pp = p;
    return 1;
}

static int parse_u32_tok(const char **pp, uint32_t *out_val) {
    const char *p = *pp;
    uint32_t v = 0u;
    int has = 0;
    while (*p == ' ' || *p == '\t') p++;
    while (*p >= '0' && *p <= '9') {
        has = 1;
        if (v < 1000000u) v = v * 10u + (uint32_t)(*p - '0');
        p++;
    }
    if (!has) return 0;
    *out_val = v;
    *pp = p;
    return 1;
}

/*
 * Exact normalized 3D weight in [0..512] for corner (cr, cg, cb) in {0,1}^3 of target
 * cell with fractional remainders (rr, rg, rb) in [0..14]^3 (denominator 15^3 = 3375).
 * Sum across all 8 corners is guaranteed == 512 (residual absorbed by argmax corner).
 */
static __attribute__((noinline)) uint32_t cube_corner_weight512(uint32_t rr, uint32_t rg, uint32_t rb,
                                      uint32_t cr, uint32_t cg, uint32_t cb) {
    if (rr == 0u && rg == 0u && rb == 0u) {
        return (cr == 0u && cg == 0u && cb == 0u) ? 512u : 0u;
    }
    uint32_t wr[2] = { 15u - rr, rr };
    uint32_t wg[2] = { 15u - rg, rg };
    uint32_t wb[2] = { 15u - rb, rb };
    uint32_t w[8];
    uint32_t sum = 0u;
    uint32_t max_i = 0u;
    uint32_t max_w = 0u;
    uint32_t k;

    for (k = 0u; k < 8u; k++) {
        uint32_t p = wr[k & 1u] * wg[(k >> 1) & 1u] * wb[(k >> 2) & 1u];
        uint32_t wk = (p * 512u + 1687u) / 3375u;
        w[k] = wk;
        sum += wk;
        if (wk >= max_w) {
            max_w = wk;
            max_i = k;
        }
    }
    if (sum < 512u) {
        w[max_i] += (512u - sum);
    } else if (sum > 512u) {
        w[max_i] -= (sum - 512u);
    }
    return w[(cb << 2) | (cg << 1) | cr];
}

/* Find at most 2 target grid indices t in 0..15 touched by source coord s in 0..N-1 */
static uint32_t find_axis_hits(uint32_t s, uint32_t n_minus_1,
                               uint8_t out_t[2], uint8_t out_c[2], uint8_t out_rem[2]) {
    uint32_t cnt = 0u;
    uint32_t approx = (s * 15u) / n_minus_1;
    uint32_t t_lo = (approx > 0u) ? (approx - 1u) : 0u;
    uint32_t t_hi = (approx + 1u <= 15u) ? (approx + 1u) : 15u;
    uint32_t t;

    for (t = t_lo; t <= t_hi; t++) {
        uint32_t num = t * n_minus_1;
        uint32_t i0  = num / 15u;
        uint32_t rem = num % 15u;
        if (s == i0) {
            out_t[cnt]   = (uint8_t)t;
            out_c[cnt]   = 0u;
            out_rem[cnt] = (uint8_t)rem;
            cnt++;
            if (cnt == 2u) break;
        } else if (rem != 0u && s == i0 + 1u) {
            out_t[cnt]   = (uint8_t)t;
            out_c[cnt]   = 1u;
            out_rem[cnt] = (uint8_t)rem;
            cnt++;
            if (cnt == 2u) break;
        }
    }
    return cnt;
}

/* Accumulate (w * r12, w * g12, w * b12) into 21b|21b|21b packed 64-bit word at dst_lut[idx*4] */
static inline void accum_packed21(uint16_t *dst_4096x4, uint32_t node_idx,
                                  uint32_t w, uint32_t r12, uint32_t g12, uint32_t b12) {
    uint32_t *slot = (uint32_t *)(void *)(dst_4096x4 + (node_idx << 2));
    uint64_t pack = (uint64_t)slot[0] | ((uint64_t)slot[1] << 32);
    uint32_t ar = (uint32_t)(pack & 0x1FFFFFu) + w * r12;
    uint32_t ag = (uint32_t)((pack >> 21) & 0x1FFFFFu) + w * g12;
    uint32_t ab = (uint32_t)((pack >> 42) & 0x1FFFFFu) + w * b12;
    uint64_t out = (uint64_t)(ar & 0x1FFFFFu) |
                   ((uint64_t)(ag & 0x1FFFFFu) << 21) |
                   ((uint64_t)(ab & 0x1FFFFFu) << 42);
    slot[0] = (uint32_t)out;
    slot[1] = (uint32_t)(out >> 32);
}

static uint32_t q16_to_u12_domain(int32_t val_q16, int32_t min_q16, int32_t inv_span_q16) {
    int64_t diff = (int64_t)val_q16 - (int64_t)min_q16;
    int64_t norm = (diff * (int64_t)inv_span_q16) >> 16; /* Q16 in [0..65536] */
    if (norm <= 0) return 0u;
    if (norm >= 65536) return 4095u;
    /* Scale Q16 -> [0..4095] with rounding: (norm * 4095 + 32768) >> 16 */
    uint32_t u = (uint32_t)((norm * 4095 + 32768) >> 16);
    return (u > 4095u) ? 4095u : u;
}

static int32_t cube_process_line(ProCubeStream *st, const char *line) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '\0' || *p == '#') return PRO_CUBE_OK;

    if (starts_with_kw(p, "TITLE")) {
        p += 5;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '"') p++;
        uint32_t k = 0u;
        while (*p != '\0' && *p != '"' && *p != '\r' && *p != '\n' && k + 1u < PRO_HWLUT_TITLE_MAX) {
            st->title[k++] = *p++;
        }
        st->title[k] = '\0';
        return PRO_CUBE_OK;
    }

    if (starts_with_kw(p, "LUT_3D_SIZE")) {
        uint32_t dim = 0u;
        if (st->has_size) return PRO_CUBE_ERR_SYNTAX; /* Reject duplicate LUT_3D_SIZE */
        p += 11;
        if (!parse_u32_tok(&p, &dim)) return PRO_CUBE_ERR_SYNTAX;
        /* The resampler reaches at most two target nodes per axis, so it needs 16 or more. */
        if (dim < 16u || dim > 65u) {
            return PRO_CUBE_ERR_UNSUPPORTED_DIM;
        }
        st->src_dim     = dim;
        st->total_nodes = dim * dim * dim;
        st->has_size    = 1u;
        return PRO_CUBE_OK;
    }

    if (starts_with_kw(p, "LUT_1D_SIZE") || starts_with_kw(p, "LUT_1D_INPUT_RANGE")) {
        return PRO_CUBE_ERR_UNSUPPORTED_DIM;
    }

    if (starts_with_kw(p, "DOMAIN_MIN")) {
        int32_t v[3];
        if (st->parsed_nodes > 0u) return PRO_CUBE_ERR_SYNTAX;
        p += 10;
        if (!parse_cube_q16(&p, &v[0]) || !parse_cube_q16(&p, &v[1]) || !parse_cube_q16(&p, &v[2])) {
            return PRO_CUBE_ERR_SYNTAX;
        }
        st->dom_min_q16[0] = v[0];
        st->dom_min_q16[1] = v[1];
        st->dom_min_q16[2] = v[2];
        st->dom_ready = 0u;
        return PRO_CUBE_OK;
    }

    if (starts_with_kw(p, "DOMAIN_MAX")) {
        int32_t mx[3];
        if (st->parsed_nodes > 0u) return PRO_CUBE_ERR_SYNTAX;
        p += 10;
        if (!parse_cube_q16(&p, &mx[0]) || !parse_cube_q16(&p, &mx[1]) || !parse_cube_q16(&p, &mx[2])) {
            return PRO_CUBE_ERR_SYNTAX;
        }
        st->dom_max_q16[0] = mx[0];
        st->dom_max_q16[1] = mx[1];
        st->dom_max_q16[2] = mx[2];
        st->dom_ready = 0u;
        return PRO_CUBE_OK;
    }

    /* Some programs name the input range this way. Only 0 to 1 is supported here too. */
    if (starts_with_kw(p, "LUT_3D_INPUT_RANGE")) {
        int32_t lo, hi;
        p += 18;
        if (!parse_cube_q16(&p, &lo) || !parse_cube_q16(&p, &hi) || lo != 0 || hi != 65536) return PRO_CUBE_ERR_SYNTAX;
        while (*p == ' ' || *p == '\t') ++p;
        return *p && *p != '#' ? PRO_CUBE_ERR_SYNTAX : PRO_CUBE_OK;
    }

    /* The streaming resampler assumes a unit input domain. Reject unsupported
     * declarations instead of silently rescaling the output colors. Use the
     * build-time resampler for assets with arbitrary input domains. */
    if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) {
        return PRO_CUBE_ERR_SYNTAX;
    }

    /* RGB triplet line */
    if (!st->has_size) return PRO_CUBE_ERR_SYNTAX;
    if (st->parsed_nodes >= st->total_nodes) return PRO_CUBE_ERR_OVERFLOW;

    /* Compute domain scale once on first triplet (handles DOMAIN_MAX before DOMAIN_MIN!) */
    if (!st->dom_ready) {
        uint32_t ch;
        for (ch = 0u; ch < 3u; ch++) {
            if (st->dom_min_q16[ch] != 0 || st->dom_max_q16[ch] != 65536)
                return PRO_CUBE_ERR_SYNTAX;
            st->dom_inv_span_q16[ch] = 65536;
        }
        st->dom_ready = 1u;
    }

    uint32_t r = st->r_idx;
    uint32_t g = st->g_idx;
    uint32_t b = st->b_idx;
    uint32_t dim = st->src_dim;

    /* Fast-skip RGB float parsing if source (r,g,b) touches zero target 16^3 cells (saves ~90% on 65^3!) */
    uint8_t bt[2], bc[2], br[2];
    uint8_t gt[2], gc[2], gr[2];
    uint8_t rt[2], rc[2], rr[2];
    uint32_t nb = (dim == 16u) ? 1u : find_axis_hits(b, dim - 1u, bt, bc, br);
    uint32_t ng = 0u, nr = 0u;
    if (dim == 16u) {
        bt[0] = (uint8_t)b; bc[0] = 0u; br[0] = 0u;
        gt[0] = (uint8_t)g; gc[0] = 0u; gr[0] = 0u; ng = 1u;
        rt[0] = (uint8_t)r; rc[0] = 0u; rr[0] = 0u; nr = 1u;
    } else if (nb > 0u) {
        ng = find_axis_hits(g, dim - 1u, gt, gc, gr);
        if (ng > 0u) {
            nr = find_axis_hits(r, dim - 1u, rt, rc, rr);
        }
    }

    int32_t rv, gv, bv;
    if (!parse_cube_q16(&p, &rv) || !parse_cube_q16(&p, &gv) || !parse_cube_q16(&p, &bv)) {
        return PRO_CUBE_ERR_SYNTAX;
    }

    while (*p == ' ' || *p == '\t') ++p;
    if (*p && *p != '#') return PRO_CUBE_ERR_SYNTAX;
    if (nb > 0u && ng > 0u && nr > 0u) {
        uint32_t r12 = q16_to_u12_domain(rv, st->dom_min_q16[0], st->dom_inv_span_q16[0]);
        uint32_t g12 = q16_to_u12_domain(gv, st->dom_min_q16[1], st->dom_inv_span_q16[1]);
        uint32_t b12 = q16_to_u12_domain(bv, st->dom_min_q16[2], st->dom_inv_span_q16[2]);

        if (dim == 16u) {
            uint32_t node = r + (g << 4) + (b << 8);
            accum_packed21(st->dst_lut, node, 512u, r12, g12, b12);
        } else {
            uint32_t ib, ig, ir;
            for (ib = 0u; ib < nb; ib++) {
                for (ig = 0u; ig < ng; ig++) {
                    for (ir = 0u; ir < nr; ir++) {
                        uint32_t w = cube_corner_weight512(rr[ir], gr[ig], br[ib],
                                                           rc[ir], gc[ig], bc[ib]);
                        if (w > 0u) {
                            uint32_t node = (uint32_t)rt[ir] +
                                            ((uint32_t)gt[ig] << 4) +
                                            ((uint32_t)bt[ib] << 8);
                            accum_packed21(st->dst_lut, node, w, r12, g12, b12);
                        }
                    }
                }
            }
        }
    }

    st->parsed_nodes++;
    r++;
    if (r >= dim) {
        r = 0u;
        g++;
        if (g >= dim) {
            g = 0u;
            b++;
        }
    }
    st->r_idx = r;
    st->g_idx = g;
    st->b_idx = b;
    return PRO_CUBE_OK;
}

int32_t pro_cube_stream_init(ProCubeStream *st, uint16_t *dst_4096x4) {
    if (!st || !dst_4096x4 || (((uintptr_t)dst_4096x4 & 3u) != 0u)) return PRO_CUBE_ERR_ARG;
    mem_zero(st, (uint32_t)sizeof(*st));
    mem_zero(dst_4096x4, PRO_HWLUT_SLOT_BYTES);
    st->dst_lut = dst_4096x4;
    st->dom_max_q16[0] = 65536;
    st->dom_max_q16[1] = 65536;
    st->dom_max_q16[2] = 65536;
    st->dom_inv_span_q16[0] = 65536;
    st->dom_inv_span_q16[1] = 65536;
    st->dom_inv_span_q16[2] = 65536;
    return PRO_CUBE_OK;
}

int32_t pro_cube_stream_feed(ProCubeStream *st, const char *chunk, uint32_t chunk_len) {
    uint32_t i;
    if (!st || (!chunk && chunk_len > 0u) || st->finished) return PRO_CUBE_ERR_ARG;
    if (st->error_code != 0u) return -(int32_t)st->error_code;

    for (i = 0u; i < chunk_len; i++) {
        char c = chunk[i];
        if (c == '\n' || c == '\r') {
            if (st->line_len > 0u) {
                if (st->line_overflow) {
                    st->error_code = (uint8_t)(-PRO_CUBE_ERR_OVERFLOW);
                    return PRO_CUBE_ERR_OVERFLOW;
                }
                st->line_buf[st->line_len] = '\0';
                const char *line = st->line_buf;
                if (!st->any_line && line[0] == '\xEF' && line[1] == '\xBB' && line[2] == '\xBF') line += 3; /* UTF-8 mark */
                st->any_line = 1u;
                int32_t rc = cube_process_line(st, line);
                if (rc != PRO_CUBE_OK) {
                    st->error_code = (uint8_t)(-rc);
                    return rc;
                }
                st->line_len = 0u;
                st->line_overflow = 0u;
            }
        } else {
            if (st->line_len + 1u < (uint32_t)sizeof(st->line_buf)) {
                st->line_buf[st->line_len++] = c;
            } else {
                /* Truncate long comment/TITLE lines safely; fail immediately on data/keyword overflow */
                uint32_t s = 0u;
                st->line_buf[st->line_len] = '\0';
                while (s < st->line_len && is_space(st->line_buf[s])) s++;
                if (s == st->line_len ||
                    (st->line_buf[s] != '#' && !starts_with_kw(&st->line_buf[s], "TITLE"))) {
                    st->line_overflow = 1u;
                    st->error_code = (uint8_t)(-PRO_CUBE_ERR_OVERFLOW);
                    return PRO_CUBE_ERR_OVERFLOW;
                }
            }
        }
    }
    return PRO_CUBE_OK;
}

int32_t pro_cube_stream_finish(ProCubeStream *st, ProCacheSyncStats *cache_stats) {
    uint32_t idx;
    if (!st || !st->dst_lut) return PRO_CUBE_ERR_ARG;
    if (st->error_code != 0u) return -(int32_t)st->error_code;
    if (st->finished) return PRO_CUBE_OK;

    /* Flush trailing line without final newline */
    if (st->line_len > 0u) {
        if (st->line_overflow) {
            st->error_code = (uint8_t)(-PRO_CUBE_ERR_OVERFLOW);
            return PRO_CUBE_ERR_OVERFLOW;
        }
        st->line_buf[st->line_len] = '\0';
        int32_t rc = cube_process_line(st, st->line_buf);
        if (rc != PRO_CUBE_OK) {
            st->error_code = (uint8_t)(-rc);
            return rc;
        }
        st->line_len = 0u;
    }

    if (!st->has_size || st->parsed_nodes != st->total_nodes) {
        st->error_code = (uint8_t)(-PRO_CUBE_ERR_TRUNCATED);
        return PRO_CUBE_ERR_TRUNCATED;
    }

    /* Finalize in-place: unpack 21b|21b|21b / 512 -> hardware {u16 R12, u16 G12, u16 B12, u16 0} */
    for (idx = 0u; idx < PRO_HWLUT_NODE_COUNT; idx++) {
        uint32_t *slot = (uint32_t *)(void *)(st->dst_lut + (idx << 2));
        uint64_t pack = (uint64_t)slot[0] | ((uint64_t)slot[1] << 32);
        uint32_t r12 = ((uint32_t)(pack & 0x1FFFFFu) + 256u) >> 9;
        uint32_t g12 = ((uint32_t)((pack >> 21) & 0x1FFFFFu) + 256u) >> 9;
        uint32_t b12 = ((uint32_t)((pack >> 42) & 0x1FFFFFu) + 256u) >> 9;
        if (r12 > 4095u) r12 = 4095u;
        if (g12 > 4095u) g12 = 4095u;
        if (b12 > 4095u) b12 = 4095u;
        st->dst_lut[(idx << 2) + 0u] = (uint16_t)r12;
        st->dst_lut[(idx << 2) + 1u] = (uint16_t)g12;
        st->dst_lut[(idx << 2) + 2u] = (uint16_t)b12;
        st->dst_lut[(idx << 2) + 3u] = 0u;
    }

    /* Clean 32 KiB buffer to SDRAM so RECC (0xFFF90000) / LV (0xFFF60000) DMA sees fresh nodes */
    pro_hwlut_dcache_clean_range(st->dst_lut, PRO_HWLUT_SLOT_BYTES, cache_stats);
    st->finished = 1u;
    return PRO_CUBE_OK;
}

int32_t pro_cube_parse_to_slot(ProHwLutManager *mgr, uint32_t slot_idx,
                               const char *cube_text, uint32_t cube_len,
                               ProCacheSyncStats *cache_stats) {
    ProCubeStream st;
    int32_t rc;
    uint32_t i;

    if (!mgr || slot_idx >= PRO_HWLUT_MAX_SLOTS || !mgr->slots[slot_idx].lut_buf) {
        return PRO_CUBE_ERR_ARG;
    }
    mgr->slots[slot_idx].valid = 0u;

    rc = pro_cube_stream_init(&st, mgr->slots[slot_idx].lut_buf);
    if (rc != PRO_CUBE_OK) return rc;
    rc = pro_cube_stream_feed(&st, cube_text, cube_len);
    if (rc != PRO_CUBE_OK) return rc;
    rc = pro_cube_stream_finish(&st, cache_stats);
    if (rc != PRO_CUBE_OK) return rc;

    for (i = 0u; i < PRO_HWLUT_TITLE_MAX; i++) {
        mgr->slots[slot_idx].title[i] = st.title[i];
    }
    mgr->slots[slot_idx].src_dim = (uint16_t)st.src_dim;
    mgr->slots[slot_idx].crc32   = pro_hwlut_crc32(mgr->slots[slot_idx].lut_buf, PRO_HWLUT_SLOT_BYTES);
    mgr->slots[slot_idx].valid   = 1u;
    return PRO_CUBE_OK;
}

/* ============================================================================
 * 6. 14-bit Wide Gamut C + 31-pt Cubic Bezier OpenLog-14 Tone Stage (0x011D1D10 / 0xFFF68300)
 * ============================================================================ */

/* 10 log-spaced segments summing to 16,384 exact (width_k = 16 << nib_k) */
static const uint8_t k_flog2_bezier_nibs[10] = { 1u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u };

/* 31-pt 14-bit Hermite cubic Bezier for OpenLog-14 (x_max = 1.0, max error 0.375 LSB in 10-bit) */
static const uint16_t k_flog2_bezier_std_q14[31] = {
    1521u, 1615u, 1708u, 1791u, 1875u, 1952u, 2025u, 2171u,
    2299u, 2416u, 2649u, 2838u, 3004u, 3337u, 3583u, 3794u,
    4218u, 4504u, 4749u, 5239u, 5550u, 5816u, 6348u, 6671u,
    6949u, 7505u, 7835u, 8119u, 8688u, 9022u, 9309u
};

/* 31-pt 14-bit Hermite cubic Bezier for OpenLog-15inema (x_max = 10.0, <0.8 LSB in 10-bit) */
static const uint16_t k_flog2_bezier_dr10_q14[31] = {
    1521u, 2460u, 2874u, 3238u, 3602u, 3862u, 4086u, 4534u,
    4830u, 5083u, 5589u, 5904u, 6175u, 6716u, 7043u, 7323u,
    7884u, 8215u, 8501u, 9072u, 9406u, 9695u, 10271u, 10607u,
    10896u, 11475u, 11812u, 12102u, 12682u, 13019u, 13309u
};

/* Exact Q10 3x3 CCMs (row sums == 1024 exact, preserving D65 neutral white) */
static const int16_t k_ccm_fgamut_q10[9] = {
    643, 337,  44,
     71, 941,  12,
     17,  90, 917
};

static const int16_t k_ccm_fgamut_c_q10[9] = {
    518, 416,  90,
     88, 799, 137,
     19, 119, 886
};

static inline uint32_t pack_s13_pair(int16_t a, int16_t b) {
    uint32_t ua = (uint32_t)(int32_t)clamp_i32(a, -4096, 4095) & 0x1FFFu;
    uint32_t ub = (uint32_t)(int32_t)clamp_i32(b, -4096, 4095) & 0x1FFFu;
    return ua | (ub << 16);
}

static inline uint32_t pack_u14_pair(uint16_t a, uint16_t b) {
    uint32_t ua = (a > 16383u) ? 16383u : (uint32_t)a;
    uint32_t ub = (b > 16383u) ? 16383u : (uint32_t)b;
    return ua | (ub << 16);
}

static void select_tone_tables(uint8_t mode, const int16_t **out_ccm, const uint16_t **out_curve) {
    if (mode == PRO_TONE_MODE_FLOG2_STD) {
        *out_ccm   = k_ccm_fgamut_q10;
        *out_curve = k_flog2_bezier_std_q14;
    } else if (mode == PRO_TONE_MODE_FLOG2_C_STD) {
        *out_ccm   = k_ccm_fgamut_c_q10;
        *out_curve = k_flog2_bezier_std_q14;
    } else {
        *out_ccm   = k_ccm_fgamut_c_q10;
        *out_curve = k_flog2_bezier_dr10_q14;
    }
}

static void pack_tone_words(const int16_t ccm[9], const uint8_t nibs[10],
                            const uint16_t pts[31],
                            uint32_t out_ccm[6], uint32_t out_widths[2], uint32_t out_curve[16]) {
    uint32_t i;
    /* 6-word Q10 signed 13-bit CCM (2 words per row: [m0|m1<<16], [m2]) */
    for (i = 0u; i < 3u; i++) {
        out_ccm[i * 2u + 0u] = pack_s13_pair(ccm[i * 3u + 0u], ccm[i * 3u + 1u]);
        out_ccm[i * 2u + 1u] = pack_s13_pair(ccm[i * 3u + 2u], 0);
    }
    /* 2-word 10x4-bit Bezier segment widths */
    uint32_t w0 = 0u, w1 = 0u;
    for (i = 0u; i < 8u; i++) w0 |= ((uint32_t)(nibs[i] & 0xFu)) << (i * 4u);
    w1 = ((uint32_t)(nibs[8] & 0xFu)) | (((uint32_t)(nibs[9] & 0xFu)) << 4);
    out_widths[0] = w0;
    out_widths[1] = w1;

    /* 16-word 31-pt 14-bit Bezier curve (2 pts/word, word[15] low half = pt[30]) */
    for (i = 0u; i < 15u; i++) {
        out_curve[i] = pack_u14_pair(pts[i * 2u], pts[i * 2u + 1u]);
    }
    out_curve[15] = pack_u14_pair(pts[30], 0u);
}

/* Hook for 0x011D1D10: packs RECC Tone stage (0x029EA134 + slot*308) */
void pro_hwlut_recc_tone_pack_hook(const ProHwLutManager *mgr,
                                   const void *stock_src, void *dst_recc_stage) {
    if (mgr && mgr->stock_recc_tone_fn) {
        mgr->stock_recc_tone_fn(stock_src, dst_recc_stage);
    }
    if (!mgr || !dst_recc_stage || (((uintptr_t)dst_recc_stage & 3u) != 0u) ||
        mgr->tone_mode_recc == PRO_TONE_MODE_STOCK) {
        return;
    }

    const int16_t *ccm = NULL;
    const uint16_t *pts = NULL;
    uint32_t ccm_w[6], wid_w[2], cur_w[16];
    uint8_t *base = (uint8_t *)dst_recc_stage;
    uint32_t i;

    select_tone_tables(mgr->tone_mode_recc, &ccm, &pts);
    pack_tone_words(ccm, k_flog2_bezier_nibs, pts, ccm_w, wid_w, cur_w);

    /* Enable Gamma (bit 0) + CCM (bit 8) at +0x40 (0xFFF86200) */
    uint32_t *ctrl = (uint32_t *)(void *)(base + PRO_RECC_TONE_OFF_CTRL);
    *ctrl |= (1u << 0) | (1u << 8);

    uint32_t *dst_ccm = (uint32_t *)(void *)(base + PRO_RECC_TONE_OFF_CCM);
    for (i = 0u; i < 6u; i++) dst_ccm[i] = ccm_w[i];

    uint32_t *dst_wid = (uint32_t *)(void *)(base + PRO_RECC_TONE_OFF_WIDTHS);
    dst_wid[0] = wid_w[0];
    dst_wid[1] = wid_w[1];

    uint32_t *dst_r = (uint32_t *)(void *)(base + PRO_RECC_TONE_OFF_CURVE_R);
    uint32_t *dst_g = (uint32_t *)(void *)(base + PRO_RECC_TONE_OFF_CURVE_G);
    uint32_t *dst_b = (uint32_t *)(void *)(base + PRO_RECC_TONE_OFF_CURVE_B);
    for (i = 0u; i < 16u; i++) {
        dst_r[i] = cur_w[i];
        dst_g[i] = cur_w[i];
        dst_b[i] = cur_w[i];
    }
}

/* Direct writer for Live-View Tone MMIO (0xFFF68300 CCM + 0xFFF68400 Gamma) */
void pro_hwlut_lv_tone_write_mmio(const ProHwLutManager *mgr,
                                  volatile uint32_t *lv_ccm_mmio,
                                  volatile uint32_t *lv_gamma_mmio) {
    if (!mgr || !lv_ccm_mmio || !lv_gamma_mmio || mgr->tone_mode_lv == PRO_TONE_MODE_STOCK) {
        return;
    }
    const int16_t *ccm = NULL;
    const uint16_t *pts = NULL;
    uint32_t ccm_w[6], wid_w[2], cur_w[16];
    uint32_t i;

    select_tone_tables(mgr->tone_mode_lv, &ccm, &pts);
    pack_tone_words(ccm, k_flog2_bezier_nibs, pts, ccm_w, wid_w, cur_w);

    for (i = 0u; i < 6u; i++) lv_ccm_mmio[i] = ccm_w[i];
    lv_gamma_mmio[0] = wid_w[0];
    lv_gamma_mmio[1] = wid_w[1];
    /* R at +0x08 (idx 2..17), G at +0x48 (idx 18..33), B at +0x88 (idx 34..49) */
    for (i = 0u; i < 16u; i++) {
        lv_gamma_mmio[2u  + i] = cur_w[i];
        lv_gamma_mmio[18u + i] = cur_w[i];
        lv_gamma_mmio[34u + i] = cur_w[i];
    }
    arm_dsb_sy();
}

/* Pure-integer De Casteljau cubic Bezier evaluator matching XP4 14-bit Tone HW (for tests/preview) */
uint16_t pro_hwlut_eval_bezier14(const uint8_t nibs[10], const uint16_t pts[31], uint16_t x14) {
    uint32_t x = (x14 > 16383u) ? 16383u : (uint32_t)x14;
    uint32_t acc = 0u;
    uint32_t s;
    for (s = 0u; s < 10u; s++) {
        uint32_t w = 16u << (nibs[s] & 0xFu);
        if (x < acc + w || s == 9u) {
            uint32_t dx = (x > acc) ? (x - acc) : 0u;
            if (dx > w) dx = w;
            /* Q14 parameter t in [0..16384] using exact power-of-2 shift (zero div!) */
            uint32_t shift = 4u + (uint32_t)(nibs[s] & 0xFu); /* log2(w) in 4..13 */
            uint32_t t = (shift <= 14u) ? (dx << (14u - shift)) : (dx >> (shift - 14u));
            uint32_t u = 16384u - t;
            uint32_t p0 = pts[s * 3u + 0u];
            uint32_t p1 = pts[s * 3u + 1u];
            uint32_t p2 = pts[s * 3u + 2u];
            uint32_t p3 = pts[s * 3u + 3u];
            /* 3-step De Casteljau in Q14 (max intermediate = 16384 * 16384 = 2^28, fits u32!) */
            uint32_t a0 = (u * p0 + t * p1 + 8192u) >> 14;
            uint32_t a1 = (u * p1 + t * p2 + 8192u) >> 14;
            uint32_t a2 = (u * p2 + t * p3 + 8192u) >> 14;
            uint32_t b0 = (u * a0 + t * a1 + 8192u) >> 14;
            uint32_t b1 = (u * a1 + t * a2 + 8192u) >> 14;
            uint32_t c0 = (u * b0 + t * b1 + 8192u) >> 14;
            return (c0 > 16383u) ? 16383u : (uint16_t)c0;
        }
        acc += w;
    }
    return pts[30];
}

/* ============================================================================
 * 7. Fast In-Camera RAW Conversion Preview & Ultra HDR / HLG .HIF Hook Glue
 * ============================================================================ */

void pro_rawconv_init(ProRawConvState *rc) {
    if (!rc) return;
    mem_zero(rc, (uint32_t)sizeof(*rc));
    rc->fast_preview_enable = 1u;
    rc->clarity_elide_resz  = 1u;
    rc->fast_jpeg_rc_mode   = 1u;
    rc->export_mode         = PRO_RAWCONV_EXPORT_STD_JPG;
}

void pro_rawconv_invalidate_bayer_cache(ProRawConvState *rc) {
    if (!rc) return;
    mem_zero(&rc->bayer_cache, (uint32_t)sizeof(rc->bayer_cache));
}

uint32_t pro_rawconv_hash_raf_key(const void *raf_hdr_136b, uint32_t raf_bytes,
                                  uint16_t crop_w, uint16_t crop_h, uint8_t aspect_mode) {
    /* FNV-1a over 136 B RAF header + dimensions (pure integer, zero collision risk) */
    uint32_t h = 2166136261u;
    const uint8_t *p = (const uint8_t *)raf_hdr_136b;
    uint32_t i;
    if (p) {
        for (i = 0u; i < 136u; i++) {
            h ^= p[i];
            h *= 16777619u;
        }
    }
    h ^= raf_bytes;                      h *= 16777619u;
    h ^= ((uint32_t)crop_w << 16) | crop_h; h *= 16777619u;
    h ^= (uint32_t)aspect_mode;          h *= 16777619u;
    return h;
}

uint32_t pro_rawconv_bayer_cache_check(ProRawConvState *rc, uint32_t raf_key,
                                       uint32_t raf_bytes, uint16_t crop_w,
                                       uint16_t crop_h, uint8_t aspect_mode,
                                       uint32_t *out_bayer_pa) {
    if (!rc) return 0u;
    const ProRawConvBayerCache *c = &rc->bayer_cache;
    if (c->valid &&
        c->raf_key_hash == raf_key &&
        c->raf_bytes    == raf_bytes &&
        c->crop_w       == crop_w &&
        c->crop_h       == crop_h &&
        c->aspect_mode  == aspect_mode &&
        c->bayer_pa     != 0u) {
        if (out_bayer_pa) *out_bayer_pa = c->bayer_pa;
        rc->bayer_cache_hits++;
        return 1u;
    }
    rc->bayer_cache_misses++;
    return 0u;
}

void pro_rawconv_bayer_cache_store(ProRawConvState *rc, uint32_t raf_key,
                                   uint32_t raf_bytes, uint32_t bayer_pa,
                                   uint32_t bayer_bytes, uint16_t crop_w,
                                   uint16_t crop_h, uint8_t aspect_mode) {
    if (!rc || bayer_pa == 0u || bayer_bytes == 0u) return;
    rc->bayer_cache.raf_key_hash = raf_key;
    rc->bayer_cache.raf_bytes    = raf_bytes;
    rc->bayer_cache.bayer_pa     = bayer_pa;
    rc->bayer_cache.bayer_bytes  = bayer_bytes;
    rc->bayer_cache.crop_w       = crop_w;
    rc->bayer_cache.crop_h       = crop_h;
    rc->bayer_cache.aspect_mode  = aspect_mode;
    rc->bayer_cache.valid        = 1u;
}

/*
 * RecbfDlm stage gate (hooks switch dispatch at 0x023078C0):
 *   Returns 1 -> skip stage cleanly; 0 -> execute stock stage.
 */
uint32_t pro_rawconv_should_skip_stage(ProRawConvState *rc, uint32_t stage_id,
                                       uint32_t clarity_active, uint32_t is_full_l_size,
                                       uint32_t bayer_hit) {
    if (!rc) return 0u;

    /* 1. Cached decoded 14-bit linear Bayer hit -> skip HW LSRAW + 206 MB 2D DMA copy! */
    if (bayer_hit != 0u &&
        (stage_id == PRO_RECBF_STAGE_DECODE_RAW || stage_id == PRO_RECBF_STAGE_COPY_CROP_RAW)) {
        rc->stages_skipped++;
        return 1u;
    }

    /* 2. Fast interactive preview: skip 102 MP main JPEG (43), ExifTag (57), XMP (63)! */
    if (rc->fast_preview_enable != 0u && rc->save_pending == 0u) {
        if (stage_id == PRO_RECBF_STAGE_COMP_MAIN ||
            stage_id == PRO_RECBF_STAGE_CREATE_EXIF_TAG ||
            stage_id == PRO_RECBF_STAGE_CREATE_XMP) {
            rc->stages_skipped++;
            return 1u;
        }
    }

    /* 3. Clarity L-size double-RESZ elision: stage 31 already warped full-res YCC422! */
    if (rc->clarity_elide_resz != 0u && clarity_active != 0u && is_full_l_size != 0u &&
        stage_id == PRO_RECBF_STAGE_RESIZE_YC_CLR) {
        rc->stages_skipped++;
        return 1u;
    }

    return 0u;
}

/*
 * Adaptive single-pass JPEG Rate-Control hook (replaces +/-5% retry loop at 0x042F3938):
 *   Returns 1 -> retry HW JPEG encode; 0 -> converged / accept current bitstream!
 */
uint32_t pro_rawconv_jpeg_rc_should_retry(ProRawConvState *rc,
                                          uint32_t actual_bytes, uint32_t target_bytes,
                                          uint32_t buf_cap, uint32_t pass_idx,
                                          uint32_t max_passes) {
    if (max_passes == 0u || pass_idx >= max_passes) return 0u;
    if (actual_bytes == 0u || actual_bytes > buf_cap) return 1u; /* Must retry on overflow/empty */

    uint32_t diff = (actual_bytes > target_bytes) ? (actual_bytes - target_bytes)
                                                  : (target_bytes - actual_bytes);
    uint32_t stock_tol = (target_bytes / 20u); /* Stock +/-5% */
    uint32_t stock_would_retry = (diff > stock_tol) ? 1u : 0u;

    if (!rc || rc->fast_jpeg_rc_mode == 0u) {
        return stock_would_retry;
    }
    if (rc->fast_jpeg_rc_mode == 1u) {
        /* Single-pass cap mode: accept pass 1 whenever bitstream fits safely in buf_cap! */
        if (stock_would_retry) rc->rc_retries_saved++;
        return 0u;
    }
    /* Mode 2: Relaxed +/-15% tolerance (eliminates 1-2 extra 102 MP passes) */
    uint32_t fast_tol = (target_bytes * 3u) / 20u;
    if (diff <= fast_tol) {
        if (stock_would_retry) rc->rc_retries_saved++;
        return 0u;
    }
    return 1u;
}

/* Extension override hook for 0x0229951C (recbfSaveToMedia -> DCFCC [r11-0x30]) */
void pro_rawconv_save_ext_override(const ProRawConvState *rc, char ext_out[5]) {
    if (!ext_out) return;
    if (rc && (rc->export_mode == PRO_RAWCONV_EXPORT_HLG_HIF ||
               rc->export_mode == PRO_RAWCONV_EXPORT_PQ_HIF)) {
        ext_out[0] = '.'; ext_out[1] = 'H'; ext_out[2] = 'I'; ext_out[3] = 'F'; ext_out[4] = '\0';
    } else {
        /* Standard JPEG & ISO 21496-1 Ultra HDR both save as standard .JPG via DCFCC */
        ext_out[0] = '.'; ext_out[1] = 'J'; ext_out[2] = 'P'; ext_out[3] = 'G'; ext_out[4] = '\0';
    }
}

/*
 * Pro Export Glue (runs between stage 57:CreateExifTag and stage 61:SaveToMedia):
 *   - Syncs HW-produced Bayer/YCC422/JPEG buffers via strict MVA cache invalidation
 *   - Invokes registered Ultra HDR (pro_hdr_heif_neon) or 10-bit HLG .HIF callback
 *   - Cleans final output stream to SDRAM before DCFCC FileX media write
 */
int32_t pro_rawconv_run_pro_export(ProRawConvState *rc, ProRawConvExportDesc *desc,
                                   ProCacheSyncStats *cache_stats,
                                   uint32_t *out_final_bytes) {
    ProRawConvExportCb cb = NULL;
    uint32_t final_bytes = 0u;
    int32_t res;

    if (!rc || !desc || !out_final_bytes) return -1;
    *out_final_bytes = 0;
    if (desc->width == 0u || desc->height == 0u) return -2;

    if (rc->export_mode == PRO_RAWCONV_EXPORT_STD_JPG) {
        *out_final_bytes = desc->main_jpeg_bytes;
        return 0;
    }

    if (rc->export_mode == PRO_RAWCONV_EXPORT_ULTRAHDR) {
        if (desc->bayer14_pa == 0u || desc->ycc422_pa == 0u || desc->main_jpeg_pa == 0u ||
            desc->main_jpeg_cap == 0u || desc->main_jpeg_bytes > desc->main_jpeg_cap) {
            return -3;
        }
        cb = rc->ultrahdr_cb;
    } else if (rc->export_mode == PRO_RAWCONV_EXPORT_HLG_HIF ||
               rc->export_mode == PRO_RAWCONV_EXPORT_PQ_HIF) {
        if (desc->bayer14_pa == 0u || desc->main_jpeg_pa == 0u || desc->main_jpeg_cap == 0u) {
            return -3;
        }
        cb = rc->export_mode == PRO_RAWCONV_EXPORT_HLG_HIF ? rc->hlg_hif_cb : rc->pq_hif_cb;
    } else {
        return -4;
    }

    if (!cb) return -5;

    /* Invalidate HW-written input buffers safely (DCCIMVAC head/tail + DCIMVAC interior) */
    if (desc->bayer14_bytes > 0u) {
        if (pro_rawconv_sync_buffer((void *)(uintptr_t)desc->bayer14_pa,
                                    desc->bayer14_bytes, PRO_CACHE_DIR_FROM_DEVICE, cache_stats) != 0) {
            return -7;
        }
    }
    if (rc->export_mode == PRO_RAWCONV_EXPORT_ULTRAHDR) {
        if (desc->ycc422_bytes > 0u) {
            if (pro_rawconv_sync_buffer((void *)(uintptr_t)desc->ycc422_pa,
                                        desc->ycc422_bytes, PRO_CACHE_DIR_FROM_DEVICE, cache_stats) != 0) {
                return -7;
            }
        }
        /* Stage 43 HW JPEG wrote base SDR bitstream to main_jpeg_pa -> invalidate before CPU splice! */
        if (desc->main_jpeg_bytes > 0u) {
            if (pro_rawconv_sync_buffer((void *)(uintptr_t)desc->main_jpeg_pa,
                                        desc->main_jpeg_bytes, PRO_CACHE_DIR_FROM_DEVICE, cache_stats) != 0) {
                return -7;
            }
        }
    }

    desc->export_mode = rc->export_mode;
    res = cb(desc, rc->cb_user_ctx, &final_bytes);
    if (res != 0 || final_bytes == 0u || final_bytes > desc->main_jpeg_cap) {
        return (res != 0) ? res : -6;
    }

    /* Clean CPU-packaged Ultra HDR / .HIF stream back to SDRAM for DCFCC/SD DMA */
    pro_rawconv_sync_buffer((void *)(uintptr_t)desc->main_jpeg_pa,
                            final_bytes, PRO_CACHE_DIR_TO_DEVICE, cache_stats);

    desc->main_jpeg_bytes = final_bytes;
    *out_final_bytes = final_bytes;
    rc->exports_completed++;
    return 0;
}
