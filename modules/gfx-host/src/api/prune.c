// gfx-host: the cache's size cap ("Eviction by the library, per file", CONTRACTS §6 cache cap;
// 24.4 D33, B3 H7). The size index is <root>/v<N>/size ("gfxhost-size 1 <bytes>"), updated under
// <root>/v<N>/size.lock (exclusive, held only for the read-add-write): each process adds the bytes it wrote at its
// saves, and a prune scan replaces it with the true total. When it passes GFXHOST_CACHE_MAX_MB, a prune scan walks
// the SPIR-V entries and the driver folders' pipeline files, removes temp files whose process is gone, and removes
// whole files, least recently used first by mtime (no atime: relatime / noatime mounts don't keep it; a use bumps
// an entry's mtime instead, at most once a day), until the total is under three quarters of the cap. The unit is a
// file, so pruning one game's pipelines never touches another's.
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "api.h"

#define TOUCH_EVERY_S (24 * 3600)   // a used entry's mtime is bumped when older than this
#define STALE_TMP_S 3600            // a temp file this old is stale even if its pid is alive (pid reuse)

uint64_t gfxhost__cache_cap_bytes(GfxhostInstance *inst) {
    const char *v = gfxhost__setting_lookup(inst, "GFXHOST_CACHE_MAX_MB", NULL);
    char *end = NULL;
    unsigned long long mb = v && *v ? strtoull(v, &end, 10) : 0;
    if (!v || !*v || (end && *end) || !mb) mb = GFXHOST_CACHE_CAP_DEFAULT_MB;
    return (uint64_t)mb << 20;
}

void gfxhost__cache_added(GfxhostInstance *inst, uint64_t bytes) { atomic_fetch_add(&inst->cache_added, bytes); }

// pseudo-LRU: a use marks the file (mtime now) when its mark is older than a day
void gfxhost__cache_touch(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0 || time(NULL) - st.st_mtime < TOUCH_EVERY_S) return;
    utimensat(AT_FDCWD, path, NULL, 0);
}

static int vdir(GfxhostInstance *inst, char *out, size_t n, const char *leaf) {
    int k = snprintf(out, n, "%s/v%u/%s", inst->root, GFXHOST_CACHE_FORMAT, leaf);
    return k < 0 || (size_t)k >= n ? -1 : 0;
}

// The index under its lock: adds add to it, or with set writes total instead; returns the new value (UINT64_MAX:
// no index could be read or written: the caller scans)
static uint64_t index_update(GfxhostInstance *inst, uint64_t add, int set, uint64_t total) {
    char ip[GFXHOST_CACHE_PATH_MAX], lp[GFXHOST_CACHE_PATH_MAX];
    if (vdir(inst, ip, sizeof ip, "size") || vdir(inst, lp, sizeof lp, "size.lock")) return UINT64_MAX;
    int lfd = open(lp, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lfd < 0) return UINT64_MAX;
    while (flock(lfd, LOCK_EX) != 0 && errno == EINTR) {}
    uint64_t cur = UINT64_MAX;
    FILE *f = fopen(ip, "r");
    if (f) {
        unsigned long long v;
        if (fscanf(f, "gfxhost-size 1 %llu", &v) == 1) cur = v;
        fclose(f);
    }
    uint64_t now = set ? total : cur == UINT64_MAX ? UINT64_MAX : cur + add;
    if (now != UINT64_MAX) {
        char line[64];
        int n = snprintf(line, sizeof line, "gfxhost-size 1 %llu\n", (unsigned long long)now);
        if (gfxhost__cache_write(inst, ip, line, (size_t)n, NULL, 0)) now = UINT64_MAX;
    }
    flock(lfd, LOCK_UN);
    close(lfd);
    return now;
}

typedef struct Ent {
    char *path;
    uint64_t size;
    int64_t mtime;
} Ent;
typedef struct Scan {
    Ent *v;
    size_t n, cap;
    uint64_t total;
    unsigned temps, fails;
    int nomem;
} Scan;

// a temp file "<name>.tmp-<pid>-<n>" whose pid is gone (or that is older than STALE_TMP_S)
static int stale_temp(const char *name, int64_t mtime) {
    const char *t = strstr(name, ".tmp-");
    if (!t) return -1;   // not a temp file
    long pid = strtol(t + 5, NULL, 10);
    if (time(NULL) - mtime > STALE_TMP_S) return 1;
    if (pid <= 0) return 1;
    if (pid == (long)getpid()) return 0;
    return kill((pid_t)pid, 0) != 0 && errno == ESRCH;
}

static void add_ent(Scan *s, const char *path, uint64_t size, int64_t mtime) {
    if (s->n == s->cap) {
        size_t c = s->cap ? s->cap * 2 : 256;
        Ent *g = realloc(s->v, c * sizeof *g);
        if (!g) { s->nomem = 1; return; }
        s->v = g, s->cap = c;
    }
    char *p = strdup(path);
    if (!p) { s->nomem = 1; return; }
    s->v[s->n++] = (Ent){p, size, mtime};
    s->total += size;
}

// the files of one folder: suffix ".spv" or (pipelines) "pipelines-" ... ".bin"; stale temps removed
static void scan_dir(Scan *s, const char *dir, int pipelines) {
    DIR *d = opendir(dir);
    if (!d) return;
    char p[GFXHOST_CACHE_PATH_MAX + 300];
    for (struct dirent *de; (de = readdir(d)) != NULL;) {
        const char *nm = de->d_name;
        if (nm[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, nm);
        struct stat st;
        if (lstat(p, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        int t = stale_temp(nm, (int64_t)st.st_mtime);
        if (t >= 0) {
            if (t == 1 && unlink(p) == 0) s->temps++;
            continue;
        }
        size_t l = strlen(nm);
        int keep = pipelines == 2 ? 0   // (v<N> itself: the size index's temp files only)
                 : pipelines ? !strncmp(nm, "pipelines-", 10) && l > 14 && !strcmp(nm + l - 4, ".bin")
                             : l > 4 && !strcmp(nm + l - 4, ".spv");
        if (keep) add_ent(s, p, (uint64_t)st.st_size, (int64_t)st.st_mtime);
    }
    closedir(d);
}

static int by_age(const void *a, const void *b) {
    const Ent *x = a, *y = b;
    return x->mtime < y->mtime ? -1 : x->mtime > y->mtime ? 1 : strcmp(x->path, y->path);
}

// The prune scan (the root lock shared): stale temps removed; when the total is over the cap, the oldest files
// removed until it is under 3/4 of it; the index rewritten. Returns the total kept (UINT64_MAX: out of memory,
// nothing removed but temps). deadline (monotonic ns, 0: none) stops it between files.
uint64_t gfxhost__cache_prune(GfxhostInstance *inst, uint64_t deadline) {
    uint64_t cap = gfxhost__cache_cap_bytes(inst);
    Scan s = {0};
    char base[GFXHOST_CACHE_PATH_MAX], sub[GFXHOST_CACHE_PATH_MAX + 300];
    int lk = gfxhost__root_lock_shared_until(inst, deadline);
    if (lk == -2) return UINT64_MAX;
    if (!vdir(inst, base, sizeof base, "")) scan_dir(&s, base, 2);   // (a killed index write's temp file)
    static const int kinds[2] = {0, 1};
    for (int k = 0; k < 2; k++) {
        if (vdir(inst, base, sizeof base, kinds[k] ? "driver" : "spirv")) continue;
        DIR *d = opendir(base);
        if (!d) continue;
        for (struct dirent *de; (de = readdir(d)) != NULL;) {
            if (de->d_name[0] == '.') continue;
            snprintf(sub, sizeof sub, "%s/%s", base, de->d_name);
            scan_dir(&s, sub, kinds[k]);
        }
        closedir(d);
    }
    uint64_t kept = s.total, removed = 0;
    unsigned nrm = 0;
    if (!s.nomem && s.total > cap) {
        qsort(s.v, s.n, sizeof *s.v, by_age);
        uint64_t low = cap / 4 * 3;
        for (size_t i = 0; i < s.n && kept > low; i++) {
            if (deadline && gfxhost__now_ns(NULL) >= deadline) break;
            if (!strcmp(s.v[i].path, inst->cache.pipeline_file)) continue;   // (this run's own: saved at destroy)
            if (unlink(s.v[i].path) == 0) kept -= s.v[i].size, removed += s.v[i].size, nrm++;
            else if (errno != ENOENT) s.fails++;
        }
    }
    if (!s.nomem) index_update(inst, 0, 1, kept);
    gfxhost__root_unlock(lk);
    for (size_t i = 0; i < s.n; i++) free(s.v[i].path);
    free(s.v);
    if (s.temps) gfxhost__log(inst, GFXHOST_LOG_INFO, "cache: removed %u temporary files of processes that ended", s.temps);
    if (nrm)
        gfxhost__log(inst, GFXHOST_LOG_INFO, "cache: over its cap (%llu MB): removed %u files (%llu bytes), %llu kept",
                     (unsigned long long)(cap >> 20), nrm, (unsigned long long)removed, (unsigned long long)kept);
    if (s.fails) {
        pthread_mutex_lock(&inst->lock);
        inst->cache.io_errors += s.fails;
        pthread_mutex_unlock(&inst->lock);
        gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: pruning: %u files couldn't be removed", s.fails);
    }
    if (s.nomem) gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: pruning: out of memory (nothing pruned)");
    return s.nomem ? UINT64_MAX : kept;
}

// This run's writes into the index (destroy, the I/O thread); a prune when the index passes the cap or can't be
// read. 1 pruned, 0 not needed.
int gfxhost__cache_account(GfxhostInstance *inst, uint64_t deadline) {
    uint64_t add = atomic_exchange(&inst->cache_added, 0);
    uint64_t total = index_update(inst, add, 0, 0);
    if (total != UINT64_MAX && total <= gfxhost__cache_cap_bytes(inst)) return 0;
    gfxhost__cache_prune(inst, deadline);
    return 1;
}
