/* SPDX-License-Identifier: GPL-2.0-only
 * The stages of NATURAL REPRO for a converted photo: the look's own file, unchanged, with its choice fixed.
 * It returns PRO_NATCOLOR_OFF for a marked block. Here that answer is this look, so nothing is shared
 * with a photo that is processed at the same time. */
#include "pro_natural_color_isp.h"
#include "pro_hdr_still.h"
#include "pro_picture.h"

#undef  PRO_NATCOLOR_OFF
#define PRO_NATCOLOR_OFF              PRO_NATCOLOR_REPRO
#define gfx_pro_natcolor_post_ccm     natcolor_conv_repro_ccm
#define gfx_pro_natcolor_post_tone    natcolor_conv_repro_tone
#define gfx_pro_natcolor_post_chroma  natcolor_conv_repro_chroma
#define pro_natcolor_srgb_u12         natcolor_conv_repro_srgb
#define pro_natcolor_wb_alpha_q10     natcolor_conv_repro_alpha
#define pro_natcolor_build_unity_lut  natcolor_conv_repro_lut
#define gfx_pro_tramp_natcolor_ccm    natcolor_conv_repro_unused_ccm
#define gfx_pro_tramp_natcolor_tone   natcolor_conv_repro_unused_tone
#define gfx_pro_tramp_natcolor_chroma natcolor_conv_repro_unused_chroma
#include "pro_natural_color_isp.c"
