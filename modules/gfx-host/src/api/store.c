// gfx-host: the per-game side of the cache store (CONTRACTS §2.5 r6 / r7): the root lock, the seen
// list (games/<id>/seen.txt, read at create for a config id or at the freeze for a fallback id) and
// GFXHOST_CACHE_RESET, which clears this game's caches only before anything is loaded: its per-game folder's
// contents, its pipeline-cache file in this driver folder, and the SPIR-V entries its seen list names. The SPIR-V
// entries themselves, the pipeline merge and the seen-list flush are the shared store (H7) and the translator (X1).
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "api.h"

#define GFXHOST__SEEN_MAX (1u << 22)   // records read from one seen list; more are ignored (logged)

// ---- the root lock: <root>/.lock, flock LOCK_SH, only while writing. GFXHOST_FAULT_LOCK_BUSY: the take waits arg ms
// first, as when another process holds it.
int gfxhost__root_lock_shared(GfxhostInstance *inst) { return gfxhost__root_lock_shared_until(inst, 0); }
int gfxhost__root_lock_shared_until(GfxhostInstance *inst, uint64_t deadline) {
    char p[GFXHOST_CACHE_PATH_MAX];
    snprintf(p, sizeof p, "%s/.lock", inst->root);
    uint64_t ms = 0;
    pthread_mutex_lock(&inst->lock);
    int busy = gfxhost__fault_arg(&inst->fs, GFXHOST__FAULT_LOCK_BUSY, &ms);
    pthread_mutex_unlock(&inst->lock);
    if (busy && ms) {
        struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
        nanosleep(&ts, NULL);
    }
    int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    int got = fd < 0 ? -1 : 0;
    if (!got && deadline) {   // (FAST destroy: the wait counts against its limit)
        while (flock(fd, LOCK_SH | LOCK_NB) != 0) {
            if (errno != EWOULDBLOCK && errno != EINTR) { got = -1; break; }
            if (gfxhost__now_ns(NULL) >= deadline) {
                close(fd);
                return -2;
            }
            struct timespec ts = {0, 1000000L};
            nanosleep(&ts, NULL);
        }
    } else if (!got) {
        while ((got = flock(fd, LOCK_SH)) != 0 && errno == EINTR) {}
    }
    if (got) {
        int e = errno;
        if (fd >= 0) close(fd);
        gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s: %s (writing without the root lock)", p, strerror(e));
        return -1;
    }
    return fd;
}
void gfxhost__root_unlock(int fd) {
    if (fd < 0) return;
    flock(fd, LOCK_UN);
    close(fd);
}

// ---- the seen list
static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int stage_of(const char *t, size_t n) {
    static const char *names[] = { "vs", "tcs", "tes", "gs", "fs", "cs" };
    for (uint32_t i = 0; i < 6; i++)
        if (strlen(names[i]) == n && memcmp(names[i], t, n) == 0) return (int)(GFXHOST_STAGE_VS + i);
    return 0;
}
// one record: "<stage> <hash 16 hex> 0x<variant hex> <key 32 hex>"; 0 when it doesn't parse (the line is ignored)
static int parse_record(const char *s, GfxhostSeen *r) {
    memset(r, 0, sizeof *r);
    const char *sp = strchr(s, ' ');
    if (!sp || !(r->stage = (uint32_t)stage_of(s, (size_t)(sp - s)))) return 0;
    s = sp + 1;
    for (int i = 0; i < 16; i++, s++) {
        int v = hexval(*s);
        if (v < 0) return 0;
        r->hash = r->hash << 4 | (uint64_t)v;
    }
    if (*s++ != ' ' || *s++ != '0' || (*s != 'x' && *s != 'X')) return 0;
    s++;
    int digits = 0;
    for (; hexval(*s) >= 0; s++, digits++) {
        if (digits == 16) return 0;
        r->variant = r->variant << 4 | (uint64_t)hexval(*s);
    }
    if (!digits || *s++ != ' ') return 0;
    for (int i = 0; i < 16; i++, s += 2) {
        int a = hexval(s[0]), b = a >= 0 ? hexval(s[1]) : -1;
        if (b < 0) return 0;
        r->key[i] = (uint8_t)(a << 4 | b);
    }
    while (*s == ' ' || *s == '\r') s++;
    return (*s == 0 || *s == '\n') && r->hash != 0;
}

// Reads <game_dir>/seen.txt into *out (counted allocations): 0 OK (none, or the file is absent / another format),
// -1 an allocation failed.
static int seen_read(GfxhostInstance *inst, GfxhostSeen **out, uint32_t *count) {
    *out = NULL, *count = 0;
    char p[GFXHOST_CACHE_PATH_MAX + 16];
    snprintf(p, sizeof p, "%s/seen.txt", inst->cache.game_dir);
    FILE *f = fopen(p, "r");
    if (!f) {
        if (errno != ENOENT) {
            gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s: %s (read as empty)", p, strerror(errno));
            inst->cache.io_errors++;
        }
        return 0;
    }
    char line[256], want[32];
    snprintf(want, sizeof want, "gfxhost-seen %u", GFXHOST_CACHE_FORMAT);
    if (!fgets(line, sizeof line, f) || strncmp(line, want, strlen(want)) != 0 ||
        (line[strlen(want)] != '\n' && line[strlen(want)] != '\r' && line[strlen(want)] != 0)) {
        fclose(f);
        gfxhost__log(inst, GFXHOST_LOG_INFO, "cache: %s: not a \"%s\" list: ignored", p, want);
        return 0;
    }
    GfxhostSeen *v = NULL;
    uint32_t n = 0, cap = 0, bad = 0, over = 0;
    while (fgets(line, sizeof line, f)) {
        size_t l = strlen(line);
        if (l == sizeof line - 1 && line[l - 1] != '\n') {   // too long for a record: skip the rest of it
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') {}
            bad++;
            continue;
        }
        GfxhostSeen r;
        if (!parse_record(line, &r)) {
            bad += l > 1;
            continue;
        }
        if (n == GFXHOST__SEEN_MAX) { over++; continue; }
        if (n == cap) {
            uint32_t c = cap ? cap * 2 : 64;
            pthread_mutex_lock(&inst->lock);
            GfxhostSeen *g = gfxhost__realloc(&inst->fs, v, (size_t)c * sizeof *g);
            pthread_mutex_unlock(&inst->lock);
            if (!g) {
                fclose(f);
                gfxhost__free(v);
                return -1;
            }
            v = g, cap = c;
        }
        v[n++] = r;
    }
    fclose(f);
    if (bad) gfxhost__log(inst, GFXHOST_LOG_DEBUG, "cache: %s: %u lines that don't parse, ignored", p, bad);
    if (over) gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s: %u records past %u ignored", p, over, GFXHOST__SEEN_MAX);
    *out = v, *count = n;
    return 0;
}

// ---- GFXHOST_CACHE_RESET=1
static unsigned remove_contents(int dfd, char *first, size_t first_n);
static unsigned remove_entry(int dfd, const char *name, char *first, size_t first_n) {
    unsigned fails = 0;
    int fd = openat(dfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        fails += remove_contents(fd, first, first_n);   // (closes fd)
        if (unlinkat(dfd, name, AT_REMOVEDIR) == 0) return fails;
    } else if (unlinkat(dfd, name, 0) == 0) return 0;
    if (!first[0]) snprintf(first, first_n, "%s: %s", name, strerror(errno));
    return fails + 1;
}
static unsigned remove_contents(int fd, char *first, size_t first_n) {
    DIR *d = fdopendir(fd);
    if (!d) {
        close(fd);
        return 1;
    }
    unsigned fails = 0;
    for (struct dirent *de; (de = readdir(d)) != NULL;) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        fails += remove_entry(dirfd(d), de->d_name, first, first_n);
    }
    closedir(d);
    return fails;
}

static void cache_reset(GfxhostInstance *inst, const GfxhostSeen *seen, uint32_t n) {
    GfxhostCacheState *cs = &inst->cache;
    int lk = gfxhost__root_lock_shared(inst);
    unsigned fails = 0, spv = 0;
    char first[512] = "";
    for (uint32_t i = 0; i < n; i++) {   // the SPIR-V entries its seen list names (read before anything is deleted)
        static const char d[] = "0123456789abcdef";
        char key[33], p[GFXHOST_CACHE_PATH_MAX + 64];
        for (int k = 0; k < 16; k++) key[2 * k] = d[seen[i].key[k] >> 4], key[2 * k + 1] = d[seen[i].key[k] & 15];
        key[32] = 0;
        snprintf(p, sizeof p, "%s/v%u/spirv/%.2s/%s.spv", inst->root, GFXHOST_CACHE_FORMAT, key, key);
        if (unlink(p) == 0) spv++;
        else if (errno != ENOENT) {
            if (!first[0]) snprintf(first, sizeof first, "%s: %s", p, strerror(errno));
            fails++;
        }
    }
    int gfd = open(cs->game_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);   // the per-game folder's contents (it stays)
    if (gfd >= 0) fails += remove_contents(gfd, first, sizeof first);
    if (unlink(cs->pipeline_file) != 0 && errno != ENOENT) {   // its pipeline file in this driver folder
        if (!first[0]) snprintf(first, sizeof first, "%s: %s", cs->pipeline_file, strerror(errno));
        fails++;
    }
    gfxhost__root_unlock(lk);
    if (fails) {
        cs->io_errors += fails;
        gfxhost__log(inst, GFXHOST_LOG_WARN, "GFXHOST_CACHE_RESET: %u entries of %s couldn't be removed (first: %s)",
                   fails, cs->id_name, first);
    }
    gfxhost__log(inst, GFXHOST_LOG_INFO, "GFXHOST_CACHE_RESET: cleared %s (its folder, its pipeline cache, %u SPIR-V entries)",
               cs->id_name, spv);
}

// The seen list into inst->seen (call without inst->lock): 0, or -1 when an allocation failed (no list).
int gfxhost__seen_load(GfxhostInstance *inst) {
    GfxhostSeen *seen = NULL;
    uint32_t n = 0;
    if (inst->cache.game_dir[0] && seen_read(inst, &seen, &n)) return -1;
    pthread_mutex_lock(&inst->lock);
    GfxhostSeen *old = inst->seen;
    inst->seen = seen, inst->seen_count = n;
    int ix = gfxhost__seen_index(inst);   // (D37) what the list holds is not appended again
    pthread_mutex_unlock(&inst->lock);
    gfxhost__free(old);
    if (ix) gfxhost__log(inst, GFXHOST_LOG_DEBUG, "cache: no memory for the seen list's index: records may repeat");
    return 0;
}

// GFXHOST_CACHE_RESET=1 (call without inst->lock, after gfxhost__seen_load, before anything is loaded): clears
// this game's caches; the seen list goes with its folder, so prewarm has nothing left.
void gfxhost__cache_reset_if_set(GfxhostInstance *inst) {
    const char *v = gfxhost__setting_lookup(inst, "GFXHOST_CACHE_RESET", NULL);
    if (!inst->cache.game_dir[0] || !v || strcmp(v, "1") != 0) return;
    cache_reset(inst, inst->seen, inst->seen_count);
    pthread_mutex_lock(&inst->lock);
    GfxhostSeen *old = inst->seen;
    inst->seen = NULL, inst->seen_count = 0;
    gfxhost__seen_index(inst);
    pthread_mutex_unlock(&inst->lock);
    gfxhost__free(old);
}
