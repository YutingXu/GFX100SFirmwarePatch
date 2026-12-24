/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_STOCK_BOOT_MATH_TURBO_H
#define PRO_STOCK_BOOT_MATH_TURBO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * GFX100S 2.13 Stock Boot & AE-Math Turbo Accelerators (Pure ARMv7, ZERO VFP/NEON)
 *
 * Strictly ThreadX VFPv3-D16 / D32 safe: uses ZERO VFP/NEON registers (no S/D/Q).
 *
 * Targets (verified against stock v2.13 RAM & 4-core fujimod-emulator):
 *   1. ev_log2_pow2_div       @ 0x0238f9e8 (LUT @ 0x0275a9f8)
 *   2. ev_log2_u32            @ 0x0238fac4 (LUT @ 0x0275aac4)
 *   3. __aeabi_uldivmod       @ 0x0005b2a0 (restoring loop @ 0x0005b2dc)
 *   4. Offline lens wake cache. No live catalog binding is verified.
 * ============================================================================ */

#define PRO_EV_LOG2_STOCK_LUT_ADDR      0x0275A9F8u
#define PRO_EV_LOG2_U32_STOCK_LUT_ADDR  0x0275AAC4u
#define PRO_EV_LOG2_ERR_ZERO            132u /* 0x84: stock 0x0238fab8 / 0x0238fad0 */

#define PRO_LENS_WAKE_CACHE_MAGIC       0x434B574Cu /* 'LWKC' */
#define PRO_LENS_WAKE_CACHE_VERSION     1u
#define PRO_LENS_CATALOG_BLOCK_BYTES    2048u
#define PRO_LENS_CATALOG_MAX_BLOCKS     256u
#define PRO_LENS_CATALOG_MAX_BYTES      (PRO_LENS_CATALOG_BLOCK_BYTES * PRO_LENS_CATALOG_MAX_BLOCKS)

typedef enum ProLensWakeMissReason {
    PRO_LENS_MISS_NONE          = 0u,
    PRO_LENS_MISS_BAD_ARGS      = 1u,
    PRO_LENS_MISS_NOT_VALID     = 2u,
    PRO_LENS_MISS_COLD_BOOT     = 3u,
    PRO_LENS_MISS_UNMOUNTED     = 4u,
    PRO_LENS_MISS_MOUNT_BOUNCED = 5u,
    PRO_LENS_MISS_IDENTITY      = 6u,
    PRO_LENS_MISS_GEOMETRY      = 7u,
    PRO_LENS_MISS_CRC_MISMATCH  = 8u
} ProLensWakeMissReason;

typedef struct ProLensIdentity {
    uint32_t lens_id;
    uint32_t serial_hash;
    uint8_t  fw_bcd_major;   /* 0x01879c04 + 0x53 (read by 0x0122d058) */
    uint8_t  fw_bcd_minor;   /* 0x01879c04 + 0x54 (read by 0x0122d058) */
    uint16_t total_blocks;   /* Validated count of retained 2048 B blocks */
} ProLensIdentity;

typedef struct ProLensWakeCache {
    uint32_t magic;
    uint16_t version;
    uint8_t  valid;
    uint8_t  reserved0;
    uint32_t seq;                /* even = stable, odd = updating */
    uint32_t mount_bounce_count; /* live detach counter (GPIO 0.11 high edge) */
    uint32_t saved_bounce_count; /* bounce counter at commit time */
    ProLensIdentity id;
    uint32_t catalog_bytes;
    uint32_t catalog_crc32;
    uint32_t hit_count;
    uint32_t miss_count;
    uint32_t last_miss_reason;
} ProLensWakeCache;

/* 1. 100% bit-exact CLZ + 64-bit shift replacement for 0x0238f9e8.
 *    Returns 0 on success (writes *out_ev), 132 (0x84) when val == 0 or out_ev == NULL. */
uint32_t gfx_pro_ev_log2_pow2_div_lut(uint64_t val, uint32_t *out_ev, const uint8_t *lut);
uint32_t gfx_pro_ev_log2_pow2_div(uint64_t val, uint32_t *out_ev);

/* 1b. 100% bit-exact zero-stack CLZ replacement for stock 0x0238fac4 (uint32_t -> uint16_t).
 *     LUT @ 0x0275AAC4 (256 B). Returns 0 on success (writes *out_ev), 132 (0x84) when
 *     val == 0 or out_ev == NULL without writing *out_ev. */
uint32_t gfx_pro_ev_log2_u32_0238fac4_lut(uint32_t val, uint16_t *out_ev, const uint8_t *lut);
uint32_t gfx_pro_ev_log2_u32_0238fac4(uint32_t val, uint16_t *out_ev);

/* 2. 100% bit-exact hardware-UDIV 64-bit unsigned division + remainder.
 *    Matches stock 0x0005b2a0 (__aeabi_uldivmod) on all 2^128 inputs, including div-by-0:
 *      0 / 0       -> q = 0, r = 0
 *      nonzero / 0 -> q = 0xFFFFFFFFFFFFFFFFULL, r = 0
 */
uint64_t gfx_pro_uldivmod_c(uint64_t num, uint64_t den, uint64_t *rem_out);

#ifdef __arm__
/* Exact AAPCS __aeabi_uldivmod drop-in for 0x0005b2a0:
 *   in:  {r0, r1} = num, {r2, r3} = den
 *   out: {r0, r1} = quotient, {r2, r3} = remainder */
void gfx_pro_aeabi_uldivmod_turbo(void);
#endif

/* 3. Lens-identity wake cache for verified complete catalog images. */
uint32_t pro_lens_wake_crc32(const uint8_t *buf, uint32_t len);
void     pro_lens_wake_cache_init(ProLensWakeCache *cache);
void     pro_lens_wake_cache_invalidate_on_detach(ProLensWakeCache *cache);

/* Commit a freshly SPI0-downloaded lens catalog into the wake cache.
 * Returns 1 on valid commit, 0 on invalid arguments / unmounted lens. */
uint32_t pro_lens_wake_cache_commit(
    ProLensWakeCache *cache,
    const ProLensIdentity *id,
    const uint8_t *catalog_buf,
    uint32_t catalog_bytes,
    uint32_t gpio_0_11_level
);

/* Attempt to reuse the resident SDRAM lens catalog on wake-from-sleep.
 * Returns 1 ONLY when wake-from-sleep, lens seated (gpio_0_11_level == 0),
 * zero detach bounces since commit, exact identity/geometry match, and full
 * CRC-32 verification passes. Otherwise invalidates and returns 0 (caller MUST
 * fall back to full stock SPI0 catalog download). */
uint32_t pro_lens_wake_cache_try_reuse(
    ProLensWakeCache *cache,
    const ProLensIdentity *id,
    const uint8_t *catalog_buf,
    uint32_t catalog_bytes,
    uint32_t is_wake_from_sleep,
    uint32_t gpio_0_11_level
);

/* Caller must provide a complete resident image, serialized owner, detach
 * invalidation and stable identity. Pass a NULL cache to always run reload.
 * The active-low input is 0 when seated. A successful reload returns zero. */
int32_t pro_lens_wake_load(ProLensWakeCache *cache, const ProLensIdentity *id,
                           const uint8_t *catalog, uint32_t bytes,
                           uint32_t wake, uint32_t seated_low,
                           int32_t (*reload)(void *), void *context);

#ifdef __cplusplus
}
#endif

#endif /* PRO_STOCK_BOOT_MATH_TURBO_H */
