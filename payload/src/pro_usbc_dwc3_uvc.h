/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX100S_PRO_USBC_DWC3_UVC_H
#define GFX100S_PRO_USBC_DWC3_UVC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * GFX100S 2.13 USB-C SuperSpeed (Synopsys DWC3) Accelerator & Driverless
 * UVC 1.5 Bulk MJPEG Engine (Public Release v0.1)
 *
 * Strictly freestanding ARMv7 integer C (`-Os -mfpu=vfpv3-d16 -Wall -Wextra
 * -Werror`, 0 VFP/NEON/D16..D31, 0 *UND*, 0 __aeabi_ldivmod, 0 BKUP/flash).
 *
 * Verified Stock GFX100S 2.13 Hardware & Firmware Addresses:
 *   - Synopsys DWC3 MMIO Base:          0xFFB00000 (IRQ 246)
 *   - DWC3 GSBUSCFG0 / GSBUSCFG1:       0xFFB0C100 / 0xFFB0C104
 *   - DWC3 GTXFIFOSIZ0..2 / GRXFIFOSIZ: 0xFFB0C300..08 / 0xFFB0C380
 *   - DWC3 DCFG (stock=0x00420004):     0xFFB0C700 (init @ 0x021a9e0c)
 *   - DWC3 DEPCMDPAR2/1/0 + DEPCMD:     0xFFB0C800 + ep*0x10
 *   - Stock (0,0) 4-core cache nukes:   0x021acab0 / 0x021acb48 -> 0x012b9424
 *   - 64-bit PA 15 MiB TRB limit:       0x021acc48..0x021acc98 (0x00F00000)
 *   - Redundant upper-SDRAM copy:       0x021c5cb0 -> 0x021ae70c
 *   - Serial 1 MiB MTP GetObject:       0x021c89a4..0x021c8a84
 *   - Split 12 B PTP header submit:     0x021b71b4..0x021b71d8
 *   - Live-view 1024x768 hard caps:     0x02529b80 & 0x0250fc24
 * ========================================================================= */

/* =========================================================================
 * 1. Synopsys DWC3 MMIO Registers & Cache-Safe Maintenance
 * ========================================================================= */

#define PRO_DWC3_MMIO_BASE        0xFFB00000u
#define PRO_DWC3_OFF_GSBUSCFG0    0x0000C100u
#define PRO_DWC3_OFF_GSBUSCFG1    0x0000C104u
#define PRO_DWC3_OFF_GTXFIFOSIZ0  0x0000C300u
#define PRO_DWC3_OFF_GTXFIFOSIZ1  0x0000C304u
#define PRO_DWC3_OFF_GTXFIFOSIZ2  0x0000C308u
#define PRO_DWC3_OFF_GRXFIFOSIZ0  0x0000C380u
#define PRO_DWC3_OFF_DCFG         0x0000C700u
#define PRO_DWC3_OFF_DCTL         0x0000C704u
#define PRO_DWC3_OFF_DEPCMDPAR2   0x0000C800u
#define PRO_DWC3_OFF_DEPCMDPAR1   0x0000C804u
#define PRO_DWC3_OFF_DEPCMDPAR0   0x0000C808u
#define PRO_DWC3_OFF_DEPCMD       0x0000C80Cu

/* DCFG bitfields */
#define PRO_DWC3_DCFG_NUMP_SHIFT  17u
#define PRO_DWC3_DCFG_NUMP_MASK   (0x1Fu << PRO_DWC3_DCFG_NUMP_SHIFT)
#define PRO_DWC3_DCFG_STOCK_VAL   0x00420004u /* DEVSPD=4(SS), LPMCAP=1, NUMP=1 */
#define PRO_DWC3_DCFG_TUNED_NUMP  15u         /* Matches bMaxBurst=0x0F (16 KiB) */

/* GSBUSCFG0 AXI burst enables: INCR4 | INCR8 | INCR16 */
#define PRO_DWC3_GSBUSCFG0_INCR4  (1u << 1)
#define PRO_DWC3_GSBUSCFG0_INCR8  (1u << 2)
#define PRO_DWC3_GSBUSCFG0_INCR16 (1u << 3)
#define PRO_DWC3_GSBUSCFG0_BURST  (PRO_DWC3_GSBUSCFG0_INCR4 | \
                                   PRO_DWC3_GSBUSCFG0_INCR8 | \
                                   PRO_DWC3_GSBUSCFG0_INCR16)

/* DEPCMD opcodes */
#define PRO_DWC3_DEPCMD_DEPSTRTXFER 0x00000006u
#define PRO_DWC3_DEPCMD_DEPUPDXFER  0x00000008u
#define PRO_DWC3_DEPCMD_CMDACT      (1u << 10)
#define PRO_DWC3_DEPCMD_CMDIOC      (1u << 8)
#define PRO_DWC3_DEPCMD_PARAM_SHIFT 16u

/* DWC3 hardware max single-TRB byte length (verified @ 0x021acc74) */
#define PRO_DWC3_TRB_MAX_BYTES    0x00F00000u /* 15 MiB = 15,728,640 B */

/* DWC3 TRB control bits (verified @ 0x021a9730..0x021a9764) */
#define PRO_DWC3_TRB_CTRL_HWO       (1u << 0)
#define PRO_DWC3_TRB_CTRL_LST       (1u << 1)
#define PRO_DWC3_TRB_CTRL_CHN       (1u << 2)
#define PRO_DWC3_TRB_CTRL_CSP       (1u << 3)
#define PRO_DWC3_TRB_CTRL_NORMAL    (1u << 4) /* TRBCTL=1 */
#define PRO_DWC3_TRB_CTRL_IOC       (1u << 11)

typedef struct GfxProDwc3Trb {
    uint32_t bpl;  /* Physical address [31:0] */
    uint32_t bph;  /* Physical address [63:32] (supports 34-bit upper SDRAM!) */
    uint32_t size; /* [23:0] byte length */
    uint32_t ctrl; /* HWO/LST/CHN/CSP/TRBCTL/IOC */
} GfxProDwc3Trb;

typedef struct GfxProDwc3TuneConfig {
    uint32_t nump;            /* 1..15 (default 15) */
    uint32_t enable_incr16;   /* 1 -> set GSBUSCFG0 INCR4|8|16 */
    uint32_t txfifo1_depth;   /* Optional GTXFIFOSIZ1 depth in 64-bit words (0=leave stock) */
    uint32_t txfifo1_start;   /* Start address in RAM words (must not overlap FIFO0/2) */
    uint32_t txfifo_ram_max;  /* Total TX FIFO RAM capacity in words for bounds check */
} GfxProDwc3TuneConfig;

typedef uint32_t (*gfx_pro_mmio_rd32_fn)(uint32_t addr, void *ctx);
typedef void     (*gfx_pro_mmio_wr32_fn)(uint32_t addr, uint32_t val, void *ctx);

typedef struct GfxProDwc3MmioOps {
    gfx_pro_mmio_rd32_fn rd32;
    gfx_pro_mmio_wr32_fn wr32;
    void                *ctx;
} GfxProDwc3MmioOps;

/* Live A/B benchmark config & MMIO snapshot for DWC3 tuning (NUMP=15 + AXI INCR16) */
typedef struct GfxProUsbBenchCfg {
    uint8_t  enable_nump15;    /* 1 -> DCFG.NUMP=15 (tuned), 0 -> NUMP=1 (stock) */
    uint8_t  enable_incr16;    /* 1 -> GSBUSCFG0 |= INCR4|INCR8|INCR16 */
    uint8_t  enable_zlp_skip;  /* 1 -> skip 0-byte cache nukes */
    uint8_t  reserved0;
} GfxProUsbBenchCfg;

typedef struct GfxProUsbBenchStats {
    uint32_t tune_calls;
    uint32_t last_applied_mask;
    uint32_t last_dcfg_before;
    uint32_t last_dcfg_after;
    uint32_t last_bus0_before;
    uint32_t last_bus0_after;
    uint32_t last_gtxfifo0;
    uint32_t last_gtxfifo1;
    uint32_t last_gtxfifo2;
    uint32_t last_grxfifo0;
} GfxProUsbBenchStats;

extern GfxProUsbBenchCfg   g_pro_usb_bench_cfg;
extern GfxProUsbBenchStats g_pro_usb_bench_stats;

/* Safe runtime toggle + MMIO apply/snapshot (callable via hil-exec or DWC3 init hook).
 * Leaves GTXFIFOSIZ registers untouched while DCTL.RUN_STOP=1.
 * Returns bitmask applied (bit0=DCFG, bit1=GSBUSCFG0). */
uint32_t gfx_pro_dwc3_apply_live_bench(void);
void     gfx_pro_dwc3_set_bench_mode(uint32_t turbo_on);

/* Safe DWC3 register tuner (DCFG.NUMP 1->15, GSBUSCFG0 AXI INCR16, validated GTXFIFOSIZ1).
 * Note: txfifo1_depth reconfiguration must run during reset/init before DCTL.RUN_STOP=1.
 * Coexists with RAM-only 0xF7=1 USB FF80 debug gate (0x0129d25c) in PTP/MTP/Tether mode.
 * Returns bitmask of tuned registers (bit0=DCFG, bit1=GSBUSCFG0, bit2=GTXFIFOSIZ1). */
uint32_t gfx_pro_dwc3_apply_tuning(uint32_t mmio_base,
                                   const GfxProDwc3MmioOps *ops,
                                   const GfxProDwc3TuneConfig *cfg);

/* Safe 64 B cache-line maintenance replacing (0,0) 4-core cache nukes at
 * 0x021acab0 / 0x021acb48.
 *   - clean_range: DCCMVAC across [va, va+len) + dsb sy.
 *   - inv_range_safe: STRICTLY issues DCCIMVAC on unaligned head/tail lines
 *     and DCIMVAC only on fully-covered interior 64 B lines!
 * Returns number of cache lines maintained. */
uint32_t gfx_pro_usb_dcache_clean_range(uintptr_t va, uint32_t len);
uint32_t gfx_pro_usb_dcache_inv_range_safe(uintptr_t va, uint32_t len);

/* Optional 8-byte Setup MVA clean; returns 0 (safe no-op) for 0-byte Status/ZLP
 * calls such as 0x021acab0/b48 (which pass pa64=0, len=0 to 0x012b9424 and
 * trigger a full 4-core cache nuke @ 0x012b92f0 on stock 2.13). */
uint32_t gfx_pro_usb_setup_status_clean(uintptr_t setup_buf_va);

/* =========================================================================
 * 2. Zero-Copy 34-Bit Upper-SDRAM Tethered RAW (`0x021c5cb0` -> `0x021acc48`)
 * ========================================================================= */

/* Builds a chained DWC3 TRB list (up to 15 MiB per TRB) directly addressing
 * 64-bit physical memory (`pa64`, e.g. 0x1_6B00_0000 upper SDRAM) with ZERO
 * lower-RAM staging copy and ZERO CPU cache clean when `pa64 >= 0x1_0000_0000`.
 * Note: if `trbs` resides in cached SDRAM (not uncached DMA ring), caller MUST
 * call `gfx_pro_usb_dcache_clean_range((uintptr_t)trbs, n * sizeof(GfxProDwc3Trb))`
 * before submitting DEPSTRTXFER / DEPUPDXFER.
 * Returns number of TRBs written (0 on error or insufficient `trb_cap`). */
uint32_t gfx_pro_usb_build_64bit_trb_chain(GfxProDwc3Trb *trbs,
                                           uint32_t trb_cap,
                                           uint64_t pa64,
                                           uint32_t total_bytes,
                                           uint32_t ioc_every_trb);

/* Issues DEPSTRTXFER (start) or DEPUPDXFER (streaming ring update) to DWC3 EP.
 * Returns 0 on completion, 1 on poll timeout or invalid args. */
uint32_t gfx_pro_dwc3_submit_ep_cmd(uint32_t mmio_base,
                                    const GfxProDwc3MmioOps *ops,
                                    uint32_t phys_ep,
                                    uint32_t cmd_opcode,
                                    uint32_t xfer_rsc_idx,
                                    uint64_t trb_ring_pa,
                                    uint32_t max_polls);

/* =========================================================================
 * 3. Double-Buffered 4-8 MiB SD->USB MTP Ping-Pong + Unified 12 B PTP Header
 * ========================================================================= */

#define PRO_PTP_CONTAINER_DATA    0x0002u
#define PRO_PTP_HEADER_BYTES      12u
#define PRO_MTP_CHUNK_DEFAULT     (4u * 1024u * 1024u) /* 4 MiB */
#define PRO_MTP_CHUNK_MAX         (8u * 1024u * 1024u) /* 8 MiB (<= 15 MiB TRB) */

typedef enum {
    PRO_MTP_BUF_IDLE       = 0u,
    PRO_MTP_BUF_SD_READING = 1u,
    PRO_MTP_BUF_READY      = 2u,
    PRO_MTP_BUF_USB_ACTIVE = 3u
} ProMtpBufState;

typedef struct GfxProMtpPingPong {
    uint64_t buf_pa[2];        /* Physical addresses of Buf A and Buf B */
    uint64_t hdr_pa;           /* Physical address of 12 B PTP header scratch */
    uint32_t chunk_bytes;      /* 4 MiB or 8 MiB (512 B aligned, <= 15 MiB) */
    uint64_t total_file_bytes; /* Full object size (.RAF / .JPG / .MOV) */
    uint64_t sd_offset;        /* Next SD byte offset to read */
    uint64_t usb_queued_bytes; /* Payload bytes emitted into DWC3 TRBs so far */
    uint64_t usb_sent_bytes;   /* Bytes acknowledged by DWC3 Bulk IN */
    uint32_t buf_len[2];       /* Valid payload bytes in each ping-pong buf */
    uint8_t  buf_state[2];     /* ProMtpBufState */
    uint8_t  next_sd_slot;     /* FIFO producer index (0/1) — prevents out-of-order lap */
    uint8_t  next_usb_slot;    /* FIFO consumer index (0/1) — strict file byte order */
    uint8_t  header_pending;   /* 1 before first unified scatter-gather submit */
    uint8_t  zlp_needed;       /* 1 if (12 + total_file_bytes) % 1024 == 0 */
    uint8_t  aborted;
    uint8_t  reserved0;
    uint8_t  ptp_hdr[12];      /* Unified 12 B ISO 15740 PTP Data header */
} GfxProMtpPingPong;

/* Packs 12-byte little-endian PTP Data Container header (saturates length to
 * 0xFFFFFFFF for MTP64 objects >= 4 GiB). */
void gfx_pro_ptp_pack_data_header(uint8_t out_12[12],
                                  uint64_t payload_bytes,
                                  uint16_t opcode,
                                  uint32_t trans_id);

/* Initializes ping-pong MTP GetObject transfer (0 = OK, 1 = invalid args). */
uint32_t gfx_pro_mtp_pp_init(GfxProMtpPingPong *pp,
                             uint64_t buf0_pa,
                             uint64_t buf1_pa,
                             uint64_t hdr_pa,
                             uint32_t chunk_bytes,
                             uint64_t file_bytes,
                             uint16_t ptp_opcode,
                             uint32_t ptp_trans_id);

/* Request next SD read slot (returns slot 0 or 1 and sets *out_offset and *out_len,
 * or -1 if no slot idle / EOF / aborted). */
int32_t gfx_pro_mtp_pp_next_sd_read(GfxProMtpPingPong *pp,
                                    uint64_t *out_offset,
                                    uint32_t *out_len);

void gfx_pro_mtp_pp_sd_done(GfxProMtpPingPong *pp, uint32_t slot, uint32_t bytes_read);

/* Build next DWC3 Bulk IN TRB batch for ONE continuous DEPSTRTXFER/DEPUPDXFER
 * MTP container transfer:
 * - Chunk 0 emits [12 B PTP hdr (CHN=1)] + [SD payload] (zero intermediate short
 *   packets: intermediate chunks set CHN=1 | IOC=1, LST=0 so DWC3 packs trailing
 *   12 B seamlessly with the next 512 B-aligned chunk!).
 * - Final chunk sets LST=1 | IOC=1 (or appends a 0-byte ZLP TRB when
 *   pp->zlp_needed != 0, i.e., (12 + total_file_bytes) % 1024 == 0).
 * - If `trbs_out` resides in cached SDRAM (not uncached DMA ring), caller MUST
 *   call `gfx_pro_usb_dcache_clean_range((uintptr_t)trbs_out, n * sizeof(GfxProDwc3Trb))`
 *   before submitting DEPSTRTXFER / DEPUPDXFER.
 * Returns TRB count (1, 2, or 3), or 0 if nothing ready yet. */
uint32_t gfx_pro_mtp_pp_next_usb_trbs(GfxProMtpPingPong *pp,
                                      GfxProDwc3Trb trbs_out[3],
                                      uint32_t *out_slot);

void gfx_pro_mtp_pp_usb_done(GfxProMtpPingPong *pp, uint32_t slot);
uint32_t gfx_pro_mtp_pp_is_complete(const GfxProMtpPingPong *pp);

/* =========================================================================
 * 4. Tethered Live-View Resolution Unlock (`0x02529b80` & `0x0250fc24`)
 * ========================================================================= */

#define PRO_USB_LV_MODE_QVGA_320     0u
#define PRO_USB_LV_MODE_VGA_640      1u
#define PRO_USB_LV_MODE_FHD_1080P    2u /* Replaces stock 1024x768 cap! */
#define PRO_USB_LV_MODE_UXGA_1600    3u /* 4:3 full-frame 1600x1200@60 */
#define PRO_USB_LV_MODE_UHD_4K30     4u /* 3840x2160@30 for UVC Bulk MJPEG */

typedef struct GfxProUsbLiveViewGeom {
    uint16_t width;
    uint16_t height;
    uint16_t fps;
    uint16_t max_jpeg_kb; /* Safe per-frame budget within 5 Gbps USB3 + 300 MP/s JENC */
} GfxProUsbLiveViewGeom;

/* Resolves unlocked geometry for live-view/webcam mode (returns 1 on valid mode). */
uint32_t gfx_pro_usb_resolve_lv_geom(uint32_t lv_mode, GfxProUsbLiveViewGeom *out);

/* =========================================================================
 * 5. Driverless UVC 1.5 Bulk MJPEG Engine (1080p60 / 4K30 / 720p60)
 * ========================================================================= */

#define PRO_UVC_EP_BULK_IN           0x81u
#define PRO_UVC_MAX_PKT_SS           1024u
#define PRO_UVC_SS_MAX_BURST         15u       /* 16 KiB SuperSpeed bursts */
#define PRO_UVC_HEADER_BYTES         12u
#define PRO_UVC_PROBE_COMMIT_LEN_15  48u       /* UVC 1.5 Probe/Commit struct */
#define PRO_UVC_PROBE_COMMIT_LEN_11  26u       /* UVC 1.1 legacy host compat */

/* UVC Class-Specific Requests */
#define PRO_UVC_REQ_SET_CUR          0x01u
#define PRO_UVC_REQ_GET_CUR          0x81u
#define PRO_UVC_REQ_GET_MIN          0x82u
#define PRO_UVC_REQ_GET_MAX          0x83u
#define PRO_UVC_REQ_GET_LEN          0x85u
#define PRO_UVC_REQ_GET_INFO         0x86u
#define PRO_UVC_REQ_GET_DEF          0x87u

/* VS Control Selectors (wValue >> 8) */
#define PRO_UVC_VS_PROBE_CONTROL     0x01u
#define PRO_UVC_VS_COMMIT_CONTROL    0x02u

/* UVC Payload Header bmHeaderInfo bits */
#define PRO_UVC_HDR_FID              (1u << 0)
#define PRO_UVC_HDR_EOF              (1u << 1)
#define PRO_UVC_HDR_PTS              (1u << 2)
#define PRO_UVC_HDR_SCR              (1u << 3)
#define PRO_UVC_HDR_ERR              (1u << 6)
#define PRO_UVC_HDR_EOH              (1u << 7)

/* UVC MJPEG Frame Indices (Format 1 = MJPEG) */
#define PRO_UVC_FRAME_1080P60        1u /* 1920x1080 @ 60 fps (default) */
#define PRO_UVC_FRAME_4K30           2u /* 3840x2160 @ 30 fps */
#define PRO_UVC_FRAME_720P60         3u /* 1280x720  @ 60 fps */
#define PRO_UVC_FRAME_COUNT          3u

/* Full SuperSpeed UVC 1.5 Configuration Descriptor total byte size:
 * 9(Cfg) + 8(IAD) + 9(VC) + 13(VCHdr) + 18(CamTerm) + 9(OutTerm) +
 * 9(VS) + 14(VSHdr) + 11(FmtMJPEG) + 3*30(Frames) + 6(ColorMatch) +
 * 7(EP) + 6(SSComp) = 209 bytes */
#define PRO_UVC_SS_CONFIG_DESC_BYTES 209u

typedef struct GfxProUvcProbeCommit {
    uint16_t bmHint;
    uint8_t  bFormatIndex;
    uint8_t  bFrameIndex;
    uint32_t dwFrameInterval;         /* 100 ns units (166666=60fps, 333333=30fps) */
    uint16_t wKeyFrameRate;
    uint16_t wPFrameRate;
    uint16_t wCompQuality;
    uint16_t wCompWindowSize;
    uint16_t wDelay;
    uint32_t dwMaxVideoFrameSize;
    uint32_t dwMaxPayloadTransferSize;
    uint32_t dwClockFrequency;        /* 27,000,000 Hz */
    uint8_t  bmFramingInfo;
    uint8_t  bPreferedVersion;
    uint8_t  bMinVersion;
    uint8_t  bMaxVersion;
    uint8_t  bUsage;
    uint8_t  bBitDepthLuma;
    uint8_t  bmSettings;
    uint8_t  bMaxNumberOfRefFramesPlus1;
    uint16_t bmRateControlModes;
    uint64_t bmLayoutPerStream;
} GfxProUvcProbeCommit;

typedef struct GfxProUvcState {
    GfxProUvcProbeCommit probe;
    GfxProUvcProbeCommit commit;
    uint32_t             frames_sent;
    uint32_t             bytes_sent;
    uint8_t              streaming;
    uint8_t              fid;           /* Frame ID toggle 0 <-> 1 per frame */
    uint8_t              active_frame;  /* PRO_UVC_FRAME_* */
    uint8_t              reserved0;
} GfxProUvcState;

/* Builds spec-compliant USB 3.0 SuperSpeed UVC 1.5 Bulk MJPEG Configuration
 * Descriptor (`1080p60` / `4K30` / `720p60`). Returns byte length (209), or 0 on error. */
uint32_t gfx_pro_uvc_build_ss_config_desc(uint8_t *out, uint32_t out_cap);

void gfx_pro_uvc_init(GfxProUvcState *st);

/* Handles UVC 1.5/1.1 VS_PROBE_CONTROL & VS_COMMIT_CONTROL EP0 class requests.
 * For GET_* requests, writes wire bytes into `data` and sets `*data_len`.
 * For SET_CUR, parses `data[0..*data_len-1]` and clamps to valid GFX100S limits.
 * Returns 0 on ACK, non-zero to STALL EP0. */
uint32_t gfx_pro_uvc_handle_control(GfxProUvcState *st,
                                    uint8_t bRequest,
                                    uint8_t control_selector,
                                    uint8_t *data,
                                    uint32_t *data_len,
                                    uint32_t data_cap);

/* Zero-copy UVC 1.5 Bulk MJPEG frame-to-DWC3-TRB scatter-gather builder!
 * Splits a hardware `jpeg-codec` frame at 64-bit `jpeg_pa` (`jpeg_len` bytes)
 * into Bulk payloads (<= `commit.dwMaxPayloadTransferSize`), emitting 12-byte
 * UVC headers into `hdr_pool[chunk * 12]` (physical base `hdr_pool_pa`) and
 * paired DWC3 scatter-gather TRBs (`[12B hdr CHN=1]` + `[JPEG slice]`), with
 * `LST=1 | IOC=1` on the final TRB (and an automatic 0-byte ZLP TRB when the
 * final payload is `< max_pay` and an exact multiple of 1024 B).
 * Note: `hdr_pool` is cleaned via `gfx_pro_usb_dcache_clean_range`; if `trbs_out`
 * resides in cached SDRAM (not uncached DMA ring), caller MUST also clean
 * `trbs_out[0..n-1]` before `DEPSTRTXFER`/`DEPUPDXFER`.
 * Automatically toggles `st->fid` and updates frame/byte stats.
 * Returns number of TRBs emitted (`2 * chunks` or `2 * chunks + 1` with ZLP),
 * or 0 on error/cap overflow. */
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
                                         uint32_t trb_cap);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_USBC_DWC3_UVC_H */
