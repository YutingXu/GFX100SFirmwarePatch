#include "pro_usb_mtp_fast.h"

#if defined(__arm__) && defined(__clang__)
#define PRO_MTPF_NO_NEON __attribute__((target("no-neon,no-d32")))
#else
#define PRO_MTPF_NO_NEON
#endif

PRO_MTPF_NO_NEON
static void mtpf_zero(void *ptr, uint32_t n) {
    uint8_t *p = (uint8_t *)ptr;
    for (uint32_t i = 0u; i < n; i++) {
        p[i] = 0u;
    }
}

PRO_MTPF_NO_NEON
static uint32_t mtpf_any_in_flight(const uint8_t flags[2]) {
    return (flags[0] != 0u || flags[1] != 0u) ? 1u : 0u;
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_reset(ProMtpFastEngine *eng) {
    if (!eng) {
        return;
    }
    mtpf_zero(eng, (uint32_t)sizeof(*eng));
}

PRO_MTPF_NO_NEON
uint32_t gfx_pro_mtp_fast_tune_dwc3_safe(ProMtpFastEngine *eng,
                                         uint32_t mmio_base,
                                         const GfxProDwc3MmioOps *ops,
                                         uint32_t enable_turbo,
                                         uint32_t require_stopped) {
    if (!ops || !ops->rd32 || !ops->wr32) {
        return 0u;
    }
    uint32_t dctl = ops->rd32(mmio_base + PRO_DWC3_OFF_DCTL, ops->ctx);
    if (eng) {
        eng->stats.last_dctl = dctl;
    }
    if (require_stopped != 0u && (dctl & PRO_DWC3_DCTL_RUN_STOP) != 0u) {
        if (eng) {
            eng->stats.dwc3_tune_skipped_running += 1u;
            eng->stats.last_bus0 = ops->rd32(mmio_base + PRO_DWC3_OFF_GSBUSCFG0, ops->ctx);
            eng->stats.last_dcfg = ops->rd32(mmio_base + PRO_DWC3_OFF_DCFG, ops->ctx);
        }
        return 0u;
    }

    GfxProDwc3TuneConfig cfg;
    cfg.nump           = (enable_turbo != 0u) ? PRO_DWC3_DCFG_TUNED_NUMP : 1u;
    cfg.enable_incr16  = (enable_turbo != 0u) ? 1u : 0u;
    cfg.txfifo1_depth  = 0u;
    cfg.txfifo1_start  = 0u;
    cfg.txfifo_ram_max = 0u;

    uint32_t applied = gfx_pro_dwc3_apply_tuning(mmio_base, ops, &cfg);
    if (eng) {
        eng->stats.dwc3_tune_applied = applied;
        eng->stats.last_bus0 = ops->rd32(mmio_base + PRO_DWC3_OFF_GSBUSCFG0, ops->ctx);
        eng->stats.last_dcfg = ops->rd32(mmio_base + PRO_DWC3_OFF_DCFG, ops->ctx);
    }
    return applied;
}

PRO_MTPF_NO_NEON
uint32_t gfx_pro_mtp_fast_begin(ProMtpFastEngine *eng,
                                uint64_t buf0_pa,
                                uint64_t buf1_pa,
                                uint64_t hdr_pa,
                                uintptr_t buf0_va,
                                uintptr_t buf1_va,
                                uintptr_t hdr_va,
                                uint32_t chunk_bytes,
                                uint64_t file_bytes,
                                uint16_t ptp_opcode,
                                uint32_t ptp_trans_id) {
    if (!eng) {
        return 1u;
    }
    if ((buf0_pa & (uint64_t)(PRO_MTP_FAST_ALIGN_BYTES - 1u)) != 0u ||
        (buf1_pa & (uint64_t)(PRO_MTP_FAST_ALIGN_BYTES - 1u)) != 0u) {
        return 1u;
    }
    if (chunk_bytes == 0u || chunk_bytes > PRO_MTP_FAST_CHUNK_8M) {
        return 1u;
    }
    gfx_pro_mtp_fast_reset(eng);

    if (gfx_pro_mtp_pp_init(&eng->pp, buf0_pa, buf1_pa, hdr_pa, chunk_bytes,
                            file_bytes, ptp_opcode, ptp_trans_id) != 0u) {
        return 1u;
    }
    eng->buf_va[0] = buf0_va;
    eng->buf_va[1] = buf1_va;
    eng->hdr_va = hdr_va;
    eng->active = 1u;

    /* Copy packed 12 B PTP Data header into caller-provided header buffer if VA given. */
    if (hdr_va != 0u) {
        uint8_t *dst = (uint8_t *)hdr_va;
        for (uint32_t i = 0u; i < PRO_PTP_HEADER_BYTES; i++) {
            dst[i] = eng->pp.ptp_hdr[i];
        }
    }
    return 0u;
}

PRO_MTPF_NO_NEON
uint32_t gfx_pro_mtp_fast_pump(ProMtpFastEngine *eng,
                               const ProMtpFastIoOps *ops) {
    if (!eng || !ops || eng->active == 0u || eng->pp.aborted != 0u) {
        return 0u;
    }

    uint32_t launched = 0u;

    /* 1. Producer: issue up to one SD read into the next idle ping-pong slot. */
    if (ops->sd_read_submit) {
        uint64_t off = 0u;
        uint32_t len = 0u;
        int32_t sd_slot = gfx_pro_mtp_pp_next_sd_read(&eng->pp, &off, &len);
        if (sd_slot == 0 || sd_slot == 1) {
            uint32_t s = (uint32_t)sd_slot;
            /* Invalidate cached lower-SDRAM destination before SDHCI DMA write. */
            if (ops->dcache_inv && eng->buf_va[s] != 0u && eng->pp.buf_pa[s] < 0x100000000ULL) {
                ops->dcache_inv(eng->buf_va[s], len, ops->ctx);
            }
            eng->sd_in_flight[s] = 1u;
            eng->stats.sd_submits += 1u;
            int32_t rc = ops->sd_read_submit(s, off, len, eng->pp.buf_pa[s], ops->ctx);
            if (rc != 0) {
                eng->sd_in_flight[s] = 0u;
                eng->stats.errors += 1u;
                eng->pp.aborted = 1u;
                eng->active = 0u;
                return launched;
            }
            launched += 1u;
        }
    }

    /* 2. Consumer: submit next READY slot in strict FIFO order to DWC3 Bulk IN. */
    if (ops->usb_tx_submit && mtpf_any_in_flight(eng->usb_in_flight) == 0u) {
        GfxProDwc3Trb trbs[PRO_MTP_FAST_TRB_BATCH_MAX];
        uint32_t usb_slot = 0u;
        uint32_t n_trbs = gfx_pro_mtp_pp_next_usb_trbs(&eng->pp, trbs, &usb_slot);
        if (n_trbs > 0u && usb_slot <= 1u) {
            /* Clean 12 B PTP header if it resides in cached lower SDRAM. */
            if (ops->dcache_clean && eng->hdr_va != 0u && eng->pp.hdr_pa < 0x100000000ULL &&
                n_trbs >= 2u && trbs[0].size == PRO_PTP_HEADER_BYTES) {
                ops->dcache_clean(eng->hdr_va, PRO_PTP_HEADER_BYTES, ops->ctx);
            }
            /* Count ZLP TRB when appended as trailing 0-byte NORMAL TRB. */
            if (trbs[n_trbs - 1u].size == 0u) {
                eng->stats.zlps_emitted += 1u;
            }
            eng->usb_in_flight[usb_slot] = 1u;
            eng->stats.usb_submits += 1u;
            eng->stats.trbs_emitted += n_trbs;
            if (mtpf_any_in_flight(eng->sd_in_flight) != 0u) {
                eng->stats.overlap_events += 1u;
            }
            int32_t rc = ops->usb_tx_submit(usb_slot, trbs, n_trbs, ops->ctx);
            if (rc != 0) {
                eng->usb_in_flight[usb_slot] = 0u;
                eng->stats.errors += 1u;
                eng->pp.aborted = 1u;
                eng->active = 0u;
                return launched;
            }
            launched += 1u;
        }
    }

    if (gfx_pro_mtp_pp_is_complete(&eng->pp) != 0u) {
        eng->complete = 1u;
        eng->active = 0u;
    }
    return launched;
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_on_sd_done(ProMtpFastEngine *eng,
                                 uint32_t slot,
                                 uint32_t bytes_read,
                                 int32_t status,
                                 const ProMtpFastIoOps *ops) {
    if (!eng || slot > 1u) {
        return;
    }
    eng->sd_in_flight[slot] = 0u;
    if (status != 0 || eng->pp.aborted != 0u) {
        eng->stats.errors += 1u;
        eng->pp.aborted = 1u;
        eng->active = 0u;
        return;
    }
    eng->stats.sd_completions += 1u;
    eng->stats.total_bytes_read += (uint64_t)bytes_read;
    gfx_pro_mtp_pp_sd_done(&eng->pp, slot, bytes_read);
    (void)gfx_pro_mtp_fast_pump(eng, ops);
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_on_usb_done(ProMtpFastEngine *eng,
                                  uint32_t slot,
                                  int32_t status,
                                  const ProMtpFastIoOps *ops) {
    if (!eng || slot > 1u) {
        return;
    }
    uint32_t chunk_len = eng->pp.buf_len[slot];
    eng->usb_in_flight[slot] = 0u;
    if (status != 0 || eng->pp.aborted != 0u) {
        eng->stats.errors += 1u;
        eng->pp.aborted = 1u;
        eng->active = 0u;
        return;
    }
    eng->stats.usb_completions += 1u;
    eng->stats.total_bytes_sent += (uint64_t)chunk_len;
    gfx_pro_mtp_pp_usb_done(&eng->pp, slot);
    if (gfx_pro_mtp_pp_is_complete(&eng->pp) != 0u) {
        eng->complete = 1u;
        eng->active = 0u;
        return;
    }
    (void)gfx_pro_mtp_fast_pump(eng, ops);
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_abort(ProMtpFastEngine *eng) {
    if (!eng) {
        return;
    }
    eng->pp.aborted = 1u;
    eng->active = 0u;
    eng->sd_in_flight[0] = 0u;
    eng->sd_in_flight[1] = 0u;
    eng->usb_in_flight[0] = 0u;
    eng->usb_in_flight[1] = 0u;
}

PRO_MTPF_NO_NEON
uint32_t gfx_pro_mtp_fast_is_done(const ProMtpFastEngine *eng) {
    if (!eng) {
        return 0u;
    }
    return eng->complete;
}

/* =========================================================================
 * Live Firmware Hook Integration (fail-closed until verified DMA arena armed)
 * ========================================================================= */

ProMtpFastHookTelem g_pro_mtp_fast_hook_telem;
static ProMtpFastEngine g_mtp_fast_live_eng;
static uint64_t g_mtp_fast_arena_pa[2];

#if defined(__arm__)
PRO_MTPF_NO_NEON
static uint32_t mtpf_hw_rd32(uint32_t addr, void *ctx) {
    (void)ctx;
    return *(volatile const uint32_t *)(uintptr_t)addr;
}

PRO_MTPF_NO_NEON
static void mtpf_hw_wr32(uint32_t addr, uint32_t val, void *ctx) {
    (void)ctx;
    *(volatile uint32_t *)(uintptr_t)addr = val;
}
#endif

PRO_MTPF_NO_NEON
uint32_t gfx_pro_mtp_fast_arm_arena(uint64_t buf0_pa,
                                    uint64_t buf1_pa,
                                    uint32_t chunk_bytes) {
    if (buf0_pa == 0u || buf1_pa == 0u) {
        return 1u;
    }
    if ((buf0_pa & (uint64_t)(PRO_MTP_FAST_ALIGN_BYTES - 1u)) != 0u ||
        (buf1_pa & (uint64_t)(PRO_MTP_FAST_ALIGN_BYTES - 1u)) != 0u) {
        return 1u;
    }
    if (chunk_bytes != PRO_MTP_FAST_CHUNK_4M && chunk_bytes != PRO_MTP_FAST_CHUNK_8M) {
        return 1u;
    }
    g_mtp_fast_arena_pa[0] = buf0_pa;
    g_mtp_fast_arena_pa[1] = buf1_pa;
    g_pro_mtp_fast_hook_telem.arena_chunk_bytes = chunk_bytes;
    __atomic_store_n(&g_pro_mtp_fast_hook_telem.arena_armed, 1u, __ATOMIC_RELEASE);
    return 0u;
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_disarm_arena(void) {
    __atomic_store_n(&g_pro_mtp_fast_hook_telem.arena_armed, 0u, __ATOMIC_RELEASE);
    g_pro_mtp_fast_hook_telem.arena_chunk_bytes = 0u;
    g_mtp_fast_arena_pa[0] = 0u;
    g_mtp_fast_arena_pa[1] = 0u;
}

PRO_MTPF_NO_NEON
static void mtpf_try_safe_dwc3_tune(void) {
#if defined(__arm__)
    const GfxProDwc3MmioOps ops = { mtpf_hw_rd32, mtpf_hw_wr32, (void *)0 };
    (void)gfx_pro_mtp_fast_tune_dwc3_safe(
        &g_mtp_fast_live_eng, PRO_DWC3_MMIO_BASE, &ops, 1u, 1u);
#endif
}

PRO_MTPF_NO_NEON
uint32_t gfx_pro_mtp_fast_chunk_size_hook(void) {
    __atomic_fetch_add(&g_pro_mtp_fast_hook_telem.chunk_setup_calls, 1u, __ATOMIC_RELAXED);
    mtpf_try_safe_dwc3_tune();

    uint32_t armed = __atomic_load_n(&g_pro_mtp_fast_hook_telem.arena_armed, __ATOMIC_ACQUIRE);
    uint32_t chunk = PRO_MTP_FAST_STOCK_CHUNK;
    if (armed != 0u) {
        uint32_t c = g_pro_mtp_fast_hook_telem.arena_chunk_bytes;
        if (c == PRO_MTP_FAST_CHUNK_4M || c == PRO_MTP_FAST_CHUNK_8M) {
            chunk = c;
        }
    }
    g_pro_mtp_fast_hook_telem.last_returned_chunk = chunk;
    return chunk;
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_stream_start_hook(uint32_t chunk_bytes) {
    __atomic_fetch_add(&g_pro_mtp_fast_hook_telem.stream_start_calls, 1u, __ATOMIC_RELAXED);
    g_pro_mtp_fast_hook_telem.last_stream_chunk = chunk_bytes;
    mtpf_try_safe_dwc3_tune();
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_tx_done_hook(int32_t status) {
    __atomic_fetch_add(&g_pro_mtp_fast_hook_telem.tx_done_calls, 1u, __ATOMIC_RELAXED);
    if (status != 0) {
        __atomic_fetch_add(&g_pro_mtp_fast_hook_telem.tx_done_errors, 1u, __ATOMIC_RELAXED);
    }
    if (__atomic_load_n(&g_mtp_fast_live_eng.active, __ATOMIC_ACQUIRE) != 0u) {
        uint32_t slot = (uint32_t)(g_mtp_fast_live_eng.pp.next_usb_slot & 1u);
        gfx_pro_mtp_fast_on_usb_done(&g_mtp_fast_live_eng, slot, status, (void *)0);
    }
}

#if defined(__arm__)
__attribute__((naked)) PRO_MTPF_NO_NEON
void gfx_pro_tramp_mtp_chunk_setup(void) {
    /* Replaces 0x021C88A0: mov r3, #1048576 (0xE3A03601). Must live in zclob_sym_order!
     * Pushes 6 regs (24 B, 8-byte SP aligned); preserves r0..r2, r4..r12, lr, sp, APSR. */
    __asm__ volatile(
        "push  {r0-r2, r4, r12, lr}\n"
        "mrs   r4, apsr\n"
        "bl    gfx_pro_mtp_fast_chunk_size_hook\n"
        "mov   r3, r0\n"
        "msr   apsr_nzcvq, r4\n"
        "pop   {r0-r2, r4, r12, lr}\n"
        "ldr   pc, [pc, #-4]\n"
        ".word 0x021C88A4\n"
    );
}

__attribute__((naked)) PRO_MTPF_NO_NEON
void gfx_pro_tramp_mtp_stream_start(void) {
    /* Replaces 0x021C35DC: push {r4-r11, lr} (0xE92D4FF0). aapcs_sym_order safe!
     * Pushes 6 regs (24 B, 8-byte SP aligned); caller's [sp+12] chunk arg is now [sp+36]. */
    __asm__ volatile(
        "push  {r0-r3, r12, lr}\n"
        "ldr   r0, [sp, #36]\n"
        "bl    gfx_pro_mtp_fast_stream_start_hook\n"
        "pop   {r0-r3, r12, lr}\n"
        "push  {r4-r11, lr}\n"
        "ldr   pc, [pc, #-4]\n"
        ".word 0x021C35E0\n"
    );
}

__attribute__((naked)) PRO_MTPF_NO_NEON
void gfx_pro_tramp_mtp_tx_done(void) {
    /* Replaces 0x021C2ECC: push {r11, lr} (0xE92D4800). aapcs_sym_order safe!
     * Pushes 6 regs (24 B, 8-byte SP aligned); forwards status (r0). */
    __asm__ volatile(
        "push  {r0-r3, r12, lr}\n"
        "bl    gfx_pro_mtp_fast_tx_done_hook\n"
        "pop   {r0-r3, r12, lr}\n"
        "push  {r11, lr}\n"
        "ldr   pc, [pc, #-4]\n"
        ".word 0x021C2ED0\n"
    );
}
#else
void gfx_pro_tramp_mtp_chunk_setup(void) {}
void gfx_pro_tramp_mtp_stream_start(void) {}
void gfx_pro_tramp_mtp_tx_done(void) {}
#endif
