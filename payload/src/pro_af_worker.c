/* SPDX-License-Identifier: GPL-3.0-only */
#include "pro_af_worker.h"

int gfx_af_bind(AfWorker *w, uint32_t mode, const uint8_t *blob, uint32_t bytes) {
    if (!w) return 0;
    w->mode = 0;
    gfx_pro_subject_cnn_init(&w->net);
    if (!blob || mode < 3 || mode > 5 || bytes != sizeof(w->model)) return 0;
    uint8_t *dst = (uint8_t *)w->model;
    for (unsigned i = 0; i < bytes; ++i) dst[i] = blob[i];
    if (w->model[offsetof(ProSubjModelHeader, flags)/sizeof(uint32_t)] != mode ||
        gfx_pro_subject_cnn_load_model(&w->net, w->model, bytes))
        return 0;
    w->mode = mode;
    return 1;
}

int gfx_af_recognize(AfWorker *w, const AfInput *source, uint32_t ticket,
                     const uint8_t *y96, AfReply *reply) {
    if (!reply) return 0;
    reply->ticket = 0;
    if (!w || !source || !ticket || !y96 || !w->mode || (uint32_t)source->mode != w->mode)
        return 0;
    ProSubjDetection found[AF_MAX_BOXES];
    int count = gfx_pro_subject_cnn_detect(&w->net, y96, 96, 96, 96,
        (uint8_t *)w->arena, sizeof(w->arena), found, AF_MAX_BOXES);
    if (count < 0 || count > AF_MAX_BOXES) return 0;
    AfFrame *f = &reply->result;
    f->ms = source->ms;
    f->mode = source->mode;
    f->ax = source->ax;
    f->ay = source->ay;
    f->override = 0;
    f->count = count;
    for (int i = 0; i < count; ++i) {
        const ProSubjDetection *b = &found[i];
        f->boxes[i] = (AfBox){(2*b->x+b->w)*2048/96, (2*b->y+b->h)*2048/96,
                              b->w*4096/96, b->h*4096/96, b->score};
    }
    reply->ticket = ticket;
    return 1;
}
