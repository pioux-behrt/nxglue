// gfx-host: services for an outside renderer (include/gfxhost_vk_external.h, CONTRACTS §1.47 r92, HOST_ABI 44): its
// config (cache id, pipeline key, memory reserve), the device facts (driver class, public quirk bits, live memory), a
// library-kept VkPipelineCache for its pipelines, its cache folder with a byte budget, and its queue submissions through
// the device-loss path. Nothing here runs for a port that does not call it; the NVN paths read only the memory reserve
// (pool.c, every 16 texture creations) and the quit / saver hooks (device.c), each a relaxed load when unset.
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "vk.h"
#include "../host.h"
#include "../shader_prep.h"
#include "../adaptive.h"
#include "ext_present.h"
#include "pcache_tag.h"
#include "gfxhost_vk_external.h"

_Static_assert(GFXHOST_VK_DRIVER_OTHER == GFXHOST__DRV_OTHER && GFXHOST_VK_DRIVER_LIBMALI == GFXHOST__DRV_LIBMALI &&
               GFXHOST_VK_DRIVER_PANVK == GFXHOST__DRV_PANVK && GFXHOST_VK_DRIVER_TURNIP == GFXHOST__DRV_TURNIP &&
               GFXHOST_VK_DRIVER_QCOM == GFXHOST__DRV_QCOM && GFXHOST_VK_DRIVER_RADV == GFXHOST__DRV_RADV &&
               GFXHOST_VK_DRIVER_AMD == GFXHOST__DRV_AMD && GFXHOST_VK_DRIVER_ANV == GFXHOST__DRV_ANV &&
               GFXHOST_VK_DRIVER_INTEL == GFXHOST__DRV_INTEL && GFXHOST_VK_DRIVER_NVK == GFXHOST__DRV_NVK &&
               GFXHOST_VK_DRIVER_NVIDIA == GFXHOST__DRV_NVIDIA && GFXHOST_VK_DRIVER_SOFTWARE == GFXHOST__DRV_SOFTWARE &&
               GFXHOST_VK_DRIVER_APPLE == GFXHOST__DRV_APPLE, "driver classes (src/device/device.h)");
_Static_assert(GFXHOST_VK_QUIRK_DYN_VERTEX_INPUT_OFF == GFXHOST__PQ_DYN_VERTEX_OFF &&
               GFXHOST_VK_QUIRK_ASTC_5X5_CPU == GFXHOST__PQ_ASTC_5X5_CPU &&
               GFXHOST_VK_QUIRK_SRGB8_NO_CCS_E == GFXHOST__PQ_SRGB8_NO_CCS_E &&
               GFXHOST_VK_QUIRK_PIPELINE_CACHE_EMPTY == GFXHOST__PQ_PIPELINE_CACHE_EMPTY, "public quirk bits (src/device/device.h)");

#define EXT_PCACHE_FILE "cache/ext_pipelines.bin"
#define EXT_PCACHE_TAG "cache/ext_pipelines.bin.tag"
#define EXT_DIR "cache/ext"
#define EXT_CACHE_MAX_MB_DEFAULT 2048

static pthread_mutex_t svc_mu = PTHREAD_MUTEX_INITIALIZER;
static char cfg_id[64] = "default", cfg_key[128];
_Atomic uint64_t gfxhost__ext_mem_reserve;   // (pool.c memory_ok) the port's declared GPU memory, 0: none
static VkPipelineCache ext_pc;               // (svc_mu) made at the first gfxhost_vk_external_pipeline_cache
static size_t ext_pc_saved;
static _Atomic int ext_lost_once;

static bool id_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n > 63) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return false;
    }
    return strcmp(s, ".") && strcmp(s, "..");
}
static bool key_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n > 127) return false;
    for (size_t i = 0; i < n; i++) if (s[i] < 0x20 || s[i] > 0x7e) return false;
    return true;
}

uint32_t gfxhost_vk_external_config(struct GfxhostInstance *inst, const GfxhostVkExternalConfig *c) {
    (void)inst;
    if (!c || c->size < sizeof *c || (c->flags & ~GFXHOST_VK_EXTERNAL_F_SCALES) || (c->cache_id && !id_ok(c->cache_id)) || (c->pipeline_key && !key_ok(c->pipeline_key)))
        return GFXHOST_E_INVALID;
    if (!gfxhost__ext_enabled()) return GFXHOST_E_UNSUPPORTED;
    if (g_vk.dev) return GFXHOST_E_BUSY;
    pthread_mutex_lock(&svc_mu);
    snprintf(cfg_id, sizeof cfg_id, "%s", c->cache_id ? c->cache_id : "default");
    snprintf(cfg_key, sizeof cfg_key, "%s", c->pipeline_key ? c->pipeline_key : "");
    atomic_store_explicit(&gfxhost__ext_mem_reserve, c->mem_reserve_bytes, memory_order_relaxed);
    pthread_mutex_unlock(&svc_mu);
    adaptive_ext_hold(!(c->flags & GFXHOST_VK_EXTERNAL_F_SCALES));   // (HOST_ABI 46) the scale lever drives the hint, or is held
    LOG("[ext] config: cache id %s, pipeline key \"%s\", memory reserve %llu MB, render size %s\n", cfg_id, cfg_key,
        (unsigned long long)(c->mem_reserve_bytes >> 20), c->flags & GFXHOST_VK_EXTERNAL_F_SCALES ? "follows the hint" : "the port's");
    return GFXHOST_OK;
}

// ---- facts
// (VMA) every heap's budget and use, and the library's own blocks
static void mem_live(uint64_t *budget, uint64_t *usage, uint64_t *lib) {
    *budget = *usage = *lib = 0;
    if (!g_vk.vma) return;
    const VkPhysicalDeviceMemoryProperties *mp;
    vmaGetMemoryProperties(g_vk.vma, &mp);
    VmaBudget bud[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(g_vk.vma, bud);
    for (uint32_t i = 0; i < mp->memoryHeapCount; i++)
        *budget += bud[i].budget, *usage += bud[i].usage, *lib += bud[i].statistics.blockBytes;
}

// (pool.c memory_ok) the room to keep for the port: what it declared and does not use yet
uint64_t gfxhost__ext_mem_headroom(uint64_t usage, uint64_t lib) {
    uint64_t r = atomic_load_explicit(&gfxhost__ext_mem_reserve, memory_order_relaxed);
    if (!r) return 0;
    uint64_t port = usage > lib ? usage - lib : 0;
    return r > port ? r - port : 0;
}

uint32_t gfxhost_vk_external_facts(struct GfxhostInstance *inst, GfxhostVkExternalFacts *out) {
    (void)inst;
    if (!out || out->size < offsetof(GfxhostVkExternalFacts, integrated) + sizeof out->integrated) return GFXHOST_E_INVALID;
    if (!gfxhost__ext_enabled()) return GFXHOST_E_UNSUPPORTED;
    if (!g_vk.dev) return GFXHOST_E_DEVICE;
    extern uint64_t gfxhost__gpu_device_local_bytes;
    GfxhostVkExternalFacts f = {.size = (uint32_t)sizeof f};
    gfxhost__dev_public_facts(&g_vk.dq, &f.driver_class, &f.vendor_id, &f.device_id, &f.driver_id, &f.driver_version,
                              &f.quirks, &f.integrated);
    f.heap_device_local = gfxhost__gpu_device_local_bytes;
    mem_live(&f.budget_bytes, &f.usage_bytes, &f.library_bytes);
    uint64_t r = atomic_load_explicit(&gfxhost__ext_mem_reserve, memory_order_relaxed), b85 = f.budget_bytes / 100 * 85;
    f.port_budget_bytes = r ? r : b85 > f.library_bytes ? b85 - f.library_bytes : 0;
    uint32_t n = out->size < sizeof f ? out->size : (uint32_t)sizeof f;
    memcpy(out, &f, n);
    out->size = n;
    return GFXHOST_OK;
}

// ---- the pipeline cache
static void ext_pc_tag(char *out, size_t n) {
    char t[512];
    pcache_tag_fmt(t, sizeof t, g_vk.dq.name, g_vk.dq.vendor, g_vk.dq.device, g_vk.props.driverVersion, g_vk.props.pipelineCacheUUID);
    snprintf(out, n, "%s | ext %s | key %s", t, cfg_id, cfg_key);
}

uint32_t gfxhost_vk_external_pipeline_cache(struct GfxhostInstance *inst, uint64_t *out) {
    (void)inst;
    if (!out) return GFXHOST_E_INVALID;
    if (!gfxhost__ext_enabled()) return GFXHOST_E_UNSUPPORTED;
    if (!g_vk.dev) return GFXHOST_E_DEVICE;
    pthread_mutex_lock(&svc_mu);
    if (!ext_pc) {
        char tag[768];
        ext_pc_tag(tag, sizeof tag);
        const char *pce = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:pipeline_cache"), *cap_e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pipeline_cache_max_mb");
        long cap = cap_e && *cap_e ? atol(cap_e) : PCACHE_MAX_MB_DEFAULT;
        bool load = !(pce && !atoi(pce));
        void *data = NULL;
        size_t sz = 0;
        FILE *fp = load && shader_cache_tag_ok(EXT_PCACHE_TAG, tag) ? fopen(EXT_PCACHE_FILE, "rb") : NULL;
        struct stat st;
        if (fp && fstat(fileno(fp), &st) == 0 && pcache_over_cap((uint64_t)st.st_size, cap)) {
            LOG("[ext] pipeline cache: %.0f MB, over the cap (NXGLUE_DEBUG_TUNE=pipeline_cache_max_mb %ld): starting a new one\n",
                st.st_size / 1048576.0, cap);
            fclose(fp), fp = NULL;
        } else if (!fp && load && !access(EXT_PCACHE_FILE, F_OK))
            LOG("[ext] pipeline cache from another GPU / driver / cache id / key: starting a new one\n");
        if (fp) {
            if (fstat(fileno(fp), &st) == 0 && st.st_size > 0 && (data = malloc((size_t)st.st_size)) &&
                fread(data, 1, (size_t)st.st_size, fp) == (size_t)st.st_size)
                sz = (size_t)st.st_size;
            fclose(fp);
        }
        VkPipelineCacheCreateInfo pc = VKI(PipelineCacheCreateInfo, .initialDataSize = sz, .pInitialData = data);
        if (vkCreatePipelineCache(g_vk.dev, &pc, NULL, &ext_pc) != VK_SUCCESS) {
            pc.initialDataSize = 0, pc.pInitialData = NULL;
            if (vkCreatePipelineCache(g_vk.dev, &pc, NULL, &ext_pc) != VK_SUCCESS) ext_pc = VK_NULL_HANDLE;
        }
        free(data);
        ext_pc_saved = pc.initialDataSize;
        if (ext_pc) LOG("[ext] pipeline cache for the outside renderer: %s %zu bytes\n", pc.initialDataSize ? "loaded" : "new,", pc.initialDataSize);
    }
    uint32_t r = ext_pc ? GFXHOST_OK : GFXHOST_E_DEVICE;
    if (ext_pc) memcpy(out, &ext_pc, sizeof *out);
    pthread_mutex_unlock(&svc_mu);
    return r;
}

// (device.c: the saver thread and backend_quit, after the library's own) saved atomically with its tag when it grew
void gfxhost__ext_services_save(void) {
    if (!gfxhost__ext_enabled() || !g_vk.dev) return;
    pthread_mutex_lock(&svc_mu);
    size_t sz = 0;
    if (ext_pc && vkGetPipelineCacheData(g_vk.dev, ext_pc, &sz, NULL) == VK_SUCCESS && sz && sz != ext_pc_saved) {
        void *data = malloc(sz);
        if (data && vkGetPipelineCacheData(g_vk.dev, ext_pc, &sz, data) == VK_SUCCESS && shader_cache_write(EXT_PCACHE_FILE, data, sz)) {
            char tag[768];
            ext_pc_tag(tag, sizeof tag);
            if (!shader_cache_tag_ok(EXT_PCACHE_TAG, tag)) shader_cache_tag_write(EXT_PCACHE_TAG, tag);
            ext_pc_saved = sz;
            LOG("[ext] pipeline cache: saved %zu bytes\n", sz);
        }
        free(data);
    }
    pthread_mutex_unlock(&svc_mu);
}

// ---- the cache folder
static uint64_t ext_budget(void) {
    const char *e = gfxhost__getenv("GFXHOST_EXT_CACHE_MAX_MB");
    long mb = e && *e ? atol(e) : EXT_CACHE_MAX_MB_DEFAULT;
    return mb > 0 ? (uint64_t)mb << 20 : 0;
}
typedef struct { char path[PATH_MAX]; time_t mtime; uint64_t bytes; } PruneEnt;
typedef struct { PruneEnt *e; size_t n, cap; uint64_t total; } PruneList;
static void walk(const char *dir, int depth, PruneList *l) {   // regular files under dir, 6 levels at most
    DIR *d = depth < 6 ? opendir(dir) : NULL;
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char p[PATH_MAX];
        if (snprintf(p, sizeof p, "%s/%s", dir, de->d_name) >= (int)sizeof p) continue;
        struct stat st;
        if (lstat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) { walk(p, depth + 1, l); continue; }
        if (!S_ISREG(st.st_mode)) continue;
        l->total += (uint64_t)st.st_size;
        if (l->n == l->cap) {
            size_t c = l->cap ? l->cap * 2 : 256;
            PruneEnt *ne = realloc(l->e, c * sizeof *ne);
            if (!ne) continue;
            l->e = ne, l->cap = c;
        }
        PruneEnt *e = &l->e[l->n++];
        snprintf(e->path, sizeof e->path, "%s", p);
        e->mtime = st.st_mtime, e->bytes = (uint64_t)st.st_size;
    }
    closedir(d);
}
static int by_mtime(const void *a, const void *b) {
    time_t x = ((const PruneEnt *)a)->mtime, y = ((const PruneEnt *)b)->mtime;
    return x < y ? -1 : x > y;
}
// over the budget: the least recently modified files go until the total is three quarters of it (the unit is a file)
static void ext_prune(void) {
    uint64_t cap = ext_budget();
    PruneList l = {0};
    walk(EXT_DIR, 0, &l);
    if (cap && l.total > cap) {
        qsort(l.e, l.n, sizeof *l.e, by_mtime);
        uint64_t before = l.total, keep = cap / 4 * 3;
        size_t gone = 0;
        for (size_t i = 0; i < l.n && l.total > keep; i++)
            if (!unlink(l.e[i].path)) l.total -= l.e[i].bytes, gone++;
        LOG("[ext] cache folder over GFXHOST_EXT_CACHE_MAX_MB (%llu MB): %zu files removed, %llu -> %llu MB\n",
            (unsigned long long)(cap >> 20), gone, (unsigned long long)(before >> 20), (unsigned long long)(l.total >> 20));
    }
    free(l.e);
}

uint32_t gfxhost_vk_external_cache_dir(struct GfxhostInstance *inst, char *buf, uint32_t n, uint64_t *budget_bytes) {
    (void)inst;
    if (!buf || !n || !budget_bytes) return GFXHOST_E_INVALID;
    buf[0] = 0;
    if (!gfxhost__ext_enabled()) return GFXHOST_E_UNSUPPORTED;
    pthread_mutex_lock(&svc_mu);
    char rel[128], cwd[PATH_MAX], abs_[PATH_MAX + 160];
    snprintf(rel, sizeof rel, EXT_DIR "/%s", cfg_id);
    mkdir("cache", 0755), mkdir(EXT_DIR, 0755);
    bool ok = (mkdir(rel, 0755) == 0 || errno == EEXIST) && getcwd(cwd, sizeof cwd);
    static bool pruned;
    if (ok && !pruned) pruned = true, ext_prune();
    pthread_mutex_unlock(&svc_mu);
    if (!ok) return GFXHOST_E_DEVICE;
    int k = snprintf(abs_, sizeof abs_, "%s/%s", cwd, rel);
    *budget_bytes = ext_budget();
    if (k < 0 || (uint32_t)k >= n) return GFXHOST_E_LIMIT;
    memcpy(buf, abs_, (size_t)k + 1);
    return GFXHOST_OK;
}

// (device.c backend_quit) the folder's prune at the end, when the port used it
void gfxhost__ext_services_quit(void) {
    if (!gfxhost__ext_enabled()) return;
    struct stat st;
    if (!stat(EXT_DIR, &st) && S_ISDIR(st.st_mode)) ext_prune();
}

// ---- device loss and the port's submissions
static void ext_lost(const char *where, bool real) {
    if (atomic_exchange(&ext_lost_once, 1)) return;
    char m[256];   // (the port's log, not only stderr: the loss line is the port's to see)
    snprintf(m, sizeof m, "[ext] the outside renderer's %s: VK_ERROR_DEVICE_LOST%s\n", where, real ? "" : " (GFXHOST_EXT_FAULT_LOST)");
    gfxhost__host.log(gfxhost__host.host_ctx, 2, m);
    vk_devlost_dump();
    if (real) vk_device_fault_report();
    if (gfxhost__core_device_lost) { gfxhost__core_device_lost("the outside renderer saw VK_ERROR_DEVICE_LOST"); return; }
    FATAL("[ext] %s: device lost\n", where);
}

void gfxhost_vk_external_lost(struct GfxhostInstance *inst, int32_t vk_result, const char *where) {
    (void)inst;
    if (vk_result == VK_ERROR_DEVICE_LOST) ext_lost(where && *where ? where : "port", true);
}

int32_t gfxhost_vk_queue_submit2(struct GfxhostInstance *inst, uint32_t n, const void *submits, uint64_t fence) {
    (void)inst;
    if (!gfxhost__ext_enabled() || !g_vk.dev) return VK_ERROR_INITIALIZATION_FAILED;
    if (atomic_load_explicit(&ext_lost_once, memory_order_relaxed)) return VK_ERROR_DEVICE_LOST;
    static long fault_at = -1;   // GFXHOST_EXT_FAULT_LOST=<k> (test): the port's k-th submission reports a lost device
    static _Atomic long nsub;
    if (fault_at < 0) { const char *e = gfxhost__getenv("GFXHOST_EXT_FAULT_LOST"); fault_at = e && *e ? atol(e) : 0; }
    if (fault_at > 0 && atomic_fetch_add(&nsub, 1) + 1 == fault_at) {
        ext_lost("vkQueueSubmit2", false);
        return VK_ERROR_DEVICE_LOST;
    }
    VkFence f;
    memcpy(&f, &fence, sizeof f);
    pthread_mutex_lock(&gfxhost__vk_queue_mu);
    VkResult r = g_vk.fn.QueueSubmit2(g_vk.queue, n, (const VkSubmitInfo2 *)submits, f);
    pthread_mutex_unlock(&gfxhost__vk_queue_mu);
    if (r == VK_ERROR_DEVICE_LOST) ext_lost("vkQueueSubmit2", true);
    return r;
}
