/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_PRECAPTURE_H
#define PRO_PRECAPTURE_H
#include <stdint.h>

/* The original ring uses mathematical physical offsets only. This API
 * never dereferences the addresses returned by its slot arithmetic.
 * Stock frame pools own that memory, so no caller may use them as real buffers. */
typedef struct {
    uint64_t base_pa;          /* 34-bit number, never accessed */
    uint64_t pool_bytes;       /* strictly clamped so base_pa + pool_bytes <= 0x1_6000_0000 */
    uint32_t frame_bytes;      /* 4096-aligned frame stride */
    uint32_t capacity;         /* total ring slots (>= 2; usable valid frames <= capacity - 1) */
    uint32_t write_idx;        /* slot currently being written by active SLVS-EC DMA */
    uint32_t count;            /* completed readable frames in ring (<= capacity - 1!) */
    uint32_t pre_frames;       /* how many pre-S2 frames to keep on shutter press */
    uint32_t mode_slot;        /* IMX461 slot (2, 3, 4, or 8) */
    uint32_t zero_blackout;    /* 1 = keep LCDC1 Video unblanked + stream preview */
} PreShotRing;
uint32_t gfx_pro_preshot_init(PreShotRing *, uint32_t, uint64_t, uint64_t);
uint64_t gfx_pro_preshot_push_irq(PreShotRing *);

/* Planning assumptions inherited from the original ring, not observations. */
typedef struct {
    uint8_t  slot;
    uint8_t  bit_depth;
    uint16_t h_width;
    uint16_t v_lines;
    uint16_t readout_us_div100; /* readout time in 0.1 ms units */
    uint32_t milli_fps;         /* e.g. 8699 = 8.699 fps */
    uint32_t raw_frame_bytes;   /* exact packed RAW frame footprint in SDRAM */
    uint32_t reg01_expected;    /* IMX461 reg 0x00001 verification code */
} Imx461ModeSpec;

static const Imx461ModeSpec kProSpecs[] = {
    {  0, 16, 11760, 8842, 3644,   2744, 207963840u, 0x00u },
    {  1, 14, 11760, 8842, 1671,   5984, 181968360u, 0x40u },
    {  2, 12, 11760, 8842, 1150,   8699, 155972880u, 0x80u },
    {  3, 12, 11760, 6364,  841,  11885, 112260960u, 0x80u }, /* 74.8MP 1.85:1 crop */
    {  4, 10, 11760, 8750,  998,  10021, 128625000u, 0xA0u },
    {  8, 10,  3920, 2912,  331,  30220,  14268800u, 0xAAu },
    {  9, 10, 11760,  970,  117,  85714,  14259000u, 0xAFu },
    { 18, 10,  3920,  582,   71, 140102,   2851800u, 0xB6u },
    { 21, 10,  3920,  324,   42, 240240,   1587600u, 0xB8u },
};

static inline const Imx461ModeSpec *pro_pre_mode(unsigned slot) {
    for (unsigned i = 0; i < sizeof kProSpecs / sizeof *kProSpecs; ++i)
        if (kProSpecs[i].slot == slot) return &kProSpecs[i];
    return (const Imx461ModeSpec *)0;
}

#ifdef PRO_PRECAPTURE_RING_IMPL
/* Upper-SDRAM window used in the existing ring calculation. */
#define GFX100S_UPPER_SDRAM_BASE 0x100000000ULL
#define GFX100S_UPPER_SDRAM_MAX  0x160000000ULL

uint32_t gfx_pro_preshot_init(PreShotRing *ring, uint32_t mode_slot, uint64_t pool_pa, uint64_t pool_bytes) {
    if (ring == (PreShotRing *)0) return 0u;
    /* Range check for the arithmetic. Not a claim that this memory is free. */
    if (pool_pa < GFX100S_UPPER_SDRAM_BASE || pool_pa >= GFX100S_UPPER_SDRAM_MAX) return 0u;
    if ((pool_pa & 3ULL) != 0ULL) return 0u;
    uint64_t max_allowed = GFX100S_UPPER_SDRAM_MAX - pool_pa;
    if (pool_bytes > max_allowed) pool_bytes = max_allowed;

    uint32_t fbytes = 0;
    for (uint32_t i = 0; i < (uint32_t)(sizeof(kProSpecs) / sizeof(kProSpecs[0])); i++) {
        if (kProSpecs[i].slot == mode_slot) {
            fbytes = (kProSpecs[i].raw_frame_bytes + 4095u) & ~4095u;
            break;
        }
    }
    if (fbytes == 0u || pool_bytes < (uint64_t)fbytes * 2ULL) return 0u;

    ring->base_pa = pool_pa;
    ring->pool_bytes = pool_bytes;
    ring->frame_bytes = fbytes;
    /* O(1) HW Cortex-A7 `udiv` using 4096-byte page units (exact since fbytes is 4K-aligned). */
    uint32_t cap = (uint32_t)(pool_bytes >> 12) / (fbytes >> 12);
    if (cap > 1024u) cap = 1024u;
    if (cap < 2u) return 0u;

    ring->capacity = cap;
    ring->write_idx = 0;
    ring->count = 0;
    uint32_t usable = cap - 1u; /* Reserve 1 active DMA write slot so readers never tear! */
    ring->pre_frames = (usable > 20u) ? 20u : (usable / 2u);
    ring->mode_slot = mode_slot;
    ring->zero_blackout = 1u;
    return usable;
}

uint64_t gfx_pro_preshot_push_irq(PreShotRing *ring) {
    if (ring == (PreShotRing *)0 || ring->capacity < 2u) return 0ULL;
    uint32_t idx = ring->write_idx;
    uint32_t next_idx = (idx + 1u >= ring->capacity) ? 0u : (idx + 1u);
    ring->write_idx = next_idx;
    if (ring->count < ring->capacity - 1u) ring->count++;
#if defined(__arm__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    return ring->base_pa + (uint64_t)next_idx * (uint64_t)ring->frame_bytes;
}
#endif

/* Caller serializes events, leases one image per slot and fills the current
 * writer before reporting a successful completion. Sink must consume its
 * image synchronously. A nonzero return accepts it. No pending frame may
 * outlive its lease. A new arm requires a fresh increasing generation. */
typedef struct {
    const uint16_t *pixels;
    uint32_t id, time_us;
} ProPreFrame;
typedef int (*ProPreSink)(void *, const ProPreFrame *, unsigned before);
enum { PRE_IDLE, PRE_ROLLING, PRE_POST, PRE_DRAINING, PRE_DONE, PRE_CANCELLED,
       PRE_DISCONTINUITY, PRE_SINK_FAILURE };
typedef struct {
    PreShotRing ring;
    ProPreFrame *frames;
    unsigned state, generation, last_id, last_us, remaining, sent;
    ProPreSink sink;
    void *context;
} ProPreCapture;
int pro_pre_arm(ProPreCapture *s, unsigned generation, unsigned mode, uint64_t base,
                uint64_t bytes, ProPreFrame *frames, unsigned slots);
int pro_pre_complete(ProPreCapture *s, unsigned generation, unsigned id, unsigned time_us);
int pro_pre_trigger(ProPreCapture *s, unsigned generation, unsigned post,
                    ProPreSink sink, void *ctx);
int pro_pre_cancel(ProPreCapture *s, unsigned generation);
uint32_t pro_trial_burst(uint32_t option, uint32_t *detail);
#endif
