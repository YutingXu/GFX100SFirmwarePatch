/* SPDX-License-Identifier: GPL-2.0-only
 * GFX100S 2.13, --feature-tests only. The existing BL at 0x02298560
 * owns the transaction. Forward it exactly once. Never start a job from
 * Playback, change the parameter block or follow either pixel address. */
#include "pro_lsraw_watch.h"
#include "pro_hil_bridge.h"

ProLsrawWatch g_pro_lsraw_watch;
_Static_assert(sizeof(ProLsrawWatch)==96,"desktop lsraw_watch ABI");
enum { CONFIG=0x02a1d6a8u, RESULT=0x02a1d680u };

#ifdef __arm__
#define LOAD32(a) (*(const volatile uint32_t *)(uintptr_t)(a))
#define SUBMIT ((uint32_t (*)(uint32_t,const uint32_t *))(uintptr_t)0x022b944cu)
#else
extern uint32_t lsraw_test_read(uint32_t);
extern uint32_t lsraw_test_submit(uint32_t,const uint32_t *);
#define LOAD32 lsraw_test_read
#define SUBMIT lsraw_test_submit
#endif

/* Order RAM epoch loads around the device register on the Cortex-A7. */
static inline void clock_barrier(void) {
#ifdef __arm__
    __asm__ volatile("dmb sy" ::: "memory");
#endif
}

/* Same 54 MHz down-counter and 10 ms epoch as the HIL clock. A torn
 * sample costs one timing result. A delayed epoch interrupt can still
 * bias an estimate by one tick. Never wait for the counter to settle. */
static int clock_sample(uint32_t *us) {
    uint32_t reload=LOAD32(PRO_HIL_HW_TMR7_RELOAD_ADDR);
    uint32_t before=LOAD32(PRO_HIL_HW_TICK10MS_ADDR);
    clock_barrier();
    uint32_t cur=LOAD32(PRO_HIL_HW_TMR7_CUR_ADDR);
    clock_barrier();
    uint32_t after=LOAD32(PRO_HIL_HW_TICK10MS_ADDR);
    *us=after*10000u+(reload-cur)/54u;
    return reload==PRO_HIL_HW_TMR7_54MHZ_RELOAD && cur<=reload && before==after;
}

uint32_t gfx_pro_lsraw_observe_submit(uint32_t ctx,const uint32_t *pair) {
    if (pair[0]!=CONFIG || pair[1]!=RESULT) return SUBMIT(ctx,pair);
    uint32_t start,end;
    int valid=clock_sample(&start);
    uint32_t rc=SUBMIT(ctx,pair);
    valid &= clock_sample(&end);
    /* Unsigned difference also covers timer wrap. The stock driver waits
     * for a completion event. Discard zero or implausible intervals. */
    uint32_t dt=end-start;
    valid = valid && dt && dt<=30000000u;

    ProLsrawWatch *s=&g_pro_lsraw_watch;
    uint32_t seq=__atomic_load_n(&s->seq,__ATOMIC_RELAXED);
    if ((seq&1u) || !__atomic_compare_exchange_n(&s->seq,&seq,seq+1,0,
            __ATOMIC_ACQ_REL,__ATOMIC_RELAXED)) return rc;
    uint32_t flags=LOAD32(CONFIG);
    s->version=1;
    ++s->calls;
    s->stock_return=rc;
    s->result_ok_byte=LOAD32(RESULT)&255u;
    s->last_bytes=LOAD32(RESULT+0x18);
    s->clock_valid=valid;
    s->last_us=valid ? dt : 0;
    s->width=LOAD32(CONFIG+0x10);
    s->height=LOAD32(CONFIG+0x14);
    s->pitch_lanes=LOAD32(CONFIG+4);
    s->coded_width=LOAD32(CONFIG+8);
    s->mode=(flags>>16)&255u;
    s->lossless=flags&255u;
    s->budget_even=LOAD32(CONFIG+0x20);
    s->budget_odd=LOAD32(CONFIG+0x24);
    s->capacity=LOAD32(CONFIG+0x28);
    if (s->lossless) ++s->lossless_calls;
    else ++s->lossy_calls;
    if (rc && s->result_ok_byte && s->last_bytes && s->last_bytes<=s->capacity) {
        ++s->successes;
        if (s->last_bytes>s->max_bytes) s->max_bytes=s->last_bytes;
        if (valid) {
            if (!s->min_us || dt<s->min_us) s->min_us=dt;
            if (dt>s->max_us) s->max_us=dt;
        }
    } else ++s->failures;
    __atomic_store_n(&s->seq,seq+2,__ATOMIC_RELEASE);
    return rc;
}
