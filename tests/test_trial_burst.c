/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <string.h>
#include "pro_precapture.h"

typedef struct {
    ProPreCapture s;
    ProPreFrame frames[23];
    uint16_t data[23][4];
    unsigned next, clock, pre, count;
} Case;

static int arm(Case *c, unsigned generation) {
    return pro_pre_arm(&c->s,generation,8,0x100000000ULL,320u<<20,c->frames,23);
}

static int receive(void *ctx, const ProPreFrame *f, unsigned pre) {
    Case *c = ctx;
    assert(c->s.state == PRE_DRAINING);
    assert(f != c->frames+c->s.ring.write_idx && f->id == c->next);
    assert(f->time_us == c->clock && pre == (c->count < c->pre));
    for (unsigned i = 0; i < 4; ++i)
        assert(f->pixels[i] == (uint16_t)(f->id + 500*i));
    assert(!arm(c,2));
    c->next++;
    c->clock += 33333;
    c->count++;
    return 1;
}

static int complete(Case *c, unsigned id, unsigned us) {
    unsigned i = c->s.ring.write_idx;
    c->frames[i].pixels = c->data[i];
    for (unsigned j = 0; j < 4; ++j)
        c->data[i][j] = (uint16_t)(id + 500*j);
    return pro_pre_complete(&c->s,c->s.generation,id,us);
}

static void sequence(unsigned count) {
    Case c = {0};
    assert(arm(&c,1));
    unsigned id = UINT32_MAX-7, clock = UINT32_MAX-90000;
    for (unsigned i = 0; i < count; ++i)
        assert(complete(&c,id+i,clock+33333*i));
    c.pre = count < 20 ? count : 20;
    c.next = id + count - c.pre;
    c.clock = clock + 33333*(count-c.pre);
    assert(pro_pre_trigger(&c.s,1,26,receive,&c));
    assert(c.count == c.pre);
    assert(!pro_pre_trigger(&c.s,1,1,receive,&c));
    assert(!pro_pre_complete(&c.s,2,0,0));
    for (unsigned i = count; i < count+26; ++i)
        assert(complete(&c,id+i,clock+33333*i));
    assert(c.s.state == PRE_DONE && c.count == c.pre+26);
    assert(!pro_pre_complete(&c.s,1,0,0));
}

static void failures(void) {
    Case c = {0};
    assert(!pro_pre_arm(&c.s,1,8,0x100000000ULL,320u<<20,c.frames,22));
    assert(!pro_pre_arm(&c.s,1,8,0,320u<<20,c.frames,23));
    assert(arm(&c,1));
    assert(!pro_pre_trigger(&c.s,1,0,receive,&c));
    assert(!pro_pre_complete(&c.s,1,1,100));
    assert(c.s.state == PRE_DISCONTINUITY);
    for (unsigned n = 0; n < 4; ++n) {
        assert(arm(&c,2+n));
        assert(complete(&c,5,100));
        assert(!complete(&c,n<2 ? 6 : n==2 ? 5 : 7,n<2 ? 100-n : 200));
        assert(c.s.state == PRE_DISCONTINUITY && c.s.ring.count == 1);
    }
    assert(arm(&c,6));
    assert(complete(&c,5,100));
    c.frames[0].id++;
    assert(!pro_pre_trigger(&c.s,6,1,receive,&c));
    assert(c.s.state == PRE_DISCONTINUITY);
    assert(arm(&c,7));
    assert(pro_pre_trigger(&c.s,7,1,receive,&c));
    assert(pro_pre_cancel(&c.s,7));
    assert(!complete(&c,1,1));
    assert(!arm(&c,7));
}

int main(void) {
    static const uint32_t expected[8][8] = {
        {8,23,20,10,11,40,966667,14270464},
        {3,9,4,3,13,19,504600,112263168},
        {2,6,2,3,12,16,460000,155975680},
        {8,23,2,2,1,4,100000,14270464},
        {8,23,2,2,1,4,100000,3},
        {8,23,20,10,11,40,966667,4},
        {8,23,3,0,11,13,66667,3},
        {8,23,20,10,11,40,966667,12720}
    };
    uint32_t d[10] = {1};
    d[9] = 2;
    for (unsigned pass = 0; pass < 3; ++pass)
        for (unsigned i = 1; i <= 8; ++i) {
            assert(pro_trial_burst(i,d+1) == 1);
            assert(!memcmp(d+1,expected[i-1],sizeof expected[0]));
            assert(d[0] == 1 && d[9] == 2);
        }
    assert(!pro_trial_burst(0,d) && !pro_trial_burst(9,d) && !pro_trial_burst(1,0));
    assert(pro_pre_mode(3)->v_lines == 6364 && !pro_pre_mode(7));
    for (unsigned n = 0; n <= 92; ++n) sequence(n);
    failures();
}
