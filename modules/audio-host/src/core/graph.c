// src/core/graph.c: the graph's tables (taken at open: the render path allocates nothing but a mix's first buffer)
// and the core's log line. SPDX-License-Identifier: MIT
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "core_internal.h"

void audiohost__core_log(const Graph *r, const char *fmt, ...) {
    if (!r->logf) return;
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    r->logf(r->user, msg);
}

int graph_alloc(Graph *r) {
    r->voice = (Voice *)calloc(r->voices ? r->voices : 1, sizeof(Voice));
    r->chres = (ChanRes *)calloc(r->voices ? r->voices : 1, sizeof(ChanRes));
    r->chst = (ChanState *)calloc(r->voices ? r->voices : 1, sizeof(ChanState));
    r->mix = (Mix *)calloc(r->nmix, sizeof(Mix));
    r->fx = (Effect *)calloc(r->effects ? r->effects : 1, sizeof(Effect));
    if (!r->nsplit || !r->nsdest) r->nsplit = r->nsdest = 0;   // (Ryujinx SplitterContext.Initialize: both or none)
    if (r->nsplit) {
        r->split = (Splitter *)calloc(r->nsplit, sizeof(Splitter));
        r->sdest = (SplitDest *)calloc(r->nsdest, sizeof(SplitDest));
        if (!r->split || !r->sdest) return -1;
        for (uint32_t i = 0; i < r->nsplit; i++) r->split[i].head = -1;
        for (uint32_t i = 0; i < r->nsdest; i++) r->sdest[i].mix_id = AUDIOHOST_MIX_UNUSED, r->sdest[i].next = -1;
    }
    return r->voice && r->chres && r->chst && r->mix && r->fx ? 0 : -1;
}

Splitter *split_get(Graph *r, uint32_t id) { return id < r->nsplit ? &r->split[id] : NULL; }

void graph_free(Graph *r) {
    for (uint32_t m = 0; r->mix && m < r->nmix; m++) free(r->mix[m].buf);
    for (uint32_t i = 0; r->fx && i < (r->effects ? r->effects : 1); i++) {
        Effect *fx = &r->fx[i];
        for (int k = 0; k < 4; k++) free(fx->rv.fdn[k].buf), free(fx->rv.decay[k].dl.buf);
        free(fx->rv.pre.buf), free(fx->rv.fc.buf);
        for (int k = 0; k < 6; k++) free(fx->dl[k].buf);
    }
    free(r->voice), free(r->chres), free(r->chst), free(r->mix), free(r->fx), free(r->split), free(r->sdest);
}
