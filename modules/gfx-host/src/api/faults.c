// gfx-host: the fault points of the test seam (CONTRACTS §4, gfxhost_testing.h). Every build counts how often each
// point is reached (gfxhost_test_fault_counts reads the counts); only a testing build has a table, so only it fires.
// GFXHOST_FAULT_ALLOC covers every host allocation the library makes for a call: the config copy, the Vulkan setup's
// own arrays, the cache-folder list at create, events_open, add_shader_rules and add_variants.
// A testing build also counts the library's live allocations (gfxhost__calloc / _realloc of NULL up, gfxhost__free
// down) and its open event queues, for gfxhost_test_live: what the library made and still holds (F5.8).
// SPDX-License-Identifier: MIT
#include <unistd.h>

#include "api.h"

#ifdef GFXHOST_TESTING
static atomic_int_fast64_t g_live_allocs;
atomic_int_fast64_t gfxhost__live_queues;
#endif

int gfxhost__fault_arg(GfxhostFaults *f, uint32_t point, uint64_t *arg) {
    if (!f || point >= GFXHOST__FAULT_POINTS) return 0;
    uint64_t k = f->reached[point]++;
#ifdef GFXHOST_TESTING
    for (uint32_t i = 0; i < f->count; i++) {
        const GfxhostFault *t = &f->table[i];
        if (t->point != point || k < t->after_n) continue;
        if (t->count && k >= (uint64_t)t->after_n + t->count) continue;
        f->fired[point]++;
        if (arg) *arg = t->arg;
        return 1;
    }
#else
    (void)k, (void)arg;
#endif
    return 0;
}
int gfxhost__fault(GfxhostFaults *f, uint32_t point) { return gfxhost__fault_arg(f, point, NULL); }

// A kill point (CONTRACTS §4): an GFXHOST_FAULT_KILL entry names its point in arg, and its after_n / count count
// that point's own reaches (so a test can stop a process at the n-th rename). The only _exit of the library, and
// only in a testing build (make nm-check checks the release archives).
void gfxhost__kill_point(GfxhostInstance *inst, uint32_t which) {
#ifdef GFXHOST_TESTING
    if (which >= GFXHOST__KILL_POINTS) return;
    pthread_mutex_lock(&inst->lock);
    GfxhostFaults *f = &inst->fs;
    uint64_t k = inst->kill_reached[which]++;
    f->reached[GFXHOST__FAULT_KILL]++;
    int die = 0;
    for (uint32_t i = 0; i < f->count && !die; i++) {
        const GfxhostFault *t = &f->table[i];
        if (t->point != GFXHOST__FAULT_KILL || t->arg != which || k < t->after_n) continue;
        if (t->count && k >= (uint64_t)t->after_n + t->count) continue;
        die = 1;
        f->fired[GFXHOST__FAULT_KILL]++;
    }
    pthread_mutex_unlock(&inst->lock);
    if (die) _exit(GFXHOST_KILL_EXIT_CODE);
#else
    (void)inst, (void)which;
#endif
}

void *gfxhost__calloc_untracked(GfxhostFaults *f, size_t n, size_t size) {
    if (gfxhost__fault(f, GFXHOST__FAULT_ALLOC)) return NULL;
    return calloc(n ? n : 1, size ? size : 1);
}

void *gfxhost__calloc(GfxhostFaults *f, size_t n, size_t size) {
    void *p = gfxhost__calloc_untracked(f, n, size);
#ifdef GFXHOST_TESTING
    if (p) atomic_fetch_add(&g_live_allocs, 1);
#endif
    return p;
}

void *gfxhost__realloc(GfxhostFaults *f, void *p, size_t size) {
    if (gfxhost__fault(f, GFXHOST__FAULT_ALLOC)) return NULL;
    void *q = realloc(p, size ? size : 1);
#ifdef GFXHOST_TESTING
    if (q && !p) atomic_fetch_add(&g_live_allocs, 1);
#endif
    return q;
}

void gfxhost__free(void *p) {
#ifdef GFXHOST_TESTING
    if (p) atomic_fetch_sub(&g_live_allocs, 1);
#endif
    free(p);
}

#ifdef GFXHOST_TESTING
// an observer: never touches the calling thread's last error, so a test reads it between a call and last_error
GfxhostResult gfxhost_test_live(GfxhostTestLive *out) {
    if (!out || out->size < sizeof *out) return GFXHOST_E_INVALID;
    pthread_mutex_lock(&gfxhost__inst_lock);
    uint32_t instances = gfxhost__live ? 1u : 0u;
    pthread_mutex_unlock(&gfxhost__inst_lock);
    memset(out, 0, sizeof *out);
    out->size = (uint32_t)sizeof *out;
    out->instances = instances;
    out->event_queues = (uint64_t)atomic_load(&gfxhost__live_queues);
    out->host_allocs = (uint64_t)atomic_load(&g_live_allocs);
    out->bridge_vk = gfxhost__bridge_held_vk();
    return GFXHOST_OK;
}
#endif
