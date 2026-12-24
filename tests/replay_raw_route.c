/* SPDX-License-Identifier: GPL-2.0-only
 * Host-only transactional DNG sink. Every destination is a local file.
 * stdin is one UHD Bayer plane of 12-bit codes in little-endian words. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "pro_raw_route.h"
#include "pro_stack_ops.h"
#include "pro_trial_codec.h"

enum { WIDTH = 3840, HEIGHT = 2160, INPUT = 2*WIDTH*HEIGHT };
typedef struct {
    FILE *fp;
    const char *tmp, *path;
    uint32_t dest, header, size, used, partial, stop, aborted;
} FileSink;

static int header(void *ctx, const void *data, unsigned n) {
    FileSink *s = ctx;
    return fwrite(data,1,n,s->fp) == n;
}

static uint32_t write_block(void *ctx, uint32_t dest, uint32_t seq, uint32_t off,
                            const uint8_t *data, uint32_t n) {
    FileSink *s = ctx;
    if (dest != s->dest || seq != 0 || !n || off != s->used || n > s->size-off ||
        (s->stop && off >= s->stop)) return UINT32_MAX;
    /* Exercise short writes through pixel pairs and byte boundaries. */
    if (n > 17) {
        n = 17;
        ++s->partial;
    }
    if (s->stop && n > s->stop-off) n = s->stop-off;
    if (fwrite(data,1,n,s->fp) != n) return UINT32_MAX;
    s->used += n;
    return n;
}

static uint32_t finish(void *ctx, uint32_t seq, uint32_t n) {
    FileSink *s = ctx;
    if (!n) {
        s->aborted = 1;
        if (s->fp) fclose(s->fp);
        s->fp = NULL;
        return unlink(s->tmp) == 0;
    }
    if (seq || n != s->size || s->used != n || fflush(s->fp) ||
        ftell(s->fp) != (long)s->header+n) return 0;
    int closed = fclose(s->fp);
    s->fp = NULL;
    /* link publishes the closed file without overwriting an earlier run. */
    if (closed || link(s->tmp,s->path)) return 0;
    return 1;
}

int main(int argc, char **argv) {
    if ((argc != 3 && argc != 4) || strlen(argv[1]) != 1 ||
        argv[1][0] < '1' || argv[1][0] > '3' ||
        (argc == 4 && strcmp(argv[3],"interrupt"))) return 2;
    char tmp[4096];
    int len = snprintf(tmp,sizeof tmp,"%s.part.XXXXXX",argv[2]);
    if (len < 0 || (size_t)len >= sizeof tmp) return 2;
    uint8_t *input = malloc(INPUT);
    if (!input) return 2;
    if (fread(input,1,INPUT,stdin) != INPUT || fgetc(stdin) != EOF || ferror(stdin)) {
        free(input);
        return 2;
    }
    uint32_t gen = 1;
    FileSink ctx = {.dest=(uint32_t)(argv[1][0]-'0'),.tmp=tmp,.path=argv[2],
                    .size=pro_route_payload(WIDTH,HEIGHT),.stop=argc==4 ? 65537u : 0};
    int fd = mkstemp(tmp);
    if (fd < 0) { free(input); return 2; }
    ctx.fp = fdopen(fd,"wb");
    if (!ctx.fp) { close(fd); unlink(tmp); free(input); return 2; }
    ctx.header = pro_dng12_header(WIDTH,HEIGHT,header,&ctx);
    if (!ctx.header || ftell(ctx.fp) != (long)ctx.header) {
        finish(&ctx,0,0);
        free(input);
        return 2;
    }
    ProRouteFrame frame = {input,&gen,1,0,2*WIDTH,INPUT,WIDTH,HEIGHT,PRO_ROUTE_LE16};
    ProRouteSink sink = {&ctx,write_block,finish,ctx.dest,ctx.size,24};
    ProRawRoute route = {0};
    uint32_t result = pro_raw_route(&route,&frame,&sink);
    free(input);
    if (ctx.fp) finish(&ctx,0,0);
    if (result == PRO_ROUTE_OK && unlink(tmp)) return 2;
    printf("{\"route\":%u,\"result\":%u,\"header_bytes\":%u,\"committed_bytes\":%llu,"
           "\"accepted_bytes\":%u,\"calls\":%u,\"short_writes\":%u,\"aborted\":%u}\n",
           ctx.dest,result,ctx.header,(unsigned long long)route.bytes,route.progress,
           route.calls,ctx.partial,ctx.aborted);
    if (ctx.stop) return !(result == PRO_ROUTE_IO && ctx.aborted && !route.frames &&
                           !route.bytes && !route.next && route.progress == ctx.stop);
    return !(result == PRO_ROUTE_OK && route.frames == 1 && route.bytes == ctx.size &&
             route.next == 1 && !ctx.aborted && ctx.partial);
}
