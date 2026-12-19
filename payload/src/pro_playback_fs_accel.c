/*
 * GFX100S 2.13 Playback Accelerator, Safe FS Cache Expander & Pro-Style
 * Toggleable Playback Focus-Box Overlay.
 *
 * Build target: ARMv7-A Cortex-A7 freestanding with `-mfpu=vfpv3-d16`
 * (pure integer implementation -> ZERO VFP/NEON/D16..D31 registers touched,
 * 100% ThreadX VFP-D16 context-switch safe, zero dynamic malloc, ASan/UBSan clean).
 */

#include "pro_playback_fs_accel.h"
#include "pro_ab_slots.h"
#ifndef PRO_SHARED_STATE
#if defined(__arm__) && !defined(PRO_PB_HOST_TEST)
#define PRO_SHARED_STATE __attribute__((section(".pro_shared_state")))
#else
#define PRO_SHARED_STATE
#endif
#endif

/* Compile-time verification of the 768 MiB Upper-SDRAM map (0x1_0000_0000..0x1_3000_0000) */
_Static_assert((PRO_PB_SCREEN_POOL_BASE & 63ULL) == 0ULL, "screen pool must be 64B aligned");
_Static_assert((PRO_PB_ROI_POOL_BASE & 63ULL) == 0ULL, "roi pool must be 64B aligned");
_Static_assert((PRO_PB_STREAM_POOL_BASE & 63ULL) == 0ULL, "stream pool must be 64B aligned");
_Static_assert((PRO_FS_SLOT1_POOL_BASE & 63ULL) == 0ULL, "fs slot1 pool must be 64B aligned");
_Static_assert((PRO_FS_SLOT2_POOL_BASE & 63ULL) == 0ULL, "fs slot2 pool must be 64B aligned");
_Static_assert((PRO_PB_SCREEN_BYTES & 63u) == 0u, "screen frame stride must be 64B aligned");
_Static_assert(PRO_PB_META_POOL_BASE < PRO_PB_UPPER_LIMIT, "768 MiB pool must fit below 0x1_3000_0000");
_Static_assert(PRO_PB_UPPER_LIMIT <= 0x16B000000ULL, "must stay strictly below stock still/movie SDRAM");

/* ============================================================================
 * Platform Memory Barrier & Freestanding Helpers
 * ============================================================================ */

static inline void pb_dmb_ish(void) {
#if defined(__arm__)
    __asm__ volatile("dmb ish" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline void pb_cpu_yield(void) {
#if defined(__arm__)
    __asm__ volatile("yield" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

/* Bounded CAS spinlock protecting hash tables, lru_clock, and in_flight slots. */
static inline i32 pb_lock(ProPlaybackCache *c) {
    for (u32 spin = 0u; spin < 100000u; ++spin) {
        u32 expected = 0u;
        if (__atomic_compare_exchange_n(&c->lock_word, &expected, 1u, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            return 1;
        }
        pb_cpu_yield();
    }
    return 0;
}

static inline void pb_unlock(ProPlaybackCache *c) {
    __atomic_store_n(&c->lock_word, 0u, __ATOMIC_RELEASE);
}

static void pb_memzero(void *dst, u32 n) {
    u8 *p = (u8 *)dst;
    for (u32 i = 0u; i < n; ++i) p[i] = 0u;
}

static void pb_memcpy(void *dst, const void *src, u32 n) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    for (u32 i = 0u; i < n; ++i) d[i] = s[i];
}

/* XP4 straight-alpha ABGR8888 pixel: byte0=A, byte1=B, byte2=G, byte3=R */
static inline u32 pb_abgr(u8 r, u8 g, u8 b, u8 a) {
    return (u32)a | ((u32)b << 8) | ((u32)g << 16) | ((u32)r << 24);
}

static inline u16 rd_u16_le(const u8 *p) {
    return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

static inline u16 rd_u16_be(const u8 *p) {
    return (u16)(((u16)p[0] << 8) | (u16)p[1]);
}

static inline u32 rd_u32_le(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline u32 rd_u32_be(const u8 *p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static inline u16 rd_u16_endian(const u8 *p, u8 big_endian) {
    return big_endian ? rd_u16_be(p) : rd_u16_le(p);
}

static inline u32 rd_u32_endian(const u8 *p, u8 big_endian) {
    return big_endian ? rd_u32_be(p) : rd_u32_le(p);
}

static inline i32 span_ok(u64 base, u64 need, u64 limit) {
    return (base <= limit && need <= (limit - base)) ? 1 : 0;
}

/* ============================================================================
 * 1. Safe FS Cache Expansion Descriptor & Installer
 * ============================================================================ */

i32 gfx_pro_fs_cache_plan_build(u8 slot_index,
                                u8 fat_slots,
                                u8 dir_slots,
                                u32 cluster_bytes,
                                u64 backing_pa,
                                u64 backing_cap_bytes,
                                ProFsCachePlan *out_plan) {
    if (!out_plan) return -1;
    if (slot_index > 1u) return -2;
    if (fat_slots < GFX_FS_STOCK_FAT_SLOTS || fat_slots > GFX_FS_PRO_FAT_SLOTS) return -3;
    if (dir_slots < GFX_FS_STOCK_DIR_SLOTS || dir_slots > GFX_FS_PRO_DIR_SLOTS) return -4;
    if (cluster_bytes < 512u || (cluster_bytes & 511u) != 0u) return -5;
    if (backing_pa == 0ULL || (backing_pa & 63ULL) != 0ULL) return -6;

    /* Exact GFX100S 2.13 FS cache math verified @ 0x00E3DDAC / 0x00E3DDDC / 0x00E42580 */
    u32 dir_blk = (cluster_bytes < GFX_FS_DIR_BLOCK_MAX_BYTES)
                      ? cluster_bytes
                      : GFX_FS_DIR_BLOCK_MAX_BYTES;
    u64 fat_bytes = (u64)GFX_FS_CACHE_HDR_BYTES +
                    (u64)fat_slots * ((u64)GFX_FS_FAT_BLOCK_BYTES + (u64)GFX_FS_CACHE_ENTRY_OH_BYTES);
    /* 0x00E3A47C aligns Cache 1 start to ((fat_bytes & ~3) + 4) */
    u64 fat_aligned = (fat_bytes & ~3ULL) + 4ULL;
    u64 dir_bytes = (u64)GFX_FS_CACHE_HDR_BYTES +
                    (u64)dir_slots * ((u64)dir_blk + (u64)GFX_FS_CACHE_ENTRY_OH_BYTES);
    u64 total = (fat_aligned + dir_bytes + 63ULL) & ~63ULL;

    if (total > backing_cap_bytes || total > 0x10000000ULL) return -7;

    pb_memzero(out_plan, (u32)sizeof(*out_plan));
    out_plan->slot_index = slot_index;
    out_plan->fat_slots = fat_slots;
    out_plan->dir_slots = dir_slots;
    out_plan->preserve_sync_close = 1u;
    out_plan->fat_block_bytes = GFX_FS_FAT_BLOCK_BYTES;
    out_plan->dir_block_bytes = dir_blk;
    out_plan->fat_pool_bytes = (u32)fat_aligned;
    out_plan->dir_pool_bytes = (u32)dir_bytes;
    out_plan->total_pool_bytes = (u32)total;
    out_plan->backing_pa = backing_pa;
    out_plan->fw_cnt_table_addr = (slot_index == 0u)
                                      ? GFX_FS_SLOT1_CACHE_CNT_ADDR
                                      : GFX_FS_SLOT2_CACHE_CNT_ADDR;
    return 0;
}

i32 gfx_pro_fs_cache_apply_table(const ProFsCachePlan *plan, u8 out_cnt_pair[2]) {
    if (!plan || !out_cnt_pair) return -1;
    if (plan->slot_index > 1u || plan->preserve_sync_close != 1u) return -2;
    if (plan->fat_slots < GFX_FS_STOCK_FAT_SLOTS || plan->fat_slots > GFX_FS_PRO_FAT_SLOTS) return -3;
    if (plan->dir_slots < GFX_FS_STOCK_DIR_SLOTS || plan->dir_slots > GFX_FS_PRO_DIR_SLOTS) return -4;
    if ((plan->backing_pa & 63ULL) != 0ULL || plan->total_pool_bytes == 0u) return -5;

    out_cnt_pair[0] = plan->fat_slots;
    out_cnt_pair[1] = plan->dir_slots;
    pb_dmb_ish();
    return 0;
}

/* ============================================================================
 * 2. Stock MakerNote AF / Face / Eye Parser (JPG APP1 & RAF Embedded JPEG)
 * ============================================================================ */

__attribute__((noinline))
static void parse_fujifilm_makernote(const u8 *mn, u32 mn_len, ProPbFocusMeta *meta) {
    /* Stock MakerNote header: "Stock" (8B) + little-endian IFD0 offset (4B) */
    if (!mn || mn_len < 14u) return;
    if (mn[0] != 'F' || mn[1] != 'U' || mn[2] != 'J' || mn[3] != 'I' ||
        mn[4] != 'F' || mn[5] != 'I' || mn[6] != 'L' || mn[7] != 'M') {
        return;
    }

    u32 ifd_off = rd_u32_le(mn + 8u);
    if (ifd_off < 12u || !span_ok((u64)ifd_off, 2ULL, (u64)mn_len)) return;

    u16 n_entries = rd_u16_le(mn + ifd_off);
    if (n_entries > 256u) n_entries = 256u;

    /* Zero-copy pointers into validated mn[] spans (keeps stack < 120 B!) */
    const u8 *p_4201 = 0;
    u16 typ_4201 = 0u;
    u8  n_elem_types = 0u;

    const u8 *p_4203 = 0;
    u8  n_elem_pos = 0u;
    u8  has_4200 = 0u;
    u16 n_elem_4200 = 0u;

    const u8 *p_4103 = 0;
    u8  n_face_pos = 0u;
    u8  has_4100 = 0u;
    u16 n_face_4100 = 0u;

    u8  has_sel_4282 = 0u;
    u16 sel_box[4] = {0u, 0u, 0u, 0u};

    for (u32 i = 0u; i < (u32)n_entries; ++i) {
        u64 e_off = (u64)ifd_off + 2ULL + (u64)i * 12ULL;
        if (!span_ok(e_off, 12ULL, (u64)mn_len)) break;
        const u8 *e = mn + (u32)e_off;
        u16 tag = rd_u16_le(e + 0u);
        u16 typ = rd_u16_le(e + 2u);
        u32 cnt = rd_u32_le(e + 4u);
        u32 val_or_off = rd_u32_le(e + 8u);

        u32 elem_sz = 0u;
        if (typ == 1u || typ == 2u || typ == 7u) elem_sz = 1u;
        else if (typ == 3u || typ == 8u) elem_sz = 2u;
        else if (typ == 4u || typ == 9u) elem_sz = 4u;
        else if (typ == 5u || typ == 10u) elem_sz = 8u;
        else continue;

        u64 byte_len = (u64)cnt * (u64)elem_sz;
        const u8 *vptr = 0;
        if (byte_len <= 4ULL) {
            vptr = e + 8u;
        } else {
            if (!span_ok((u64)val_or_off, byte_len, (u64)mn_len)) continue;
            vptr = mn + val_or_off;
        }

        if (tag == FUJI_MN_TAG_FOCUS_MODE && typ == 3u && cnt >= 1u) {
            u16 fm = rd_u16_le(vptr);
            meta->focus_mode = (fm <= 255u) ? (u8)fm : 1u;
        } else if (tag == FUJI_MN_TAG_AF_MODE && typ == 3u && cnt >= 1u) {
            meta->af_mode = rd_u16_le(vptr);
        } else if (tag == FUJI_MN_TAG_FOCUS_PIXEL && typ == 3u && cnt >= 2u) {
            meta->focus_x = rd_u16_le(vptr + 0u);
            meta->focus_y = rd_u16_le(vptr + 2u);
            meta->has_focus_pixel = 1u;
        } else if (tag == FUJI_MN_TAG_FOCUS_SETTINGS && (typ == 4u || typ == 3u) && cnt >= 1u) {
            u32 fs = (typ == 4u) ? rd_u32_le(vptr) : (u32)rd_u16_le(vptr);
            meta->focus_settings = fs;
            /* Extract AF point size hint from bits [15:12] / AF mode */
            u8 sz_hint = (u8)((fs >> 12) & 0x7u);
            if (sz_hint >= 1u && sz_hint <= 6u) meta->af_point_size = sz_hint;
        } else if (tag == FUJI_MN_TAG_FACES_DETECTED && typ == 3u && cnt >= 1u) {
            n_face_4100 = rd_u16_le(vptr);
            has_4100 = 1u;
        } else if (tag == FUJI_MN_TAG_FACE_POSITIONS && typ == 3u && cnt >= 4u) {
            u32 nbox = cnt / 4u;
            if (nbox > PRO_PB_MAX_FACE_BOXES) nbox = PRO_PB_MAX_FACE_BOXES;
            p_4103 = vptr;
            n_face_pos = (u8)nbox;
        } else if (tag == FUJI_MN_TAG_NUM_FACE_ELEMENTS && typ == 3u && cnt >= 1u) {
            n_elem_4200 = rd_u16_le(vptr);
            has_4200 = 1u;
        } else if (tag == FUJI_MN_TAG_FACE_ELEMENT_TYPES && (typ == 3u || typ == 1u) && cnt >= 1u) {
            u32 nc = (cnt > PRO_PB_MAX_FACE_BOXES) ? PRO_PB_MAX_FACE_BOXES : cnt;
            p_4201 = vptr;
            typ_4201 = typ;
            n_elem_types = (u8)nc;
        } else if (tag == FUJI_MN_TAG_FACE_ELEMENT_POS && typ == 3u && cnt >= 4u) {
            u32 nbox = cnt / 4u;
            if (nbox > PRO_PB_MAX_FACE_BOXES) nbox = PRO_PB_MAX_FACE_BOXES;
            p_4203 = vptr;
            n_elem_pos = (u8)nbox;
        } else if (tag == FUJI_MN_TAG_FACE_ELEMENT_SEL &&
                   ((typ == 7u && cnt >= 8u) || (typ == 3u && cnt >= 4u))) {
            sel_box[0] = rd_u16_le(vptr + 0u);
            sel_box[1] = rd_u16_le(vptr + 2u);
            sel_box[2] = rd_u16_le(vptr + 4u);
            sel_box[3] = rd_u16_le(vptr + 6u);
            has_sel_4282 = 1u;
        }
    }

    /* Suppress bogus (0,0) FocusPixel when AFMode is 0 (MF / non-AF frames) */
    if (meta->has_focus_pixel && meta->af_mode == 0u &&
        meta->focus_x == 0u && meta->focus_y == 0u) {
        meta->has_focus_pixel = 0u;
    }

    /* Stream directly into meta->boxes[]: prefer 0x4203 (Face+Eye), else fall back to 0x4103 */
    meta->face_count = 0u;
    meta->eye_count = 0u;
    meta->selected_idx = 0xFFu;

    if (p_4203 && n_elem_pos > 0u && (!has_4200 || n_elem_4200 > 0u)) {
        u8 lim = n_elem_pos;
        if (has_4200 && n_elem_4200 < (u16)lim) lim = (u8)n_elem_4200;
        for (u8 b = 0u; b < lim; ++b) {
            const u8 *p = p_4203 + (u32)b * 8u;
            u16 top = rd_u16_le(p + 0u), left = rd_u16_le(p + 2u);
            u16 bot = rd_u16_le(p + 4u), right = rd_u16_le(p + 6u);
            if (right <= left || bot <= top) continue;
            u8 kind = PRO_PB_ELEM_FACE;
            if (p_4201 && b < n_elem_types) {
                u16 t = (typ_4201 == 3u) ? rd_u16_le(p_4201 + (u32)b * 2u) : (u16)p_4201[b];
                if (t == 2u) kind = PRO_PB_ELEM_LEFT_EYE;
                else if (t == 3u) kind = PRO_PB_ELEM_RIGHT_EYE;
                else kind = PRO_PB_ELEM_FACE;
            }
            u8 idx = meta->face_count;
            if (idx >= PRO_PB_MAX_FACE_BOXES) break;
            meta->boxes[idx].left = left;
            meta->boxes[idx].top = top;
            meta->boxes[idx].right = right;
            meta->boxes[idx].bottom = bot;
            meta->boxes[idx].kind = kind;
            meta->boxes[idx].selected = 0u;
            if (kind == PRO_PB_ELEM_LEFT_EYE || kind == PRO_PB_ELEM_RIGHT_EYE) {
                meta->eye_count++;
            }
            if (has_sel_4282 &&
                top == sel_box[0] && left == sel_box[1] &&
                bot == sel_box[2] && right == sel_box[3]) {
                meta->boxes[idx].selected = 1u;
                meta->selected_idx = idx;
            }
            meta->face_count++;
        }
    } else if (p_4103 && n_face_pos > 0u && (!has_4100 || n_face_4100 > 0u)) {
        u8 lim = n_face_pos;
        if (has_4100 && n_face_4100 < (u16)lim) lim = (u8)n_face_4100;
        for (u8 b = 0u; b < lim; ++b) {
            const u8 *p = p_4103 + (u32)b * 8u;
            u16 top = rd_u16_le(p + 0u), left = rd_u16_le(p + 2u);
            u16 bot = rd_u16_le(p + 4u), right = rd_u16_le(p + 6u);
            if (right <= left || bot <= top) continue;
            u8 idx = meta->face_count;
            if (idx >= PRO_PB_MAX_FACE_BOXES) break;
            meta->boxes[idx].left = left;
            meta->boxes[idx].top = top;
            meta->boxes[idx].right = right;
            meta->boxes[idx].bottom = bot;
            meta->boxes[idx].kind = PRO_PB_ELEM_FACE;
            meta->boxes[idx].selected = (idx == 0u) ? 1u : 0u;
            if (idx == 0u) meta->selected_idx = 0u;
            meta->face_count++;
        }
    }

    /* If 0x4282 didn't explicitly match an element, mark eye/face containing FocusPixel as selected */
    if (meta->selected_idx == 0xFFu && meta->has_focus_pixel && meta->face_count > 0u) {
        for (u8 b = 0u; b < meta->face_count; ++b) {
            const ProPbFaceBox *bx = &meta->boxes[b];
            if ((bx->kind == PRO_PB_ELEM_LEFT_EYE || bx->kind == PRO_PB_ELEM_RIGHT_EYE) &&
                meta->focus_x >= bx->left && meta->focus_x <= bx->right &&
                meta->focus_y >= bx->top && meta->focus_y <= bx->bottom) {
                meta->boxes[b].selected = 1u;
                meta->selected_idx = b;
                break;
            }
        }
        if (meta->selected_idx == 0xFFu) {
            for (u8 b = 0u; b < meta->face_count; ++b) {
                const ProPbFaceBox *bx = &meta->boxes[b];
                if (meta->focus_x >= bx->left && meta->focus_x <= bx->right &&
                    meta->focus_y >= bx->top && meta->focus_y <= bx->bottom) {
                    meta->boxes[b].selected = 1u;
                    meta->selected_idx = b;
                    break;
                }
            }
        }
    }
}

__attribute__((noinline))
static i32 parse_exif_tiff(const u8 *tiff, u32 tiff_len, ProPbFocusMeta *meta) {
    if (!tiff || tiff_len < 10u) return -10;
    u8 be = 0u;
    if (tiff[0] == 'I' && tiff[1] == 'I') be = 0u;
    else if (tiff[0] == 'M' && tiff[1] == 'M') be = 1u;
    else return -11;

    if (rd_u16_endian(tiff + 2u, be) != 42u) return -12;
    u32 ifd0_off = rd_u32_endian(tiff + 4u, be);
    if (ifd0_off < 8u || !span_ok((u64)ifd0_off, 2ULL, (u64)tiff_len)) return -13;

    u16 n0 = rd_u16_endian(tiff + ifd0_off, be);
    if (n0 > 256u) n0 = 256u;

    u32 exif_ifd_off = 0u;
    for (u32 i = 0u; i < (u32)n0; ++i) {
        u64 e_off = (u64)ifd0_off + 2ULL + (u64)i * 12ULL;
        if (!span_ok(e_off, 12ULL, (u64)tiff_len)) break;
        const u8 *e = tiff + (u32)e_off;
        u16 tag = rd_u16_endian(e + 0u, be);
        u16 typ = rd_u16_endian(e + 2u, be);
        u32 cnt = rd_u32_endian(e + 4u, be);
        if (tag == 0x0112u && typ == 3u && cnt == 1u) {
            u16 ori = rd_u16_endian(e + 8u, be);
            if (ori >= 1u && ori <= 8u) meta->orientation = (u8)ori;
        } else if (tag == 0x0100u && cnt == 1u && (typ == 3u || typ == 4u)) {
            u32 w = (typ == 3u) ? (u32)rd_u16_endian(e + 8u, be) : rd_u32_endian(e + 8u, be);
            if (w > 0u && w <= 65535u) meta->img_w = (u16)w;
        } else if (tag == 0x0101u && cnt == 1u && (typ == 3u || typ == 4u)) {
            u32 h = (typ == 3u) ? (u32)rd_u16_endian(e + 8u, be) : rd_u32_endian(e + 8u, be);
            if (h > 0u && h <= 65535u) meta->img_h = (u16)h;
        } else if (tag == 0x8769u && typ == 4u && cnt == 1u) {
            exif_ifd_off = rd_u32_endian(e + 8u, be);
        }
    }

    if (exif_ifd_off >= 8u && span_ok((u64)exif_ifd_off, 2ULL, (u64)tiff_len)) {
        u16 ne = rd_u16_endian(tiff + exif_ifd_off, be);
        if (ne > 256u) ne = 256u;
        for (u32 i = 0u; i < (u32)ne; ++i) {
            u64 e_off = (u64)exif_ifd_off + 2ULL + (u64)i * 12ULL;
            if (!span_ok(e_off, 12ULL, (u64)tiff_len)) break;
            const u8 *e = tiff + (u32)e_off;
            u16 tag = rd_u16_endian(e + 0u, be);
            u16 typ = rd_u16_endian(e + 2u, be);
            u32 cnt = rd_u32_endian(e + 4u, be);
            if (tag == 0xA002u && cnt == 1u && (typ == 3u || typ == 4u)) {
                u32 w = (typ == 3u) ? (u32)rd_u16_endian(e + 8u, be) : rd_u32_endian(e + 8u, be);
                if (w > 0u && w <= 65535u) meta->img_w = (u16)w;
            } else if (tag == 0xA003u && cnt == 1u && (typ == 3u || typ == 4u)) {
                u32 h = (typ == 3u) ? (u32)rd_u16_endian(e + 8u, be) : rd_u32_endian(e + 8u, be);
                if (h > 0u && h <= 65535u) meta->img_h = (u16)h;
            } else if (tag == 0x927Cu && (typ == 7u || typ == 1u) && cnt >= 14u) {
                u32 mn_off = rd_u32_endian(e + 8u, be);
                if (mn_off >= 8u && span_ok((u64)mn_off, (u64)cnt, (u64)tiff_len)) {
                    parse_fujifilm_makernote(tiff + mn_off, cnt, meta);
                }
            }
        }
    }

    meta->valid = 1u;
    return 0;
}

i32 gfx_pro_play_parse_makernote_af(const u8 *file_bytes,
                                    u32 file_len,
                                    ProPbFocusMeta *out_meta) {
    if (!file_bytes || !out_meta || file_len < 16u) return -1;

    pb_memzero(out_meta, (u32)sizeof(*out_meta));
    out_meta->orientation = 1u;
    out_meta->af_point_size = 2u;
    out_meta->selected_idx = 0xFFu;

    const u8 *jpg = file_bytes;
    u32 jpg_len = file_len;

    /* Detect Stock .RAF container ("FUJIFILMCCD-RAW ") and jump to embedded JPEG @ +0x54 */
    static const char kRafMagic[17] = "FUJIFILMCCD-RAW ";
    u8 is_raf = 1u;
    for (u32 i = 0u; i < 16u; ++i) {
        if (file_bytes[i] != (u8)kRafMagic[i]) {
            is_raf = 0u;
            break;
        }
    }
    if (is_raf) {
        if (file_len < 0x60u) return -2;
        u32 emb_off = rd_u32_be(file_bytes + 0x54u);
        u32 emb_len = rd_u32_be(file_bytes + 0x58u);
        if (emb_len < 16u || !span_ok((u64)emb_off, (u64)emb_len, (u64)file_len)) return -3;
        jpg = file_bytes + emb_off;
        jpg_len = emb_len;
        out_meta->is_raf = 1u;
    }

    /* Validate JPEG SOI marker FF D8 */
    if (jpg_len < 4u || jpg[0] != 0xFFu || jpg[1] != 0xD8u) return -4;

    u32 pos = 2u;
    u8 found_exif = 0u;
    for (u32 seg = 0u; seg < 64u && pos + 4u <= jpg_len; ++seg) {
        /* Skip fill 0xFF bytes */
        while (pos < jpg_len && jpg[pos] == 0xFFu) pos++;
        if (pos >= jpg_len) break;
        u8 marker = jpg[pos++];
        if (marker == 0xD9u || marker == 0xDAu) break; /* EOI / SOS */
        if (marker >= 0xD0u && marker <= 0xD8u) continue; /* standalone RST/SOI */
        if (!span_ok((u64)pos, 2ULL, (u64)jpg_len)) break;

        u16 seg_len = rd_u16_be(jpg + pos);
        if (seg_len < 2u || !span_ok((u64)pos, (u64)seg_len, (u64)jpg_len)) break;
        const u8 *payload = jpg + pos + 2u;
        u32 pay_len = (u32)seg_len - 2u;

        /* SOF0 / SOF1 / SOF2 fallback for image dimensions if EXIF omits PixelX/YDimension */
        if ((marker == 0xC0u || marker == 0xC1u || marker == 0xC2u) && pay_len >= 7u) {
            u16 h = rd_u16_be(payload + 1u);
            u16 w = rd_u16_be(payload + 3u);
            if (out_meta->img_w == 0u && w > 0u) out_meta->img_w = w;
            if (out_meta->img_h == 0u && h > 0u) out_meta->img_h = h;
        } else if (marker == 0xE1u && pay_len >= 16u && !found_exif) {
            if (payload[0] == 'E' && payload[1] == 'x' && payload[2] == 'i' &&
                payload[3] == 'f' && payload[4] == 0u && payload[5] == 0u) {
                if (parse_exif_tiff(payload + 6u, pay_len - 6u, out_meta) == 0) {
                    found_exif = 1u;
                }
            }
        }
        pos += (u32)seg_len;
    }

    if (!found_exif) return -5;
    /* Default GFX100S 102 MP full-res fallback if EXIF/SOF lacked dimensions */
    if (out_meta->img_w == 0u || out_meta->img_h == 0u) {
        out_meta->img_w = 11648u;
        out_meta->img_h = 8736u;
    }
    return 0;
}

/* ============================================================================
 * 3. Coordinate Projection (EXIF Orientation + Zoom/Pan Crop + OSD Viewport)
 * ============================================================================ */

static void orient_point(i32 x, i32 y, i32 w, i32 h, u8 ori, i32 *ox, i32 *oy) {
    switch (ori) {
        case 2u: *ox = w - 1 - x; *oy = y; break;
        case 3u: *ox = w - 1 - x; *oy = h - 1 - y; break;
        case 4u: *ox = x;         *oy = h - 1 - y; break;
        case 5u: *ox = y;         *oy = x; break;
        case 6u: *ox = h - 1 - y; *oy = x; break;        /* 90 deg CW (portrait) */
        case 7u: *ox = h - 1 - y; *oy = w - 1 - x; break;
        case 8u: *ox = y;         *oy = w - 1 - x; break;/* 90 deg CCW (portrait) */
        default: *ox = x;         *oy = y; break;
    }
}

/* Pure 32-bit symmetric round-half-away-from-zero (emits ARMv7 sdiv, 0 libgcc!) */
static inline i32 div_round_sym_i32(i32 num, i32 den) {
    i32 half = den >> 1;
    return (num >= 0) ? ((num + half) / den) : ((num - half) / den);
}

i32 gfx_pro_play_project_rect(const ProPbFocusMeta *meta,
                              const ProPbViewport *vp,
                              i32 src_x0, i32 src_y0, i32 src_x1, i32 src_y1,
                              ProPbOsdRect *out_rect) {
    if (!meta || !vp || !out_rect) return 0;
    if (meta->img_w == 0u || meta->img_h == 0u) return 0;
    if (vp->vp_w == 0u || vp->vp_h == 0u || vp->fb_w == 0u || vp->fb_h == 0u) return 0;
    if (vp->vp_w > 4096u || vp->vp_h > 4096u || vp->fb_w > 4096u || vp->fb_h > 4096u ||
        vp->vp_x > 4096u || vp->vp_y > 4096u) {
        return 0;
    }

    i32 w = (i32)meta->img_w;
    i32 h = (i32)meta->img_h;
    u8 ori = (meta->orientation >= 1u && meta->orientation <= 8u) ? meta->orientation : 1u;

    /* Normalize and reject source rects completely outside [0..w-1, 0..h-1] */
    i32 sx0 = src_x0, sy0 = src_y0, sx1 = src_x1, sy1 = src_y1;
    if (sx1 < sx0) { i32 t = sx0; sx0 = sx1; sx1 = t; }
    if (sy1 < sy0) { i32 t = sy0; sy0 = sy1; sy1 = t; }
    if (sx1 < 0 || sy1 < 0 || sx0 >= w || sy0 >= h) {
        out_rect->visible = 0u;
        return 0;
    }
    if (sx0 < 0) sx0 = 0;
    if (sy0 < 0) sy0 = 0;
    if (sx1 >= w) sx1 = w - 1;
    if (sy1 >= h) sy1 = h - 1;

    /* Transform corners through EXIF orientation */
    i32 ox0, oy0, ox1, oy1;
    orient_point(sx0, sy0, w, h, ori, &ox0, &oy0);
    orient_point(sx1, sy1, w, h, ori, &ox1, &oy1);
    if (ox1 < ox0) { i32 t = ox0; ox0 = ox1; ox1 = t; }
    if (oy1 < oy0) { i32 t = oy0; oy0 = oy1; oy1 = t; }

    i32 disp_w = (ori >= 5u) ? h : w;
    i32 disp_h = (ori >= 5u) ? w : h;

    i32 cx = (vp->crop_x > 65535u) ? 65535 : (i32)vp->crop_x;
    i32 cy = (vp->crop_y > 65535u) ? 65535 : (i32)vp->crop_y;
    i32 cw = (vp->crop_w > 0u) ? ((vp->crop_w > 65535u) ? 65535 : (i32)vp->crop_w) : disp_w;
    i32 ch = (vp->crop_h > 0u) ? ((vp->crop_h > 65535u) ? 65535 : (i32)vp->crop_h) : disp_h;
    if (cw <= 0 || ch <= 0) return 0;

    /* Reject if completely outside active zoom/pan crop */
    if (ox1 < cx || ox0 >= cx + cw || oy1 < cy || oy0 >= cy + ch) {
        out_rect->visible = 0u;
        return 0;
    }

    /* Project onto OSD viewport pixels using overflow-free 32-bit symmetric rounding:
     * |ox - cx| <= 65535 and vp_w <= 4096 => |num| + cw/2 <= 268,464,127 << INT32_MAX. */
    i32 vpx = (i32)vp->vp_x;
    i32 vpy = (i32)vp->vp_y;
    i32 vpw = (i32)vp->vp_w;
    i32 vph = (i32)vp->vp_h;
    i32 px0 = vpx + div_round_sym_i32((ox0 - cx) * vpw, cw);
    i32 py0 = vpy + div_round_sym_i32((oy0 - cy) * vph, ch);
    i32 px1 = vpx + div_round_sym_i32((ox1 - cx) * vpw, cw);
    i32 py1 = vpy + div_round_sym_i32((oy1 - cy) * vph, ch);

    /* Clip to viewport & framebuffer */
    i32 lim_x0 = vpx;
    i32 lim_y0 = vpy;
    i32 lim_x1 = vpx + vpw - 1;
    i32 lim_y1 = vpy + vph - 1;
    if (lim_x1 >= (i32)vp->fb_w) lim_x1 = (i32)vp->fb_w - 1;
    if (lim_y1 >= (i32)vp->fb_h) lim_y1 = (i32)vp->fb_h - 1;

    /* Since the oriented rect already overlaps [cx..cx+cw-1, cy..cy+ch-1], prevent
     * rounding-half-up on the final column/row from dropping a valid edge pixel. */
    if (px0 == vpx + vpw) px0 = vpx + vpw - 1;
    if (py0 == vpy + vph) py0 = vpy + vph - 1;

    if (px1 < lim_x0 || px0 > lim_x1 || py1 < lim_y0 || py0 > lim_y1) {
        out_rect->visible = 0u;
        return 0;
    }
    if (px0 < lim_x0) px0 = lim_x0;
    if (py0 < lim_y0) py0 = lim_y0;
    if (px1 > lim_x1) px1 = lim_x1;
    if (py1 > lim_y1) py1 = lim_y1;

    out_rect->x0 = px0;
    out_rect->y0 = py0;
    out_rect->x1 = px1;
    out_rect->y1 = py1;
    out_rect->visible = 1u;
    return 1;
}

void gfx_pro_play_compute_1to1_roi(const ProPbFocusMeta *meta,
                                   u32 roi_w, u32 roi_h,
                                   u32 *out_x, u32 *out_y) {
    if (!out_x || !out_y) return;
    *out_x = 0u;
    *out_y = 0u;
    if (!meta || meta->img_w == 0u || meta->img_h == 0u) return;

    u32 w = meta->img_w;
    u32 h = meta->img_h;
    u32 cx = w / 2u;
    u32 cy = h / 2u;

    /* Priority: selected eye > active FocusPixel > first face > image center */
    if (meta->selected_idx < meta->face_count) {
        const ProPbFaceBox *b = &meta->boxes[meta->selected_idx];
        cx = ((u32)b->left + (u32)b->right) / 2u;
        cy = ((u32)b->top + (u32)b->bottom) / 2u;
    } else if (meta->has_focus_pixel) {
        cx = meta->focus_x;
        cy = meta->focus_y;
    } else if (meta->face_count > 0u) {
        const ProPbFaceBox *b = &meta->boxes[0];
        cx = ((u32)b->left + (u32)b->right) / 2u;
        cy = ((u32)b->top + (u32)b->bottom) / 2u;
    }

    u32 rx = (cx > roi_w / 2u) ? (cx - roi_w / 2u) : 0u;
    u32 ry = (cy > roi_h / 2u) ? (cy - roi_h / 2u) : 0u;
    if (roi_w < w && rx > w - roi_w) rx = w - roi_w;
    if (roi_h < h && ry > h - roi_h) ry = h - roi_h;
    if (roi_w >= w) rx = 0u;
    if (roi_h >= h) ry = 0u;

    /* Align ROI origin to 16-pixel MCU boundary for HW jpeg-decoder (+0x124/+0x128) */
    *out_x = rx & ~15u;
    *out_y = ry & ~15u;
}

/* ============================================================================
 * 4. Pro-Style Playback Focus Box ABGR8888 Overlay Renderer
 * ============================================================================ */

__attribute__((noinline))
static void osd_put_rect(u32 *fb, u32 fb_w, u32 fb_h, u32 stride,
                         i32 x0, i32 y0, i32 x1, i32 y1, u32 color) {
    if (x0 > x1 || y0 > y1) return;
    if (x1 < 0 || y1 < 0 || x0 >= (i32)fb_w || y0 >= (i32)fb_h) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= (i32)fb_w) x1 = (i32)fb_w - 1;
    if (y1 >= (i32)fb_h) y1 = (i32)fb_h - 1;
    for (i32 y = y0; y <= y1; ++y) {
        u32 *row = fb + (u32)y * stride;
        for (i32 x = x0; x <= x1; ++x) row[x] = color;
    }
}

static void osd_draw_frame(u32 *fb, u32 fb_w, u32 fb_h, u32 stride,
                           i32 x0, i32 y0, i32 x1, i32 y1, i32 thick, u32 color) {
    if (thick < 1) thick = 1;
    osd_put_rect(fb, fb_w, fb_h, stride, x0, y0, x1, y0 + thick - 1, color);
    osd_put_rect(fb, fb_w, fb_h, stride, x0, y1 - thick + 1, x1, y1, color);
    osd_put_rect(fb, fb_w, fb_h, stride, x0, y0, x0 + thick - 1, y1, color);
    osd_put_rect(fb, fb_w, fb_h, stride, x1 - thick + 1, y0, x1, y1, color);
}

__attribute__((noinline))
static void osd_draw_corners(u32 *fb, u32 fb_w, u32 fb_h, u32 stride,
                             i32 x0, i32 y0, i32 x1, i32 y1, i32 arm, i32 thick, u32 color) {
    i32 w = x1 - x0 + 1;
    i32 h = y1 - y0 + 1;
    if (arm > w / 2) arm = w / 2;
    if (arm > h / 2) arm = h / 2;
    if (arm < 3) arm = 3;
    /* Top-left */
    osd_put_rect(fb, fb_w, fb_h, stride, x0, y0, x0 + arm - 1, y0 + thick - 1, color);
    osd_put_rect(fb, fb_w, fb_h, stride, x0, y0, x0 + thick - 1, y0 + arm - 1, color);
    /* Top-right */
    osd_put_rect(fb, fb_w, fb_h, stride, x1 - arm + 1, y0, x1, y0 + thick - 1, color);
    osd_put_rect(fb, fb_w, fb_h, stride, x1 - thick + 1, y0, x1, y0 + arm - 1, color);
    /* Bottom-left */
    osd_put_rect(fb, fb_w, fb_h, stride, x0, y1 - thick + 1, x0 + arm - 1, y1, color);
    osd_put_rect(fb, fb_w, fb_h, stride, x0, y1 - arm + 1, x0 + thick - 1, y1, color);
    /* Bottom-right */
    osd_put_rect(fb, fb_w, fb_h, stride, x1 - arm + 1, y1 - thick + 1, x1, y1, color);
    osd_put_rect(fb, fb_w, fb_h, stride, x1 - thick + 1, y1 - arm + 1, x1, y1, color);
}

/* Compact 5x7 glyphs for micro badges ("A","F","E","Y","M","Z"," ") */
static u8 glyph_row(char ch, u32 r) {
    static const u8 kA[7] = {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11};
    static const u8 kF[7] = {0x1F,0x01,0x01,0x0F,0x01,0x01,0x01};
    static const u8 kE[7] = {0x1F,0x01,0x01,0x0F,0x01,0x01,0x1F};
    static const u8 kY[7] = {0x11,0x11,0x0A,0x04,0x04,0x04,0x04};
    static const u8 kM[7] = {0x11,0x1B,0x15,0x15,0x11,0x11,0x11};
    static const u8 kZ[7] = {0x1F,0x10,0x08,0x04,0x02,0x01,0x1F};
    if (r >= 7u) return 0u;
    switch (ch) {
        case 'A': return kA[r];
        case 'F': return kF[r];
        case 'E': return kE[r];
        case 'Y': return kY[r];
        case 'M': return kM[r];
        case 'Z': return kZ[r];
        default:  return 0u;
    }
}

static void osd_draw_badge(u32 *fb, u32 fb_w, u32 fb_h, u32 stride,
                           i32 x, i32 y, const char *txt, u32 bg, u32 fg) {
    i32 n = 0;
    while (txt[n] != '\0' && n < 8) n++;
    if (n == 0) return;
    i32 bw = n * 6 + 5;
    i32 bh = 11;
    if (y < 2) y = 2;
    if (y + bh >= (i32)fb_h) y = (i32)fb_h - bh - 2;
    if (x < 2) x = 2;
    if (x + bw >= (i32)fb_w) x = (i32)fb_w - bw - 2;
    osd_put_rect(fb, fb_w, fb_h, stride, x, y, x + bw - 1, y + bh - 1, bg);
    for (i32 i = 0; i < n; ++i) {
        for (u32 r = 0u; r < 7u; ++r) {
            u8 bits = glyph_row(txt[i], r);
            for (u32 c = 0u; c < 5u; ++c) {
                if ((bits >> c) & 1u) {
                    osd_put_rect(fb, fb_w, fb_h, stride,
                                 x + 3 + i * 6 + (i32)c, y + 2 + (i32)r,
                                 x + 3 + i * 6 + (i32)c, y + 2 + (i32)r, fg);
                }
            }
        }
    }
}

i32 gfx_pro_play_draw_focus_overlay(u32 *osd_abgr,
                                    const ProPbFocusMeta *meta,
                                    const ProPbViewport *vp,
                                    ProPbOsdRect *out_rects,
                                    u32 max_out_rects) {
    if (!osd_abgr || !meta || !vp) return 0;
    if (!meta->valid || vp->display_mode == PRO_PB_FOCUS_OFF) return 0;
    if (vp->fb_w == 0u || vp->fb_h == 0u || vp->fb_stride < vp->fb_w) return 0;

    u32 drawn = 0u;
    const u32 col_halo    = pb_abgr(10u, 10u, 14u, 215u);
    const u32 col_af      = vp->af_color_green
                                ? pb_abgr(40u, 240u, 115u, 245u)
                                : pb_abgr(255u, 42u, 42u, 245u);
    const u32 col_face    = pb_abgr(235u, 240u, 248u, 215u);
    const u32 col_face_hi = pb_abgr(255u, 195u, 45u, 235u);
    const u32 col_eye_hi  = pb_abgr(45u, 245u, 125u, 245u);
    const u32 col_eye_sec = pb_abgr(65u, 215u, 255u, 225u);
    const u32 col_white   = pb_abgr(250u, 252u, 255u, 250u);

    /* 1. Face & Eye boxes (when mode == PRO_PB_FOCUS_AF_FACE_EYE) */
    if (vp->display_mode == PRO_PB_FOCUS_AF_FACE_EYE && meta->face_count > 0u) {
        u8 lim = (meta->face_count <= PRO_PB_MAX_FACE_BOXES)
                     ? meta->face_count
                     : (u8)PRO_PB_MAX_FACE_BOXES;
        for (u8 i = 0u; i < lim; ++i) {
            const ProPbFaceBox *bx = &meta->boxes[i];
            ProPbOsdRect r;
            pb_memzero(&r, (u32)sizeof(r));
            if (!gfx_pro_play_project_rect(meta, vp,
                                           (i32)bx->left, (i32)bx->top,
                                           (i32)bx->right, (i32)bx->bottom, &r)) {
                continue;
            }
            r.kind = bx->kind;
            r.selected = bx->selected;

            if (bx->kind == PRO_PB_ELEM_LEFT_EYE || bx->kind == PRO_PB_ELEM_RIGHT_EYE) {
                u32 c = bx->selected ? col_eye_hi : col_eye_sec;
                i32 arm = (r.x1 - r.x0) / 3;
                if (arm < 6) arm = 6;
                osd_draw_corners(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride,
                                 r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1, arm + 2, 4, col_halo);
                osd_draw_corners(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride,
                                 r.x0, r.y0, r.x1, r.y1, arm, 2, c);
                if (vp->show_badge && bx->selected) {
                    osd_draw_badge(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride,
                                   r.x0, r.y0 - 14, "EYE", col_halo, c);
                }
            } else {
                u32 c = bx->selected ? col_face_hi : col_face;
                i32 arm = (r.x1 - r.x0) / 5;
                if (arm < 10) arm = 10;
                osd_draw_corners(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride,
                                 r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1, arm + 2, 4, col_halo);
                osd_draw_corners(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride,
                                 r.x0, r.y0, r.x1, r.y1, arm, 2, c);
            }

            if (out_rects && drawn < max_out_rects) out_rects[drawn] = r;
            drawn++;
        }
    }

    /* 2. Active Pro-Style AF Point Box (from 0x1023 FocusPixel) */
    if (meta->has_focus_pixel) {
        /* Box half-size in source pixels scaled by af_point_size (1..6) & AFMode */
        i32 base_frac = (meta->af_mode == 256u) ? 14 : 26; /* Zone larger than Single Point */
        i32 half_w = (i32)meta->img_w / base_frac;
        i32 sz_mul = (meta->af_point_size >= 1u && meta->af_point_size <= 6u)
                         ? (i32)meta->af_point_size
                         : 2;
        half_w = (half_w * (2 + sz_mul)) / 4;
        if (half_w < 64) half_w = 64;
        i32 half_h = half_w;

        ProPbOsdRect r;
        pb_memzero(&r, (u32)sizeof(r));
        if (gfx_pro_play_project_rect(meta, vp,
                                      (i32)meta->focus_x - half_w,
                                      (i32)meta->focus_y - half_h,
                                      (i32)meta->focus_x + half_w,
                                      (i32)meta->focus_y + half_h,
                                      &r)) {
            /* Enforce minimum readable OSD box size (22x22 px) on unzoomed LCD */
            if (r.x1 - r.x0 < 22) {
                i32 mid = (r.x0 + r.x1) / 2;
                r.x0 = mid - 11;
                r.x1 = mid + 11;
            }
            if (r.y1 - r.y0 < 22) {
                i32 mid = (r.y0 + r.y1) / 2;
                r.y0 = mid - 11;
                r.y1 = mid + 11;
            }
            r.kind = 0u;
            r.selected = 1u;

            /* Outer 1px dark halo + crisp 3px Pro-Style red/green rectangle */
            osd_draw_frame(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride,
                           r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1, 5, col_halo);
            osd_draw_frame(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride,
                           r.x0, r.y0, r.x1, r.y1, 3, col_af);

            /* Pro-Style inner midpoint ticks + tiny 3px center reticle dot */
            i32 mx = (r.x0 + r.x1) / 2;
            i32 my = (r.y0 + r.y1) / 2;
            osd_put_rect(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride, mx - 1, r.y0 + 2, mx + 1, r.y0 + 5, col_af);
            osd_put_rect(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride, mx - 1, r.y1 - 5, mx + 1, r.y1 - 2, col_af);
            osd_put_rect(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride, r.x0 + 2, my - 1, r.x0 + 5, my + 1, col_af);
            osd_put_rect(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride, r.x1 - 5, my - 1, r.x1 - 2, my + 1, col_af);
            osd_put_rect(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride, mx - 1, my - 1, mx + 1, my + 1, col_af);

            if (vp->show_badge) {
                const char *lbl = (meta->focus_mode == 1u) ? "MF"
                                  : (meta->af_mode == 256u ? "AFZ" : "AF");
                osd_draw_badge(osd_abgr, vp->fb_w, vp->fb_h, vp->fb_stride,
                               r.x0, r.y1 + 3, lbl, col_halo, col_white);
            }

            if (out_rects && drawn < max_out_rects) out_rects[drawn] = r;
            drawn++;
        }
    }

    return (i32)drawn;
}

/* ============================================================================
 * 5. 768 MiB Upper-SDRAM Async N-Frame Playback Cache Engine
 * ============================================================================ */

#define HASH_EMPTY 0xFFFFu
#define HASH_TOMB  0xFFFEu

static inline u64 make_key(u8 slot_id, u32 dcf_id) {
    return ((u64)slot_id << 32) | (u64)dcf_id;
}

static inline u32 hash_key(u64 key, u32 mask) {
    /* Knuth/Murmur-inspired 32-bit mix (no float, fast single-cycle ARMv7 mul) */
    u32 x = (u32)(key ^ (key >> 32) * 0x9E3779B1u);
    x ^= x >> 16;
    x *= 0x85EBCA6Bu;
    x ^= x >> 13;
    return x & mask;
}

static i32 table_find_valid(const u16 *ht, u32 hsz, const ProPbCacheEntry *arr, u32 cap, u64 key) {
    u32 mask = hsz - 1u;
    u32 pos = hash_key(key, mask);
    for (u32 step = 0u; step < hsz; ++step) {
        u16 idx = ht[(pos + step) & mask];
        if (idx == HASH_EMPTY) return -1;
        if (idx == HASH_TOMB) continue;
        if ((u32)idx < cap && arr[idx].valid && !arr[idx].in_flight && arr[idx].key == key) {
            return (i32)idx;
        }
    }
    return -1;
}

/* Matches either a valid committed entry OR a slot currently reserved in_flight for DMA */
static i32 table_find_any(const u16 *ht, u32 hsz, const ProPbCacheEntry *arr, u32 cap, u64 key) {
    u32 mask = hsz - 1u;
    u32 pos = hash_key(key, mask);
    for (u32 step = 0u; step < hsz; ++step) {
        u16 idx = ht[(pos + step) & mask];
        if (idx == HASH_EMPTY) return -1;
        if (idx == HASH_TOMB) continue;
        if ((u32)idx < cap && (arr[idx].valid || arr[idx].in_flight) && arr[idx].key == key) {
            return (i32)idx;
        }
    }
    return -1;
}

static void table_insert_raw(u16 *ht, u32 hsz, u64 key, u16 idx, u16 *tomb_ctr) {
    u32 mask = hsz - 1u;
    u32 pos = hash_key(key, mask);
    u32 first_tomb = hsz;
    for (u32 step = 0u; step < hsz; ++step) {
        u32 slot = (pos + step) & mask;
        if (ht[slot] == HASH_EMPTY) {
            if (first_tomb < hsz) {
                ht[first_tomb] = idx;
                if (tomb_ctr && *tomb_ctr > 0u) (*tomb_ctr)--;
            } else {
                ht[slot] = idx;
            }
            return;
        }
        if (ht[slot] == HASH_TOMB && first_tomb == hsz) {
            first_tomb = slot;
        } else if (ht[slot] == idx) {
            return;
        }
    }
    if (first_tomb < hsz) {
        ht[first_tomb] = idx;
        if (tomb_ctr && *tomb_ctr > 0u) (*tomb_ctr)--;
    }
}

__attribute__((noinline))
static void table_rehash(u16 *ht, u32 hsz, const ProPbCacheEntry *arr, u32 cap, u16 *tomb_ctr) {
    for (u32 i = 0u; i < hsz; ++i) ht[i] = HASH_EMPTY;
    if (tomb_ctr) *tomb_ctr = 0u;
    for (u32 i = 0u; i < cap; ++i) {
        if (arr[i].valid || arr[i].in_flight) {
            table_insert_raw(ht, hsz, arr[i].key, (u16)i, 0);
        }
    }
}

static void table_remove_idx(u16 *ht, u32 hsz, const ProPbCacheEntry *arr, u32 cap,
                             u64 old_key, u16 old_idx, u16 *tomb_ctr) {
    u32 mask = hsz - 1u;
    u32 pos = hash_key(old_key, mask);
    for (u32 step = 0u; step < hsz; ++step) {
        u32 slot = (pos + step) & mask;
        if (ht[slot] == HASH_EMPTY) break;
        if (ht[slot] == old_idx) {
            ht[slot] = HASH_TOMB;
            if (tomb_ctr) {
                (*tomb_ctr)++;
                if ((u32)(*tomb_ctr) >= (hsz >> 2)) {
                    table_rehash(ht, hsz, arr, cap, tomb_ctr);
                }
            }
            return;
        }
    }
}

static void table_insert_idx(u16 *ht, u32 hsz, const ProPbCacheEntry *arr, u32 cap,
                             u64 key, u16 idx, u16 *tomb_ctr) {
    if (tomb_ctr && (u32)(*tomb_ctr) >= (hsz >> 2)) {
        table_rehash(ht, hsz, arr, cap, tomb_ctr);
    }
    table_insert_raw(ht, hsz, key, idx, tomb_ctr);
}

/* Picks an empty or LRU victim, strictly skipping any slot with in_flight != 0.
 * Returns -1 if every slot in the pool is currently in-flight for DMA. */
static i32 pick_victim(const ProPbCacheEntry *arr, u32 cap) {
    i32 best = -1;
    u32 best_tick = 0xFFFFFFFFu;
    for (u32 i = 0u; i < cap; ++i) {
        if (arr[i].in_flight) continue;
        if (!arr[i].valid) return (i32)i;
        if (best < 0 || arr[i].lru_tick < best_tick) {
            best_tick = arr[i].lru_tick;
            best = (i32)i;
        }
    }
    return best;
}

void gfx_pro_pb_cache_init(ProPlaybackCache *c) {
    if (!c) return;
    pb_memzero(c, (u32)sizeof(*c));
    c->magic = PRO_PB_CACHE_MAGIC;
    c->lru_clock = 1u;

    for (u32 i = 0u; i < PRO_PB_SCREEN_HASH_SIZE; ++i) c->screen_hash[i] = HASH_EMPTY;
    for (u32 i = 0u; i < PRO_PB_ROI_HASH_SIZE; ++i)    c->roi_hash[i] = HASH_EMPTY;
    for (u32 i = 0u; i < PRO_PB_STREAM_HASH_SIZE; ++i) c->stream_hash[i] = HASH_EMPTY;

    for (u32 i = 0u; i < PRO_PB_SCREEN_SLOTS; ++i) {
        c->screen[i].buf_pa = PRO_PB_SCREEN_POOL_BASE + (u64)i * (u64)PRO_PB_SCREEN_BYTES;
    }
    for (u32 i = 0u; i < PRO_PB_ROI_SLOTS; ++i) {
        c->roi[i].buf_pa = PRO_PB_ROI_POOL_BASE + (u64)i * (u64)PRO_PB_SCREEN_BYTES;
    }
    for (u32 i = 0u; i < PRO_PB_STREAM_SLOTS; ++i) {
        c->stream[i].buf_pa = PRO_PB_STREAM_POOL_BASE + (u64)i * PRO_PB_STREAM_SLOT_BYTES;
    }
    pb_dmb_ish();
}

void gfx_pro_pb_signal_user_input(ProPlaybackCache *c,
                                  u8 slot_id,
                                  u32 cur_dcf_id,
                                  u32 min_dcf_id,
                                  u32 max_dcf_id) {
    if (!c || c->magic != PRO_PB_CACHE_MAGIC) return;
    u32 max_clamped = (max_dcf_id >= min_dcf_id) ? max_dcf_id : min_dcf_id;
    __atomic_store_n(&c->cur_slot_id, (u32)slot_id, __ATOMIC_RELAXED);
    __atomic_store_n(&c->cur_dcf_id, cur_dcf_id, __ATOMIC_RELAXED);
    __atomic_store_n(&c->min_dcf_id, min_dcf_id, __ATOMIC_RELAXED);
    __atomic_store_n(&c->max_dcf_id, max_clamped, __ATOMIC_RELAXED);
    __atomic_store_n(&c->yield_requested, 1u, __ATOMIC_RELEASE);
    __atomic_add_fetch(&c->input_epoch, 1u, __ATOMIC_SEQ_CST);
}

i32 gfx_pro_pb_worker_should_yield(ProPlaybackCache *c, u32 started_epoch) {
    if (!c || c->magic != PRO_PB_CACHE_MAGIC) return 1;
    u32 y = __atomic_exchange_n(&c->yield_requested, 0u, __ATOMIC_ACQ_REL);
    u32 ep = __atomic_load_n(&c->input_epoch, __ATOMIC_ACQUIRE);
    if (y || ep != started_epoch) {
        __atomic_add_fetch(&c->worker_yields, 1u, __ATOMIC_RELAXED);
        return 1;
    }
    return 0;
}

__attribute__((noinline))
static i32 lookup_common(ProPlaybackCache *c,
                         const u16 *ht, u32 hsz,
                         ProPbCacheEntry *arr, u32 cap,
                         u8 slot_id, u32 dcf_id,
                         ProPbCacheEntry *out_snap,
                         u32 *hit_ctr, u32 *miss_ctr) {
    if (!c || c->magic != PRO_PB_CACHE_MAGIC) return -1;
    if (!pb_lock(c)) {
        (*miss_ctr)++;
        return -1;
    }

    u64 key = make_key(slot_id, dcf_id);
    i32 idx = table_find_valid(ht, hsz, arr, cap, key);
    if (idx < 0) {
        (*miss_ctr)++;
        pb_unlock(c);
        return -1;
    }

    /* Verify entry is stable (even seq, valid, not in-flight) */
    u32 s0 = arr[idx].seq;
    if ((s0 & 1u) != 0u || !arr[idx].valid || arr[idx].in_flight || arr[idx].key != key) {
        (*miss_ctr)++;
        pb_unlock(c);
        return -1;
    }

    arr[idx].lru_tick = ++c->lru_clock;
    if (out_snap) pb_memcpy(out_snap, &arr[idx], (u32)sizeof(*out_snap));
    (*hit_ctr)++;
    pb_unlock(c);
    return idx;
}

i32 gfx_pro_pb_lookup_screen(ProPlaybackCache *c, u8 slot_id, u32 dcf_id, ProPbCacheEntry *out_snap) {
    return lookup_common(c, c->screen_hash, PRO_PB_SCREEN_HASH_SIZE,
                         c->screen, PRO_PB_SCREEN_SLOTS,
                         slot_id, dcf_id, out_snap, &c->screen_hits, &c->screen_misses);
}

i32 gfx_pro_pb_lookup_roi(ProPlaybackCache *c, u8 slot_id, u32 dcf_id, ProPbCacheEntry *out_snap) {
    return lookup_common(c, c->roi_hash, PRO_PB_ROI_HASH_SIZE,
                         c->roi, PRO_PB_ROI_SLOTS,
                         slot_id, dcf_id, out_snap, &c->roi_hits, &c->roi_misses);
}

i32 gfx_pro_pb_lookup_stream(ProPlaybackCache *c, u8 slot_id, u32 dcf_id, ProPbCacheEntry *out_snap) {
    return lookup_common(c, c->stream_hash, PRO_PB_STREAM_HASH_SIZE,
                         c->stream, PRO_PB_STREAM_SLOTS,
                         slot_id, dcf_id, out_snap, &c->stream_hits, &c->stream_misses);
}

__attribute__((noinline))
static i32 commit_common(ProPlaybackCache *c,
                         u16 *ht, u32 hsz, u16 *tomb_ctr,
                         ProPbCacheEntry *arr, u32 cap,
                         u32 max_bytes,
                         u8 slot_id, u32 dcf_id,
                         u16 w, u16 h, u16 roi_x, u16 roi_y, u32 bytes,
                         const ProPbFocusMeta *meta) {
    if (!c || c->magic != PRO_PB_CACHE_MAGIC) return -1;
    if (bytes == 0u || bytes > max_bytes) return -2;
    if (!pb_lock(c)) return -3;

    u64 key = make_key(slot_id, dcf_id);
    /* Matches either the exact slot reserved by try_emit_job (in_flight=1) or an existing valid slot */
    i32 existing = table_find_any(ht, hsz, arr, cap, key);
    u32 idx;
    u8 was_indexed = 0u;

    if (existing >= 0) {
        idx = (u32)existing;
        was_indexed = 1u;
    } else {
        i32 vic = pick_victim(arr, cap);
        if (vic < 0) {
            pb_unlock(c);
            return -4;
        }
        idx = (u32)vic;
        if (arr[idx].valid) {
            u64 old_key = arr[idx].key;
            arr[idx].valid = 0u;
            table_remove_idx(ht, hsz, arr, cap, old_key, (u16)idx, tomb_ctr);
        }
    }

    arr[idx].seq = (arr[idx].seq + 1u) | 1u; /* odd = writer active */
    pb_dmb_ish();

    arr[idx].key = key;
    arr[idx].slot_id = slot_id;
    arr[idx].width = w;
    arr[idx].height = h;
    arr[idx].roi_x = roi_x;
    arr[idx].roi_y = roi_y;
    arr[idx].data_bytes = bytes;
    arr[idx].lru_tick = ++c->lru_clock;
    if (meta) {
        pb_memcpy(&arr[idx].meta, meta, (u32)sizeof(*meta));
        arr[idx].has_meta = meta->valid;
    } else {
        arr[idx].has_meta = 0u;
    }
    arr[idx].in_flight = 0u;
    arr[idx].valid = 1u;

    pb_dmb_ish();
    arr[idx].seq = (arr[idx].seq + 1u) & ~1u; /* even = consistent */

    if (!was_indexed) {
        table_insert_idx(ht, hsz, arr, cap, key, (u16)idx, tomb_ctr);
    }
    pb_unlock(c);
    return (i32)idx;
}

i32 gfx_pro_pb_commit_screen(ProPlaybackCache *c, u8 slot_id, u32 dcf_id,
                             u16 w, u16 h, u32 bytes, const ProPbFocusMeta *meta) {
    return commit_common(c, c->screen_hash, PRO_PB_SCREEN_HASH_SIZE, &c->screen_tombs,
                         c->screen, PRO_PB_SCREEN_SLOTS, PRO_PB_SCREEN_BYTES,
                         slot_id, dcf_id, w, h, 0u, 0u, bytes, meta);
}

i32 gfx_pro_pb_commit_roi(ProPlaybackCache *c, u8 slot_id, u32 dcf_id,
                          u16 w, u16 h, u16 roi_x, u16 roi_y, u32 bytes, const ProPbFocusMeta *meta) {
    return commit_common(c, c->roi_hash, PRO_PB_ROI_HASH_SIZE, &c->roi_tombs,
                         c->roi, PRO_PB_ROI_SLOTS, PRO_PB_SCREEN_BYTES,
                         slot_id, dcf_id, w, h, roi_x, roi_y, bytes, meta);
}

i32 gfx_pro_pb_commit_stream(ProPlaybackCache *c, u8 slot_id, u32 dcf_id,
                             u32 bytes, const ProPbFocusMeta *meta) {
    return commit_common(c, c->stream_hash, PRO_PB_STREAM_HASH_SIZE, &c->stream_tombs,
                         c->stream, PRO_PB_STREAM_SLOTS, (u32)PRO_PB_STREAM_SLOT_BYTES,
                         slot_id, dcf_id, 0u, 0u, 0u, 0u, bytes, meta);
}

__attribute__((noinline))
static i32 try_emit_job(ProPlaybackCache *c,
                        u16 *ht, u32 hsz, u16 *tomb_ctr,
                        ProPbCacheEntry *arr, u32 cap,
                        u32 dst_cap, u8 kind, u8 slot_id, u32 dcf_id,
                        ProPbPrefetchJob *out_job) {
    if (dcf_id < c->min_dcf_id || dcf_id > c->max_dcf_id) return 0;
    if (!pb_lock(c)) return 0;

    u64 key = make_key(slot_id, dcf_id);
    if (table_find_any(ht, hsz, arr, cap, key) >= 0) {
        pb_unlock(c);
        return 0;
    }

    i32 vic = pick_victim(arr, cap);
    if (vic < 0) {
        pb_unlock(c);
        return 0;
    }
    u32 idx = (u32)vic;

    /* Evict old occupant BEFORE handing buf_pa to JDEC/SD DMA (zero use-during-DMA!) */
    if (arr[idx].valid) {
        u64 old_key = arr[idx].key;
        arr[idx].valid = 0u;
        table_remove_idx(ht, hsz, arr, cap, old_key, (u16)idx, tomb_ctr);
    }

    arr[idx].seq = (arr[idx].seq + 1u) | 1u; /* odd = DMA writer reserved */
    pb_dmb_ish();
    arr[idx].key = key;
    arr[idx].slot_id = slot_id;
    arr[idx].valid = 0u;
    arr[idx].in_flight = 1u;
    arr[idx].data_bytes = 0u;
    arr[idx].has_meta = 0u;
    table_insert_idx(ht, hsz, arr, cap, key, (u16)idx, tomb_ctr);

    out_job->kind = kind;
    out_job->slot_id = slot_id;
    out_job->reserved = 0u;
    out_job->dcf_id = dcf_id;
    out_job->entry_idx = idx;
    out_job->dst_pa = arr[idx].buf_pa;
    out_job->dst_cap = dst_cap;

    pb_unlock(c);
    return 1;
}

void gfx_pro_pb_abort_prefetch_job(ProPlaybackCache *c, const ProPbPrefetchJob *job) {
    if (!c || !job || c->magic != PRO_PB_CACHE_MAGIC) return;
    u16 *ht = 0;
    u16 *tomb_ctr = 0;
    ProPbCacheEntry *arr = 0;
    u32 hsz = 0u, cap = 0u;
    if (job->kind == PRO_PB_JOB_SCREEN) {
        ht = c->screen_hash; hsz = PRO_PB_SCREEN_HASH_SIZE; tomb_ctr = &c->screen_tombs;
        arr = c->screen; cap = PRO_PB_SCREEN_SLOTS;
    } else if (job->kind == PRO_PB_JOB_ROI) {
        ht = c->roi_hash; hsz = PRO_PB_ROI_HASH_SIZE; tomb_ctr = &c->roi_tombs;
        arr = c->roi; cap = PRO_PB_ROI_SLOTS;
    } else if (job->kind == PRO_PB_JOB_STREAM) {
        ht = c->stream_hash; hsz = PRO_PB_STREAM_HASH_SIZE; tomb_ctr = &c->stream_tombs;
        arr = c->stream; cap = PRO_PB_STREAM_SLOTS;
    } else {
        return;
    }
    if (job->entry_idx >= cap || !pb_lock(c)) return;
    u32 idx = job->entry_idx;
    u64 key = make_key(job->slot_id, job->dcf_id);
    if (arr[idx].in_flight && arr[idx].key == key) {
        arr[idx].in_flight = 0u;
        arr[idx].valid = 0u;
        table_remove_idx(ht, hsz, arr, cap, key, (u16)idx, tomb_ctr);
        pb_dmb_ish();
        arr[idx].seq = (arr[idx].seq + 1u) & ~1u;
    }
    pb_unlock(c);
}

i32 gfx_pro_pb_next_prefetch_job(ProPlaybackCache *c, ProPbPrefetchJob *out_job) {
    if (!c || !out_job || c->magic != PRO_PB_CACHE_MAGIC) return 0;
    pb_memzero(out_job, (u32)sizeof(*out_job));

    u8 slot = (u8)__atomic_load_n(&c->cur_slot_id, __ATOMIC_ACQUIRE);
    u32 cur = __atomic_load_n(&c->cur_dcf_id, __ATOMIC_ACQUIRE);

    /* Priority 1: Current frame screen-res + 1:1 AF/Eye ROI (instant rear-dial zoom!) */
    if (try_emit_job(c, c->screen_hash, PRO_PB_SCREEN_HASH_SIZE, &c->screen_tombs,
                     c->screen, PRO_PB_SCREEN_SLOTS, PRO_PB_SCREEN_BYTES,
                     PRO_PB_JOB_SCREEN, slot, cur, out_job)) return 1;
    if (try_emit_job(c, c->roi_hash, PRO_PB_ROI_HASH_SIZE, &c->roi_tombs,
                     c->roi, PRO_PB_ROI_SLOTS, PRO_PB_SCREEN_BYTES,
                     PRO_PB_JOB_ROI, slot, cur, out_job)) return 1;

    /* Priority 2: Immediate +/- 4 screen-res neighbors for instant 60fps scrubbing */
    for (u32 d = 1u; d <= 4u; ++d) {
        if (cur <= 0xFFFFFFFFu - d &&
            try_emit_job(c, c->screen_hash, PRO_PB_SCREEN_HASH_SIZE, &c->screen_tombs,
                         c->screen, PRO_PB_SCREEN_SLOTS, PRO_PB_SCREEN_BYTES,
                         PRO_PB_JOB_SCREEN, slot, cur + d, out_job)) return 1;
        if (cur >= d &&
            try_emit_job(c, c->screen_hash, PRO_PB_SCREEN_HASH_SIZE, &c->screen_tombs,
                         c->screen, PRO_PB_SCREEN_SLOTS, PRO_PB_SCREEN_BYTES,
                         PRO_PB_JOB_SCREEN, slot, cur - d, out_job)) return 1;
    }

    /* Priority 3: Compressed stream cache for cur +/- 5 (zero-SD arbitrary pan/zoom) */
    if (try_emit_job(c, c->stream_hash, PRO_PB_STREAM_HASH_SIZE, &c->stream_tombs,
                     c->stream, PRO_PB_STREAM_SLOTS, (u32)PRO_PB_STREAM_SLOT_BYTES,
                     PRO_PB_JOB_STREAM, slot, cur, out_job)) return 1;
    for (u32 d = 1u; d <= 5u; ++d) {
        if (cur <= 0xFFFFFFFFu - d &&
            try_emit_job(c, c->stream_hash, PRO_PB_STREAM_HASH_SIZE, &c->stream_tombs,
                         c->stream, PRO_PB_STREAM_SLOTS, (u32)PRO_PB_STREAM_SLOT_BYTES,
                         PRO_PB_JOB_STREAM, slot, cur + d, out_job)) return 1;
        if (cur >= d &&
            try_emit_job(c, c->stream_hash, PRO_PB_STREAM_HASH_SIZE, &c->stream_tombs,
                         c->stream, PRO_PB_STREAM_SLOTS, (u32)PRO_PB_STREAM_SLOT_BYTES,
                         PRO_PB_JOB_STREAM, slot, cur - d, out_job)) return 1;
    }

    /* Priority 4: Remaining +/- 63 screen-res ring + +/- 15 pre-decoded 1:1 AF/Eye ROIs */
    for (u32 d = 5u; d <= 63u; ++d) {
        if (cur <= 0xFFFFFFFFu - d &&
            try_emit_job(c, c->screen_hash, PRO_PB_SCREEN_HASH_SIZE, &c->screen_tombs,
                         c->screen, PRO_PB_SCREEN_SLOTS, PRO_PB_SCREEN_BYTES,
                         PRO_PB_JOB_SCREEN, slot, cur + d, out_job)) return 1;
        if (cur >= d &&
            try_emit_job(c, c->screen_hash, PRO_PB_SCREEN_HASH_SIZE, &c->screen_tombs,
                         c->screen, PRO_PB_SCREEN_SLOTS, PRO_PB_SCREEN_BYTES,
                         PRO_PB_JOB_SCREEN, slot, cur - d, out_job)) return 1;
        if (d <= 15u) {
            if (cur <= 0xFFFFFFFFu - d &&
                try_emit_job(c, c->roi_hash, PRO_PB_ROI_HASH_SIZE, &c->roi_tombs,
                             c->roi, PRO_PB_ROI_SLOTS, PRO_PB_SCREEN_BYTES,
                             PRO_PB_JOB_ROI, slot, cur + d, out_job)) return 1;
            if (cur >= d &&
                try_emit_job(c, c->roi_hash, PRO_PB_ROI_HASH_SIZE, &c->roi_tombs,
                             c->roi, PRO_PB_ROI_SLOTS, PRO_PB_SCREEN_BYTES,
                             PRO_PB_JOB_ROI, slot, cur - d, out_job)) return 1;
        }
    }

    return 0;
}

u32 gfx_pro_pb_recommend_repeat_ms(ProPlaybackCache *c) {
    if (!c || c->magic != PRO_PB_CACHE_MAGIC) return 100u;
    if (!pb_lock(c)) return 100u;

    u8 slot = (u8)__atomic_load_n(&c->cur_slot_id, __ATOMIC_RELAXED);
    u32 cur = __atomic_load_n(&c->cur_dcf_id, __ATOMIC_RELAXED);
    u32 min_id = __atomic_load_n(&c->min_dcf_id, __ATOMIC_RELAXED);
    u32 max_id = __atomic_load_n(&c->max_dcf_id, __ATOMIC_RELAXED);

    i32 p1 = (cur < max_id)
                 ? table_find_valid(c->screen_hash, PRO_PB_SCREEN_HASH_SIZE,
                                    c->screen, PRO_PB_SCREEN_SLOTS, make_key(slot, cur + 1u))
                 : 0;
    i32 m1 = (cur > min_id)
                 ? table_find_valid(c->screen_hash, PRO_PB_SCREEN_HASH_SIZE,
                                    c->screen, PRO_PB_SCREEN_SLOTS, make_key(slot, cur - 1u))
                 : 0;
    i32 p2 = (max_id >= 2u && cur <= max_id - 2u)
                 ? table_find_valid(c->screen_hash, PRO_PB_SCREEN_HASH_SIZE,
                                    c->screen, PRO_PB_SCREEN_SLOTS, make_key(slot, cur + 2u))
                 : 0;
    i32 m2 = (cur >= 2u && cur - 2u >= min_id)
                 ? table_find_valid(c->screen_hash, PRO_PB_SCREEN_HASH_SIZE,
                                    c->screen, PRO_PB_SCREEN_SLOTS, make_key(slot, cur - 2u))
                 : 0;

    pb_unlock(c);
    if (p1 >= 0 && m1 >= 0 && p2 >= 0 && m2 >= 0) return 16u; /* 60 fps instant scrub */
    if (p1 >= 0 && m1 >= 0) return 33u;                        /* 30 fps smooth scrub */
    return 100u;                                               /* stock fallback */
}

/* ============================================================================
 * 5. Live GFX100S 2.13 Playback MakerNote EXIF Hook (0x011A8C74 -> 0x011A8C84)
 *    100% integer-only / VFPv4-D16 safe (ZERO NEON, ZERO D16..D31, ZERO flash writes)
 * ============================================================================ */

typedef struct {
    volatile u32 seq;         /* Seqlock: even=stable, odd=updating */
    volatile u32 writer_lock; /* SMP dual-writer guard (try-lock in hook, zero blocking) */
    u32 gen;                  /* Monotonic generation incremented on each photo switch */
    u32 hook_hits;            /* Total EXIF TIFF parses observed */
    u32 valid_publishes;      /* Total full-photo metadata snapshots published */
    ProPbFocusMeta meta;
} ProPbLiveMetaStore;

PRO_SHARED_STATE static ProPbLiveMetaStore g_pro_pb_live_store;

static inline void pb_dmb(void) {
#if defined(__arm__)
    __asm__ volatile("dmb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static void pb_copy_meta(ProPbFocusMeta *dst, const ProPbFocusMeta *src) {
    u32 *d = (u32 *)(void *)dst;
    const u32 *s = (const u32 *)(const void *)src;
    u32 words = (u32)(sizeof(ProPbFocusMeta) / sizeof(u32));
    for (u32 i = 0u; i < words; ++i) {
        d[i] = s[i];
    }
    const u8 *sb = (const u8 *)(const void *)src;
    u8 *db = (u8 *)(void *)dst;
    for (u32 b = words * 4u; b < (u32)sizeof(ProPbFocusMeta); ++b) {
        db[b] = sb[b];
    }
}

static int pb_ptr_is_plausible_ram(const void *p) {
    if (!p) return 0;
#if defined(__arm__)
    u32 a = (u32)(unsigned long)p;
    /* GFX100S SDRAM / firmware RAM lies in [0x00800000, 0x80000000); exclude NULL/ITCM/MMIO */
    return (a >= 0x00800000u && a < 0x80000000u) ? 1 : 0;
#else
    return 1;
#endif
}

i32 gfx_pro_play_parse_exif_tiff(const u8 *tiff_buf,
                                 u32 tiff_len,
                                 ProPbFocusMeta *out_meta) {
    if (!tiff_buf || !out_meta || tiff_len < 16u) return -1;
    pb_memzero(out_meta, (u32)sizeof(*out_meta));
    out_meta->orientation   = 1u;
    out_meta->af_point_size = 2u;
    out_meta->selected_idx  = 0xFFu;
    i32 rc = parse_exif_tiff(tiff_buf, tiff_len, out_meta);
    if (rc != 0) return rc;
    /* GFX100S full-frame fallback & coordinate sanity check against img_w/img_h */
    if ((out_meta->has_focus_pixel != 0u || out_meta->face_count > 0u) &&
        (out_meta->img_w == 0u || out_meta->img_h == 0u)) {
        out_meta->img_w = 11648u;
        out_meta->img_h = 8736u;
    }
    if (out_meta->has_focus_pixel != 0u &&
        (out_meta->focus_x >= out_meta->img_w || out_meta->focus_y >= out_meta->img_h)) {
        /* Thumbnail IFD0 without 0xA002/0xA003: upgrade if FocusPixel fits 102MP sensor */
        if (out_meta->img_w < 1000u && out_meta->img_h < 1000u &&
            out_meta->focus_x < 11648u && out_meta->focus_y < 8736u) {
            out_meta->img_w = 11648u;
            out_meta->img_h = 8736u;
        } else {
            out_meta->has_focus_pixel = 0u;
        }
    }
    return 0;
}

void gfx_pro_pb_compute_aspect_viewport(const ProPbFocusMeta *meta,
                                        u32 fb_w, u32 fb_h, u32 fb_stride,
                                        u8 display_mode,
                                        ProPbViewport *out_vp) {
    if (!out_vp) return;
    pb_memzero(out_vp, (u32)sizeof(*out_vp));
    out_vp->fb_w           = fb_w;
    out_vp->fb_h           = fb_h;
    out_vp->fb_stride      = (fb_stride >= fb_w) ? fb_stride : fb_w;
    out_vp->display_mode   = display_mode;
    out_vp->af_color_green = 0u; /* Pro-Style vivid Red focus box */
    out_vp->show_badge     = 1u;

    if (fb_w == 0u || fb_h == 0u) return;

    u32 img_w = (meta && meta->img_w > 0u) ? (u32)meta->img_w : 11648u;
    u32 img_h = (meta && meta->img_h > 0u) ? (u32)meta->img_h : 8736u;
    u8 ori    = (meta && meta->orientation >= 1u && meta->orientation <= 8u) ? meta->orientation : 1u;

    /* Orientations 5..8 rotate 90/270 degrees, swapping displayed aspect ratio */
    u32 disp_w = (ori >= 5u && ori <= 8u) ? img_h : img_w;
    u32 disp_h = (ori >= 5u && ori <= 8u) ? img_w : img_h;
    if (disp_w == 0u || disp_h == 0u) {
        out_vp->vp_x = 0u;
        out_vp->vp_y = 0u;
        out_vp->vp_w = fb_w;
        out_vp->vp_h = fb_h;
        return;
    }

    /* Pure 32-bit integer cross-multiply fit (zero 64-bit EABI division on ARMv7!):
     * fb_w/fb_h <= 2048 and disp_w/disp_h <= 65535 -> product <= 1.34e8 (fits u32 with 32x headroom). */
    u32 safe_fw = (fb_w <= 4096u) ? fb_w : 4096u;
    u32 safe_fh = (fb_h <= 4096u) ? fb_h : 4096u;
    u32 lhs = disp_w * safe_fh;
    u32 rhs = safe_fw * disp_h;
    u32 vp_w = fb_w;
    u32 vp_h = fb_h;
    if (lhs > rhs) {
        /* Wider than display (e.g. 3:2 / 16:9 / 65:24 on 4:3 LCD) -> letterbox top/bottom */
        vp_w = fb_w;
        vp_h = (safe_fw * disp_h + (disp_w >> 1)) / disp_w;
        if (vp_h == 0u) vp_h = 1u;
        if (vp_h > fb_h) vp_h = fb_h;
    } else if (lhs < rhs) {
        /* Taller than display (e.g. portrait 3:4 on 4:3 LCD) -> pillarbox left/right */
        vp_h = fb_h;
        vp_w = (safe_fh * disp_w + (disp_h >> 1)) / disp_h;
        if (vp_w == 0u) vp_w = 1u;
        if (vp_w > fb_w) vp_w = fb_w;
    }

    out_vp->vp_w = vp_w;
    out_vp->vp_h = vp_h;
    out_vp->vp_x = (fb_w - vp_w) >> 1;
    out_vp->vp_y = (fb_h - vp_h) >> 1;
}

u32 gfx_pro_pb_is_single_photo_unzoomed(void) {
#if defined(__arm__)
    u32 disp_id     = *(volatile const u32 *)PRO_PB_UILIB_DISP_ID_ADDR;
    u32 last_scr_no = (u32)(*(volatile const u16 *)PRO_PB_LAST_SCR_NO_ADDR);
    u32 scr_id      = gfx_pro_pb_resolve_screen_id(disp_id, last_scr_no);
    if (scr_id == PRO_PB_UILIB_LCD_OFF || scr_id == PRO_PB_UILIB_CONT_SAVE) {
        return (*(volatile const u8 *)PRO_PB_UI_MODE_ADDR == PRO_PB_UI_MODE_PLAY) ? 1u : 0u;
    }
    return gfx_pro_pb_is_single_photo_unzoomed_id(scr_id);
#else
    return 0u;
#endif
}

void gfx_pro_pb_reset_live_meta(void) {
    for (u32 spin = 0u; spin < 100000u; ++spin) {
        u32 expected = 0u;
        if (__atomic_compare_exchange_n(&g_pro_pb_live_store.writer_lock, &expected, 1u, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            u32 s = (__atomic_load_n(&g_pro_pb_live_store.seq, __ATOMIC_RELAXED) + 1u) | 1u;
            __atomic_store_n(&g_pro_pb_live_store.seq, s, __ATOMIC_RELEASE);
            pb_dmb();
            pb_memzero(&g_pro_pb_live_store.meta, (u32)sizeof(g_pro_pb_live_store.meta));
            g_pro_pb_live_store.gen++;
            pb_dmb();
            __atomic_store_n(&g_pro_pb_live_store.seq, s + 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pro_pb_live_store.writer_lock, 0u, __ATOMIC_RELEASE);
            return;
        }
        pb_cpu_yield();
    }
}

void gfx_pro_pb_hook_exif_tiff(const u8 *tiff_buf, const void *exif_ctx) {
    if (!pb_ptr_is_plausible_ram(tiff_buf)) return;

    /* Fast TIFF byte-order magic pre-filter ('II',42,0 or 'MM',0,42) */
    int is_le = (tiff_buf[0] == 'I' && tiff_buf[1] == 'I' && tiff_buf[2] == 42u && tiff_buf[3] == 0u);
    int is_be = (tiff_buf[0] == 'M' && tiff_buf[1] == 'M' && tiff_buf[2] == 0u  && tiff_buf[3] == 42u);
    if (!is_le && !is_be) return;

    __atomic_add_fetch(&g_pro_pb_live_store.hook_hits, 1u, __ATOMIC_RELAXED);

    /* Derive exact TIFF byte length from stock exif_ctx (+0x14 -> +0x3C) verified at 0x011A8D78.
     * Use alignment-safe reads and reject truncated/invalid ctx_hdr->0x3C instead of guessing 64 KiB. */
    u32 tiff_len = 65536u;
    if (exif_ctx != 0) {
        if (!pb_ptr_is_plausible_ram(exif_ctx)) return;
        const u8 *ctx_hdr = 0;
        pb_memcpy(&ctx_hdr, (const u8 *)exif_ctx + 0x14u, (u32)sizeof(ctx_hdr));
        if (!pb_ptr_is_plausible_ram(ctx_hdr)) return;
        u32 raw_len = rd_u32_le(ctx_hdr + 0x3Cu);
        if (raw_len < 16u) return;
        tiff_len = (raw_len <= 524288u) ? raw_len : 524288u;
    }
#if defined(__arm__)
    /* Ensure full [tiff_buf, tiff_buf + tiff_len) span stays inside mapped SDRAM [0x00800000, 0x80000000). */
    if ((u64)(unsigned long)tiff_buf + (u64)tiff_len > 0x80000000ull) {
        return;
    }
#endif

    ProPbFocusMeta tmp;
    if (gfx_pro_play_parse_exif_tiff(tiff_buf, tiff_len, &tmp) != 0 || tmp.valid == 0u) {
        return;
    }

    /* Ignore thumbnail / empty-dimension sub-IFD parses (<= 320x320) whether or not they carry
     * AF tags so 9-grid thumbnails and embedded previews never clobber the active full-res photo.
     * Larger images (> 320 px on either side) — including 640x480/800x600 non-Fuji JPGs, panoramas,
     * and exports without MakerNote — publish unconditionally to clear stale AF boxes. */
    if (tmp.img_w <= 320u && tmp.img_h <= 320u) {
        return;
    }

    u32 expected = 0u;
    if (!__atomic_compare_exchange_n(&g_pro_pb_live_store.writer_lock, &expected, 1u, 0,
                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return;
    }
    u32 seq_odd = (__atomic_load_n(&g_pro_pb_live_store.seq, __ATOMIC_RELAXED) + 1u) | 1u;
    __atomic_store_n(&g_pro_pb_live_store.seq, seq_odd, __ATOMIC_RELEASE);
    pb_dmb();
    pb_copy_meta(&g_pro_pb_live_store.meta, &tmp);
    g_pro_pb_live_store.gen++;
    g_pro_pb_live_store.valid_publishes++;
    pb_dmb();
    __atomic_store_n(&g_pro_pb_live_store.seq, seq_odd + 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pro_pb_live_store.writer_lock, 0u, __ATOMIC_RELEASE);
}

i32 gfx_pro_pb_get_live_meta(ProPbFocusMeta *out_meta, u32 *out_gen) {
    if (!out_meta) return 0;
    for (u32 attempt = 0u; attempt < 3u; ++attempt) {
        u32 s0 = __atomic_load_n(&g_pro_pb_live_store.seq, __ATOMIC_ACQUIRE);
        if ((s0 & 1u) != 0u) continue;
        pb_dmb();
        pb_copy_meta(out_meta, &g_pro_pb_live_store.meta);
        u32 gen = g_pro_pb_live_store.gen;
        pb_dmb();
        u32 s1 = __atomic_load_n(&g_pro_pb_live_store.seq, __ATOMIC_ACQUIRE);
        if (s0 == s1) {
            if (out_meta->valid == 0u) return 0;
            if (out_gen) *out_gen = gen;
            return 1;
        }
    }
    out_meta->valid = 0u;
    return 0;
}

#if defined(__arm__)
/*
 * Naked ARMv7 VFPv4-D16 (integer-only) trampoline for 0x011A8C74:
 *   Stock prologue at 0x011A8C74..0x011A8C80:
 *     0x011A8C74: E92D4FF0  push {r4-r11, lr}
 *     0x011A8C78: E28DB020  add  r11, sp, #32
 *     0x011A8C7C: E24DD00C  sub  sp, sp, #12
 *     0x011A8C80: E1A05000  mov  r5, r0
 *   Resume at 0x011A8C84.
 */
__attribute__((naked)) void gfx_pro_tramp_exif_tiff_parse(void) {
    __asm__ volatile(
        "push {r0-r3, r12, lr}\n\t"
        "bl   gfx_pro_pb_hook_exif_tiff\n\t"
        "pop  {r0-r3, r12, lr}\n\t"
        "push {r4-r11, lr}\n\t"
        "add  r11, sp, #32\n\t"
        "sub  sp, sp, #12\n\t"
        "mov  r5, r0\n\t"
        "movw r12, #0x8c84\n\t"
        "movt r12, #0x011a\n\t"
        "bx   r12\n\t"
    );
}
#endif
