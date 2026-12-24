/* SPDX-License-Identifier: GPL-2.0-only
 * Repeatable ARM instruction counts and output checks for image processing.
 * The instruction hook counts guest execution, not camera time. */

static uint32_t sample_signature(const uint8_t *bytes, size_t size) {
    uint32_t value = 2166136261u;
    for (size_t i=0; i<size; ++i) value = (value ^ bytes[i])*16777619u;
    return value;
}

static void check_transfer_cost(void) {
    enum { OUT=0x3000000, N=4096*4 };
    static uint16_t nodes[N];
    for (unsigned profile=1; profile<=6; ++profile) {
        steps=0;
        assert(call(addr(pro_log_build_hw_3dlut_12b),profile,OUT,0,0)==1);
        assert(steps>4096);
        check(uc_mem_read(cpu,OUT,nodes,sizeof nodes));
        for (unsigned i=0; i<4096; ++i) {
            assert(nodes[4*i+3]==0);
            for (unsigned c=0; c<3; ++c) {
                uint16_t code=nodes[4*i+c];
                assert(code<=4095);
                if (profile!=1 && profile!=4)
                    assert(code==nodes[4*((i>>(4*c))&15)]);
            }
        }
        uint32_t hash=sample_signature((const uint8_t *)nodes,sizeof nodes);
        /* Pre-optimization full-table fingerprints from the ARM build. */
        static const uint32_t expected[]={0xb53f636f,0xf7441dd5,0xd348252d,
                                          0x86fca8c6,0xfa2bf425,0x5d318a8d};
        assert(hash==expected[profile-1]);
        if (!slot) printf("L19 profile %u: %llu instructions, output %08x\n",
                          profile,(unsigned long long)steps,hash);
    }
}

#ifdef pro_iq_render_rgb8_a
static void check_render_cost(void) {
    enum { W=129,H=79,S=W*3+11,N=S*H,SRC=0x3000000,DST=0x3100000,
           MASK=0x3200000,DESC=0x3300000,GRID=0x3400000 };
    static uint8_t src[N],out[N],mask[W*H];
    for (unsigned i=0; i<N; ++i) src[i]=(i*7u+(i/101)*11u)&191u;
    for (unsigned i=0; i<W*H; ++i) mask[i]=i%5==0 ? 0 : (uint8_t)i;
    check(uc_mem_write(cpu,SRC,src,N));
    check(uc_mem_write(cpu,MASK,mask,sizeof mask));
    for (unsigned mode=0; mode<4; ++mode) {
        unsigned lift=(mode&1) ? 179 : 0;
        uint32_t frame[]={SRC,DST,W,H,S,N,N,mode&2 ? MASK : 0,W*H};
        check(uc_mem_write(cpu,DESC,frame,sizeof frame));
        memset(out,0xac,N);
        check(uc_mem_write(cpu,DST,out,N));
        steps=0;
        assert(call(addr(pro_iq_render_rgb8),DESC,lift,GRID,0)==W*H);
        assert(steps>W*H);
        check(uc_mem_read(cpu,DST,out,N));
        for (unsigned y=0; y<H; ++y) {
            for (unsigned j=W*3; j<S; ++j) assert(out[y*S+j]==0xac);
            if (!mode) assert(!memcmp(out+y*S,src+y*S,W*3));
        }
        uint32_t hash=sample_signature(out,N);
        static const uint32_t expected[]={0x2a640a25,0xe2da5245,0xf5ead73e,0x468e0c6a};
        assert(hash==expected[mode]);
        if (!slot) printf("L17/18 mask %u lift %u: %llu instructions, output %08x\n",
                          mode>>1,lift,(unsigned long long)steps,hash);
    }
}
#endif

static void test_processing_cost(void) {
    uc_hook hook;
    check(uc_hook_add(cpu,&hook,UC_HOOK_CODE,count_instruction,NULL,1,0));
    check(uc_ctl_flush_tb(cpu));
    check_transfer_cost();
#ifdef pro_iq_render_rgb8_a
    check_render_cost();
#endif
    check(uc_hook_del(cpu,hook));
    check(uc_ctl_flush_tb(cpu));
}

static void test_mailbox(void) {
    /* Test the release HIL service with no peripherals or hardware callbacks. */
    enum { MB=0x3600000, OPS=MB+128 };
    uint32_t mb[16]={0,2,1,42},ops[32]={0};
    check(uc_mem_write(cpu,MB,mb,sizeof mb));
    check(uc_mem_write(cpu,OPS,ops,sizeof ops));
    assert(!call(addr(gfx_pro_hil_service_with_ops),MB,0,OPS,0));
    assert(read_word(MB+32)==0);
    mb[0]=0x314c4948;
    check(uc_mem_write(cpu,MB,mb,sizeof mb));
    assert(call(addr(gfx_pro_hil_service_with_ops),MB,0,OPS,0)==1);
    assert(read_word(MB+28)==0 && read_word(MB+32)==42 && read_word(MB+36)==2);
    assert(!call(addr(gfx_pro_hil_service_with_ops),MB,0,OPS,0));
    mb[2]=0xffffffff;
    mb[3]=43;
    check(uc_mem_write(cpu,MB+8,mb+2,8));
    assert(call(addr(gfx_pro_hil_service_with_ops),MB,0,OPS,0)==1);
    assert(read_word(MB+28)==2 && read_word(MB+32)==43);
    puts("L32 mailbox version, ping, duplicate and rejection passed");
}
