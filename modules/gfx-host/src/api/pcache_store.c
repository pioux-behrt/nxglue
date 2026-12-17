// gfx-host: the pipeline cache per (driver, game id) ("Rules for sharing", CONTRACTS §2.5 "Locks", B3 H7). The instance owns one VkPipelineCache (inst->pcache), loaded at create from its
// pipeline file (<driver>/pipelines-<id>.bin, or _noid) and used by every pipeline the library builds: its own
// (the rotation draw) and, through the C0 bridge, the stage-A core's (the core adopts it, D32). A save is a merge:
// the root lock shared, then <driver>/pipelines-<id>.lock exclusive, the file on disk reloaded, this run's data
// merged into it with vkMergePipelineCaches on scratch caches (the live cache is never a merge target, so pipeline
// builds on other threads need no lock), written to a temp file, fsync'd and renamed over it. Two processes saving
// at once both keep their entries (the second merges what the first renamed); a kill leaves the previous file. The
// file has a 64-byte header of ours (magic, format, length, XXH3-64 checksum, the device's pipelineCacheUUID), so a
// damaged or foreign file is detected and not used: the cache starts empty, and the next save replaces it.
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "api.h"
#define XXH_INLINE_ALL
#include "xxhash.h"

#define PC_MAGIC 0x4350484eu            // "NHPC" little-endian
#define PC_MAX_BYTES (2048ull << 20)    // a larger file is not believed (a damaged length)
#define PC_CHUNK (4u << 20)             // reads check the deadline every 4 MB

typedef struct PcHeader {
    uint32_t magic, format;
    uint64_t len, check;
    uint8_t uuid[VK_UUID_SIZE];
    uint8_t reserved[24];
} PcHeader;
_Static_assert(sizeof(PcHeader) == 64, "the pipeline file header is 64 bytes");

static int past(uint64_t deadline) { return deadline && gfxhost__now_ns(NULL) >= deadline; }

static void count_io(GfxhostInstance *inst) {
    pthread_mutex_lock(&inst->lock);
    inst->cache.io_errors++;
    pthread_mutex_unlock(&inst->lock);
}

// <driver>/pipelines-<id>.lock beside the file; -1 when it doesn't fit
int gfxhost__pcache_lock_path(const GfxhostInstance *inst, char *out, size_t n) {
    size_t l = strlen(inst->cache.pipeline_file);
    if (l < 4 || l + 2 > n) return -1;
    memcpy(out, inst->cache.pipeline_file, l - 4);
    memcpy(out + l - 4, ".lock", 6);
    return 0;
}

// Reads and verifies a pipeline file into a malloc'd payload (free). 0 found; 1 absent; -1 damaged or foreign
// (logged, io_errors; left for the next save to replace: create writes nothing) or no memory; -2 the deadline
// passed.
int gfxhost__pcache_read(GfxhostInstance *inst, const char *path, void **out, size_t *len, uint64_t deadline) {
    *out = NULL, *len = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    struct stat st;
    const char *bad = NULL;
    uint8_t *buf = NULL;
    if (fstat(fd, &st) != 0 || (uint64_t)st.st_size < sizeof(PcHeader) ||
        (uint64_t)st.st_size > sizeof(PcHeader) + PC_MAX_BYTES)
        bad = "a damaged file (its size)";
    else if (!(buf = malloc((size_t)st.st_size))) {
        close(fd);
        gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s: no memory for %lld bytes (not loaded)", path, (long long)st.st_size);
        return -1;
    }
    size_t n = bad ? 0 : (size_t)st.st_size, got = 0;
    while (!bad && got < n) {
        if (past(deadline)) {
            close(fd);
            free(buf);
            return -2;
        }
        size_t want = n - got < PC_CHUNK ? n - got : PC_CHUNK;
        ssize_t r = read(fd, buf + got, want);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { bad = "a short read"; break; }
        got += (size_t)r;
    }
    close(fd);
    PcHeader h;
    if (!bad) {
        uint64_t at = 0;
        pthread_mutex_lock(&inst->lock);
        int f = gfxhost__fault_arg(&inst->fs, GFXHOST__FAULT_CACHE_CORRUPT, &at);
        pthread_mutex_unlock(&inst->lock);
        if (f) buf[at % n] ^= 0x10u;
        memcpy(&h, buf, sizeof h);
        if (h.magic != PC_MAGIC || h.format != GFXHOST_CACHE_FORMAT) bad = "a damaged file (its header)";
        else if (h.len != n - sizeof h) bad = "a damaged file (its length)";
        else if (memcmp(h.uuid, inst->vk.props->pipelineCacheUUID, VK_UUID_SIZE) != 0)
            bad = "another driver's file (its pipelineCacheUUID)";
        else if (XXH3_64bits(buf + sizeof h, (size_t)h.len) != h.check) bad = "a damaged file (its checksum)";
    }
    if (bad) {
        free(buf);
        count_io(inst);
        gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s: %s: not used (its pipelines are rebuilt; the next save "
                     "replaces it)", path, bad);
        return -1;
    }
    memmove(buf, buf + sizeof h, (size_t)h.len);
    *out = buf, *len = (size_t)h.len;
    return 0;
}

static VkResult make_cache(GfxhostInstance *inst, const void *data, size_t len, VkPipelineCache *out) {
    VkPipelineCacheCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = len,
                                    .pInitialData = data};
    return vkCreatePipelineCache(inst->vk.dev, &ci, NULL, out);
}

#ifdef GFXHOST_TESTING
// The test codec (testing builds, D32): lavapipe keeps nothing in a VkPipelineCache (its data stays the 32-byte
// header whatever is built), so a white-box test that sets inst->pct_on gives this run's data itself (inst->pct, a
// whole number of 16-byte records) and a merge is the sorted union of the records. Everything else of the save
// (locks, reload, kill points, temp + rename, the deadline) is the same code.
static int rec_cmp(const void *a, const void *b) { return memcmp(a, b, 16); }
static void *pct_union(const void *a, size_t al, const void *b, size_t bl, size_t *out_len) {
    size_t n = (al / 16) + (bl / 16), k = 0;
    uint8_t *v = malloc(n ? n * 16 : 1);
    if (!v) return NULL;
    memcpy(v, a, al / 16 * 16), memcpy(v + al / 16 * 16, b, bl / 16 * 16);
    qsort(v, n, 16, rec_cmp);
    for (size_t i = 0; i < n; i++)
        if (!k || memcmp(v + (k - 1) * 16, v + i * 16, 16)) memmove(v + k++ * 16, v + i * 16, 16);
    *out_len = k * 16;
    return v;
}
#endif

// data of a cache, malloc'd; 0 or a VkResult
static VkResult cache_data(GfxhostInstance *inst, VkPipelineCache c, void **out, size_t *len) {
    *out = NULL, *len = 0;
#ifdef GFXHOST_TESTING
    if (inst->pct_on && c == inst->pcache) {
        if (!inst->pct_len) return VK_SUCCESS;
        if (!(*out = malloc(inst->pct_len))) return VK_ERROR_OUT_OF_HOST_MEMORY;
        memcpy(*out, inst->pct, inst->pct_len);
        *len = inst->pct_len;
        return VK_SUCCESS;
    }
#endif
    size_t n = 0;
    VkResult r = vkGetPipelineCacheData(inst->vk.dev, c, &n, NULL);
    if (r != VK_SUCCESS || !n) return r;
    void *p = malloc(n);
    if (!p) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if ((r = vkGetPipelineCacheData(inst->vk.dev, c, &n, p)) != VK_SUCCESS && r != VK_INCOMPLETE) {
        free(p);
        return r;
    }
    *out = p, *len = n;
    return VK_SUCCESS;
}

// At create, after the cache folders (no thread runs yet): inst->pcache from the pipeline file, else empty. A
// cache that can't be made at all leaves VK_NULL_HANDLE (logged): pipelines are built without one.
void gfxhost__pcache_open(GfxhostInstance *inst) {
    void *data = NULL;
    size_t len = 0;
    int r = gfxhost__pcache_read(inst, inst->cache.pipeline_file, &data, &len, 0);
    VkResult v = make_cache(inst, r == 0 ? data : NULL, r == 0 ? len : 0, &inst->pcache);
    if (v != VK_SUCCESS && r == 0) {   // the driver refused the data: start empty
        gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s: the driver refused its data (VkResult %d): starting empty",
                     inst->cache.pipeline_file, (int)v);
        v = make_cache(inst, NULL, 0, &inst->pcache);
    }
    if (v != VK_SUCCESS) {
        inst->pcache = VK_NULL_HANDLE;
        gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: no pipeline cache (VkResult %d): pipelines are not kept", (int)v);
    } else if (r == 0) {
        gfxhost__log(inst, GFXHOST_LOG_DEBUG, "cache: %s: %zu bytes loaded", inst->cache.pipeline_file, len);
        gfxhost__cache_touch(inst->cache.pipeline_file);   // (pseudo-LRU: a game that runs keeps its file)
    }
    // what is on disk now: a save with nothing new writes nothing
    void *now = NULL;
    size_t nl = 0;
    if (inst->pcache && cache_data(inst, inst->pcache, &now, &nl) == VK_SUCCESS)
        inst->pc_saved = XXH3_64bits(now, nl), inst->pc_saved_len = nl;
    free(now);
    free(data);
}

void gfxhost__pcache_close(GfxhostInstance *inst) {   // (vk_down, before the device: not after FAST or the bridge)
    if (inst->pcache && inst->vk.dev) vkDestroyPipelineCache(inst->vk.dev, inst->pcache, NULL);
    inst->pcache = VK_NULL_HANDLE;
}

// flock with a deadline (0: block): 0 taken, -1 failed (errno), -2 the deadline passed
int gfxhost__flock_until(int fd, int op, uint64_t deadline) {
    if (!deadline) {
        while (flock(fd, op) != 0)
            if (errno != EINTR) return -1;
        return 0;
    }
    for (;;) {
        if (flock(fd, op | LOCK_NB) == 0) return 0;
        if (errno != EWOULDBLOCK && errno != EINTR) return -1;
        if (past(deadline)) return -2;
        struct timespec ts = {0, 1000000L};
        nanosleep(&ts, NULL);
    }
}

// The merge-save of inst->pcache into its pipeline file (destroy, the I/O thread). deadline: 0 none, else the
// monotonic time it must end by (FAST destroy: the lock waits and the reload count against it). OK (saved, or
// nothing new); E_TIMEOUT (dropped: nothing written, the file on disk as it was); E_IO (failed: logged, io_errors,
// the previous file intact). The saved data's hash is kept, so a second save of an unchanged cache writes nothing.
GfxhostResult gfxhost__pcache_save(GfxhostInstance *inst, uint64_t deadline, const char *call) {
    if (!inst->pcache || !inst->vk.dev) return GFXHOST_OK;
    const char *path = inst->cache.pipeline_file;
    void *ours = NULL, *disk = NULL, *merged = NULL;
    size_t ol = 0, dl = 0, ml = 0;
    VkPipelineCache dst = VK_NULL_HANDLE, src = VK_NULL_HANDLE;
    GfxhostResult res = GFXHOST_OK;
    uint64_t h = 0;
    const char *drop = NULL;
    int lk = -1, pfd = -1, lr, rr, err;
    char lpath[GFXHOST_CACHE_PATH_MAX + 8];
    const void *w;
    size_t wl;
    PcHeader ph;
    VkResult v = cache_data(inst, inst->pcache, &ours, &ol);
    if (v != VK_SUCCESS) {
        res = gfxhost__fail(GFXHOST_E_IO, call, "the pipeline cache's data (VkResult %d): not saved", (int)v);
        goto out;
    }
    h = XXH3_64bits(ours, ol);
    if (!ol || (h == inst->pc_saved && ol == inst->pc_saved_len)) goto out;   // (nothing new since the load or last save)
    if (gfxhost__pcache_lock_path(inst, lpath, sizeof lpath)) {
        res = gfxhost__fail(GFXHOST_E_IO, call, "%s: no lock path", path);
        goto out;
    }
    lk = gfxhost__root_lock_shared_until(inst, deadline);
    if (lk == -2) { drop = "waiting for the root lock"; goto out; }
    pfd = open(lpath, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    lr = pfd < 0 ? -1 : gfxhost__flock_until(pfd, LOCK_EX, deadline);
    if (lr == -2) { drop = "waiting for its lock"; goto out; }
    if (lr) {
        res = gfxhost__fail(GFXHOST_E_IO, call, "%s: %s (not saved)", lpath, strerror(errno));
        count_io(inst);
        goto out;
    }
    rr = gfxhost__pcache_read(inst, path, &disk, &dl, deadline);   // what another process renamed in meanwhile
    if (rr == -2) { drop = "reloading the file"; goto out; }
    gfxhost__kill_point(inst, GFXHOST__KILL_MID_MERGE);
#ifdef GFXHOST_TESTING
    if (inst->pct_on && rr == 0 && dl) {
        if (!(merged = pct_union(disk, dl, ours, ol, &ml))) {
            res = gfxhost__fail(GFXHOST_E_IO, call, "no memory for the merge");
            goto out;
        }
    } else
#endif
    if (rr == 0 && dl) {
        if ((v = make_cache(inst, disk, dl, &dst)) == VK_SUCCESS && (v = make_cache(inst, ours, ol, &src)) == VK_SUCCESS &&
            (v = vkMergePipelineCaches(inst->vk.dev, dst, 1, &src)) == VK_SUCCESS)
            v = cache_data(inst, dst, &merged, &ml);
        if (v != VK_SUCCESS) {   // a file the driver can't merge: ours replaces it (its pipelines are rebuilt)
            gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s: merge failed (VkResult %d): replaced by this run's", path, (int)v);
            free(merged), merged = NULL;
        }
    }
    w = merged ? merged : ours;
    wl = merged ? ml : ol;
    if (past(deadline)) { drop = "merging"; goto out; }
    memset(&ph, 0, sizeof ph);
    ph.magic = PC_MAGIC, ph.format = GFXHOST_CACHE_FORMAT, ph.len = wl, ph.check = XXH3_64bits(w, wl);
    memcpy(ph.uuid, inst->vk.props->pipelineCacheUUID, VK_UUID_SIZE);
    err = gfxhost__cache_write(inst, path, &ph, sizeof ph, w, wl);
    if (err) {
        count_io(inst);
        gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s: %s (the previous file is kept)", path, strerror(err));
        res = gfxhost__fail(GFXHOST_E_IO, call, "the pipeline cache %s: %s", path, strerror(err));
        goto out;
    }
    if (wl > dl) gfxhost__cache_added(inst, wl - dl + (rr == 0 ? 0 : sizeof ph));   // (the size index)
    gfxhost__kill_point(inst, GFXHOST__KILL_AFTER_RENAME);
    inst->pc_saved = h, inst->pc_saved_len = ol;
    inst->pc_saves++;
    gfxhost__log(inst, GFXHOST_LOG_DEBUG, "cache: %s: saved %zu bytes (this run %zu, %s)", path, wl, ol,
                 merged ? "merged with the file" : "no file before");
out:
    if (drop) {
        gfxhost__log(inst, GFXHOST_LOG_WARN, "%s: the time limit passed %s: the pipeline cache merge into %s was "
                     "dropped (this run's new pipelines are rebuilt next run)", call, drop, path);
        res = gfxhost__fail(GFXHOST_E_TIMEOUT, call, "the time limit passed %s: dropped the pipeline cache save (%s)",
                            drop, path);
    }
    if (dst) vkDestroyPipelineCache(inst->vk.dev, dst, NULL);
    if (src) vkDestroyPipelineCache(inst->vk.dev, src, NULL);
    if (pfd >= 0) {
        flock(pfd, LOCK_UN);
        close(pfd);
    }
    if (lk >= 0) gfxhost__root_unlock(lk);
    free(ours), free(disk), free(merged);
    return res;
}
