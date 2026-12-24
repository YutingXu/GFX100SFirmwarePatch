/* Passive GFX100S 2.13 device-side observations. SPDX-License-Identifier: GPL-2.0-only */
#include "pro_usb_diag.h"
#include "pro_usbc_dwc3_uvc.h"

extern uint32_t g_pro_live_hook_hits;
__attribute__((section(".pro_usb_trace"), aligned(64))) ProUsbTrace g_pro_usb_trace;
_Static_assert(sizeof(ProUsbTrace) == 256, "USB trace layout");
#define trace g_pro_usb_trace

/* Keep pre-arm observations separate so a reconnect never changes a held log.
 * The two payload slots share the published trace. Each slot starts with an
 * unknown baseline until it sees stock USB activity. */
static ProUsbSample recent = { .kind = USB_UNSEEN };
static uint32_t params;

static uint32_t tick(void) {
    return __atomic_load_n(&g_pro_live_hook_hits, __ATOMIC_RELAXED);
}

/* Never wait on a preempted menu task or another IRQ. Odd while publishing. */
static int begin_update(void) {
    uint32_t seq = __atomic_load_n(&trace.seq, __ATOMIC_RELAXED);
    return !(seq & 1u) && __atomic_compare_exchange_n(&trace.seq, &seq, seq + 1u, 0,
                                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}
static void end_update(void) {
    __atomic_fetch_add(&trace.seq, 1u, __ATOMIC_RELEASE);
}

/* The LCD reader never takes the producer lock. Publish the individual
 * words it displays atomically and use seq to reject mixed snapshots. */
static void publish(ProUsbSample *dst) {
    dst->tick = recent.tick;
    __atomic_store_n(&dst->kind, recent.kind, __ATOMIC_RELAXED);
    __atomic_store_n(&dst->gctl, recent.gctl, __ATOMIC_RELAXED);
    __atomic_store_n(&dst->dsts, recent.dsts, __ATOMIC_RELAXED);
}

uint32_t pro_usb_diag_select(uint32_t mode) {
    if (mode > USB_LOG_HOLD || !begin_update()) return 0;
    if (mode == USB_LOG_ARM && trace.mode != USB_LOG_ARM) {
        ++trace.run;
        trace.start = tick();
        __atomic_store_n(&trace.count, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&trace.overflow, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&trace.missed, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&trace.hwparams, params, __ATOMIC_RELAXED);
        trace.baseline = recent;
        publish(&trace.latest);
    }
    __atomic_store_n(&trace.mode, mode, __ATOMIC_RELAXED);
    end_update();
    return 1;
}

void pro_usb_diag_observe(uint32_t kind, uint32_t hwparams, uint32_t gctl, uint32_t dsts) {
    if (kind > USB_INIT) return;
    if (!begin_update()) {
        if (__atomic_load_n(&trace.mode, __ATOMIC_RELAXED) == USB_LOG_ARM)
            __atomic_fetch_add(&trace.missed, 1u, __ATOMIC_RELAXED);
        return;
    }
    if (kind == USB_INIT || kind == USB_CONNECT) {
        params = hwparams;
        recent.gctl = gctl;
    }
    recent.tick = tick();
    recent.kind = kind;
    recent.dsts = kind == USB_CONNECT ? dsts : 0u;
    if (trace.mode == USB_LOG_ARM) {
        __atomic_store_n(&trace.hwparams, params, __ATOMIC_RELAXED);
        publish(&trace.latest);
        /* Preserve the first cable swap even if reconnect produces a storm. */
        if (trace.count < USB_TRACE_CAP) {
            publish(&trace.events[trace.count]);
            __atomic_store_n(&trace.count, trace.count + 1, __ATOMIC_RELAXED);
        } else {
            __atomic_store_n(&trace.overflow, trace.overflow + 1, __ATOMIC_RELAXED);
        }
    }
    end_update();
}

#if defined(__arm__)
/* Only read when the stock driver is accessing this powered controller.
 * Never poll the USB register window from the LCD interrupt. */
static uint32_t reg32(uint32_t offset) {
    return *(const volatile uint32_t *)(uintptr_t)(PRO_DWC3_MMIO_BASE + offset);
}

void pro_usb_diag_init_sample(void) {
    pro_usb_diag_observe(USB_INIT, reg32(0xc140), reg32(0xc110), 0);
}

__attribute__((used)) static void observe_device_event(uint32_t word) {
    /* The caller has already separated endpoint events. Ignore non-device
     * event classes, reserved events and link-state chatter. */
    if ((word & 255u) != 1u) return;
    uint32_t kind = (word >> 8) & 15u;
    if (kind == USB_CONNECT)
        pro_usb_diag_observe(kind, reg32(0xc140), reg32(0xc110), reg32(0xc70c));
    else if (kind == USB_RESET || kind == USB_DISCONNECT)
        pro_usb_diag_observe(kind, 0, 0, 0);
}

/* Stock loads an event into r4 at 021abba0. Reproduce ANDS exactly, including
 * its carry semantics and incoming V flag, before the original BEQ. */
__attribute__((naked)) void gfx_pro_tramp_usb_event(void) {
    __asm__ volatile(
        "push {r0-r3, r5, r6, r12, lr}\n"
        "mrs r5, apsr\n"
        "mov r0, r4\n"
        "bl observe_device_event\n"
        "msr apsr_nzcvq, r5\n"
        "pop {r0-r3, r5, r6, r12, lr}\n"
        ".word 0xe2143c0f\n"
        "ldr pc, [pc, #-4]\n"
        ".word 0x021abc28\n"
    );
}
#endif
