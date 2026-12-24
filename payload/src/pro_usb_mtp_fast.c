/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_usb_mtp_fast.h"
#include "pro_native_menus.h"
#ifdef PRO_USB_DIAGNOSTICS
#include "pro_usb_diag.h"
#endif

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

/* Reject wrapping ranges and aliases, including a header within a DMA slot. */
static uint32_t mtpf_disjoint(uint64_t a, uint32_t n, uint64_t b, uint32_t m) {
    return a && b && a+n > a && b+m > b && (a+n <= b || b+m <= a);
}

static uint64_t mtpf_next_ticket(void) {
    /* Reinitializing an engine must not restart its ticket sequence. */
    static uint64_t sequence;
    return __atomic_add_fetch(&sequence, 1u, __ATOMIC_RELAXED);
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
    if (chunk_bytes == 0u || (chunk_bytes & 511u) || chunk_bytes > PRO_MTP_FAST_CHUNK_8M ||
        file_bytes > UINT64_MAX - PRO_PTP_HEADER_BYTES ||
        (buf0_va && buf0_va > UINTPTR_MAX - chunk_bytes) ||
        (buf1_va && buf1_va > UINTPTR_MAX - chunk_bytes) ||
        (hdr_va && hdr_va > UINTPTR_MAX - PRO_PTP_HEADER_BYTES) ||
        (buf0_va && buf1_va && !mtpf_disjoint(buf0_va, chunk_bytes, buf1_va, chunk_bytes)) ||
        (buf0_va && hdr_va && !mtpf_disjoint(buf0_va, chunk_bytes, hdr_va, PRO_PTP_HEADER_BYTES)) ||
        (buf1_va && hdr_va && !mtpf_disjoint(buf1_va, chunk_bytes, hdr_va, PRO_PTP_HEADER_BYTES)) ||
        !mtpf_disjoint(buf0_pa, chunk_bytes, buf1_pa, chunk_bytes) ||
        !mtpf_disjoint(buf0_pa, chunk_bytes, hdr_pa, PRO_PTP_HEADER_BYTES) ||
        !mtpf_disjoint(buf1_pa, chunk_bytes, hdr_pa, PRO_PTP_HEADER_BYTES)) {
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
static uint32_t mtpf_pump_once(ProMtpFastEngine *eng,
                               const ProMtpFastIoOps *ops) {
    if (!eng || !ops || eng->active == 0u || eng->pp.aborted != 0u) {
        return 0u;
    }

    uint32_t launched = 0u;

    /* 1. Producer: issue up to one SD read into the next idle ping-pong slot. */
    if (ops->sd_read_submit && !mtpf_any_in_flight(eng->sd_in_flight)) {
        uint64_t off = 0u;
        uint32_t len = 0u;
        int32_t sd_slot = gfx_pro_mtp_pp_next_sd_read(&eng->pp, &off, &len);
        if (sd_slot == 0 || sd_slot == 1) {
            uint32_t s = (uint32_t)sd_slot;
            /* Invalidate cached lower-SDRAM destination before SDHCI DMA write. */
            if (ops->dcache_inv && eng->buf_va[s] != 0u && eng->pp.buf_pa[s] < 0x100000000ULL) {
                ops->dcache_inv(eng->buf_va[s], len, ops->ctx);
            }
            eng->pp.buf_len[s] = len; /* Exact requested length, including final short slot. */
            eng->sd_ticket[s] = mtpf_next_ticket();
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
    if (!eng->active) return launched;
    if (ops->usb_tx_submit && mtpf_any_in_flight(eng->usb_in_flight) == 0u) {
        GfxProDwc3Trb *trbs = eng->trbs;
        uint32_t usb_slot = 0u;
        uint32_t n_trbs = gfx_pro_mtp_pp_next_usb_trbs(&eng->pp, trbs, &usb_slot);
        if (n_trbs > 0u && usb_slot <= 1u) {
            /* Clean 12 B PTP header if it resides in cached lower SDRAM. */
            if (ops->dcache_clean && eng->hdr_va != 0u && eng->pp.hdr_pa < 0x100000000ULL &&
                eng->stats.usb_submits == 0u && trbs[0].size == PRO_PTP_HEADER_BYTES) {
                ops->dcache_clean(eng->hdr_va, PRO_PTP_HEADER_BYTES, ops->ctx);
            }
            /* Count ZLP TRB when appended as trailing 0-byte NORMAL TRB. */
            if (trbs[n_trbs - 1u].size == 0u) {
                eng->stats.zlps_emitted += 1u;
            }
            eng->usb_ticket[usb_slot] = mtpf_next_ticket();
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

/* Inline completions request another pass. This keeps stack use bounded
 * for synchronous SD and USB implementations, including multi-GiB files. */
PRO_MTPF_NO_NEON
uint32_t gfx_pro_mtp_fast_pump(ProMtpFastEngine *eng, const ProMtpFastIoOps *ops) {
    if (!eng || !eng->active || !ops) return 0u;
    if (eng->pumping) {
        eng->repump = 1u;
        return 0u;
    }
    if (!ops->usb_tx_submit || (eng->pp.total_file_bytes && !ops->sd_read_submit)) {
        ++eng->stats.errors;
        gfx_pro_mtp_fast_abort(eng);
        return 0u;
    }
    eng->pumping = 1u;
    uint32_t launched = 0u;
    do {
        eng->repump = 0u;
        launched += mtpf_pump_once(eng, ops);
    } while (eng->active && eng->repump);
    eng->pumping = 0u;
    return launched;
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_sd_ack(ProMtpFastEngine *eng, uint32_t slot, uint64_t ticket,
                              uint32_t bytes_read, int32_t status, const ProMtpFastIoOps *ops) {
    if (eng && slot < 2u && eng->sd_ticket[slot] == ticket)
        gfx_pro_mtp_fast_on_sd_done(eng, slot, bytes_read, status, ops);
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_usb_ack(ProMtpFastEngine *eng, uint32_t slot, uint64_t ticket,
                               int32_t status, const ProMtpFastIoOps *ops) {
    if (eng && slot < 2u && eng->usb_ticket[slot] == ticket)
        gfx_pro_mtp_fast_on_usb_done(eng, slot, status, ops);
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_on_sd_done(ProMtpFastEngine *eng,
                                 uint32_t slot,
                                 uint32_t bytes_read,
                                 int32_t status,
                                 const ProMtpFastIoOps *ops) {
    if (!eng || slot > 1u || !eng->sd_in_flight[slot]) {
        return;
    }
    eng->sd_in_flight[slot] = 0u;
    if (!eng->active) return;
    if (status != 0 || bytes_read != eng->pp.buf_len[slot] || eng->pp.aborted != 0u) {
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
    if (!eng || slot > 1u || !eng->usb_in_flight[slot]) {
        return;
    }
    uint32_t chunk_len = eng->pp.buf_len[slot];
    eng->usb_in_flight[slot] = 0u;
    if (!eng->active) return;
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
}

PRO_MTPF_NO_NEON
uint32_t gfx_pro_mtp_fast_is_quiescent(const ProMtpFastEngine *eng) {
    return eng && !eng->active && !eng->pumping &&
           !mtpf_any_in_flight(eng->sd_in_flight) && !mtpf_any_in_flight(eng->usb_in_flight);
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
/* 2.13 RAM: mov r2,#4 at 021A9E0C; movt r2,#0x42 at 021A9E10;
 * str r2,[r3,#-0x8ff] at 021A9E14 (DCFG). Only change NumP during
 * stock initialization. No DMA ownership changes, no live MMIO writes. */
uint32_t gfx_pro_mtp_dcfg_value(uint32_t option) {
    if (option != 1u) return PRO_DWC3_DCFG_STOCK_VAL;
    return (PRO_DWC3_DCFG_STOCK_VAL & ~PRO_DWC3_DCFG_NUMP_MASK) |
           (PRO_DWC3_DCFG_TUNED_NUMP << PRO_DWC3_DCFG_NUMP_SHIFT);
}

#if defined(__arm__)
__attribute__((used)) static uint32_t mtpf_dcfg_init(void) {
#ifdef PRO_USB_DIAGNOSTICS
    pro_usb_diag_init_sample();
#endif
    /* USB init can precede the first menu. Do not initialize menus here. */
    uint32_t option = 0u;
    if (__atomic_load_n(&g_pro_menu_state.magic, __ATOMIC_ACQUIRE) == PRO_MENU_STATE_MAGIC)
        option = __atomic_load_n(&g_pro_menu_state.values[PRO_MENU_USBC_TETHER_UVC], __ATOMIC_ACQUIRE);
    return gfx_pro_mtp_dcfg_value(option);
}

__attribute__((naked)) PRO_MTPF_NO_NEON
void gfx_pro_tramp_mtp_dcfg_init(void) {
    __asm__ volatile(
        "push {r0, r1, r3, r4, r12, lr}\n"
        "mrs r4, apsr\n"
        "bl mtpf_dcfg_init\n"
        "mov r2, r0\n"
        "msr apsr_nzcvq, r4\n"
        "pop {r0, r1, r3, r4, r12, lr}\n"
        "ldr pc, [pc, #-4]\n"
        ".word 0x021A9E14\n"
    );
}
#else
void gfx_pro_tramp_mtp_dcfg_init(void) {}
#endif

PRO_MTPF_NO_NEON
uint32_t gfx_pro_mtp_fast_arm_arena(uint64_t buf0_pa,
                                    uint64_t buf1_pa,
                                    uint32_t chunk_bytes) {
    (void)buf0_pa;
    (void)buf1_pa;
    (void)chunk_bytes;
    /* The stock streamer never consumes either supplied PA. A size-only
     * override would overrun its original allocation. Refuse registration. */
    return 1u;
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_disarm_arena(void) {
    __atomic_store_n(&g_pro_mtp_fast_hook_telem.arena_armed, 0u, __ATOMIC_RELEASE);
    g_pro_mtp_fast_hook_telem.arena_chunk_bytes = 0u;
}

PRO_MTPF_NO_NEON
uint32_t gfx_pro_mtp_fast_chunk_size_hook(void) {
    __atomic_fetch_add(&g_pro_mtp_fast_hook_telem.chunk_setup_calls, 1u, __ATOMIC_RELAXED);
    g_pro_mtp_fast_hook_telem.last_returned_chunk = PRO_MTP_FAST_STOCK_CHUNK;
    return PRO_MTP_FAST_STOCK_CHUNK;
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_stream_start_hook(uint32_t chunk_bytes) {
    __atomic_fetch_add(&g_pro_mtp_fast_hook_telem.stream_start_calls, 1u, __ATOMIC_RELAXED);
    g_pro_mtp_fast_hook_telem.last_stream_chunk = chunk_bytes;
}

PRO_MTPF_NO_NEON
void gfx_pro_mtp_fast_tx_done_hook(int32_t status) {
    __atomic_fetch_add(&g_pro_mtp_fast_hook_telem.tx_done_calls, 1u, __ATOMIC_RELAXED);
    if (status != 0) {
        __atomic_fetch_add(&g_pro_mtp_fast_hook_telem.tx_done_errors, 1u, __ATOMIC_RELAXED);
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
     * Pushes 6 regs (24 B, 8-byte SP aligned); caller's [sp+8] chunk arg is now [sp+32]. */
    __asm__ volatile(
        "push  {r0-r3, r12, lr}\n"
        "ldr   r0, [sp, #32]\n"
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
