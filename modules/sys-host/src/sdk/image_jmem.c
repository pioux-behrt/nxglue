// src/sdk/image_jmem.c: the libjpeg system memory backend (jmemsys.h) of the vendored libjpeg 8c: the SDK's bump
// pool (image_jpeg.h ShJPool) through cinfo->client_data. No backing store (jpeg_mem_available grants what is asked,
// as the SDK's does). SPDX-License-Identifier: MIT
#include <stdlib.h>
#define JPEG_INTERNALS
#include "jinclude.h"
#include "jpeglib.h"
#include "jmemsys.h"
#include "image_jpeg.h"

static void *take(j_common_ptr c, size_t n) {
    ShJPool *p = c->client_data;
    if (!p || p->size - p->used < n) return NULL;
    if (p->nblk == p->cap) {
        size_t cap = p->cap ? p->cap * 2 : 32;
        void **b = realloc(p->blk, cap * sizeof *b);
        if (!b) { p->oom = 1; return NULL; }
        p->blk = b, p->cap = cap;
    }
    void *r = malloc(n ? n : 1);
    if (!r) { p->oom = 1; return NULL; }
    p->blk[p->nblk++] = r;
    p->used += n;
    return r;
}
void sh_jpool_free(ShJPool *p) {
    for (size_t i = 0; i < p->nblk; i++) free(p->blk[i]);
    free(p->blk);
    p->blk = NULL, p->nblk = p->cap = 0;
}
GLOBAL(void *) jpeg_get_small(j_common_ptr c, size_t n) { return take(c, n); }
GLOBAL(void) jpeg_free_small(j_common_ptr c, void *o, size_t n) { (void)c, (void)o, (void)n; }
GLOBAL(void FAR *) jpeg_get_large(j_common_ptr c, size_t n) { return take(c, n); }
GLOBAL(void) jpeg_free_large(j_common_ptr c, void FAR *o, size_t n) { (void)c, (void)o, (void)n; }
GLOBAL(long) jpeg_mem_available(j_common_ptr c, long min, long max, long already) { (void)c, (void)min, (void)already; return max; }
GLOBAL(void) jpeg_open_backing_store(j_common_ptr c, backing_store_ptr info, long total) {
    (void)info, (void)total;
    ERREXIT(c, JERR_NO_BACKING_STORE);
}
GLOBAL(long) jpeg_mem_init(j_common_ptr c) {
    ShJPool *p = c->client_data;
    if (p) p->used = 0;
    return 0;
}
GLOBAL(void) jpeg_mem_term(j_common_ptr c) {
    ShJPool *p = c->client_data;
    if (p) p->used = 0;
}
