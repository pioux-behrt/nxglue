// sys-host internal: the NUP seek index file (nup_index.h).
// SPDX-License-Identifier: MIT
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif
#define _FILE_OFFSET_BITS 64
#include "nup_index.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#  include <io.h>
#else
#  include <unistd.h>
#endif
#ifndef O_CLOEXEC
#  define O_CLOEXEC 0
#endif
#ifndef O_BINARY
#  define O_BINARY 0
#endif

#define HDR 96u
#define FROW 16u
#define CROW 40u
#define MAX_ROWS (1u << 24)

static const char MAGIC[8] = {'N', 'X', 'N', 'U', 'P', 'I', 'X', '1'};

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint64_t fnv(uint64_t h, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}
static void why_set(char *why, size_t n, const char *msg, const char *path) {
    if (why && n) snprintf(why, n, "seek index %s: %s", path, msg);
}

static int64_t xpread(int fd, void *dst_, uint64_t n, uint64_t off) {
    uint8_t *dst = dst_;
    uint64_t done = 0;
    while (done < n) {
#ifdef _WIN32
        if (_lseeki64(fd, (long long)(off + done), SEEK_SET) < 0) return -1;
        int r = _read(fd, dst + done, (unsigned)(n - done > (1u << 30) ? (1u << 30) : n - done));
#else
        ssize_t r = pread(fd, dst + done, (size_t)(n - done), (off_t)(off + done));
#endif
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return -1;
        if (r == 0) break;
        done += (uint64_t)r;
    }
    return (int64_t)done;
}
static bool xwrite(int fd, const void *p_, size_t n) {
    const uint8_t *p = p_;
    while (n) {
#ifdef _WIN32
        int r = _write(fd, p, (unsigned)(n > (1u << 30) ? (1u << 30) : n));
#else
        ssize_t r = write(fd, p, n);
#endif
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r, n -= (size_t)r;
    }
    return true;
}

struct NupIndex {
    int fd;
    uint32_t n_files, interval_mb;
    uint64_t n_cps;
    uint8_t *frows, *crows;   // the two tables, in memory
};

NupIndex *nupidx_open(const char *path, uint64_t nup_size, const uint8_t toc_sha[32], char *why, size_t why_size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_BINARY);
    if (fd < 0) { why_set(why, why_size, "can't open", path); return NULL; }
    uint8_t h[HDR];
    struct stat st;
    NupIndex *ix = NULL;
    const char *bad = "not our seek index";
    if (fstat(fd, &st) != 0 || xpread(fd, h, HDR, 0) != HDR || memcmp(h, MAGIC, 8) || rd32(h + 8) != 1) goto fail;
    bad = "made by another decoder build (write it again)";
    if (rd32(h + 12) != nupzs_format_tag() || rd32(h + 88) != nupzs_entropy_size()) goto fail;
    bad = "made for another NUP (write it again)";
    if (rd64(h + 16) != nup_size || memcmp(h + 24, toc_sha, 32)) goto fail;
    bad = "damaged";
    uint32_t nf = rd32(h + 60);
    uint64_t nc = rd64(h + 64), toff = rd64(h + 72), total = rd64(h + 80);
    if (total != (uint64_t)st.st_size || nf > MAX_ROWS || nc > MAX_ROWS || toff < HDR ||
        toff + (uint64_t)nf * FROW + nc * CROW + 8 != total)
        goto fail;
    ix = calloc(1, sizeof *ix);
    if (!ix) goto fail;
    ix->fd = fd, ix->n_files = nf, ix->n_cps = nc, ix->interval_mb = rd32(h + 56);
    ix->frows = malloc((size_t)nf * FROW + (size_t)nc * CROW + 8);
    if (!ix->frows) goto fail;
    ix->crows = ix->frows + (size_t)nf * FROW;
    size_t tb = (size_t)nf * FROW + (size_t)nc * CROW + 8;
    if (xpread(fd, ix->frows, tb, toff) != (int64_t)tb) goto fail;
    uint64_t sum = fnv(fnv(0xCBF29CE484222325ull, h, HDR), ix->frows, tb - 8);
    if (sum != rd64(ix->frows + tb - 8)) goto fail;
    uint32_t prev = 0;
    for (uint32_t i = 0; i < nf; i++) {   // sorted, every checkpoint range inside, data inside the data region
        const uint8_t *r = ix->frows + (size_t)i * FROW;
        uint32_t f = rd32(r), n = rd32(r + 4);
        uint64_t first = rd64(r + 8);
        if ((i && f <= prev) || !n || first + n > nc) goto fail;
        prev = f;
        for (uint32_t k = 0; k < n; k++) {
            const uint8_t *c = ix->crows + (size_t)(first + k) * CROW;
            uint64_t d = rd64(c + 32), len = (uint64_t)nupzs_entropy_size() + rd32(c + 16);
            if (d < HDR || d + len > toff || (k && rd64(c) <= rd64(c - CROW))) goto fail;
        }
    }
    return ix;
fail:
    why_set(why, why_size, bad, path);
    if (ix) { free(ix->frows); free(ix); }
    close(fd);
    return NULL;
}

void nupidx_close(NupIndex *ix) {
    if (!ix) return;
    close(ix->fd);
    free(ix->frows);
    free(ix);
}
uint64_t nupidx_checkpoints(const NupIndex *ix) { return ix ? ix->n_cps : 0; }
uint32_t nupidx_interval_mb(const NupIndex *ix) { return ix ? ix->interval_mb : 0; }
int64_t nupidx_pread(void *ix, void *dst, uint64_t n, uint64_t off) { return xpread(((NupIndex *)ix)->fd, dst, n, off); }

int nupidx_find(const NupIndex *ix, uint32_t file, uint64_t off, NupzsCheckpoint *cp, uint64_t *data_off) {
    if (!ix || !ix->n_files) return 0;
    uint32_t lo = 0, hi = ix->n_files;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        uint32_t f = rd32(ix->frows + (size_t)mid * FROW);
        if (f < file) lo = mid + 1; else hi = mid;
    }
    if (lo == ix->n_files || rd32(ix->frows + (size_t)lo * FROW) != file) return 0;
    const uint8_t *r = ix->frows + (size_t)lo * FROW;
    uint32_t n = rd32(r + 4);
    uint64_t first = rd64(r + 8);
    uint32_t a = 0, b = n;   // last checkpoint with pos <= off
    while (a < b) {
        uint32_t mid = a + (b - a) / 2;
        if (rd64(ix->crows + (size_t)(first + mid) * CROW) <= off) a = mid + 1; else b = mid;
    }
    if (!a) return 0;
    const uint8_t *c = ix->crows + (size_t)(first + a - 1) * CROW;
    cp->pos = rd64(c), cp->coff = rd64(c + 8), cp->hist_len = rd32(c + 16), cp->flags = rd32(c + 20);
    cp->check = rd64(c + 24);
    *data_off = rd64(c + 32);
    return 1;
}

// ---- writer
struct NupIndexW {
    int fd;
    char *tmp;
    uint64_t at;
    uint8_t *frows, *crows;
    uint32_t n_files, cap_f;
    uint64_t n_cps, cap_c;
};

NupIndexW *nupidx_w_begin(const char *tmp_path, char *why, size_t why_size) {
    NupIndexW *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->tmp = malloc(strlen(tmp_path) + 1);
    w->fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_BINARY, 0644);
    if (!w->tmp || w->fd < 0) {
        why_set(why, why_size, "can't write", tmp_path);
        if (w->fd >= 0) close(w->fd);
        free(w->tmp);
        free(w);
        return NULL;
    }
    strcpy(w->tmp, tmp_path);
    uint8_t z[HDR] = {0};
    if (!xwrite(w->fd, z, HDR)) { why_set(why, why_size, "write failed", tmp_path); nupidx_w_abort(w); return NULL; }
    w->at = HDR;
    return w;
}

int nupidx_w_add(NupIndexW *w, uint32_t file, const NupzsCheckpoint *cp, const uint8_t *entropy, const uint8_t *a,
                 size_t an, const uint8_t *b, size_t bn) {
    if (!w->n_files || rd32(w->frows + (size_t)(w->n_files - 1) * FROW) != file) {
        if (w->n_files && rd32(w->frows + (size_t)(w->n_files - 1) * FROW) > file) return -1;   // in file order
        if (w->n_files == w->cap_f) {
            uint32_t nc = w->cap_f ? w->cap_f * 2 : 256;
            uint8_t *p = realloc(w->frows, (size_t)nc * FROW);
            if (!p) return -1;
            w->frows = p, w->cap_f = nc;
        }
        uint8_t *r = w->frows + (size_t)w->n_files++ * FROW;
        wr32(r, file), wr32(r + 4, 0), wr64(r + 8, w->n_cps);
    }
    if (w->n_cps == w->cap_c) {
        uint64_t nc = w->cap_c ? w->cap_c * 2 : 1024;
        uint8_t *p = realloc(w->crows, (size_t)nc * CROW);
        if (!p) return -1;
        w->crows = p, w->cap_c = nc;
    }
    uint8_t *c = w->crows + (size_t)w->n_cps++ * CROW;
    wr64(c, cp->pos), wr64(c + 8, cp->coff), wr32(c + 16, cp->hist_len), wr32(c + 20, cp->flags), wr64(c + 24, cp->check);
    wr64(c + 32, w->at);
    uint8_t *r = w->frows + (size_t)(w->n_files - 1) * FROW;
    wr32(r + 4, rd32(r + 4) + 1);
    if (!xwrite(w->fd, entropy, nupzs_entropy_size()) || (an && !xwrite(w->fd, a, an)) || (bn && !xwrite(w->fd, b, bn)))
        return -1;
    w->at += nupzs_entropy_size() + an + bn;
    return 0;
}

void nupidx_w_abort(NupIndexW *w) {
    if (!w) return;
    close(w->fd);
    remove(w->tmp);
    free(w->tmp);
    free(w->frows);
    free(w->crows);
    free(w);
}

int nupidx_w_end(NupIndexW *w, const char *path, uint64_t nup_size, const uint8_t toc_sha[32], uint32_t interval_mb,
                 uint64_t *bytes, char *why, size_t why_size) {
    uint8_t h[HDR] = {0};
    memcpy(h, MAGIC, 8);
    wr32(h + 8, 1), wr32(h + 12, nupzs_format_tag());
    wr64(h + 16, nup_size);
    memcpy(h + 24, toc_sha, 32);
    wr32(h + 56, interval_mb), wr32(h + 60, w->n_files);
    wr64(h + 64, w->n_cps), wr64(h + 72, w->at);
    uint64_t tb = (uint64_t)w->n_files * FROW + w->n_cps * CROW;
    wr64(h + 80, w->at + tb + 8);
    wr32(h + 88, nupzs_entropy_size());
    uint64_t sum = fnv(fnv(fnv(0xCBF29CE484222325ull, h, HDR), w->frows, (size_t)w->n_files * FROW), w->crows,
                       (size_t)(w->n_cps * CROW));
    uint8_t s8[8];
    wr64(s8, sum);
    bool ok = (!w->n_files || xwrite(w->fd, w->frows, (size_t)w->n_files * FROW)) &&
              (!w->n_cps || xwrite(w->fd, w->crows, (size_t)(w->n_cps * CROW))) && xwrite(w->fd, s8, 8);
#ifndef _WIN32
    ok = ok && pwrite(w->fd, h, HDR, 0) == (ssize_t)HDR && fsync(w->fd) == 0;
#else
    ok = ok && _lseeki64(w->fd, 0, SEEK_SET) == 0 && xwrite(w->fd, h, HDR);
#endif
    if (ok && bytes) *bytes = w->at + tb + 8;
    if (close(w->fd) != 0) ok = false;
    w->fd = -1;
    if (ok && rename(w->tmp, path) != 0) ok = false;
    if (!ok) { remove(w->tmp); why_set(why, why_size, "write failed", path); }
    free(w->tmp);
    free(w->frows);
    free(w->crows);
    free(w);
    return ok ? 0 : -1;
}
