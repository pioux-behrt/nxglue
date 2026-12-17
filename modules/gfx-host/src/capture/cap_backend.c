// gfx-host frame capture: the one place that talks to the renderer backend. At each present (device.c) the presented
// texture is drawn into an RGBA8 image by the backend's own present shader (renderer_read_texture_tex, exec.c:
// the same path as NXGLUE_DEBUG_SHOT=shot_at shots, without crop or screen filter) and handed to the sink. Everything the
// sink sees is backend-neutral: an NVN format, a size and RGBA8 rows.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stddef.h>

#include "../nvn/nvn.h"
#include "capture.h"


int gfxhost__cap_present_on;
static pthread_mutex_t sink_mu = PTHREAD_MUTEX_INITIALIZER;
static GfxhostCapImageFn sink_fn;
static void *sink_u;
static uint64_t sink_first, sink_last, presents;

void gfxhost__cap_image_sink(GfxhostCapImageFn fn, void *u, uint64_t first, uint64_t last) {
    pthread_mutex_lock(&sink_mu);
    sink_fn = fn, sink_u = u, sink_first = first, sink_last = last;
    pthread_mutex_unlock(&sink_mu);
    __atomic_store_n(&gfxhost__cap_present_on, fn != NULL, __ATOMIC_RELEASE);
}

typedef struct { uint64_t index; uint32_t format; GfxhostCapImageFn fn; void *u; } Pending;
static void deliver(void *p, const uint8_t *rgba, uint32_t w, uint32_t h) {
    Pending *q = p;
    q->fn(q->u, q->index, q->format, rgba, w, h);
}

// (render thread, or the presenting thread with NXGLUE_DEBUG_FEATURE=render_thread=0: presents run in order)
void gfxhost__cap_present_slow(void *nvn_texture, void *backend) {
    pthread_mutex_lock(&sink_mu);
    uint64_t i = presents++;
    Pending q = {i, nvn_texture ? ((NvnTexture *)nvn_texture)->format : 0, sink_fn, sink_u};
    bool want = sink_fn && i >= sink_first && i <= sink_last;
    pthread_mutex_unlock(&sink_mu);
    if (want && backend) renderer_read_texture_tex((TexBackend *)backend, "digest", deliver, &q);
}
