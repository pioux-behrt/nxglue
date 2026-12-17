// gfx-host: the seen list's records (CONTRACTS §2.5 r7). Every shader the library
// builds is noted as a record (stage, hash, variant, its SPIR-V entry's key); a record the list already holds is not
// noted again. Records wait in memory until they can be written: never while the id is OPEN (nothing goes to a
// per-game file before the freeze), dropped when it ends OFF or without a folder. A flush appends them to
// games/<id>/seen.txt under the root lock (shared, only while writing), on the I/O thread at an executed frame and at
// destroy's saves. The file is append-only: a list with another header is replaced (temp + rename) by one with this
// format's header and the new records, as a reader would have ignored it; a torn last line (a kill mid-flush,
// GFXHOST_KILL_MID_SEEN_FLUSH between the two halves of a write) is ended with a newline first, so it stays one
// line that doesn't parse and the records after it read.
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "api.h"
#define XXH_INLINE_ALL
#include "xxhash.h"

static uint64_t rec_id(const GfxhostSeen *r) {
    uint64_t w[5] = { r->stage, r->hash, r->variant, 0, 0 };
    memcpy(&w[3], r->key, 16);
    return XXH3_64bits(w, sizeof w) | 1;
}
static uint32_t slot(uint64_t id, uint32_t cap) { return (uint32_t)(id * 0x9E3779B97F4A7C15ull >> 32) & (cap - 1); }
static int set_has(const GfxhostInstance *inst, uint64_t id) {
    if (!inst->seen_set_cap) return 0;
    for (uint32_t i = slot(id, inst->seen_set_cap); inst->seen_set[i]; i = (i + 1) & (inst->seen_set_cap - 1))
        if (inst->seen_set[i] == id) return 1;
    return 0;
}
static void set_put(GfxhostInstance *inst, uint64_t id) {
    uint32_t i = slot(id, inst->seen_set_cap);
    while (inst->seen_set[i] && inst->seen_set[i] != id) i = (i + 1) & (inst->seen_set_cap - 1);
    if (!inst->seen_set[i]) inst->seen_set[i] = id, inst->seen_set_n++;
}
// room for `more` ids at a load factor of 1/2 (with inst->lock): 0, or -1 without memory
static int set_room(GfxhostInstance *inst, uint32_t more) {
    uint64_t need = ((uint64_t)inst->seen_set_n + more) * 2;
    if (need <= inst->seen_set_cap) return 0;
    uint32_t cap = 64;
    while (cap < need) cap *= 2;
    uint64_t *t = gfxhost__calloc(&inst->fs, cap, sizeof *t);
    if (!t) return -1;
    uint64_t *old = inst->seen_set;
    uint32_t oc = inst->seen_set_cap;
    inst->seen_set = t, inst->seen_set_cap = cap, inst->seen_set_n = 0;
    for (uint32_t i = 0; i < oc; i++)
        if (old[i]) set_put(inst, old[i]);
    gfxhost__free(old);
    return 0;
}

// After the list was read (with inst->lock): the set is the list's records, and the waiting records it already holds
// are dropped (a fallback id's list is read at the freeze, after records may have been noted). -1 without memory
// (the set is then empty: a record may be appended twice, which a reader takes as one).
int gfxhost__seen_index(GfxhostInstance *inst) {
    gfxhost__free(inst->seen_set);
    inst->seen_set = NULL, inst->seen_set_cap = inst->seen_set_n = 0;
    gfxhost__free(inst->seen_hix);   // (D38) the records by hash: index + 1, for the seen variants
    inst->seen_hix = NULL, inst->seen_hix_cap = 0;
    if (inst->seen_count) {
        uint32_t cap = 64;
        while (cap < (uint64_t)inst->seen_count * 2) cap *= 2;
        if ((inst->seen_hix = gfxhost__calloc(&inst->fs, cap, sizeof *inst->seen_hix)) != NULL) {
            inst->seen_hix_cap = cap;
            for (uint32_t i = 0; i < inst->seen_count; i++) {
                uint32_t k = slot(inst->seen[i].hash, cap);
                while (inst->seen_hix[k]) k = (k + 1) & (cap - 1);
                inst->seen_hix[k] = i + 1;
            }
        }
    }
    if (set_room(inst, inst->seen_count + inst->seen_pend_n)) return -1;
    for (uint32_t i = 0; i < inst->seen_count; i++) set_put(inst, rec_id(&inst->seen[i]));
    uint32_t k = 0;
    for (uint32_t i = 0; i < inst->seen_pend_n; i++) {
        uint64_t id = rec_id(&inst->seen_pend[i]);
        if (set_has(inst, id)) continue;
        set_put(inst, id);
        inst->seen_pend[k++] = inst->seen_pend[i];
    }
    inst->seen_pend_n = k;
    return 0;
}

// A built shader (without inst->lock). Not noted when the id is OFF or has no folder (nothing to write), or when the
// list already holds it; an allocation failure drops the record (it is noted again by the next run that builds it).
void gfxhost__seen_note(GfxhostInstance *inst, uint32_t stage, uint64_t hash, uint64_t variant, const uint8_t key[16]) {
    GfxhostSeen r = { .stage = stage, .hash = hash, .variant = variant };
    memcpy(r.key, key, 16);
    uint64_t id = rec_id(&r);
    pthread_mutex_lock(&inst->lock);
    const GfxhostCacheState *cs = &inst->cache;
    int is_open = cs->id_state == GFXHOST_ID_OPEN, writable = (cs->id_state == GFXHOST_ID_CONFIG ||
                                                            cs->id_state == GFXHOST_ID_FROZEN) && cs->game_dir[0];
    if ((is_open || writable) && !set_has(inst, id) && !set_room(inst, 1)) {
        if (inst->seen_pend_n == inst->seen_pend_cap) {
            uint32_t c = inst->seen_pend_cap ? inst->seen_pend_cap * 2 : 64;
            GfxhostSeen *g = gfxhost__realloc(&inst->fs, inst->seen_pend, (size_t)c * sizeof *g);
            if (g) inst->seen_pend = g, inst->seen_pend_cap = c;
        }
        if (inst->seen_pend_n < inst->seen_pend_cap) {
            inst->seen_pend[inst->seen_pend_n++] = r;
            set_put(inst, id);
        }
    }
    pthread_mutex_unlock(&inst->lock);
}

static int write_all(int fd, const char *p, size_t n) {
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        p += w, n -= (size_t)w;
    }
    return 0;
}

// The waiting records into games/<id>/seen.txt (without inst->lock). deadline: 0 none, else the FAST limit (the
// root lock's wait counts against it). 0 written (or nothing to write), -2 the limit hit (dropped, logged), -1 failed
// (logged, io_errors).
int gfxhost__seen_flush(GfxhostInstance *inst, uint64_t deadline) {
    pthread_mutex_lock(&inst->lock);
    GfxhostCacheState *cs = &inst->cache;
    if (cs->id_state == GFXHOST_ID_OPEN || !inst->seen_pend_n) {   // OPEN: kept for the freeze
        pthread_mutex_unlock(&inst->lock);
        return 0;
    }
    GfxhostSeen *v = inst->seen_pend;
    uint32_t n = inst->seen_pend_n;
    inst->seen_pend = NULL, inst->seen_pend_n = inst->seen_pend_cap = 0;
    int writable = cs->game_dir[0] != 0;
    char path[GFXHOST_CACHE_PATH_MAX + 16];
    snprintf(path, sizeof path, "%s/seen.txt", cs->game_dir);
    pthread_mutex_unlock(&inst->lock);
    if (!writable) {   // OFF, or a folder that couldn't be made: nothing to write to
        gfxhost__free(v);
        return 0;
    }
    // the text: at most 72 bytes a record, plus a header and a newline
    size_t cap = (size_t)n * 72 + 64, len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        gfxhost__free(v);
        gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s: no memory for %u records (dropped)", path, n);
        return -1;
    }
    static const char d[] = "0123456789abcdef";
    for (uint32_t i = 0; i < n; i++) {
        char key[33];
        for (int k = 0; k < 16; k++) key[2 * k] = d[v[i].key[k] >> 4], key[2 * k + 1] = d[v[i].key[k] & 15];
        key[32] = 0;
        len += (size_t)snprintf(buf + len, cap - len, "%s %016llx 0x%llx %s\n", gfxhost__stage_name(v[i].stage),
                                (unsigned long long)v[i].hash, (unsigned long long)v[i].variant, key);
    }
    gfxhost__free(v);
    char want[32];
    int wl = snprintf(want, sizeof want, "gfxhost-seen %u\n", GFXHOST_CACHE_FORMAT);
    int lk = gfxhost__root_lock_shared_until(inst, deadline);
    if (lk == -2) {
        free(buf);
        gfxhost__log(inst, GFXHOST_LOG_WARN, "gfxhost_destroy: GFXHOST_DESTROY_FAST: %u seen-list records dropped "
                   "(the root lock wasn't free within the limit): %s", n, path);
        return -2;
    }
    int r = 0, err = 0;
    uint64_t written = 0;
    // the file's own lock, exclusive, for the tail check and both halves: processes of one game append to it at
    // once, and a replacement (another format) mustn't lose an append to the old file (D37: same inode checked)
    int fd = -1, locked = -1;
    struct stat st, sp;
    for (int tries = 0; tries < 4; tries++) {
        fd = open(path, O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
        if (fd < 0) break;
        if ((locked = gfxhost__flock_until(fd, LOCK_EX, deadline)) != 0) break;
        if (fstat(fd, &st) == 0 && stat(path, &sp) == 0 && st.st_ino == sp.st_ino && st.st_dev == sp.st_dev) break;
        close(fd), fd = -1, locked = -1;   // (replaced meanwhile: this one is unlinked)
    }
    if (fd >= 0 && locked == -2) {
        close(fd), fd = -1;
        err = ETIMEDOUT, r = -2;
    } else if (fd < 0 || locked != 0 || fstat(fd, &st) != 0) {
        err = errno ? errno : EIO, r = -1;
    } else {
        char head[32] = "";
        ssize_t got = st.st_size ? pread(fd, head, (size_t)wl, 0) : 0;
        int fresh = st.st_size == 0, other = !fresh && (got != wl || memcmp(head, want, (size_t)wl) != 0);
        if (other) {   // another format (or damage at the start): replaced, as a reader ignored it anyway
            if ((err = gfxhost__cache_write(inst, path, want, (size_t)wl, buf, len)) != 0) r = -1;
            else written = (uint64_t)wl + len;
            close(fd), fd = -1;   // (after the rename: an appender waiting on the old file sees it replaced)
        } else {
            char last = '\n';
            if (!fresh && pread(fd, &last, 1, st.st_size - 1) != 1) last = '\n';
            size_t half = len / 2;
            if ((fresh && write_all(fd, want, (size_t)wl)) || (last != '\n' && write_all(fd, "\n", 1)) ||
                write_all(fd, buf, half)) {
                err = errno, r = -1;
            } else {
                gfxhost__kill_point(inst, GFXHOST__KILL_MID_SEEN_FLUSH);   // (testing builds: a torn last line)
                if (write_all(fd, buf + half, len - half)) err = errno, r = -1;
            }
            written = (fresh ? (uint64_t)wl : 0) + (last != '\n') + len;
        }
    }
    if (fd >= 0) close(fd);
    gfxhost__root_unlock(lk);
    free(buf);
    if (r) {
        pthread_mutex_lock(&inst->lock);
        inst->cache.io_errors++;
        pthread_mutex_unlock(&inst->lock);
        gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s: %s (%u seen-list records dropped)", path, strerror(err), n);
    } else {
        gfxhost__cache_added(inst, written);
    }
    return r;
}

// The seen list's variants other than 0 of a hash (with inst->lock), at most max, without repeats (D38)
uint32_t gfxhost__seen_variants(GfxhostInstance *inst, uint64_t hash, uint64_t *out, uint32_t max) {
    uint32_t n = 0;
    if (!inst->seen_hix_cap) return 0;
    for (uint32_t i = slot(hash, inst->seen_hix_cap); inst->seen_hix[i]; i = (i + 1) & (inst->seen_hix_cap - 1)) {
        const GfxhostSeen *r = &inst->seen[inst->seen_hix[i] - 1];
        if (r->hash != hash || !r->variant) continue;
        uint32_t k = 0;
        while (k < n && out[k] != r->variant) k++;
        if (k == n && n < max) out[n++] = r->variant;
    }
    return n;
}

void gfxhost__seen_fini(GfxhostInstance *inst) {
    gfxhost__free(inst->seen_hix);
    inst->seen_hix = NULL, inst->seen_hix_cap = 0;
    gfxhost__free(inst->seen_pend);
    gfxhost__free(inst->seen_set);
    inst->seen_pend = NULL, inst->seen_set = NULL;
    inst->seen_pend_n = inst->seen_pend_cap = inst->seen_set_n = inst->seen_set_cap = 0;
}
