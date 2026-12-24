/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GFX100S_PRO_LIVE_ND_DGO_HOOK_H
#define GFX100S_PRO_LIVE_ND_DGO_HOOK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * GFX100S 2.13 Live ND & Software DGO Real-Capture Hook Module
 *
 * Strictly freestanding ARMv7 integer C:
 *   - ZERO NEON (0xF2/F3/F4), ZERO D16..D31/Q8..Q15
 *   - ZERO libc / *UND*, ZERO 64-bit EABI div leaks
 *   - ZERO flash writes, ZERO stock BKUP NVRAM writes
 *   - 100% fail-open stock passthrough when disarmed (default at boot!)
 *
 * Verified GFX100S 2.13 RAM Addresses & exp_orig Words (0 conflicts):
 *   - recbfCompressRaw (0x022F7A10), BL 0x022984DC at 0x022F7B08.
 *     r0=job, r1=lossy compression (job[0xC87] == 2), r2=RAW descriptor (job+0x38),
 *     r3=compressed descriptor (stack), [sp]=status byte pointer.
 *     Stock selects depth from job[0xE90] at 0x02297BA4. Two metadata
 *     writers at 0x02322A5C and 0x023236E8 write 14 for 0x15 and 0x29
 *     and 16 otherwise. Preserve the compression argument for stock.
 *     0x02298544 passes these descriptors to 0x02297B64. Its local r2 copy
 *     supplies pitch/width/height (+1C/+20/+24) and input PA (+08).
 *     0x02298568 stores produced bytes at r3 descriptor +18. The caller
 *     then copies this descriptor to job+38. Never resolve it a second time.
 *     Job[0x8D8]==4 uses different geometry (0x02297C84), so bypass.
 *   - imx461_should_use_hcg:  0x024F6964  (exp_orig = 0xE92D4830)
 *       displaced prologue:   push {r4, r5, r11, lr} -> resume 0x024F6968
 *       5 callers:            0x024FBED0, 0x024FD560, 0x024FD834,
 *                             0x02500CAC, 0x0250194C
 *       args: (int32_t gain_sv_x10, uint32_t flag1, uint32_t flag2) -> 0|1
 *       EEPROM switch: (flag1==1||flag2==1) ? (0x1882+0x1881)*10 : 0x1880*10
 *       live HCG mirror:      *(u8*)0x0337A5FC (prev hysteresis @ 0x0337A5FD)
 *   - stock lpae_map_range:   0x012B931C  (returns 0 on success)
 *       NOTE: Real GFX100S 2.13 silicon uses SHORT-DESCRIPTOR MMU (LPAE=False,
 *       TTBR0=0x00120000, ttbr0_l1_16k.bin: 2304/4096 L1 entries mapped;
 *       0x80000000..0xEFFFFFFF = 1792 MiB FAULT/FREE).
 *       Stock 0x00058964 (0x00058A40..58) uses ARMv7 16 MiB Supersections
 *       (bit 18) ONLY when BOTH `va` AND `size` are 16 MiB (0x01000000) aligned
 *       — otherwise it SILENTLY drops pa_hi=0 and identity-maps PA=VA!
 *       Stock owns [0x86000000,0xDB000000) (85 entries at 0x02743410,
 *       size 0x55000000 at 0x02313B08).
 *       Our 3 verified-FREE non-colliding 16-MiB-aligned VA windows:
 *         PRO_LND_VA_SRC_WIN  = 0x80000000 (32 MiB)
 *         PRO_LND_VA_BUF0_WIN = 0x82000000 (64 MiB)
 *         PRO_LND_VA_BUF1_WIN = 0xDB000000 (80 MiB)
 *       All 3 are strictly inside 0x80000000..0xE0000000 & outside stock!
 *   - stock eeprom_read_s8:   0x0250A2FC  (0x1881 + 0x1882 -> HCG switch Sv)
 * ========================================================================= */

#define PRO_LND_DGO_MAGIC            0x4C4E4431u /* "LND1" */

/* Verified hook sites & expected original opcodes */
#define PRO_ADDR_RECBF_COMPRESS_RAW  0x022F7B08u
#define PRO_ORIG_RECBF_COMPRESS_RAW  0xEBFE8273u
#define PRO_ADDR_STOCK_COMPRESS_RAW  0x022984DCu
#define PRO_JOB_GEOMETRY_OFF          0x08D8u

#define PRO_ADDR_IMX461_HCG_HOOK     0x024F6964u
#define PRO_ORIG_IMX461_HCG_HOOK     0xE92D4830u
#define PRO_ADDR_IMX461_HCG_RESUME   0x024F6968u

#define PRO_ADDR_STOCK_LPAE_MAP      0x012B931Cu
#define PRO_ADDR_STOCK_EEPROM_READ   0x0250A2FCu
#define PRO_JOB_COMPRESSION_OFF      0x0C87u
#define PRO_JOB_DEPTH_OFF            0x0E90u
#define PRO_ADDR_IMX461_HCG_MIRROR   0x0337A5FCu
#define PRO_ADDR_IMX461_HCG_PREV     0x0337A5FDu

/* Verified-FREE ARMv7 short-descriptor 16 MiB Supersection VA windows
 * (ttbr0_l1_16k.bin: ALL FAULT(FREE), outside stock 0x86000000..0xDB000000!) */
#define PRO_LND_SUPERSEC_BYTES       0x01000000u /* 16 MiB exact */
#define PRO_LND_SUPERSEC_MASK        0x00FFFFFFu
#define PRO_LND_CHUNK_SAMPLES        (PRO_LND_SUPERSEC_BYTES / 2u) /* 8,388,608 samples/chunk */
#define PRO_LND_VA_SRC_WIN           0x80000000u /* 0x80000000..0x81FFFFFF (up to 32 MiB) */
#define PRO_LND_VA_BUF0_WIN          0x82000000u /* 0x82000000..0x85FFFFFF (up to 64 MiB) */
#define PRO_LND_VA_BUF1_WIN          0xDB000000u /* 0xDB000000..0xDFFFFFFF (up to 80 MiB) */

/* Up to three simultaneous mappings of the affected GND rows. */
#define PRO_LND_MAX_PITCH  (11776u * 2u)
#define PRO_LND_MAX_ROWS   8858u

/* IMX461 native 102 MP Bayer dimensions & optical black pedestals */
#define PRO_IMX461_FULL_W            11648u
#define PRO_IMX461_FULL_H            8736u
#define PRO_IMX461_FULL_SAMPLES      (PRO_IMX461_FULL_W * PRO_IMX461_FULL_H) /* 101,756,928 */
#define PRO_IMX461_FULL_RAW16_BYTES  (PRO_IMX461_FULL_SAMPLES * 2u)          /* 203,513,856 */

#define PRO_IMX461_OB_14B            1024u
#define PRO_IMX461_SAT_14B           16383u
#define PRO_IMX461_OB_16B            4096u
#define PRO_IMX461_SAT_16B           65535u

/* Operating modes */
#define PRO_LND_DGO_MODE_OFF         0u
#define PRO_LND_DGO_MODE_LIVE_ND     1u
#define PRO_LND_DGO_MODE_SW_DGO      2u
#define PRO_LND_DGO_MODE_LIVE_GND    3u

/* Live GND filter options matching PRO_MENU_LIVE_GND (0x7D6) */
#define PRO_LIVE_GND_OFF             0u
#define PRO_LIVE_GND_2_SOFT          1u /* 1-stop (0.500x sky), soft 30% half-band */
#define PRO_LIVE_GND_4_SOFT          2u /* 2-stop (0.250x sky), soft 30% half-band */
#define PRO_LIVE_GND_8_SOFT          3u /* 3-stop (0.125x sky), soft 30% half-band */
#define PRO_LIVE_GND_4_HARD          4u /* 2-stop (0.250x sky), hard  5% half-band */
#define PRO_LIVE_GND_8_HARD          5u /* 3-stop (0.125x sky), hard  5% half-band */

/* Dual-gain menu values matching PRO_MENU_DUAL_GAIN_ISO (0x7E3) */
#define PRO_DUAL_GAIN_AUTO           0u
#define PRO_DUAL_GAIN_FORCE_LCG      1u
#define PRO_DUAL_GAIN_FORCE_HCG      2u

/* Safety clamps for IMX461 relative to stock EEPROM HCG switch Sv*10 (~ISO 640..800) */
#define PRO_HCG_SV10_MIN_BELOW_T     100  /* >= -1.0 EV below stock switch (~ISO 320..400) */
#define PRO_HCG_SV10_MAX_ABOVE_T     100  /* <= +1.0 EV above stock switch (~ISO 1280..1600) */

/* Return codes from recbfCompressRaw hook handler */
#define PRO_RECBF_HOOK_PASSTHROUGH   0u /* Fall through to stock recbfCompressRaw */

/* RawBufDesc passed by stock as r2 at 0x022F7B08. */
typedef struct ProRawBufDesc {
    uint32_t meta0;
    uint32_t meta1;
    uint32_t pa_lo;   /* +0x08: 64-bit LPAE PA low 32 bits */
    uint32_t pa_hi;   /* +0x0C: 64-bit LPAE PA high 32 bits */
    uint32_t pad[3];  /* +0x10..+0x1B */
    uint32_t pitch;       /* +0x1C: row stride in bytes */
    uint32_t width_bytes; /* +0x20: active width in bytes */
    uint32_t height;      /* +0x24: row count */
    uint32_t tail[2];
} ProRawBufDesc;

/* Software DGO Bayer16 fusion parameters (pure integer, zero div64) */
typedef struct ProSwDgoParams {
    uint32_t num_samples;  /* Bayer16 sample count (e.g. W*H) */
    uint16_t ob_level;     /* Optical black pedestal (1024 @ 14b, 4096 @ 16b) */
    uint16_t sat_max;      /* Sensor saturation (16383 @ 14b, 65535 @ 16b) */
    uint16_t ev_gain_q8;   /* HCG/LCG exposure/gain ratio Q8 (1024 = 4x / +2 EV) */
    uint16_t knee_lo;      /* Signal above OB where highlight blend starts */
    uint16_t knee_hi;      /* Signal above OB where LCG weight reaches 100% */
    uint16_t lcg_weight_q8; /* 0..256, low-gain weight below knee */
} ProSwDgoParams;

/* Only a capture producer can attest to sequence membership, exposure and
 * actual sensor gain. It owns the coherent, contiguous CPU view of this job
 * and exclusive scratch storage retained through the last frame. IDs are
 * increasing nonzero uint32_t serials (wrap skips 0, forward distance
 * below 2^31) per provider. An ordinary compressor call proves none
 * of these facts. No provider is installed by default on 2.13. */
typedef struct ProLndFrame {
    uint32_t sequence_id, index, count;
    uint32_t hcg, gain_q8; /* measured relative to first frame, 256 = unity */
    uint16_t *raw;
    uint32_t *scratch;
    uint32_t scratch_words; /* ND: n words, DGO: ceil(n / 2) words */
    uint32_t raw_samples;
    uint32_t shutter_mode;  /* Actual shutter on this exposure. Unknown is zero. */
    uint32_t exposure_id;   /* Nonzero equivalent exposure/geometry key, before conversion gain. */
} ProLndFrame;

typedef struct ProLndDgoOps {
    uint32_t (*sequence_frame)(const void *job, const ProRawBufDesc *raw,
                               uint32_t mode, ProLndFrame *frame, void *user);
    /* Maps 34-bit PA [pa_lo, pa_hi] of `size` bytes to CPU VA; returns NULL on failure. */
    void *(*map_pa)(uint32_t va_hint, uint32_t pa_lo, uint32_t pa_hi, uint32_t size, void *user);
    void  (*unmap_va)(void *va, uint32_t size, void *user);
    void  (*clean_dcache)(const void *va, uint32_t size, void *user);
    /* Reads camera's calibrated HCG switch Sv*10 (use_pair=1 -> 0x1882+0x1881, else 0x1880). */
    int32_t (*stock_hcg_switch_sv10)(uint32_t use_pair, void *user);
    void *user;
    /* Confirmed active shutter at arm time. A requested UI value is insufficient. */
    uint32_t (*shutter_mode)(void *user);
    /* Optional matched pair. Reserve a future burst at arm time. A DGO
     * reservation must select pure ES and schedule low then high gain.
     * Return its nonzero sequence ID, or zero with no changes on failure.
     * Release restores prior settings, including shutter. It may run from
     * the compressor, so queue any blocking work on the owning task.
     * A provider without these callbacks must supply a preconfigured burst. */
    uint32_t (*reserve)(uint32_t mode, uint32_t count, uint32_t gain_q8, void *user);
    void (*release)(uint32_t sequence_id, void *user);
} ProLndDgoOps;

#define PRO_LND_PURE_ES 3u

/* Optional Live ND adapter for an owning capture task. This is separate from
 * the fixed ProLndDgoOps/ProLndFrame ABI. No 2.13 backend is bound at boot.
 *
 * reserve must acquire an exclusive scratch lease and a future, ordered
 * burst. Return its increasing nonzero serial, or zero with nothing held.
 * Keep scratch coherent and exclusive until release. The capture task owns
 * the RAW plane through stock compression. clean publishes the final CPU
 * writes to that consumer. release runs exactly once per nonzero reserve
 * result and must also restore any settings changed by the reservation.
 * Callbacks must be nonblocking. Keep the producer immutable and alive
 * through cancellation and provider replacement. */
typedef struct ProLiveNdLease {
    uint32_t *scratch;
    uint32_t scratch_words, pitch, height;
} ProLiveNdLease;

typedef struct ProLiveNdProducer {
    uint32_t (*reserve)(uint32_t count, ProLiveNdLease *lease, void *user);
    void (*release)(uint32_t sequence_id, uint32_t result, void *user);
    void (*clean)(const void *va, uint32_t bytes, void *user);
    void *user;
} ProLiveNdProducer;

/* Publish exactly one ticket after reservation and before the matching
 * compressor call. The capture task must independently attest the job,
 * input PA, coherent CPU view and actual exposure, not infer them from the
 * compressor call count. Cancel on a missing job, timeout or mode change. */
typedef struct ProLiveNdTicket {
    const void *job;
    uint16_t *raw;
    uint32_t raw_samples, pa_lo, pa_hi;
    uint32_t sequence_id, index, count;
    uint32_t exposure_id, hcg, gain_q8, is_16b;
} ProLiveNdTicket;

/* Extra evidence for two pinned stock allocations. The capture task must
 * supply the actual positive stock pool tags and descriptor classes, plus
 * both handles for dynamic mode 2 (zero for fixed mode 0). Keep RAW pinned
 * through stock compression and scratch through release. Lookup and
 * validation cannot acquire ownership or prevent a concurrent DMA/unmap. */
typedef struct ProLiveNdStockProof {
    uint32_t job_tag, descriptor_class;
    uint32_t scratch_tag, scratch_class;
    uint32_t raw_handle, scratch_handle;
    uint32_t scratch_pa_lo, scratch_pa_hi;
} ProLiveNdStockProof;

enum ProLiveNdResult {
    PRO_ND_IDLE, PRO_ND_NO_PRODUCER, PRO_ND_RESERVE_FAILED, PRO_ND_BAD_LEASE,
    PRO_ND_RESERVED, PRO_ND_PENDING, PRO_ND_ACCUMULATING, PRO_ND_BAD_TICKET,
    PRO_ND_BAD_DESCRIPTOR, PRO_ND_BAD_FRAME, PRO_ND_CANCELLED, PRO_ND_COMPLETE,
    PRO_ND_BAD_STOCK_JOB, PRO_ND_BAD_RAW_MAP, PRO_ND_BAD_SCRATCH_MAP, PRO_ND_ALIASED_MAPS
};

/* Slot-local diagnostic. Accept equal nonzero even sequence reads only. */
typedef struct ProLiveNdTrace {
    uint32_t sequence, result, sequence_id, target, accepted, releases;
    uint32_t pitch, height, scratch_words, required_words;
    uint32_t pa_lo, pa_hi;
} ProLiveNdTrace;
extern ProLiveNdTrace g_pro_live_nd_trace;

/* Last bounded input observed at the verified stock call, including while
 * the processor is disarmed. Read only between matching nonzero even
 * sequence words in the same slot. CPU VA and PA are opaque metadata,
 * never permission to use a buffer. This is not a count of exposures. */
typedef struct ProRawJobTrace {
    uint32_t sequence;
    int32_t job_tag;
    uint32_t descriptor_class, cpu_va, pa_lo, pa_hi;
    uint32_t pitch, width_bytes, height, lossy_selected, geometry, selector;
    uint32_t depth_selector;
} ProRawJobTrace;
extern ProRawJobTrace g_pro_raw_job_trace_v2;

uint32_t gfx_pro_live_nd_bind(const ProLiveNdProducer *producer);
uint32_t gfx_pro_live_nd_publish(const ProLiveNdTicket *ticket);
uint32_t gfx_pro_live_nd_publish_stock(const ProLiveNdTicket *ticket,
                                       const ProLiveNdStockProof *proof);
/* Minimum compact scratch in 32-bit words, zero on unsupported layout. */
uint32_t gfx_pro_live_nd_scratch_words(uint32_t pitch, uint32_t height, uint32_t count);

/* Live RAM-resident control & telemetry block (written by menu / HIL, read by hooks) */
typedef struct ProLiveNdDgoState {
    uint32_t magic;            /* PRO_LND_DGO_MAGIC ("LND1") */
    uint32_t armed;            /* 0 = 100% stock passthrough (DEFAULT at boot!) */
    uint32_t mode;             /* PRO_LND_DGO_MODE_{OFF,LIVE_ND,SW_DGO} */
    uint32_t busy;             /* Atomic owner and queued cancellation flags */
    uint32_t target_frames;    /* Live ND pow2 count (2..64); SW DGO = 2 */
    uint32_t frames_done;      /* Completed frames in current sequence */
    uint32_t active_hcg_phase; /* Reserved for shared-state ABI compatibility */
    int32_t  hcg_override;     /* Reserved. No speculative sensor switching. */
    uint32_t va_src_hint;      /* Legacy VA hints retained for shared-state ABI */
    uint32_t va_buf0_hint;
    uint32_t va_buf1_hint;
    uint32_t ob_level;         /* Optical black pedestal (0 -> default 1024/4096) */
    uint32_t ev_gain_q8;       /* Expected measured SW DGO HCG/LCG gain ratio Q8 */
    uint32_t knee_lo;          /* SW DGO blend knee start above OB (0 -> auto) */
    uint32_t knee_hi;          /* SW DGO blend knee end above OB (0 -> auto) */
    uint32_t last_samples;     /* Sample count processed on last frame */
    uint32_t last_hl_recov;    /* Highlight samples blended/recovered in last SW DGO */
    uint32_t last_bypass_cnt;  /* Total calls passed straight to stock */
    uint32_t last_swallow_cnt; /* Legacy counter, always zero */
    uint32_t last_resolve_cnt; /* Total completed merges and GND frames */
    uint32_t last_map_fail;    /* Total LPAE map failures (fail-open to stock) */
    uint32_t hcg_forced_lcg;   /* Total IMX461 HCG->LCG overrides */
    uint32_t hcg_forced_hcg;   /* Total IMX461 LCG->HCG overrides */
    uint32_t hcg_clamped;      /* Total overrides safely rejected by ISO bounds */
} ProLiveNdDgoState;

extern ProLiveNdDgoState g_pro_lnd_dgo_state;

/* Last GND mapping attempt, local to the active slot. Keep the 24-word
 * shared state above unchanged. Read this symbol from the matching ELF.
 * Accept a snapshot only between equal, nonzero, even sequence reads.
 * The three windows are SRC, BUF0, BUF1 in that order. */
enum ProGndMapResult {
    PRO_GND_MAP_NONE, PRO_GND_MAP_BYPASS, PRO_GND_MAP_CANCELLED, PRO_GND_MAP_APPLIED
};
enum ProGndMapStatus {
    PRO_GND_UNUSED, PRO_GND_PLANNED, PRO_GND_BUSY, PRO_GND_WRONG_TABLE,
    PRO_GND_BAD_RANGE, PRO_GND_STOCK_ERROR, PRO_GND_POST_MISMATCH,
    PRO_GND_MAPPED, PRO_GND_LOST, PRO_GND_PROVIDER_ERROR
};
enum ProGndReleaseStatus {
    PRO_GND_NO_RELEASE, PRO_GND_RELEASED, PRO_GND_NOT_OWNED,
    PRO_GND_RELEASE_ERROR, PRO_GND_NOT_CLEARED, PRO_GND_PROVIDER_RELEASE
};
typedef struct ProGndWindowTrace {
    uint32_t requested;  /* RAW bytes requested before checking occupancy */
    uint32_t blocked;    /* First occupied L1 word in preflight, 1-based, or 0 */
    uint32_t planned;    /* RAW bytes that fit the available prefix */
    uint32_t stock_len;  /* Rounded bytes passed to stock, 0 if never called */
    uint32_t status;     /* ProGndMapStatus */
    int32_t map_rc;
    uint32_t mismatch;   /* Last L1 mismatch, 1-based, UINT32_MAX for table base */
    uint32_t expected, observed;
    uint32_t release;    /* ProGndReleaseStatus */
    int32_t release_rc;
} ProGndWindowTrace;

typedef struct ProGndMapTrace {
    uint32_t sequence, option;
    uint32_t pa_lo, pa_hi, pitch, width_bytes, height;
    uint32_t rows, required, result;  /* Affected rows, bytes, ProGndMapResult */
    ProGndWindowTrace windows[3];
} ProGndMapTrace;

extern ProGndMapTrace g_pro_gnd_map_trace;

/* Lifecycle & configuration */
void gfx_pro_lnd_dgo_init(void);
uint32_t gfx_pro_lnd_dgo_has_sequence(void);
uint32_t gfx_pro_lnd_dgo_can_arm_sw_dgo(void);
uint32_t gfx_pro_lnd_dgo_active_mode(void);
void gfx_pro_lnd_dgo_cancel_sequence(void);
/* Returns 1 when accepted, 0 if another replacement is already pending.
 * From a callback replacement is deferred until the current operation exits.
 * The previous provider owns its storage through release(). */
uint32_t gfx_pro_lnd_dgo_try_set_ops(const ProLndDgoOps *ops);
void gfx_pro_lnd_dgo_set_ops(const ProLndDgoOps *ops);
uint32_t gfx_pro_lnd_dgo_arm_live_nd(uint32_t target_frames_pow2);
uint32_t gfx_pro_lnd_dgo_arm_sw_dgo(uint32_t ev_gain_q8, uint32_t ob_level);
uint32_t gfx_pro_lnd_dgo_arm_live_gnd(uint32_t gnd_opt);
void gfx_pro_lnd_dgo_disarm(void);

/* Pure-integer DSP kernels (0 NEON, 0 D16..D31, 0 div64, host-testable) */
uint32_t pro_live_gnd_gain_q15_for_row(uint32_t row_y, uint32_t total_h, uint32_t gnd_opt);
uint32_t pro_live_gnd_apply_raw16(uint16_t *raw16,
                                  uint32_t start_sample,
                                  uint32_t chunk_samples,
                                  uint32_t row_samples,
                                  uint32_t total_h,
                                  uint32_t ob_level,
                                  uint32_t sat_max,
                                  uint32_t gnd_opt);
uint32_t pro_lnd_accum_raw16(const uint16_t *cur_raw16,
                             uint32_t *accum_u32,
                             uint32_t num_samples,
                             uint32_t is_first_frame);

uint32_t pro_lnd_resolve_raw16_pow2(const uint32_t *accum_u32,
                                    uint16_t *out_raw16,
                                    uint32_t num_samples,
                                    uint32_t frame_count_pow2);

uint32_t pro_dgo_shadow_weight(const uint16_t *low, const uint16_t *high,
                               uint32_t pitch_samples, const ProSwDgoParams *p);
uint32_t pro_dgo_fuse_bayer16(const uint16_t *lcg_raw16,
                              const uint16_t *hcg_raw16,
                              uint16_t *dst_raw16,
                              const ProSwDgoParams *p);

/* Pure C hook dispatchers (unit-testable with ASan+UBSan!) */
uint32_t gfx_pro_hook_imx461_hcg(int32_t gain_sv_x10,
                                 uint32_t flag1,
                                 uint32_t flag2,
                                 uint32_t *out_override);

uint32_t gfx_pro_hook_recbf_compress_raw(const void *job, uint32_t is_16b, const ProRawBufDesc *desc);

/* ARMv7 naked trampolines matching verified 0x022F7B08 & 0x024F6964 prologues */
#if defined(__arm__)
void gfx_pro_tramp_recbf_compress_raw(void);
void gfx_pro_tramp_imx461_should_use_hcg(void);
#endif

/* Weak menu getters (strong definitions live in pro_native_menus.c) */
uint32_t gfx_pro_native_menus_get_dual_gain(void);
uint32_t gfx_pro_native_menus_get_sw_dgo(void);
uint32_t gfx_pro_native_menus_get_val(uint32_t menu_id);

#ifdef __cplusplus
}
#endif

#endif /* GFX100S_PRO_LIVE_ND_DGO_HOOK_H */
