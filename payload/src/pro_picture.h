/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PRO_PICTURE_H
#define PRO_PICTURE_H
#include <stdint.h>

/* DR800, area D-range, smooth skin and recipes for GFX100S 2.13.
 * Everything here edits the parameters stock gives its image processor.
 * No pixel is read or written by the CPU. */

typedef struct { int8_t warmth, tint, shadow, highlight, contrast, color; } ProRecipe;

uint32_t pro_picture_dr_ready(void);          /* fixed ISO 800 or higher, stills */
int32_t  pro_picture_dr_offset(uint32_t step, uint32_t prio, uint32_t prio_hh, int32_t stock);
uint32_t pro_picture_meter_gain(uint32_t param, int32_t offset);
uint32_t pro_picture_meter_step(uint32_t code, const uint8_t *meter);
void     pro_picture_tag(uint8_t *frame, const uint8_t *ae);
uint32_t pro_picture_pre(uint8_t *cfg);
void     pro_picture_post(uint8_t *out, uint8_t *cfg, uint32_t flags);
void     pro_picture_ccm(uint8_t *out, const uint8_t *cfg);
void     pro_picture_tone(const uint8_t *cfg, uint8_t *out);

/* NAME = VALUE lines, # comments. Returns the fields seen, 0 when anything is wrong. */
typedef struct { char name[11]; uint8_t limit; } ProField;
uint32_t pro_fields_parse(const ProField *fields, uint32_t count, const char *text, uint32_t len, int8_t *out);

uint32_t pro_recipe_parse(const char *text, uint32_t len, ProRecipe *out);
uint32_t pro_recipe_select(uint32_t option);  /* 1 = selected, 0 = keep the old choice */

/* pro_card_load.c. 0 in builds without a card reader, where every choice of a file is refused. */
extern const uint32_t g_pro_card_reader;

void gfx_pro_tramp_dr_offset(void);     /* 0x0239BE34 */
void gfx_pro_tramp_dr_tag(void);        /* 0x02314EEC */
void gfx_pro_tramp_meter_gain(void);    /* 0x024992D4 */
void gfx_pro_tramp_meter_step(void);    /* 0x024DD938 */
void gfx_pro_tramp_isp_params(void);    /* 0x0218D9A8 */
#endif
