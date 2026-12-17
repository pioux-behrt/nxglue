// gfx-host: the shared cache's SPIR-V entries ("Rules for sharing", CONTRACTS §2.5; B3
// H7 part 1). An entry is <root>/v<N>/spirv/<2 hex>/<32 hex>.spv, named by its 128-bit content key: content-addressed
// and immutable, so it needs no per-file lock (two writers write the same bytes; the last rename wins harmlessly).
// It is written to a temporary file in the same folder, fsync'd and renamed into place under the root lock (shared,
// only while writing), so a reader sees a whole entry or none. Its header holds the full key, the payload's length
// and an XXH3-64 checksum; a read verifies all three, and an entry that fails is removed (logged, io_errors) and
// reads as absent, so it is rebuilt, never used. The kill points (testing builds) let tests/cache_stress stop a
// process between the steps.
// SPDX-License-Identifier: MIT
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "api.h"
#define XXH_INLINE_ALL
#include "xxhash.h"

#define SPV_MAGIC 0x5653484eu   // "NHSV" little-endian
#define SPV_MAX_BYTES (64u << 20)   // an entry larger than this is not believed (a damaged length)

typedef struct SpvHeader {
    uint32_t magic, format;
    uint8_t key[16];
    uint64_t len, check;
    uint64_t reserved;
} SpvHeader;
_Static_assert(sizeof(SpvHeader) == 48, "the SPIR-V entry header is 48 bytes");

static void hex16(char *out, const uint8_t key[16]) {
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) out[2 * i] = d[key[i] >> 4], out[2 * i + 1] = d[key[i] & 15];
    out[32] = 0;
}

// the entry's path (and its folder in dir); 0, or -1 when it doesn't fit GFXHOST_CACHE_PATH_MAX
int gfxhost__spirv_path(GfxhostInstance *inst, const uint8_t key[16], char *path, char *dir) {
    char h[33];
    hex16(h, key);
    int n = snprintf(dir, GFXHOST_CACHE_PATH_MAX, "%s/v%u/spirv/%.2s", inst->root, GFXHOST_CACHE_FORMAT, h);
    if (n < 0 || n >= (int)GFXHOST_CACHE_PATH_MAX) return -1;
    n = snprintf(path, GFXHOST_CACHE_PATH_MAX, "%s/%s.spv", dir, h);
    return n < 0 || n >= (int)GFXHOST_CACHE_PATH_MAX ? -1 : 0;
}

static void io_error(GfxhostInstance *inst, const char *what, const char *path, int e) {
    pthread_mutex_lock(&inst->lock);
    inst->cache.io_errors++;
    pthread_mutex_unlock(&inst->lock);
    gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s %s: %s", what, path, strerror(e));
}

static int fault(GfxhostInstance *inst, uint32_t point, uint64_t *arg) {
    pthread_mutex_lock(&inst->lock);
    int f = gfxhost__fault_arg(&inst->fs, point, arg);
    pthread_mutex_unlock(&inst->lock);
    return f;
}

// write all of n bytes; GFXHOST_FAULT_CACHE_WRITE fails it with EIO, GFXHOST_FAULT_DISK_FULL with ENOSPC once
// *budget bytes are written (budget UINT64_MAX: no limit)
static int write_all(int fd, const void *p, size_t n, uint64_t *budget) {
    const char *c = p;
    while (n) {
        size_t k = n;
        if (*budget != UINT64_MAX && k > *budget) k = (size_t)*budget;
        if (!k) { errno = ENOSPC; return -1; }
        ssize_t w = write(fd, c, k);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        c += w, n -= (size_t)w;
        if (*budget != UINT64_MAX) *budget -= (uint64_t)w;
    }
    return 0;
}

// The atomic write every cache file uses (the caller holds the locks): hdr then data to <path>.tmp-<pid>-<n> in the
// same folder, fsync, close, GFXHOST_KILL_AFTER_TEMP_WRITE, rename over path. 0, or the errno (the temp file
// removed). GFXHOST_FAULT_CACHE_WRITE / _DISK_FULL apply here. (A killed process leaves its temp file: pruning
// removes it once its pid is gone, prune.c.)
int gfxhost__cache_write(GfxhostInstance *inst, const char *path, const void *hdr, size_t hl, const void *data, uint64_t len) {
    char tmp[GFXHOST_CACHE_PATH_MAX + 48];
    static atomic_uint_fast64_t seq;
    snprintf(tmp, sizeof tmp, "%s.tmp-%ld-%llu", path, (long)getpid(), (unsigned long long)atomic_fetch_add(&seq, 1));
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    int err = fd < 0 ? errno : 0;
    uint64_t budget = UINT64_MAX, arg = 0;
    if (!err && fault(inst, GFXHOST__FAULT_CACHE_WRITE, NULL)) err = EIO;
    if (!err && fault(inst, GFXHOST__FAULT_DISK_FULL, &arg)) budget = arg;
    if (!err && (write_all(fd, hdr, hl, &budget) || write_all(fd, data, (size_t)len, &budget))) err = errno;
    if (!err && fsync(fd) != 0) err = errno;
    if (fd >= 0 && close(fd) != 0 && !err) err = errno;
    if (!err) gfxhost__kill_point(inst, GFXHOST__KILL_AFTER_TEMP_WRITE);
    if (!err && rename(tmp, path) != 0) err = errno;
    if (err && fd >= 0) unlink(tmp);
    return err;
}

// Stores one entry. 0 written (or already there, whole); -1 failed (logged, io_errors; the temp file removed).
int gfxhost__spirv_put(GfxhostInstance *inst, const uint8_t key[16], const void *data, uint64_t len) {
    char path[GFXHOST_CACHE_PATH_MAX], dir[GFXHOST_CACHE_PATH_MAX];
    if (!len || len > SPV_MAX_BYTES || gfxhost__spirv_path(inst, key, path, dir)) return -1;
    struct stat st;
    if (stat(path, &st) == 0 && (uint64_t)st.st_size == sizeof(SpvHeader) + len) return 0;   // (immutable: there)
    if (gfxhost__mkdir_p(dir)) {
        io_error(inst, "mkdir", dir, errno);
        return -1;
    }
    SpvHeader h = {.magic = SPV_MAGIC, .format = GFXHOST_CACHE_FORMAT, .len = len, .check = XXH3_64bits(data, (size_t)len)};
    memcpy(h.key, key, 16);
    int lock = gfxhost__root_lock_shared(inst);
    int err = gfxhost__cache_write(inst, path, &h, sizeof h, data, len);
    if (err) {
        gfxhost__root_unlock(lock);
        io_error(inst, "write", path, err);
        return -1;
    }
    gfxhost__cache_added(inst, sizeof h + len);   // (the size index, prune.c)
    gfxhost__kill_point(inst, GFXHOST__KILL_AFTER_RENAME);
    gfxhost__root_unlock(lock);
    return 0;
}

// Reads one entry into a buffer it allocates (gfxhost__free). 0 found and verified; 1 absent; -1 damaged (removed,
// logged, io_errors) or no memory. GFXHOST_FAULT_CACHE_CORRUPT flips one bit at byte arg (mod the file's length).
int gfxhost__spirv_get(GfxhostInstance *inst, const uint8_t key[16], void **out, uint64_t *len) {
    char path[GFXHOST_CACHE_PATH_MAX], dir[GFXHOST_CACHE_PATH_MAX];
    *out = NULL, *len = 0;
    if (gfxhost__spirv_path(inst, key, path, dir)) return 1;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    struct stat st;
    const char *bad = NULL;
    uint8_t *buf = NULL;
    int nomem = 0;
    if (fstat(fd, &st) != 0 || (uint64_t)st.st_size < sizeof(SpvHeader) ||
        (uint64_t)st.st_size > sizeof(SpvHeader) + SPV_MAX_BYTES)
        bad = "a damaged entry (its size)";
    else if (!(buf = gfxhost__calloc(&inst->fs, 1, (size_t)st.st_size)))
        nomem = 1, bad = "no memory for the entry";
    size_t n = bad ? 0 : (size_t)st.st_size, got = 0;
    while (!bad && got < n) {
        ssize_t r = read(fd, buf + got, n - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { bad = "a short read"; break; }
        got += (size_t)r;
    }
    close(fd);
    uint64_t at = 0;
    if (!bad && fault(inst, GFXHOST__FAULT_CACHE_CORRUPT, &at)) buf[at % n] ^= 0x10u;
    SpvHeader h;
    if (!bad) {
        memcpy(&h, buf, sizeof h);
        if (h.magic != SPV_MAGIC || h.format != GFXHOST_CACHE_FORMAT) bad = "a damaged entry (its header)";
        else if (memcmp(h.key, key, 16) != 0) bad = "another key's entry (a collision or a damaged name)";
        else if (h.len != n - sizeof h) bad = "a damaged entry (its length)";
        else if (XXH3_64bits(buf + sizeof h, (size_t)h.len) != h.check) bad = "a damaged entry (its checksum)";
    }
    if (bad) {
        gfxhost__free(buf);
        if (nomem) return -1;
        pthread_mutex_lock(&inst->lock);
        inst->cache.io_errors++;
        pthread_mutex_unlock(&inst->lock);
        gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: %s: %s: removed (it is rebuilt)", path, bad);
        int lock = gfxhost__root_lock_shared(inst);
        unlink(path);
        gfxhost__root_unlock(lock);
        return -1;
    }
    memmove(buf, buf + sizeof h, (size_t)h.len);
    *out = buf, *len = h.len;
    gfxhost__cache_touch(path);   // (pseudo-LRU, prune.c)
    return 0;
}
