/* SPDX-License-Identifier: GPL-2.0-only */
/* The parts of the camera that pro_stack_series.c uses, for the host test. */
#include <stdint.h>
extern const char *PHOTO_NAME;
uint32_t RD(uint32_t a), RD8(uint32_t a);
uint16_t *plane_at(uint32_t a);
uint32_t stock_step(uint32_t *, uint32_t);
uint32_t stock_alloc(const void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, void *);
void stock_free(const void *, uint32_t, uint32_t, uint32_t);
const uint32_t *stock_block(const void *, uint32_t, uint32_t);
uint32_t stock_empty_cache(void), stock_key(uint32_t), stock_quiet(void);
uint32_t fs_mounted(uint32_t), fs_open(Answer, const char *, uint32_t);
void fs_read(Answer, uint32_t, uint32_t, void *), fs_close(Answer, uint32_t, uint32_t, uint32_t);
void fs_seek(Answer, uint32_t, uint32_t, uint32_t, uint32_t);
void lines_out(void *, uint32_t);
uint32_t model_free(void), model_mapped(uint32_t);
#define pro_card_free model_free
#define pro_sd_mapped model_mapped
#define JOB(task) (task)                                /* a host pointer does not fit in a word */
