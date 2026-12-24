/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_live_nd_dgo_hook.h"
#include "pro_multiframe.h"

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

PRO_SHARED_STATE ProLiveNdDgoState g_pro_lnd_dgo_state;
ProGndMapTrace g_pro_gnd_map_trace;
ProLiveNdTrace g_pro_live_nd_trace;
ProRawJobTrace g_pro_raw_job_trace_v2;
_Static_assert(sizeof(ProRawJobTrace) == 52u, "slot-local RAW job trace v2 ABI");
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

/* Stock 0x02313480..9C calls the public wrapper with stack words
 * [size, attributes=3, flush=1]. The wrapper unpacks attributes for the
 * internal 0x00058964. Passing the internal ABI here changes permissions.
 * At 0x000587D0..E4 attributes 0 install fault entries, using the same
 * stock mutex, cache maintenance and TLB synchronization as mapping. */
static uint32_t lnd_window_size(uint32_t va) {
    if (va == PRO_LND_VA_SRC_WIN) return 2u * PRO_LND_SUPERSEC_BYTES;
    if (va == PRO_LND_VA_BUF0_WIN) return 4u * PRO_LND_SUPERSEC_BYTES;
    if (va == PRO_LND_VA_BUF1_WIN) return 5u * PRO_LND_SUPERSEC_BYTES;
    return 0u;
}

#if defined(__arm__)
static int32_t lnd_stock_map(uint32_t va, uint64_t pa, uint32_t size, uint32_t attrs) {
    typedef int32_t (*map_fn)(uint32_t, uint64_t, uint32_t, uint32_t, uint32_t);
    return ((map_fn)(uintptr_t)PRO_ADDR_STOCK_LPAE_MAP)(va, pa, size, attrs, 1u);
}

/* 0x000589AC loads the L1 base from 0x5B624. 0x00058724..9C stores
 * 16 identical L1 words per supersection, with PA[35:32] in bits 23:20.
 * Check live ownership before use, including before releasing a window. */
static uint32_t lnd_window_mismatch(uint32_t va, uint64_t pa, uint32_t size, uint32_t mapped,
                                    ProGndWindowTrace *trace) {
    uint32_t table = *(volatile const uint32_t *)(uintptr_t)0x0005B624u;
    if (table != 0x00120000u) {
        trace->expected = 0x00120000u;
        trace->observed = table;
        return trace->mismatch = UINT32_MAX;
    }
    volatile const uint32_t *l1 = (volatile const uint32_t *)(uintptr_t)0x00120000u;
    for (uint32_t i = 0u; i < size; i += PRO_LND_SUPERSEC_BYTES) {
        uint64_t addr = pa + i;
        uint32_t word = mapped ? (((uint32_t)addr & ~PRO_LND_SUPERSEC_MASK) |
                                  ((uint32_t)(addr >> 32) << 20) | 0x00056C16u) : 0u;
        for (uint32_t j = 0u; j < 16u; j++) {
            uint32_t entry = l1[((va + i) >> 20) + j];
            if (entry != word) {
                trace->expected = word;
                trace->observed = entry;
                return trace->mismatch = (i >> 20) + j + 1u;
            }
        }
    }
    return 0u;
}

/* Only the non-reentrant GND path owns these mappings. */
static uint64_t lnd_mapped_pa[3];
static uint32_t lnd_mapped_len[3];
static uint32_t lnd_map_index(uint32_t va) {
    return va == PRO_LND_VA_SRC_WIN ? 0u : va == PRO_LND_VA_BUF0_WIN ? 1u : 2u;
}

static uint32_t lnd_map_span(uint32_t offset, uint32_t size) {
    return (offset + size + PRO_LND_SUPERSEC_MASK) & ~PRO_LND_SUPERSEC_MASK;
}

static uint32_t lnd_owns_window(uint32_t base, uint32_t slot, uint32_t len) {
    return lnd_mapped_pa[slot] && len == lnd_mapped_len[slot] &&
           !lnd_window_mismatch(base, lnd_mapped_pa[slot], len, 1u,
                                &g_pro_gnd_map_trace.windows[slot]);
}
#endif

static void lnd_default_unmap_va(void *va, uint32_t size, void *user) {
    (void)user;
#if defined(__arm__)
    uint32_t base = (uint32_t)(uintptr_t)va & ~PRO_LND_SUPERSEC_MASK;
    uint32_t capacity = lnd_window_size(base);
    uint32_t offset = (uint32_t)(uintptr_t)va & PRO_LND_SUPERSEC_MASK;
    if (!size || size > capacity || offset > capacity - size) return;
    uint32_t len = lnd_map_span(offset, size);
    uint32_t slot = lnd_map_index(base);
    ProGndWindowTrace *trace = &g_pro_gnd_map_trace.windows[slot];
    if (len != lnd_mapped_len[slot]) {
        trace->release = PRO_GND_NOT_OWNED;
        return;
    }
    if (!lnd_owns_window(base, slot, len)) {
        trace->release = PRO_GND_NOT_OWNED;
    } else {
        trace->release_rc = lnd_stock_map(base, lnd_mapped_pa[slot], len, 0u);
        if (trace->release_rc) trace->release = PRO_GND_RELEASE_ERROR;
        else if (lnd_window_mismatch(base, 0u, len, 0u, trace)) trace->release = PRO_GND_NOT_CLEARED;
        else trace->release = PRO_GND_RELEASED;
        if (trace->release != PRO_GND_RELEASED) g_pro_lnd_dgo_state.last_map_fail++;
    }
    lnd_mapped_pa[slot] = 0u;
    lnd_mapped_len[slot] = 0u;
#else
    (void)va;
    (void)size;
#endif
}

static void *lnd_default_map_pa(uint32_t va, uint32_t lo, uint32_t hi,
                                 uint32_t size, void *user) {
    (void)user;
#if defined(__arm__)
    uint32_t capacity = lnd_window_size(va);
    uint32_t offset = lo & PRO_LND_SUPERSEC_MASK;
    if (!capacity) return (void *)0;
    uint32_t slot = lnd_map_index(va);
    ProGndWindowTrace *trace = &g_pro_gnd_map_trace.windows[slot];
    if (!size || size > capacity || offset > capacity - size) {
        trace->status = PRO_GND_BAD_RANGE;
        return (void *)0;
    }
    /* 0x00058A40..58 requires both VA and size aligned to 16 MiB.
     * Stock 0x000587B0..B4 carries into the high PA word. */
    uint32_t len = lnd_map_span(offset, size);
    uint64_t pa = ((uint64_t)hi << 32) | (lo & ~PRO_LND_SUPERSEC_MASK);
    uint32_t conflict = lnd_window_mismatch(va, pa, len, 0u, trace);
    if (conflict) {
        trace->status = conflict == UINT32_MAX ? PRO_GND_WRONG_TABLE : PRO_GND_BUSY;
        return (void *)0;
    }
    trace->stock_len = len;
    trace->map_rc = lnd_stock_map(va, pa, len, 3u);
    if (trace->map_rc) {
        trace->status = PRO_GND_STOCK_ERROR;
        return (void *)0;
    }
    if (lnd_window_mismatch(va, pa, len, 1u, trace)) {
        trace->status = PRO_GND_POST_MISMATCH;
        return (void *)0;
    }
    lnd_mapped_pa[slot] = pa;
    lnd_mapped_len[slot] = len;
    trace->status = PRO_GND_MAPPED;
    return (void *)(uintptr_t)(va + offset);
#else
    (void)va; (void)lo; (void)hi; (void)size;
    return (void *)0;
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

/* =========================================================================
 * Lifecycle & Configuration API
 * ========================================================================= */

/* Only the owner of busy may call a provider, use its scratch buffer or
 * replace it. Cancellation is nonblocking, including from inside a callback.
 * Pending work is consumed before ownership is relinquished. */
enum { LND_OWNER = 1u, LND_STOP = 2u, LND_REPLACE = 4u, LND_RESET = 8u };
enum { LND_SEQUENCE = 1u, LND_SHUTTER = 2u, LND_RESERVE = 4u };
static uint32_t capabilities, pending_writer;
static ProLndDgoOps pending_ops;

/* Slot-local, like the provider. A slot change cannot resume a partial stack. */
static struct {
    uint32_t id, pitch, height, depth, clamps, hcg, exposure, reservation, last_id;
    uint32_t *scratch;
} sequence;

static uint32_t lnd_try_lock(void) {
    uint32_t expected = 0u;
    return __atomic_compare_exchange_n(&g_pro_lnd_dgo_state.busy, &expected, LND_OWNER, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

static uint32_t lnd_stopping(void) {
    return __atomic_load_n(&g_pro_lnd_dgo_state.busy, __ATOMIC_ACQUIRE) & LND_STOP;
}

static void lnd_copy_ops(ProLndDgoOps *dst, const ProLndDgoOps *src) {
    dst->map_pa = src && src->map_pa ? src->map_pa : lnd_default_map_pa;
    dst->unmap_va = src && src->unmap_va ? src->unmap_va : lnd_default_unmap_va;
    dst->clean_dcache = src && src->clean_dcache ? src->clean_dcache : lnd_default_clean_dcache;
    dst->stock_hcg_switch_sv10 = src && src->stock_hcg_switch_sv10 ?
                                 src->stock_hcg_switch_sv10 : lnd_default_hcg_switch_sv10;
    dst->user = src ? src->user : 0;
    dst->sequence_frame = src ? src->sequence_frame : 0;
    dst->shutter_mode = src ? src->shutter_mode : 0;
    dst->reserve = src ? src->reserve : 0;
    dst->release = src ? src->release : 0;
}

static void lnd_ensure_default_ops(void) {
    if (!g_lnd_dgo_ops.map_pa) lnd_copy_ops(&g_lnd_dgo_ops, 0);
}

static void lnd_stop_locked(void) {
    ProLiveNdDgoState *s = &g_pro_lnd_dgo_state;
    __atomic_store_n(&s->armed, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s->mode, PRO_LND_DGO_MODE_OFF, __ATOMIC_RELEASE);
    __atomic_store_n(&s->frames_done, 0u, __ATOMIC_RELEASE);
    s->active_hcg_phase = 0u;
    s->hcg_override = -1;
    s->target_frames = 0u;
    uint32_t id = sequence.reservation;
    sequence.reservation = sequence.id = 0u;
    sequence.scratch = 0;
    if (id && g_lnd_dgo_ops.release) g_lnd_dgo_ops.release(id, g_lnd_dgo_ops.user);
}

static void lnd_reset_locked(void) {
    ProLiveNdDgoState *s = &g_pro_lnd_dgo_state;
    /* Preserve the owner word, including commands arriving during reset. */
    lnd_zero_u32(&s->target_frames, (sizeof(*s) - 4u * sizeof(uint32_t)) / sizeof(uint32_t));
    lnd_zero_u32(&g_pro_gnd_map_trace.sequence, sizeof(g_pro_gnd_map_trace) / sizeof(uint32_t));
    lnd_zero_u32(&g_pro_live_nd_trace.sequence, sizeof(g_pro_live_nd_trace) / sizeof(uint32_t));
    s->hcg_override = -1;
    lnd_copy_ops(&g_lnd_dgo_ops, 0);
    sequence.last_id = 0;
    __atomic_store_n(&capabilities, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s->magic, PRO_LND_DGO_MAGIC, __ATOMIC_RELEASE);
}

static uint32_t lnd_unlock(void) {
    uint32_t stopped = 0;
    uint32_t *busy = &g_pro_lnd_dgo_state.busy;
    for (;;) {
        uint32_t expected = LND_OWNER;
        if (__atomic_compare_exchange_n(busy, &expected, 0u, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            return stopped;
        uint32_t work = __atomic_exchange_n(busy, LND_OWNER, __ATOMIC_ACQ_REL);
        stopped = 1u;
        lnd_stop_locked();
        if (work & LND_RESET) lnd_reset_locked();
        if (work & LND_REPLACE) {
            if (!(work & LND_RESET)) {
                lnd_copy_ops(&g_lnd_dgo_ops, &pending_ops);
                sequence.last_id = 0u;
                uint32_t caps = 0;
                if (pending_ops.sequence_frame && (!!pending_ops.reserve == !!pending_ops.release))
                    caps = LND_SEQUENCE | (pending_ops.shutter_mode ? LND_SHUTTER : 0u) |
                           (pending_ops.reserve ? LND_RESERVE : 0u);
                __atomic_store_n(&capabilities, caps, __ATOMIC_RELEASE);
            }
            __atomic_store_n(&pending_writer, 0u, __ATOMIC_RELEASE);
        }
    }
}

static void lnd_request_stop(uint32_t action) {
    uint32_t old = __atomic_fetch_or(&g_pro_lnd_dgo_state.busy,
                                     LND_OWNER | LND_STOP | action, __ATOMIC_ACQ_REL);
    if (!(old & LND_OWNER)) (void)lnd_unlock();
}

void gfx_pro_lnd_dgo_init(void) {
    lnd_request_stop(LND_RESET);
}

uint32_t gfx_pro_lnd_dgo_try_set_ops(const ProLndDgoOps *ops) {
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&pending_writer, &expected, 1u, 0,
                                      __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0u;
    lnd_copy_ops(&pending_ops, ops);
    if (__atomic_load_n(&g_pro_lnd_dgo_state.magic, __ATOMIC_ACQUIRE) != PRO_LND_DGO_MAGIC)
        gfx_pro_lnd_dgo_init();
    lnd_request_stop(LND_REPLACE);
    return 1u;
}

void gfx_pro_lnd_dgo_set_ops(const ProLndDgoOps *ops) {
    (void)gfx_pro_lnd_dgo_try_set_ops(ops);
}

uint32_t gfx_pro_lnd_dgo_has_sequence(void) {
    return (__atomic_load_n(&capabilities, __ATOMIC_ACQUIRE) & LND_SEQUENCE) != 0u;
}

static uint32_t lnd_confirmed_es(void) {
    return g_lnd_dgo_ops.shutter_mode &&
           g_lnd_dgo_ops.shutter_mode(g_lnd_dgo_ops.user) == PRO_LND_PURE_ES;
}

uint32_t gfx_pro_lnd_dgo_active_mode(void) {
    ProLiveNdDgoState *s = &g_pro_lnd_dgo_state;
    return __atomic_load_n(&s->magic, __ATOMIC_ACQUIRE) == PRO_LND_DGO_MAGIC &&
           __atomic_load_n(&s->armed, __ATOMIC_ACQUIRE) && !lnd_stopping()
        ? __atomic_load_n(&s->mode, __ATOMIC_ACQUIRE) : PRO_LND_DGO_MODE_OFF;
}

uint32_t gfx_pro_lnd_dgo_can_arm_sw_dgo(void) {
    uint32_t caps = __atomic_load_n(&capabilities, __ATOMIC_ACQUIRE);
    if (!(caps & LND_SHUTTER)) return 0u;
    if (caps & LND_RESERVE) return 1u;
    if (!lnd_try_lock()) return gfx_pro_lnd_dgo_active_mode() == PRO_LND_DGO_MODE_SW_DGO;
    uint32_t ok = lnd_confirmed_es();
    return !lnd_unlock() && ok;
}

void gfx_pro_lnd_dgo_disarm(void) {
    lnd_request_stop(0u);
}

void gfx_pro_lnd_dgo_cancel_sequence(void) {
    uint32_t mode = __atomic_load_n(&g_pro_lnd_dgo_state.mode, __ATOMIC_ACQUIRE);
    if (mode == PRO_LND_DGO_MODE_LIVE_ND || mode == PRO_LND_DGO_MODE_SW_DGO)
        gfx_pro_lnd_dgo_disarm();
}

/* Modular serial comparison accepts wrap but never an earlier or repeated burst. */
static uint32_t lnd_accept_id(uint32_t id) {
    uint32_t delta = id - sequence.last_id;
    if (!id || (sequence.last_id && (!delta || delta >= 0x80000000u))) return 0u;
    sequence.last_id = id;
    return 1u;
}

static uint32_t lnd_pitch_supported(uint32_t pitch, uint32_t width, uint32_t height, uint32_t mode) {
    if (pitch <= PRO_LND_MAX_PITCH) return 1u;
    /* The measured LSRAW input stride is 11808 samples. The 12288-sample
     * padded compressor width is not a valid input stride. */
    return (mode == PRO_LND_DGO_MODE_LIVE_GND || mode == PRO_LND_DGO_MODE_LIVE_ND) &&
           pitch == 11808u * 2u && width == pitch && height == 8754u;
}

/* A producer hands off one authenticated capture job at a time. Access to
 * the lease and ticket is serialized by the existing sequence owner. */
static struct {
    ProLiveNdLease lease;
    ProLiveNdTicket ticket;
    ProLiveNdStockProof proof;
    uint32_t id, target, accepted, required, result;
} nd;

static void lnd_nd_report(uint32_t result, uint32_t released) {
    nd.result = result;
    ProLiveNdTrace *t = &g_pro_live_nd_trace;
    uint32_t serial = __atomic_add_fetch(&t->sequence, 1u, __ATOMIC_ACQ_REL);
    t->result = result;
    t->sequence_id = nd.id;
    t->target = nd.target;
    t->accepted = nd.accepted;
    t->releases += released;
    t->pitch = nd.lease.pitch;
    t->height = nd.lease.height;
    t->scratch_words = nd.lease.scratch_words;
    t->required_words = nd.required;
    t->pa_lo = nd.ticket.pa_lo;
    t->pa_hi = nd.ticket.pa_hi;
    __atomic_store_n(&t->sequence, serial + 1u, __ATOMIC_RELEASE);
}

/* Keep this opt-in interface available in the linked ARM slots even when
 * the stock build has no verified producer to call it. */
#if defined(__arm__)
#define LND_PRODUCER_API __attribute__((retain))
#else
#define LND_PRODUCER_API
#endif

LND_PRODUCER_API uint32_t gfx_pro_live_nd_scratch_words(uint32_t pitch, uint32_t height,
                                                       uint32_t count) {
    if (height < 4u || height > PRO_LND_MAX_ROWS || !pitch || (pitch & 1u) ||
        !lnd_pitch_supported(pitch, pitch, height, PRO_LND_DGO_MODE_LIVE_ND) || !lnd_pow2_shift(count))
        return 0u;
    uint32_t samples = (pitch >> 1) * height;
    return (samples * (count == 2u ? 2u : 3u) + 3u) >> 2;
}

static void lnd_nd_release(uint32_t id, void *user) {
    const ProLiveNdProducer *p = user;
    uint32_t result = nd.result;
    if (result == PRO_ND_RESERVED || result == PRO_ND_PENDING || result == PRO_ND_ACCUMULATING)
        result = PRO_ND_CANCELLED;
    nd.ticket.job = 0;
    nd.ticket.raw = 0;
    nd.lease.scratch = 0;
    p->release(id, result, p->user);
    lnd_nd_report(result, 1u);
}

static uint32_t lnd_nd_reserve(uint32_t mode, uint32_t count, uint32_t gain, void *user) {
    const ProLiveNdProducer *p = user;
    if (mode != PRO_LND_DGO_MODE_LIVE_ND || gain) return 0u;
    lnd_zero_u32((uint32_t *)(void *)&nd, sizeof(nd) / sizeof(uint32_t));
    nd.target = count;
    ProLiveNdLease lease = {0};
    nd.id = p->reserve(count, &lease, p->user);
    if (!nd.id) {
        lnd_nd_report(PRO_ND_RESERVE_FAILED, 0u);
        return 0u;
    }
    nd.lease = lease;
    nd.required = gfx_pro_live_nd_scratch_words(nd.lease.pitch, nd.lease.height, count);
    uintptr_t scratch = (uintptr_t)nd.lease.scratch;
    if (!nd.required || !scratch || (scratch & 3u) || nd.lease.scratch_words < nd.required ||
        scratch > UINTPTR_MAX - nd.required * 4u) {
        lnd_nd_report(PRO_ND_BAD_LEASE, 0u);
        lnd_nd_release(nd.id, user);
        return 0u;
    }
    lnd_nd_report(PRO_ND_RESERVED, 0u);
    return nd.id;
}

static void lnd_nd_clean(const void *va, uint32_t size, void *user) {
    const ProLiveNdProducer *p = user;
    if (g_pro_lnd_dgo_state.mode != PRO_LND_DGO_MODE_LIVE_ND) {
        lnd_default_clean_dcache(va, size, 0);
        return;
    }
    p->clean(va, size, p->user);
}

#if defined(__arm__)
/* 0x02291610 compares the job's signed halfword at +2C and the descriptor
 * class against up to 512 pool rows. Stock also accepts wildcard tags,
 * disabled checks and arbitrary subranges. None of those is positive evidence
 * of an allocation. Scratch needs the exact base (pitch 0). Every measured
 * RAW input starts 70 whole rows into its allocation, so an input may sit at
 * a whole row of a row-organized allocation with the same pitch. */
static uint32_t lnd_nd_pool(uint32_t tag, uint32_t cls, uint64_t pa, uint32_t bytes,
                            uint32_t input_pitch) {
    if (!tag || tag > 0x7fffu || cls > 255u || !bytes) return 0u;
    uint32_t mode = *(volatile const uint8_t *)(uintptr_t)0x0399B348u;
    if ((mode >= 1u && mode <= 5u) ||
        *(volatile const uint8_t *)(uintptr_t)0x02FECD64u <= 8u) return 0u;
    volatile const uint32_t *row = (volatile const uint32_t *)(uintptr_t)0x0399FBD0u;
    for (uint32_t i = 0; i < 512u; ++i, row += 14) {
        uint32_t key = row[0] & 0xffffu;
        if (!key) return 0u;
        if (key != tag || (row[2] & 255u) != cls ||
            row[4] > (uint32_t)pa || row[5] != (uint32_t)(pa >> 32)) continue;
        uint32_t pitch = row[9], height = row[11], skip = (uint32_t)pa - row[4];
        if (skip && (!input_pitch || pitch != input_pitch || skip % pitch)) continue;
        uint64_t capacity = pitch && height ? (uint64_t)pitch * height : row[8];
        return capacity >= (uint64_t)skip + bytes && capacity <= 0x1000000000ULL - (pa - skip);
    }
    return 0u;
}

/* 0x02310E08 repeats the original PA, count, handle and extent across
 * every slot. VA is initialized separately at 0x02312CAC. The stock
 * 0x02313798 only checks PA containment. Verify the actual VA offset and
 * all 16 L1 words per touched supersection as well. Never map or unmap. */
uint32_t lnd_nd_stock_span(uint32_t va, uint64_t pa, uint32_t bytes,
                                  uint32_t handle, uint32_t mode) {
    const uint32_t start = 0x86000000u, limit = 0xDB000000u;
    volatile const uint32_t *slots = (volatile const uint32_t *)(uintptr_t)0x034E1770u;
    if (va < start || va >= limit || !bytes || bytes > limit - va ||
        pa < 0x10000000ULL || pa > 0x1000000000ULL - bytes ||
        *(volatile const uint32_t *)(uintptr_t)0x0005B624u != 0x00120000u) return 0u;
    uint32_t first = (va - start) >> 24;
    volatile const uint32_t *s = slots + first * 8u;
    uint32_t owner = s[0] & 255u;
    uint64_t base = ((uint64_t)s[5] << 32) | s[4];
    uint32_t len = s[7], count = s[6] & 0xffffu;
    if (!count || count > 85u || len != (count << 24) || bytes > len ||
        (base & PRO_LND_SUPERSEC_MASK) || base > 0x1000000000ULL - len ||
        pa < base || pa - base > len - bytes || pa - base > va - start) return 0u;
    uint32_t origin = va - (uint32_t)(pa - base);
    if ((origin & PRO_LND_SUPERSEC_MASK) || len > limit - origin) return 0u;
    uint32_t attrs;
    if (mode == 0u) {
        /* Fixed table 0x027433E0 and the measured mode-0 short descriptors. */
        if (owner || handle || origin != base ||
            !((origin == start && len == 0x3A000000u) ||
              (origin == 0xC0000000u && len == 0x1B000000u))) return 0u;
        attrs = 0x00056C12u;
    } else if (mode == 2u && handle) {
        attrs = 0x00056C16u; /* stock 0x02313480..9C requests attributes 3 */
    } else return 0u;
    uint32_t last = (va - start + bytes - 1u) >> 24;
    volatile const uint32_t *l1 = (volatile const uint32_t *)(uintptr_t)0x00120000u;
    for (uint32_t i = first; i <= last; ++i, s += 8) {
        uint32_t block = start + (i << 24);
        if ((s[0] & 255u) != owner || s[1] != handle || s[2] != block || s[4] != (uint32_t)base ||
            s[5] != (uint32_t)(base >> 32) || (s[6] & 0xffffu) != count ||
            s[7] != len) return 0u;
        uint64_t address = base + (block - origin);
        uint32_t word = (uint32_t)address | ((uint32_t)(address >> 32) << 20) | attrs;
        for (uint32_t j = 0; j < 16u; ++j)
            if (l1[(block >> 20) + j] != word) return 0u;
    }
    return 1u;
}

static uint32_t lnd_nd_uses_stock(uintptr_t va, uint32_t bytes) {
    return va < 0xDB000000u && (va >= 0x86000000u || bytes > 0x86000000u - va);
}
#endif

static uint32_t lnd_nd_stock_check(const ProLiveNdTicket *t, const ProLiveNdStockProof *p) {
#if defined(__arm__)
    uint32_t mode = *(volatile const uint8_t *)(uintptr_t)0x034E1768u;
    uint32_t bytes = nd.lease.pitch * nd.lease.height;
    uint32_t words = nd.target == 2u || nd.lease.scratch_words < (bytes >> 1)
                   ? nd.required : bytes >> 1;
    uint64_t raw = ((uint64_t)t->pa_hi << 32) | t->pa_lo;
    uint64_t scratch = ((uint64_t)p->scratch_pa_hi << 32) | p->scratch_pa_lo;
    if (p->raw_handle && p->raw_handle == p->scratch_handle) return PRO_ND_ALIASED_MAPS;
    if (raw <= scratch ? scratch - raw < bytes : raw - scratch < words * 4u)
        return PRO_ND_ALIASED_MAPS;
    if (!lnd_nd_stock_span((uintptr_t)t->raw, raw, bytes, p->raw_handle, mode) ||
        !lnd_nd_pool(p->job_tag, p->descriptor_class, raw, bytes, nd.lease.pitch)) return PRO_ND_BAD_RAW_MAP;
    if (!lnd_nd_stock_span((uintptr_t)nd.lease.scratch, scratch, words * 4u,
                           p->scratch_handle, mode) ||
        !lnd_nd_pool(p->scratch_tag, p->scratch_class, scratch, words * 4u, 0u))
        return PRO_ND_BAD_SCRATCH_MAP;
    if (*(volatile const uint8_t *)(uintptr_t)0x034E1768u != mode) return PRO_ND_BAD_RAW_MAP;
    return 0u;
#else
    (void)t;
    (void)p;
    return PRO_ND_BAD_RAW_MAP; /* No stock memory on a host build. */
#endif
}

static uint32_t lnd_nd_frame(const void *job, const ProRawBufDesc *d, uint32_t mode,
                             ProLndFrame *f, void *user) {
    (void)user;
    ProLiveNdTicket *t = &nd.ticket;
    if (mode != PRO_LND_DGO_MODE_LIVE_ND || !t->job || job != t->job ||
        (uintptr_t)d != (uintptr_t)job + 0x38u ||
        d->pa_lo != t->pa_lo || d->pa_hi != t->pa_hi ||
        d->pitch != nd.lease.pitch || d->height != nd.lease.height) {
        lnd_nd_report(PRO_ND_BAD_TICKET, 0u);
        return 0u;
    }
    if (nd.proof.job_tag) {
        /* Stock leaves the CPU address zero on every measured job. The span
         * check below then binds the producer's view to this descriptor's PA. */
        const uint8_t *j = job;
        uint32_t tag = j[0x2c] | ((uint32_t)j[0x2d] << 8);
        uint32_t error = tag != nd.proof.job_tag || (d->meta0 & 255u) != nd.proof.descriptor_class ||
                         (d->meta1 && d->meta1 != (uintptr_t)t->raw)
                       ? PRO_ND_BAD_STOCK_JOB : lnd_nd_stock_check(t, &nd.proof);
        if (error) {
            lnd_nd_report(error, 0u);
            return 0u;
        }
    }
    f->raw = t->raw;
    f->raw_samples = t->raw_samples;
    f->scratch = nd.lease.scratch;
    f->scratch_words = nd.lease.scratch_words;
    f->sequence_id = t->sequence_id;
    f->index = t->index;
    f->count = t->count;
    f->exposure_id = t->exposure_id;
    f->hcg = t->hcg;
    f->gain_q8 = t->gain_q8;
    t->job = 0;
    t->raw = 0;
    return 1u;
}

LND_PRODUCER_API uint32_t gfx_pro_live_nd_bind(const ProLiveNdProducer *p) {
    if (!p || !p->reserve || !p->release || !p->clean) return 0u;
    ProLndDgoOps ops = { .sequence_frame = lnd_nd_frame, .user = (void *)p,
        .reserve = lnd_nd_reserve, .release = lnd_nd_release, .clean_dcache = lnd_nd_clean };
    return gfx_pro_lnd_dgo_try_set_ops(&ops);
}

static uint32_t lnd_nd_publish(const ProLiveNdTicket *t, const ProLiveNdStockProof *p) {
    if (!lnd_try_lock()) return 0u;
    if (g_lnd_dgo_ops.sequence_frame != lnd_nd_frame ||
        gfx_pro_lnd_dgo_active_mode() != PRO_LND_DGO_MODE_LIVE_ND) {
        lnd_unlock();
        return 0u;
    }
    uint32_t error = PRO_ND_BAD_TICKET;
    if (!t || !t->job || nd.ticket.job || t->sequence_id != nd.id ||
        t->index != nd.accepted || t->count != nd.target || t->is_16b > 1u ||
        (nd.accepted && !!p != !!nd.proof.job_tag)) goto reject;
    nd.ticket = *t;
#if defined(__arm__)
    /* A stock VA always needs its extra evidence, including the first job. */
    if (!p) {
        uint32_t bytes = nd.lease.pitch * nd.lease.height;
        uint32_t words = nd.target == 2u || nd.lease.scratch_words < (bytes >> 1)
                       ? nd.required : bytes >> 1;
        if (lnd_nd_uses_stock((uintptr_t)t->raw, bytes) ||
            lnd_nd_uses_stock((uintptr_t)nd.lease.scratch, words * 4u)) goto reject;
    }
#endif
    if (p) {
        if (nd.accepted && (p->scratch_tag != nd.proof.scratch_tag ||
            p->scratch_class != nd.proof.scratch_class || p->scratch_handle != nd.proof.scratch_handle ||
            p->scratch_pa_lo != nd.proof.scratch_pa_lo || p->scratch_pa_hi != nd.proof.scratch_pa_hi)) {
            error = PRO_ND_BAD_SCRATCH_MAP;
            goto reject;
        }
        nd.proof = *p;
        error = lnd_nd_stock_check(&nd.ticket, &nd.proof);
        if (error) goto reject;
    }
    lnd_nd_report(PRO_ND_PENDING, 0u);
    return !lnd_unlock();
reject:
    lnd_nd_report(error, 0u);
    lnd_stop_locked();
    lnd_unlock();
    return 0u;
}

LND_PRODUCER_API uint32_t gfx_pro_live_nd_publish(const ProLiveNdTicket *t) {
    return lnd_nd_publish(t, 0);
}

LND_PRODUCER_API uint32_t gfx_pro_live_nd_publish_stock(const ProLiveNdTicket *t,
                                                       const ProLiveNdStockProof *p) {
    return lnd_nd_publish(p ? t : 0, p);
}

static uint32_t lnd_arm(uint32_t mode, uint32_t target, uint32_t gain, uint32_t ob) {
    ProLiveNdDgoState *s = &g_pro_lnd_dgo_state;
    if (!target || !lnd_try_lock()) return 0u;
    if (__atomic_load_n(&s->magic, __ATOMIC_ACQUIRE) != PRO_LND_DGO_MAGIC) lnd_reset_locked();
    if ((mode != PRO_LND_DGO_MODE_LIVE_GND && !gfx_pro_lnd_dgo_has_sequence()) ||
        (mode == PRO_LND_DGO_MODE_SW_DGO && !g_lnd_dgo_ops.shutter_mode)) {
        if (mode == PRO_LND_DGO_MODE_LIVE_ND) {
            lnd_zero_u32((uint32_t *)(void *)&nd, sizeof(nd) / sizeof(uint32_t));
            nd.target = target;
            lnd_nd_report(PRO_ND_NO_PRODUCER, 0u);
        }
        lnd_unlock();
        return 0u;
    }
    lnd_stop_locked();
    /* Make cancellation possible while reserve() is still scheduling the burst.
     * Keep armed clear until both reservation and shutter checks succeed. */
    __atomic_store_n(&s->mode, mode, __ATOMIC_RELEASE);
    if (mode != PRO_LND_DGO_MODE_LIVE_GND && g_lnd_dgo_ops.reserve && !lnd_stopping()) {
        sequence.reservation = g_lnd_dgo_ops.reserve(mode, target, gain, g_lnd_dgo_ops.user);
        if (!lnd_accept_id(sequence.reservation)) goto abort;
    }
    if (lnd_stopping() || (mode == PRO_LND_DGO_MODE_SW_DGO && !lnd_confirmed_es())) goto abort;
    sequence.clamps = __atomic_load_n(&s->hcg_clamped, __ATOMIC_ACQUIRE);
    s->target_frames = target;
    s->ev_gain_q8 = gain;
    s->ob_level = ob;
    __atomic_store_n(&s->armed, 1u, __ATOMIC_RELEASE);
    return lnd_unlock() ? 0u : target;
abort:
    lnd_stop_locked();
    lnd_unlock();
    return 0u;
}

uint32_t gfx_pro_lnd_dgo_arm_live_nd(uint32_t target) {
    return lnd_arm(PRO_LND_DGO_MODE_LIVE_ND, lnd_pow2_shift(target) ? target : 0u, 0u, 0u);
}

uint32_t gfx_pro_lnd_dgo_arm_sw_dgo(uint32_t gain, uint32_t ob) {
    uint32_t valid = gain > 256u && gain <= 4096u && ob < PRO_IMX461_SAT_14B;
    return lnd_arm(PRO_LND_DGO_MODE_SW_DGO, valid ? 2u : 0u, gain, ob) != 0u;
}

uint32_t gfx_pro_lnd_dgo_arm_live_gnd(uint32_t opt) {
    if (!opt) gfx_pro_lnd_dgo_disarm();
    return lnd_arm(PRO_LND_DGO_MODE_LIVE_GND, opt <= PRO_LIVE_GND_8_HARD ? opt : 0u, 0u, 0u);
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
    /* Cubic Hermite smoothstep, 32-bit sums only. t is 0..4095, about one step per row of the soft
     * filters, so the largest step between two rows is 0.0017 stops with GND8. The product is largest
     * at t = 4095, 1024 below 2^32: round after the shift, not before it. */
    uint32_t t = ((row_y - y_lo) << 12) / band;
    uint32_t s_q15 = (((((t * t) >> 4) * (12288u - 2u * t)) >> 16) + 1u) >> 1;
    return min_gain_q15 + (((32768u - min_gain_q15) * s_q15 + 16384u) >> 15);
}

static uint32_t lnd_gnd_rows(uint16_t *raw16, uint32_t width,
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
        uint32_t advance = run;
        uint32_t active = width > cur_col ? width - cur_col : 0u;
        if (run > active) run = active;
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
        pos += advance;
        cur_col = 0u;
        cur_row++;
    }
    return atten_samples;
}

uint32_t pro_live_gnd_apply_raw16(uint16_t *raw16, uint32_t start_sample, uint32_t chunk_samples,
                                  uint32_t row_samples, uint32_t total_h, uint32_t ob_level,
                                  uint32_t sat_max, uint32_t gnd_opt) {
    return lnd_gnd_rows(raw16, row_samples, start_sample, chunk_samples, row_samples,
                        total_h, ob_level, sat_max, gnd_opt);
}

/* ARMv7 has packed halfword extension/add instructions even without NEON.
 * Only enter the multiword loop on a word boundary. The scalar tail also
 * covers the legal halfword-aligned input case and host reference build. */
uint32_t pro_lnd_accum_raw16(const uint16_t *src, uint32_t *sum,
                             uint32_t n, uint32_t first) {
    if (!src || !sum || !n) return 0u;
    uint32_t remaining = n;
#if defined(__arm__) && !defined(__ARMEB__)
    if (!((uintptr_t)src & 3u) && n >= 4u) {
        uint32_t blocks = n >> 2;
        if (first) {
            __asm__ volatile(
                "1: ldmia %0!, {r2,r3}\n"
                "uxth r4,r2\n lsr r5,r2,#16\n"
                "uxth r6,r3\n lsr r7,r3,#16\n"
                "stmia %1!, {r4-r7}\n"
                "subs %2,%2,#1\n bne 1b"
                : "+&r"(src), "+&r"(sum), "+&r"(blocks)
                : : "r2","r3","r4","r5","r6","r7","cc","memory");
        } else {
            __asm__ volatile(
                "1: ldmia %0!, {r2,r3}\n ldmia %1, {r4-r7}\n"
                "uxtah r4,r4,r2\n add r5,r5,r2,lsr #16\n"
                "uxtah r6,r6,r3\n add r7,r7,r3,lsr #16\n"
                "stmia %1!, {r4-r7}\n"
                "subs %2,%2,#1\n bne 1b"
                : "+&r"(src), "+&r"(sum), "+&r"(blocks)
                : : "r2","r3","r4","r5","r6","r7","cc","memory");
        }
        remaining &= 3u;
    }
#endif
    if (first) {
        for (uint32_t i=0; i<remaining; ++i) sum[i] = src[i];
    } else {
        for (uint32_t i=0; i<remaining; ++i) sum[i] += src[i];
    }
    return n;
}

void lnd_finish(uint16_t *raw, const uint32_t *sum, uint32_t n, uint32_t shift) {
    const uint32_t half = 1u << (shift - 1u);
#if defined(__arm__) && !defined(__ARMEB__)
    if (!((uintptr_t)raw & 3u) && n >= 4u) {
        uint32_t blocks = n >> 2;
        __asm__ volatile(
            "1: ldmia %0, {r2,r3}\n ldmia %1!, {r4-r7}\n"
            "uxtah r4,r4,r2\n add r5,r5,r2,lsr #16\n"
            "uxtah r6,r6,r3\n add r7,r7,r3,lsr #16\n"
            "add r4,r4,%3\n add r5,r5,%3\n add r6,r6,%3\n add r7,r7,%3\n"
            "lsr r4,r4,%4\n lsr r5,r5,%4\n lsr r6,r6,%4\n lsr r7,r7,%4\n"
            "orr r2,r4,r5,lsl #16\n orr r3,r6,r7,lsl #16\n"
            "stmia %0!, {r2,r3}\n subs %2,%2,#1\n bne 1b"
            : "+&r"(raw), "+&r"(sum), "+&r"(blocks)
            : "r"(half), "r"(shift) : "r2","r3","r4","r5","r6","r7","cc","memory");
        n &= 3u;
    }
#endif
    for (uint32_t i=0; i<n; ++i) raw[i] = (uint16_t)((sum[i] + raw[i] + half) >> shift);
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

/* Exact symmetric rounding, including samples below optical black. */
static inline uint32_t dgo_normalize(uint32_t h, uint32_t ob, uint32_t gain) {
    if (gain == 1024u) return (h + 3u*ob + 2u - (h < ob)) >> 2;
    uint32_t mag = h >= ob ? h - ob : ob - h;
    uint32_t scaled = (mag * 256u + gain/2u) / gain;
    return h >= ob ? ob + scaled : ob - scaled;
}

/* Estimate the minimum-variance linear combination for the shadow band.
 * On a static scene the same-color differences a and b contain a common
 * gradient. Subtracting their covariance removes that gradient in expectation.
 * The weight of L is E[b(b-a)]/E[(a-b)^2]. Reject movement, strong edges
 * and the clipping transition. Sample at most 2048 pairs across the frame. */
uint32_t pro_dgo_shadow_weight(const uint16_t *low, const uint16_t *high,
                               uint32_t pitch, const ProSwDgoParams *p) {
    if (!low || !high || !p || pitch < 4u || p->num_samples < 4096u ||
        p->num_samples % pitch || p->ev_gain_q8 <= 256u || p->ev_gain_q8 > 4096u ||
        p->sat_max <= p->ob_level) return 0;
    const uint32_t ob=p->ob_level, gain=p->ev_gain_q8, span=p->sat_max-ob;
    /* Manual knees have no guaranteed sampling region. Use their specified
     * mixing parameters without introducing an inferred weight. */
    if (p->knee_lo || p->knee_hi) return p->lcg_weight_q8;
    const uint32_t limit = ob + span/2u;
    const int32_t tolerance = (int32_t)((span+127u)>>7);
    uint32_t step = ((p->num_samples - 1u) / 2048u + 1u) | 1u;
    int32_t cross = 0;
    uint32_t variance = 0, used = 0;
    for (uint32_t k=0; k<2048u && k <= (p->num_samples-3u)/step; ++k) {
        uint32_t i=k*step;
        if (i % pitch >= pitch-2u || high[i] >= limit || high[i+2] >= limit) continue;
        int32_t h0 = (int32_t)dgo_normalize(high[i],ob,gain);
        int32_t h1 = (int32_t)dgo_normalize(high[i+2],ob,gain);
        int32_t a = (int32_t)low[i] - low[i+2], b = h0-h1;
        if ((int32_t)low[i]-h0 > tolerance || h0-low[i] > tolerance ||
            (int32_t)low[i+2]-h1 > tolerance || h1-low[i+2] > tolerance ||
            a < -256 || a > 256 || b < -256 || b > 256) continue;
        /* Worst case 2048 * 512^2 fits signed 32 bits. */
        cross += b*(b-a);
        variance += (uint32_t)((b-a)*(b-a));
        used++;
    }
    if (used < 256 || variance < used || cross <= 0) return 0;
    /* Quantize to eighths with a deadband for read-noise dominated HCG.
     * Compare against fractions without a 64-bit divide. */
    uint32_t score = (uint32_t)cross;
    if (score >= variance) return 256;
    if (score <= variance/12u) return 0;
    uint32_t unit = (variance+4u)/8u;
    return 32u*((score+unit/2u)/unit);
}

static inline __attribute__((always_inline))
uint32_t dgo_merge(const uint16_t *low, const uint16_t *high, uint16_t *out,
                   uint32_t n, uint32_t ob, uint32_t sat, uint32_t gain,
                   uint32_t lo, uint32_t hi, uint32_t weight) {
    uint32_t highlights=0;
    const uint32_t tolerance = (sat-ob+127u)>>7;
    const uint32_t width = hi-lo;
    for (uint32_t i=0; i<n; ++i) {
        uint32_t l = low[i], h = high[i];
        if (l > sat) l = sat;
        if (h >= ob+hi) {
            out[i]=(uint16_t)l;
            ++highlights;
            continue;
        }
        uint32_t v = dgo_normalize(h,ob,gain);
        /* Single unsigned range check covers both sides of the motion veto. */
        if (v-l+tolerance > 2u*tolerance) {
            out[i]=(uint16_t)l;
            continue;
        }
        /* The unsigned product may wrap when l < v. Adding it modulo
         * 2^32 to v*256 recovers the nonnegative weighted sum exactly. */
        if (weight) v = ((v << 8) + (l-v)*weight + 128u) >> 8;
        if (h > ob+lo) {
            uint32_t w = h-ob-lo;
            v = (v*(width-w) + l*w + width/2u)/width;
            ++highlights;
        }
        out[i]=(uint16_t)v;
    }
    return highlights;
}

/* Keep nonstandard gains and user-defined knees out of the hot loops. */
static __attribute__((noinline)) uint32_t dgo_custom(const uint16_t *l, const uint16_t *h,
                                           uint16_t *out, const ProSwDgoParams *p) {
    uint32_t lo=p->knee_lo, hi=p->knee_hi, span=p->sat_max-p->ob_level;
    if (!lo || lo>=hi || hi>span) {
        lo=span*3u/4u;
        hi=span*15u/16u;
    }
    if (!p->lcg_weight_q8)
        return dgo_merge(l,h,out,p->num_samples,p->ob_level,p->sat_max,p->ev_gain_q8,lo,hi,0);
    return dgo_merge(l,h,out,p->num_samples,p->ob_level,p->sat_max,p->ev_gain_q8,
                     lo,hi,p->lcg_weight_q8);
}

/* Keep the weighted version out of the common unweighted loop. This also
 * avoids spills to the stack in the Cortex-A7 inner loop. */
static __attribute__((noinline)) uint32_t dgo_average(const uint16_t *l, const uint16_t *h,
                                                uint16_t *out, uint32_t n, uint32_t ob) {
    if (ob == 1024u) return dgo_merge(l,h,out,n,1024,16383,1024,11519,14399,128);
    return dgo_merge(l,h,out,n,4096,65535,1024,46079,57599,128);
}

static __attribute__((noinline)) uint32_t dgo_weighted(const uint16_t *l, const uint16_t *h,
                                                       uint16_t *out, const ProSwDgoParams *p) {
    if (p->ob_level == 1024u)
        return dgo_merge(l,h,out,p->num_samples,1024,16383,1024,11519,14399,p->lcg_weight_q8);
    return dgo_merge(l,h,out,p->num_samples,4096,65535,1024,46079,57599,p->lcg_weight_q8);
}

uint32_t pro_dgo_fuse_bayer16(const uint16_t *low, const uint16_t *high,
                              uint16_t *out, const ProSwDgoParams *p) {
    if (!low || !high || !out || !p || !p->num_samples) return 0;
    uint32_t ob=p->ob_level, sat=p->sat_max, gain=p->ev_gain_q8, n=p->num_samples;
    uint32_t weight=p->lcg_weight_q8;
    if (gain <= 256u || gain > 4096u || sat <= ob+1u || weight > 256u) {
        lnd_copy_raw16(out,low,n);
        return 0;
    }

    /* Specialize the two common profiles. Constant knees let the compiler
     * replace per-pixel divisions by exact multiply/shift sequences. */
    if (gain == 1024u && !p->knee_lo && !p->knee_hi) {
        if (weight && weight != 128u &&
            ((ob==1024u && sat==16383u) || (ob==4096u && sat==65535u)))
            return dgo_weighted(low,high,out,p);
        if (ob==1024u && sat==16383u) {
            if (weight) return dgo_average(low,high,out,n,ob);
            return dgo_merge(low,high,out,n,1024,16383,1024,11519,14399,0);
        }
        if (ob==4096u && sat==65535u) {
            if (weight) return dgo_average(low,high,out,n,ob);
            return dgo_merge(low,high,out,n,4096,65535,1024,46079,57599,0);
        }
    }
    return dgo_custom(low,high,out,p);
}

/* =========================================================================
 * Hook Dispatcher 1: imx461_should_use_hcg (0x024F6964)
 * ========================================================================= */

uint32_t gfx_pro_hook_imx461_hcg(int32_t gain_sv_x10,
                                 uint32_t flag1,
                                 uint32_t flag2,
                                 uint32_t *out_override) {
    if (!out_override) return 0u;
    /* An HCG decision precedes capture and carries no job identity. Only
     * explicit manual settings belong here. A sequence producer must set
     * and verify the two gains itself, never alternate on compressor calls. */
    uint32_t menu_dg = gfx_pro_native_menus_get_dual_gain();
    if (menu_dg != PRO_DUAL_GAIN_FORCE_LCG && menu_dg != PRO_DUAL_GAIN_FORCE_HCG) return 0u;

    /* A callback during reservation or release cannot override producer gain.
     * If manual gain unexpectedly becomes live mid-pair, abort and leave
     * this exposure to stock rather than forcing gain on a stale request. */
    if (!lnd_try_lock()) return 0u;
    if (gfx_pro_lnd_dgo_active_mode() == PRO_LND_DGO_MODE_SW_DGO) {
        lnd_stop_locked();
        lnd_unlock();
        return 0u;
    }

    /* Compute IMX461 safe ISO window relative to camera's calibrated EEPROM switch point */
    uint32_t use_pair = (flag1 == 1u || flag2 == 1u) ? 1u : 0u;
    lnd_ensure_default_ops();
    int32_t t_sv10 = g_lnd_dgo_ops.stock_hcg_switch_sv10(use_pair, g_lnd_dgo_ops.user);
    int32_t min_hcg_sv10 = t_sv10 - PRO_HCG_SV10_MIN_BELOW_T;
    int32_t max_lcg_sv10 = t_sv10 + PRO_HCG_SV10_MAX_ABOVE_T;

    uint32_t want_hcg = menu_dg == PRO_DUAL_GAIN_FORCE_HCG;

    /* Safety guards: never force HCG below floor (overexposure) or LCG above ceiling (noise) */
    if (want_hcg != 0u && gain_sv_x10 < min_hcg_sv10) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.hcg_clamped, 1u, __ATOMIC_RELAXED);
        lnd_unlock();
        return 0u;
    }
    if (want_hcg == 0u && gain_sv_x10 > max_lcg_sv10) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.hcg_clamped, 1u, __ATOMIC_RELAXED);
        lnd_unlock();
        return 0u;
    }

    *out_override = want_hcg;
    if (want_hcg != 0u) {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.hcg_forced_hcg, 1u, __ATOMIC_RELAXED);
    } else {
        __atomic_add_fetch(&g_pro_lnd_dgo_state.hcg_forced_lcg, 1u, __ATOMIC_RELAXED);
    }
    return !lnd_unlock();
}

/* =========================================================================
 * Stock LSRAW call site. Preserve every invocation, even intermediate shots.
 * ========================================================================= */

static const uint32_t lnd_windows[3] = {
    PRO_LND_VA_SRC_WIN, PRO_LND_VA_BUF0_WIN, PRO_LND_VA_BUF1_WIN
};

/* A busy supersection need not prevent the entire shot. Only use the
 * consecutive free prefix of each approved window. Plan the whole range
 * before asking stock for anything, then recheck inside each map call. */
static uint32_t lnd_plan_windows(uint64_t pa, uint32_t left, uint32_t sizes[3]) {
    for (uint32_t i = 0u; i < 3u && left; i++) {
        ProGndWindowTrace *w = &g_pro_gnd_map_trace.windows[i];
        uint32_t offset = (uint32_t)pa & PRO_LND_SUPERSEC_MASK;
        uint32_t capacity = lnd_window_size(lnd_windows[i]) - offset;
        uint32_t len = left < capacity ? left : capacity;
        w->requested = len;
#if defined(__arm__)
        if (g_lnd_dgo_ops.map_pa == lnd_default_map_pa) {
            uint32_t conflict = lnd_window_mismatch(lnd_windows[i], 0u,
                                                    lnd_map_span(offset, len), 0u, w);
            if (conflict == UINT32_MAX) {
                w->status = PRO_GND_WRONG_TABLE;
                return 0u;
            }
            if (conflict) {
                w->blocked = conflict;
                uint32_t prefix = ((conflict - 1u) / 16u) * PRO_LND_SUPERSEC_BYTES;
                len = prefix ? prefix - offset : 0u;
            }
        }
#endif
        w->status = len ? PRO_GND_PLANNED : PRO_GND_BUSY;
        w->planned = sizes[i] = len;
        left -= len;
        pa += len;
    }
    return !left;
}

static uint32_t lnd_gnd(const ProRawBufDesc *d, uint32_t ob, uint32_t sat) {
    ProLiveNdDgoState *s = &g_pro_lnd_dgo_state;
    uint32_t opt = s->target_frames;
    if (!opt || opt > PRO_LIVE_GND_8_HARD) return 0u;

    /* Map every affected row before the first write. A late mapping failure
     * must not leave a half-filtered RAW for stock to compress. */
    uint32_t rows = d->height;
    while (rows && pro_live_gnd_gain_q15_for_row(rows - 1u, d->height, opt) == 32768u) rows--;
    uint32_t required = rows * d->pitch;
    uint64_t pa = ((uint64_t)d->pa_hi << 32) | d->pa_lo;
    ProGndMapTrace *trace = &g_pro_gnd_map_trace;
    uint32_t serial = __atomic_add_fetch(&trace->sequence, 1u, __ATOMIC_ACQ_REL);
    lnd_zero_u32(&trace->option, sizeof(*trace) / sizeof(uint32_t) - 1u);
    trace->option = opt;
    trace->pa_lo = d->pa_lo;
    trace->pa_hi = d->pa_hi;
    trace->pitch = d->pitch;
    trace->width_bytes = d->width_bytes;
    trace->height = d->height;
    trace->rows = rows;
    trace->required = required;

    void *maps[3] = {0};
    uint32_t sizes[3] = {0};
    uint32_t ready = lnd_plan_windows(pa, required, sizes);
    for (uint32_t i = 0u; ready && i < 3u; i++) {
        if (!sizes[i]) continue;
        maps[i] = g_lnd_dgo_ops.map_pa(lnd_windows[i], (uint32_t)pa, (uint32_t)(pa >> 32),
                                       sizes[i], g_lnd_dgo_ops.user);
        if (!maps[i]) {
            if (trace->windows[i].status == PRO_GND_PLANNED)
                trace->windows[i].status = PRO_GND_PROVIDER_ERROR;
            ready = 0u;
        } else trace->windows[i].status = PRO_GND_MAPPED;
        pa += sizes[i];
    }
#if defined(__arm__)
    /* Stock releases its lock between requests. Verify earlier mappings
     * again before touching any RAW bytes. Never tear down foreign entries. */
    if (ready && g_lnd_dgo_ops.map_pa == lnd_default_map_pa) {
        for (uint32_t i = 0u; i < 3u; i++) {
            if (!maps[i]) continue;
            uint32_t offset = (uint32_t)(uintptr_t)maps[i] & PRO_LND_SUPERSEC_MASK;
            if (!lnd_owns_window(lnd_windows[i], i, lnd_map_span(offset, sizes[i]))) {
                trace->windows[i].status = PRO_GND_LOST;
                ready = 0u;
            }
        }
    }
#endif
    uint32_t ok = ready && gfx_pro_lnd_dgo_active_mode() == PRO_LND_DGO_MODE_LIVE_GND;
    if (!ready) s->last_map_fail++;
    if (ok) {
        uint32_t offset = 0u, total = 0u;
        for (uint32_t i = 0u; i < 3u; i++) {
            if (!maps[i]) continue;
            lnd_inv_dma_src_dcache(maps[i], sizes[i]);
            uint32_t samples = sizes[i] >> 1;
            total += lnd_gnd_rows(maps[i], d->width_bytes >> 1, offset, samples, d->pitch >> 1,
                                              d->height, ob, sat, opt);
            g_lnd_dgo_ops.clean_dcache(maps[i], sizes[i], g_lnd_dgo_ops.user);
            offset += samples;
        }
        s->last_hl_recov = total;
        s->last_resolve_cnt++;
    }
    for (uint32_t i = 3u; i > 0u; i--) {
        if (!maps[i - 1u]) continue;
        g_lnd_dgo_ops.unmap_va(maps[i - 1u], sizes[i - 1u], g_lnd_dgo_ops.user);
        if (g_lnd_dgo_ops.unmap_va != lnd_default_unmap_va)
            trace->windows[i - 1u].release = PRO_GND_PROVIDER_RELEASE;
    }
    trace->result = ok ? PRO_GND_MAP_APPLIED : ready ? PRO_GND_MAP_CANCELLED : PRO_GND_MAP_BYPASS;
    __atomic_store_n(&trace->sequence, serial + 1u, __ATOMIC_RELEASE);
    return ok;
}

/* Keep the low 16 bits and a separate carry plane. Only ND2 can omit
 * carries entirely. The largest stored sum is 63 * 65535 (< 2^22).
 * Resolve in-place only on the last job, rounding the full sum once. */
static void lnd_compact(const ProLndFrame *f, uint32_t n) {
    typedef uint16_t LndHalf __attribute__((may_alias));
    LndHalf *low = (LndHalf *)(void *)f->scratch;
    uint8_t *high = (uint8_t *)(void *)f->scratch + 2u * n;
    uint16_t *raw = f->raw;
#if defined(__arm__) && !defined(__ARMEB__)
    /* Aligned groups of four. UADD16 leaves two independent carry flags
     * in GE. SEL materializes them at bits 8 and 16. Shifting right, then
     * left, by 8 places the four carries at bits 0,8,16,24. Each carry
     * byte stays below 64 so packed addition cannot affect its neighbor. */
    if (n >= 4u && !(n & 1u) && !((uintptr_t)raw & 3u) && f->index + 1u < f->count) {
        uint32_t blocks = n >> 2;
        if (!f->index) {
            __asm__ volatile(
                "1: ldmia %0!, {r2,r3}\n stmia %1!, {r2,r3}\n"
                "cmp %4,#2\n strne %5,[%2],#4\n"
                "subs %3,%3,#1\n bne 1b"
                : "+&r"(raw), "+&r"(low), "+&r"(high), "+&r"(blocks)
                : "r"(f->count), "r"(0u) : "r2","r3","cc","memory");
        } else {
            __asm__ volatile(
                "1: ldmia %0!, {r2,r3}\n ldmia %1, {r4,r5}\n ldr r6,[%2]\n"
                "uadd16 r4,r4,r2\n sel r2,%4,%5\n"
                "uadd16 r5,r5,r3\n sel r3,%4,%5\n"
                "add r6,r6,r2,lsr #8\n add r6,r6,r3,lsl #8\n"
                "stmia %1!, {r4,r5}\n str r6,[%2],#4\n"
                "subs %3,%3,#1\n bne 1b"
                : "+&r"(raw), "+&r"(low), "+&r"(high), "+&r"(blocks)
                : "r"(0x10100u), "r"(0u) : "r2","r3","r4","r5","r6","cc","memory");
        }
        n &= 3u;
    }
#endif
    if (!f->index) {
        for (uint32_t i = 0; i < n; i++) low[i] = raw[i];
        if (f->count > 2u)
            for (uint32_t i = 0; i < n; i++) high[i] = 0u;
    } else if (f->count == 2u) {
        for (uint32_t i = 0; i < n; i++)
            raw[i] = (uint16_t)((low[i] + raw[i] + 1u) >> 1);
    } else if (f->index + 1u == f->count) {
        uint32_t shift = lnd_pow2_shift(f->count);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t sum = low[i] + ((uint32_t)high[i] << 16) + raw[i];
            raw[i] = (uint16_t)((sum + (f->count >> 1)) >> shift);
        }
    } else {
        for (uint32_t i = 0; i < n; i++) {
            uint32_t sum = low[i] + raw[i];
            low[i] = (uint16_t)sum;
            high[i] += (uint8_t)(sum >> 16);
        }
    }
}

static uint32_t lnd_sequence(const void *job, const ProRawBufDesc *d, uint32_t depth,
                             uint32_t mode, uint32_t ob, uint32_t sat) {
    ProLiveNdDgoState *s = &g_pro_lnd_dgo_state;
    uint32_t done = __atomic_load_n(&s->frames_done, __ATOMIC_ACQUIRE);
    uint32_t n = (d->pitch >> 1) * d->height;
    ProLndFrame f;
    lnd_zero_u32((uint32_t *)(void *)&f, sizeof(f) / sizeof(uint32_t));
    uint32_t native = mode == PRO_LND_DGO_MODE_LIVE_ND && g_lnd_dgo_ops.sequence_frame == lnd_nd_frame;
    uint32_t compact = native && (nd.target == 2u || nd.lease.scratch_words < n);
    uint32_t words = mode == PRO_LND_DGO_MODE_SW_DGO ? (n + 1u) / 2u : compact ? nd.required : n;
    if (d->width_bytes != d->pitch || !gfx_pro_lnd_dgo_has_sequence() ||
        !g_lnd_dgo_ops.sequence_frame(job, d, mode, &f, g_lnd_dgo_ops.user) ||
        (native && nd.ticket.is_16b != depth) ||
        !f.sequence_id || f.index != done || done >= f.count || f.count != s->target_frames ||
        !f.raw || !f.scratch || !f.exposure_id || f.raw_samples < n || f.scratch_words < words ||
        ((uintptr_t)f.raw & 1u) || ((uintptr_t)f.scratch & 3u) ||
        (uintptr_t)f.raw > UINTPTR_MAX - n * 2u ||
        (uintptr_t)f.scratch > UINTPTR_MAX - words * 4u ||
        ((uintptr_t)f.raw <= (uintptr_t)f.scratch
            ? (uintptr_t)f.scratch - (uintptr_t)f.raw < n * 2u
            : (uintptr_t)f.raw - (uintptr_t)f.scratch < words * 4u) ||
        (mode == PRO_LND_DGO_MODE_SW_DGO &&
            (f.shutter_mode != PRO_LND_PURE_ES || !lnd_confirmed_es())) ||
        gfx_pro_lnd_dgo_active_mode() != mode) return 0u;
    uint32_t clamps = __atomic_load_n(&s->hcg_clamped, __ATOMIC_ACQUIRE);
    if (clamps != sequence.clamps || f.hcg > 1u) return 0u;
    if (g_lnd_dgo_ops.reserve && f.sequence_id != sequence.reservation) return 0u;
    if (!done) {
        if (!g_lnd_dgo_ops.reserve && !lnd_accept_id(f.sequence_id)) return 0u;
        sequence.id = f.sequence_id;
        sequence.exposure = f.exposure_id;
        sequence.pitch = d->pitch;
        sequence.height = d->height;
        sequence.depth = depth;
        sequence.scratch = f.scratch;
        sequence.hcg = f.hcg;
    } else if (sequence.id != f.sequence_id || sequence.exposure != f.exposure_id ||
               sequence.pitch != d->pitch ||
               sequence.height != d->height || sequence.depth != depth ||
               sequence.scratch != f.scratch) return 0u;

    /* Commit the final shot atomically. Cancellation before this point leaves
     * RAW untouched. Once committed we finish the full output, never a prefix. */
    if (done + 1u == f.count && (!__atomic_exchange_n(&s->armed, 0u, __ATOMIC_ACQ_REL) ||
                                 lnd_stopping())) return 0u;
    if (mode == PRO_LND_DGO_MODE_LIVE_ND) {
        if (!lnd_pow2_shift(f.count) || f.gain_q8 != 256u || f.hcg != sequence.hcg) return 0u;
        if (compact) {
            lnd_compact(&f, n);
        } else if (done + 1u == f.count) {
            /* Fuse final addition and normalization. No scratch rewrite or
             * reread (8 bytes/sample saved). Max 64*65535 + 32 fits u32. */
            uint32_t shift = lnd_pow2_shift(f.count);
            lnd_finish(f.raw, f.scratch, n, shift);
        } else {
            pro_lnd_accum_raw16(f.raw, f.scratch, n, !done);
        }
    } else {
        if (mode != PRO_LND_DGO_MODE_SW_DGO || f.count != 2u || f.hcg != done ||
            f.gain_q8 != (done ? s->ev_gain_q8 : 256u) || (s->ob_level && s->ob_level != ob))
            return 0u;
        if (!done) {
            lnd_copy_raw16((uint16_t *)f.scratch, f.raw, n);
        } else {
            ProSwDgoParams dp = {n, ob, sat, f.gain_q8, s->knee_lo, s->knee_hi, 0u};
            dp.lcg_weight_q8 = (uint16_t)pro_dgo_shadow_weight(
                (const uint16_t *)f.scratch, f.raw, d->pitch >> 1, &dp);
            s->last_hl_recov = pro_dgo_fuse_bayer16((const uint16_t *)f.scratch, f.raw, f.raw, &dp);
        }
    }
    if (native) {
        nd.accepted = done + 1u;
        if (nd.accepted != f.count) lnd_nd_report(PRO_ND_ACCUMULATING, 0u);
    }
    if (done + 1u == f.count) {
        g_lnd_dgo_ops.clean_dcache(f.raw, n * 2u, g_lnd_dgo_ops.user);
        s->last_resolve_cnt++;
        if (native) lnd_nd_report(PRO_ND_COMPLETE, 0u);
        lnd_stop_locked();
    } else {
        __atomic_store_n(&s->frames_done, done + 1u, __ATOMIC_RELEASE);
    }
    return 1u;
}

uint32_t gfx_pro_hook_recbf_compress_raw(const void *job, uint32_t is_16b, const ProRawBufDesc *d) {
    ProLiveNdDgoState *s = &g_pro_lnd_dgo_state;
    if (__atomic_load_n(&s->magic, __ATOMIC_ACQUIRE) != PRO_LND_DGO_MAGIC)
        return PRO_RECBF_HOOK_PASSTHROUGH;
    if (!__atomic_load_n(&s->armed, __ATOMIC_ACQUIRE)) {
        /* A producer delivering its first job synchronously in reserve()
         * has already missed the start of the stack. */
        if (__atomic_load_n(&s->busy, __ATOMIC_ACQUIRE)) gfx_pro_lnd_dgo_cancel_sequence();
        return PRO_RECBF_HOOK_PASSTHROUGH;
    }
    if (!lnd_try_lock()) {
        /* A skipped intermediate job breaks contiguity even if no successor arrives. */
        gfx_pro_lnd_dgo_cancel_sequence();
        return PRO_RECBF_HOOK_PASSTHROUGH;
    }
    uint32_t mode = __atomic_load_n(&s->mode, __ATOMIC_ACQUIRE);
    uint32_t ok = 0u;
    uint32_t native = mode == PRO_LND_DGO_MODE_LIVE_ND && g_lnd_dgo_ops.sequence_frame == lnd_nd_frame;
    if (mode == PRO_LND_DGO_MODE_LIVE_GND || mode == PRO_LND_DGO_MODE_LIVE_ND)
        s->last_samples = s->last_hl_recov = 0u;
    uint32_t failure = PRO_ND_BAD_DESCRIPTOR;
    if (mode && !lnd_stopping() && job && d && is_16b <= 1u && ((const uint8_t *)job)[PRO_JOB_GEOMETRY_OFF] != 4u &&
        d->height >= 4u && d->height <= PRO_LND_MAX_ROWS &&
        d->pitch >= 2u && !(d->pitch & 1u) &&
        lnd_pitch_supported(d->pitch, d->width_bytes, d->height, mode) &&
        d->width_bytes && !(d->width_bytes & 1u) && d->width_bytes <= d->pitch && !(d->pa_lo & 1u)) {
        uint64_t pa = ((uint64_t)d->pa_hi << 32) | d->pa_lo;
        if (pa >= 0x10000000ULL && pa <= 0x1000000000ULL - d->height * d->pitch) {
            uint32_t ob = is_16b ? PRO_IMX461_OB_16B : PRO_IMX461_OB_14B;
            uint32_t sat = is_16b ? PRO_IMX461_SAT_16B : PRO_IMX461_SAT_14B;
            lnd_ensure_default_ops();
            if (mode == PRO_LND_DGO_MODE_LIVE_GND)
                ok = lnd_gnd(d, ob, sat);
            else {
                failure = PRO_ND_BAD_FRAME;
                ok = lnd_sequence(job, d, is_16b, mode, ob, sat);
            }
        }
    }
    if (ok) {
        s->last_samples = (d->pitch >> 1) * d->height;
    } else {
        s->last_bypass_cnt++;
        if (native && (nd.result == PRO_ND_RESERVED || nd.result == PRO_ND_PENDING ||
                       nd.result == PRO_ND_ACCUMULATING))
            lnd_nd_report(lnd_stopping() ? PRO_ND_CANCELLED : failure, 0u);
        if (mode != PRO_LND_DGO_MODE_LIVE_GND) lnd_stop_locked();
    }
    lnd_unlock();
    return PRO_RECBF_HOOK_PASSTHROUGH;
}

#if defined(__arm__)
/* Only the stock wrapper has already established a job object (including
 * reads through +0x4197) and checked its RAW descriptor. Never follow
 * pointers inside the descriptor. Synthetic direct C dispatches do not
 * enter here. The diagnostic also accepts observed allocation and padded
 * bounds without widening the processing layouts. */
/* Return the processing hook's depth flag. A value above one makes the
 * hook bypass this job. Trace contention must never change image processing. */
__attribute__((used, noinline)) static uint32_t lnd_trace_raw_job(
        const uint8_t *job, uint32_t lossy, const ProRawBufDesc *d, uint32_t caller) {
    uintptr_t base = (uintptr_t)job;
    if (caller != PRO_ADDR_RECBF_COMPRESS_RAW + 4u || base < 0x10000u ||
        base >= 0xE0000000u - PRO_JOB_DEPTH_OFF || (base & 3u) ||
        (uintptr_t)d != base + 0x38u || lossy > 1u) return 2u;
    uint32_t pitch = d->pitch, width = d->width_bytes, height = d->height;
    if (!pitch || pitch > 24576u || !width || width > pitch || ((pitch | width) & 1u) ||
        height < 4u || height > 8921u) return 2u;
    uint32_t lo = d->pa_lo, hi = d->pa_hi;
    uint64_t pa = ((uint64_t)hi << 32) | lo;
    if ((lo & 1u) || pa < 0x10000000ULL || pa > 0x1000000000ULL - pitch * height) return 2u;
    uint32_t selector = job[PRO_JOB_COMPRESSION_OFF];
    if (lossy != (selector == 2u)) return 2u;
    uint32_t depth = job[PRO_JOB_DEPTH_OFF];
    uint32_t is_16b = depth != 0x15u && depth != 0x29u;

    /* Single attempt. Never block compression behind another recorder.
     * Only a fresh slot image initializes this independent trace to zero. */
    ProRawJobTrace *t = &g_pro_raw_job_trace_v2;
    uint32_t serial = __atomic_load_n(&t->sequence, __ATOMIC_RELAXED);
    if ((serial & 1u) || !__atomic_compare_exchange_n(&t->sequence, &serial, serial + 1u, 1,
                                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return is_16b;
    t->job_tag = (int16_t)(job[0x2c] | ((uint32_t)job[0x2d] << 8));
    t->descriptor_class = d->meta0 & 255u;
    t->cpu_va = d->meta1;
    t->pa_lo = lo;
    t->pa_hi = hi;
    t->pitch = pitch;
    t->width_bytes = width;
    t->height = height;
    t->lossy_selected = lossy;
    t->geometry = job[PRO_JOB_GEOMETRY_OFF];
    t->selector = selector;
    t->depth_selector = depth;
    serial += 2u;
    __atomic_store_n(&t->sequence, serial ? serial : 2u, __ATOMIC_RELEASE);
    return is_16b;
}

__attribute__((naked)) void gfx_pro_tramp_recbf_compress_raw(void) {
    __asm__ volatile(
        "push   {r0-r3, r12, lr}\n\t"
        "mov    r3, lr\n\t"
        "bl     lnd_trace_raw_job\n\t"
        "mov    r1, r0\n\t"             /* normalized depth, only for the processor */
        "ldr    r0, [sp]\n\t"
        "ldr    r2, [sp, #8]\n\t"
        "bl     gfx_pro_hook_recbf_compress_raw\n\t"
        "pop    {r0-r3, r12, lr}\n\t"
        "ldr    pc, [pc, #-4]\n\t"
        ".word  0x022984DC\n\t"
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
