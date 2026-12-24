/*
 * GFX100S 2.13 — HW 4:2:2 MJPEG (0xFFFA0000) & Internal 12-bit 12b RAW DNG /
 * 10-bit Lossless RAW Video Recording Bridge (`pro_raw_mjpeg_rec.c`)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "pro_raw_mjpeg_rec.h"

#if defined(__arm__)
#include "pro_ab_slots.h"
#endif

#ifndef PRO_SHARED_STATE
#define PRO_SHARED_STATE
#endif

#if defined(__arm__)
#define PRO_REC_NO_NEON __attribute__((target("no-neon")))
#else
#define PRO_REC_NO_NEON
#endif

PRO_SHARED_STATE volatile ProRawMjpegTelemetry g_pro_rec_raw_mjpeg_telem;

static inline void rec_put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void rec_put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline uint32_t rec_is_pow2(uint32_t n) {
    return (n >= 2u && (n & (n - 1u)) == 0u) ? 1u : 0u;
}

/* Sustained MB/s * 10 estimates verified against UHS-II V90 (90 MB/s per card). */
static const uint16_t k_mode_mbs_x10[PRO_REC_MODE_COUNT] = {
    0u,    /* 0: STOCK */
    720u,  /* 1: HW MJPEG 1080p30 Q95  (72.0 MB/s -> single V90 OK) */
    1080u, /* 2: HW MJPEG 1080p60 Q90 (108.0 MB/s -> dual V90: 54.0/card) */
    1350u, /* 3: HW MJPEG 4K30 Q88    (135.0 MB/s -> dual V90: 67.5/card) */
    746u,  /* 4: 12b RAW DNG 12b 1080p24 (74.6 MB/s -> single V90 OK) */
    933u,  /* 5: 12b RAW DNG 12b 1080p30 (93.3 MB/s -> dual V90: 46.7/card) */
    972u,  /* 6: Lossless 10b 1080p60  (97.2 MB/s -> dual V90: 48.6/card) */
    1555u  /* 7: Lossless 10b 3.8K24  (155.5 MB/s -> dual V90: 77.8/card) */
};

PRO_REC_NO_NEON
uint32_t pro_rec_mode_mbps_x10(uint32_t mode, uint32_t *out_needs_dual_v90) {
    if (mode >= (uint32_t)PRO_REC_MODE_COUNT) {
        if (out_needs_dual_v90) *out_needs_dual_v90 = 0u;
        return 0u;
    }
    uint32_t mbs_x10 = (uint32_t)k_mode_mbs_x10[mode];
    if (out_needs_dual_v90) {
        *out_needs_dual_v90 = (mbs_x10 > 900u) ? 1u : 0u;
    }
    return mbs_x10;
}

PRO_REC_NO_NEON
uint32_t pro_rec_validate_mjpeg_align(uint32_t src_pa, uint32_t dst_pa, uint32_t dst_limit_bytes) {
    /* Exact stock hardware assertions @ 0x021E18F8..0x021E1948 (loop forever if violated!) */
    if (src_pa == 0u || dst_pa == 0u || dst_limit_bytes < 4096u ||
        (src_pa & 0xFu) != 0u || (dst_pa & 0xFu) != 0u || (dst_limit_bytes & 0x7u) != 0u) {
        __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.align_rejects, 1u, __ATOMIC_RELAXED);
        return 0u;
    }
    return 1u;
}

PRO_REC_NO_NEON
uint32_t pro_rec_ring_init(
    ProRecRing *ring,
    uint8_t *arena,
    uint32_t arena_bytes,
    uint32_t slot_stride,
    uint32_t slot_count,
    uint8_t  mode,
    uint8_t  dual_stripe
) {
    if (!ring || !arena || slot_count > PRO_REC_RING_MAX_SLOTS || !rec_is_pow2(slot_count)) {
        return 0u;
    }
    /* Keep every slot 64-byte aligned for Cortex-A7 D-cache + 16 B HW jpeg-codec alignment */
    uint32_t stride = (slot_stride + 63u) & ~63u;
    if (stride < (PRO_REC_ENV_HDR_BYTES + 4096u)) {
        return 0u;
    }
    if (slot_count > (arena_bytes / stride)) {
        return 0u;
    }
    if (((uintptr_t)arena & 0xFu) != 0u) {
        return 0u;
    }
    if (mode >= (uint8_t)PRO_REC_MODE_COUNT) {
        mode = (uint8_t)PRO_REC_MODE_STOCK;
    }

    ring->arena       = arena;
    ring->arena_bytes = arena_bytes;
    ring->slot_stride = stride;
    ring->slot_count  = slot_count;
    ring->mask        = slot_count - 1u;
    ring->dual_stripe = dual_stripe ? 1u : 0u;
    ring->mode        = mode;
    ring->active      = 0u;
    ring->reserved    = 0u;
    __atomic_store_n(&ring->head, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ring->tail, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ring->next_frame, 0u, __ATOMIC_RELEASE);
    for (uint32_t i = 0u; i < PRO_REC_RING_MAX_SLOTS; i++) {
        ring->slots[i].offset      = i * stride;
        ring->slots[i].bytes       = 0u;
        ring->slots[i].frame_idx   = 0u;
        ring->slots[i].width       = 0u;
        ring->slots[i].height      = 0u;
        ring->slots[i].magic       = 0u;
        ring->slots[i].stripe_card = 0u;
        ring->slots[i].flags       = 0u;
        ring->slots[i].reserved    = 0u;
    }
    return 1u;
}

PRO_REC_NO_NEON
void pro_rec_ring_start(ProRecRing *ring, uint8_t mode, uint8_t dual_stripe) {
    if (!ring) return;
    if (mode >= (uint8_t)PRO_REC_MODE_COUNT) mode = (uint8_t)PRO_REC_MODE_STOCK;
    ring->mode        = mode;
    ring->dual_stripe = dual_stripe ? 1u : 0u;
    __atomic_store_n(&ring->head, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ring->tail, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ring->next_frame, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ring->active, (mode != (uint8_t)PRO_REC_MODE_STOCK) ? 1u : 0u, __ATOMIC_RELEASE);

    g_pro_rec_raw_mjpeg_telem.active_mode      = (uint32_t)mode;
    g_pro_rec_raw_mjpeg_telem.frames_in        = 0u;
    g_pro_rec_raw_mjpeg_telem.frames_written   = 0u;
    g_pro_rec_raw_mjpeg_telem.frames_dropped   = 0u;
    g_pro_rec_raw_mjpeg_telem.bytes_written_lo = 0u;
    g_pro_rec_raw_mjpeg_telem.bytes_written_hi = 0u;
    g_pro_rec_raw_mjpeg_telem.align_rejects    = 0u;
    g_pro_rec_raw_mjpeg_telem.hw_mjpeg_jobs    = 0u;
    g_pro_rec_raw_mjpeg_telem.raw_jobs         = 0u;
}

PRO_REC_NO_NEON
void pro_rec_ring_stop(ProRecRing *ring) {
    if (!ring) return;
    __atomic_store_n(&ring->active, 0u, __ATOMIC_RELEASE);
    g_pro_rec_raw_mjpeg_telem.active_mode = (uint32_t)PRO_REC_MODE_STOCK;
}

static inline uint32_t rec_ring_free_slot(const ProRecRing *ring, uint32_t *out_head) {
    uint32_t head = __atomic_load_n(&ring->head, __ATOMIC_RELAXED);
    uint32_t tail = __atomic_load_n(&ring->tail, __ATOMIC_ACQUIRE);
    if ((head - tail) >= ring->slot_count) {
        __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.frames_dropped, 1u, __ATOMIC_RELAXED);
        return 0u;
    }
    *out_head = head;
    return 1u;
}

PRO_REC_NO_NEON
uint32_t pro_rec_push_cdng12_frame(
    ProRecRing *ring,
    const uint16_t *src_bayer12,
    uint16_t width,
    uint16_t height
) {
    if (!ring || !ring->active || !ring->arena || !src_bayer12) return 0u;
    if (width == 0u || height == 0u || (width & 1u) != 0u) return 0u;

    uint32_t row_bytes = ((uint32_t)width >> 1) * 3u;
    if (height > ((ring->slot_stride - PRO_REC_ENV_HDR_BYTES) / row_bytes)) {
        __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.frames_dropped, 1u, __ATOMIC_RELAXED);
        return 0u;
    }
    uint32_t head = 0u;
    if (!rec_ring_free_slot(ring, &head)) {
        return 0u;
    }

    uint32_t idx  = head & ring->mask;
    uint32_t off  = idx * ring->slot_stride;
    uint8_t *slot = ring->arena + off;
    uint8_t *pay  = slot + PRO_REC_ENV_HDR_BYTES;
    uint32_t cap  = ring->slot_stride - PRO_REC_ENV_HDR_BYTES;

    uint32_t written = 0u;
    for (uint32_t y = 0u; y < (uint32_t)height; y++) {
        uint32_t rb = pro_raw12_pack_row(
            src_bayer12 + y * (uint32_t)width,
            (uint32_t)width,
            pay + written,
            cap - written
        );
        if (rb == 0u) {
            __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.frames_dropped, 1u, __ATOMIC_RELAXED);
            return 0u;
        }
        written += rb;
    }

    uint32_t fidx = __atomic_fetch_add(&ring->next_frame, 1u, __ATOMIC_RELAXED);
    uint32_t total = PRO_REC_ENV_HDR_BYTES + written;
    rec_put_le32(slot + 0u,  PRO_REC_MAGIC_CDNG);
    rec_put_le32(slot + 4u,  fidx);
    rec_put_le32(slot + 8u,  written);
    rec_put_le16(slot + 12u, width);
    rec_put_le16(slot + 14u, height);

    pro_vid_dma_dcache_clean(slot, total);
    ring->slots[idx].offset      = off;
    ring->slots[idx].bytes       = total;
    ring->slots[idx].frame_idx   = fidx;
    ring->slots[idx].width       = width;
    ring->slots[idx].height      = height;
    ring->slots[idx].magic       = PRO_REC_MAGIC_CDNG;
    ring->slots[idx].stripe_card = ring->dual_stripe ? (uint8_t)(fidx & 1u) : 0u;
    ring->slots[idx].flags       = 1u;

    __atomic_store_n(&ring->head, head + 1u, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.frames_in, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.raw_jobs, 1u, __ATOMIC_RELAXED);
    return total;
}

PRO_REC_NO_NEON
uint32_t pro_rec_push_raw10l_frame(
    ProRecRing *ring,
    const uint16_t *src_bayer10,
    uint16_t width,
    uint16_t height
) {
    if (!ring || !ring->active || !ring->arena || !src_bayer10) return 0u;
    if (width == 0u || height == 0u || (width & 1u) != 0u) return 0u;

    uint32_t head = 0u;
    if (!rec_ring_free_slot(ring, &head)) {
        return 0u;
    }

    uint32_t idx  = head & ring->mask;
    uint32_t off  = idx * ring->slot_stride;
    uint8_t *slot = ring->arena + off;

    /* pro_raw10_dpcm_rice_compress already emits the 16-byte 'FR10' header at slot[0..15] */
    uint32_t total = pro_raw10_dpcm_rice_compress(
        src_bayer10,
        (uint32_t)width,
        (uint32_t)height,
        slot,
        ring->slot_stride
    );
    if (total == 0u) {
        __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.frames_dropped, 1u, __ATOMIC_RELAXED);
        return 0u;
    }

    uint32_t fidx = __atomic_fetch_add(&ring->next_frame, 1u, __ATOMIC_RELAXED);
    pro_vid_dma_dcache_clean(slot, total);
    ring->slots[idx].offset      = off;
    ring->slots[idx].bytes       = total;
    ring->slots[idx].frame_idx   = fidx;
    ring->slots[idx].width       = width;
    ring->slots[idx].height      = height;
    ring->slots[idx].magic       = PRO_REC_MAGIC_R10L;
    ring->slots[idx].stripe_card = ring->dual_stripe ? (uint8_t)(fidx & 1u) : 0u;
    ring->slots[idx].flags       = 1u;

    __atomic_store_n(&ring->head, head + 1u, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.frames_in, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.raw_jobs, 1u, __ATOMIC_RELAXED);
    return total;
}

PRO_REC_NO_NEON
uint32_t pro_rec_submit_mjpeg_hw_slot(
    ProRecRing *ring,
    volatile uint32_t *jpeg_mmio,
    volatile uint32_t *src_bank_reg,
    volatile uint32_t *dst_bank_reg,
    uint32_t src_pa,
    uint8_t  src_bank,
    uint8_t  dst_bank,
    uint16_t width,
    uint16_t height,
    uint32_t quality,
    uint32_t reset_poll_iters
) {
    if (!ring || !ring->active || !ring->arena || !jpeg_mmio) return 0u;

    uint32_t head = 0u;
    if (!rec_ring_free_slot(ring, &head)) {
        return 0u;
    }

    uint32_t idx   = head & ring->mask;
    uint32_t off   = idx * ring->slot_stride;
    uint8_t *slot  = ring->arena + off;
    /* Keep JPEG DMA output 16-byte aligned right after 16-byte 'MJPG' envelope header */
    uint32_t dst_pa    = (uint32_t)(uintptr_t)(slot + PRO_REC_ENV_HDR_BYTES);
    uint32_t dst_limit = (ring->slot_stride - PRO_REC_ENV_HDR_BYTES) & ~7u;

    if (!pro_rec_validate_mjpeg_align(src_pa, dst_pa, dst_limit)) {
        return 0u;
    }

    ProHwMjpegJob job;
    if (!pro_mjpeg_prepare_job(&job, width, height, quality, src_pa, dst_pa, dst_limit)) {
        return 0u;
    }
    pro_mjpeg_set_dma_banks(&job, src_bank, dst_bank);

    /* Ensure CPU-side dirty lines do not clobber incoming HW JPEG DMA writes */
    pro_vid_dma_dcache_inv(slot + PRO_REC_ENV_HDR_BYTES, dst_limit);
    uint32_t ok = pro_mjpeg_program_hw_ex(jpeg_mmio, src_bank_reg, dst_bank_reg, &job, reset_poll_iters);
    if (ok != 0u) {
        __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.hw_mjpeg_jobs, 1u, __ATOMIC_RELAXED);
    }
    return ok;
}

PRO_REC_NO_NEON
uint32_t pro_rec_complete_mjpeg_slot(
    ProRecRing *ring,
    uint32_t jpeg_bytes,
    uint16_t width,
    uint16_t height
) {
    if (!ring || !ring->active || !ring->arena || jpeg_bytes == 0u) return 0u;
    uint32_t max_pay = ring->slot_stride - PRO_REC_ENV_HDR_BYTES;
    if (jpeg_bytes > max_pay) {
        __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.frames_dropped, 1u, __ATOMIC_RELAXED);
        return 0u;
    }

    uint32_t head = __atomic_load_n(&ring->head, __ATOMIC_RELAXED);
    uint32_t tail = __atomic_load_n(&ring->tail, __ATOMIC_ACQUIRE);
    if ((head - tail) >= ring->slot_count) {
        __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.frames_dropped, 1u, __ATOMIC_RELAXED);
        return 0u;
    }

    uint32_t idx  = head & ring->mask;
    uint32_t off  = idx * ring->slot_stride;
    uint8_t *slot = ring->arena + off;
    uint32_t fidx = __atomic_fetch_add(&ring->next_frame, 1u, __ATOMIC_RELAXED);

    /* Invalidate DMA-written JPEG payload before CPU/SD reads */
    pro_vid_dma_dcache_inv(slot + PRO_REC_ENV_HDR_BYTES, jpeg_bytes);
    (void)pro_mjpeg_write_frame_hdr(slot, PRO_REC_ENV_HDR_BYTES, fidx, jpeg_bytes, width, height);
    pro_vid_dma_dcache_clean(slot, PRO_REC_ENV_HDR_BYTES);

    uint32_t total = PRO_REC_ENV_HDR_BYTES + jpeg_bytes;
    ring->slots[idx].offset      = off;
    ring->slots[idx].bytes       = total;
    ring->slots[idx].frame_idx   = fidx;
    ring->slots[idx].width       = width;
    ring->slots[idx].height      = height;
    ring->slots[idx].magic       = PRO_REC_MAGIC_MJPG;
    ring->slots[idx].stripe_card = ring->dual_stripe ? (uint8_t)(fidx & 1u) : 0u;
    ring->slots[idx].flags       = 1u;

    __atomic_store_n(&ring->head, head + 1u, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.frames_in, 1u, __ATOMIC_RELAXED);
    return total;
}

PRO_REC_NO_NEON
uint32_t pro_rec_drain_to_sd(
    ProRecRing *ring,
    ProRecWriteFn write_fn,
    void *ctx,
    uint32_t max_frames
) {
    if (!ring || !ring->arena || !write_fn) return 0u;

    uint32_t drained = 0u;
    uint32_t tail = __atomic_load_n(&ring->tail, __ATOMIC_RELAXED);
    uint32_t head = __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE);

    while (tail != head && drained < max_frames) {
        uint32_t idx = tail & ring->mask;
        const ProRecSlotDesc *sd = &ring->slots[idx];
        int32_t rc = write_fn((uint32_t)sd->stripe_card, ring->arena + sd->offset, sd->bytes, ctx);
        if (rc < 0) {
            break; /* SD backpressure / card busy: keep slot intact for retry */
        }
        uint32_t prev_lo = g_pro_rec_raw_mjpeg_telem.bytes_written_lo;
        uint32_t new_lo  = prev_lo + sd->bytes;
        g_pro_rec_raw_mjpeg_telem.bytes_written_lo = new_lo;
        if (new_lo < prev_lo) {
            g_pro_rec_raw_mjpeg_telem.bytes_written_hi++;
        }
        __atomic_fetch_add(&g_pro_rec_raw_mjpeg_telem.frames_written, 1u, __ATOMIC_RELAXED);
        tail++;
        __atomic_store_n(&ring->tail, tail, __ATOMIC_RELEASE);
        drained++;
    }
    return drained;
}
