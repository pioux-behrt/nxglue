// Command-buffer counter (NXGLUE_DEBUG_LOG=cmdbuf_stats=<seconds>; off by default, a measurement: proposals/gfx-host/
// 20261201-sw-cmdpool-janitor.md step 1). Counts the renderer's command pools and command buffers (made, freed, begun,
// reset) and the passes begun in them, and gives the recorder's pool (device.c g_vk.pool, every slot's buffers) a host
// allocator that counts what the driver takes through it: drivers that allocate command memory through the pool's
// allocator show it there (live allocations and bytes, the peak); a driver that mallocs on its own shows it in RSS only.
// A thread logs every N seconds:
//   [cbstat] t=<s> frame <n>: pools <live> cbs <live> | +<s>s: begins <n> release resets <n> pool resets <n> passes <n>
//            | pool host memory <allocs> allocs <KB> KB (peak <KB>, +<n> allocs) | RSS <MB> anon <MB> (MB)
// Off: gfxhost__cbstat_on stays false, so every count is one untaken branch; no allocator, no thread.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../hud_sys.h"
#include "../nvn.h"
#include "vk.h"
#include "cbstat.h"

bool gfxhost__cbstat_on;
_Atomic int64_t gfxhost__cbstat[GFXHOST__CBS_N];

// ------------------------------------------------------------------ the counting host allocator
// Each block carries its size and its header length (the alignment, at least 16) just before the pointer handed out.
static _Atomic int64_t ha_live, ha_bytes, ha_peak, ha_total;
static void ha_count(int64_t n, int64_t bytes) {
    atomic_fetch_add_explicit(&ha_live, n, memory_order_relaxed);
    int64_t b = atomic_fetch_add_explicit(&ha_bytes, bytes, memory_order_relaxed) + bytes;
    if (n > 0) atomic_fetch_add_explicit(&ha_total, n, memory_order_relaxed);
    int64_t p = atomic_load_explicit(&ha_peak, memory_order_relaxed);
    while (b > p && !atomic_compare_exchange_weak_explicit(&ha_peak, &p, b, memory_order_relaxed, memory_order_relaxed)) {}
}
static void *VKAPI_PTR ha_alloc(void *ud, size_t size, size_t align, VkSystemAllocationScope scope) {
    (void)ud, (void)scope;
    size_t a = align < 16 ? 16 : align;
    void *raw = NULL;
    if (!size || posix_memalign(&raw, a, a + size)) return NULL;
    char *p = (char *)raw + a;
    ((size_t *)p)[-1] = a;
    ((size_t *)p)[-2] = size;
    ha_count(1, (int64_t)size);
    return p;
}
static void VKAPI_PTR ha_free(void *ud, void *mem) {
    (void)ud;
    if (!mem) return;
    char *p = mem;
    size_t a = ((size_t *)p)[-1], size = ((size_t *)p)[-2];
    ha_count(-1, -(int64_t)size);
    free(p - a);
}
static void *VKAPI_PTR ha_realloc(void *ud, void *old, size_t size, size_t align, VkSystemAllocationScope scope) {
    if (!old) return ha_alloc(ud, size, align, scope);
    if (!size) { ha_free(ud, old); return NULL; }
    void *p = ha_alloc(ud, size, align, scope);
    if (!p) return NULL;
    size_t osz = ((size_t *)old)[-2];
    memcpy(p, old, osz < size ? osz : size);
    ha_free(ud, old);
    return p;
}
static const VkAllocationCallbacks ha_cb = {.pfnAllocation = ha_alloc, .pfnReallocation = ha_realloc, .pfnFree = ha_free};
const VkAllocationCallbacks *gfxhost__cbstat_alloc(void) { return gfxhost__cbstat_on ? &ha_cb : NULL; }

// ------------------------------------------------------------------ the log thread
static int cs_secs;
static _Atomic bool cs_stop;
static pthread_t cs_thread;
static bool cs_running;

static void rss_mb(uint64_t *rss, uint64_t *anon) {
    *rss = *anon = 0;
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return;
    char line[256];
    unsigned long long v;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "VmRSS: %llu", &v) == 1) *rss = v >> 10;
        else if (sscanf(line, "RssAnon: %llu", &v) == 1) *anon = v >> 10;
    }
    fclose(f);
}

static void *cs_main(void *arg) {
    gfxhost__thread_name("nvnh-cbstat");
    (void)arg;
    gfxhost__hud_sys_note_lib_thread();
    extern uint64_t renderer_present_count(void);
    double t0 = gfxhost__now_ns() / 1e9;
    int64_t last[GFXHOST__CBS_N] = {0}, last_total = 0;
    while (!atomic_load(&cs_stop)) {
        for (int i = 0; i < cs_secs * 10 && !atomic_load(&cs_stop); i++) usleep(100000);  // (destroy does not wait it out)
        if (atomic_load(&cs_stop)) break;
        int64_t c[GFXHOST__CBS_N];
        for (int k = 0; k < GFXHOST__CBS_N; k++) c[k] = atomic_load_explicit(&gfxhost__cbstat[k], memory_order_relaxed);
        int64_t total = atomic_load_explicit(&ha_total, memory_order_relaxed);
        uint64_t rss, anon;
        rss_mb(&rss, &anon);
        LOG("[cbstat] t=%.0f frame %llu: pools %lld cbs %lld | +%ds: begins %lld release resets %lld pool resets %lld "
            "passes %lld | pool host memory %lld allocs %lld KB (peak %lld KB, +%lld allocs) | RSS %llu anon %llu (MB)\n",
            gfxhost__now_ns() / 1e9 - t0, (unsigned long long)renderer_present_count(),
            (long long)c[GFXHOST__CBS_POOLS], (long long)c[GFXHOST__CBS_CBS], cs_secs,
            (long long)(c[GFXHOST__CBS_BEGINS] - last[GFXHOST__CBS_BEGINS]),
            (long long)(c[GFXHOST__CBS_RELEASE_RESETS] - last[GFXHOST__CBS_RELEASE_RESETS]),
            (long long)(c[GFXHOST__CBS_POOL_RESETS] - last[GFXHOST__CBS_POOL_RESETS]),
            (long long)(c[GFXHOST__CBS_PASSES] - last[GFXHOST__CBS_PASSES]),
            (long long)atomic_load(&ha_live), (long long)(atomic_load(&ha_bytes) >> 10),
            (long long)(atomic_load(&ha_peak) >> 10), (long long)(total - last_total),
            (unsigned long long)rss, (unsigned long long)anon);
        memcpy(last, c, sizeof last);
        last_total = total;
    }
    return NULL;
}

void gfxhost__cbstat_start(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:cmdbuf_stats");
    int s = e ? atoi(e) : 0;
    if (s <= 0 || cs_running) return;
    cs_secs = s;
    gfxhost__cbstat_on = true;
    atomic_store(&cs_stop, false);
    cs_running = pthread_create(&cs_thread, NULL, cs_main, NULL) == 0;
    LOG("[cbstat] command-buffer counter on: a line every %d s (NXGLUE_DEBUG_LOG=cmdbuf_stats)\n", s);
}

// an owned core's end: stop the logging thread and join it (core_shutdown). The counts and the allocator stay: the
// pool made with it is freed with the device, through it.
void gfxhost__cbstat_stop(void) {
    if (!cs_running) return;
    atomic_store(&cs_stop, true);
    pthread_join(cs_thread, NULL);
    cs_running = false;
}
