/* SPDX-License-Identifier: GPL-2.0-only
 * Playback fixtures. PREVIEW and ES use the regular cache and ring planners.
 * Other rows model decisions only, with no calls to actuators or the OSD.
 * Read-only volatile vectors keep the compiler from folding the decisions. */
#include "pro_trial.h"
#include "pro_fn_bulb_snap.h"
#include "pro_hw_lut_rawconv.h"
#include "pro_precapture.h"

/* pro_sensor_dr_shutter, Tv x 100. Preserve BULB and the mechanical limit.
 * Inputs are the extension flag, P/A priority, curtain mode and sensor slot. */
static int shutter(unsigned i) {
    static const volatile struct { int16_t stock; uint8_t enable,pa,mode,slot; } v[]={
        {-491,1,1,0,0}, {-1182,1,1,0,0}, {-491,0,1,0,0}, {-200,1,0,2,7},
        {1400,1,0,2,14}, {1500,1,0,2,7}, {1500,1,0,0,14}, {1400,1,0,1,14}
    };
    int stock=v[i].stock, es=v[i].mode==2;
    if (stock<0)
        return v[i].enable && stock!=-1182 && (v[i].pa || es) ? -1181 : stock;
    if (!es) return stock>1200 ? 1200 : stock;
    if (v[i].enable && v[i].slot==14 && stock>=1400) return 1500;
    return stock>1400 ? 1400 : stock;
}

/* Classification from gfx_pro_mf_3arrow_draw_osd_abgr, before drawing. */
static int guide(unsigned i) {
    static const volatile int8_t defocus[]={0,-37,-36,-18,0,18,36,37};
    int def=defocus[i], distance=def<0 ? -def : def;
    if (!i) return MF_GUIDE_HIDDEN; /* First sample has zero confidence. */
    if (distance<=18) return MF_GUIDE_LOCKED;
    if (distance<=36) return MF_GUIDE_APPROACHING;
    return def<0 ? MF_GUIDE_FRONT_FOCUS : MF_GUIDE_BACK_FOCUS;
}

static void preview(uint32_t *d) {
    ProRawConvState r;
    pro_rawconv_init(&r);
    /* Numeric cache identity only. No pixel buffer or address is accessed. */
    pro_rawconv_bayer_cache_store(&r,7,256,4096,128,8,8,0);
    d[0]=pro_rawconv_bayer_cache_check(&r,7,256,8,8,0,d+1);
    d[2]=pro_rawconv_should_skip_stage(&r,PRO_RECBF_STAGE_DECODE_RAW,0,0,d[0]);
    d[3]=pro_rawconv_should_skip_stage(&r,PRO_RECBF_STAGE_COMP_MAIN,0,0,0);
    r.save_pending=1;
    d[4]=pro_rawconv_should_skip_stage(&r,PRO_RECBF_STAGE_COMP_MAIN,0,0,0);
    d[5]=pro_rawconv_bayer_cache_check(&r,7,256,8,6,0,0);
    pro_rawconv_invalidate_bayer_cache(&r);
    d[6]=pro_rawconv_bayer_cache_check(&r,7,256,8,8,0,0);
    d[7]=r.stages_skipped;
}

/* pro_power_sd_safe_accel ready masks. The final power stage (0x80)
 * requires both the cleaning interlock and completion of stages 0..6. */
static int power(unsigned i) {
    static const volatile struct { uint8_t ready,overlap,sent,done; } v[]={
        {0,0,0,0}, {0,1,0,0}, {1,0,0,0}, {1,1,15,15},
        {1,1,127,63}, {1,1,127,127}, {1,1,255,127}, {0,1,15,15}
    };
    unsigned allowed=v[i].ready ? 127 : v[i].overlap ? 15 : 0;
    if (v[i].ready && v[i].done==127) allowed|=128;
    return allowed & ~v[i].sent;
}

/* Pass count in the high byte, second-pass action in the low byte.
 * A profile mismatch blocks a second cycle even after the 50 ms gap. */
static int clean(unsigned i) {
    static const volatile struct { uint8_t deep,manual,manual_only,locked,gap,same,inflight; } v[]={
        {0,1,1,1,50,1,0}, {1,0,1,1,50,1,0}, {1,0,0,0,50,1,0}, {1,1,1,1,49,1,0},
        {1,1,1,1,50,1,0}, {1,0,0,1,50,0,0}, {1,0,0,1,50,1,1}, {1,0,0,1,50,1,0}
    };
    if (!v[i].deep || !v[i].locked || (!v[i].manual && v[i].manual_only)) return 256;
    return 512 + (v[i].inflight ? 4 : v[i].gap<50 ? 1 : v[i].same ? 2 : 3);
}

/* pro_dcg_should_use_hcg_hook. Bit 0 is HCG, bit 1 is fallback to stock. */
static int gain(unsigned i) {
    static const volatile struct { uint16_t iso; uint8_t mode,stock; } v[]={
        {100,0,0}, {800,0,1}, {399,2,0}, {400,2,0},
        {1600,1,1}, {1601,1,1}, {0,1,1}, {200,2,1}
    };
    if (v[i].mode==2) return v[i].iso>=400 ? 1 : 2+v[i].stock;
    if (v[i].mode==1) return v[i].iso && v[i].iso<=1600 ? 0 : 2+v[i].stock;
    return v[i].stock;
}

static void readout(uint32_t *d) {
    PreShotRing r;
    static const uint8_t slots[]={2,3,4,8};
    for (unsigned i=0;i<4;++i) {
        d[i]=gfx_pro_preshot_init(&r,slots[i],0x130000000ULL,0x30000000u);
        d[4+i]=d[i] ? r.frame_bytes >> 12 : 0;
    }
}

/* Dry Q8 filter from gfx_pro_ibis_auto_horizon_step. Sweep +15 to -15
 * degrees. Limit correction to +/-1.5 degrees and slew to 38 units per step. */
static void level(uint32_t *d) {
    int smooth=0, bias=0;
    for (unsigned i=1;i<=34;++i) {
        int error=(i<=11 ? 3840 : -3840)-smooth;
        smooth+=error>=0 ? (error+3)/4 : -((-error+3)/4);
        int target=smooth>384 ? -384 : smooth< -384 ? 384 : -smooth;
        int delta=target-bias;
        bias+=delta>38 ? 38 : delta< -38 ? -38 : delta;
        if (i==1 || i==11 || i==14 || i==34) {
            *d++=(uint32_t)smooth;
            *d++=(uint32_t)bias;
        }
    }
}

uint32_t pro_trial_extra(uint32_t option, uint32_t *d) {
    static const int32_t expected[8][8]={
        {-1181,-1182,-491,-1181,1500,1400,1200,1200},
        {0,1,3,4,4,4,3,2},
        {1,4096,1,1,0,0,0,2},
        {0,15,127,112,0,128,0,0},
        {256,256,256,513,514,515,516,514},
        {0,1,2,1,0,3,3,3},
        {4,6,5,55,38080,27408,31403,3484},
        {960,-38,3678,-384,-669,-346,-3831,384}
    };
    if (!d || !option || option>8) return 0;
    if (option==3) preview(d);
    else if (option==7) readout(d);
    else if (option==8) level(d);
    else for (unsigned i=0;i<8;++i) {
        switch (option) {
            case 1: d[i]=(uint32_t)shutter(i); break;
            case 2: d[i]=(uint32_t)guide(i); break;
            case 4: d[i]=(uint32_t)power(i); break;
            case 5: d[i]=(uint32_t)clean(i); break;
            case 6: d[i]=(uint32_t)gain(i); break;
        }
    }
    for (unsigned i=0;i<8;++i)
        if (d[i]!=(uint32_t)expected[option-1][i]) return 0;
    return 1;
}
