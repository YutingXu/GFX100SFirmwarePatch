/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_trial_codec.h"

static unsigned diff(unsigned a, unsigned b) { return a > b ? a-b : b-a; }
static unsigned mean(unsigned sum, unsigned n, unsigned ref) {
    return n ? (sum + n/2)/n : ref;
}

void pro_stack_drop(ProStackRGB *s, const uint16_t *tap, unsigned stride,
                    unsigned x2, unsigned y2, unsigned tolerance) {
    /* Point overlap in quarter-pixel units. At integral shifts only the
     * first tap contributes. Half-pixel shifts split the support equally. */
    for (unsigned i = 0; i < 4; ++i) {
        unsigned x = i&1, y = i>>1;
        unsigned w = (x2&1 ? 1 : 2-2*x) * (y2&1 ? 1 : 2-2*y);
        if (!w) continue;
        unsigned c = ((x2/2+x)&1) + ((y2/2+y)&1);
        unsigned v = tap[y*stride+x];
        if (diff(v,s->ref[c]) > tolerance) ++s->rejected;
        else { s->sum[c] += v*w; s->weight[c] += w; }
    }
}

void pro_stack_rgb(const ProStackRGB *s, uint16_t rgb[3]) {
    for (unsigned i = 0; i < 3; ++i)
        rgb[i] = mean(s->sum[i],s->weight[i],s->ref[i]);
}

unsigned pro_stack_bracket(unsigned index, unsigned focus_count, unsigned ae_count,
                           ProStackShot *shot) {
    if (!(ae_count&1) || index/4/ae_count >= focus_count) return 0;
    shot->focus = index/4/ae_count;
    shot->ev = (int)(index/4%ae_count) - (int)(ae_count/2);
    shot->x = (index ^ (index>>1)) & 1;
    shot->y = (index>>1)&1;
    return 1;
}

static unsigned edge(const uint16_t *p, unsigned w) {
    return diff(4*p[w+1],p[1]+p[w]+p[w+2]+p[2*w+1]);
}
unsigned pro_stack_focus(const uint16_t *a, const uint16_t *b, unsigned stride) {
    return edge(b,stride) > edge(a,stride);
}
uint16_t pro_stack_trail(uint16_t prior, uint16_t sample, uint16_t dark, unsigned keep_q8) {
    unsigned fresh = sample > dark ? sample-dark : 0;
    unsigned old = keep_q8 < 256 ? (prior*keep_q8+128)/256 : prior;
    return old > fresh ? old : fresh;
}

void pro_stack_register_tile(ProStackTile *s, const uint16_t *window, unsigned stride,
                             unsigned tolerance, ProStackShift *shift) {
    /* Even shifts preserve Bayer color. Evaluate the center first, so flat
     * tiles and exact ties stay put. */
    unsigned best = ~0u, offset = 0;
    for (unsigned k = 0; k < 9; ++k) {
        unsigned n = k ? (k <= 4 ? k-1 : k) : 4;
        unsigned x = 2*(n%3), y = 2*(n/3);
        unsigned base = y*stride+x, cost = 0;
        for (unsigned i = 0; i < 4; ++i)
            cost += diff(window[base+(i/2)*stride+(i&1)],s->ref[i]);
        if (cost < best) {
            best = cost;
            offset = base;
            shift->x = (int)x-2;
            shift->y = (int)y-2;
        }
    }
    for (unsigned i = 0; i < 4; ++i) {
        unsigned v = window[offset+(i/2)*stride+(i&1)];
        if (diff(v,s->ref[i]) > tolerance) ++s->rejected;
        else { s->sum[i] += v; ++s->count[i]; }
    }
}

void pro_stack_linear(const ProStackTile *s, uint16_t out[4]) {
    for (unsigned i = 0; i < 4; ++i)
        out[i] = mean(s->sum[i],s->count[i],s->ref[i]);
}

/* Little-endian TIFF. Keep the fixed fields in read-only memory and emit
 * the four variable fields directly to the caller's streaming sink. */
typedef struct { uint16_t tag, type; uint32_t count, value; } DngEntry;
enum { N_TAG = 24, MODEL = 16+N_TAG*12, DATA = MODEL+16+9*8+3*8 };
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ && sizeof(DngEntry) == 12,
               "DNG serialization requires little-endian words");

static unsigned dng_header(unsigned w, unsigned h, unsigned bits, unsigned bytes,
                           unsigned compression, ProStackSink write, void *ctx) {
    static const uint16_t prefix[] = {0x4949,42,8,0,N_TAG};
    static const DngEntry tags[] = {
        {254,4,1,0}, {256,4,1,0}, {257,4,1,0}, {258,3,1,16}, {259,3,1,1},
        {262,3,1,32803}, {273,4,1,DATA}, {274,3,1,1}, {277,3,1,1},
        {278,4,1,0}, {279,4,1,0}, {284,3,1,1}, {33421,3,2,0x20002},
        {33422,1,4,0x02010100}, {50706,1,4,0x101}, {50707,1,4,0x101},
        {50708,2,13,MODEL}, {50710,1,3,0x20100}, {50711,3,1,1},
        {50714,3,1,0}, {50717,4,1,65535}, {50721,10,9,MODEL+16},
        {50728,5,3,MODEL+16+72}, {50778,3,1,21}
    };
    static const struct {
        uint16_t next_and_pad[3];
        char model[16];
        int32_t matrix[18];
        uint32_t white[6];
    } __attribute__((packed)) tail = {
        {0}, "Trial RGGB16",
        {32405,10000,-15371,10000,-4985,10000,
         -9693,10000,18760,10000,415,10000,
         556,10000,-2040,10000,10572,10000},
        {1,1,1,1,1,1}
    };
    _Static_assert(sizeof(prefix)+sizeof(tags)+sizeof(tail)==DATA,"DNG strip offset");
    if (!write(ctx,prefix,sizeof prefix)) return 0;
    for (unsigned i = 0; i < N_TAG; ++i) {
        const DngEntry *entry = tags+i;
        DngEntry field;
        if (i == 1 || i == 2 || i == 3 || i == 4 || i == 9 || i == 10 || i == 20) {
            field.tag = entry->tag;
            field.type = entry->type;
            field.count = 1;
            field.value = i == 1 ? w : i == 3 ? bits : i == 4 ? compression : i == 10 ? bytes :
                          i == 20 ? (1u<<bits)-1u : h;
            entry = &field;
        }
        if (!write(ctx,entry,sizeof *entry)) return 0;
    }
    if (bits == 12) {
        static const char name[16] = "Trial RGGB12";
        if (!write(ctx,tail.next_and_pad,sizeof tail.next_and_pad) ||
            !write(ctx,name,sizeof name) ||
            !write(ctx,(const uint8_t *)&tail+22,sizeof tail-22)) return 0;
    } else if (!write(ctx,&tail,sizeof tail)) return 0;
    return DATA;
}

unsigned pro_dng12_header(uint32_t w, uint32_t h, ProStackSink write, void *ctx) {
    if (!w || !h || ((w|h)&1) || !write || w/2 > (UINT32_MAX-DATA)/3/h) return 0;
    return dng_header(w,h,12,(w/2)*3*h,1,write,ctx);
}

unsigned pro_ljpeg12_header(unsigned w, unsigned h, unsigned strip_bytes,
                          ProStackSink write, void *ctx) {
    if (!w || !h || ((w|h)&1) || w>8192 || h>8192 || !write ||
        !strip_bytes || strip_bytes>UINT32_MAX-DATA) return 0;
    return dng_header(w,h,12,strip_bytes,7,write,ctx);
}

unsigned pro_stack_dng(const uint16_t *raw, unsigned w, unsigned h,
                       unsigned stride, ProStackSink write, void *ctx) {
    if (!raw || !write || !w || !h || ((w|h)&1) || stride<w ||
        stride > (0x7fffffffu-DATA/2)/h) return 0;
    unsigned bytes = 2*w*h;
    if (!dng_header(w,h,16,bytes,1,write,ctx)) return 0;
    for (unsigned y = 0; y < h; ++y)
        if (!write(ctx,raw+y*stride,w*2)) return 0;
    return DATA+bytes;
}

static int check_block(void *ctx, const void *block, unsigned n) {
    uint32_t *check = ctx;
    const uint8_t *p = block;
    while (n--) check[0] += (++check[1]) * *p++;
    return 1;
}

static __attribute__((noinline)) unsigned check_dng(const uint32_t *d) {
    uint16_t tile[4];
    uint32_t check[2] = {0,0};
    for (unsigned i = 0; i < 4; ++i) tile[i] = d[i+1];
    /* Position-weighted byte sum of the complete known 424-byte test file. */
    return pro_stack_dng(tile,2,2,2,check_block,check) == DATA+8 &&
           check[1] == DATA+8 && check[0] == 3164060u;
}

static void test_drops(unsigned frames, uint32_t *d) {
    ProStackRGB s;
    s.rejected = 0;
    for (unsigned j = 0; j < 3; ++j) {
        s.ref[j] = 100*(j+1);
        s.weight[j] = 0;
        s.sum[j] = 0;
    }
    uint16_t tap[4], out[3];
    for (unsigned i = 0; i < frames; ++i) {
        for (unsigned j = 0; j < 4; ++j) {
            unsigned phase = (i^j)&3;
            tap[j] = 100 + 100*(phase&1) + 102*(phase>>1) - 2*(phase == 3) + 8*(i/4);
        }
        if (frames == 4 && i == 1) tap[0] = 8000;
        pro_stack_drop(&s,tap,2,2*(i&1)+i/4,(i&2)+i/4,16);
    }
    pro_stack_rgb(&s,out);
    d[0] = frames;
    d[4] = s.rejected;
    for (unsigned i = 0; i < 3; ++i) { d[1+i] = out[i]; d[5+i] = s.weight[i]; }
}

static void test_bracket(uint32_t *d) {
    ProStackShot shot;
    for (unsigned k = 0; k <= 24; ++k) {
        if (!pro_stack_bracket(k,2,3,&shot)) break;
        ++d[0];
        unsigned phase = 2*shot.y + shot.x;
        ++d[4+phase];
        if (phase == 0) ++d[1];
        if (shot.focus == (int)(k/12)) ++d[2];
        if (shot.ev == (int)(k/4%3)-1) ++d[3];
    }
}

static void test_focus(uint32_t *d) {
    uint16_t a[9], b[9];
    for (unsigned i = 0; i < 9; ++i) a[i] = b[i] = 100;
    for (unsigned i = 0; i < 4; ++i) {
        a[4] = i&1 ? 100 : 180;
        b[4] = i < 2 ? 120 : 20;
        d[i] = pro_stack_focus(a,b,3);
        d[i+4] = d[i] ? b[4] : a[4];
    }
}

static void test_trail(uint32_t *d) {
    static const uint16_t samples[] = {1000,800,50,50,900,90,80,0};
    unsigned last = 0;
    for (unsigned i = 0; i < 8; ++i)
        d[i] = last = pro_stack_trail(last,samples[i],100,i < 2 ? 256 : 192);
}

static void test_tiles(unsigned mode, uint32_t *d) {
    unsigned n = mode == 7 ? 8 : 4;
    unsigned zones = mode == 8 ? 2 : 1;
    uint16_t chart[72], out[4];
    ProStackTile s[2];
    for (unsigned z = 0; z < zones; ++z) {
        s[z].rejected = 0;
        for (unsigned j = 0; j < 4; ++j) {
            s[z].ref[j] = 1000*(4*z+j+1);
            s[z].sum[j] = 0;
            s[z].count[j] = 0;
        }
    }
    for (unsigned i = 0; i < n; ++i) {
        for (unsigned j = 0; j < 36*zones; ++j) chart[j] = 0;
        for (unsigned z = 0; z < zones; ++z) {
            int dx = i&1 ? (z ? -2 : 2) : 0;
            int dy = (i&2) && zones == 1 ? 2 : 0;
            unsigned start = 36*z + 6*(2+dy) + 2+dx;
            for (unsigned j = 0; j < 4; ++j)
                chart[start+6*(j/2)+(j&1)] = s[z].ref[j]+2*i;
            if (i+1 == n && zones == 1) chart[start] += 1000;
            ProStackShift found;
            pro_stack_register_tile(s+z,chart+36*z,6,24,&found);
            if (found.x != dx || found.y != dy) return;
            if (zones == 2) d[5+z] += found.x != 0;
            else { d[6] += found.x != 0; d[7] += found.y != 0; }
        }
    }
    d[0] = n;
    for (unsigned z = 0; z < zones; ++z) {
        pro_stack_linear(s+z,out);
        for (unsigned j = 0; j < 4/zones; ++j) d[1+2*z+j] = out[j];
        d[zones == 2 ? 7 : 5] += s[z].rejected;
    }
}

static __attribute__((noinline)) uint32_t run_stack(uint32_t opt, uint32_t *d) {
    static const uint16_t expected[8][8] = {
        {4,100,202,300,1,4,4,4}, {8,104,205,304,0,8,16,8},
        {24,6,24,24,6,6,6,6}, {0,1,0,1,180,120,180,20},
        {900,900,675,506,800,600,450,338}, {4,1002,2003,3003,4003,1,2,2},
        {8,1006,2007,3007,4007,1,4,4}, {4,1003,2003,5003,6003,2,2,0}
    };
    if (!d || !opt || opt > 8) return 0;
    for (unsigned i = 0; i < 8; ++i) d[i] = 0;
    if (opt < 3) test_drops(4*opt,d);
    else if (opt == 3) test_bracket(d);
    else if (opt == 4) test_focus(d);
    else if (opt == 5) test_trail(d);
    else test_tiles(opt,d);
    for (unsigned i = 0; i < 8; ++i)
        if (d[i] != expected[opt-1][i]) return 0;
    return 1;
}

uint32_t pro_trial_stack(uint32_t opt, uint32_t *d) {
    return run_stack(opt,d) && (opt != 7 || check_dng(d));
}
