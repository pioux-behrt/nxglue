// sys-host: NUP package reader (include/syshost_nup.h; NUP SPEC.md version 1, MIT, a55uka/nup; design research
// nup-format-20261125.md s5-7). The TOC is read once, its SHA-256 checked, every record bounds-checked and every
// folder's children checked sorted before anything is served; names are labels (no '/', ".", ".."). The romfs view
// is the newest update's romfs tree over the base's (a path the update has hides the base's, file or folder).
// Raw files are read in place (pread); zstd files through a small pool of decoding streams (nup_zstd.c) and,
// when there is one, our seek index (nup_index.c); small zstd files read again are served whole from a bounded
// decoded-file cache (LRU, one arena made with the source). No allocation on the read path once a stream exists.
// SPDX-License-Identifier: MIT
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif
#define _FILE_OFFSET_BITS 64
#include "nxplat_proc.h"     // (shared/plat)
#include "nxplat_time.h"
#include "syshost_nup.h"

#include "syshost_gamedata.h"
#include "nup_index.h"
#include "nup_zstd.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#  include <direct.h>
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

#define NONE 0xFFFFFFFFu
#define SB 0x80u
#define PK 0x40u
#define DR 0x18u
#define FR 0x50u
#define MAX_TOC (1ull << 30)
#define MAX_NODES (1ull << 28)
#define MAX_DEPTH 64u
#define PATH_MAX_LEN 4096u

static void why_set(char *why, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void why_set(char *why, size_t n, const char *fmt, ...) {
    if (!why || !n) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, n, fmt, ap);
    va_end(ap);
}
static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static double now_us(void) { return (double)nxplat_now_ns() / 1e3; }

// ---- SHA-256 (FIPS 180-4), for the TOC check
typedef struct { uint32_t h[8]; uint64_t n; uint8_t b[64]; uint32_t bl; } Sha;
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void sha_block(Sha *s, const uint8_t *p) {
    uint32_t w[64], a[8];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    memcpy(a, s->h, sizeof a);
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = a[7] + (ROR(a[4], 6) ^ ROR(a[4], 11) ^ ROR(a[4], 25)) + ((a[4] & a[5]) ^ (~a[4] & a[6])) + K256[i] + w[i];
        uint32_t t2 = (ROR(a[0], 2) ^ ROR(a[0], 13) ^ ROR(a[0], 22)) + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
        memmove(a + 1, a, 7 * sizeof a[0]);
        a[4] += t1;
        a[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) s->h[i] += a[i];
}
static void sha_init(Sha *s) {
    static const uint32_t h0[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, h0, sizeof h0);
    s->n = 0, s->bl = 0;
}
static void sha_update(Sha *s, const uint8_t *p, size_t n) {
    s->n += n;
    while (n) {
        if (!s->bl && n >= 64) { sha_block(s, p); p += 64, n -= 64; continue; }
        size_t k = 64 - s->bl < n ? 64 - s->bl : n;
        memcpy(s->b + s->bl, p, k);
        s->bl += (uint32_t)k, p += k, n -= k;
        if (s->bl == 64) { sha_block(s, s->b); s->bl = 0; }
    }
}
static void sha_final(Sha *s, uint8_t out[32]) {
    uint64_t bits = s->n * 8;
    uint8_t pad = 0x80, z = 0;
    sha_update(s, &pad, 1);
    while (s->bl != 56) sha_update(s, &z, 1);
    uint8_t L[8];
    for (int i = 0; i < 8; i++) L[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha_update(s, L, 8);
    for (int i = 0; i < 8; i++) out[4 * i] = (uint8_t)(s->h[i] >> 24), out[4 * i + 1] = (uint8_t)(s->h[i] >> 16),
                                out[4 * i + 2] = (uint8_t)(s->h[i] >> 8), out[4 * i + 3] = (uint8_t)s->h[i];
}

// ---- file I/O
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

// ---- the package
typedef struct Nup {
    int fd;
    char *path;
    uint64_t fsize, mtime, blob_off;
    uint8_t *toc;
    uint64_t toc_size;
    uint8_t toc_sha[32], uuid[16];
    uint32_t npk;
    uint64_t ndir, nfile, nslot, pool_size;
    const uint8_t *pk, *dirs, *files, *slots, *pool;
    int base, upd;   // package indices; -1 none
} Nup;

static const uint8_t *dir_rec(const Nup *n, uint32_t d) { return n->dirs + (size_t)d * DR; }
static const uint8_t *file_rec(const Nup *n, uint64_t f) { return n->files + (size_t)f * FR; }
static const uint8_t *pk_rec(const Nup *n, int p) { return n->pk + (size_t)p * PK; }
static const uint8_t *node_name(const Nup *n, uint32_t node, uint32_t *len) {
    const uint8_t *r = node < n->ndir ? dir_rec(n, node) : file_rec(n, node - n->ndir);
    *len = rd32(r + 4);
    return n->pool + rd32(r);
}
static int name_cmp(const uint8_t *a, uint32_t al, const uint8_t *b, uint32_t bl) {
    int c = memcmp(a, b, al < bl ? al : bl);
    return c ? c : (al < bl ? -1 : al > bl);
}
static uint32_t find_child(const Nup *n, uint32_t dir, const uint8_t *name, uint32_t len) {
    if (dir == NONE) return NONE;
    const uint8_t *d = dir_rec(n, dir);
    uint32_t first = rd32(d + 8), lo = 0, hi = rd32(d + 12);
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2, node = rd32(n->slots + 4 * (size_t)(first + mid)), nl;
        const uint8_t *nm = node_name(n, node, &nl);
        int c = name_cmp(nm, nl, name, len);
        if (!c) return node;
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return NONE;
}

static void nup_close(Nup *n) {
    if (!n) return;
    if (n->fd >= 0) close(n->fd);
    free(n->toc);
    free(n->path);
    free(n);
}

static Nup *nup_open(const char *path, char *why, size_t why_size) {
    Nup *n = calloc(1, sizeof *n);
    if (!n) { why_set(why, why_size, "out of memory"); return NULL; }
    n->fd = open(path, O_RDONLY | O_CLOEXEC | O_BINARY);
    n->path = malloc(strlen(path) + 1);
    n->base = n->upd = -1;
    if (n->fd < 0 || !n->path) { why_set(why, why_size, "can't open %s", path); nup_close(n); return NULL; }
    strcpy(n->path, path);
    struct stat st;
    uint8_t sb[SB];
    if (fstat(n->fd, &st) != 0 || xpread(n->fd, sb, SB, 0) != SB) { why_set(why, why_size, "%s: too short for a NUP", path); goto bad; }
    n->fsize = (uint64_t)st.st_size, n->mtime = (uint64_t)st.st_mtime;
    if (memcmp(sb, "NUP", 3)) { why_set(why, why_size, "%s is not a NUP file", path); goto bad; }
    if (sb[3] != 1 || rd16(sb + 4) != SB || rd16(sb + 6) != 1) {   // owner N1: version 1 only
        why_set(why, why_size, "%s: NUP format version %u (header %u) is not supported; only version 1 is", path, sb[3], rd16(sb + 6));
        goto bad;
    }
    uint64_t toc_off = rd64(sb + 8), toc_size = rd64(sb + 0x10), blob = rd64(sb + 0x38), fsz = rd64(sb + 0x40);
    uint32_t npk = rd32(sb + 0x48), flags = rd32(sb + 0x4C);
    if (flags) { why_set(why, why_size, "%s: NUP flags %#x are not version 1", path, flags); goto bad; }
    if (toc_off != SB || toc_size < 0x30 || toc_size > MAX_TOC || blob % 16 || blob < toc_off + toc_size || fsz != n->fsize ||
        npk < 1) {
        why_set(why, why_size, "%s: bad NUP header (TOC %llu+%llu, blob %llu, size %llu of %llu)", path, (unsigned long long)toc_off,
                (unsigned long long)toc_size, (unsigned long long)blob, (unsigned long long)fsz, (unsigned long long)n->fsize);
        goto bad;
    }
    memcpy(n->toc_sha, sb + 0x18, 32);
    memcpy(n->uuid, sb + 0x50, 16);
    n->blob_off = blob, n->toc_size = toc_size;
    n->toc = malloc((size_t)toc_size);
    if (!n->toc || xpread(n->fd, n->toc, toc_size, toc_off) != (int64_t)toc_size) { why_set(why, why_size, "%s: can't read the TOC", path); goto bad; }
    uint8_t dg[32];
    Sha sh;
    sha_init(&sh);
    sha_update(&sh, n->toc, (size_t)toc_size);
    sha_final(&sh, dg);
    if (memcmp(dg, n->toc_sha, 32)) { why_set(why, why_size, "%s: TOC SHA-256 mismatch (damaged file)", path); goto bad; }
    const uint8_t *t = n->toc;
    uint64_t nd = rd64(t + 8), nf = rd64(t + 0x10), po = rd64(t + 0x18), ps = rd64(t + 0x20);
    if (rd32(t) != 0x01434F54u || rd32(t + 4) != npk || nd > MAX_NODES || nf > MAX_NODES || nd + nf > NONE) {
        why_set(why, why_size, "%s: bad TOC header", path);
        goto bad;
    }
    uint64_t pk_off = 0x30, dir_off = pk_off + (uint64_t)PK * npk, file_off = dir_off + DR * nd, slot_off = file_off + FR * nf;
    if (slot_off > toc_size || po > toc_size || ps > toc_size - po) { why_set(why, why_size, "%s: TOC tables out of bounds", path); goto bad; }
    n->npk = npk, n->ndir = nd, n->nfile = nf;
    n->pk = t + pk_off, n->dirs = t + dir_off, n->files = t + file_off, n->slots = t + slot_off, n->pool = t + po, n->pool_size = ps;
    uint64_t slots = 0;
    for (uint64_t i = 0; i < nd; i++) slots += rd32(dir_rec(n, (uint32_t)i) + 12);
    n->nslot = slots;
    if (slots > (toc_size - slot_off) / 4 || (slot_off + 4 * slots > po && po + ps > slot_off)) {
        why_set(why, why_size, "%s: TOC children out of bounds", path);
        goto bad;
    }
    for (uint64_t i = 0; i < nd + nf; i++) {   // names inside the pool
        const uint8_t *r = i < nd ? dir_rec(n, (uint32_t)i) : file_rec(n, i - nd);
        if ((uint64_t)rd32(r) + rd32(r + 4) > ps) { why_set(why, why_size, "%s: a name is outside the string pool", path); goto bad; }
    }
    for (uint64_t i = 0; i < nd; i++) {   // children in range, valid ids, sorted and unique (lookups bisect)
        const uint8_t *d = dir_rec(n, (uint32_t)i);
        uint64_t first = rd32(d + 8), cnt = rd32(d + 12);
        if (first + cnt > slots) { why_set(why, why_size, "%s: a folder's children are out of bounds", path); goto bad; }
        for (uint64_t k = 0; k < cnt; k++) {
            uint32_t id = rd32(n->slots + 4 * (first + k));
            if (id >= nd + nf) { why_set(why, why_size, "%s: bad child id", path); goto bad; }
            if (k) {
                uint32_t al, bl, prev = rd32(n->slots + 4 * (first + k - 1));
                const uint8_t *a = node_name(n, prev, &al), *b = node_name(n, id, &bl);
                if (name_cmp(a, al, b, bl) >= 0) { why_set(why, why_size, "%s: a folder's children are not sorted", path); goto bad; }
            }
        }
    }
    for (uint64_t i = 0; i < nf; i++) {
        const uint8_t *f = file_rec(n, i);
        uint64_t size = rd64(f + 8), eo = rd64(f + 0x10), es = rd64(f + 0x18);
        uint8_t codec = f[0x40], cf = f[0x41];
        if (codec > 1 || cf) {
            why_set(why, why_size, "%s: file codec %u (flags %u) is not supported (NUP version 1: raw and zstd)", path, codec, cf);
            goto bad;
        }
        if (!size) continue;
        if (eo < blob || es > n->fsize - eo || eo > n->fsize || (codec == 0 && es != size) || (codec == 1 && !es)) {
            why_set(why, why_size, "%s: a file extent is out of bounds", path);
            goto bad;
        }
    }
    int bases = 0;
    for (uint32_t p = 0; p < npk; p++) {
        const uint8_t *r = pk_rec(n, (int)p);
        uint8_t kind = r[0x18];
        uint32_t dirs3[3] = {rd32(r + 8), rd32(r + 0xC), rd32(r + 0x10)};
        uint64_t mo = rd64(r + 0x20), ms = rd32(r + 0x28);
        if (kind >= 5) { why_set(why, why_size, "%s: package kind %u is not version 1", path, kind); goto bad; }
        for (int k = 0; k < 3; k++)
            if (dirs3[k] != NONE && dirs3[k] >= nd) { why_set(why, why_size, "%s: package folder out of bounds", path); goto bad; }
        if (mo && (mo > n->fsize || ms > n->fsize - mo)) { why_set(why, why_size, "%s: package meta out of bounds", path); goto bad; }
        if (kind == 0) bases++, n->base = (int)p;
    }
    if (bases != 1) {
        why_set(why, why_size, bases ? "%s: more than one base package" : "%s holds no base game (an update-only NUP needs its base)", path);
        goto bad;
    }
    uint64_t btid = rd64(pk_rec(n, n->base));
    for (uint32_t p = 0; p < npk; p++) {   // owner N3: the newest update of this game is laid over the base
        const uint8_t *r = pk_rec(n, (int)p);
        if (r[0x18] != 1 || (rd64(r) & ~0xFFFull) != (btid & ~0xFFFull)) continue;
        if (n->upd < 0 || rd32(r + 0x14) >= rd32(pk_rec(n, n->upd) + 0x14)) n->upd = (int)p;
    }
    return n;
bad:
    nup_close(n);
    return NULL;
}

// a package's tree: exefs / romfs from the record, data = the root's "data" child
static uint32_t tree_dir(const Nup *n, int p, const char *tree) {
    if (p < 0) return NONE;
    const uint8_t *r = pk_rec(n, p);
    if (!strcmp(tree, "exefs")) return rd32(r + 0xC);
    if (!strcmp(tree, "romfs")) return rd32(r + 0x10);
    uint32_t d = find_child(n, rd32(r + 8), (const uint8_t *)tree, (uint32_t)strlen(tree));
    return d < n->ndir ? d : NONE;
}

// ---- the merged view: the update's tree, then the base's paths the update does not have
typedef int (*WalkFn)(void *u, const char *path, uint64_t size, uint64_t id);
typedef struct {
    const Nup *n;
    WalkFn fn;
    void *u;
    char path[PATH_MAX_LEN];
    uint8_t *seen;   // folders visited in this pass (a malformed TOC can't loop)
    const char *bad;
} Walk;
static bool name_ok(const uint8_t *s, uint32_t len) {
    if (!len || len > 1024 || (len == 1 && s[0] == '.') || (len == 2 && s[0] == '.' && s[1] == '.')) return false;
    for (uint32_t i = 0; i < len; i++)
        if (s[i] == '/' || s[i] == '\\' || !s[i]) return false;
    return true;
}
// dir: this pass's folder; shadow: the update's folder at the same path (NONE: no such folder / the update pass)
static int walk_dir(Walk *w, uint32_t dir, uint32_t shadow, size_t plen, uint32_t depth) {
    const Nup *n = w->n;
    if (depth > MAX_DEPTH) { w->bad = "folders nested too deep"; return -1; }
    if (w->seen[dir >> 3] & (1u << (dir & 7))) { w->bad = "a folder appears twice"; return -1; }
    w->seen[dir >> 3] |= (uint8_t)(1u << (dir & 7));
    const uint8_t *d = dir_rec(n, dir);
    uint32_t first = rd32(d + 8), cnt = rd32(d + 12);
    if (!cnt && plen && shadow == NONE) {   // an empty folder is kept
        w->path[plen] = 0;
        int r = w->fn(w->u, w->path, 0, UINT64_MAX);
        if (r) return r;
    }
    for (uint32_t k = 0; k < cnt; k++) {
        uint32_t node = rd32(n->slots + 4 * (size_t)(first + k)), nl;
        const uint8_t *nm = node_name(n, node, &nl);
        if (!name_ok(nm, nl)) { w->bad = "a file or folder name is not a plain name"; return -1; }
        uint32_t sh = shadow == NONE ? NONE : find_child(n, shadow, nm, nl);
        if (plen + nl + 2 > sizeof w->path) { w->bad = "a path is too long"; return -1; }
        memcpy(w->path + plen, nm, nl);
        if (node < n->ndir) {
            if (sh != NONE && sh >= n->ndir) continue;   // the update has a file there
            w->path[plen + nl] = '/';
            int r = walk_dir(w, node, sh, plen + nl + 1, depth + 1);
            if (r) return r;
        } else {
            if (sh != NONE) continue;   // the update has this path
            w->path[plen + nl] = 0;
            uint64_t f = node - n->ndir;
            int r = w->fn(w->u, w->path, rd64(file_rec(n, f) + 8), f);
            if (r) return r;
        }
    }
    return 0;
}
// 0 ok, -1 bad tree (why), else the callback's value
static int walk_view(const Nup *n, const char *tree, WalkFn fn, void *u, char *why, size_t why_size) {
    Walk *w = calloc(1, sizeof *w);
    uint8_t *seen = calloc((size_t)(n->ndir / 8 + 1), 1);
    int rc = 0;
    if (!w || !seen) { free(w); free(seen); why_set(why, why_size, "out of memory"); return -1; }
    w->n = n, w->fn = fn, w->u = u, w->seen = seen;
    uint32_t ud = tree_dir(n, n->upd, tree), bd = tree_dir(n, n->base, tree);
    if (ud != NONE) rc = walk_dir(w, ud, NONE, 0, 0);
    if (!rc && bd != NONE) {
        memset(seen, 0, (size_t)(n->ndir / 8 + 1));
        rc = walk_dir(w, bd, ud, 0, 0);
    }
    if (rc == -1) why_set(why, why_size, "%s: %s in %s", n->path, w->bad ? w->bad : "bad tree", tree);
    free(seen);
    free(w);
    return rc;
}

// ---- the source
typedef struct {
    NupZs *z;
    int busy;
    uint64_t stamp, decoded0;
} Slot;

// The decoded-file cache (owner item nup-zstd-random-fu1): a zstd file of at most fc_file_max bytes that a read
// would decode from its first byte again keeps the bytes decoded from its start (a prefix, whole pieces of one arena
// made with the source: no allocation on the read path) and later reads inside the prefix copy from there; a read
// past it extends the prefix (from the stream at its end when that is still there, else by decoding from the start
// again, never more than a stream read without the cache would). Least recently used files go first. A file's
// pieces are a chain in fc_next (the free pieces too); per-file state in fc[], indexed by file id. All under mu,
// except copying in and out of pieces: a file is pinned while that happens (never evicted then); bytes below a
// prefix never change while it is held, and only one thread (busy) extends a file at a time.
#define FC_PIECE (64u << 10)
#define FC_NONE UINT32_MAX
typedef struct {
    uint32_t head, tail;    // pieces (FC_NONE: none)
    uint32_t prev, next;    // LRU list of files holding pieces, most recent first (FC_NONE ends it)
    uint32_t pins;          // threads copying in or out now
    uint8_t busy, seen;     // busy: one thread extends it; seen: a stream started this file from its first byte
    uint64_t valid;         // bytes of the prefix (from byte 0)
} FcEnt;

typedef struct NupSrc {
    Nup *n;
    NupIndex *ix;
    char ix_note[480];
    pthread_mutex_t mu;
    pthread_cond_t cv;      // a stream was given back
    pthread_cond_t fcv;     // an extension of a file ended
    Slot *slot;
    uint32_t nslots;
    uint64_t clock;
    // stats (under mu)
    uint64_t z_reads, ring_hits, starts, restores, restore_fail, decoded, raw_reads, raw_bytes;
    // decoded-file cache (fc == NULL: off)
    uint8_t *fc_mem;
    uint32_t *fc_next;
    FcEnt *fc;
    uint32_t fc_pieces, fc_free, fc_nfree, lru_head, lru_tail;
    uint64_t fc_file_max;
    uint64_t fc_hits, fc_misses, fc_fills, fc_extends, fc_fill_bytes, fc_evictions, fc_evicted_bytes, fc_nofit, fc_waits, fc_fail;
    uint64_t fc_files, fc_bytes, fc_peak;
} NupSrc;

static int64_t src_pread(void *u, void *dst, uint64_t n, uint64_t off) { return xpread(((NupSrc *)u)->n->fd, dst, n, off); }

static int reposition(NupSrc *s, NupZs *z, uint64_t id, const uint8_t *f, uint64_t off, uint32_t *what) {
    NupzsCheckpoint cp;
    uint64_t doff;
    uint64_t size = rd64(f + 8), eo = rd64(f + 0x10), es = rd64(f + 0x18);
    if (s->ix && nupidx_find(s->ix, (uint32_t)id, off, &cp, &doff)) {
        if (nupzs_restore(z, src_pread, s, eo, es, size, id, &cp, nupidx_pread, s->ix, doff) == 0) { *what |= 2; return 0; }
        *what |= 4;   // (a damaged checkpoint: from the start instead)
    }
    *what |= 1;
    return nupzs_start(z, src_pread, s, eo, es, size, id, NULL, 0);
}

// Under mu: the best free stream of file id for a read at off without taking it. 2: the bytes are in its window or
// right after it; 1: further ahead; 0: none of this file is free (a read would restart a stream).
static int slot_peek(const NupSrc *s, uint64_t id, uint64_t off) {
    int cls = 0;
    for (uint32_t i = 0; i < s->nslots; i++) {
        const Slot *sl = &s->slot[i];
        if (sl->busy || !sl->z || nupzs_key(sl->z) != id) continue;
        uint64_t lo = nupzs_lo(sl->z), pos = nupzs_pos(sl->z);
        if (off >= lo && off <= pos) return 2;
        if (off > pos) cls = 1;
    }
    return cls;
}

// Under mu: takes a stream for a read of file id at off, waiting for one to be free. *cls as slot_peek; 0 = the
// least recently used free stream (an unmade one first), to be restarted.
static Slot *slot_take(NupSrc *s, uint64_t id, uint64_t off, int *cls_out) {
    int best = -1, cls = -1;
    for (;;) {
        for (uint32_t i = 0; i < s->nslots; i++) {
            Slot *sl = &s->slot[i];
            if (sl->busy || !sl->z || nupzs_key(sl->z) != id) continue;
            uint64_t lo = nupzs_lo(sl->z), pos = nupzs_pos(sl->z);
            if (off >= lo && off <= pos) { best = (int)i, cls = 2; break; }   // in its window or right after it
            if (off > pos && (cls < 1 || pos > nupzs_pos(s->slot[best].z))) best = (int)i, cls = 1;
        }
        if (best < 0)
            for (uint32_t i = 0; i < s->nslots; i++)   // least recently used free stream (an unmade one first)
                if (!s->slot[i].busy && (best < 0 || !s->slot[i].z || (s->slot[best].z && s->slot[i].stamp < s->slot[best].stamp)))
                    best = (int)i, cls = 0;
        if (best >= 0) break;
        pthread_cond_wait(&s->cv, &s->mu);
    }
    Slot *sl = &s->slot[best];
    sl->busy = 1, sl->stamp = ++s->clock;
    *cls_out = cls;
    return sl;
}

// Outside mu: n bytes at off of file id through stream z (cls from slot_take). *what gets bit 0 started from the
// file's first byte, 1 restored at a checkpoint, 2 a damaged checkpoint. Bytes read, -1 error (the stream is
// then dropped: never reused half-way).
static int64_t stream_read(NupSrc *s, NupZs *z, int cls, uint64_t id, const uint8_t *f, uint8_t *dst, uint64_t n,
                           uint64_t off, uint32_t *what) {
    bool ok = true;
    if (cls == 0) ok = reposition(s, z, id, f, off, what) == 0;
    else if (cls == 1 && s->ix) {   // far ahead: a checkpoint past the stream saves decoding
        NupzsCheckpoint cp;
        uint64_t doff;
        if (nupidx_find(s->ix, (uint32_t)id, off, &cp, &doff) && cp.pos > nupzs_pos(z)) ok = reposition(s, z, id, f, off, what) == 0;
    }
    uint64_t done = 0;
    for (int tries = 0; ok && done < n;) {
        int64_t r = nupzs_read(z, dst + done, n - done, off + done);
        if (r == NUPZS_E_BACK && tries++ < 1) { ok = reposition(s, z, id, f, off + done, what) == 0; continue; }
        if (r <= 0) { ok = false; break; }
        done += (uint64_t)r;
    }
    if (ok) return (int64_t)done;
    nupzs_start(z, src_pread, s, 0, 0, 0, UINT64_MAX, NULL, 0);
    return -1;
}

// Gives the stream back and counts the read (one stream read or one fill).
static void slot_give(NupSrc *s, Slot *sl, uint64_t id, uint64_t decoded, uint32_t what, int cls, bool counted) {
    pthread_mutex_lock(&s->mu);
    if (counted) {
        s->decoded += decoded;
        s->z_reads++;
        if (!what && cls == 2) s->ring_hits++;
        if (what & 1) s->starts++;
        if (what & 2) s->restores++;
        if (what & 4) s->restore_fail++;
        if ((what & 1) && s->fc) s->fc[id].seen = 1;
    }
    sl->busy = 0;
    pthread_cond_signal(&s->cv);
    pthread_mutex_unlock(&s->mu);
}

static int64_t zread_stream(NupSrc *s, uint64_t id, const uint8_t *f, uint8_t *dst, uint64_t n, uint64_t off) {
    int cls;
    pthread_mutex_lock(&s->mu);
    Slot *sl = slot_take(s, id, off, &cls);
    pthread_mutex_unlock(&s->mu);
    if (!sl->z) sl->z = nupzs_new();   // (once per slot)
    int64_t rc = -1;
    uint32_t what = 0;
    uint64_t d0 = 0;
    if (sl->z) {
        d0 = nupzs_decoded(sl->z);
        rc = stream_read(s, sl->z, cls, id, f, dst, n, off, &what);
        d0 = nupzs_decoded(sl->z) - d0;
    }
    slot_give(s, sl, id, d0, what, cls, sl->z != NULL);
    if (rc < 0) errno = EIO;
    return rc;
}

// -- decoded-file cache pieces (all under mu)
static void lru_unlink(NupSrc *s, uint32_t id) {
    FcEnt *e = &s->fc[id];
    if (e->prev != FC_NONE) s->fc[e->prev].next = e->next; else s->lru_head = e->next;
    if (e->next != FC_NONE) s->fc[e->next].prev = e->prev; else s->lru_tail = e->prev;
    e->prev = e->next = FC_NONE;
}
static void lru_front(NupSrc *s, uint32_t id) {
    FcEnt *e = &s->fc[id];
    e->prev = FC_NONE, e->next = s->lru_head;
    if (s->lru_head != FC_NONE) s->fc[s->lru_head].prev = id; else s->lru_tail = id;
    s->lru_head = id;
}
static void lru_touch(NupSrc *s, uint32_t id) {
    if (s->lru_head == id) return;
    if (s->fc[id].prev != FC_NONE || s->lru_tail == id) lru_unlink(s, id);
    lru_front(s, id);
}
static void pieces_free(NupSrc *s, uint32_t p) {   // a chain from p back to the free list
    while (p != FC_NONE) {
        uint32_t nx = s->fc_next[p];
        s->fc_next[p] = s->fc_free, s->fc_free = p, s->fc_nfree++;
        p = nx;
    }
}
static void fc_evict(NupSrc *s, uint32_t id) {
    FcEnt *e = &s->fc[id];
    lru_unlink(s, id);
    pieces_free(s, e->head);
    s->fc_files--, s->fc_bytes -= e->valid, s->fc_evictions++, s->fc_evicted_bytes += e->valid;
    e->head = e->tail = FC_NONE, e->valid = 0;
}
// k more pieces at the end of file id's chain (pinned and busy: never evicted here), evicting least recently used
// files that nobody pins. Returns the first new piece; FC_NONE: they don't fit (the chain is unchanged).
static uint32_t fc_grow(NupSrc *s, uint32_t id, uint32_t k) {
    for (uint32_t v = s->lru_tail; s->fc_nfree < k && v != FC_NONE;) {
        uint32_t pv = s->fc[v].prev;
        if (!s->fc[v].pins && !s->fc[v].busy) fc_evict(s, v);
        v = pv;
    }
    if (s->fc_nfree < k || !k) return FC_NONE;
    FcEnt *e = &s->fc[id];
    uint32_t first = s->fc_free, p = FC_NONE;
    for (uint32_t i = 0; i < k; i++) p = s->fc_free, s->fc_free = s->fc_next[p];
    s->fc_next[p] = FC_NONE;
    s->fc_nfree -= k;
    if (e->tail == FC_NONE) e->head = first; else s->fc_next[e->tail] = first;
    e->tail = p;
    return first;
}
// Outside mu: n bytes at off out of a file's pieces (the file pinned, off + n inside its prefix).
static void fc_copy_out(const NupSrc *s, uint32_t head, uint8_t *dst, uint64_t n, uint64_t off) {
    uint32_t p = head;
    for (uint64_t k = off / FC_PIECE; k; k--) p = s->fc_next[p];
    for (uint64_t in = off % FC_PIECE; n; in = 0, p = s->fc_next[p]) {
        uint64_t c = FC_PIECE - in < n ? FC_PIECE - in : n;
        memcpy(dst, s->fc_mem + (size_t)p * FC_PIECE + in, (size_t)c);
        dst += c, n -= c;
    }
}
// Outside mu: decodes [from, to) of file id into its pieces from piece p on (from is a piece boundary), with one
// stream: the one at `from` when it is still there, else one started again. 0 ok, -1 error.
static int fc_extend(NupSrc *s, uint64_t id, const uint8_t *f, uint32_t p, uint64_t from, uint64_t to) {
    int cls;
    pthread_mutex_lock(&s->mu);
    Slot *sl = slot_take(s, id, from, &cls);
    pthread_mutex_unlock(&s->mu);
    if (!sl->z) sl->z = nupzs_new();
    int rc = sl->z ? 0 : -1;
    uint32_t what = 0;
    uint64_t d0 = sl->z ? nupzs_decoded(sl->z) : 0;
    for (uint64_t off = from; !rc && off < to; off += FC_PIECE, p = s->fc_next[p]) {
        uint64_t c = to - off < FC_PIECE ? to - off : FC_PIECE;
        if (stream_read(s, sl->z, off == from ? cls : 2, id, f, s->fc_mem + (size_t)p * FC_PIECE, c, off, &what) != (int64_t)c) rc = -1;
    }
    uint64_t d = sl->z ? nupzs_decoded(sl->z) - d0 : 0;
    slot_give(s, sl, id, d, what, cls, sl->z != NULL);
    return rc;
}

static int64_t zread(NupSrc *s, uint64_t id, const uint8_t *f, uint8_t *dst, uint64_t n, uint64_t off) {
    uint64_t size = rd64(f + 8);
    if (!s->fc || size > s->fc_file_max) return zread_stream(s, id, f, dst, n, off);
    FcEnt *e = &s->fc[id];
    pthread_mutex_lock(&s->mu);
    for (;;) {
        if (e->valid >= off + n) {   // in the prefix: a hit
            s->fc_hits++;
            lru_touch(s, (uint32_t)id);
            e->pins++;   // (taken before mu is let go: a pinned file is never evicted)
            uint32_t head = e->head;
            pthread_mutex_unlock(&s->mu);
            fc_copy_out(s, head, dst, n, off);
            pthread_mutex_lock(&s->mu);
            e->pins--;
            pthread_mutex_unlock(&s->mu);
            return (int64_t)n;
        }
        if (!e->busy) break;
        s->fc_waits++;
        pthread_cond_wait(&s->fcv, &s->mu);
    }
    s->fc_misses++;
    // A file joins the cache only when this read would start a stream from its first byte (no stream of it is free
    // at or before off) and it is a repeat (started before) or a read inside the file: a first read at byte 0 (a
    // whole-file load) stays a stream read and does not push other files out. A file already held is extended.
    bool join = e->valid || (slot_peek(s, id, off) == 0 && (e->seen || off > 0));
    uint64_t from = e->valid, to = off + n;
    to = to - 1 + FC_PIECE - (to - 1) % FC_PIECE;   // whole pieces
    if (to > size) to = size;
    uint32_t p = FC_NONE;
    if (join) {
        e->pins++, e->busy = 1;
        p = fc_grow(s, (uint32_t)id, (uint32_t)((to - from + FC_PIECE - 1) / FC_PIECE));
        if (p == FC_NONE) e->pins--, e->busy = 0, s->fc_nofit++, join = false;
        else if (!from) lru_front(s, (uint32_t)id), s->fc_files++;
        else lru_touch(s, (uint32_t)id);
    }
    pthread_mutex_unlock(&s->mu);
    if (!join) return zread_stream(s, id, f, dst, n, off);
    int rc = fc_extend(s, id, f, p, from, to);
    pthread_mutex_lock(&s->mu);
    if (rc) {   // the new pieces go back; the prefix (if any) stays
        uint32_t t = e->head;
        if (from) { for (uint64_t k = from / FC_PIECE - 1; k; k--) t = s->fc_next[t]; pieces_free(s, s->fc_next[t]), s->fc_next[t] = FC_NONE, e->tail = t; }
        else lru_unlink(s, (uint32_t)id), pieces_free(s, e->head), e->head = e->tail = FC_NONE, s->fc_files--;
        s->fc_fail++;
    } else {
        e->valid = to;
        if (from) s->fc_extends++; else s->fc_fills++;
        s->fc_fill_bytes += to - from, s->fc_bytes += to - from;
        if (s->fc_bytes > s->fc_peak) s->fc_peak = s->fc_bytes;
    }
    e->busy = 0;
    pthread_cond_broadcast(&s->fcv);
    uint32_t head = e->head;
    pthread_mutex_unlock(&s->mu);
    if (!rc) fc_copy_out(s, head, dst, n, off);
    pthread_mutex_lock(&s->mu);
    e->pins--;
    pthread_mutex_unlock(&s->mu);
    if (rc) { errno = EIO; return -1; }
    return (int64_t)n;
}

static int64_t nup_read(void *ctx, uint64_t id, void *dst, uint64_t n, uint64_t off) {
    NupSrc *s = ctx;
    if (id >= s->n->nfile) { errno = EINVAL; return -1; }
    const uint8_t *f = file_rec(s->n, id);
    uint64_t size = rd64(f + 8);
    if (off >= size || !n) return 0;
    if (n > size - off) n = size - off;
    if (f[0x40] == 1) return zread(s, id, f, dst, n, off);
    int64_t r = xpread(s->n->fd, dst, n, rd64(f + 0x10) + off);
    pthread_mutex_lock(&s->mu);
    s->raw_reads++, s->raw_bytes += r > 0 ? (uint64_t)r : 0;
    pthread_mutex_unlock(&s->mu);
    return r;
}
typedef struct { WalkFn fn; void *u; } Fwd;
static int fwd(void *u, const char *path, uint64_t size, uint64_t id) {
    Fwd *f = u;
    if (id == UINT64_MAX) return f->fn(f->u, path, 0, 0) ? 1 : 0;   // an empty folder ("path/")
    return f->fn(f->u, path, size, id) ? 1 : 0;
}
static int nup_walk(void *ctx, int (*fn)(void *u, const char *path, uint64_t size, uint64_t id), void *u) {
    NupSrc *s = ctx;
    Fwd f = {fn, u};
    return walk_view(s->n, "romfs", fwd, &f, NULL, 0) == 0 ? 0 : -1;
}
static uint64_t nup_gen(void *ctx) {
    NupSrc *s = ctx;
    return rd64(s->n->toc_sha) ^ s->n->fsize ^ (s->n->mtime << 20);
}
static void nup_describe(void *ctx, char *buf, size_t n) {
    NupSrc *s = ctx;
    const uint8_t *b = pk_rec(s->n, s->n->base);
    char upd[48] = "", fc[96] = "no decoded-file cache";
    if (s->n->upd >= 0) snprintf(upd, sizeof upd, " + update v%u", rd32(pk_rec(s->n, s->n->upd) + 0x14));
    if (s->fc) snprintf(fc, sizeof fc, "decoded-file cache %llu MiB, files up to %llu KiB",
                        (unsigned long long)(((uint64_t)s->fc_pieces * FC_PIECE) >> 20), (unsigned long long)(s->fc_file_max >> 10));
    snprintf(buf, n, "nup %s (%016llx v%u%s; %u streams; %s; %s)", s->n->path, (unsigned long long)rd64(b), rd32(b + 0x14), upd,
             s->nslots, s->ix_note, fc);
}
static void nup_stats(void *ctx, SyshostRomfsStats *st) {
    NupSrc *s = ctx;
    if (st->size < offsetof(SyshostRomfsStats, cache_fill_bytes) + sizeof st->cache_fill_bytes) return;
    pthread_mutex_lock(&s->mu);
    uint64_t ring = 0;
    for (uint32_t i = 0; i < s->nslots; i++) ring = s->slot[i].z && nupzs_ring_bytes(s->slot[i].z) > ring ? nupzs_ring_bytes(s->slot[i].z) : ring;
    st->cache_blocks = s->nslots;          // decoding streams
    st->cache_block_bytes = ring;          // the largest stream window
    st->cache_hits = s->ring_hits + s->fc_hits;   // zstd reads served without a restart: a stream in place or the decoded-file cache
    st->cache_misses = s->starts + s->restores;   // stream (re)starts: from a file's start or a checkpoint
    st->cache_bypass_bytes = s->raw_bytes; // raw files: read in place
    st->cache_fill_bytes = s->decoded;     // bytes decoded
    pthread_mutex_unlock(&s->mu);
}
static void src_free(NupSrc *s) {
    if (!s) return;
    for (uint32_t i = 0; i < s->nslots; i++) nupzs_free(s->slot[i].z);
    free(s->slot);
    free(s->fc_mem);
    free(s->fc_next);
    free(s->fc);
    nupidx_close(s->ix);
    nup_close(s->n);
    pthread_mutex_destroy(&s->mu);
    pthread_cond_destroy(&s->cv);
    pthread_cond_destroy(&s->fcv);
    free(s);
}
static void nup_src_close(void *ctx) { src_free(ctx); }

// The decoded-file cache: everything it will use, made now (the read path never allocates). A failed allocation
// leaves the cache off (the source still works; describe then says "no decoded-file cache").
static void fc_init(NupSrc *s, uint32_t cache_mb, uint32_t file_max_mb) {
    if (cache_mb == SYSHOST_NUP_CACHE_OFF) return;
    if (!cache_mb) cache_mb = SYSHOST_NUP_CACHE_MB_DEFAULT;
    if (cache_mb > SYSHOST_NUP_CACHE_MB_MAX) cache_mb = SYSHOST_NUP_CACHE_MB_MAX;
    uint64_t pieces = ((uint64_t)cache_mb << 20) / FC_PIECE;
    if (!pieces || s->n->nfile >= FC_NONE) return;
    uint64_t fmax = file_max_mb ? (uint64_t)file_max_mb << 20 : (uint64_t)SYSHOST_NUP_CACHE_FILE_MAX_MB << 20;
    if (fmax > (pieces * FC_PIECE) / 4) fmax = (pieces * FC_PIECE) / 4;   // (a quarter at most: one file never empties it)
    s->fc_mem = malloc((size_t)(pieces * FC_PIECE));
    s->fc_next = malloc((size_t)pieces * sizeof *s->fc_next);
    s->fc = malloc((size_t)(s->n->nfile ? s->n->nfile : 1) * sizeof *s->fc);
    if (!s->fc_mem || !s->fc_next || !s->fc) {
        free(s->fc_mem), free(s->fc_next), free(s->fc);
        s->fc_mem = NULL, s->fc_next = NULL, s->fc = NULL;
        return;
    }
    for (uint64_t i = 0; i < pieces; i++) s->fc_next[i] = i + 1 < pieces ? (uint32_t)(i + 1) : FC_NONE;
    for (uint64_t i = 0; i < s->n->nfile; i++) s->fc[i] = (FcEnt){FC_NONE, FC_NONE, FC_NONE, FC_NONE, 0, 0, 0, 0};
    s->fc_pieces = s->fc_nfree = (uint32_t)pieces, s->fc_free = 0;
    s->lru_head = s->lru_tail = FC_NONE;
    s->fc_file_max = fmax;
}

static NupSrc *src_new(Nup *n, uint32_t streams) {
    NupSrc *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->n = n;
    s->nslots = streams ? (streams > 64 ? 64 : streams) : SYSHOST_NUP_STREAMS_DEFAULT;
    s->slot = calloc(s->nslots, sizeof *s->slot);
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);
    pthread_cond_init(&s->fcv, NULL);
    snprintf(s->ix_note, sizeof s->ix_note, "no seek index");
    if (!s->slot) { s->n = NULL; src_free(s); return NULL; }
    return s;
}

int syshost_nup_index_path(const char *path, const char *data_root, char *out, size_t out_size) {
    if (!path || !out) return -1;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    int k = data_root && data_root[0] ? snprintf(out, out_size, "%s/.gamedata-index/nup-%s.nxidx", data_root, base)
                                      : snprintf(out, out_size, "%s.nxidx", path);
    return k < 0 || k >= (int)out_size ? -1 : 0;
}

SyshostRomfsSource *syshost_nup_source_open(const char *path, const SyshostNupSourceOpen *o, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!path || (o && o->size < offsetof(SyshostNupSourceOpen, cache_file_max_mb) + sizeof o->cache_file_max_mb)) {
        why_set(why, why_size, "bad arguments");
        return NULL;
    }
    SyshostNupSourceOpen d = {sizeof d, 0, 0, 0, NULL};
    if (!o) o = &d;
    Nup *n = nup_open(path, why, why_size);
    if (!n) return NULL;
    NupSrc *s = src_new(n, o->streams);
    SyshostRomfsSource *src = calloc(1, sizeof *src);
    if (!s || !src) { free(src); if (s) src_free(s); else nup_close(n); why_set(why, why_size, "out of memory"); return NULL; }
    fc_init(s, o->cache_mb, o->cache_file_max_mb);
    char ip[2304], iwhy[400];
    const char *ipath = o->index;
    if (!ipath && syshost_nup_index_path(path, NULL, ip, sizeof ip) == 0) {
        struct stat st;
        ipath = stat(ip, &st) == 0 ? ip : NULL;
    }
    if (ipath && ipath[0]) {
        s->ix = nupidx_open(ipath, n->fsize, n->toc_sha, iwhy, sizeof iwhy);
        if (s->ix) snprintf(s->ix_note, sizeof s->ix_note, "seek index %llu checkpoints every %u MiB",
                            (unsigned long long)nupidx_checkpoints(s->ix), nupidx_interval_mb(s->ix));
        else snprintf(s->ix_note, sizeof s->ix_note, "%s, not used", iwhy);
    }
    src->size = sizeof *src;
    src->ctx = s;
    src->walk = nup_walk;
    src->read = nup_read;
    src->generation = nup_gen;
    src->describe = nup_describe;
    src->close = nup_src_close;
    src->stats = nup_stats;
    return src;
}
SyshostRomfsSource *syshost_nup_source(const char *path, const char *index, uint32_t streams, char *why, size_t why_size) {
    SyshostNupSourceOpen o = {sizeof o, streams, 0, 0, index};
    return syshost_nup_source_open(path, &o, why, why_size);
}

int syshost_nup_source_stats(const SyshostRomfsSource *src, SyshostNupStats *st) {
    if (!src || !st || src->close != nup_src_close || !src->ctx || st->size < sizeof *st) return -1;
    NupSrc *s = src->ctx;
    pthread_mutex_lock(&s->mu);
    *st = (SyshostNupStats){
        .size = sizeof *st, .streams = s->nslots,
        .zstd_reads = s->z_reads, .ring_hits = s->ring_hits, .starts = s->starts, .restores = s->restores,
        .restore_fail = s->restore_fail, .decoded_bytes = s->decoded, .raw_reads = s->raw_reads, .raw_bytes = s->raw_bytes,
        .cache_bytes_max = (uint64_t)s->fc_pieces * FC_PIECE, .cache_file_max = s->fc_file_max,
        .cache_files = s->fc_files, .cache_bytes = s->fc_bytes, .cache_peak_bytes = s->fc_peak,
        .cache_hits = s->fc_hits, .cache_misses = s->fc_misses, .cache_fills = s->fc_fills, .cache_extends = s->fc_extends, .cache_fill_bytes = s->fc_fill_bytes,
        .cache_evictions = s->fc_evictions, .cache_evicted_bytes = s->fc_evicted_bytes, .cache_nofit = s->fc_nofit,
        .cache_waits = s->fc_waits, .cache_fill_fail = s->fc_fail};
    pthread_mutex_unlock(&s->mu);
    return 0;
}

// ---- info
typedef struct { const Nup *n; SyshostNupInfo *in; } InfoW;
static int info_fn(void *u, const char *path, uint64_t size, uint64_t id) {
    (void)path;
    InfoW *w = u;
    if (id == UINT64_MAX) return 0;
    const uint8_t *f = file_rec(w->n, id);
    w->in->files++;
    if (f[0x40] == 1) {
        w->in->zstd_files++, w->in->zstd_bytes += size, w->in->zstd_stored += rd64(f + 0x18);
        for (int k = 0; k < 3; k++) if (size > (4ull << (2 * k)) << 20) w->in->zstd_over[k]++;
        if (size > w->in->zstd_max) w->in->zstd_max = size;
    } else {
        w->in->raw_files++, w->in->raw_bytes += size;
    }
    return 0;
}
static void meta_text(const Nup *n, int p, uint16_t type, char *out, size_t out_n) {
    out[0] = 0;
    const uint8_t *r = pk_rec(n, p);
    uint64_t mo = rd64(r + 0x20), ms = rd32(r + 0x28);
    if (!mo || !ms || ms > (1u << 24)) return;
    uint8_t *m = malloc((size_t)ms);
    if (!m) return;
    if (xpread(n->fd, m, ms, mo) == (int64_t)ms)
        for (uint64_t at = 0; at + 8 <= ms;) {
            uint16_t ty = rd16(m + at);
            uint32_t sz = rd32(m + at + 4);
            if (sz > ms - at - 8) break;
            if (ty == type) {
                size_t k = sz < out_n - 1 ? sz : out_n - 1;
                memcpy(out, m + at + 8, k);
                out[k] = 0;
                break;
            }
            at += 8 + (uint64_t)sz;
        }
    free(m);
}
int syshost_nup_info(const char *path, SyshostNupInfo *info, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!path || !info || info->size < sizeof *info) { why_set(why, why_size, "bad arguments"); return -1; }
    Nup *n = nup_open(path, why, why_size);
    if (!n) return -1;
    uint32_t sz = info->size;
    memset(info, 0, sizeof *info);
    info->size = sz;
    info->packages = n->npk;
    const uint8_t *b = pk_rec(n, n->base);
    info->title_id = rd64(b), info->base_version = rd32(b + 0x14);
    if (n->upd >= 0) info->update_version = rd32(pk_rec(n, n->upd) + 0x14);
    for (uint32_t p = 0; p < n->npk; p++) {
        uint8_t k = pk_rec(n, (int)p)[0x18];
        info->updates += k == 1, info->addons += k == 2;
    }
    memcpy(info->uuid, n->uuid, 16);
    meta_text(n, n->base, 5, info->name, sizeof info->name);
    meta_text(n, n->base, 4, info->display_version, sizeof info->display_version);
    InfoW w = {n, info};
    int rc = walk_view(n, "romfs", info_fn, &w, why, why_size);
    nup_close(n);
    return rc ? -1 : 0;
}

// ---- extract (exefs for the loader and the code phase, owner N4)
static int mkdirs(char *p) {   // mkdir -p of p's folders and p
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
#ifdef _WIN32
            _mkdir(p);
#else
            mkdir(p, 0755);
#endif
            *s = '/';
        }
#ifdef _WIN32
    _mkdir(p);
#else
    mkdir(p, 0755);
#endif
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : -1;
}
typedef struct { NupSrc *s; const char *dest; uint8_t *buf; char *why; size_t why_size; uint64_t files; } ExW;
#define EX_BUF (4u << 20)
static int ex_fn(void *u, const char *path, uint64_t size, uint64_t id) {
    ExW *w = u;
    char p[PATH_MAX_LEN + 2304], tmp[PATH_MAX_LEN + 2320];
    snprintf(p, sizeof p, "%s/%s", w->dest, path);
    if (id == UINT64_MAX) { if (mkdirs(p)) { why_set(w->why, w->why_size, "can't create %s", p); return 1; } return 0; }
    char *sl = strrchr(p, '/');
    *sl = 0;
    if (mkdirs(p)) { why_set(w->why, w->why_size, "can't create %s", p); return 1; }
    *sl = '/';
    snprintf(tmp, sizeof tmp, "%s.part", p);
    FILE *o = fopen(tmp, "wb");
    if (!o) { why_set(w->why, w->why_size, "can't write %s", tmp); return 1; }
    for (uint64_t off = 0; off < size;) {
        uint64_t k = size - off < EX_BUF ? size - off : EX_BUF;
        if (nup_read(w->s, id, w->buf, k, off) != (int64_t)k || fwrite(w->buf, 1, (size_t)k, o) != k) {
            fclose(o);
            remove(tmp);
            why_set(w->why, w->why_size, "can't copy %s", path);
            return 1;
        }
        off += k;
    }
    if (fclose(o) != 0 || rename(tmp, p) != 0) { remove(tmp); why_set(w->why, w->why_size, "can't write %s", p); return 1; }
    w->files++;
    return 0;
}
int syshost_nup_extract(const char *path, const char *tree, const char *dest, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!path || !tree || !dest || (strcmp(tree, "exefs") && strcmp(tree, "romfs") && strcmp(tree, "data"))) {
        why_set(why, why_size, "bad arguments");
        return -1;
    }
    Nup *n = nup_open(path, why, why_size);
    if (!n) return -1;
    NupSrc *s = src_new(n, 1);
    uint8_t *buf = malloc(EX_BUF);
    char d[2304];
    snprintf(d, sizeof d, "%s", dest);
    int rc = -1;
    if (!s || !buf) why_set(why, why_size, "out of memory");
    else if (tree_dir(n, n->base, tree) == NONE && tree_dir(n, n->upd, tree) == NONE) why_set(why, why_size, "%s has no %s", path, tree);
    else if (mkdirs(d)) why_set(why, why_size, "can't create %s", dest);
    else {
        ExW w = {s, dest, buf, why, why_size, 0};
        rc = walk_view(n, tree, ex_fn, &w, why, why_size) ? -1 : 0;
    }
    free(buf);
    if (s) src_free(s); else nup_close(n);
    return rc;
}

// ---- our seek index (owner N2): checkpoints every interval of output in the zstd romfs files over the interval
typedef struct { uint64_t *ids; size_t n, cap; uint64_t interval; const Nup *nup; } Ids;
static int ids_fn(void *u, const char *path, uint64_t size, uint64_t id) {
    (void)path;
    Ids *w = u;
    if (id == UINT64_MAX || size <= w->interval || file_rec(w->nup, id)[0x40] != 1) return 0;
    if (w->n == w->cap) {
        size_t nc = w->cap ? w->cap * 2 : 256;
        uint64_t *p = realloc(w->ids, nc * sizeof *p);
        if (!p) return 1;
        w->ids = p, w->cap = nc;
    }
    w->ids[w->n++] = id;
    return 0;
}
static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
int syshost_nup_index_write(const char *path, const char *out, uint32_t interval_mb, SyshostNupIndexStats *stats,
                            char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!path || !interval_mb || interval_mb > 4096 || (stats && stats->size < sizeof *stats)) {
        why_set(why, why_size, "bad arguments");
        return -1;
    }
    double t0 = now_us();
    char op[2304], tmp[2320];
    if (!out) { if (syshost_nup_index_path(path, NULL, op, sizeof op)) { why_set(why, why_size, "path too long"); return -1; } out = op; }
    snprintf(tmp, sizeof tmp, "%s.tmp.%ld", out, (long)nxplat_pid());   // (two writers never share a temporary file)
    {   // the index folder (M3's .gamedata-index) is made when missing
        char d[2304];
        snprintf(d, sizeof d, "%s", out);
        char *sl = strrchr(d, '/');
        if (sl && sl != d) { *sl = 0; struct stat dst; if (stat(d, &dst) != 0) mkdirs(d); }
    }
    Nup *n = nup_open(path, why, why_size);
    if (!n) return -1;
    NupSrc *s = src_new(n, 1);
    NupZs *z = nupzs_new();
    uint8_t *ent = malloc(nupzs_entropy_size());
    Ids ids = {NULL, 0, 0, (uint64_t)interval_mb << 20, n};
    NupIndexW *w = NULL;
    int rc = -1;
    SyshostNupIndexStats st = {sizeof st, 0, 0, 0, 0, 0, 0, 0};
    if (!s || !z || !ent) { why_set(why, why_size, "out of memory"); goto done; }
    if (walk_view(n, "romfs", ids_fn, &ids, why, why_size)) { if (!why || !why[0]) why_set(why, why_size, "out of memory"); goto done; }
    qsort(ids.ids, ids.n, sizeof *ids.ids, cmp_u64);
    w = nupidx_w_begin(tmp, why, why_size);
    if (!w) goto done;
    for (size_t i = 0; i < ids.n; i++) {
        if (i && ids.ids[i] == ids.ids[i - 1]) continue;
        const uint8_t *f = file_rec(n, ids.ids[i]);
        uint64_t size = rd64(f + 8);
        char zw[200];
        if (nupzs_start(z, src_pread, s, rd64(f + 0x10), rd64(f + 0x18), size, ids.ids[i], zw, sizeof zw)) {
            why_set(why, why_size, "%s: file %llu: %s", path, (unsigned long long)ids.ids[i], zw);
            goto done;
        }
        uint64_t next = ids.interval, made = 0;
        for (;;) {
            int64_t r = nupzs_step(z);
            if (r < 0) { why_set(why, why_size, "%s: file %llu does not decode", path, (unsigned long long)ids.ids[i]); goto done; }
            if (!r) break;
            st.decoded_bytes += (uint64_t)r;
            if (nupzs_pos(z) >= next && nupzs_pos(z) < size) {
                NupzsCheckpoint cp;
                const uint8_t *a, *b;
                size_t an, bn;
                if (nupzs_checkpoint(z, NUPZS_WINDOW_MAX, &cp, ent, &a, &an, &b, &bn) == 0) {
                    if (nupidx_w_add(w, (uint32_t)ids.ids[i], &cp, ent, a, an, b, bn)) { why_set(why, why_size, "write failed"); goto done; }
                    made++, st.checkpoints++;
                    if (cp.hist_len > st.window_max) st.window_max = cp.hist_len;
                    while (next <= nupzs_pos(z)) next += ids.interval;
                }
            }
        }
        if (nupzs_pos(z) != size) { why_set(why, why_size, "%s: file %llu is short", path, (unsigned long long)ids.ids[i]); goto done; }
        st.files += made > 0;
    }
    rc = nupidx_w_end(w, out, n->fsize, n->toc_sha, interval_mb, &st.index_bytes, why, why_size);
    w = NULL;
done:
    if (w) nupidx_w_abort(w);
    free(ids.ids);
    free(ent);
    nupzs_free(z);
    if (s) src_free(s); else nup_close(n);
    st.us = (uint64_t)(now_us() - t0);
    if (stats) *stats = st;
    return rc;
}

int syshost_nup_sniff(const char *path) {
    if (!path) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t b[4];
    int ok = fread(b, 1, 4, f) == 4 && !memcmp(b, "NUP\x01", 4);
    fclose(f);
    return ok;
}
