/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_usbc_dwc3_uvc.h"
#include "pro_ab_slots.h"

#ifdef __arm__
#define PRO_USBC_NO_NEON __attribute__((target("no-neon,no-d32")))
#define PRO_USBC_SHARED  __attribute__((section(".pro_shared_state")))
#else
#define PRO_USBC_NO_NEON
#define PRO_USBC_SHARED
#endif

PRO_USBC_SHARED GfxProUsbBenchCfg   g_pro_usb_bench_cfg;
PRO_USBC_SHARED GfxProUsbBenchStats g_pro_usb_bench_stats;
PRO_USBC_SHARED static uint32_t     g_pro_usb_bench_inited;

#define PRO_CACHE_LINE_BYTES 64u
#define PRO_CACHE_LINE_MASK  (PRO_CACHE_LINE_BYTES - 1u)

#ifndef __arm__
/* Optional host-test counters for cache-line maintenance verification */
typedef struct GfxProUsbHostCacheStats {
    uint32_t dccmvac_lines;
    uint32_t dccimvac_lines;
    uint32_t dcimvac_lines;
    uint32_t dsb_count;
} GfxProUsbHostCacheStats;

GfxProUsbHostCacheStats g_pro_usb_host_cache_stats;
#endif

/* =========================================================================
 * Little-Endian Unaligned Pack/Unpack Helpers (Zero libc / Zero UB)
 * ========================================================================= */

PRO_USBC_NO_NEON
static void wr16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

PRO_USBC_NO_NEON
static void wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

PRO_USBC_NO_NEON
static uint16_t rd16_le(const uint8_t *p) {
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

PRO_USBC_NO_NEON
static uint32_t rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* =========================================================================
 * 1. Synopsys DWC3 MMIO Tuning & Safe Cache-Line Maintenance
 * ========================================================================= */

PRO_USBC_NO_NEON
static inline void cp15_dccmvac(uintptr_t addr) {
#ifdef __arm__
    uint32_t a = (uint32_t)addr;
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(a) : "memory");
#else
    (void)addr;
    g_pro_usb_host_cache_stats.dccmvac_lines += 1u;
#endif
}

PRO_USBC_NO_NEON
static inline void cp15_dccimvac(uintptr_t addr) {
#ifdef __arm__
    uint32_t a = (uint32_t)addr;
    __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(a) : "memory");
#else
    (void)addr;
    g_pro_usb_host_cache_stats.dccimvac_lines += 1u;
#endif
}

PRO_USBC_NO_NEON
static inline void cp15_dcimvac(uintptr_t addr) {
#ifdef __arm__
    uint32_t a = (uint32_t)addr;
    __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(a) : "memory");
#else
    (void)addr;
    g_pro_usb_host_cache_stats.dcimvac_lines += 1u;
#endif
}

PRO_USBC_NO_NEON
static inline void cp15_dsb_sy(void) {
#ifdef __arm__
    __asm__ volatile("dsb sy" ::: "memory");
#else
    g_pro_usb_host_cache_stats.dsb_count += 1u;
#endif
}

PRO_USBC_NO_NEON
uint32_t gfx_pro_usb_dcache_clean_range(uintptr_t va, uint32_t len) {
    if (len == 0u) {
        return 0u;
    }
    uintptr_t start = va & ~(uintptr_t)PRO_CACHE_LINE_MASK;
    uintptr_t end_m1 = va + (uintptr_t)(len - 1u);
    if (end_m1 < va) {
        return 0u; /* guard address wrap */
    }
    uintptr_t last = end_m1 & ~(uintptr_t)PRO_CACHE_LINE_MASK;
    uint32_t lines = 0u;
    for (uintptr_t cur = start;; cur += PRO_CACHE_LINE_BYTES) {
        cp15_dccmvac(cur);
        lines += 1u;
        if (cur == last) {
            break;
        }
    }
    cp15_dsb_sy();
    return lines;
}

PRO_USBC_NO_NEON
uint32_t gfx_pro_usb_dcache_inv_range_safe(uintptr_t va, uint32_t len) {
    if (len == 0u) {
        return 0u;
    }
    uintptr_t end_m1 = va + (uintptr_t)(len - 1u);
    if (end_m1 < va) {
        return 0u;
    }
    uintptr_t first_line = va & ~(uintptr_t)PRO_CACHE_LINE_MASK;
    uintptr_t last_line = end_m1 & ~(uintptr_t)PRO_CACHE_LINE_MASK;
    uint32_t head_unaligned = ((va & PRO_CACHE_LINE_MASK) != 0u) ? 1u : 0u;
    uint32_t tail_unaligned = (((end_m1 + 1u) & PRO_CACHE_LINE_MASK) != 0u) ? 1u : 0u;
    uint32_t lines = 0u;

    for (uintptr_t cur = first_line;; cur += PRO_CACHE_LINE_BYTES) {
        /* STRICT HARDWARE SAFETY: unaligned head or tail lines MUST use
         * DCCIMVAC (clean+invalidate) so adjacent live variables sharing the
         * same 64 B cache line are NEVER silently discarded! */
        if ((cur == first_line && head_unaligned != 0u) ||
            (cur == last_line && tail_unaligned != 0u)) {
            cp15_dccimvac(cur);
        } else {
            cp15_dcimvac(cur);
        }
        lines += 1u;
        if (cur == last_line) {
            break;
        }
    }
    cp15_dsb_sy();
    return lines;
}

PRO_USBC_NO_NEON
uint32_t gfx_pro_usb_setup_status_clean(uintptr_t setup_buf_va) {
    if (setup_buf_va == 0u) {
        return 0u;
    }
    return gfx_pro_usb_dcache_clean_range(setup_buf_va, 8u);
}

PRO_USBC_NO_NEON
uint32_t gfx_pro_dwc3_apply_tuning(uint32_t mmio_base,
                                   const GfxProDwc3MmioOps *ops,
                                   const GfxProDwc3TuneConfig *cfg) {
    uint32_t applied = 0u;
    if (!ops || !ops->rd32 || !ops->wr32 || !cfg) {
        return 0u;
    }

    /* 1. Tune DCFG.NUMP (bits[21:17]): stock 0x00420004 sets NUMP=1; raise to
     *    1..15 (default 15) preserving DEVSPD, DEVADDR, LPMCAP, etc. */
    if (cfg->nump >= 1u) {
        uint32_t nump = (cfg->nump > 15u) ? 15u : cfg->nump;
        uint32_t dcfg = ops->rd32(mmio_base + PRO_DWC3_OFF_DCFG, ops->ctx);
        dcfg = (dcfg & ~PRO_DWC3_DCFG_NUMP_MASK) | (nump << PRO_DWC3_DCFG_NUMP_SHIFT);
        ops->wr32(mmio_base + PRO_DWC3_OFF_DCFG, dcfg, ops->ctx);
        applied |= (1u << 0);
    }

    /* 2. Tune GSBUSCFG0: enable AXI INCR4 | INCR8 | INCR16 burst lengths,
     *    or clear them back to stock when enable_incr16 == 0. */
    {
        uint32_t bus0 = ops->rd32(mmio_base + PRO_DWC3_OFF_GSBUSCFG0, ops->ctx);
        if (cfg->enable_incr16 != 0u) {
            ops->wr32(mmio_base + PRO_DWC3_OFF_GSBUSCFG0, bus0 | PRO_DWC3_GSBUSCFG0_BURST, ops->ctx);
            applied |= (1u << 1);
        } else if ((bus0 & PRO_DWC3_GSBUSCFG0_BURST) != 0u) {
            ops->wr32(mmio_base + PRO_DWC3_OFF_GSBUSCFG0, bus0 & ~PRO_DWC3_GSBUSCFG0_BURST, ops->ctx);
            applied |= (1u << 1);
        }
    }

    /* 3. Optional GTXFIFOSIZ1 (Bulk IN EP1 TX FIFO) with strict overlap guards */
    if (cfg->txfifo1_depth >= 16u && cfg->txfifo_ram_max > 0u) {
        uint32_t f0 = ops->rd32(mmio_base + PRO_DWC3_OFF_GTXFIFOSIZ0, ops->ctx);
        uint32_t f0_start = (f0 >> 16) & 0xFFFFu;
        uint32_t f0_depth = f0 & 0xFFFFu;
        uint32_t f0_end = f0_start + f0_depth;

        uint32_t f2 = ops->rd32(mmio_base + PRO_DWC3_OFF_GTXFIFOSIZ2, ops->ctx);
        uint32_t f2_start = (f2 >> 16) & 0xFFFFu;
        uint32_t f2_depth = f2 & 0xFFFFu;

        uint32_t s1 = cfg->txfifo1_start;
        uint32_t d1 = cfg->txfifo1_depth;
        uint32_t e1 = s1 + d1;
        uint32_t overlap_f0 = (f0_depth > 0u && s1 < f0_end && e1 > f0_start) ? 1u : 0u;
        uint32_t overlap_f2 = (f2_depth > 0u && s1 < (f2_start + f2_depth) && e1 > f2_start) ? 1u : 0u;

        if (e1 > s1 && e1 <= cfg->txfifo_ram_max && !overlap_f0 && !overlap_f2) {
            uint32_t val = ((s1 & 0xFFFFu) << 16) | (d1 & 0xFFFFu);
            ops->wr32(mmio_base + PRO_DWC3_OFF_GTXFIFOSIZ1, val, ops->ctx);
            applied |= (1u << 2);
        }
    }

    return applied;
}

PRO_USBC_NO_NEON
static void usb_bench_ensure_defaults(void) {
    uint32_t st = __atomic_load_n(&g_pro_usb_bench_inited, __ATOMIC_ACQUIRE);
    if (st == 2u) {
        return;
    }
    if (st == 0u &&
        __atomic_compare_exchange_n(&g_pro_usb_bench_inited, &st, 1u, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        g_pro_usb_bench_cfg.enable_nump15   = 1u;
        g_pro_usb_bench_cfg.enable_incr16   = 1u;
        g_pro_usb_bench_cfg.enable_zlp_skip = 1u;
        g_pro_usb_bench_cfg.reserved0       = 0u;
        __atomic_store_n(&g_pro_usb_bench_inited, 2u, __ATOMIC_RELEASE);
        return;
    }
    while (__atomic_load_n(&g_pro_usb_bench_inited, __ATOMIC_ACQUIRE) != 2u) {
#ifdef __arm__
        __asm__ volatile("yield" ::: "memory");
#endif
    }
}

PRO_USBC_NO_NEON
void gfx_pro_dwc3_set_bench_mode(uint32_t turbo_on) {
    usb_bench_ensure_defaults();
    if (turbo_on != 0u) {
        g_pro_usb_bench_cfg.enable_nump15   = 1u;
        g_pro_usb_bench_cfg.enable_incr16   = 1u;
        g_pro_usb_bench_cfg.enable_zlp_skip = 1u;
    } else {
        g_pro_usb_bench_cfg.enable_nump15   = 0u;
        g_pro_usb_bench_cfg.enable_incr16   = 0u;
        g_pro_usb_bench_cfg.enable_zlp_skip = 0u;
    }
}

#ifdef __arm__
PRO_USBC_NO_NEON
static uint32_t hw_dwc3_rd32(uint32_t addr, void *ctx) {
    (void)ctx;
    return *(volatile uint32_t *)(uintptr_t)addr;
}

PRO_USBC_NO_NEON
static void hw_dwc3_wr32(uint32_t addr, uint32_t val, void *ctx) {
    (void)ctx;
    *(volatile uint32_t *)(uintptr_t)addr = val;
}
#endif

PRO_USBC_NO_NEON
uint32_t gfx_pro_dwc3_apply_live_bench(void) {
    usb_bench_ensure_defaults();
    g_pro_usb_bench_stats.tune_calls += 1u;
#ifdef __arm__
    const GfxProDwc3MmioOps ops = { hw_dwc3_rd32, hw_dwc3_wr32, (void *)0 };
    const uint32_t base = PRO_DWC3_MMIO_BASE;

    g_pro_usb_bench_stats.last_dcfg_before = hw_dwc3_rd32(base + PRO_DWC3_OFF_DCFG, (void *)0);
    g_pro_usb_bench_stats.last_bus0_before = hw_dwc3_rd32(base + PRO_DWC3_OFF_GSBUSCFG0, (void *)0);
    g_pro_usb_bench_stats.last_gtxfifo0    = hw_dwc3_rd32(base + PRO_DWC3_OFF_GTXFIFOSIZ0, (void *)0);
    g_pro_usb_bench_stats.last_gtxfifo1    = hw_dwc3_rd32(base + PRO_DWC3_OFF_GTXFIFOSIZ1, (void *)0);
    g_pro_usb_bench_stats.last_gtxfifo2    = hw_dwc3_rd32(base + PRO_DWC3_OFF_GTXFIFOSIZ2, (void *)0);
    g_pro_usb_bench_stats.last_grxfifo0    = hw_dwc3_rd32(base + PRO_DWC3_OFF_GRXFIFOSIZ0, (void *)0);

    GfxProDwc3TuneConfig cfg;
    cfg.nump           = (g_pro_usb_bench_cfg.enable_nump15 != 0u) ? PRO_DWC3_DCFG_TUNED_NUMP : 1u;
    cfg.enable_incr16  = (g_pro_usb_bench_cfg.enable_incr16 != 0u) ? 1u : 0u;
    cfg.txfifo1_depth  = 0u; /* Never resize FIFOs while RUN_STOP=1 */
    cfg.txfifo1_start  = 0u;
    cfg.txfifo_ram_max = 0u;

    const uint32_t mask = gfx_pro_dwc3_apply_tuning(base, &ops, &cfg);
    g_pro_usb_bench_stats.last_applied_mask = mask;
    g_pro_usb_bench_stats.last_dcfg_after   = hw_dwc3_rd32(base + PRO_DWC3_OFF_DCFG, (void *)0);
    g_pro_usb_bench_stats.last_bus0_after   = hw_dwc3_rd32(base + PRO_DWC3_OFF_GSBUSCFG0, (void *)0);
    return mask;
#else
    g_pro_usb_bench_stats.last_applied_mask = 0u;
    return 0u;
#endif
}

/* =========================================================================
 * 2. Zero-Copy 34-Bit Upper-SDRAM Tethered RAW (`0x021c5cb0` -> `0x021acc48`)
 * ========================================================================= */

PRO_USBC_NO_NEON
uint32_t gfx_pro_usb_build_64bit_trb_chain(GfxProDwc3Trb *trbs,
                                           uint32_t trb_cap,
                                           uint64_t pa64,
                                           uint32_t total_bytes,
                                           uint32_t ioc_every_trb) {
    if (!trbs || trb_cap == 0u || total_bytes == 0u) {
        return 0u;
    }

    /* Compute required TRBs using overflow-free 32-bit math (no 64-bit div!) */
    uint32_t n = ((total_bytes - 1u) / PRO_DWC3_TRB_MAX_BYTES) + 1u;
    if (n > trb_cap) {
        return 0u;
    }

    uint64_t cur_pa = pa64;
    uint32_t rem = total_bytes;

    for (uint32_t i = 0u; i < n; i++) {
        uint32_t chunk = (rem > PRO_DWC3_TRB_MAX_BYTES) ? PRO_DWC3_TRB_MAX_BYTES : rem;
        uint32_t is_last = (i + 1u == n) ? 1u : 0u;
        uint32_t ctrl = PRO_DWC3_TRB_CTRL_NORMAL;
        if (is_last) {
            ctrl |= PRO_DWC3_TRB_CTRL_LST | PRO_DWC3_TRB_CTRL_IOC;
        } else {
            ctrl |= PRO_DWC3_TRB_CTRL_CHN;
            if (ioc_every_trb != 0u) {
                ctrl |= PRO_DWC3_TRB_CTRL_IOC;
            }
        }
        trbs[i].bpl  = (uint32_t)(cur_pa & 0xFFFFFFFFULL);
        trbs[i].bph  = (uint32_t)(cur_pa >> 32);
        trbs[i].size = chunk & 0x00FFFFFFu;
        trbs[i].ctrl = ctrl; /* HWO set below after barrier! */
        cur_pa += (uint64_t)chunk;
        rem -= chunk;
    }

    /* Set HWO in reverse order so DMA cannot race ahead before chain is ready! */
    cp15_dsb_sy();
    for (uint32_t i = n; i > 0u; ) {
        i--;
        trbs[i].ctrl |= PRO_DWC3_TRB_CTRL_HWO;
    }
    cp15_dsb_sy();
    return n;
}

PRO_USBC_NO_NEON
uint32_t gfx_pro_dwc3_submit_ep_cmd(uint32_t mmio_base,
                                    const GfxProDwc3MmioOps *ops,
                                    uint32_t phys_ep,
                                    uint32_t cmd_opcode,
                                    uint32_t xfer_rsc_idx,
                                    uint64_t trb_ring_pa,
                                    uint32_t max_polls) {
    if (!ops || !ops->rd32 || !ops->wr32 || phys_ep >= 32u || max_polls == 0u) {
        return 1u;
    }
    uint32_t ep_off = phys_ep * 0x10u;
    uint32_t cmd = (cmd_opcode & 0x0Fu) | PRO_DWC3_DEPCMD_CMDACT;

    if (cmd_opcode == PRO_DWC3_DEPCMD_DEPSTRTXFER) {
        ops->wr32(mmio_base + PRO_DWC3_OFF_DEPCMDPAR2 + ep_off, 0u, ops->ctx);
        ops->wr32(mmio_base + PRO_DWC3_OFF_DEPCMDPAR1 + ep_off,
                  (uint32_t)(trb_ring_pa & 0xFFFFFFFFULL), ops->ctx);
        ops->wr32(mmio_base + PRO_DWC3_OFF_DEPCMDPAR0 + ep_off,
                  (uint32_t)(trb_ring_pa >> 32), ops->ctx);
    } else if (cmd_opcode == PRO_DWC3_DEPCMD_DEPUPDXFER) {
        ops->wr32(mmio_base + PRO_DWC3_OFF_DEPCMDPAR2 + ep_off, 0u, ops->ctx);
        ops->wr32(mmio_base + PRO_DWC3_OFF_DEPCMDPAR1 + ep_off, 0u, ops->ctx);
        ops->wr32(mmio_base + PRO_DWC3_OFF_DEPCMDPAR0 + ep_off, 0u, ops->ctx);
        cmd |= (xfer_rsc_idx & 0x7Fu) << PRO_DWC3_DEPCMD_PARAM_SHIFT;
    } else {
        return 1u;
    }

    ops->wr32(mmio_base + PRO_DWC3_OFF_DEPCMD + ep_off, cmd, ops->ctx);

    for (uint32_t i = 0u; i < max_polls; i++) {
        uint32_t st = ops->rd32(mmio_base + PRO_DWC3_OFF_DEPCMD + ep_off, ops->ctx);
        if ((st & PRO_DWC3_DEPCMD_CMDACT) == 0u) {
            return 0u;
        }
    }
    return 1u;
}

/* =========================================================================
 * 3. Double-Buffered 4-8 MiB SD->USB MTP Ping-Pong + Unified 12 B PTP Header
 * ========================================================================= */

PRO_USBC_NO_NEON
void gfx_pro_ptp_pack_data_header(uint8_t out_12[12],
                                  uint64_t payload_bytes,
                                  uint16_t opcode,
                                  uint32_t trans_id) {
    if (!out_12) {
        return;
    }
    uint64_t total = payload_bytes + (uint64_t)PRO_PTP_HEADER_BYTES;
    uint32_t len32 = (total >= 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)total;
    wr32_le(out_12 + 0u, len32);
    wr16_le(out_12 + 4u, PRO_PTP_CONTAINER_DATA);
    wr16_le(out_12 + 6u, opcode);
    wr32_le(out_12 + 8u, trans_id);
}

PRO_USBC_NO_NEON
uint32_t gfx_pro_mtp_pp_init(GfxProMtpPingPong *pp,
                             uint64_t buf0_pa,
                             uint64_t buf1_pa,
                             uint64_t hdr_pa,
                             uint32_t chunk_bytes,
                             uint64_t file_bytes,
                             uint16_t ptp_opcode,
                             uint32_t ptp_trans_id) {
    if (!pp || buf0_pa == 0u || buf1_pa == 0u || hdr_pa == 0u) {
        return 1u;
    }
    if (chunk_bytes == 0u || (chunk_bytes & 511u) != 0u || chunk_bytes > PRO_DWC3_TRB_MAX_BYTES) {
        return 1u;
    }
    pp->buf_pa[0] = buf0_pa;
    pp->buf_pa[1] = buf1_pa;
    pp->hdr_pa = hdr_pa;
    pp->chunk_bytes = chunk_bytes;
    pp->total_file_bytes = file_bytes;
    pp->sd_offset = 0u;
    pp->usb_queued_bytes = 0u;
    pp->usb_sent_bytes = 0u;
    pp->buf_len[0] = 0u;
    pp->buf_len[1] = 0u;
    pp->buf_state[0] = (uint8_t)PRO_MTP_BUF_IDLE;
    pp->buf_state[1] = (uint8_t)PRO_MTP_BUF_IDLE;
    pp->next_sd_slot = 0u;
    pp->next_usb_slot = 0u;
    pp->header_pending = 1u;
    /* Bitwise mod-1024 (zero 64-bit div!): ZLP needed if total USB transfer
     * (12 + file_bytes) is an exact multiple of 1024 B SuperSpeed MPS! */
    pp->zlp_needed = ((((uint32_t)file_bytes + PRO_PTP_HEADER_BYTES) & 1023u) == 0u) ? 1u : 0u;
    pp->aborted = 0u;
    pp->reserved0 = 0u;
    gfx_pro_ptp_pack_data_header(pp->ptp_hdr, file_bytes, ptp_opcode, ptp_trans_id);
    return 0u;
}

PRO_USBC_NO_NEON
int32_t gfx_pro_mtp_pp_next_sd_read(GfxProMtpPingPong *pp,
                                    uint64_t *out_offset,
                                    uint32_t *out_len) {
    if (!pp || !out_offset || !out_len || pp->aborted != 0u) {
        return -1;
    }
    if (pp->sd_offset >= pp->total_file_bytes) {
        return -1;
    }
    uint32_t s = (uint32_t)(pp->next_sd_slot & 1u);
    if (pp->buf_state[s] == (uint8_t)PRO_MTP_BUF_IDLE) {
        uint64_t rem = pp->total_file_bytes - pp->sd_offset;
        uint32_t len = (rem > (uint64_t)pp->chunk_bytes) ? pp->chunk_bytes : (uint32_t)rem;
        pp->buf_state[s] = (uint8_t)PRO_MTP_BUF_SD_READING;
        pp->buf_len[s] = 0u;
        *out_offset = pp->sd_offset;
        *out_len = len;
        pp->sd_offset += (uint64_t)len;
        pp->next_sd_slot = (uint8_t)(s ^ 1u);
        return (int32_t)s;
    }
    return -1;
}

PRO_USBC_NO_NEON
void gfx_pro_mtp_pp_sd_done(GfxProMtpPingPong *pp, uint32_t slot, uint32_t bytes_read) {
    if (!pp || slot >= 2u) {
        return;
    }
    if (pp->buf_state[slot] != (uint8_t)PRO_MTP_BUF_SD_READING) {
        return;
    }
    if (bytes_read == 0u || bytes_read > pp->chunk_bytes) {
        /* Abort cleanly on SD read error/truncation instead of emitting a 0-byte
         * chained TRB and hanging forever waiting for total_file_bytes. */
        pp->buf_len[slot] = 0u;
        pp->buf_state[slot] = (uint8_t)PRO_MTP_BUF_IDLE;
        pp->aborted = 1u;
        return;
    }
    pp->buf_len[slot] = bytes_read;
    pp->buf_state[slot] = (uint8_t)PRO_MTP_BUF_READY;
}

PRO_USBC_NO_NEON
uint32_t gfx_pro_mtp_pp_next_usb_trbs(GfxProMtpPingPong *pp,
                                      GfxProDwc3Trb trbs_out[3],
                                      uint32_t *out_slot) {
    if (!pp || !trbs_out || !out_slot || pp->aborted != 0u) {
        return 0u;
    }
    /* Only 1 Bulk IN chunk active at a time on EP1 IN */
    if (pp->buf_state[0] == (uint8_t)PRO_MTP_BUF_USB_ACTIVE ||
        pp->buf_state[1] == (uint8_t)PRO_MTP_BUF_USB_ACTIVE) {
        return 0u;
    }

    /* Special case: 0-byte file -> send standalone 12 B PTP Data header and
     * mark slot 0 USB_ACTIVE so is_complete() waits for usb_done(pp, 0)! */
    if (pp->total_file_bytes == 0u && pp->header_pending != 0u) {
        pp->buf_state[0] = (uint8_t)PRO_MTP_BUF_USB_ACTIVE;
        pp->buf_len[0] = 0u;
        pp->header_pending = 0u;
        trbs_out[0].bpl  = (uint32_t)(pp->hdr_pa & 0xFFFFFFFFULL);
        trbs_out[0].bph  = (uint32_t)(pp->hdr_pa >> 32);
        trbs_out[0].size = PRO_PTP_HEADER_BYTES;
        trbs_out[0].ctrl = PRO_DWC3_TRB_CTRL_NORMAL | PRO_DWC3_TRB_CTRL_LST |
                           PRO_DWC3_TRB_CTRL_IOC | PRO_DWC3_TRB_CTRL_HWO;
        cp15_dsb_sy();
        *out_slot = 0u;
        return 1u;
    }

    uint32_t s = (uint32_t)(pp->next_usb_slot & 1u);
    if (pp->buf_state[s] == (uint8_t)PRO_MTP_BUF_READY) {
        uint32_t len = pp->buf_len[s];
        uint32_t is_last = ((pp->usb_queued_bytes + (uint64_t)len) >= pp->total_file_bytes) ? 1u : 0u;
        uint32_t emit_zlp = (is_last != 0u && pp->zlp_needed != 0u) ? 1u : 0u;
        uint32_t trb_n = 0u;

        pp->buf_state[s] = (uint8_t)PRO_MTP_BUF_USB_ACTIVE;
        pp->next_usb_slot = (uint8_t)(s ^ 1u);
        pp->usb_queued_bytes += (uint64_t)len;
        *out_slot = s;

        if (pp->header_pending != 0u) {
            /* Chunk 0 starts with 12 B PTP Data header (CHN=1, LST=0) chained
             * directly to the 512 B-aligned SD payload TRB! */
            trbs_out[trb_n].bpl  = (uint32_t)(pp->hdr_pa & 0xFFFFFFFFULL);
            trbs_out[trb_n].bph  = (uint32_t)(pp->hdr_pa >> 32);
            trbs_out[trb_n].size = PRO_PTP_HEADER_BYTES;
            trbs_out[trb_n].ctrl = PRO_DWC3_TRB_CTRL_NORMAL | PRO_DWC3_TRB_CTRL_CHN;
            trb_n += 1u;
            pp->header_pending = 0u;
        }

        /* Payload TRB:
         * - Intermediate chunks (`!is_last`): CHN=1 | IOC=1, LST=0 -> DWC3 packs
         *   the trailing 12 B seamlessly with the next chunk (ZERO short packet!)
         *   while firing XferInProgress IRQ per chunk to recycle the ping-pong buf!
         * - Final chunk (`is_last`, no ZLP): LST=1 | IOC=1 (ends container cleanly).
         * - Final chunk (`is_last`, ZLP needed): CHN=0, LST=0, IOC=0 -> exact 1024 B
         *   boundary followed immediately by 0-byte ZLP TRB (`LST=1 | IOC=1`)! */
        trbs_out[trb_n].bpl  = (uint32_t)(pp->buf_pa[s] & 0xFFFFFFFFULL);
        trbs_out[trb_n].bph  = (uint32_t)(pp->buf_pa[s] >> 32);
        trbs_out[trb_n].size = len & 0x00FFFFFFu;
        if (is_last == 0u) {
            trbs_out[trb_n].ctrl = PRO_DWC3_TRB_CTRL_NORMAL | PRO_DWC3_TRB_CTRL_CHN |
                                   PRO_DWC3_TRB_CTRL_IOC;
        } else if (emit_zlp == 0u) {
            trbs_out[trb_n].ctrl = PRO_DWC3_TRB_CTRL_NORMAL | PRO_DWC3_TRB_CTRL_LST |
                                   PRO_DWC3_TRB_CTRL_IOC;
        } else {
            trbs_out[trb_n].ctrl = PRO_DWC3_TRB_CTRL_NORMAL;
        }
        trb_n += 1u;

        if (emit_zlp != 0u) {
            trbs_out[trb_n].bpl  = (uint32_t)(pp->hdr_pa & 0xFFFFFFFFULL);
            trbs_out[trb_n].bph  = (uint32_t)(pp->hdr_pa >> 32);
            trbs_out[trb_n].size = 0u;
            trbs_out[trb_n].ctrl = PRO_DWC3_TRB_CTRL_NORMAL | PRO_DWC3_TRB_CTRL_LST |
                                   PRO_DWC3_TRB_CTRL_IOC;
            trb_n += 1u;
        }

        /* Arm HWO in reverse order so DMA never observes a partially written batch */
        cp15_dsb_sy();
        for (uint32_t i = trb_n; i > 0u; ) {
            i--;
            trbs_out[i].ctrl |= PRO_DWC3_TRB_CTRL_HWO;
        }
        cp15_dsb_sy();
        return trb_n;
    }
    return 0u;
}

PRO_USBC_NO_NEON
void gfx_pro_mtp_pp_usb_done(GfxProMtpPingPong *pp, uint32_t slot) {
    if (!pp || slot >= 2u) {
        return;
    }
    if (pp->buf_state[slot] != (uint8_t)PRO_MTP_BUF_USB_ACTIVE) {
        return;
    }
    pp->usb_sent_bytes += (uint64_t)pp->buf_len[slot];
    pp->buf_len[slot] = 0u;
    pp->buf_state[slot] = (uint8_t)PRO_MTP_BUF_IDLE;
}

PRO_USBC_NO_NEON
uint32_t gfx_pro_mtp_pp_is_complete(const GfxProMtpPingPong *pp) {
    if (!pp || pp->aborted != 0u) {
        return 0u;
    }
    return (pp->header_pending == 0u &&
            pp->usb_sent_bytes >= pp->total_file_bytes &&
            pp->buf_state[0] == (uint8_t)PRO_MTP_BUF_IDLE &&
            pp->buf_state[1] == (uint8_t)PRO_MTP_BUF_IDLE)
               ? 1u
               : 0u;
}

/* =========================================================================
 * 4. Tethered Live-View Resolution Unlock (`0x02529b80` & `0x0250fc24`)
 * ========================================================================= */

static const GfxProUsbLiveViewGeom kProUsbLvGeoms[5] = {
    {  320u,  240u, 30u,   32u }, /* 0: Stock QVGA */
    {  640u,  480u, 60u,   96u }, /* 1: Stock VGA */
    { 1920u, 1080u, 60u,  320u }, /* 2: Unlocked FHD 1080p60 (replaces 1024x768) */
    { 1600u, 1200u, 60u,  320u }, /* 3: Unlocked 4:3 UXGA 1600x1200@60 */
    { 3840u, 2160u, 30u, 1024u }  /* 4: Unlocked 4K UHD 2160p30 (UVC Bulk MJPEG) */
};

PRO_USBC_NO_NEON
uint32_t gfx_pro_usb_resolve_lv_geom(uint32_t lv_mode, GfxProUsbLiveViewGeom *out) {
    if (!out || lv_mode >= 5u) {
        return 0u;
    }
    *out = kProUsbLvGeoms[lv_mode];
    return 1u;
}

/* =========================================================================
 * 5. Driverless Native UVC 1.5 Bulk MJPEG Engine (1080p60 / 4K30 / 720p60)
 * ========================================================================= */

typedef struct UvcFrameSpec {
    uint16_t width;
    uint16_t height;
    uint32_t interval_100ns;
    uint32_t max_frame_bytes;
    uint32_t min_bitrate;
    uint32_t max_bitrate;
    uint32_t max_payload_bytes;
} UvcFrameSpec;

static const UvcFrameSpec kUvcFrameSpecs[PRO_UVC_FRAME_COUNT] = {
    /* 1: 1920x1080 @ 60 fps (166,666 * 100ns = 16.67 ms) */
    { 1920u, 1080u, 166666u,  524288u,  32000000u, 250000000u, 65536u },
    /* 2: 3840x2160 @ 30 fps (333,333 * 100ns = 33.33 ms) */
    { 3840u, 2160u, 333333u, 1572864u,  64000000u, 380000000u, 65536u },
    /* 3: 1280x720  @ 60 fps (166,666 * 100ns = 16.67 ms) */
    { 1280u,  720u, 166666u,  262144u,  16000000u, 125000000u, 65536u }
};

PRO_USBC_NO_NEON
uint32_t gfx_pro_uvc_build_ss_config_desc(uint8_t *out, uint32_t out_cap) {
    if (!out || out_cap < PRO_UVC_SS_CONFIG_DESC_BYTES) {
        return 0u;
    }

    uint32_t o = 0u;

    /* 1. Configuration Descriptor (9 B) */
    out[o + 0u] = 9u;                           /* bLength */
    out[o + 1u] = 0x02u;                        /* CONFIGURATION */
    wr16_le(out + o + 2u, PRO_UVC_SS_CONFIG_DESC_BYTES);
    out[o + 4u] = 2u;                           /* bNumInterfaces (VC + VS) */
    out[o + 5u] = 1u;                           /* bConfigurationValue */
    out[o + 6u] = 0u;                           /* iConfiguration */
    out[o + 7u] = 0xC0u;                        /* Self-powered */
    out[o + 8u] = 0u;                           /* bMaxPower */
    o += 9u;

    /* 2. Interface Association Descriptor (IAD, 8 B) */
    out[o + 0u] = 8u;
    out[o + 1u] = 0x0Bu;                        /* INTERFACE_ASSOCIATION */
    out[o + 2u] = 0u;                           /* bFirstInterface */
    out[o + 3u] = 2u;                           /* bInterfaceCount */
    out[o + 4u] = 0x0Eu;                        /* CC_VIDEO */
    out[o + 5u] = 0x03u;                        /* SC_VIDEO_INTERFACE_COLLECTION */
    out[o + 6u] = 0x00u;                        /* PC_PROTOCOL_UNDEFINED (UVC 1.5 Table 3-1) */
    out[o + 7u] = 0u;
    o += 8u;

    /* 3. VideoControl Interface 0 Descriptor (9 B) */
    out[o + 0u] = 9u;
    out[o + 1u] = 0x04u;                        /* INTERFACE */
    out[o + 2u] = 0u;                           /* bInterfaceNumber = 0 */
    out[o + 3u] = 0u;                           /* bAlternateSetting = 0 */
    out[o + 4u] = 0u;                           /* bNumEndpoints = 0 (EP0 only) */
    out[o + 5u] = 0x0Eu;                        /* CC_VIDEO */
    out[o + 6u] = 0x01u;                        /* SC_VIDEOCONTROL */
    out[o + 7u] = 0x01u;                        /* PC_PROTOCOL_15 */
    out[o + 8u] = 0u;
    o += 9u;

    /* 4. Class-Specific VC Interface Header (13 B, wTotalLength = 13+18+9 = 40) */
    out[o + 0u] = 13u;
    out[o + 1u] = 0x24u;                        /* CS_INTERFACE */
    out[o + 2u] = 0x01u;                        /* VC_HEADER */
    wr16_le(out + o + 3u, 0x0150u);             /* bcdUVC = 1.50 */
    wr16_le(out + o + 5u, 40u);                 /* wTotalLength (VC CS descs) */
    wr32_le(out + o + 7u, 27000000u);           /* dwClockFrequency = 27 MHz */
    out[o + 11u] = 1u;                          /* bInCollection */
    out[o + 12u] = 1u;                          /* baInterfaceNr(1) = VS intf 1 */
    o += 13u;

    /* 5. Camera Input Terminal Descriptor (18 B, Terminal ID 1) */
    out[o + 0u] = 18u;
    out[o + 1u] = 0x24u;                        /* CS_INTERFACE */
    out[o + 2u] = 0x02u;                        /* VC_INPUT_TERMINAL */
    out[o + 3u] = 1u;                           /* bTerminalID = 1 */
    wr16_le(out + o + 4u, 0x0201u);             /* ITT_CAMERA */
    out[o + 6u] = 0u;                           /* bAssocTerminal */
    out[o + 7u] = 0u;                           /* iTerminal */
    wr16_le(out + o + 8u, 0u);                  /* wObjectiveFocalLengthMin */
    wr16_le(out + o + 10u, 0u);                 /* wObjectiveFocalLengthMax */
    wr16_le(out + o + 12u, 0u);                 /* wOcularFocalLength */
    out[o + 14u] = 3u;                          /* bControlSize */
    out[o + 15u] = 0u; out[o + 16u] = 0u; out[o + 17u] = 0u;
    o += 18u;

    /* 6. USB Streaming Output Terminal Descriptor (9 B, Terminal ID 2) */
    out[o + 0u] = 9u;
    out[o + 1u] = 0x24u;                        /* CS_INTERFACE */
    out[o + 2u] = 0x03u;                        /* VC_OUTPUT_TERMINAL */
    out[o + 3u] = 2u;                           /* bTerminalID = 2 */
    wr16_le(out + o + 4u, 0x0101u);             /* TT_STREAMING */
    out[o + 6u] = 0u;                           /* bAssocTerminal */
    out[o + 7u] = 1u;                           /* bSourceID = 1 (Camera Terminal) */
    out[o + 8u] = 0u;                           /* iTerminal */
    o += 9u;

    /* 7. VideoStreaming Interface 1 Descriptor (9 B, Bulk EP1 IN) */
    out[o + 0u] = 9u;
    out[o + 1u] = 0x04u;                        /* INTERFACE */
    out[o + 2u] = 1u;                           /* bInterfaceNumber = 1 */
    out[o + 3u] = 0u;                           /* bAlternateSetting = 0 (Bulk uses alt 0) */
    out[o + 4u] = 1u;                           /* bNumEndpoints = 1 */
    out[o + 5u] = 0x0Eu;                        /* CC_VIDEO */
    out[o + 6u] = 0x02u;                        /* SC_VIDEOSTREAMING */
    out[o + 7u] = 0x01u;                        /* PC_PROTOCOL_15 */
    out[o + 8u] = 0u;
    o += 9u;

    /* 8. Class-Specific VS Input Header (14 B, wTotalLength = 14+11+90+6 = 121) */
    out[o + 0u] = 14u;
    out[o + 1u] = 0x24u;                        /* CS_INTERFACE */
    out[o + 2u] = 0x01u;                        /* VS_INPUT_HEADER */
    out[o + 3u] = 1u;                           /* bNumFormats = 1 (MJPEG) */
    wr16_le(out + o + 4u, 121u);                /* wTotalLength (VS CS descs) */
    out[o + 6u] = PRO_UVC_EP_BULK_IN;           /* bEndpointAddress = 0x81 */
    out[o + 7u] = 0u;                           /* bmInfo */
    out[o + 8u] = 2u;                           /* bTerminalLink = 2 */
    out[o + 9u] = 0u;                           /* bStillCaptureMethod */
    out[o + 10u] = 0u;                          /* bTriggerSupport */
    out[o + 11u] = 0u;                          /* bTriggerUsage */
    out[o + 12u] = 1u;                          /* bControlSize */
    out[o + 13u] = 0u;                          /* bmaControls(1) */
    o += 14u;

    /* 9. VS Format MJPEG Descriptor (11 B) */
    out[o + 0u] = 11u;
    out[o + 1u] = 0x24u;                        /* CS_INTERFACE */
    out[o + 2u] = 0x06u;                        /* VS_FORMAT_MJPEG */
    out[o + 3u] = 1u;                           /* bFormatIndex = 1 */
    out[o + 4u] = PRO_UVC_FRAME_COUNT;          /* bNumFrameDescriptors = 3 */
    out[o + 5u] = 0x01u;                        /* bmFlags: FixedSizeSamples */
    out[o + 6u] = PRO_UVC_FRAME_1080P60;        /* bDefaultFrameIndex = 1 */
    out[o + 7u] = 0u; out[o + 8u] = 0u;         /* Aspect ratio X/Y */
    out[o + 9u] = 0u;                           /* bmInterlaceFlags */
    out[o + 10u] = 0u;                          /* bCopyProtect */
    o += 11u;

    /* 10. 3x VS Frame MJPEG Descriptors (30 B each = 90 B) */
    for (uint32_t fi = 0u; fi < PRO_UVC_FRAME_COUNT; fi++) {
        const UvcFrameSpec *fs = &kUvcFrameSpecs[fi];
        out[o + 0u] = 30u;
        out[o + 1u] = 0x24u;                    /* CS_INTERFACE */
        out[o + 2u] = 0x07u;                    /* VS_FRAME_MJPEG */
        out[o + 3u] = (uint8_t)(fi + 1u);       /* bFrameIndex 1..3 */
        out[o + 4u] = 0u;                       /* bmCapabilities */
        wr16_le(out + o + 5u, fs->width);
        wr16_le(out + o + 7u, fs->height);
        wr32_le(out + o + 9u, fs->min_bitrate);
        wr32_le(out + o + 13u, fs->max_bitrate);
        wr32_le(out + o + 17u, fs->max_frame_bytes);
        wr32_le(out + o + 21u, fs->interval_100ns);
        out[o + 25u] = 1u;                      /* bFrameIntervalType = 1 discrete */
        wr32_le(out + o + 26u, fs->interval_100ns);
        o += 30u;
    }

    /* 11. VS Color Matching Descriptor (6 B, BT.709 / sRGB) */
    out[o + 0u] = 6u;
    out[o + 1u] = 0x24u;                        /* CS_INTERFACE */
    out[o + 2u] = 0x0Du;                        /* VS_COLORFORMAT */
    out[o + 3u] = 1u;                           /* BT.709 / sRGB primaries */
    out[o + 4u] = 1u;                           /* BT.709 transfer */
    out[o + 5u] = 1u;                           /* BT.709 matrix */
    o += 6u;

    /* 12. Bulk IN Endpoint Descriptor (7 B, EP1 IN 0x81, 1024 B SS) */
    out[o + 0u] = 7u;
    out[o + 1u] = 0x05u;                        /* ENDPOINT */
    out[o + 2u] = PRO_UVC_EP_BULK_IN;
    out[o + 3u] = 0x02u;                        /* Bulk */
    wr16_le(out + o + 4u, PRO_UVC_MAX_PKT_SS);
    out[o + 6u] = 0u;                           /* bInterval */
    o += 7u;

    /* 13. SuperSpeed Endpoint Companion Descriptor (6 B, bMaxBurst=15 = 16 KiB) */
    out[o + 0u] = 6u;
    out[o + 1u] = 0x30u;                        /* SS_ENDPOINT_COMPANION */
    out[o + 2u] = PRO_UVC_SS_MAX_BURST;
    out[o + 3u] = 0u;                           /* bmAttributes (no streams) */
    wr16_le(out + o + 4u, 0u);                  /* wBytesPerInterval (0 for Bulk) */
    o += 6u;

    return o;
}

PRO_USBC_NO_NEON
static void uvc_fill_default_pc(GfxProUvcProbeCommit *pc, uint8_t frame_idx) {
    if (frame_idx < 1u || frame_idx > PRO_UVC_FRAME_COUNT) {
        frame_idx = PRO_UVC_FRAME_1080P60;
    }
    const UvcFrameSpec *fs = &kUvcFrameSpecs[frame_idx - 1u];
    pc->bmHint = 1u;
    pc->bFormatIndex = 1u;
    pc->bFrameIndex = frame_idx;
    pc->dwFrameInterval = fs->interval_100ns;
    pc->wKeyFrameRate = 0u;
    pc->wPFrameRate = 0u;
    pc->wCompQuality = 8500u;
    pc->wCompWindowSize = 0u;
    pc->wDelay = 10u;
    pc->dwMaxVideoFrameSize = fs->max_frame_bytes;
    pc->dwMaxPayloadTransferSize = fs->max_payload_bytes;
    pc->dwClockFrequency = 27000000u;
    pc->bmFramingInfo = 0x03u; /* FID + EOF supported */
    pc->bPreferedVersion = 1u;
    pc->bMinVersion = 1u;
    pc->bMaxVersion = 1u;
    pc->bUsage = 0u;
    pc->bBitDepthLuma = 8u;
    pc->bmSettings = 0u;
    pc->bMaxNumberOfRefFramesPlus1 = 0u;
    pc->bmRateControlModes = 0u;
    pc->bmLayoutPerStream = 0u;
}

PRO_USBC_NO_NEON
static void uvc_pack_pc(const GfxProUvcProbeCommit *pc, uint8_t *buf, uint32_t len) {
    for (uint32_t i = 0u; i < len; i++) {
        buf[i] = 0u;
    }
    if (len < PRO_UVC_PROBE_COMMIT_LEN_11) {
        return;
    }
    wr16_le(buf + 0u, pc->bmHint);
    buf[2u] = pc->bFormatIndex;
    buf[3u] = pc->bFrameIndex;
    wr32_le(buf + 4u, pc->dwFrameInterval);
    wr16_le(buf + 8u, pc->wKeyFrameRate);
    wr16_le(buf + 10u, pc->wPFrameRate);
    wr16_le(buf + 12u, pc->wCompQuality);
    wr16_le(buf + 14u, pc->wCompWindowSize);
    wr16_le(buf + 16u, pc->wDelay);
    wr32_le(buf + 18u, pc->dwMaxVideoFrameSize);
    wr32_le(buf + 22u, pc->dwMaxPayloadTransferSize);
    if (len >= 34u) {
        wr32_le(buf + 26u, pc->dwClockFrequency);
        buf[30u] = pc->bmFramingInfo;
        buf[31u] = pc->bPreferedVersion;
        buf[32u] = pc->bMinVersion;
        buf[33u] = pc->bMaxVersion;
    }
    if (len >= PRO_UVC_PROBE_COMMIT_LEN_15) {
        buf[34u] = pc->bUsage;
        buf[35u] = pc->bBitDepthLuma;
        buf[36u] = pc->bmSettings;
        buf[37u] = pc->bMaxNumberOfRefFramesPlus1;
        wr16_le(buf + 38u, pc->bmRateControlModes);
        wr32_le(buf + 40u, (uint32_t)(pc->bmLayoutPerStream & 0xFFFFFFFFULL));
        wr32_le(buf + 44u, (uint32_t)(pc->bmLayoutPerStream >> 32));
    }
}

PRO_USBC_NO_NEON
void gfx_pro_uvc_init(GfxProUvcState *st) {
    if (!st) {
        return;
    }
    uvc_fill_default_pc(&st->probe, PRO_UVC_FRAME_1080P60);
    uvc_fill_default_pc(&st->commit, PRO_UVC_FRAME_1080P60);
    st->frames_sent = 0u;
    st->bytes_sent = 0u;
    st->streaming = 0u;
    st->fid = 0u;
    st->active_frame = PRO_UVC_FRAME_1080P60;
    st->reserved0 = 0u;
}

PRO_USBC_NO_NEON
uint32_t gfx_pro_uvc_handle_control(GfxProUvcState *st,
                                    uint8_t bRequest,
                                    uint8_t control_selector,
                                    uint8_t *data,
                                    uint32_t *data_len,
                                    uint32_t data_cap) {
    if (!st || !data || !data_len) {
        return 1u;
    }
    if (control_selector != PRO_UVC_VS_PROBE_CONTROL &&
        control_selector != PRO_UVC_VS_COMMIT_CONTROL) {
        return 1u;
    }

    if (bRequest == PRO_UVC_REQ_GET_INFO) {
        if (data_cap < 1u) { return 1u; }
        data[0] = 0x03u; /* GET + SET supported */
        *data_len = 1u;
        return 0u;
    }
    if (bRequest == PRO_UVC_REQ_GET_LEN) {
        if (data_cap < 2u) { return 1u; }
        wr16_le(data, PRO_UVC_PROBE_COMMIT_LEN_15);
        *data_len = 2u;
        return 0u;
    }

    GfxProUvcProbeCommit tmp;

    if (bRequest == PRO_UVC_REQ_SET_CUR) {
        uint32_t len = *data_len;
        if (len < PRO_UVC_PROBE_COMMIT_LEN_11) {
            return 1u;
        }
        uint8_t fi = data[3u];
        if (fi < 1u || fi > PRO_UVC_FRAME_COUNT) {
            fi = PRO_UVC_FRAME_1080P60;
        }
        uvc_fill_default_pc(&tmp, fi);
        tmp.bmHint = rd16_le(data + 0u);
        uint32_t req_pay = rd32_le(data + 22u);
        if (req_pay >= 1024u && req_pay <= tmp.dwMaxPayloadTransferSize) {
            tmp.dwMaxPayloadTransferSize = req_pay & ~1023u;
            if (tmp.dwMaxPayloadTransferSize < 1024u) {
                tmp.dwMaxPayloadTransferSize = 1024u;
            }
        }
        if (control_selector == PRO_UVC_VS_PROBE_CONTROL) {
            st->probe = tmp;
        } else {
            st->commit = tmp;
            st->active_frame = fi;
            st->streaming = 1u;
            st->fid = 0u;
        }
        return 0u;
    }

    /* GET_CUR / GET_MIN / GET_MAX / GET_DEF */
    uint32_t out_len = (*data_len >= PRO_UVC_PROBE_COMMIT_LEN_11 && *data_len <= PRO_UVC_PROBE_COMMIT_LEN_15)
                           ? *data_len
                           : PRO_UVC_PROBE_COMMIT_LEN_15;
    if (out_len > data_cap) {
        out_len = data_cap;
    }
    if (out_len < PRO_UVC_PROBE_COMMIT_LEN_11) {
        return 1u;
    }

    if (bRequest == PRO_UVC_REQ_GET_CUR) {
        tmp = (control_selector == PRO_UVC_VS_COMMIT_CONTROL) ? st->commit : st->probe;
    } else if (bRequest == PRO_UVC_REQ_GET_DEF) {
        uvc_fill_default_pc(&tmp, PRO_UVC_FRAME_1080P60);
    } else if (bRequest == PRO_UVC_REQ_GET_MIN) {
        /* UVC 1.5 Section 4.3.1.1: GET_MIN reflects the currently probed frame */
        uvc_fill_default_pc(&tmp, st->probe.bFrameIndex);
        tmp.wCompQuality = 1000u;
        tmp.dwMaxPayloadTransferSize = PRO_UVC_MAX_PKT_SS;
    } else if (bRequest == PRO_UVC_REQ_GET_MAX) {
        /* UVC 1.5 Section 4.3.1.1: GET_MAX reflects the currently probed frame */
        uvc_fill_default_pc(&tmp, st->probe.bFrameIndex);
        tmp.wCompQuality = 10000u;
    } else {
        return 1u;
    }

    uvc_pack_pc(&tmp, data, out_len);
    *data_len = out_len;
    return 0u;
}

PRO_USBC_NO_NEON
uint32_t gfx_pro_uvc_frame_mjpeg_to_trbs(GfxProUvcState *st,
                                         uint64_t jpeg_pa,
                                         uint32_t jpeg_len,
                                         uint32_t pts_27mhz,
                                         uint32_t scr_27mhz,
                                         uint16_t sof_token,
                                         uint8_t *hdr_pool,
                                         uint64_t hdr_pool_pa,
                                         uint32_t hdr_pool_cap_chunks,
                                         GfxProDwc3Trb *trbs_out,
                                         uint32_t trb_cap) {
    if (!st || !hdr_pool || !trbs_out || jpeg_pa == 0u || jpeg_len == 0u ||
        hdr_pool_pa == 0u || st->streaming == 0u) {
        return 0u;
    }
    uint32_t max_pay = st->commit.dwMaxPayloadTransferSize;
    if (max_pay <= PRO_UVC_HEADER_BYTES || max_pay > PRO_DWC3_TRB_MAX_BYTES) {
        return 0u;
    }
    uint32_t max_slice = max_pay - PRO_UVC_HEADER_BYTES;
    uint32_t chunks = ((jpeg_len - 1u) / max_slice) + 1u;
    uint32_t last_slice = jpeg_len - ((chunks - 1u) * max_slice);
    uint32_t last_pay_bytes = last_slice + PRO_UVC_HEADER_BYTES;
    /* In UVC Bulk mode, if the final payload transfer is strictly smaller than
     * dwMaxPayloadTransferSize AND an exact multiple of 1024 B SuperSpeed MPS,
     * append a 0-byte ZLP TRB so the host's Bulk URB terminates immediately! */
    uint32_t need_zlp = ((last_pay_bytes < max_pay) && ((last_pay_bytes & 1023u) == 0u)) ? 1u : 0u;
    if (chunks > hdr_pool_cap_chunks || trb_cap < need_zlp ||
        chunks > ((trb_cap - need_zlp) >> 1)) {
        return 0u;
    }
    uint32_t total_trbs = (chunks * 2u) + need_zlp;

    uint64_t cur_pa = jpeg_pa;
    uint32_t rem = jpeg_len;
    uint8_t fid_bit = st->fid & 1u;

    for (uint32_t c = 0u; c < chunks; c++) {
        uint32_t slice = (rem > max_slice) ? max_slice : rem;
        uint32_t is_last = (c + 1u == chunks) ? 1u : 0u;

        /* Write 12-byte UVC 1.5 payload header */
        uint8_t *h = hdr_pool + (c * PRO_UVC_HEADER_BYTES);
        uint8_t bm = (uint8_t)(fid_bit | PRO_UVC_HDR_PTS | PRO_UVC_HDR_SCR | PRO_UVC_HDR_EOH);
        if (is_last) {
            bm |= PRO_UVC_HDR_EOF;
        }
        h[0] = (uint8_t)PRO_UVC_HEADER_BYTES;
        h[1] = bm;
        wr32_le(h + 2u, pts_27mhz);
        wr32_le(h + 6u, scr_27mhz);
        wr16_le(h + 10u, (uint16_t)(sof_token & 0x07FFu));

        /* Paired DWC3 scatter-gather TRBs per UVC payload:
         * - t_hdr (12 B): NORMAL | CHN (merges seamlessly into first Bulk pkt)
         * - intermediate t_pay (65524 B): NORMAL (CHN=0, LST=0 -> completes 64 KiB
         *   TD and continues fetching next TRB in the same DEPSTRTXFER!)
         * - final t_pay: NORMAL | LST | IOC (unless ZLP TRB follows as final!) */
        uint64_t h_pa = hdr_pool_pa + (uint64_t)(c * PRO_UVC_HEADER_BYTES);
        GfxProDwc3Trb *t_hdr = &trbs_out[c * 2u];
        GfxProDwc3Trb *t_pay = &trbs_out[c * 2u + 1u];

        t_hdr->bpl  = (uint32_t)(h_pa & 0xFFFFFFFFULL);
        t_hdr->bph  = (uint32_t)(h_pa >> 32);
        t_hdr->size = PRO_UVC_HEADER_BYTES;
        t_hdr->ctrl = PRO_DWC3_TRB_CTRL_NORMAL | PRO_DWC3_TRB_CTRL_CHN;

        t_pay->bpl  = (uint32_t)(cur_pa & 0xFFFFFFFFULL);
        t_pay->bph  = (uint32_t)(cur_pa >> 32);
        t_pay->size = slice & 0x00FFFFFFu;
        t_pay->ctrl = PRO_DWC3_TRB_CTRL_NORMAL;
        if (is_last && need_zlp == 0u) {
            t_pay->ctrl |= PRO_DWC3_TRB_CTRL_LST | PRO_DWC3_TRB_CTRL_IOC;
        }

        cur_pa += (uint64_t)slice;
        rem -= slice;
    }

    if (need_zlp != 0u) {
        GfxProDwc3Trb *t_zlp = &trbs_out[chunks * 2u];
        t_zlp->bpl  = (uint32_t)(hdr_pool_pa & 0xFFFFFFFFULL);
        t_zlp->bph  = (uint32_t)(hdr_pool_pa >> 32);
        t_zlp->size = 0u;
        t_zlp->ctrl = PRO_DWC3_TRB_CTRL_NORMAL | PRO_DWC3_TRB_CTRL_LST | PRO_DWC3_TRB_CTRL_IOC;
    }

    /* Clean ONLY the written 12*chunks header pool bytes before arming HWO! */
    (void)gfx_pro_usb_dcache_clean_range((uintptr_t)hdr_pool, chunks * PRO_UVC_HEADER_BYTES);

    /* Arm HWO in reverse order so DMA never observes a partially written chain */
    for (uint32_t i = total_trbs; i > 0u; ) {
        i--;
        trbs_out[i].ctrl |= PRO_DWC3_TRB_CTRL_HWO;
    }
    cp15_dsb_sy();

    st->fid ^= 1u;
    st->frames_sent += 1u;
    st->bytes_sent += jpeg_len;
    return total_trbs;
}
