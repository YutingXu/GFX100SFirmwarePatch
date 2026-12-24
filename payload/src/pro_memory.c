/* SPDX-License-Identifier: GPL-2.0-only
 * Large memory for one photo, GFX100S 2.13. See pro_memory.h and docs/MEMORY.md.
 * This file has no variables. Stock's own table is the only record of what we hold. */
#include "pro_memory.h"

#define RD(a)  (*(volatile const uint32_t *)(uintptr_t)(a))
#define RD8(a) (*(volatile const uint8_t *)(uintptr_t)(a))
#define FN(ret, addr, ...) ((ret (*)(__VA_ARGS__))(uintptr_t)(addr))
#define stock_alloc FN(uint32_t, 0x02293644u, const void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, void *)
#define stock_free  FN(void, 0x0229263Cu, const void *, uint32_t, uint32_t, uint32_t)
#define stock_block FN(const uint32_t *, 0x02291B7Cu, const void *, uint32_t, uint32_t)
#define stock_lane  FN(uint32_t, 0x02293B3Cu, const void *, uint32_t)
#define stock_unused FN(uint32_t, 0x0229347Cu, uint32_t, uint32_t, uint32_t)
#define stock_map   FN(uint32_t, 0x02312F18u, uint32_t, uint64_t, uint32_t, uint32_t, uint32_t *, uint32_t *)
#define stock_unmap FN(uint32_t, 0x02313520u, uint32_t, uint32_t *)
/* Writes changed lines back and empties the caches of all cores. Stock calls it from the photo steps, and
 * before it maps the window of a RAW. From a task only, with interrupts on. */
#define stock_empty_cache FN(uint32_t, 0x02312128u, void)

enum {
    RAW = 0x1b, SMALL = 0x2b,           /* stock classes: RAW planes, 16 MB blocks */
    ROWS = 512, ROWS_MAX = 448,         /* stock stops for good when its table is full */
    LOW_LEFT = 35,                      /* of 52 blocks in group 0: ours, and a third of the group in use */
    BLOCK = 1u << 24
};

/* Stock removes the row of a freed place under the lock its allocator takes, so before anyone else
 * can get the place. It moves the later rows down by one, lowest first. A search from the last known
 * row downward therefore never misses a row that is still there. The second pass is for writes of
 * another core that arrive in a different order.
 * The first word is the photo's tag with class and kind. Stock can use a tag again later.
 * Two changes leave the row standing. A memory mode change writes 0x0399B348 first. Playback's full
 * layout covers 0x2A69C000 to 0x7FFFFFFF: before it maps that, stock's memory manager notes 7 for
 * Playback, and 1 again when it leaves. 0x03B9FDE7 tells the full layout from the small one and keeps
 * its value afterwards, so it only counts together with the 7. */
uint32_t pro_mem_row_there(ProMemRow *r) {
    const uint32_t low = !r->pa_hi && r->pa < 0x80000000u;
    if (RD8(0x0399B348u) || RD8(0x02FECD64u) <= 8u || (low && RD(0x01878010u) == 7u && RD8(0x03B9FDE7u))) return 0;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        for (uint32_t n = r->at + 1u; n--;) {
            volatile const uint32_t *row = (volatile const uint32_t *)(uintptr_t)(0x0399FBD0u + n * 56u);
            if (row[0] == r->id && (row[2] & 255u) == r->group && row[4] == r->pa && row[5] == r->pa_hi) { r->at = n; return 1; }
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }
    return 0;
}

uint32_t pro_mem_open(uint32_t owner, const ProMemBlock *b, uint32_t size, uint32_t stock_owner, ProMemWindow *w) {
    (void)owner;
    w->va = w->handle = 0;
    if (size > b->size || stock_map(stock_owner, b->pa, size, 0, &w->va, &w->handle) || !w->handle || !w->va) {
        w->va = w->handle = 0;
        return 0;
    }
    /* Stock empties the cache before it maps a window (0x012B9360). Low memory needs no window, so do it here. */
    if (b->pa < 0x86000000u) (void)stock_empty_cache();
    return 1;
}
void pro_mem_close(uint32_t owner, const ProMemBlock *b, uint32_t size, ProMemWindow *w) {
    (void)owner; (void)b; (void)size;
    if (!w->handle) return;             /* a second close does nothing */
    /* Nothing of ours may stay behind. A changed line would later land in the memory of the next owner. */
    (void)stock_empty_cache();
    (void)stock_unmap(w->handle, &w->va);
    w->va = w->handle = 0;
}

uint32_t pro_mem_shot_find(const void *tag, uint32_t kind, ProMemBlock *b) {
    const uint32_t *d = stock_block(tag, SMALL, kind);
    if (!d) return 0;
    b->pa = (uint64_t)d[3] << 32 | d[2];
    b->size = BLOCK;
    b->cls = SMALL;
    return 1;
}
void pro_mem_shot_give(uint32_t owner, const void *tag, uint32_t kind) {
    (void)owner;
    stock_free(tag, SMALL, kind, BLOCK);
}
/* Stock gives a photo's JPEG to the memory group after the one of its RAW. A RAW in the low group needs no
 * window, and then ours must not need one either: stock skips its window reset while any is open. */
static uint32_t raw_is_low(const void *tag) {
    const uint32_t key = *(const uint16_t *)tag | RAW << 16;
    volatile const uint32_t *r = (volatile const uint32_t *)(uintptr_t)0x0399FBD0u;
    for (uint32_t n = 0; n < ROWS; ++n, r += 14)
        if ((r[0] & 0xffffffu) == key) return !r[5] && r[4] < 0x86000000u;
    return 0;
}
uint32_t pro_mem_shot_take(uint32_t owner, const void *tag, uint32_t kind, ProMemBlock *b) {
    pro_mem_shot_give(owner, tag, kind);        /* a second render of one photo replaces the first */
    if (RD(0x039A6D3Cu) >= ROWS_MAX ||
        stock_alloc(tag, SMALL, kind, BLOCK, 1, raw_is_low(tag) ? 0u : stock_lane(tag, SMALL), 0) != 1u) return 0;
    if (pro_mem_shot_find(tag, kind, b)) return 1;
    pro_mem_shot_give(owner, tag, kind);
    return 0;
}
uint32_t pro_mem_shot_take_low(uint32_t owner, const void *tag, uint32_t kind, ProMemBlock *b, ProMemRow *r) {
    pro_mem_shot_give(owner, tag, kind);
    if (RD(0x039A6D3Cu) >= ROWS_MAX || stock_unused(SMALL, 0, 0) < LOW_LEFT ||
        stock_alloc(tag, SMALL, kind, BLOCK, 1, 0, 0) != 1u) return 0;
    const uint32_t id = *(const uint16_t *)tag | SMALL << 16 | kind << 24;
    if (pro_mem_shot_find(tag, kind, b) && !(b->pa >> 32) && b->pa < 0x86000000u) {
        *r = (ProMemRow){ROWS - 1u, id, 0, (uint32_t)b->pa, 0};
        if (pro_mem_row_there(r)) return 1;
    }
    pro_mem_shot_give(owner, tag, kind);
    return 0;
}
