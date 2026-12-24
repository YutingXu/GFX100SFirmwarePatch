/* SPDX-License-Identifier: GPL-2.0-only
 * Large memory for one photo, GFX100S 2.13. See docs/MEMORY.md.
 *
 * Only the photo worker calls this, for the photo it is working on. Nothing is reserved ahead, nothing stays
 * behind after the photo, and no key, power or sleep event leads here.
 * Nothing here retries or waits for memory to come free. A refusal must leave the ordinary photo. */
#ifndef GFX100S_PRO_MEMORY_H
#define GFX100S_PRO_MEMORY_H
#include <stdint.h>

/* Who borrows memory. */
enum { PRO_MEM_UHDR = 1, PRO_MEM_PREVIEW = 2 };

typedef struct { uint64_t pa; uint32_t size, cls; } ProMemBlock;
typedef struct { uint32_t va, handle; } ProMemWindow;

/* One 16 MB block for the life of one photo, under the photo's own stock tag, so stock frees it with the photo. */
uint32_t pro_mem_shot_take(uint32_t owner, const void *tag, uint32_t kind, ProMemBlock *b);
uint32_t pro_mem_shot_find(const void *tag, uint32_t kind, ProMemBlock *b);
void pro_mem_shot_give(uint32_t owner, const void *tag, uint32_t kind);

/* CPU view of size bytes. For a low block stock's mapper returns the address itself and takes no window. */
uint32_t pro_mem_open(uint32_t owner, const ProMemBlock *b, uint32_t size, uint32_t stock_owner, ProMemWindow *w);
void pro_mem_close(uint32_t owner, const ProMemBlock *b, uint32_t size, ProMemWindow *w);

/* Every fourth photo of a series has its RAW in memory group 0, below 0x80000000. No window shows
 * there when stock takes the place away, so its records are asked instead. Playback names addresses
 * there too, and not all of its uses can be seen in these records. That is enough for reading. Whoever writes must
 * also ask for stock's mark of a photo in work, as LIVE GND does (still_ours in pro_multiframe.c). */
typedef struct { uint32_t at, id, group, pa, pa_hi; } ProMemRow;   /* a row of the stock table, as it was found */
/* As pro_mem_shot_take, in memory group 0, which Clarity's own store never uses. Only while two thirds of the group
 * are free. Fills in the block's row for pro_mem_row_there. */
uint32_t pro_mem_shot_take_low(uint32_t owner, const void *tag, uint32_t kind, ProMemBlock *b, ProMemRow *r);
/* Ask before every picture row. 0: the place may already belong to someone else. */
uint32_t pro_mem_row_there(ProMemRow *r);
#endif
