/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GFX100S 2.13 BCM43438A1 (USI WM-BN-BM-26_A) XApp-Safe Wireless Accelerator
 *
 * Strictly freestanding ARMv7 Cortex-A7 (`-Os -mfpu=vfpv3-d16`):
 *   - ZERO VFP/NEON instructions (0 D16..D31 / Q8..Q15 leaks), 0 *UND*, 0 __aeabi_ldivmod.
 *   - ZERO BKUP/NAND writes, ZERO NVRAM RF regulatory TX-power changes.
 *   - ZERO changes to XApp PTP-over-IP protocol, framing, or TCP port 55742 (0xD9BE).
 *
 * Hardware-verified GFX100S 2.13 accelerations (from binary audit #121):
 *   1. SDIO Function 2 blocksize 64 B -> 512 B (`0x046679d4` loaded @ `0x043bfd60`,
 *      paired with `0x043c2844..95c` `sdioh_request_buffer`) while keeping Function 1
 *      and `0x043bfcc8` (`0x0447dfd0` default/F1 init) strictly at 64 B (XP4 HW `0x011f36ac`).
 *   2. Zero-copy direct SDMA on 64 B-aligned / 8 B-multiple packet buffers (`0x043c28c8..974`),
 *      eliminating TX & RX scalar bounce copies through `0x03b73a80` (with safe fallback).
 *   3. MVA-range cache sync (`0x011f5160`) replacing `>4 KiB` all-4-core `0x012b92f0` nukes,
 *      strictly using `DCCIMVAC` on unaligned head/tail 64 B lines & `DCIMVAC` only on
 *      fully-covered interior RX lines (`DCCMVAC` on TX) + `dsb sy`.
 *   4. KASAGO `wlan0` TX backpressure fix (`0x044a7638..8c`): replaces hardcoded `10-tick (100 ms)` sleep
 *      + immediate packet drop with bounded `1-tick (10 ms)` retry loop on transient `-1` busy
 *      (fast-fails permanent `-2` errors from `0x043bc7ec` to avoid wasting 40 ms).
 *   5. KASAGO socket tuning inside the 6 MiB pool (`0x18982000`): keeps verified RFC 7323
 *      `TCP_WND_SCALE` (`0x0080 = 1`, shift loop @ `0x0449a7a0`) ON, keeps `TCP_SLOW_START`
 *      (`0x0200 = 0`, cwnd-collapse guard @ `0x044995bc`) OFF like stock, enlarges
 *      `SO_SNDBUF`/`SO_RCVBUF`, and lowers `TCP_RTO_MIN` (`0x4009`) `400 -> 200 ms`.
 *   6. Trim `127x` hardcoded `100 ms` (`0x186a0` us) synchronous `wl` init sleeps (`0x043c33e8`)
 *      to `1 tick (10 ms)` -> ~1.5 s faster XApp/AP connect while preserving short/long waits.
 */

#ifndef GFX100S_PRO_WIFI_BCM43438_ACCEL_H
#define GFX100S_PRO_WIFI_BCM43438_ACCEL_H

#include "pro_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Verified GFX100S 2.13 Wireless Stack Addresses & Constants
 * ============================================================================ */

/* XP4 SDIO Host Slot 2 (BCM43438A1) */
#define GFX_SDIO_WIFI_SLOT              2u
#define GFX_SDIO_WIFI_MMIO_BASE         0xFFFCC000u
#define GFX_SDIO_CMD53_KERNEL_ADDR      0x011F3384u
#define GFX_SDIO_SET_BLKSZ_KERNEL_ADDR  0x011F3680u
#define GFX_SDIO_DMA_CACHE_CMP_ADDR     0x011F5160u /* cmp r3, #4096 -> MVA range sync */
#define GFX_SDIO_FULL_CACHE_NUKE_ADDR   0x012B92F0u
#define GFX_SDIO_RANGE_CACHE_SYNC_ADDR  0x012B9424u

/* Broadcom DHD 1.88.45 (ThreadX) + SDIOH */
#define GFX_DHD_SD_DIVISOR_ADDR         0x046679C8u /* stock=2 (25 MHz), opt-in 1 (50 MHz HS) */
#define GFX_DHD_SD_F1_BLKSZ_ADDR        0x046679D0u /* keep 64 B */
#define GFX_DHD_SD_F2_BLKSZ_ADDR        0x046679D4u /* stock=64 B -> 512 B */
#define GFX_DHD_SD_HIOK_ADDR            0x046679D8u /* stock=1 */
#define GFX_DHD_WATCHDOG_MS_ADDR        0x04667A14u /* stock=50 ms */
#define GFX_SDIOH_CLIENT_INIT_BLK_ADDR  0x043BFCC8u /* mov r0, #64 (F1/default via 0x0447dfd0; KEEP 64!) */
#define GFX_SDIOH_REQ_BUF_BLK_ADDR      0x043C2844u /* hardcoded cmp #64 / asr #6 */
#define GFX_SDIOH_BOUNCE_BUF_ADDR       0x03B73A80u /* static bounce buffer */
#define GFX_SDIOH_BOUNCE_BUF_MAX        65536u
#define GFX_SDIOH_CMD53_THUNK_ADDR      0x0447DF64u
#define GFX_DHD_OSL_DELAY_ADDR          0x043C33E8u /* us -> 10 ms ThreadX ticks */
#define GFX_WLAN_MEMCPY_THUNK_ADDR      0x044E50B8u /* -> 0x000596A8 */
#define GFX_WLAN_SLEEP_THUNK_ADDR       0x044E4B10u /* -> 0x012B7B58 (10 ms ticks) */

/* Treck / Elmic KASAGO TCP/IP Stack (6 MiB pool @ 0x18982000) */
#define GFX_KASAGO_POOL_ADDR            0x18982000u
#define GFX_KASAGO_POOL_SIZE            0x00600000u /* 6 MiB */
#define GFX_KASAGO_TF_INIT_OPT31_ADDR   0x044A6978u /* mov r1, #32768 -> #131072 */
#define GFX_KASAGO_WLAN_TX_CB_ADDR      0x044A7638u /* TX callback with 10 ms drop @ 0x044A7678 */
#define GFX_KASAGO_WLAN_TX_SLEEP_ADDR   0x044A7678u /* mov r0, #10; bl 0x044e4b10 */
#define GFX_KASAGO_WLAN_STATS_ADDR      0x03BF2514u /* +0x28 tx_ok, +0x2c tx_drop */
#define GFX_KASAGO_DHD_SEND_ADDR        0x043BC7ECu
#define GFX_KASAGO_SETSOCKOPT_ADDR      0x043BC010u /* -> 0x044A0DC8 */
#define GFX_KASAGO_CTRL_SOCKOPT_ADDR    0x043936F0u
#define GFX_KASAGO_IMG_SOCKOPT_ADDR     0x043A0F84u /* XApp image stream port 55742 (0xD9BE) */
#define GFX_XAPP_IMAGE_TCP_PORT         55742u      /* 0xD9BE (untouched!) */

/* KASAGO setsockopt levels & verified option IDs (from 0x044A0DC8 / 0x044A12C0) */
#define KASAGO_SOL_SOCKET               0xFFFFu
#define KASAGO_IPPROTO_TCP              6u
#define KASAGO_SO_KEEPALIVE             0x0008u
#define KASAGO_SO_LINGER                0x0080u
#define KASAGO_SO_SNDBUF                0x1001u
#define KASAGO_SO_RCVBUF                0x1002u
#define KASAGO_TCP_NODELAY              0x0001u
#define KASAGO_TCP_SLOW_START           0x0200u /* Stock sets 0 (OFF: disables cwnd=MSS collapse @ 0x044995bc!) */
#define KASAGO_TCP_SEL_ACK              0x0100u /* Stock sets 1 (must be set while state==CLOSED) */
#define KASAGO_TCP_WND_SCALE            0x0080u /* TRUE RFC 7323 Window Scale (shift loop @ 0x0449a7a0; state==CLOSED) */
#define KASAGO_TCP_RTO_DEF              0x4009u /* Lower bound RTO_MIN [pcb+0x144]: stock 400 ms -> 200 ms */
#define KASAGO_TCP_RTO_MAX              0x400Au /* Upper bound RTO_MAX [pcb+0x148]: stock control sets 1500 ms */

/* SDIO / Cache constants */
#define PRO_WIFI_CACHE_LINE_BYTES       64u
#define PRO_WIFI_SDIO_F1_BLKSIZE        64u
#define PRO_WIFI_SDIO_F2_BLKSIZE        512u
#define PRO_WIFI_SDIO_MAX_BLK_COUNT     511u /* 9-bit CMD53 count field */
#define PRO_WIFI_SDIO_MVA_SYNC_CAP      (256u * 1024u)
#define PRO_WIFI_WL_INIT_SLEEP_US       100000u /* 0x186A0 = 100 ms hardcoded wl sleep */

/* ============================================================================
 * 2. Configuration, Telemetry & Patch Site Descriptors
 * ============================================================================ */

typedef struct {
    u16 sdio_f2_blksize;      /* 512 (turbo) or 64 (stock) */
    u8  sdio_zero_copy;       /* 1=direct SDMA on 64B-aligned/8B-mult bufs, 0=bounce */
    u8  sdio_hs_div1;         /* 0=conservative stock div=2, 1=opt-in 50 MHz HS div=1 */
    u8  kasago_tx_retries;    /* Bounded retries on DHD TX busy (default 4, 0=stock drop) */
    u8  kasago_tx_sleep_ticks;/* Ticks per retry wait (default 1 tick = 10 ms or 1 ms yield) */
    u8  tcp_wnd_scale;        /* 1=enable RFC 7323 TCP_WND_SCALE, 0=stock disabled */
    u8  wl_trim_init_sleeps;  /* 1=trim 100 ms wl init sleeps -> 1 tick (10 ms) */
    u32 img_sndbuf_bytes;     /* Default 262144 (256 KiB, stock 128 KiB) */
    u32 img_rcvbuf_bytes;     /* Default 32768  (32 KiB,  stock 2 KiB) */
    u32 ctrl_sndbuf_bytes;    /* Default 131072 (128 KiB, stock 96 KiB) */
    u32 tcp_rto_def_ms;       /* Default 200 ms (stock 400 ms) */
} ProWifiAccelConfig;

typedef struct {
    u32 sdio_f2_transfers;
    u32 sdio_zero_copy_hits;
    u32 sdio_bounce_fallbacks;
    u32 sdio_blocks_saved;    /* (64B blocks - 512B blocks) saved on F2 */
    u32 cache_mva_syncs;
    u32 cache_dccimvac_edges; /* Unaligned head/tail lines cleaned+invalidated safely */
    u32 cache_dcimvac_inner;  /* Fully-covered interior RX lines invalidated */
    u32 cache_dccmvac_tx;     /* TX lines cleaned */
    u32 kasago_tx_ok;
    u32 kasago_tx_recovered;  /* Packets saved from drop by bounded retry */
    u32 kasago_tx_dropped;    /* Packets dropped only after all retries exhausted */
    u32 wl_delays_trimmed;
    u32 wl_us_saved;
} ProWifiAccelStats;

typedef struct {
    u32 addr;
    u32 stock_word;
    const char *label;
} ProWifiPatchSite;

/* Callback signatures for zero-dependency hardware/host decoupling */
typedef i32 (*ProWifiCmd53Fn)(u32 cmd, u32 arg, void *buf, void *rsp, void *ctx);
typedef i32 (*ProWifiDhdSendFn)(void *ifp, void *pkt, u32 len, u32 off, void *ctx);
typedef i32 (*ProWifiSleepFn)(u32 ticks, void *ctx);
typedef i32 (*ProWifiSetSockOptFn)(i32 sock, i32 level, i32 optname,
                                   const void *optval, u32 optlen, void *ctx);

/* Cache-op observer hook for host testing (unused on ARMv7 hardware) */
typedef enum {
    PRO_CACHE_OP_DCCMVAC  = 0,
    PRO_CACHE_OP_DCIMVAC  = 1,
    PRO_CACHE_OP_DCCIMVAC = 2,
    PRO_CACHE_OP_DSB      = 3
} ProWifiCacheOpKind;

typedef void (*ProWifiCacheObserverFn)(ProWifiCacheOpKind op, u32 line_addr, void *ctx);

/* ============================================================================
 * 3. Public API
 * ============================================================================ */

extern ProWifiAccelConfig g_pro_wifi_cfg;
extern ProWifiAccelStats  g_pro_wifi_stats;

void gfx_pro_wifi_init_defaults(ProWifiAccelConfig *cfg);
void gfx_pro_wifi_reset_stats(ProWifiAccelStats *st);

/* Query verified 2.13 firmware hook/patch site table */
const ProWifiPatchSite *gfx_pro_wifi_get_patch_sites(u32 *out_count);

/*
 * 1. SDIO F2 512 B blocksize + CMD53 argument builder & zero-copy SDMA dispatcher.
 *    - Function 1 always uses 64 B blocks; Function 2 uses cfg->sdio_f2_blksize (512 B).
 *    - When buf is 64 B aligned and transfer size is 8 B multiple (and <= 65536 B),
 *      executes direct zero-copy SDMA via `cmd53_fn` without touching `bounce_buf`.
 *    - Automatically splits oversized requests (> 511 blocks) and falls back to
 *      `bounce_buf` on unaligned buffers with zero overread.
 *    Returns 0 on success, negative error code on failure.
 */
u32 gfx_pro_wifi_sdio_blksize_for_func(const ProWifiAccelConfig *cfg, u32 func);
u32 gfx_pro_wifi_build_cmd53_arg(u32 is_write, u32 func, u32 block_mode,
                                 u32 incr_addr, u32 reg_addr, u32 count);
u32 gfx_pro_wifi_is_zerocopy_eligible(const void *buf, u32 xfer_bytes);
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
);

/*
 * 2. Strict MVA-range cache sync replacing >4 KiB full-cache nukes (`0x011f5160`):
 *    - is_rx == 0 (TX): DCCMVAC over every 64 B line covering [buf, buf+len) + dsb sy.
 *    - is_rx != 0 (RX): DCCIMVAC on unaligned head & unaligned tail 64 B lines,
 *                       DCIMVAC strictly on fully-covered interior 64 B lines + dsb sy.
 *    Returns number of cache lines processed (0 if buf==NULL or len==0).
 */
u32 gfx_pro_wifi_sdio_cache_sync(
    void *buf,
    u32 len,
    u32 is_rx,
    ProWifiAccelStats *stats,
    ProWifiCacheObserverFn observer,
    void *observer_ctx
);

/*
 * 3. KASAGO `wlan0` TX backpressure retry handler (replaces 10 ms sleep+drop @ 0x044a7638):
 *    Returns 0 on TX success, -1 only if all bounded retries fail.
 */
i32 gfx_pro_wifi_kasago_tx_retry(
    const ProWifiAccelConfig *cfg,
    ProWifiAccelStats *stats,
    void *ifp,
    void *pkt,
    u32 len,
    ProWifiDhdSendFn dhd_send_fn,
    ProWifiSleepFn sleep_fn,
    void *cb_ctx
);

/*
 * 4. KASAGO RFC 7323 TCP_WND_SCALE + buffer tuner for XApp Image (port 55742) & Control sockets.
 *    Zero changes to XApp PTP-over-IP framing or port numbers!
 *    Returns 0 on success, negative setsockopt error on failure.
 */
i32 gfx_pro_wifi_tune_image_socket(
    const ProWifiAccelConfig *cfg,
    i32 sock,
    ProWifiSetSockOptFn setsockopt_fn,
    void *cb_ctx
);

i32 gfx_pro_wifi_tune_ctrl_socket(
    const ProWifiAccelConfig *cfg,
    i32 sock,
    ProWifiSetSockOptFn setsockopt_fn,
    void *cb_ctx
);

/*
 * 5. `wl` init `100 ms` (`0x186a0` us) delay trimmer (drop-in for `0x043c33e8` osl_delay):
 *    Converts microseconds to 10 ms ThreadX ticks exactly like stock `0x043c33e8`,
 *    except trims hardcoded 100,000 us post-IOVAR delays to 1 tick (10 ms) when enabled.
 */
u32 gfx_pro_wifi_osl_delay_ticks(
    const ProWifiAccelConfig *cfg,
    ProWifiAccelStats *stats,
    u32 delay_us
);

/* Hardware-direct freestanding entry points (ARMv7 firmware hook targets) */
void gfx_pro_wifi_hook_osl_delay(u32 delay_us);
i32  gfx_pro_wifi_hook_kasago_tx(void *ifp, void *pkt, u32 len);
/* Drop-in for sdioh_request_buffer @ 0x043c2680 (reads actual sd->client_blksize[func] @ sd+0x5c+func*4) */
i32  gfx_pro_wifi_hook_sdioh_req_buf(void *sd, i32 pio_dma, i32 fix_inc, i32 write,
                                     i32 func, u32 addr, i32 reg_width, i32 buflen_u,
                                     void *buffer, void *pkt);
/* Runtime A/B benchmark toggle (0 = stock 64B bounce/100ms/0 retries, 1 = turbo 512B ZC/10ms/4 retries) */
void gfx_pro_wifi_set_bench_mode(u32 turbo_on);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_WIFI_BCM43438_ACCEL_H */
