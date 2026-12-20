/* SPDX-License-Identifier: GPL-3.0-only
 * Offline GSCS worker. One owner, no shared frame pointers or camera services.
 */
#ifndef PRO_AF_WORKER_H
#define PRO_AF_WORKER_H
#include "pro_af_stream.h"
#include "pro_subject_cnn.h"
#ifndef GFX_SUBJECT_SPECIALIST_BENCH
#error "The worker is only for the offline GSCS stream"
#endif

typedef struct {
    ProSubjCnnCtx net;
    uint32_t mode;
    uint32_t model[PRO_SUBJ_MODEL_EXACT_BYTES/4];
    uint32_t arena[PRO_SUBJ_ARENA_BYTES/4];
} AfWorker;

/* Rebinding invalidates any prior model, even on failure. Reset the stream on
 * changes. Pass a separate external buffer, which may be released on return. */
int gfx_af_bind(AfWorker *w, uint32_t mode, const uint8_t *blob, uint32_t bytes);
int gfx_af_recognize(AfWorker *w, const AfInput *source, uint32_t ticket,
                     const uint8_t *y96, AfReply *reply);
#endif
