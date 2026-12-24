/* Touch in the menus against a model of stock's list. SPDX-License-Identifier: GPL-2.0-only
 * cc -std=gnu11 -Wall -Wextra -I payload/src tests/touch_menus.c payload/src/pro_display_touch_60hz.c -o t && ./t */
#include "pro_display_touch_60hz.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { UNTOUCH = 0xB00C, PRESS, LONG, TAP, TWICE, DRAG, FLICK, LONGFLICK, PINCH, TWO, TWO_END, LIST = 0x1000 };
static struct { uint8_t state[64]; unsigned n, row, top, fault, cmds, stuck, stored, keys, last_cmd, last_n; ProTouchLiveMenuCtx c; } m;

static unsigned shown(unsigned i) { unsigned p = 0; while (i--) p += m.state[i] != 3; return p; }

/* 0x01F3B6AC and 0x01F3BD80: n usable rows. At an end stock stops halfway without drawing, which must never happen. */
static uint32_t sink(uint32_t cmd, uint32_t menu, uint32_t n, uint32_t a3, void *u) {
    (void)a3; (void)u; assert(menu == 7); m.cmds++; m.last_cmd = cmd; m.last_n = n;
    if (cmd != PRO_MCMD_DOWN && cmd != PRO_MCMD_UP) return 1;
    assert(n);
    if (m.fault) n = m.fault == 1 ? 0 : n - 1;                /* refused, or one row short */
    while (n--) {
        do {
            if (m.row == (cmd == PRO_MCMD_DOWN ? m.n - 1 : 0)) { m.stuck++; return 0; }
            m.row += cmd == PRO_MCMD_DOWN ? 1 : -1;
        } while (m.state[m.row] > 1);
    }
    unsigned p = shown(m.row);
    if (p < m.top) m.top = p;
    if (p > m.top + 7) m.top = p - 7;
    return 1;
}
static uint32_t row_now(void *u) { (void)u; return m.row; }

static void context(unsigned kind, unsigned mode) {
    ProTouchLiveMenuCtx *c = &m.c;
    *c = (ProTouchLiveMenuCtx){ .touch_mode = mode, .kind = kind, .level = kind == PRO_TOUCH_PAGE ? 1 : 2, .menu_handle = 7,
        .row = m.row, .visible = shown(m.n), .entries = m.n, .rows = 8, .setup_tab = 4, .lifted = 1, .state = m.state, .row_now = row_now };
    c->top = kind != PRO_TOUCH_POPUP ? shown(m.row) / 8 * 8 : c->visible > 8 ? m.top : 0;
}
static void list(unsigned n, unsigned grey, unsigned hide) {
    memset(&m, 0, sizeof m); m.n = n;
    for (unsigned i = 0; i < n; ++i) { unsigned r = rand() % 100; m.state[i] = r < grey ? 2 : r < grey + hide ? 3 : rand() % 5 == 0; }
    unsigned r = rand() % n; m.state[r] = 0; m.row = m.stored = r;
    unsigned p = shown(r); m.top = p > 7 ? p - 7 + rand() % 8 : 0;
    unsigned v = shown(n); if (v > 8 && m.top > v - 8) m.top = v - 8;
    if (v <= 8) m.top = 0;
}
static uint32_t send(ProTouchUiLiveState *st, unsigned ev, unsigned id, int x, int y, int sx, int sy) {
    uint32_t p[6] = { id, x, y, sx, sy, 0 };
    if (pro_touch_ui_owner(st, id) != LIST) return 0;          /* what the hook asks first */
    uint32_t key = gfx_pro_touch_ui_dispatch_event(st, ev, p, &m.c, sink, 0);
    if (m.c.kind == PRO_TOUCH_POPUP || m.c.kind == PRO_TOUCH_WHEEL) {   /* stock handles the key: one row, and it stores that value */
        const uint32_t r = key; key = PRO_TOUCH_KEY(r);
        if (key == 58 || key == 62) {
            sink(key == 62 ? PRO_MCMD_DOWN : PRO_MCMD_UP, 7, 1, 0, 0); m.stored = m.row; m.keys++; key = 0;
            if (r & PRO_TOUCH_THEN_OK) { assert(r >> 16 == m.row); key = 1; }      /* then OK, on the value that was touched */
        } else assert(r == key);
        assert(m.row == m.stored);                             /* never a marked row whose value is not stored */
    }
    return key;
}
/* The entry drawn at x, y, from the row edges measured in pictures of the camera. -1 none, -2 near an edge. */
static int drawn(unsigned kind, int x, int y) {
    static const int page[] = { 96, 171, 248, 325, 401, 478, 555, 632, 709 }, pop[] = { 56, 133, 210, 287, 363, 440, 517, 594, 670 };
    const int *e = kind == PRO_TOUCH_POPUP ? pop : page;
    if (kind == PRO_TOUCH_WHEEL) {                             /* centres measured in pictures: 384, and 80 apart */
        if (x < 288) return -1;
        int n = y - 344 + 800, k = n / 80 - 10, in = n % 80, pos = (int)shown(m.row) + k;
        if (in < 9 || in > 71) return -2;
        if ((x < 736 && k) || pos < 0) return -1;
        for (unsigned i = 0; i < m.n; ++i) if (m.state[i] != 3 && pos-- == 0) return i;
        return -1;
    }
    if (x < (kind == PRO_TOUCH_POPUP ? 432 : kind == PRO_TOUCH_FULL ? 84 : 144)) return -1;
    for (int i = 0; i < 9; ++i) if (abs(y - e[i]) < 9) return -2;
    int k = 0; while (k < 8 && y >= e[k + 1]) ++k;
    if (y < e[0] || k > 7) return -1;
    int vis = m.c.visible;
    if (kind != PRO_TOUCH_PAGE && vis < 8) k -= (8 - vis) / 2;
    if (k < 0) return -1;
    unsigned pos = k + m.c.top;
    for (unsigned i = 0; i < m.n; ++i) if (m.state[i] != 3 && pos-- == 0) return i;
    return -1;
}

int main(void) {
    unsigned hits = 0, oks = 0, backs = 0, gestures = 0;
    for (unsigned t = 0; t < 600000; ++t) {                    /* one tap anywhere on any list */
        unsigned kind = 1 + rand() % 4, ev = (unsigned[]){ TAP, UNTOUCH, TWICE }[rand() % 3];
        list(1 + rand() % (kind == PRO_TOUCH_POPUP ? 30 : 28), rand() % 40, rand() % 40); context(kind, 1 + rand() % 2);
        ProTouchUiLiveState st = {0}; unsigned id = 1 + rand() % 1000, from = m.row; int x = rand() % 1024, y = rand() % 768;
        pro_touch_ui_contact(&st, id, 0, LIST);
        int want = drawn(kind, x, y); uint32_t key = send(&st, ev, id, x, y, 0, 0);
        assert(!m.stuck && m.cmds <= 1 + m.keys && m.keys <= 1);
        assert(send(&st, ev, id, x, y, 0, 0) == 0 && m.cmds <= 1 + m.keys && m.keys <= 1);      /* the same touch acts once */
        if (want == -2) { assert(m.row == from || m.row == (unsigned)m.row); continue; }
        if (want >= 0 && !m.state[want]) {
            assert(m.row == (unsigned)want); hits++;
            assert(key == ((unsigned)want == from || ev == TWICE || kind >= PRO_TOUCH_POPUP ? 1u : 0u)); oks += key;
        } else {
            assert(m.row == from && key != 1); backs += key == 9;
            if (want >= 0) assert(!key && !m.cmds);                     /* greyed */
        }
    }
    assert(hits > 100000 && oks > 10000 && backs > 10000);
    for (unsigned t = 0; t < 400000; ++t) {                    /* whole gestures, events lost at random, junk in between */
        unsigned kind = 1 + rand() % 4, mode = 1 + rand() % 2, keys = 0, id = 1 + rand() % 1000, from, ends = 0, cmds = 0, far = 0;
        list(1 + rand() % 28, rand() % 40, rand() % 40); from = m.row; context(kind, mode);
        ProTouchUiLiveState st = {0}; pro_touch_ui_contact(&st, id, 0, LIST);
        int sx = rand() % 1024, sy = rand() % 768, x = sx, y = sy, px = sx, py = sy, vx = rand() % 121 - 60, vy = rand() % 121 - 60;
        if (rand() & 1) keys += !!send(&st, PRESS, id, x, y, 0, 0);
        for (int i = rand() % 25; i-- && !ends; ) {
            x += vx + rand() % 9 - 4; y += vy + rand() % 9 - 4; if (x < 0 || x > 1023 || y < 0 || y > 767) break;
            unsigned ev = rand() % 40 ? DRAG : (unsigned[]){ LONG, PINCH, TWO, TWO_END }[rand() % 4];
            context(kind, mode); uint32_t k = send(&st, ev, id, x, y, px, py); if (ev == DRAG) px = x, py = y, far |= abs(x - sx) >= 38 || abs(y - sy) >= 38; if (!far) assert(!m.cmds && !m.keys);
            assert(k == 0 || k == 9); keys += !!k; assert(!k || (mode == 1 && x - sx >= 96));
        }
        cmds = m.cmds; context(kind, mode);
        if (x >= 0 && x <= 1023 && y >= 0 && y <= 767 && rand() % 4) {
            unsigned ev = (unsigned[]){ UNTOUCH, LONGFLICK, FLICK }[rand() % 3], old = m.row; uint32_t k = send(&st, ev, id, x, y, px, py);
            if (ev != UNTOUCH) far |= abs(x - sx) >= 38 || abs(y - sy) >= 38;
            keys += !!k; if (far && ev == UNTOUCH) assert(!k && m.row == old);
            assert(!far || k != 1);                            /* no flick chooses */
        }
        assert(keys <= 1 && !m.stuck && m.state[m.row] <= 1); (void)from; (void)cmds; gestures++;
        for (unsigned ev = UNTOUCH; ev <= TWO_END; ++ev) if (keys) assert(!send(&st, ev, id, 700, 300, 200, 300) && !m.stuck);
    }
    /* The command is refused or stops short of the row before the target: no key, so nothing is stored. */
    unsigned refused = 0;
    for (unsigned t = 0; t < 200000; ++t) {
        list(2 + rand() % 29, rand() % 40, rand() % 40); context(t % 4 < 2 ? PRO_TOUCH_POPUP : PRO_TOUCH_WHEEL, 1); m.fault = 1 + t % 2;
        ProTouchUiLiveState st = {0}; pro_touch_ui_contact(&st, 5, 0, LIST);
        int x = 440 + rand() % 580, y = rand() % 768, to = drawn(m.c.kind, x, y), far = 0;
        uint32_t p[6] = { 5, x, y, x, rand() % 768, 0 }, key = 0xFF & gfx_pro_touch_ui_dispatch_event(&st, (unsigned[]){ TAP, UNTOUCH, TWICE, DRAG, FLICK }[t % 5], p, &m.c, sink, 0);
        if (m.cmds) { assert(key == 0); ++refused; }           /* a command means two rows or more */
        if (t % 5 < 3 && to >= 0 && !m.state[to]) {
            for (int i = m.c.row; i != to; far += m.state[i] <= 1) i += to > i ? 1 : -1;
            assert(far < 2 ? key != 0 && !m.cmds : key == 0 && m.cmds == 1);
        }
    }
    assert(refused > 20000);
    /* A drag follows the finger, both ways, and a flick shows the next page. */
    list(28, 0, 0); m.row = 3; m.top = 0; context(PRO_TOUCH_PAGE, 1);
    ProTouchUiLiveState st = {0}; pro_touch_ui_contact(&st, 5, 0, LIST);
    for (int y = 600; y >= 290; --y) { context(PRO_TOUCH_PAGE, 1); assert(!send(&st, DRAG, 5, 500, y, 500, y < 600 ? y + 1 : 600)); }
    assert(m.row == 7);
    for (int y = 290; y <= 600; ++y) { context(PRO_TOUCH_PAGE, 1); assert(!send(&st, DRAG, 5, 500, y, 500, y - 1)); }
    assert(m.row == 3);
    for (unsigned i = 0; i < 5; ++i) { context(PRO_TOUCH_PAGE, 1); pro_touch_ui_contact(&st, 6 + i, 0, LIST); assert(!send(&st, FLICK, 6 + i, 500, 200, 500, 500)); assert(m.row == (i < 3 ? 8 * (i + 1) : 24)); }
    for (unsigned i = 0; i < 5; ++i) { context(PRO_TOUCH_PAGE, 1); pro_touch_ui_contact(&st, 16 + i, 0, LIST); assert(!send(&st, FLICK, 16 + i, 500, 500, 500, 200)); assert(m.row == (i < 3 ? 16 - 8 * i : 0)); }
    /* The wheel turns with the finger: 80 px are one picture. */
    list(16, 0, 0); m.row = m.stored = 3; context(PRO_TOUCH_WHEEL, 1); pro_touch_ui_contact(&st, 40, 0, LIST);
    for (int y = 600; y >= 280; --y) { context(PRO_TOUCH_WHEEL, 1); assert(!send(&st, DRAG, 40, 790, y, 790, y < 600 ? y + 1 : 600)); { const int off = 600 - y - 80 * ((int)m.row - 3); assert(off > -53 && off < 53); } }
    assert(m.row == 7);
    context(PRO_TOUCH_WHEEL, 1); pro_touch_ui_contact(&st, 41, 0, LIST); assert(!send(&st, FLICK, 41, 790, 500, 790, 200) && m.row == 3);
    /* A finger that slides less than half a row has tapped, and on the row where it went down. */
    for (unsigned t = 0; t < 200000; ++t) {
        unsigned kind = 1 + rand() % 4, ev = (unsigned[]){ UNTOUCH, FLICK, LONGFLICK }[t % 3];
        list(1 + rand() % 28, rand() % 40, rand() % 40); context(kind, 1 + rand() % 2); unsigned from = m.row;
        int sx = 40 + rand() % 944, sy = 40 + rand() % 688, x = sx, y = sy, want = drawn(kind, sx, sy), n = rand() % 4;
        ProTouchUiLiveState s2 = {0}; pro_touch_ui_contact(&s2, 7, 0, LIST);
        for (int i = 0; i < n || (i == 0 && ev == UNTOUCH); ++i) {
            int ox = x, oy = y; x = sx + rand() % 75 - 37; y = sy + rand() % 75 - 37;
            assert(!send(&s2, DRAG, 7, x, y, ox, oy) && m.row == from && !m.cmds);
        }
        uint32_t k = send(&s2, ev, 7, x, y, n || ev == UNTOUCH ? x : sx, n || ev == UNTOUCH ? y : sy);
        if (want >= 0 && !m.state[want]) assert(m.row == (unsigned)want && k == ((unsigned)want == from || kind >= PRO_TOUCH_POPUP));
        else if (want != -2) assert(m.row == from && k != 1);
        assert(!send(&s2, UNTOUCH, 7, x, y, 0, 0));
    }
    /* A list nobody has looked at: a tap beside it is BACK, and nothing else does anything. */
    for (unsigned t = 0; t < 200000; ++t) {
        unsigned kind = t & 1 ? PRO_TOUCH_POPUP : PRO_TOUCH_WHEEL, ev = UNTOUCH + rand() % 11, slip = ev == FLICK || ev == LONGFLICK;
        list(1 + rand() % 28, 20, 20); context(kind, 1 + rand() % 2); m.c.beside = 1; unsigned from = m.row;
        int x = rand() % 1024, y = rand() % 768, sx = rand() % 1024, sy = rand() % 768, tap = ev == UNTOUCH || ev == TAP || ev == TWICE;
        if (slip && abs(x - sx) < 38 && abs(y - sy) < 38) tap = 1, x = sx, y = sy;
        ProTouchUiLiveState s2 = {0}; pro_touch_ui_contact(&s2, 7, 0, LIST);
        uint32_t k = send(&s2, ev, 7, x, y, sx, sy);
        int out = kind == PRO_TOUCH_POPUP ? x < 400 || y < 43 || y >= 683 : x < 140;
        if (!(slip && !tap)) assert(k == (tap && out ? 9u : 0u));
        assert(!m.cmds && m.row == from && (k == 0 || k == 9));
        if (slip && !tap && k) assert(m.c.touch_mode == 1 && x - sx >= 96);
    }
    /* The tab column. Stock's own keys cross between SET UP (4) and the shooting tabs. */
    for (unsigned at = 0; at < 6; ++at) for (int k = -1; k < 8; ++k) for (unsigned level = 0; level < 2; ++level) {
        list(1, 0, 0); context(PRO_TOUCH_PAGE, 1); m.c.tabs = 6; m.c.tab = at; m.c.level = level; m.c.row = level ? 0 : at; m.c.entries = 7; m.n = 7; m.row = m.c.row;
        pro_touch_ui_contact(&st, 3, 0, LIST); uint32_t key = send(&st, TAP, 3, 60, k < 0 ? 60 : 96 + 86 * k + 43, 0, 0);
        const int a = (int)at; uint32_t want = 0; unsigned cmds = 0;
        if (k >= 0 && k <= 5 && k != a) {
            if (a == 4) want = (k < 4 ? 58u : 62u) | (abs(k - 4) > 1 ? PRO_TOUCH_TAB(k) : 0u), cmds = level;
            else if (a < 4 && k >= 4) want = 62u | (k > 4 ? PRO_TOUCH_TAB(k) : 0u), cmds = level + (a < 3);
            else if (a > 4) want = 58u | (k < 4 ? PRO_TOUCH_TAB(k) : 0u), cmds = level;
            else cmds = 1 + level;
        }
        assert(key == want && m.cmds == cmds);
        if (cmds && !want) assert(m.last_n == (unsigned)abs(k - a) && m.last_cmd == (k > a ? 4u : 5u));
        if (k >= 0 && k <= 5) {                                /* a greyed tab does nothing */
            m.cmds = 0; m.c.greyed_tabs = 1u << k; pro_touch_ui_contact(&st, 4, 0, LIST);
            assert(!send(&st, TAP, 4, 60, 96 + 86 * k + 43, 0, 0) && !m.cmds);
        }
    }
    /* A tap on a row while the cursor is in the tabs enters the page and asks for a second look, which never opens a row. */
    list(28, 0, 0); m.row = 0; context(PRO_TOUCH_PAGE, 1); m.c.level = 0; pro_touch_ui_contact(&st, 21, 0, LIST);
    assert(send(&st, TAP, 21, 500, 96 + 38, 0, 0) == PRO_TOUCH_AGAIN && m.cmds == 1 && m.last_cmd == PRO_MCMD_OK && st.from_x == 500 && st.from_y == 134);
    context(PRO_TOUCH_PAGE, 1); m.c.entered = 1; pro_touch_ui_contact(&st, 22, 0, LIST); assert(!send(&st, TAP, 22, 500, 96 + 38, 0, 0));
    /* A finger that trembles where two rows meet moves the cursor once. */
    list(28, 0, 0); m.row = 3; context(PRO_TOUCH_PAGE, 1); pro_touch_ui_contact(&st, 23, 0, LIST);
    for (int y = 500; y >= 448; --y) { context(PRO_TOUCH_PAGE, 1); send(&st, DRAG, 23, 500, y, 500, y < 500 ? y + 1 : 500); }
    assert(m.row == 4); m.cmds = 0;
    for (int i = 0; i < 100; ++i) { context(PRO_TOUCH_PAGE, 1); send(&st, DRAG, 23, 500, 450 + (i & 1 ? 18 : -18), 500, 450); }
    assert(m.row == 4 && !m.cmds);
    /* A flick that began as a drag turns one page from where the finger went down, up and down, and stops at both ends. */
    for (unsigned from = 0; from < 28; ++from) for (int dir = -1; dir <= 1; dir += 2) for (int len = 120; len <= 400; len += 40) {
        list(28, 0, 0); m.row = from; context(PRO_TOUCH_PAGE, 1); memset(&st, 0, sizeof st); pro_touch_ui_contact(&st, 24, 0, LIST); const int y0 = dir < 0 ? 600 : 100; int was = y0;
        for (int y = y0; abs(y - y0) < len; was = y, y += 20 * dir) { context(PRO_TOUCH_PAGE, 1); send(&st, DRAG, 24, 500, y, 500, was); }
        const unsigned dragged = m.row; context(PRO_TOUCH_PAGE, 1); assert(!send(&st, LONGFLICK, 24, 500, y0 + dir * len, 500, was));
        const unsigned page = from / 8, to = dir < 0 ? (page + 1) * 8 : page ? page * 8 - 8 : 0;
        if (dir < 0) assert(to < 28 ? m.row == (dragged > to ? dragged : to) : m.row == dragged);
        else assert(page ? m.row == (dragged < to ? dragged : to) : m.row == dragged);
    }
    /* Columns and sliders: only stock's keys, one for an event. The numbers are RAW RECORDING's, MOVIE MODE's and CLARITY's. */
    for (unsigned t = 0; t < 200000; ++t) {
        const unsigned kind = t & 1 ? PRO_TOUCH_COLUMN : PRO_TOUCH_SLIDER, three = t >> 1 & 1, known = t >> 2 & 1; const int x = rand() % 1024, y = rand() % 768;
        list(1 + rand() % 12, 20, 0); m.c.kind = kind; context(kind, 1); m.c.tab = rand() % (2 + three); m.c.mid = !known ? 0 : kind == PRO_TOUCH_COLUMN ? 320 : 384;
        m.c.split[0] = three ? 404 : 632; m.c.split[1] = three ? 700 : 0; memset(&st, 0, sizeof st); pro_touch_ui_contact(&st, 25, 0, LIST);
        const uint32_t r = send(&st, (unsigned[]){ TAP, UNTOUCH, TWICE }[t % 3], 25, x, y, 0, 0), key = r & 0xFF, n = 1 + (r >> 12 & 7);
        assert(!m.cmds && !(r & 0xFFFF0F00u));
        const int slider = kind == PRO_TOUCH_SLIDER, foot = y >= 712, left = slider ? 232 : 430;
        if (foot) { assert(key == (x >= left && x < left + 220 ? 1u : x >= left + 290 && x < left + 550 ? 9u : 0u)); continue; }
        assert(key != 1);
        if (x < 70) { assert(r == 9); continue; }
        if (!known) { assert(!r); continue; }
        if (slider) { assert(r == (x < 330 && abs(y - 384) >= 30 ? y < 384 ? 58u : 62u : 0u)); continue; }
        const int col = three ? (x >= 404) + (x >= 700) : x >= 632, dc = col - (int)m.c.tab;
        if (dc) { assert(key == (dc > 0 ? 60u : 64u) && n == (unsigned)abs(dc)); continue; }
        if (key) { const int k = key == 62 ? (int)n : -(int)n; assert(abs(k) <= 2 && abs(320 + 77 * k - y) <= 38 && (unsigned)abs(k) < m.c.visible); }
        else assert(abs(y - 320) <= 44 || abs(y - 320) > 180 || m.c.visible < 3 || (abs(y - 320) % 77) >= 33);
    }
    for (int dir = -1; dir <= 1; dir += 2) for (unsigned kind = PRO_TOUCH_COLUMN; kind <= PRO_TOUCH_SLIDER; ++kind) {
        list(12, 0, 0); context(kind, 1); memset(&st, 0, sizeof st); pro_touch_ui_contact(&st, 26, 0, LIST); unsigned keys = 0;
        for (int i = 0; i < 40; ++i) { const uint32_t r = send(&st, DRAG, 26, 500, 384 + dir * i * 8, 500, 384 + dir * (i ? i - 1 : 0) * 8); if (r) assert(r == ((dir < 0) == (kind == PRO_TOUCH_COLUMN) ? 62u : 58u)), ++keys; }
        assert(keys == 4 && !m.cmds && !send(&st, LONGFLICK, 26, 500, 384 + dir * 320, 500, 384));
    }
    list(3, 0, 0); context(PRO_TOUCH_COLUMN, 1); memset(&st, 0, sizeof st); pro_touch_ui_contact(&st, 27, 0, LIST);
    assert(send(&st, DRAG, 27, 300, 300, 420, 300) == 60 && !send(&st, DRAG, 27, 100, 300, 300, 300));      /* one swipe, one column */
    /* Unknown screens, and touches that began elsewhere, do nothing. */
    for (unsigned t = 0; t < 100000; ++t) {
        list(10, 10, 10); unsigned from = m.row; context(t & 1 ? PRO_TOUCH_KEYS_ONLY : PRO_TOUCH_PAGE, 1);
        pro_touch_ui_contact(&st, 9, 0, t & 1 ? LIST : t & 2 ? PRO_TOUCH_NOBODY : 0x2000);
        assert(!send(&st, UNTOUCH + rand() % 11, 9, rand() % 1100, rand() % 800, rand() % 1100, rand() % 800) && !m.cmds && m.row == from);
    }
    /* The thumb stays down as number 1 while other fingers come and go: its events keep their owner. */
    for (unsigned t = 0; t < 2; ++t) {
        const unsigned mine = t ? LIST : 0; memset(&st, 0, sizeof st);
        pro_touch_ui_contact(&st, 1, 0, mine);
        for (unsigned id = 2; id < 1000; ++id) {
            const unsigned other = id % 3 ? PRO_TOUCH_NOBODY : 0x2000;
            pro_touch_ui_contact(&st, id, 1, other); pro_touch_ui_contact(&st, id, 1, other);
            assert(pro_touch_ui_owner(&st, 1) == mine && pro_touch_ui_owner(&st, id) == other);
        }
    }
    printf("PASS touch in menus: %u taps on rows, %u OK, %u BACK, %u random gestures\n", hits, oks, backs, gestures);
}
