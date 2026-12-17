// Memory tracer (NXGLUE_DEBUG_LOG=mem_trace=1; off by default: the memory cap is enforced without it, in the present and pool paths): a thread that looks every 0.5 s
// at the process's memory from every side - RSS and its parts (/proc/self/status), each Vulkan heap's usage
// (VK_EXT_memory_budget), the GPU driver's own count of the process's buffers (DRM fdinfo drm-memory-* /
// drm-resident-* / drm-total-*: GTT on an integrated GPU, which RSS doesn't show) and the host's MemAvailable - and
// logs all of it, with the last big allocations, whenever one of them moved more than 256 MB since the last line.
// GFXHOST_MEM_GROWTH_STOP_MB (default a quarter of RAM, at least 2048, when tracing): a fatal stop once RSS + DRM memory grew that much over
// the post-boot baseline (taken at the 60th presented frame). Host memory imported into the driver (userptr buffers:
// its pages are in RSS and in the driver's GTT count) is taken off the DRM side once: One game's 1.25 GB pool
// import added 380 MB of RSS and 1245 MB of GTT for the same pages, and the stop fired on 1.6 GB it hadn't used.
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../hud_sys.h"
#include "../nvn.h"
#include "vk.h"
#include "../regions.h"
#include "memtrace.h"

#define MT_RING 24
static struct { double t; char what[24]; uint64_t size; int type; } mt_ring[MT_RING];
static uint64_t mt_n;
static pthread_mutex_t mt_mu = PTHREAD_MUTEX_INITIALIZER;
static double mt_t0;

static double mt_now(void) { return gfxhost__now_ns() / 1e9; }

// every note counted by label (images of any size: where the GPU memory went); the ring keeps the big ones (>= 1 MB)
#define MT_LABELS 24
static struct { char what[24]; uint64_t n, bytes; } mt_lab[MT_LABELS];
static int mt_nlab;
void gfxhost__memtrace_note(const char *what, uint64_t size, int type) {
    pthread_mutex_lock(&mt_mu);
    int k = 0;
    while (k < mt_nlab && strcmp(mt_lab[k].what, what)) k++;
    if (k == mt_nlab && mt_nlab < MT_LABELS) snprintf(mt_lab[mt_nlab++].what, 24, "%s", what);
    if (k < MT_LABELS) mt_lab[k].n++, mt_lab[k].bytes += size;
    if (size < (1u << 20)) { pthread_mutex_unlock(&mt_mu); return; }
    int i = (int)(mt_n++ % MT_RING);
    mt_ring[i].t = mt_now() - mt_t0;
    snprintf(mt_ring[i].what, sizeof mt_ring[i].what, "%s", what);
    mt_ring[i].size = size, mt_ring[i].type = type;
    pthread_mutex_unlock(&mt_mu);
}

static void VKAPI_PTR mt_vma_alloc(VmaAllocator a, uint32_t type, VkDeviceMemory m, VkDeviceSize size, void *u) {
    (void)a, (void)m, (void)u;
    gfxhost__memtrace_note("vma block", size, (int)type);
}
static void VKAPI_PTR mt_vma_free(VmaAllocator a, uint32_t type, VkDeviceMemory m, VkDeviceSize size, void *u) {
    (void)a, (void)m, (void)u;
    gfxhost__memtrace_note("vma free", size, (int)type);
}
const VmaDeviceMemoryCallbacks gfxhost__memtrace_vma_cb = {.pfnAllocate = mt_vma_alloc, .pfnFree = mt_vma_free};

// ---- readings
#define MT_DRM 12
typedef struct {
    uint64_t rss, anon, file, shmem;     // KB
    uint64_t avail;                      // KB
    uint64_t heap[VK_MAX_MEMORY_HEAPS];  // bytes
    uint32_t nheaps;
    char drm_key[MT_DRM][32];
    uint64_t drm_kb[MT_DRM];
    int ndrm;
} MtSample;

static uint64_t kb_field(const char *buf, const char *key) {
    const char *p = strstr(buf, key);
    return p ? strtoull(p + strlen(key), NULL, 10) : 0;
}
static int read_file(const char *path, char *buf, size_t n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t r = read(fd, buf, n - 1);
    close(fd);
    if (r < 0) return -1;
    buf[r] = 0;
    return (int)r;
}
static void drm_add(MtSample *s, const char *key, uint64_t kb) {
    for (int i = 0; i < s->ndrm; i++)
        if (!strcmp(s->drm_key[i], key)) { s->drm_kb[i] += kb; return; }
    if (s->ndrm < MT_DRM) { snprintf(s->drm_key[s->ndrm], 32, "%s", key); s->drm_kb[s->ndrm++] = kb; }
}
static void sample(MtSample *s) {
    memset(s, 0, sizeof *s);
    static char buf[16384];
    if (read_file("/proc/self/status", buf, sizeof buf) > 0) {
        s->rss = kb_field(buf, "VmRSS:"), s->anon = kb_field(buf, "RssAnon:");
        s->file = kb_field(buf, "RssFile:"), s->shmem = kb_field(buf, "RssShmem:");
    }
    if (read_file("/proc/meminfo", buf, sizeof buf) > 0) s->avail = kb_field(buf, "MemAvailable:");
    if (g_vk.vma) {
        const VkPhysicalDeviceMemoryProperties *mp;
        vmaGetMemoryProperties(g_vk.vma, &mp);
        VmaBudget b[VK_MAX_MEMORY_HEAPS];
        vmaGetHeapBudgets(g_vk.vma, b);
        s->nheaps = mp->memoryHeapCount;
        for (uint32_t i = 0; i < s->nheaps; i++) s->heap[i] = b[i].usage;
    }
    // DRM fdinfo: one entry per open DRM client (deduplicated by drm-client-id), sizes in KiB/MiB units
    DIR *d = opendir("/proc/self/fdinfo");
    if (!d) return;
    unsigned long long seen[16];
    int nseen = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[64];
        snprintf(path, sizeof path, "/proc/self/fdinfo/%s", e->d_name);
        if (read_file(path, buf, sizeof buf) <= 0 || !strstr(buf, "drm-driver:")) continue;
        unsigned long long id = kb_field(buf, "drm-client-id:");
        bool dup = false;
        for (int i = 0; i < nseen; i++) dup |= seen[i] == id;
        if (dup) continue;
        if (nseen < 16) seen[nseen++] = id;
        for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
            if (strncmp(line, "drm-memory-", 11) && strncmp(line, "drm-resident-", 13) && strncmp(line, "drm-total-", 10)) continue;
            char *colon = strchr(line, ':');
            if (!colon) continue;
            *colon = 0;
            char *unit;
            uint64_t v = strtoull(colon + 1, &unit, 10);
            while (*unit == ' ' || *unit == '\t') unit++;
            uint64_t kb = !strncmp(unit, "MiB", 3) ? v << 10 : !strncmp(unit, "GiB", 3) ? v << 20 : !strncmp(unit, "KiB", 3) ? v : v >> 10;
            drm_add(s, line + 4, kb);  // (key without "drm-")
        }
    }
    closedir(d);
}
static uint64_t drm_total_kb(const MtSample *s) {  // the driver's count of the process's buffers: memory-* (or total-*)
    uint64_t m = 0, t = 0;
    for (int i = 0; i < s->ndrm; i++) {
        if (!strncmp(s->drm_key[i], "memory-", 7)) m += s->drm_kb[i];
        if (!strncmp(s->drm_key[i], "total-", 6)) t += s->drm_kb[i];
    }
    return m ? m : t;
}

static void log_sample(const char *why, const MtSample *s) {
    char h[256] = "", dr[512] = "";
    for (uint32_t i = 0; i < s->nheaps; i++) {
        size_t n = strlen(h);
        snprintf(h + n, sizeof h - n, "%sheap%u %llu", i ? ", " : "", i, (unsigned long long)(s->heap[i] >> 20));
    }
    for (int i = 0; i < s->ndrm; i++) {
        size_t n = strlen(dr);
        snprintf(dr + n, sizeof dr - n, "%s%s %llu", i ? ", " : "", s->drm_key[i], (unsigned long long)(s->drm_kb[i] >> 10));
    }
    extern uint64_t renderer_present_count(void);
    LOG("[memtrace] t=%.1f frame %llu %s: RSS %llu (anon %llu, file %llu, shmem %llu) | Vulkan %s | DRM %s | MemAvailable %llu (MB)\n",
        mt_now() - mt_t0, (unsigned long long)renderer_present_count(), why, (unsigned long long)(s->rss >> 10),
        (unsigned long long)(s->anon >> 10), (unsigned long long)(s->file >> 10), (unsigned long long)(s->shmem >> 10),
        h, dr[0] ? dr : "-", (unsigned long long)(s->avail >> 10));
    extern void gfxhost__tex_life_stats(uint64_t *live, uint64_t *copies, uint64_t *zombies, uint64_t *zombie_bytes);
    uint64_t tl, tc, tz, tzb;
    gfxhost__tex_life_stats(&tl, &tc, &tz, &tzb);
    (void)tzb;
    LOG("[memtrace]   textures: %llu live, %llu finalizes and %llu uses through stale objects\n", (unsigned long long)tl,
        (unsigned long long)tc, (unsigned long long)tz);
    pthread_mutex_lock(&mt_mu);
    {
        char t[1024] = "";
        for (int k = 0; k < mt_nlab; k++) {
            size_t n = strlen(t);
            snprintf(t + n, sizeof t - n, "%s%s %llu = %llu MB", k ? ", " : "", mt_lab[k].what, (unsigned long long)mt_lab[k].n,
                     (unsigned long long)(mt_lab[k].bytes >> 20));
        }
        LOG("[memtrace]   made so far: %s\n", t);
    }
    uint64_t from = mt_n > MT_RING ? mt_n - MT_RING : 0, shown = 0;
    for (uint64_t k = mt_n; k > from && shown < 8; k--, shown++) {
        int i = (int)((k - 1) % MT_RING);
        LOG("[memtrace]   t=%.1f %s %llu MB (type %d)\n", mt_ring[i].t, mt_ring[i].what, (unsigned long long)(mt_ring[i].size >> 20), mt_ring[i].type);
    }
    pthread_mutex_unlock(&mt_mu);
}

// The growth stop's default: a quarter of the host's RAM, at least 2048 MB (the old fixed value, so a
// small board stops no sooner than before). On an APU the GPU's memory is the host's (DRM memory counts), and 2048 MB
// stopped a normal boot on a Ryzen 5700G (Vega 8, frame 247).
static uint64_t mt_mem_total_kb(void) { return gfxhost__sys_mem_bytes() / 1024; }   // (host.c)
static uint64_t mt_stop_default_mb(void) {
    uint64_t mb = mt_mem_total_kb() / 1024 / 4;
    return mb > 2048 ? mb : 2048;
}

static bool moved(uint64_t a, uint64_t b, uint64_t lim) { return a > b ? a - b > lim : b - a > lim; }

static _Atomic bool mt_stop;
static pthread_t mt_thread;
static bool mt_running;

static void *mt_main(void *arg) {
    gfxhost__thread_name("nvnh-memtrace");
    (void)arg;
    gfxhost__hud_sys_note_lib_thread();
    const char *gs = gfxhost__getenv("GFXHOST_MEM_GROWTH_STOP_MB");
    uint64_t stop_kb = (gs ? strtoull(gs, NULL, 10) : mt_stop_default_mb()) << 10;
    if (!gs) LOG("[memtrace] growth stop %llu MB (a quarter of the host's %llu MB, at least 2048)\n",
                 (unsigned long long)(stop_kb >> 10), (unsigned long long)(mt_mem_total_kb() >> 10));
    MtSample last, s;
    sample(&last);
    log_sample("start", &last);
    uint64_t base_kb = 0, peak_kb = 0;
    extern uint64_t renderer_present_count(void);
    while (!atomic_load(&mt_stop)) {
        for (int i = 0; i < 10 && !atomic_load(&mt_stop); i++) usleep(50000);   // (0.5 s, but destroy does not wait it out)
        if (atomic_load(&mt_stop)) break;
        sample(&s);
        uint64_t drm = drm_total_kb(&s), imp = gfxhost__vk_host_imported_bytes() >> 10;
        uint64_t total = s.rss + (drm > imp ? drm - imp : 0);  // (imported pages: counted in RSS only)
        if (!base_kb && renderer_present_count() >= 60) {
            base_kb = total;
            log_sample("baseline (frame 60)", &s);
            last = s;
        }
        if (total > peak_kb) peak_kb = total;
        bool m = moved(s.rss << 10, last.rss << 10, 256ull << 20) || moved(s.avail << 10, last.avail << 10, 256ull << 20);
        for (uint32_t i = 0; i < s.nheaps; i++) m |= moved(s.heap[i], last.heap[i], 256ull << 20);
        for (int i = 0; i < s.ndrm; i++)
            for (int j = 0; j < last.ndrm; j++)
                if (!strcmp(s.drm_key[i], last.drm_key[j])) m |= moved(s.drm_kb[i] << 10, last.drm_kb[j] << 10, 256ull << 20);
        if (m) {
            log_sample("moved", &s);
            gfxhost__regions_report("memtrace");
            last = s;
        }
        if (base_kb && stop_kb && total > base_kb + stop_kb) {
            log_sample("STOP", &s);
            FATAL("[memtrace] RSS + DRM memory %llu MB (host imports %llu MB counted once) grew %llu MB over the baseline "
                  "(GFXHOST_MEM_GROWTH_STOP_MB=%llu): stopping\n", (unsigned long long)(total >> 10), (unsigned long long)(imp >> 10),
                  (unsigned long long)((total - base_kb) >> 10), (unsigned long long)(stop_kb >> 10));
        }
    }
    return NULL;
}

void gfxhost__memtrace_start(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:mem_trace");
    bool on = e ? atoi(e) != 0 : false;   // (diagnostic: the cap itself is checked at present and in the pool, not here)
    if (!on || mt_running) return;
    mt_t0 = mt_now();
    atomic_store(&mt_stop, false);
    mt_running = pthread_create(&mt_thread, NULL, mt_main, NULL) == 0;
}

// an owned core's end: stop the tracer and join it (core_shutdown)
void gfxhost__memtrace_stop(void) {
    if (!mt_running) return;
    atomic_store(&mt_stop, true);
    pthread_join(mt_thread, NULL);
    mt_running = false;
}
