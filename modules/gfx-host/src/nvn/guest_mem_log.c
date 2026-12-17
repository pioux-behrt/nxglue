// Opt-in log of the guest memory the GPU is pointed at outside the heap region (NXGLUE_DEBUG_LOG=log_guest_mem=1, or on with
// NXGLUE_DEBUG_TRACE=dump_shaders so a capture run records both). The core reaches only the GFXHOST_MEM_HEAP region today
// this measures whether a game needs more.
//
// Recorded: every memory pool (where its storage is), the address of every vertex / index / uniform / storage buffer
// bind, and 8-byte values in copied uniform data that point into a pool outside the heap (pointers shaders may follow
// with global loads). Counters per kind; the first few cases logged in full; a summary at exit (stderr through the
// host log, and <NXGLUE_DEBUG_TRACE=dump_shaders>/guest-memory.txt). Costs one predictable branch per bind when off.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvn.h"
#include "guest_mem_log.h"

int gfxhost__gml_state = -1;  // -1 not decided, 0 off, 1 on

enum { GML_MAX_POOLS = 4096, GML_DETAIL = 8 };
typedef struct { uint64_t base, size; uint32_t flags; uint64_t refs; } GmlPool;
static GmlPool pools[GML_MAX_POOLS];
static int n_pools, pools_dropped;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static const char *const kind_name[GML_KINDS] = {"pool", "vertex buffer", "index buffer", "uniform buffer",
                                                  "storage buffer", "pointer in uniform data"};
static uint64_t total[GML_KINDS], outside[GML_KINDS], unpooled[GML_KINDS];
static int detail[GML_KINDS];

static bool in_heap(uint64_t a, uint64_t n) {
    return gfxhost__heap.reserved_len && a >= gfxhost__heap.guest_base &&
           a + (n ? n : 1) <= gfxhost__heap.guest_base + gfxhost__heap.reserved_len;
}
static int pool_of(uint64_t a) {  // (under lock) the newest pool holding a, or -1
    for (int i = n_pools - 1; i >= 0; i--)
        if (a >= pools[i].base && a - pools[i].base < pools[i].size) return i;
    return -1;
}

static void summary(void) {
    char line[256], *buf = NULL;
    size_t len = 0;
    FILE *m = open_memstream(&buf, &len);
    if (!m) return;
    fprintf(m, "[guest-mem] heap region %#llx + %llu MB\n", (unsigned long long)gfxhost__heap.guest_base,
            (unsigned long long)(gfxhost__heap.reserved_len >> 20));
    pthread_mutex_lock(&lock);
    for (int k = 0; k < GML_KINDS; k++)
        fprintf(m, "[guest-mem] %-24s %10llu seen, %8llu outside the heap (%llu in no pool)\n", kind_name[k],
                (unsigned long long)total[k], (unsigned long long)outside[k], (unsigned long long)unpooled[k]);
    int shown = 0;
    for (int i = 0; i < n_pools; i++)
        if (!in_heap(pools[i].base, pools[i].size) && shown++ < 64)
            fprintf(m, "[guest-mem] pool outside the heap: %#llx + %llu KB, flags %#x, %llu references\n",
                    (unsigned long long)pools[i].base, (unsigned long long)(pools[i].size >> 10), pools[i].flags,
                    (unsigned long long)pools[i].refs);
    if (pools_dropped) fprintf(m, "[guest-mem] (%d pools past the table's %d not tracked)\n", pools_dropped, GML_MAX_POOLS);
    pthread_mutex_unlock(&lock);
    fclose(m);
    gfxhost__host.log(gfxhost__host.host_ctx, 2, buf);
    const char *dir = gfxhost__getenv("NXGLUE_DEBUG_TRACE:dump_shaders");
    if (dir && *dir) {
        snprintf(line, sizeof line, "%s/guest-memory.txt", dir);
        FILE *f = fopen(line, "w");
        if (f) { fputs(buf, f); fclose(f); }
    }
    free(buf);
}

static void decide(void);
bool gfxhost__gml_decide(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, decide);
    return gfxhost__gml_state == 1;
}
static void decide(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_guest_mem"), *d = gfxhost__getenv("NXGLUE_DEBUG_TRACE:dump_shaders");
    int on = e ? atoi(e) != 0 : (d && *d);
    if (on) gfxhost__on_exit(summary);
    __atomic_store_n(&gfxhost__gml_state, on, __ATOMIC_RELEASE);
}

static void note(int kind, uint64_t a, uint64_t n) {
    if (!a) return;  // (unbound slot)
    pthread_mutex_lock(&lock);
    total[kind]++;
    int p = pool_of(a);
    if (p >= 0) pools[p].refs++;
    if (!in_heap(a, n)) {
        outside[kind]++;
        if (p < 0) unpooled[kind]++;
        if (detail[kind]++ < GML_DETAIL)
            LOG("[guest-mem] %s outside the heap: %#llx + %llu (%s)\n", kind_name[kind], (unsigned long long)a,
                (unsigned long long)n, p >= 0 ? "in a pool" : "in no pool");
    }
    pthread_mutex_unlock(&lock);
}

void gfxhost__gml_pool(uint64_t base, uint64_t size, uint32_t flags) {
    pthread_mutex_lock(&lock);
    if (n_pools < GML_MAX_POOLS) pools[n_pools++] = (GmlPool){base, size, flags, 0};
    else pools_dropped++;
    total[GML_POOL]++;
    bool out = !in_heap(base, size);
    if (out) outside[GML_POOL]++;
    pthread_mutex_unlock(&lock);
    if (out)
        LOG("[guest-mem] pool outside the heap: %#llx + %llu KB flags %#x%s\n", (unsigned long long)base,
            (unsigned long long)(size >> 10), flags, flags & 0x40 ? " (shader code)" : "");
}

void gfxhost__gml_range(int kind, uint64_t addr, uint64_t size) { note(kind, addr, size); }

void gfxhost__gml_ranges(int kind, const void *ranges, uint64_t count) {  // NVNbufferRange[]: {address, size}
    const uint64_t *r = (const uint64_t *)ranges;
    if (!r) return;
    for (uint64_t i = 0; i < count && i < 64; i++) note(kind, r[2 * i], r[2 * i + 1]);
}

void gfxhost__gml_scan(const void *data, uint64_t bytes) {
    const uint32_t *w = (const uint32_t *)data;
    if (!w) return;
    for (uint64_t i = 0; i + 1 < bytes / 4 && i < 4096; i += 2) {
        uint64_t v = (uint64_t)w[i] | (uint64_t)w[i + 1] << 32;
        if (v < 0x1000000 || in_heap(v, 0)) continue;  // (small values: not addresses)
        pthread_mutex_lock(&lock);
        bool pooled = pool_of(v) >= 0;
        pthread_mutex_unlock(&lock);
        if (pooled) note(GML_UBO_POINTER, v, 0);
    }
}
