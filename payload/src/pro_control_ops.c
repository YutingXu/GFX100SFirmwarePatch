/* SPDX-License-Identifier: GPL-2.0-only */
#include "pro_control_ops.h"

/* Suppress isolated changes and global scene cuts. A sustained subject can
 * fire only once. Require two clean frames before rearming. */
unsigned pro_trap_update(ProTrap *s, unsigned changed, unsigned contrast, unsigned ready) {
    if (!s) return 0;
    if (!ready || changed>60 || contrast<12) {
        s->seen=s->quiet=0;
        return 0;
    }
    if (changed<8) {
        s->seen=0;
        if (s->quiet<2) ++s->quiet;
        if (s->quiet==2) s->latched=0;
        return 0;
    }
    s->quiet=0;
    if (s->latched || ++s->seen<3) return 0;
    s->latched=1;
    return 1;
}

/* Interruption, disconnected lens or stale position means no command. */
int pro_focus_next(uint16_t position, uint16_t target, uint16_t low, uint16_t high,
                   uint16_t step, int feedback_ok, int cancel) {
    if (!feedback_ok || cancel || position<low || position>high || !step) return -1;
    int end=target<low ? low : target>high ? high : target;
    int delta=end-(int)position;
    return position+(delta>step ? step : delta<-(int)step ? -(int)step : delta);
}

void pro_recall_update(ProRecall *s, ProShooting *current, const ProShooting *preset,
                       unsigned held, unsigned valid) {
    if (!s || !current) return;
    if (!held || !valid) {
        if (s->held) *current=s->saved;
        s->held=0;
        s->wait_release=!valid;
    } else if (!s->held && !s->wait_release && preset &&
               preset->iso && preset->aperture10 && preset->speed) {
        s->saved=*current;
        *current=*preset;
        s->held=1;
    }
}

static int clip(int x,int low,int high) {
    return x<low ? low : x>high ? high : x;
}

unsigned pro_dial_update(ProDials *s, unsigned dial, int clicks) {
    if (!s || dial>1 || clicks < -127 || clicks > 127) return 0;
    int8_t *v=dial ? &s->shadows : &s->exposure;
    *v=(int8_t)clip(*v+clicks,-3,3);
    return 1;
}

/* First dial adjusts exposure in thirds of a stop. The second adjusts the
 * midtone curve, with a fixed black and white point and monotone response. */
unsigned pro_dial_luma(const ProDials *s, unsigned code) {
    static const uint16_t gain[]={512,645,813,1024,1290,1625,2048};
    if (!s || code>1023) return UINT32_MAX;
    int x=clip((code*gain[clip(s->exposure,-3,3)+3]+512)>>10,0,1023);
    return x+(x*(1023-x)*clip(s->shadows,-3,3))/4096;
}

unsigned pro_star_width(const uint8_t image[49], uint8_t black) {
    if (!image) return UINT32_MAX;
    int sum=0,mx=0,my=0,radial=0;
    for (int i=0;i<49;i++) {
        if (image[i]==255) return UINT32_MAX;
        int a=image[i]-black;
        if (a<=0) continue;
        int x=i%7-3,y=i/7-3;
        sum+=a; mx+=x*a; my+=y*a; radial+=a*(x*x+y*y);
    }
    if (sum<16) return UINT32_MAX;
    int cx=mx*16/sum,cy=my*16/sum;
    return (radial*256)/sum-cx*cx-cy*cy;
}

int pro_star_pick(const uint32_t *widths, unsigned count) {
    if (!widths || count<3 || count>256) return -1;
    unsigned best=0;
    for (unsigned i=1;i<count;++i) if (widths[i]<widths[best]) best=i;
    if (!best || best+1==count || widths[best]==widths[best+1] ||
        widths[best-1]==UINT32_MAX || widths[best+1]==UINT32_MAX) return -1;
    return (int)best;
}

/* Test only the common fully open interval. The timing inputs have to
 * come from a measured shutter profile. No flash trigger is issued. */
unsigned pro_flash_window(unsigned exposure, unsigned travel, unsigned delay,
                          unsigned pulse, unsigned rolling) {
    return !rolling && travel && pulse && delay>=travel && delay<exposure &&
           pulse<=exposure-delay;
}

unsigned pro_recipe_apply(const ProRecipe *r, uint8_t rgb[3]) {
    if (!r || !rgb || r->film>3 || r->warmth < -9 || r->warmth>9 ||
        r->shadow < -4 || r->shadow>4 || r->highlight < -4 || r->highlight>4) return 0;
    for (int c=0;c<3;++c) {
        int v=rgb[c],tone=(r->shadow*(255-v)+r->highlight*v)/64;
        rgb[c]=(uint8_t)clip(v+tone+(1-c)*r->warmth,0,255);
    }
    return 1;
}

/* Estimate the adapted focal length, effective f-number (both x10) and
 * a reciprocal hand-held shutter denominator for a given converter. */
unsigned pro_adapted_profile(unsigned mm,unsigned aperture10,unsigned pct,uint32_t out[3]) {
    if (!out || mm<4 || mm>2000 || aperture10<7 || aperture10>640 || pct<50 || pct>300)
        return 0;
    out[0]=(mm*pct+5)/10;
    out[1]=(aperture10*pct+50)/100;
    out[2]=(out[0]+9)/10;
    return 1;
}
