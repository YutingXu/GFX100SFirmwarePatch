/* SPDX-License-Identifier: GPL-2.0-only
 * Synthetic fixtures for tests/arm_wiring.c. Count guest instruction
 * callbacks, not host time or hardware cycles. */
#include <math.h>
static uint64_t steps;
static void count_instruction(uc_engine *emu, uint64_t address, uint32_t size, void *data) {
    (void)emu; (void)address; (void)size; (void)data;
    ++steps;
}

static uint32_t seed;
static int noise_sample(void) {
    seed = seed * 1664525u + 1013904223u;
    return (int)(seed >> 24) - 128;
}

/* A wide-integer reference, deliberately independent of the ARM fast paths. */
static unsigned reference_sample(int l, int h, int ob, int sat, int gain, int low, int high, int weight) {
    if (l > sat) l = sat;
    int64_t x = h - ob;
    if (x >= high) return l;
    int64_t v = ob + (x * 256 + (x < 0 ? -gain/2 : gain/2)) / gain;
    if (llabs(v - l) > (sat - ob + 127) / 128) return l;
    v = (v*(256-weight) + (int64_t)l*weight + 128)/256;
    if (x <= low) return v;
    return (v * (high - x) + l * (x - low) + (high - low)/2) / (high - low);
}

static double psnr(double mse, int peak) {
    return 10.0 * log10((double)peak * peak / mse);
}

enum { N_STACK = 16384 };
/* Confirm the DRIVE dispatcher actually applies the estimated weight and
 * uses the pitch in samples. A clean ramp cannot distinguish these paths. */
static void test_weighted_dispatch(int depth, const uint16_t *low, const uint16_t *high,
                                   const uint16_t *expected) {
    const uint32_t code=0x420000, ops=code+128, shutter=code+256;
    const uint32_t job=0x430000, desc=job+4096, raw=0x500000, scratch=0x520000;
    const uint32_t callbacks[]={code,0,0,code+24,0,shutter,code+28,0,0};
    const uint32_t geometry[12]={0,0,0x20000000,0,0,0,0,256,256,128};
    uint32_t frame[]={1,0,2,0,256,raw,scratch,N_STACK/2,N_STACK,3,11};
    uint32_t es=3;
    static uint16_t result[N_STACK];
    check(uc_mem_write(cpu,ops,callbacks,sizeof callbacks));
    check(uc_mem_write(cpu,desc,geometry,sizeof geometry));
    check(uc_mem_write(cpu,shutter,&es,4));
    call(addr(gfx_pro_lnd_dgo_set_ops),ops,0,0,0);
    assert(engine_dgo()==1 && engine_on());
    for (unsigned i=0;i<2;i++) {
        frame[1]=frame[3]=i;
        frame[4]=i ? 1024 : 256;
        check(uc_mem_write(cpu,job,frame,sizeof frame));
        check(uc_mem_write(cpu,raw,i ? high : low,sizeof result));
        assert(!call(addr(gfx_pro_hook_recbf_compress_raw),job,depth==16,desc,0));
        assert(engine_on()==!i);
        check(uc_mem_read(cpu,raw,result,sizeof result));
        assert(!memcmp(result,i ? expected : low,sizeof result));
    }
    assert(!engine_on());
    engine_off();
    call(addr(gfx_pro_lnd_dgo_set_ops),0,0,0,0);
}

static void test_pair(int depth, int scenario) {
    const uint32_t a = 0x500000, b = 0x510000, p = 0x520000;
    const int ob = depth == 14 ? 1024 : 4096, sat = (1 << depth) - 1, span = sat - ob;
    const int gain = scenario == 4 ? 857 : 1024;
    const int lo = scenario == 4 ? 313 : span * 3/4;
    const int hi = scenario == 4 ? 938 : span * 15/16;
    uint16_t params[] = {N_STACK,0,ob,sat,gain,scenario == 4 ? lo : 0,scenario == 4 ? hi : 0,0};
    static uint16_t l[N_STACK], h[N_STACK], out[N_STACK], truth[N_STACK];
    const char *names[] = {"shadows", "ramp", "movement", "knee", "custom", "equal-noise",
                           "shared-noise", "shot+read", "noisy-HCG"};
    seed = 42;
    for (unsigned i = 0; i < N_STACK; ++i) {
        int value = (int)(i % 256) * (ob/1024);
        if (scenario == 1) value = (int)((int64_t)i * span / (N_STACK - 1));
        if (scenario == 3) value = (lo + (int)i % (hi-lo+1)) / 4;
        if (scenario == 4) value = i % 512;
        truth[i] = ob + value;
        /* Independent synthetic read noise. HCG has either 1/4 the normalized
         * noise amplitude or equal amplitude, depending on the scenario. */
        int nl = noise_sample() * (ob/1024) / 4;
        int nh = noise_sample() * (ob/1024) / (scenario == 5 ? 1 : 4);
        if (scenario == 6) nh = nl*4; /* fully correlated */
        if (scenario == 7) {
            /* Independent, signal-dependent noise plus read noise. This
             * variance proxy is deliberately not a calibrated IMX461 model. */
            double sigma = sqrt((double)value * (ob/1024)) / 74.0;
            nl += (int)lround(sigma * noise_sample());
            nh += (int)lround(4 * sigma * noise_sample());
        }
        if (scenario == 8) { nl /= 4; nh *= 2; }
        int lv = ob + value + nl, hv = ob + (value * gain + 128)/256 + nh;
        if (scenario == 2) {
            if (i & 1) lv += ob;
            else hv += ob * 4;
        }
        l[i] = lv > sat ? sat : lv;
        h[i] = hv > sat ? sat : hv;
    }
    check(uc_mem_write(cpu, a, l, sizeof l));
    check(uc_mem_write(cpu, b, h, sizeof h));
    check(uc_mem_write(cpu, p, params, sizeof params));
    steps = 0;
    unsigned weight = call(addr(pro_dgo_shadow_weight), a, b, 128, p);
    assert(weight <= 256);
    if (scenario == 0 || scenario == 2 || scenario == 3) assert(!weight);
    if (scenario == 5) assert(weight == 128);
    if (scenario == 8) assert(weight >= 160);
    params[7] = weight;
    check(uc_mem_write(cpu, p, params, sizeof params));
    unsigned setup = steps;
    assert(setup && (scenario == 4 || setup >= 2048));
    steps = 0;
    call(addr(pro_dgo_fuse_bayer16), a, b, b, p);
    assert(steps >= 4*N_STACK);
    check(uc_mem_read(cpu, b, out, sizeof out));
    double before = 0, after = 0;
    for (unsigned i = 0; i < N_STACK; ++i) {
        assert(out[i] == reference_sample(l[i], h[i], ob, sat, gain, lo, hi, weight));
        if (scenario == 2 || h[i] >= ob + hi) assert(out[i] == l[i]);
        double x = (int)l[i] - truth[i], y = (int)out[i] - truth[i];
        before += x*x;
        after += y*y;
    }
    if (scenario == 0) assert(after < before / 14);
    if (scenario == 5) assert(after < before * 0.54);
    if (scenario == 6) assert(after == before);
    if (scenario >= 7) assert(after < before);
    if (!slot) {
        printf("DGO %db %-11s weight %3u setup %6u %6.2f ARM insn/sample",
               depth,names[scenario],weight,setup,(double)steps/N_STACK);
        if (scenario != 2)
            printf(" PSNR %.2f -> %.2f dB (%+.2f)",psnr(before/N_STACK,span),
                   psnr(after/N_STACK,span),10*log10(before/after));
        puts("");
    }
    if (scenario == 5) test_weighted_dispatch(depth,l,h,out);
}

/* Exercise the real compressor dispatcher, including the final addition,
 * rounding, buffer ownership checks and simulated cache completion. */
static void test_stack_cost(void) {
    const uint32_t code=0x420000, ops=code+128, job=0x430000, desc=job+4096;
    const uint32_t raw=0x500000, scratch=0x520000;
    uint32_t callbacks[9]={code,0,0,code+24,0,0,0,0,0};
    uint32_t frame[]={7,0,8,0,256,raw,scratch,N_STACK,N_STACK,3,11};
    uint32_t geometry[12]={0,0,0x20000000,0,0,0,0,256,256,128};
    static uint16_t plane[N_STACK];
    uint32_t expected[N_STACK]={0};
    check(uc_mem_write(cpu, ops, callbacks, sizeof callbacks));
    check(uc_mem_write(cpu, desc, geometry, sizeof geometry));
    call(addr(gfx_pro_lnd_dgo_set_ops),ops,0,0,0);
    engine_nd(3);
    seed=1337;
    for (int i=0; i<8; ++i) {
        frame[1]=i;
        for (int j=0; j<N_STACK; ++j) {
            plane[j]=(uint16_t)(noise_sample()*256 + 32768 + (j&255));
            expected[j]+=plane[j];
        }
        check(uc_mem_write(cpu,job,frame,sizeof frame));
        check(uc_mem_write(cpu,raw,plane,sizeof plane));
        steps=0;
        assert(!call(addr(gfx_pro_hook_recbf_compress_raw),job,1,desc,0));
        assert(steps >= N_STACK);
        if (!slot && (i<2 || i==7)) printf("ND8 frame %d %6.2f ARM insn/sample\n",i+1,(double)steps/N_STACK);
    }
    check(uc_mem_read(cpu,raw,plane,sizeof plane));
    for (unsigned j=0; j<N_STACK; ++j) assert(plane[j]==(expected[j]+4)/8);
    assert(!engine_on());
    /* Odd row widths and offsets include scalar tails, narrow alignments
     * and all accumulation depths. Guard words flank the active image. */
    uint32_t serial=8;
    for (uint32_t power=1; power<=6; ++power) {
        for (unsigned offset=0; offset<=2; offset+=2) {
            const uint32_t count=1u<<power;
            uint16_t small[37];
            uint32_t sums[35]={0};
            geometry[7]=geometry[8]=14;
            geometry[9]=5;
            check(uc_mem_write(cpu,desc,geometry,sizeof geometry));
            frame[0]=serial++;
            frame[2]=count;
            frame[5]=raw+4+offset;
            frame[7]=frame[8]=35;
            engine_nd(power);
            for (uint32_t i=0; i<count; ++i) {
                frame[1]=i;
                small[0]=0xabcd;
                small[36]=0x789a;
                for (int j=0; j<35; ++j) {
                    small[j+1]=j==0 ? 65535 : (uint16_t)(noise_sample()*256 + 32768 + i);
                    sums[j]+=small[j+1];
                }
                check(uc_mem_write(cpu,job,frame,sizeof frame));
                check(uc_mem_write(cpu,frame[5]-2,small,sizeof small));
                assert(!call(addr(gfx_pro_hook_recbf_compress_raw),job,1,desc,0));
            }
            check(uc_mem_read(cpu,frame[5]-2,small,sizeof small));
            assert(small[0]==0xabcd && small[36]==0x789a);
            for (int j=0; j<35; ++j) assert(small[j+1]==(sums[j]+count/2)/count);
            assert(!engine_on());
        }
    }
    engine_off();
    call(addr(gfx_pro_lnd_dgo_set_ops),0,0,0,0);
}

static void test_arm_stack(void) {
    uc_hook hook;
    check(uc_hook_add(cpu,&hook,UC_HOOK_CODE,count_instruction,NULL,1,0));
    /* Code translated before hook installation lacks counter callbacks.
     * This includes the full-frame pass and provider stubs shared by slots. */
    check(uc_ctl_flush_tb(cpu));
    for(int depth=14;depth<=16;depth+=2)
        for(int s=0;s<=8;++s) test_pair(depth,s);
    test_stack_cost();
    check(uc_hook_del(cpu,hook));
    check(uc_ctl_flush_tb(cpu));
}

#ifdef FULL_FRAME
/* Exercise the entire RAW plane with the same dispatcher used by DRIVE.
 * The extra address range is private guest RAM. No camera mappings are used.
 * Repeat a 32-row pattern and verify every sample, including the tail. */
static void test_full_frame(void) {
    enum { W=11648, H=8736, N=W*H, BLOCK=W*32 };
    const uint32_t code=0x420000, ops=code+128, shutter=code+256;
    const uint32_t job=0x430000, desc=job+4096, raw=0x10000000, scratch=0x20000000;
    const uint32_t callbacks[]={code,0,0,code+24,0,shutter,code+28,0,0};
    const uint32_t geometry[12]={0,0,raw,0,0,0,0,W*2,W*2,H};
    static uint16_t input[BLOCK], output[BLOCK], expected[BLOCK];
    uint32_t es=3;
    check(uc_mem_map(cpu,raw,0x0d000000,UC_PROT_READ|UC_PROT_WRITE));
    check(uc_mem_map(cpu,scratch,0x19000000,UC_PROT_READ|UC_PROT_WRITE));
    check(uc_mem_write(cpu,ops,callbacks,sizeof callbacks));
    check(uc_mem_write(cpu,desc,geometry,sizeof geometry));
    check(uc_mem_write(cpu,shutter,&es,4));
    call(addr(gfx_pro_lnd_dgo_set_ops),ops,0,0,0);
    for (unsigned mode=0; mode<3; ++mode) {
        const unsigned depth16=mode!=1, ob=depth16?4096:1024, sat=depth16?65535:16383;
        uint32_t frame[]={100+mode,0,2,0,256,raw,scratch,mode?N/2:N,N,3,11};
        if (mode) assert(engine_dgo()==1); else engine_nd(1);
        for (unsigned phase=0; phase<2; ++phase) {
            frame[1]=phase;
            if (phase && mode) { frame[3]=1; frame[4]=1024; }
            for (unsigned i=0;i<BLOCK;++i) {
                if (mode) {
                    unsigned x=i%(sat-ob+1);
                    unsigned v=ob+(phase?4:1)*x;
                    input[i]=v>sat?sat:v;
                    expected[i]=ob+x;
                } else {
                    input[i]=(uint16_t)(i*167 + phase*397);
                    expected[i]=phase?(expected[i]+input[i]+1)/2:input[i];
                }
            }
            for (unsigned i=0;i<N;i+=BLOCK)
                check(uc_mem_write(cpu,raw+2*i,input,sizeof input));
            check(uc_mem_write(cpu,job,frame,sizeof frame));
            full_plane=1;
            assert(!call(addr(gfx_pro_hook_recbf_compress_raw),job,depth16,desc,0));
            full_plane=0;
            assert(engine_on()==!phase);
        }
        for (unsigned i=0;i<N;i+=BLOCK) {
            check(uc_mem_read(cpu,raw+2*i,output,sizeof output));
            assert(!memcmp(expected,output,sizeof output));
        }
        printf("Slot %c full %ux%u %s passed\n",'A'+slot,W,H,
               mode ? (depth16 ? "DGO16" : "DGO14") : "ND2");
        fflush(stdout);
    }
    engine_off();
    call(addr(gfx_pro_lnd_dgo_set_ops),0,0,0,0);
    check(uc_mem_unmap(cpu,raw,0x0d000000));
    check(uc_mem_unmap(cpu,scratch,0x19000000));
}
#endif
