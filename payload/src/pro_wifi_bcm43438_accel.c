/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S 2.13 BCM43438A1 (USI WM-BN-BM-26_A) XApp-Safe Wireless Accelerator
 *
 * Pure freestanding ARMv7 integer implementation:
 *   - ZERO VFP/NEON instructions -> 0 D16..D31 / Q8..Q15 leaks.
 *   - ZERO libc dependencies -> 0 *UND*, 0 __aeabi_ldivmod.
 *   - Strict DCCIMVAC on unaligned head/tail cache lines (never discards dirty neighbors).
 *   - ZERO BKUP/NAND writes, ZERO NVRAM RF TX-power edits, ZERO XApp PTP-IP changes.
 */

#include "pro_wifi_bcm43438_accel.h"
#include "pro_ab_slots.h"
#ifndef PRO_SHARED_STATE
#if defined(__arm__) && !defined(PRO_WIFI_HOST_TEST)
#define PRO_SHARED_STATE __attribute__((section(".pro_shared_state")))
#else
#define PRO_SHARED_STATE
#endif
#endif

#include <stdint.h>

/* ============================================================================
 * 0. Global Config, Telemetry & Verified GFX100S 2.13 Patch Site Table
 * ============================================================================ */

#if defined(__arm__) && !defined(PRO_WIFI_HOST_TEST)
PRO_SHARED_STATE ProWifiAccelConfig g_pro_wifi_cfg;
PRO_SHARED_STATE ProWifiAccelStats  g_pro_wifi_stats;
PRO_SHARED_STATE static u32         g_pro_wifi_inited;

static inline void wifi_ensure_defaults(void) {
    u32 st = __atomic_load_n(&g_pro_wifi_inited, __ATOMIC_ACQUIRE);
    if (st == 2u) {
        return;
    }
    if (st == 0u &&
        __atomic_compare_exchange_n(&g_pro_wifi_inited, &st, 1u, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        gfx_pro_wifi_init_defaults(&g_pro_wifi_cfg);
        __atomic_store_n(&g_pro_wifi_inited, 2u, __ATOMIC_RELEASE);
        return;
    }
    while (__atomic_load_n(&g_pro_wifi_inited, __ATOMIC_ACQUIRE) != 2u) {
        __asm__ volatile("yield" ::: "memory");
    }
}
#else
ProWifiAccelConfig g_pro_wifi_cfg = {
    PRO_WIFI_SDIO_F2_BLKSIZE, /* sdio_f2_blksize = 512 B (stock 64 B) */
    1u,                       /* sdio_zero_copy = enabled */
    0u,                       /* sdio_hs_div1 = conservative OFF by default (opt-in 50 MHz) */
    4u,                       /* kasago_tx_retries = 4 bounded retries */
    1u,                       /* kasago_tx_sleep_ticks = 1 tick per retry */
    1u,                       /* tcp_wnd_scale = RFC 7323 enabled */
    1u,                       /* wl_trim_init_sleeps = trim 100 ms -> 10 ms */
    262144u,                  /* img_sndbuf_bytes = 256 KiB (stock 128 KiB) */
    32768u,                   /* img_rcvbuf_bytes = 32 KiB (stock 2 KiB) */
    131072u,                  /* ctrl_sndbuf_bytes = 128 KiB (stock 96 KiB) */
    200u                      /* tcp_rto_def_ms = 200 ms (stock 400 ms) */
};

ProWifiAccelStats g_pro_wifi_stats;
static inline void wifi_ensure_defaults(void) {}
#endif

/* Exact GFX100S 2.13 verified addresses & stock words (audited against stock v2.13 RAM) */
static const ProWifiPatchSite kProWifiPatchSites[] = {
    { GFX_DHD_SD_F2_BLKSZ_ADDR,       0x00000040u, "dhd_sd_f2_blksize (64 -> 512)" },
    { GFX_DHD_SD_DIVISOR_ADDR,        0x00000002u, "dhd_sd_divisor (2=25MHz, opt-in 1=50MHz)" },
    { GFX_SDIOH_CLIENT_INIT_BLK_ADDR, 0xE3A00040u, "sdstd_client_init mov r0,#64 (F1/keep 64)" },
    { GFX_SDIOH_REQ_BUF_BLK_ADDR,     0xE3540040u, "sdioh_request_buffer cmp r4,#64" },
    { GFX_SDIO_DMA_CACHE_CMP_ADDR,    0xE3530A01u, "xp4_sdio_dma cmp r3,#4096 (MVA sync)" },
    { GFX_KASAGO_WLAN_TX_SLEEP_ADDR,  0xE3A0000Au, "kasago_tx_cb mov r0,#10 (10-tick=100ms+drop)" },
    { GFX_KASAGO_TF_INIT_OPT31_ADDR,  0xE3A01902u, "kasago_tfinit opt31 mov r1,#32768" },
    { GFX_KASAGO_IMG_SOCKOPT_ADDR,    0xE92D4810u, "kasago_img_setsockopt (port 55742)" },
    { GFX_DHD_OSL_DELAY_ADDR,         0xE92D4800u, "dhd_osl_delay (100ms wl sleep trim)" }
};

void gfx_pro_wifi_init_defaults(ProWifiAccelConfig *cfg) {
    if (!cfg) {
        return;
    }
    cfg->sdio_f2_blksize       = PRO_WIFI_SDIO_F2_BLKSIZE;
    cfg->sdio_zero_copy        = 1u;
    cfg->sdio_hs_div1          = 0u;
    cfg->kasago_tx_retries     = 4u;
    cfg->kasago_tx_sleep_ticks = 1u;
    cfg->tcp_wnd_scale         = 1u;
    cfg->wl_trim_init_sleeps   = 1u;
    cfg->img_sndbuf_bytes      = 262144u;
    cfg->img_rcvbuf_bytes      = 32768u;
    cfg->ctrl_sndbuf_bytes     = 131072u;
    cfg->tcp_rto_def_ms        = 200u;
}

void gfx_pro_wifi_reset_stats(ProWifiAccelStats *st) {
    if (!st) {
        return;
    }
    u8 *p = (u8 *)st;
    for (u32 i = 0u; i < (u32)sizeof(*st); i++) {
        p[i] = 0u;
    }
}

const ProWifiPatchSite *gfx_pro_wifi_get_patch_sites(u32 *out_count) {
    if (out_count) {
        *out_count = (u32)(sizeof(kProWifiPatchSites) / sizeof(kProWifiPatchSites[0]));
    }
    return kProWifiPatchSites;
}

/* Freestanding, alignment-safe, zero-VFP copy helper (avoids libc memcpy *UND*) */
static void wifi_fast_copy(u8 *dst, const u8 *src, u32 len) {
    if (!dst || !src || len == 0u || dst == src) {
        return;
    }
    if ((((uintptr_t)dst | (uintptr_t)src) & 3u) == 0u) {
        u32 *dw = (u32 *)(void *)dst;
        const u32 *sw = (const u32 *)(const void *)src;
        while (len >= 16u) {
            dw[0] = sw[0];
            dw[1] = sw[1];
            dw[2] = sw[2];
            dw[3] = sw[3];
            dw += 4;
            sw += 4;
            len -= 16u;
        }
        while (len >= 4u) {
            *dw++ = *sw++;
            len -= 4u;
        }
        dst = (u8 *)dw;
        src = (const u8 *)sw;
    }
    while (len > 0u) {
        *dst++ = *src++;
        len--;
    }
}

/* ============================================================================
 * 1. SDIO F2 512 B Blocksize + CMD53 Zero-Copy SDMA Dispatcher
 * ============================================================================ */

u32 gfx_pro_wifi_sdio_blksize_for_func(const ProWifiAccelConfig *cfg, u32 func) {
    if (func == 2u) {
        u32 bs = cfg ? (u32)cfg->sdio_f2_blksize : PRO_WIFI_SDIO_F2_BLKSIZE;
        if (bs == 512u || bs == 256u || bs == 128u || bs == 64u) {
            return bs;
        }
        return PRO_WIFI_SDIO_F2_BLKSIZE;
    }
    /* Function 0/1 backplane control stays strictly 64 B */
    return PRO_WIFI_SDIO_F1_BLKSIZE;
}

u32 gfx_pro_wifi_build_cmd53_arg(u32 is_write, u32 func, u32 block_mode,
                                 u32 incr_addr, u32 reg_addr, u32 count) {
    /*
     * SDIO CMD53 (IO_RW_EXTENDED) 32-bit argument layout (matches 0x043c2880..0x043c2954):
     *   [31]    R/W flag (1=write, 0=read)
     *   [30:28] Function number (0..7)
     *   [27]    Block mode (1=blocks, 0=bytes)
     *   [26]    OP code (1=incrementing addr, 0=fixed FIFO addr)
     *   [25:9]  17-bit register address
     *   [8:0]   9-bit byte/block count (0 encodes 512 in byte mode)
     */
    u32 cnt9 = count & 0x1FFu;
    return ((is_write & 1u) << 31)
         | ((func & 7u) << 28)
         | ((block_mode & 1u) << 27)
         | ((incr_addr & 1u) << 26)
         | ((reg_addr & 0x1FFFFu) << 9)
         | cnt9;
}

u32 gfx_pro_wifi_is_zerocopy_eligible(const void *buf, u32 xfer_bytes) {
    if (!buf || xfer_bytes == 0u || xfer_bytes > GFX_SDIOH_BOUNCE_BUF_MAX) {
        return 0u;
    }
    /* Matches XP4 SDIO DMA alignment gates at 0x011f2ae4: (buf & 63)==0 && (len & 7)==0 */
    if ((((uintptr_t)buf) & (PRO_WIFI_CACHE_LINE_BYTES - 1u)) != 0u) {
        return 0u;
    }
    if ((xfer_bytes & 7u) != 0u) {
        return 0u;
    }
    return 1u;
}

i32 gfx_pro_wifi_sdio_cmd53_transfer(
    const ProWifiAccelConfig *cfg,
    ProWifiAccelStats *stats,
    u32 is_write,
    u32 func,
    u32 incr_addr,
    u32 reg_addr,
    void *user_buf,
    u32 len_bytes,
    void *bounce_buf,
    u32 bounce_cap,
    void *rsp_out,
    ProWifiCmd53Fn cmd53_fn,
    void *cmd53_ctx
) {
    if (!user_buf || !cmd53_fn || len_bytes == 0u || func > 7u) {
        return -1;
    }

    const u32 blksize = gfx_pro_wifi_sdio_blksize_for_func(cfg, func);
    const u32 allow_zc = (!cfg || cfg->sdio_zero_copy != 0u) ? 1u : 0u;

    u8 *cur = (u8 *)user_buf;
    u32 rem = len_bytes;
    u32 cur_reg = reg_addr & 0x1FFFFu;

    while (rem > 0u) {
        u32 block_mode = 0u;
        u32 count = 0u;
        u32 chunk = 0u;
        u32 use_zc = 0u;

        if (rem >= blksize) {
            /* Block mode: strictly floor(rem / blksize) so we NEVER overread user_buf! */
            u32 max_blks = rem / blksize;
            if (max_blks > PRO_WIFI_SDIO_MAX_BLK_COUNT) {
                max_blks = PRO_WIFI_SDIO_MAX_BLK_COUNT;
            }
            /* Cap zero-copy chunk to 64 KiB DMA window so >=64 KiB aligned bursts stay zero-copy! */
            u32 zc_max_blks = GFX_SDIOH_BOUNCE_BUF_MAX / blksize;
            u32 zc_blks = (max_blks > zc_max_blks) ? zc_max_blks : max_blks;
            u32 zc_chunk = zc_blks * blksize;
            if (allow_zc && zc_blks > 0u &&
                gfx_pro_wifi_is_zerocopy_eligible(cur, zc_chunk)) {
                use_zc = 1u;
                block_mode = 1u;
                count = zc_blks;
                chunk = zc_chunk;
            } else {
                if (!bounce_buf || bounce_cap < blksize) {
                    return -2;
                }
                u32 cap_blks = bounce_cap / blksize;
                if (max_blks > cap_blks) {
                    max_blks = cap_blks;
                }
                block_mode = 1u;
                count = max_blks;
                chunk = max_blks * blksize;
            }
        } else {
            /* Byte mode for tail < blksize (strictly <= 511 B, fits 9-bit count) */
            block_mode = 0u;
            chunk = rem;
            count = chunk;
            if (allow_zc && gfx_pro_wifi_is_zerocopy_eligible(cur, chunk)) {
                use_zc = 1u;
            } else if (!bounce_buf || bounce_cap < chunk) {
                return -2;
            }
        }

        const u32 arg = gfx_pro_wifi_build_cmd53_arg(
            is_write, func, block_mode, incr_addr, cur_reg, count
        );

        void *dma_buf = use_zc ? (void *)cur : bounce_buf;
        if (!use_zc && is_write) {
            wifi_fast_copy((u8 *)bounce_buf, cur, chunk);
        }

        const i32 rc = cmd53_fn(53u, arg, dma_buf, rsp_out, cmd53_ctx);
        if (rc != 0) {
            return rc;
        }

        if (!use_zc && !is_write) {
            wifi_fast_copy(cur, (const u8 *)bounce_buf, chunk);
        }

        if (stats) {
            if (func == 2u) {
                stats->sdio_f2_transfers++;
                if (block_mode != 0u && blksize > PRO_WIFI_SDIO_F1_BLKSIZE) {
                    const u32 stock_64b = (chunk + 63u) >> 6;
                    if (stock_64b > count) {
                        stats->sdio_blocks_saved += (stock_64b - count);
                    }
                }
            }
            if (use_zc) {
                stats->sdio_zero_copy_hits++;
            } else {
                stats->sdio_bounce_fallbacks++;
            }
        }

        cur += chunk;
        rem -= chunk;
        if (incr_addr != 0u) {
            cur_reg = (cur_reg + chunk) & 0x1FFFFu;
        }
    }

    return 0;
}

/* ============================================================================
 * 2. Strict MVA-Range Cache Sync (DCCIMVAC on Unaligned Head/Tail Lines!)
 * ============================================================================ */

static inline void emit_cache_line_op(
    ProWifiCacheOpKind op,
    uintptr_t line_addr,
    ProWifiCacheObserverFn observer,
    void *observer_ctx
) {
    if (observer) {
        observer(op, (u32)line_addr, observer_ctx);
        return;
    }
#if defined(__arm__) && !defined(__thumb__)
    const u32 mva = (u32)line_addr;
    if (op == PRO_CACHE_OP_DCCMVAC) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(mva) : "memory");
    } else if (op == PRO_CACHE_OP_DCIMVAC) {
        __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(mva) : "memory");
    } else if (op == PRO_CACHE_OP_DCCIMVAC) {
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(mva) : "memory");
    }
#else
    (void)op;
    (void)line_addr;
#endif
}

static inline void emit_dsb_sy(ProWifiCacheObserverFn observer, void *observer_ctx) {
    if (observer) {
        observer(PRO_CACHE_OP_DSB, 0u, observer_ctx);
        return;
    }
#if defined(__arm__) && !defined(__thumb__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

u32 gfx_pro_wifi_sdio_cache_sync(
    void *buf,
    u32 len,
    u32 is_rx,
    ProWifiAccelStats *stats,
    ProWifiCacheObserverFn observer,
    void *observer_ctx
) {
    if (!buf || len == 0u) {
        return 0u;
    }

    const uintptr_t mask = (uintptr_t)(PRO_WIFI_CACHE_LINE_BYTES - 1u);
    const uintptr_t start = (uintptr_t)buf;
    const uintptr_t end = start + (uintptr_t)len;
    if (end < start) {
        /* Guard against address wraparound */
        return 0u;
    }

    const uintptr_t first_line = start & ~mask;
    const uintptr_t last_line  = (end - 1u) & ~mask;
    u32 lines = 0u;

    if (is_rx == 0u) {
        /* TX (DMA reads RAM): clean all covering lines with DCCMVAC */
        for (uintptr_t cur = first_line; ; cur += PRO_WIFI_CACHE_LINE_BYTES) {
            emit_cache_line_op(PRO_CACHE_OP_DCCMVAC, cur, observer, observer_ctx);
            lines++;
            if (cur == last_line) {
                break;
            }
        }
        if (stats) {
            stats->cache_dccmvac_tx += lines;
        }
    } else {
        /*
         * RX (DMA writes RAM):
         *   - Unaligned head/tail lines MUST use DCCIMVAC (clean+invalidate) so
         *     adjacent dirty variables sharing the 64 B line are NEVER discarded!
         *   - Pure DCIMVAC is issued ONLY on fully-covered interior 64 B lines.
         */
        const u32 head_unaligned = ((start & mask) != 0u) ? 1u : 0u;
        const u32 tail_unaligned = ((end & mask) != 0u) ? 1u : 0u;

        if (first_line == last_line) {
            if (head_unaligned || tail_unaligned) {
                emit_cache_line_op(PRO_CACHE_OP_DCCIMVAC, first_line, observer, observer_ctx);
                if (stats) { stats->cache_dccimvac_edges++; }
            } else {
                emit_cache_line_op(PRO_CACHE_OP_DCIMVAC, first_line, observer, observer_ctx);
                if (stats) { stats->cache_dcimvac_inner++; }
            }
            lines = 1u;
        } else {
            /* Head line */
            if (head_unaligned) {
                emit_cache_line_op(PRO_CACHE_OP_DCCIMVAC, first_line, observer, observer_ctx);
                if (stats) { stats->cache_dccimvac_edges++; }
            } else {
                emit_cache_line_op(PRO_CACHE_OP_DCIMVAC, first_line, observer, observer_ctx);
                if (stats) { stats->cache_dcimvac_inner++; }
            }
            lines++;

            /* Strictly interior fully-covered lines */
            for (uintptr_t cur = first_line + PRO_WIFI_CACHE_LINE_BYTES;
                 cur < last_line;
                 cur += PRO_WIFI_CACHE_LINE_BYTES) {
                emit_cache_line_op(PRO_CACHE_OP_DCIMVAC, cur, observer, observer_ctx);
                lines++;
                if (stats) { stats->cache_dcimvac_inner++; }
            }

            /* Tail line */
            if (tail_unaligned) {
                emit_cache_line_op(PRO_CACHE_OP_DCCIMVAC, last_line, observer, observer_ctx);
                if (stats) { stats->cache_dccimvac_edges++; }
            } else {
                emit_cache_line_op(PRO_CACHE_OP_DCIMVAC, last_line, observer, observer_ctx);
                if (stats) { stats->cache_dcimvac_inner++; }
            }
            lines++;
        }
    }

    emit_dsb_sy(observer, observer_ctx);
    if (stats) {
        stats->cache_mva_syncs++;
    }
    return lines;
}

/* ============================================================================
 * 3. KASAGO wlan0 TX Backpressure Bounded-Retry Handler (replaces 0x044a7638)
 * ============================================================================ */

i32 gfx_pro_wifi_kasago_tx_retry(
    const ProWifiAccelConfig *cfg,
    ProWifiAccelStats *stats,
    void *ifp,
    void *pkt,
    u32 len,
    ProWifiDhdSendFn dhd_send_fn,
    ProWifiSleepFn sleep_fn,
    void *cb_ctx
) {
    if (!dhd_send_fn || !pkt || len == 0u) {
        return -1;
    }

    const u32 max_retries = cfg ? (u32)cfg->kasago_tx_retries : 4u;
    const u32 sleep_ticks = (cfg && cfg->kasago_tx_sleep_ticks > 0u)
                            ? (u32)cfg->kasago_tx_sleep_ticks : 1u;

    for (u32 attempt = 0u; attempt <= max_retries; attempt++) {
        const i32 rc = dhd_send_fn(ifp, pkt, len, 0u, cb_ctx);
        if (rc == 0) {
            if (stats) {
                (void)__atomic_fetch_add(&stats->kasago_tx_ok, 1u, __ATOMIC_RELAXED);
                if (attempt > 0u) {
                    (void)__atomic_fetch_add(&stats->kasago_tx_recovered, 1u, __ATOMIC_RELAXED);
                }
            }
            return 0;
        }
        if (rc < -1) {
            /* Permanent error from kasago_dhd_send @ 0x043bc7ec (e.g. -2 bad ifp/len>2048):
             * fail fast without wasting up to 40 ms sleeping! */
            if (stats) {
                (void)__atomic_fetch_add(&stats->kasago_tx_dropped, 1u, __ATOMIC_RELAXED);
            }
            return rc;
        }
        if (attempt < max_retries && sleep_fn) {
            /* 1-tick (10 ms) yield lets dhd_dpc drain SDIO TX ring instead of 100 ms stall+drop */
            (void)sleep_fn(sleep_ticks, cb_ctx);
        }
    }

    if (stats) {
        (void)__atomic_fetch_add(&stats->kasago_tx_dropped, 1u, __ATOMIC_RELAXED);
    }
    return -1;
}

/* ============================================================================
 * 4. KASAGO RFC 7323 TCP_WND_SCALE & Socket Buffer Tuning (XApp-Safe)
 * ============================================================================ */

typedef struct {
    i32 l_onoff;
    i32 l_linger;
} KasagoLinger;

static i32 apply_socket_opt_u32(
    i32 sock,
    u32 level,
    u32 optname,
    u32 val,
    ProWifiSetSockOptFn fn,
    void *ctx
) {
    return fn(sock, (i32)level, (i32)optname, &val, (u32)sizeof(val), ctx);
}

i32 gfx_pro_wifi_tune_image_socket(
    const ProWifiAccelConfig *cfg,
    i32 sock,
    ProWifiSetSockOptFn setsockopt_fn,
    void *cb_ctx
) {
    if (sock < 0 || !setsockopt_fn) {
        return -1;
    }

    const u32 wscale  = (!cfg || cfg->tcp_wnd_scale != 0u) ? 1u : 0u;
    const u32 rto_ms  = (cfg && cfg->tcp_rto_def_ms >= 50u && cfg->tcp_rto_def_ms <= 2000u)
                        ? cfg->tcp_rto_def_ms : 200u;
    const u32 sndbuf  = (cfg && cfg->img_sndbuf_bytes >= 32768u && cfg->img_sndbuf_bytes <= 524288u)
                        ? cfg->img_sndbuf_bytes : 262144u;
    const u32 rcvbuf  = (cfg && cfg->img_rcvbuf_bytes >= 2048u && cfg->img_rcvbuf_bytes <= 262144u)
                        ? cfg->img_rcvbuf_bytes : 32768u;

    i32 rc;
    /* Check rc != 0: KASAGO internal setsockopt @ 0x044a0dc8 returns positive error codes (201/222/242/245).
     * Keep TCP_SLOW_START (0x0200) = 0 matching stock (disables cwnd=MSS collapse @ 0x044995bc),
     * while controlling true RFC 7323 TCP_WND_SCALE (0x0080) with cfg->tcp_wnd_scale. */
    if ((rc = apply_socket_opt_u32(sock, KASAGO_IPPROTO_TCP, KASAGO_TCP_SEL_ACK,    1u,      setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_IPPROTO_TCP, KASAGO_TCP_NODELAY,    1u,      setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_IPPROTO_TCP, KASAGO_TCP_WND_SCALE,  wscale,  setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_IPPROTO_TCP, KASAGO_TCP_RTO_DEF,    rto_ms,  setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_SOL_SOCKET,  KASAGO_SO_KEEPALIVE,   1u,      setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_IPPROTO_TCP, KASAGO_TCP_SLOW_START, 0u,      setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_SOL_SOCKET,  KASAGO_SO_SNDBUF,      sndbuf,  setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_SOL_SOCKET,  KASAGO_SO_RCVBUF,      rcvbuf,  setsockopt_fn, cb_ctx)) != 0) return rc;

    KasagoLinger lg;
    lg.l_onoff = 0;
    lg.l_linger = 3;
    return setsockopt_fn(sock, (i32)KASAGO_SOL_SOCKET, (i32)KASAGO_SO_LINGER,
                         &lg, (u32)sizeof(lg), cb_ctx);
}

i32 gfx_pro_wifi_tune_ctrl_socket(
    const ProWifiAccelConfig *cfg,
    i32 sock,
    ProWifiSetSockOptFn setsockopt_fn,
    void *cb_ctx
) {
    if (sock < 0 || !setsockopt_fn) {
        return -1;
    }

    const u32 wscale  = (!cfg || cfg->tcp_wnd_scale != 0u) ? 1u : 0u;
    const u32 rto_ms  = (cfg && cfg->tcp_rto_def_ms >= 50u && cfg->tcp_rto_def_ms <= 1500u)
                        ? cfg->tcp_rto_def_ms : 200u;
    const u32 sndbuf  = (cfg && cfg->ctrl_sndbuf_bytes >= 32768u && cfg->ctrl_sndbuf_bytes <= 262144u)
                        ? cfg->ctrl_sndbuf_bytes : 131072u;

    i32 rc;
    /* Keep RTO_MIN <= RTO_MAX (1500 ms), TCP_SLOW_START (0x0200) = 0 (stock), TCP_WND_SCALE (0x0080) = wscale */
    if ((rc = apply_socket_opt_u32(sock, KASAGO_IPPROTO_TCP, KASAGO_TCP_SEL_ACK,    1u,      setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_IPPROTO_TCP, KASAGO_TCP_NODELAY,    1u,      setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_IPPROTO_TCP, KASAGO_TCP_WND_SCALE,  wscale,  setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_IPPROTO_TCP, KASAGO_TCP_RTO_DEF,    rto_ms,  setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_IPPROTO_TCP, KASAGO_TCP_RTO_MAX,    1500u,   setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_SOL_SOCKET,  KASAGO_SO_KEEPALIVE,   1u,      setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_IPPROTO_TCP, KASAGO_TCP_SLOW_START, 0u,      setsockopt_fn, cb_ctx)) != 0) return rc;
    if ((rc = apply_socket_opt_u32(sock, KASAGO_SOL_SOCKET,  KASAGO_SO_SNDBUF,      sndbuf,  setsockopt_fn, cb_ctx)) != 0) return rc;

    KasagoLinger lg;
    lg.l_onoff = 0;
    lg.l_linger = 3;
    return setsockopt_fn(sock, (i32)KASAGO_SOL_SOCKET, (i32)KASAGO_SO_LINGER,
                         &lg, (u32)sizeof(lg), cb_ctx);
}

/* ============================================================================
 * 5. Hardcoded 100 ms `wl` Init Delay Trimmer (0x043c33e8)
 * ============================================================================ */

u32 gfx_pro_wifi_osl_delay_ticks(
    const ProWifiAccelConfig *cfg,
    ProWifiAccelStats *stats,
    u32 delay_us
) {
    /*
     * Stock 0x043c33e8 converts us -> 10 ms ThreadX ticks:
     *   if (us <= 9999) ticks = 1;
     *   else            ticks = us / 10000;
     * Synchronous `wl` init calls pass hardcoded 100,000 us (0x186a0 = 10 ticks).
     * Trimming exact 100,000 us sleeps to 1 tick (10 ms) saves 90 ms per command
     * (~1.5 s faster XApp/AP connect) without touching shorter HW settle waits
     * or longer RF reset timeouts (> 100 ms).
     */
    if ((!cfg || cfg->wl_trim_init_sleeps != 0u) && delay_us == PRO_WIFI_WL_INIT_SLEEP_US) {
        if (stats) {
            (void)__atomic_fetch_add(&stats->wl_delays_trimmed, 1u, __ATOMIC_RELAXED);
            (void)__atomic_fetch_add(&stats->wl_us_saved, PRO_WIFI_WL_INIT_SLEEP_US - 10000u, __ATOMIC_RELAXED);
        }
        return 1u;
    }
    if (delay_us <= 9999u) {
        return 1u;
    }
    /* Pure 32-bit unsigned division (Cortex-A7 HW udiv, 0 __aeabi_ldivmod!) */
    return delay_us / 10000u;
}

/* ============================================================================
 * 6. Hardware-Direct Firmware Hook Entry Points
 * ============================================================================ */

void gfx_pro_wifi_hook_osl_delay(u32 delay_us) {
    wifi_ensure_defaults();
    const u32 ticks = gfx_pro_wifi_osl_delay_ticks(&g_pro_wifi_cfg, &g_pro_wifi_stats, delay_us);
#if !defined(PRO_WIFI_HOST_TEST) && defined(__arm__)
    typedef i32 (*StockSleepFn)(u32);
    StockSleepFn sleep_fn = (StockSleepFn)(uintptr_t)GFX_WLAN_SLEEP_THUNK_ADDR;
    (void)sleep_fn(ticks);
#else
    (void)ticks;
#endif
}

#if !defined(PRO_WIFI_HOST_TEST) && defined(__arm__)
static i32 hw_dhd_send_bridge(void *ifp, void *pkt, u32 len, u32 off, void *ctx) {
    (void)ctx;
    typedef i32 (*StockDhdSendFn)(void *, void *, u32, u32);
    StockDhdSendFn fn = (StockDhdSendFn)(uintptr_t)GFX_KASAGO_DHD_SEND_ADDR;
    return fn(ifp, pkt, len, off);
}

static i32 hw_sleep_bridge(u32 ticks, void *ctx) {
    (void)ctx;
    typedef i32 (*StockSleepFn)(u32);
    StockSleepFn fn = (StockSleepFn)(uintptr_t)GFX_WLAN_SLEEP_THUNK_ADDR;
    return fn(ticks);
}
#endif

i32 gfx_pro_wifi_hook_kasago_tx(void *ifp, void *pkt, u32 len) {
#if !defined(PRO_WIFI_HOST_TEST) && defined(__arm__)
    wifi_ensure_defaults();
    volatile u32 *st = (volatile u32 *)(uintptr_t)GFX_KASAGO_WLAN_STATS_ADDR;
    st[0x28u / 4u] += 1u;
    const i32 rc = gfx_pro_wifi_kasago_tx_retry(
        &g_pro_wifi_cfg, &g_pro_wifi_stats, ifp, pkt, len,
        hw_dhd_send_bridge, hw_sleep_bridge, (void *)0
    );
    if (rc != 0) {
        st[0x2Cu / 4u] += 1u;
    }
    return rc;
#else
    (void)ifp;
    (void)pkt;
    (void)len;
    return -1;
#endif
}

/* Runtime A/B toggle for live Stock vs Turbo Wi-Fi benchmarks on real silicon */
void gfx_pro_wifi_set_bench_mode(u32 turbo_on) {
    wifi_ensure_defaults();
    if (turbo_on != 0u) {
        gfx_pro_wifi_init_defaults(&g_pro_wifi_cfg);
    } else {
        g_pro_wifi_cfg.sdio_f2_blksize       = PRO_WIFI_SDIO_F1_BLKSIZE; /* 64 B */
        g_pro_wifi_cfg.sdio_zero_copy        = 0u;
        g_pro_wifi_cfg.sdio_hs_div1          = 0u;
        g_pro_wifi_cfg.kasago_tx_retries     = 0u;
        g_pro_wifi_cfg.kasago_tx_sleep_ticks = 10u; /* stock 100 ms */
        g_pro_wifi_cfg.tcp_wnd_scale         = 0u;
        g_pro_wifi_cfg.wl_trim_init_sleeps   = 0u;
        g_pro_wifi_cfg.img_sndbuf_bytes      = 131072u;
        g_pro_wifi_cfg.img_rcvbuf_bytes      = 2048u;
        g_pro_wifi_cfg.ctrl_sndbuf_bytes     = 98304u;
        g_pro_wifi_cfg.tcp_rto_def_ms        = 400u;
    }
}

#if !defined(PRO_WIFI_HOST_TEST) && defined(__arm__)
#define GFX_SDIOH_LOCK_FN_ADDR   0x043C250Cu
#define GFX_SDIOH_SET_BLKSZ_ADDR 0x043BFAC0u
#define GFX_SDIOH_LAST_RC_ADDR   0x03B9FEC0u
#define GFX_SDIOH_RSP_BUF_ADDR   0x03B9AA50u

static i32 hw_sdioh_cmd53_bridge(u32 cmd, u32 arg, void *buf, void *rsp, void *ctx) {
    (void)ctx;
    typedef u8 (*StockCmd53Fn)(u32, u32, void *, void *);
    StockCmd53Fn fn = (StockCmd53Fn)(uintptr_t)GFX_SDIOH_CMD53_THUNK_ADDR;
    const u8 rc = fn(cmd, arg, buf, rsp);
    *(volatile u8 *)(uintptr_t)GFX_SDIOH_LAST_RC_ADDR = rc;
    return (rc == 0u) ? 0 : -1;
}
#endif

/*
 * Drop-in replacement for stock `sdioh_request_buffer` @ 0x043c2680 (exp_orig = 0xE92D4FF0).
 * Reads the ACTUAL hardware-configured blocksize `sd->client_blksize[func]` @ `sd + 0x5c + func*4`
 * (written by `sdstd_set_blocksize` @ 0x043bfac0) so CMD53 block counts can NEVER mismatch
 * BCM43438A1 FBR2 blocksize even if toggled across live runs!
 * Uses direct zero-copy SDMA when `g_pro_wifi_cfg.sdio_zero_copy != 0` and buffer/size satisfy
 * XP4 DMA alignment (`(buf & 63) == 0 && (chunk & 7) == 0`), falling back to `0x03b73a80` bounce.
 */
i32 gfx_pro_wifi_hook_sdioh_req_buf(void *sd, i32 pio_dma, i32 fix_inc, i32 write,
                                    i32 func, u32 addr, i32 reg_width, i32 buflen_u,
                                    void *buffer, void *pkt) {
    (void)pio_dma;
    (void)reg_width;
    (void)pkt;
    wifi_ensure_defaults();
    if (!sd || !buffer || func < 0 || func > 7) {
        return 1; /* SDIOH_API_RC_FAIL */
    }
    if (buflen_u <= 0) {
        return 0; /* Stock 0x043c26c4..0x043c2a50 returns 0 on non-positive length */
    }
#if !defined(PRO_WIFI_HOST_TEST) && defined(__arm__)
    typedef void (*StockSdiohLockFn)(void *, u32);
    StockSdiohLockFn lock_fn = (StockSdiohLockFn)(uintptr_t)GFX_SDIOH_LOCK_FN_ADDR;
    volatile u32 *sd_w = (volatile u32 *)sd;

    lock_fn(sd, 1u);
    sd_w[0xE0u / 4u] = 1u;

    /* Match actual FBR blocksize configured by 0x043bfac0 (F0/F1 stay strictly <= 64 B).
     * When live A/B bench mode (`gfx_pro_wifi_set_bench_mode`) requests a different F2
     * blocksize (e.g. 64 B vs 512 B) after FBR2 is already configured, reprogram FBR2
     * via stock `sdstd_set_blocksize` (0x043bfac0, verified non-locking CMD52 writer)
     * so host CMD53 block counts and BCM43438A1 FBR2 NEVER diverge. */
    u32 hw_blk = sd_w[(0x5Cu / 4u) + (u32)func];
    if (func != 2) {
        if (hw_blk == 0u || hw_blk > PRO_WIFI_SDIO_F1_BLKSIZE) {
            hw_blk = PRO_WIFI_SDIO_F1_BLKSIZE;
        }
    } else {
        const u32 hw_blk_valid =
            (hw_blk == 512u || hw_blk == 256u || hw_blk == 128u || hw_blk == 64u) ? 1u : 0u;
        if (hw_blk_valid == 0u) {
            hw_blk = PRO_WIFI_SDIO_F1_BLKSIZE;
        } else {
            const u32 want_blk = gfx_pro_wifi_sdio_blksize_for_func(&g_pro_wifi_cfg, 2u);
            if (want_blk != hw_blk) {
                typedef i32 (*StockSetBlkSzFn)(void *, i32, i32);
                StockSetBlkSzFn set_blksz = (StockSetBlkSzFn)(uintptr_t)GFX_SDIOH_SET_BLKSZ_ADDR;
                if (set_blksz(sd, 2, (i32)want_blk) == 0) {
                    hw_blk = want_blk;
                }
            }
        }
    }

    ProWifiAccelConfig eff_cfg = g_pro_wifi_cfg;
    if (func == 2) {
        eff_cfg.sdio_f2_blksize = (u16)hw_blk;
    }

    /* Update stock TX/RX request counters (0x043c282c..0x043c2840) */
    if (write != 0) {
        sd_w[0xCCu / 4u] += 1u;
    } else {
        sd_w[0xC8u / 4u] += 1u;
    }

    const i32 rc = gfx_pro_wifi_sdio_cmd53_transfer(
        &eff_cfg,
        &g_pro_wifi_stats,
        (write != 0) ? 1u : 0u,
        (u32)func,
        (fix_inc != 0) ? 1u : 0u,
        addr,
        buffer,
        (u32)buflen_u,
        (void *)(uintptr_t)GFX_SDIOH_BOUNCE_BUF_ADDR,
        GFX_SDIOH_BOUNCE_BUF_MAX,
        (void *)(uintptr_t)GFX_SDIOH_RSP_BUF_ADDR,
        hw_sdioh_cmd53_bridge,
        (void *)0
    );

    sd_w[0xE0u / 4u] = 0u;
    lock_fn(sd, 2u);
    return (rc == 0) ? 0 : 1;
#else
    (void)fix_inc;
    (void)write;
    (void)addr;
    return 0;
#endif
}
