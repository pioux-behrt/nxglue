// sys-host: game-data sources (include/syshost_gamedata.h, CONTRACTS 4.15): a plain RomFS image file reader, the
// image source (table parser + block cache) and the choice of the base source for a game folder. File reads only.
// SPDX-License-Identifier: MIT
//
// The image source reads the RomFS header and the directory / file entry tables of an image (the layout romfs.c
// writes: a 0x50-byte header of ten u64, header size first; entries of u32 parent, sibling, child, first file, hash,
// name length + name for folders; u32 parent, sibling, u64 data offset, u64 size, u32 hash, name length + name for
// files; 0xFFFFFFFF = none) and walks it from the root folder. Every entry must lie inside its table, every file's
// data inside the image; a folder or file reached twice (a loop) refuses the image. The hash tables are not read:
// romfs.c builds its own over the same names, so the served image is our layout of the same files.
//
// 3DS RomFS (syshost_romfs.h version 5, CONTRACTS 4.15.2): the same entry shapes inside a level-3 image (0x28-byte
// header of ten u32: header size, the four offset / size pairs, data offset; all relative to the level-3 start),
// names UTF-16LE (turned into UTF-8 paths here; a lone surrogate refuses the image). The image may start with its
// IVFC header ("IVFC", version 0x10000): level 3 then starts at 0x60 + the master hash size, rounded up to the level-3
// block size (2^u32 at 0x4C), and is the level-3 size (u64 at 0x44) long. The IVFC hashes are not checked. Design
// reference: UprisingRecompiled's zakuro-fs romfs.rs (MIT).
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif
#define _FILE_OFFSET_BITS 64
#include "syshost_gamedata.h"
#include "syshost_nup.h"
#include "gamedata_int.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#  include <io.h>
#  include <windows.h>
#else
#  include <unistd.h>
#endif

#ifndef O_CLOEXEC
#  define O_CLOEXEC 0
#endif
#ifndef O_BINARY
#  define O_BINARY 0
#endif
#define EMPTY 0xFFFFFFFFu
#define MAX_DEPTH 64u                 // folder levels an image may have
#define MAX_TABLE (512ull << 20)      // directory / file table bytes an image may have
#define MAX_PATH_LEN 0xFFFFu
#define IVFC_MAGIC 0x43465649u        // "IVFC"

static void why_set(char *why, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void why_set(char *why, size_t n, const char *fmt, ...) {
    if (!why || !n) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, n, fmt, ap);
    va_end(ap);
}
static char *dup_str(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

// ---------------------------------------------------------------- the plain image file reader
typedef struct {
    int fd;
    char *path;
    uint64_t size, gen;
} FileRd;

static int64_t file_pread(int fd, void *dst, uint64_t n, uint64_t off) {
    uint8_t *d = dst;
    uint64_t done = 0;
    while (done < n) {
#ifdef _WIN32
        OVERLAPPED ov = {0};
        ov.Offset = (DWORD)(off + done), ov.OffsetHigh = (DWORD)((off + done) >> 32);
        DWORD want = n - done > 0x40000000u ? 0x40000000u : (DWORD)(n - done), got = 0;
        if (!ReadFile((HANDLE)_get_osfhandle(fd), d + done, want, &got, &ov)) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            errno = EIO;
            return -1;
        }
        if (!got) break;
#else
        ssize_t got = pread(fd, d + done, (size_t)(n - done), (off_t)(off + done));
        if (got < 0) { if (errno == EINTR) continue; return -1; }
        if (!got) break;
#endif
        done += (uint64_t)got;
    }
    return (int64_t)done;
}
static int64_t frd_read(void *ctx, void *dst, uint64_t n, uint64_t off) {
    FileRd *f = ctx;
    if (off >= f->size) return 0;
    if (n > f->size - off) n = f->size - off;
    return file_pread(f->fd, dst, n, off);
}
static uint64_t frd_gen(void *ctx) { return ((FileRd *)ctx)->gen; }
static void frd_describe(void *ctx, char *buf, size_t n) { snprintf(buf, n, "%s (plain)", ((FileRd *)ctx)->path); }
static void frd_close(void *ctx) {
    FileRd *f = ctx;
    if (!f) return;
    if (f->fd >= 0) close(f->fd);
    free(f->path), free(f);
}

SyshostImageReader *syshost_gamedata_open_file(const char *path, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!path || !path[0]) { why_set(why, why_size, "no image file given"); return NULL; }
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_BINARY);
    if (fd < 0) { why_set(why, why_size, "can't open %s (%s)", path, strerror(errno)); return NULL; }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        why_set(why, why_size, "%s is not a file", path);
        return NULL;
    }
    uint8_t magic[8] = {0};
    int64_t k = file_pread(fd, magic, sizeof magic, 0);
    uint32_t m = rd32(magic);
    if (k == 8 && (m == 0xFD2FB528u || (m & 0xFFFFFFF0u) == 0x184D2A50u)) {
        close(fd);
        why_set(why, why_size, "%s is a compressed game-data image: this build reads plain images only", path);
        return NULL;
    }
    bool nx = k == 8 && (uint64_t)st.st_size >= 0x50 && rd64(magic) == 0x50;
    bool ctr = k == 8 && (uint64_t)st.st_size >= 0x28 && (m == IVFC_MAGIC || m == 0x28);   // (3DS: IVFC or level 3)
    if (!nx && !ctr) {
        close(fd);
        why_set(why, why_size, "%s is not a RomFS image", path);
        return NULL;
    }
    FileRd *f = calloc(1, sizeof *f);
    SyshostImageReader *rd = calloc(1, sizeof *rd);
    if (!f || !rd || !(f->path = dup_str(path))) {
        if (f) free(f->path);
        free(f), free(rd), close(fd);
        why_set(why, why_size, "out of memory");
        return NULL;
    }
    f->fd = fd, f->size = (uint64_t)st.st_size;
    f->gen = (uint64_t)st.st_size * 1000003u ^ (uint64_t)st.st_mtime;
    *rd = (SyshostImageReader){sizeof *rd, SYSHOST_IMAGE_F_DIRECT, f, f->size, 0, 0, frd_read, frd_gen, frd_describe, frd_close};
    return rd;
}

void syshost_gamedata_reader_free(SyshostImageReader *rd) {
    if (!rd) return;
    if (rd->close) rd->close(rd->ctx);
    free(rd);
}

// ---------------------------------------------------------------- the block cache
// Every slot's block buffer is allocated at open (cache_mb in all): a read never allocates. A miss claims a slot
// under the shard lock (marked busy, so no other reader takes or serves it), reads the block into it outside the
// lock, then publishes it. When every slot of the shard is busy the read goes straight to the reader, uncached.
typedef struct { uint64_t key; uint8_t *data; uint32_t len; uint8_t ref, busy; } CSlot;   // key: block + 1, 0 empty
typedef struct { pthread_mutex_t lock; CSlot *slots; uint32_t n, hand; } Shard;

typedef struct {
    SyshostRomfsSource src;   // (first: the source handed out is this)
    SyshostImageReader rd;
    // the file list
    char **paths;             // folders end in '/'
    uint64_t *sizes, *offs;   // offs: absolute image offset of the data (the id)
    uint32_t n, cap;
    // the cache (nshards 0: none)
    uint64_t block;
    uint32_t nshards, nslots;
    Shard *shards;
    uint8_t *arena;           // nslots * block bytes, the slots' buffers
    uint64_t hits, misses, bypass, fill;   // (atomics)
    uint32_t fmt;             // SYSHOST_ROMFS_FMT_*
} ImgSrc;

static void cache_free(ImgSrc *s) {
    for (uint32_t i = 0; s->shards && i < s->nshards; i++) {
        free(s->shards[i].slots);
        pthread_mutex_destroy(&s->shards[i].lock);
    }
    free(s->shards), s->shards = NULL, s->nshards = 0;
    free(s->arena), s->arena = NULL;
}
static bool cache_init(ImgSrc *s, uint32_t cache_mb) {
    s->block = s->rd.unit ? s->rd.unit : SYSHOST_GAMEDATA_BLOCK;
    if ((s->rd.flags & SYSHOST_IMAGE_F_DIRECT) || cache_mb == SYSHOST_GAMEDATA_CACHE_OFF) return true;
    if (!cache_mb) cache_mb = SYSHOST_GAMEDATA_CACHE_MB_DEFAULT;
    uint64_t blocks = ((uint64_t)cache_mb << 20) / s->block;
    if (blocks < SYSHOST_GAMEDATA_CACHE_SHARDS) blocks = SYSHOST_GAMEDATA_CACHE_SHARDS;
    if (blocks > 65536) blocks = 65536;
    uint32_t per = (uint32_t)(blocks / SYSHOST_GAMEDATA_CACHE_SHARDS);
    s->arena = malloc((size_t)(per * (uint64_t)SYSHOST_GAMEDATA_CACHE_SHARDS * s->block));   // (untouched pages cost nothing)
    s->shards = calloc(SYSHOST_GAMEDATA_CACHE_SHARDS, sizeof *s->shards);
    if (!s->arena || !s->shards) return false;
    s->nshards = SYSHOST_GAMEDATA_CACHE_SHARDS;
    for (uint32_t i = 0; i < s->nshards; i++) {
        pthread_mutex_init(&s->shards[i].lock, NULL);
        s->shards[i].slots = calloc(per, sizeof(CSlot));
        if (!s->shards[i].slots) return false;
        for (uint32_t k = 0; k < per; k++) s->shards[i].slots[k].data = s->arena + ((uint64_t)i * per + k) * s->block;
        s->shards[i].n = per;
    }
    s->nslots = per * s->nshards;
    return true;
}
// On a hit: [lo, hi) of block b copied into dst (under the shard lock: a memcpy, no read), NULL returned, *hit set.
// On a miss: a slot claimed for b (busy, key 0) or NULL when every slot is busy.
static CSlot *cache_get(ImgSrc *s, uint64_t b, uint8_t *dst, uint32_t lo, uint32_t hi, bool *hit) {
    Shard *sh = &s->shards[b % s->nshards];
    CSlot *claim = NULL;
    *hit = false;
    pthread_mutex_lock(&sh->lock);
    for (uint32_t k = 0; k < sh->n; k++) {
        CSlot *c = &sh->slots[k];
        if (c->key == b + 1 && !c->busy && c->len >= hi) {
            memcpy(dst, c->data + lo, hi - lo);
            c->ref = 1, *hit = true;
            pthread_mutex_unlock(&sh->lock);
            return NULL;
        }
    }
    for (uint32_t tries = 0; tries < 2 * sh->n; tries++) {   // CLOCK: the first idle slot not used since the hand passed
        CSlot *c = &sh->slots[sh->hand];
        sh->hand = (sh->hand + 1) % sh->n;
        if (c->busy) continue;
        if (c->key && c->ref) { c->ref = 0; continue; }
        c->key = 0, c->len = 0, c->busy = 1, claim = c;
        break;
    }
    pthread_mutex_unlock(&sh->lock);
    return claim;
}
// publish a claimed slot (len 0: the read failed, the slot is freed); a block another reader published meanwhile wins
static void cache_put(ImgSrc *s, uint64_t b, CSlot *c, uint32_t len) {
    Shard *sh = &s->shards[b % s->nshards];
    pthread_mutex_lock(&sh->lock);
    bool dup = false;
    for (uint32_t k = 0; len && k < sh->n; k++)
        if (sh->slots[k].key == b + 1 && !sh->slots[k].busy) { dup = true; break; }
    c->busy = 0, c->ref = 1;
    if (len && !dup) c->key = b + 1, c->len = len;
    else c->key = 0, c->len = 0, c->ref = 0;
    pthread_mutex_unlock(&sh->lock);
}
static int64_t rd_exact(ImgSrc *s, void *dst, uint64_t n, uint64_t off) {
    int64_t k = s->rd.read(s->rd.ctx, dst, n, off);
    if (k < 0) return -1;
    if ((uint64_t)k != n) { errno = EIO; return -1; }   // (the parse checked every file lies inside the image)
    return k;
}
static int64_t syshost_gdimg_read(void *ctx, uint64_t id, void *dst_, uint64_t n, uint64_t off) {
    ImgSrc *s = ctx;
    uint8_t *dst = dst_;
    uint64_t pos = id + off, end = pos + n, isz = s->rd.image_size;
    if (pos < id || end < pos || end > isz) { errno = EINVAL; return -1; }
    if (!s->nshards) return rd_exact(s, dst, n, pos) < 0 ? -1 : (int64_t)n;
    uint64_t B = s->block;
    while (pos < end) {
        uint64_t b = pos / B, bs = b * B, be = bs + B < isz ? bs + B : isz;
        if (pos == bs && end >= be) {   // whole blocks: straight into dst
            uint64_t run = end >= isz ? isz : end / B * B;
            if (run > isz) run = isz;
            if (rd_exact(s, dst + (pos - id - off), run - pos, pos) < 0) return -1;
            __atomic_fetch_add(&s->bypass, run - pos, __ATOMIC_RELAXED);
            pos = run;
            continue;
        }
        uint64_t hi = end < be ? end : be;
        uint8_t *d = dst + (pos - id - off);
        bool hit;
        CSlot *c = cache_get(s, b, d, (uint32_t)(pos - bs), (uint32_t)(hi - bs), &hit);
        if (hit) {
            __atomic_fetch_add(&s->hits, 1, __ATOMIC_RELAXED);
        } else {
            if (!c) {   // (every slot of the shard is being filled: read just the part, counted as bypass)
                if (rd_exact(s, d, hi - pos, pos) < 0) return -1;
                __atomic_fetch_add(&s->bypass, hi - pos, __ATOMIC_RELAXED);
            } else {
                if (rd_exact(s, c->data, be - bs, bs) < 0) { int e = errno; cache_put(s, b, c, 0); errno = e; return -1; }
                memcpy(d, c->data + (pos - bs), (size_t)(hi - pos));   // (the slot is ours while busy)
                __atomic_fetch_add(&s->fill, be - bs, __ATOMIC_RELAXED);
                cache_put(s, b, c, (uint32_t)(be - bs));
            }
            __atomic_fetch_add(&s->misses, 1, __ATOMIC_RELAXED);
        }
        pos = hi;
    }
    return (int64_t)n;
}

// ---------------------------------------------------------------- the image source
static int syshost_gdimg_walk(void *ctx, int (*fn)(void *u, const char *path, uint64_t size, uint64_t id), void *u) {
    ImgSrc *s = ctx;
    for (uint32_t i = 0; i < s->n; i++)
        if (fn(u, s->paths[i], s->sizes[i], s->offs[i]) != 0) return -1;
    return 0;
}
static uint64_t syshost_gdimg_gen(void *ctx) {
    ImgSrc *s = ctx;
    return s->rd.generation ? s->rd.generation(s->rd.ctx) : 0;
}
static void syshost_gdimg_describe(void *ctx, char *buf, size_t n) {
    ImgSrc *s = ctx;
    char d[400] = "image";
    if (s->rd.describe) s->rd.describe(s->rd.ctx, d, sizeof d);
    const char *f = s->fmt == SYSHOST_ROMFS_FMT_CTR_IVFC ? ", 3ds ivfc" : s->fmt == SYSHOST_ROMFS_FMT_CTR_L3 ? ", 3ds level 3" : "";
    if (s->nshards)
        snprintf(buf, n, "image %s%s, cache %llu MB (%u x %llu KB)", d,
                 f, (unsigned long long)((uint64_t)s->nslots * s->block >> 20), s->nslots, (unsigned long long)(s->block >> 10));
    else
        snprintf(buf, n, "image %s%s, no cache", d, f);
}
static void syshost_gdimg_stats(void *ctx, SyshostRomfsStats *st) {
    ImgSrc *s = ctx;
    st->src_format = s->fmt;
    st->cache_blocks = s->nslots;
    st->cache_block_bytes = s->block;
    st->cache_hits = __atomic_load_n(&s->hits, __ATOMIC_RELAXED);
    st->cache_misses = __atomic_load_n(&s->misses, __ATOMIC_RELAXED);
    st->cache_bypass_bytes = __atomic_load_n(&s->bypass, __ATOMIC_RELAXED);
    st->cache_fill_bytes = __atomic_load_n(&s->fill, __ATOMIC_RELAXED);
}
static void syshost_gdimg_close(void *ctx) {
    ImgSrc *s = ctx;
    if (!s) return;
    for (uint32_t i = 0; i < s->n; i++) free(s->paths[i]);
    free(s->paths), free(s->sizes), free(s->offs);
    cache_free(s);
    if (s->rd.close) s->rd.close(s->rd.ctx);
    free(s);
}

// the parse
typedef struct {
    ImgSrc *s;
    uint8_t *dt, *ft;          // the tables
    uint64_t dsize, fsize, data, isz;
    uint8_t *dseen, *fseen;    // one bit per 4-byte entry offset
    char path[MAX_PATH_LEN + 1];
    const char *err;
    bool oom;
    bool ctr;                  // 3DS level 3: UTF-16LE names
} Parse;

static bool add(Parse *p, const char *path, uint64_t size, uint64_t off) {
    ImgSrc *s = p->s;
    if (s->n == s->cap) {
        uint32_t c = s->cap ? s->cap * 2 : 256;
        char **np = realloc(s->paths, sizeof *np * c);
        if (np) s->paths = np;
        uint64_t *ns = np ? realloc(s->sizes, sizeof *ns * c) : NULL;
        if (ns) s->sizes = ns;
        uint64_t *no = ns ? realloc(s->offs, sizeof *no * c) : NULL;
        if (!no) { p->oom = true; return false; }
        s->offs = no, s->cap = c;
    }
    if (!(s->paths[s->n] = dup_str(path))) { p->oom = true; return false; }
    s->sizes[s->n] = size, s->offs[s->n] = off, s->n++;
    return true;
}
static bool seen(uint8_t *bits, uint32_t off) {
    uint32_t i = off / 4;
    bool was = bits[i / 8] & (1u << (i % 8));
    bits[i / 8] |= (uint8_t)(1u << (i % 8));
    return was;
}
static bool name_ok(const uint8_t *n, uint32_t len) {
    if (!len || memchr(n, '/', len) || memchr(n, 0, len)) return false;
    if ((len == 1 && n[0] == '.') || (len == 2 && n[0] == '.' && n[1] == '.')) return false;
    return true;
}
// append a name to p->path at plen (+ '/' when dir); false on a bad name or a path too long
static bool path_push(Parse *p, size_t plen, const uint8_t *name, uint32_t len, bool dir) {
    if (!name_ok(name, len)) { p->err = "a bad name"; return false; }
    if (plen + len + 1 > MAX_PATH_LEN) { p->err = "a path too long"; return false; }
    memcpy(p->path + plen, name, len);
    if (dir) p->path[plen + len] = '/', p->path[plen + len + 1] = 0;
    else p->path[plen + len] = 0;
    return true;
}
// the same for a UTF-16LE name (3DS): decoded to UTF-8 into p->path; *out_len = the UTF-8 length
static bool path_push16(Parse *p, size_t plen, const uint8_t *name, uint32_t len, bool dir, uint32_t *out_len) {
    if (len % 2) { p->err = "a bad name"; return false; }
    size_t w = plen;
    for (uint32_t i = 0; i < len; i += 2) {
        uint32_t cp = (uint32_t)name[i] | (uint32_t)name[i + 1] << 8;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 3 < len) {
            uint32_t lo = (uint32_t)name[i + 2] | (uint32_t)name[i + 3] << 8;
            if (lo < 0xDC00 || lo > 0xDFFF) { p->err = "a bad name"; return false; }
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00), i += 2;
        } else if (cp >= 0xD800 && cp <= 0xDFFF) {
            p->err = "a bad name";
            return false;
        }
        uint8_t u[4];
        int k;
        if (cp < 0x80) u[0] = (uint8_t)cp, k = 1;
        else if (cp < 0x800) u[0] = (uint8_t)(0xC0 | cp >> 6), u[1] = (uint8_t)(0x80 | (cp & 0x3F)), k = 2;
        else if (cp < 0x10000)
            u[0] = (uint8_t)(0xE0 | cp >> 12), u[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)), u[2] = (uint8_t)(0x80 | (cp & 0x3F)), k = 3;
        else
            u[0] = (uint8_t)(0xF0 | cp >> 18), u[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F)),
            u[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)), u[3] = (uint8_t)(0x80 | (cp & 0x3F)), k = 4;
        if (w + (size_t)k + 1 > MAX_PATH_LEN) { p->err = "a path too long"; return false; }
        memcpy(p->path + w, u, (size_t)k), w += (size_t)k;
    }
    if (!name_ok((const uint8_t *)p->path + plen, (uint32_t)(w - plen))) { p->err = "a bad name"; return false; }
    *out_len = (uint32_t)(w - plen);
    if (dir) p->path[w] = '/', p->path[w + 1] = 0;
    else p->path[w] = 0;
    return true;
}
// a name of the image's kind into p->path at plen; *out_len its UTF-8 length
static bool push_name(Parse *p, size_t plen, const uint8_t *name, uint32_t len, bool dir, uint32_t *out_len) {
    if (p->ctr) return path_push16(p, plen, name, len, dir, out_len);
    *out_len = len;
    return path_push(p, plen, name, len, dir);
}
static bool walk_dir(Parse *p, uint32_t off, size_t plen, uint32_t depth) {
    if (depth > MAX_DEPTH) { p->err = "folders too deep"; return false; }
    if (off % 4 || (uint64_t)off + 0x18 > p->dsize) { p->err = "a folder entry outside its table"; return false; }
    const uint8_t *e = p->dt + off;
    uint32_t nl = rd32(e + 20);
    if (nl > p->dsize - off - 0x18) { p->err = "a folder name outside its table"; return false; }
    if (seen(p->dseen, off)) { p->err = "a folder loop"; return false; }
    if (depth && !add(p, p->path, 0, 0)) return false;   // (the folder itself: kept when empty)
    // its files
    for (uint32_t f = rd32(e + 12); f != EMPTY;) {
        if (f % 4 || (uint64_t)f + 0x20 > p->fsize) { p->err = "a file entry outside its table"; return false; }
        const uint8_t *fe = p->ft + f;
        uint32_t fl = rd32(fe + 28);
        if (fl > p->fsize - f - 0x20) { p->err = "a file name outside its table"; return false; }
        if (seen(p->fseen, f)) { p->err = "a file listed twice (a loop)"; return false; }
        uint64_t doff = rd64(fe + 8), size = rd64(fe + 16), abs = p->data + doff;
        if (abs < doff || abs + size < abs || abs + size > p->isz) { p->err = "file data past the end of the image"; return false; }
        uint32_t ul;
        if (!push_name(p, plen, fe + 0x20, fl, false, &ul) || !add(p, p->path, size, abs)) return false;
        p->path[plen] = 0;
        f = rd32(fe + 4);
    }
    // its folders
    for (uint32_t c = rd32(e + 8); c != EMPTY;) {
        if (c % 4 || (uint64_t)c + 0x18 > p->dsize) { p->err = "a folder entry outside its table"; return false; }
        const uint8_t *ce = p->dt + c;
        uint32_t cl = rd32(ce + 20);
        if (cl > p->dsize - c - 0x18) { p->err = "a folder name outside its table"; return false; }
        uint32_t ul;
        if (!push_name(p, plen, ce + 0x18, cl, true, &ul)) return false;
        if (!walk_dir(p, c, plen + ul + 1, depth + 1)) return false;
        p->path[plen] = 0;
        c = rd32(ce + 4);
    }
    return true;
}

SyshostRomfsSource *syshost_gamedata_image_source(SyshostImageReader *rd, uint32_t cache_mb, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!rd || rd->size < offsetof(SyshostImageReader, generation) || !rd->read) {
        why_set(why, why_size, "bad image reader");
        if (rd && rd->size >= offsetof(SyshostImageReader, close) + sizeof rd->close) syshost_gamedata_reader_free(rd);
        return NULL;
    }
    ImgSrc *s = calloc(1, sizeof *s);
    if (!s) { why_set(why, why_size, "out of memory"); syshost_gamedata_reader_free(rd); return NULL; }
    memcpy(&s->rd, rd, rd->size < sizeof s->rd ? rd->size : sizeof s->rd);
    free(rd);   // (the struct; its ctx belongs to s now)
    s->src = (SyshostRomfsSource){sizeof s->src, 0, s, syshost_gdimg_walk, syshost_gdimg_read, syshost_gdimg_gen, syshost_gdimg_describe, syshost_gdimg_close, syshost_gdimg_stats};
    char d[400] = "image";
    if (s->rd.describe) s->rd.describe(s->rd.ctx, d, sizeof d);
    Parse p = {.s = s, .isz = s->rd.image_size};
    uint8_t h[0x60];
    const char *err = NULL;
    uint64_t hv[10] = {0}, base = 0;   // base: where the RomFS header is (3DS behind IVFC: level 3)
    if (p.isz < 0x28 || s->rd.read(s->rd.ctx, h, p.isz < 0x60 ? p.isz : 0x60, 0) != (int64_t)(p.isz < 0x60 ? p.isz : 0x60))
        err = "too short for a RomFS image";
    if (!err && rd32(h) == IVFC_MAGIC) {
        uint32_t log2 = p.isz >= 0x60 ? rd32(h + 0x4C) : 99;
        uint64_t l3size = p.isz >= 0x60 ? rd64(h + 0x44) : 0;
        if (p.isz < 0x60 || rd32(h + 4) != 0x10000u) err = "not a 3DS RomFS (IVFC version)";
        else if (log2 < 2 || log2 > 31) err = "not a 3DS RomFS (IVFC level 3 block size)";
        else {
            uint64_t blk = 1ull << log2;
            base = (0x60 + (uint64_t)rd32(h + 8) + blk - 1) & ~(blk - 1);
            if (base + 0x28 > p.isz) err = "3DS RomFS level 3 past the end of the image";
            else if (l3size && base + l3size <= p.isz) p.isz = base + l3size;   // (the level-3 view)
        }
        s->fmt = SYSHOST_ROMFS_FMT_CTR_IVFC;
        if (!err && s->rd.read(s->rd.ctx, h, 0x28, base) != 0x28) err = "can't read the 3DS RomFS header";
        if (!err && rd32(h) != 0x28) err = "not a 3DS RomFS (level 3 header size)";
    } else if (!err && rd32(h) == 0x28)
        s->fmt = SYSHOST_ROMFS_FMT_CTR_L3;
    else if (!err && p.isz >= 0x50 && rd64(h) == 0x50)
        s->fmt = SYSHOST_ROMFS_FMT_NX;
    else if (!err)
        err = "not a RomFS image (header size)";
    if (!err && s->fmt == SYSHOST_ROMFS_FMT_NX) {
        for (int i = 0; i < 10; i++) hv[i] = rd64(h + 8 * i);
    } else if (!err) {   // 3DS: u32 fields relative to the level-3 start
        p.ctr = true;
        for (int i = 0; i < 10; i++) hv[i] = (i ? base : 0) + rd32(h + 4 * i);
        hv[0] = 0x50;   // (checked above; the NX test below then passes)
    }
    for (int i = 1; !err && i < 9; i += 2)
        if (hv[i] + hv[i + 1] < hv[i] || hv[i] + hv[i + 1] > p.isz) err = "a table past the end of the image";
    if (!err && hv[9] > p.isz) err = "file data start past the end of the image";
    if (!err && (hv[4] > MAX_TABLE || hv[8] > MAX_TABLE)) err = "tables too large";
    if (!err && hv[4] < 0x18) err = "no root folder";
    if (!err) {
        p.dsize = hv[4], p.fsize = hv[8], p.data = hv[9];
        p.dt = malloc((size_t)p.dsize ? (size_t)p.dsize : 1), p.ft = malloc((size_t)p.fsize ? (size_t)p.fsize : 1);
        p.dseen = calloc((size_t)(p.dsize / 32 + 1), 1), p.fseen = calloc((size_t)(p.fsize / 32 + 1), 1);
        if (!p.dt || !p.ft || !p.dseen || !p.fseen) p.oom = true;
        else if (s->rd.read(s->rd.ctx, p.dt, p.dsize, hv[3]) != (int64_t)p.dsize ||
                 (p.fsize && s->rd.read(s->rd.ctx, p.ft, p.fsize, hv[7]) != (int64_t)p.fsize))
            err = "can't read the tables";
        if (!err && !p.oom) {
            p.path[0] = 0;
            if (!walk_dir(&p, 0, 0, 0)) err = p.err;
        }
    }
    if (!err && !p.oom && !s->n) err = "no files";
    if (!err && !p.oom && !cache_init(s, cache_mb)) p.oom = true;
    free(p.dt), free(p.ft), free(p.dseen), free(p.fseen);
    if (p.oom || err) {
        why_set(why, why_size, "%s: %s", d, p.oom ? "out of memory" : err);
        syshost_gdimg_close(s);
        return NULL;
    }
    return &s->src;
}

void syshost_gamedata_source_free(SyshostRomfsSource *src) {
    if (src && src->close) src->close(src->ctx);
}

// ---------------------------------------------------------------- choosing the source
static bool is_dir(const char *p) { struct stat st; return p && stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static void join(char *out, size_t n, const char *root, const char *p) {
    bool abs = p[0] == '/';
#ifdef _WIN32
    abs = abs || p[0] == '\\' || (p[0] && p[1] == ':');
#endif
    if (abs) snprintf(out, n, "%s", p);
    else snprintf(out, n, "%s/%s", root, p);
}
static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
    return s;
}
#define MAX_OPTIONS 64u
typedef struct {
    char source[128], base[2048], update[2048], plugin[2048], fingerprint[64], index[2048];
    char optbuf[16384];
    const char *options[MAX_OPTIONS + 1];   // NULL-ended "key=value" from [options]
    uint32_t n_options;
    size_t optlen;
    bool any;
} Desc;
// gamedata.src: keys before any section (or in [gamedata]); [options] lines are the plug-in's, passed verbatim
// ("key=value", trimmed); other sections are ignored. -1: can't read
static int read_desc(const char *path, Desc *d) {
    memset(d, 0, sizeof *d);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    char line[4096];
    bool top = true, opts = false;
    int lines = 0;
    while (fgets(line, sizeof line, f) && ++lines < 4096) {
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';') continue;
        if (*s == '[') { top = !strncmp(s, "[gamedata]", 10), opts = !strncmp(s, "[options]", 9); continue; }
        char *eq = strchr(s, '=');
        if (opts && eq) {
            *eq = 0;
            char kv[4096];
            int k = snprintf(kv, sizeof kv, "%s=%s", trim(s), trim(eq + 1));
            if (k > 0 && d->n_options < MAX_OPTIONS && d->optlen + (size_t)k + 1 <= sizeof d->optbuf) {
                memcpy(d->optbuf + d->optlen, kv, (size_t)k + 1);
                d->options[d->n_options++] = d->optbuf + d->optlen;
                d->optlen += (size_t)k + 1;
            }
            continue;
        }
        if (!top || !eq) continue;
        *eq = 0;
        char *k = trim(s), *v = trim(eq + 1);
        if (!strcmp(k, "source")) snprintf(d->source, sizeof d->source, "%s", v), d->any = true;
        else if (!strcmp(k, "base")) snprintf(d->base, sizeof d->base, "%s", v);
        else if (!strcmp(k, "update")) snprintf(d->update, sizeof d->update, "%s", v);
        else if (!strcmp(k, "plugin")) snprintf(d->plugin, sizeof d->plugin, "%s", v);
        else if (!strcmp(k, "fingerprint")) snprintf(d->fingerprint, sizeof d->fingerprint, "%s", v);
        else if (!strcmp(k, "index")) snprintf(d->index, sizeof d->index, "%s", v);
    }
    fclose(f);
    return 0;
}
static bool looks_like_image(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t b[8];
    bool img = fread(b, 1, 8, f) == 8 && (rd64(b) == 0x50 || rd32(b) == IVFC_MAGIC || rd32(b) == 0x28 ||
                                          rd32(b) == 0xFD2FB528u || (rd32(b) & 0xFFFFFFF0u) == 0x184D2A50u);
    fclose(f);
    return img;
}
static uint32_t gd_layout(const SyshostGamedataOpen *o) {
    return o->layout;   // (the former reserved field: every caller's size covers it, old callers pass 0 = NX)
}
static SyshostRomfs *open_folder(const SyshostGamedataOpen *o, const char *folder, char *why, size_t why_size) {
    SyshostRomfsOpen ro = {sizeof ro, o->max_fds, folder, o->layers, o->layers ? o->n_layers : 0, gd_layout(o), NULL};
    return syshost_romfs_open(&ro, why, why_size);
}
static bool fingerprint_ok(const char *path, const char *fingerprint, char *why, size_t why_size) {
    if (fingerprint && fingerprint[0]) {
        struct stat st;
        unsigned long long sz = 0, mt = 0;
        if (sscanf(fingerprint, "%llu:%llu", &sz, &mt) != 2) {
            why_set(why, why_size, "gamedata.src: bad fingerprint '%s'", fingerprint);
            return false;
        }
        if (stat(path, &st) != 0) {
            why_set(why, why_size, "the game file %s is missing; run setup again or extract the game to folders", path);
            return false;
        }
        if ((unsigned long long)st.st_size != sz || (unsigned long long)st.st_mtime != mt) {
            why_set(why, why_size, "the game file %s changed since setup; run setup again or extract the game to folders", path);
            return false;
        }
    }
    return true;
}
static SyshostRomfs *open_reader(const SyshostGamedataOpen *o, SyshostImageReader *rd, char *why, size_t why_size) {
    SyshostRomfsSource *src = syshost_gamedata_image_source(rd, o->cache_mb, why, why_size);
    if (!src) return NULL;
    SyshostRomfsOpen ro = {sizeof ro, o->max_fds, NULL, o->layers, o->layers ? o->n_layers : 0, gd_layout(o), src};
    return syshost_romfs_open(&ro, why, why_size);   // (takes src over)
}
static SyshostRomfs *open_plugin(const SyshostGamedataOpen *o, const Desc *d, const char *desc_path, char *why,
                                 size_t why_size) {
    char base[2304], update[2304], plugin[2304];
    (void)desc_path;
    base[0] = 0;
    if (d->base[0]) join(base, sizeof base, o->data_root, d->base);
    if (d->update[0]) join(update, sizeof update, o->data_root, d->update);
    if (d->plugin[0]) join(plugin, sizeof plugin, o->data_root, d->plugin);
    if (base[0] && !fingerprint_ok(base, d->fingerprint, why, why_size)) return NULL;
    SyshostGdPlugReq q = {o->data_root, d->source + 7, d->plugin[0] ? plugin : NULL, base, d->update[0] ? update : NULL,
                          d->fingerprint, d->options};
    SyshostImageReader *rd = syshost_gdplug_reader(&q, why, why_size);
    return rd ? open_reader(o, rd, why, why_size) : NULL;
}
static SyshostRomfs *open_image(const SyshostGamedataOpen *o, const char *path, const char *fingerprint, char *why,
                                size_t why_size) {
    if (!fingerprint_ok(path, fingerprint, why, why_size)) return NULL;
    SyshostImageReader *rd = syshost_gamedata_open_file(path, why, why_size);
    if (!rd) return NULL;
    SyshostRomfsSource *src = syshost_gamedata_image_source(rd, o->cache_mb, why, why_size);
    if (!src) return NULL;
    SyshostRomfsOpen ro = {sizeof ro, o->max_fds, NULL, o->layers, o->layers ? o->n_layers : 0, gd_layout(o), src};
    return syshost_romfs_open(&ro, why, why_size);   // (takes src over)
}
// a NUP package (syshost_nup.h, CONTRACTS 4.15.1): its romfs as the base source; index "" = the default place
static SyshostRomfs *open_nup(const SyshostGamedataOpen *o, const char *path, const char *fingerprint, const char *index,
                              char *why, size_t why_size) {
    if (!fingerprint_ok(path, fingerprint, why, why_size)) return NULL;
    char ip[2304];
    struct stat st;
    if (index && index[0]) join(ip, sizeof ip, o->data_root, index), index = ip;
    else if (syshost_nup_index_path(path, o->data_root, ip, sizeof ip) == 0 && stat(ip, &st) == 0) index = ip;   // (M3 index folder)
    else index = NULL;   // (beside the NUP, when there)
    SyshostNupSourceOpen no = {sizeof no, 0, o->cache_mb, 0, index};   // (cache_mb: the decoded-file cache, NUP version 2)
    SyshostRomfsSource *src = syshost_nup_source_open(path, &no, why, why_size);
    if (!src) return NULL;
    SyshostRomfsOpen ro = {sizeof ro, o->max_fds, NULL, o->layers, o->layers ? o->n_layers : 0, gd_layout(o), src};
    return syshost_romfs_open(&ro, why, why_size);   // (takes src over)
}

SyshostRomfs *syshost_gamedata_open(const SyshostGamedataOpen *o, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!o || o->size < offsetof(SyshostGamedataOpen, note) || !o->data_root || !o->data_root[0]) {
        why_set(why, why_size, "bad arguments");
        return NULL;
    }
    char *note = o->size >= offsetof(SyshostGamedataOpen, note_size) + sizeof o->note_size ? o->note : NULL;
    size_t note_n = note ? o->note_size : 0;
    if (note && note_n) note[0] = 0;
    char folder[2304], path[2304], desc_path[2304];
    join(folder, sizeof folder, o->data_root, "romfs");
    if (o->mode == SYSHOST_GAMEDATA_FOLDER || (o->override && !strcmp(o->override, "folder")))
        return open_folder(o, folder, why, why_size);
    Desc d;
    char err[600] = "";
    SyshostRomfs *r = NULL;
    const char *ov = o->override && o->override[0] ? o->override : NULL;
    if (ov && syshost_nup_sniff(ov)) {
        r = open_nup(o, ov, NULL, NULL, err, sizeof err);
    } else if (ov && looks_like_image(ov)) {
        r = open_image(o, ov, NULL, err, sizeof err);
    } else {
        if (ov) snprintf(desc_path, sizeof desc_path, "%s", ov);
        else join(desc_path, sizeof desc_path, o->data_root, "gamedata.src");
        if (read_desc(desc_path, &d) != 0) {
            if (!ov) return open_folder(o, folder, why, why_size);   // (no description: the folder, as before)
            why_set(err, sizeof err, "can't read %s", ov);
        } else if (!d.any || !strcmp(d.source, "folder")) {
            if (d.base[0]) join(folder, sizeof folder, o->data_root, d.base);
            return open_folder(o, folder, why, why_size);
        } else if (!strcmp(d.source, "image")) {
            if (!d.base[0]) why_set(err, sizeof err, "%s: source = image needs base = <file>", desc_path);
            else join(path, sizeof path, o->data_root, d.base), r = open_image(o, path, d.fingerprint, err, sizeof err);
        } else if (!strcmp(d.source, "nup")) {
            if (!d.base[0]) why_set(err, sizeof err, "%s: source = nup needs base = <file>", desc_path);
            else join(path, sizeof path, o->data_root, d.base), r = open_nup(o, path, d.fingerprint, d.index, err, sizeof err);
        } else if (!strncmp(d.source, "plugin:", 7)) {
            r = open_plugin(o, &d, desc_path, err, sizeof err);
        } else {
            why_set(err, sizeof err, "%s: unknown source '%s'", desc_path, d.source);
        }
    }
    if (r) return r;
    if (is_dir(folder)) {   // the fallback rule: the folder when there is one, with one line on why
        if (note && note_n) why_set(note, note_n, "gamedata: %s; using %s", err, folder);
        return open_folder(o, folder, why, why_size);
    }
    why_set(why, why_size, "%s", err);
    return NULL;
}

SyshostRomfs *syshost_gamedata_open_root(const char *data_root, const SyshostRomfsLayer *layers, uint32_t n_layers,
                                         char *why, size_t why_size) {
    SyshostGamedataOpen o = {sizeof o, 0, data_root, layers, n_layers, SYSHOST_GAMEDATA_AUTO, 0, 0, NULL, NULL, 0};
    return syshost_gamedata_open(&o, why, why_size);
}

// ---------------------------------------------------------------- version 3: no extracted folders (M4)
// The description the run would use: the override when it is one (not "folder", not an image or a NUP), else
// <data root>/gamedata.src. false: none (a folder install).
static bool desc_for(const char *data_root, const char *override, Desc *d, char *path, size_t n) {
    const char *ov = override && override[0] ? override : NULL;
    if (ov && (!strcmp(ov, "folder") || syshost_nup_sniff(ov) || looks_like_image(ov))) return false;
    if (ov) snprintf(path, n, "%s", ov);
    else join(path, n, data_root, "gamedata.src");
    return read_desc(path, d) == 0 && d->any;
}

int syshost_gamedata_exefs(const char *data_root, const char *override, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!data_root || !data_root[0]) { why_set(why, why_size, "bad arguments"); return -1; }
    Desc *d = malloc(sizeof *d);
    if (!d) { why_set(why, why_size, "out of memory"); return -1; }
    char dp[2304], base[2304], update[2304], plugin[2304], exefs[2304];
    int rc = 0;
    if (desc_for(data_root, override, d, dp, sizeof dp) && !strncmp(d->source, "plugin:", 7)) {
        base[0] = 0;
        if (d->base[0]) join(base, sizeof base, data_root, d->base);
        if (d->update[0]) join(update, sizeof update, data_root, d->update);
        if (d->plugin[0]) join(plugin, sizeof plugin, data_root, d->plugin);
        join(exefs, sizeof exefs, data_root, "exefs");
        if (base[0] && !fingerprint_ok(base, d->fingerprint, why, why_size)) rc = -1;
        else {
            SyshostGdPlugReq q = {data_root, d->source + 7, d->plugin[0] ? plugin : NULL, base,
                                  d->update[0] ? update : NULL, d->fingerprint, d->options};
            rc = syshost_gdplug_code_sync(&q, exefs, why, why_size);
        }
    }
    free(d);
    return rc;
}

int syshost_gamedata_has(const char *data_root, const char *override, const char *path) {
    if (!data_root || !data_root[0] || !path) return -1;
    char p[2304];
    struct stat st;
    const char *ov = override && override[0] ? override : NULL;
    snprintf(p, sizeof p, "%s/romfs/%s", data_root, path[0] == '/' ? path + 1 : path);
    if ((!ov || !strcmp(ov, "folder")) && stat(p, &st) == 0) return 1;   // (the folder: no open needed)
    SyshostGamedataOpen o = {sizeof o, 0, data_root, NULL, 0, SYSHOST_GAMEDATA_AUTO, SYSHOST_GAMEDATA_CACHE_OFF, 0, ov,
                             NULL, 0};
    char why[600];
    SyshostRomfs *r = syshost_gamedata_open(&o, why, sizeof why);
    if (!r) return -1;
    const char *rel = path[0] == '/' ? path + 1 : path;
    size_t rl = strlen(rel);
    int found = rl ? syshost_romfs_find(r, rel) >= 0 : syshost_romfs_file_count(r) > 0;
    SyshostRomfsFile f;
    for (uint32_t i = 0, nf = syshost_romfs_file_count(r); !found && rl && i < nf; i++)   // (a folder marker)
        found = syshost_romfs_file(r, i, &f) == 0 && !strncmp(f.path, rel, rl) && f.path[rl] == '/';
    syshost_romfs_close(r);
    return found;
}
