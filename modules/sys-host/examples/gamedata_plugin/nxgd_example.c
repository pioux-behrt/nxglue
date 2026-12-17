// examples/gamedata_plugin/nxgd_example.c: the example game-data plug-in (include/nxglue_gamedata.h; a test fixture,
// never shipped). It serves two made-up file kinds, neither of them a game format:
//   - a plain RomFS image file (the bytes as they are);
//   - an "example stream" (written by examples/gamedata_plugin/xmp_pack.c): a 32-byte header ("NXGDXMP1", u64 image
//     size, u32 chunk size, u32 0, u64 0) then one record per chunk of the image: u32 length, u32 kind (0 stored:
//     the bytes follow; 1 zero: none follow). Records vary in size, so finding the chunk of an offset needs a table of
//     where each record starts: a scan of every record header at open, or that table from the host's index store
//     (format 1: u64 count, then count x {u64 image offset, u64 file offset | bit 63 for a zero chunk}). That is the
//     shape of a container whose seek table is not stored in the file.
// Options: index=0 (never load or save an index); code=<folder> (made-up code files; default <file>.code/ when it
// exists). ABI 1.1 (setup tests): a file whose name holds ".upd" is an "update" of the made-up title, others the
// "game"; variants = the game (+ each update given), the build id read from main in each one's code folder; a file
// starting "NXGDNEED" is ours but needs a file (need_option "keys"). Builds with a C compiler and this one header.
// SPDX-License-Identifier: MIT
#define _FILE_OFFSET_BITS 64
#define _DEFAULT_SOURCE 1
#include "nxglue_gamedata.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define XMP_MAGIC "NXGDXMP1"
#define ZERO_BIT (1ull << 63)
#define IDX_FORMAT 1u

#define EX_CODE_MAX 16
struct NxgdSet {
    int fd; uint64_t fsize, isize; int xmp; uint64_t n; uint64_t *ioff, *foff;
    // code files (option code=<folder>: its regular files, made-up test content; the loader tests only)
    char code_dir[1024]; int ncode; char code_name[EX_CODE_MAX][64]; uint64_t code_size[EX_CODE_MAX];
};
struct NxgdImage { NxgdSet *s; };

static void say(char *why, size_t n, const char *m) { if (why && n) snprintf(why, n, "%s", m); }
static int64_t pread_all(int fd, void *dst, uint64_t n, uint64_t off) {
    uint64_t done = 0;
    while (done < n) {
        ssize_t k = pread(fd, (uint8_t *)dst + done, (size_t)(n - done), (off_t)(off + done));
        if (k < 0) return -1;
        if (!k) break;
        done += (uint64_t)k;
    }
    return (int64_t)done;
}
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static int kind_of(const uint8_t *h, uint64_t fsize) {   // 1 plain image, 2 example stream, 0 neither
    if (fsize >= 0x50 && rd64(h) == 0x50) return 1;
    if (fsize >= 32 && !memcmp(h, XMP_MAGIC, 8)) return 2;
    return 0;
}
static int opt_on(const char *const *o, const char *key) {   // "key=0" turns a switch off
    size_t n = strlen(key);
    for (; o && *o; o++)
        if (!strncmp(*o, key, n) && (*o)[n] == '=') return strcmp(*o + n + 1, "0") != 0;
    return 1;
}

#define EX_TITLE 0x0100000000ABC000ull
static int is_upd(const char *path) { const char *b = strrchr(path, '/'); return strstr(b ? b : path, ".upd") != NULL; }
static int ex_probe(const char *path, const char *const *options, NxgdInfo *info, char *why, size_t why_size) {
    (void)options;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    uint8_t h[32] = {0};
    struct stat st;
    int got = fstat(fd, &st) == 0 && pread_all(fd, h, 32, 0) >= 8;
    int k = got ? kind_of(h, (uint64_t)st.st_size) : 0;
    close(fd);
    if (got && !memcmp(h, "NXGDNEED", 8)) {   // ours, but a file the player must provide is missing
        if (info && info->size >= offsetof(NxgdInfo, need_label) + sizeof info->need_label) {
            snprintf(info->need_option, sizeof info->need_option, "keys");
            snprintf(info->need_label, sizeof info->need_label, "a made-up test file");
        }
        say(why, why_size, "the made-up test file was not found");
        return -1;
    }
    if (k && info && info->size >= offsetof(NxgdInfo, display_version)) {
        info->kind = is_upd(path) ? NXGD_KIND_UPDATE : NXGD_KIND_BASE;
        info->title_id = is_upd(path) ? EX_TITLE | 0x800 : EX_TITLE;
    }
    return k ? 1 : 0;
}
static const char *opt_val(const char *const *o, const char *key);
static void code_scan(NxgdSet *s, const char *dir);
static void ex_close(NxgdSet *s) {
    if (!s) return;
    if (s->fd >= 0) close(s->fd);
    free(s->ioff), free(s->foff), free(s);
}
static int grow(NxgdSet *s, uint64_t *cap) {
    uint64_t c = *cap ? *cap * 2 : 4096;
    uint64_t *a = realloc(s->ioff, c * 8), *b = a ? realloc(s->foff, c * 8) : NULL;
    if (a) s->ioff = a;
    if (!b) return -1;
    s->foff = b, *cap = c;
    return 0;
}
// the table from a saved index: checked against the file (ascending, inside it, ending at the image size)
static int from_index(NxgdSet *s, const void *data, uint64_t size) {
    const uint8_t *p = data;
    if (size < 8) return -1;
    uint64_t n = rd64(p);
    if (!n || n > (size - 8) / 16 || size != 8 + n * 16) return -1;
    s->ioff = malloc(n * 8), s->foff = malloc(n * 8);
    if (!s->ioff || !s->foff) return -1;
    for (uint64_t i = 0; i < n; i++) {
        s->ioff[i] = rd64(p + 8 + i * 16), s->foff[i] = rd64(p + 16 + i * 16);
        uint64_t fo = s->foff[i] & ~ZERO_BIT;
        if (s->ioff[i] >= s->isize || (i ? s->ioff[i] <= s->ioff[i - 1] : s->ioff[i] != 0) || fo > s->fsize) return -1;
    }
    s->n = n;
    return 0;
}
static int scan(NxgdSet *s) {
    uint64_t pos = 32, img = 0, cap = 0;
    while (img < s->isize) {
        uint8_t r[8];
        if (pread_all(s->fd, r, 8, pos) != 8) return -1;
        uint32_t len = rd32(r), kind = rd32(r + 4);
        if (!len || kind > 1 || img + len > s->isize) return -1;
        if (s->n == cap && grow(s, &cap)) return -1;
        s->ioff[s->n] = img, s->foff[s->n] = kind ? ZERO_BIT : pos + 8;
        s->n++, img += len, pos += 8 + (kind ? 0 : len);
        if (pos > s->fsize) return -1;
    }
    return 0;
}
static NxgdSet *ex_open(const NxgdOpen *o, char *why, size_t why_size) {
    NxgdSet *s = calloc(1, sizeof *s);
    if (!s) { say(why, why_size, "out of memory"); return NULL; }
    struct stat st;
    uint8_t h[32] = {0};
    s->fd = open(o->base, O_RDONLY | O_CLOEXEC);
    if (s->fd < 0 || fstat(s->fd, &st) != 0 || pread_all(s->fd, h, 32, 0) < 8) { say(why, why_size, "can't read the file"); ex_close(s); return NULL; }
    s->fsize = (uint64_t)st.st_size;
    char def[1100];
    snprintf(def, sizeof def, "%s.code", o->base);
    struct stat cs;
    const char *code = opt_val(o->options, "code");
    code_scan(s, code ? code : stat(def, &cs) == 0 && S_ISDIR(cs.st_mode) ? def : NULL);
    int k = kind_of(h, s->fsize);
    if (!k) { say(why, why_size, "not a file this plug-in reads"); ex_close(s); return NULL; }
    if (k == 1) { s->isize = s->fsize; return s; }
    s->xmp = 1, s->isize = rd64(h + 8);
    const NxgdIndexStore *ix = o->size >= offsetof(NxgdOpen, index) + sizeof o->index && opt_on(o->options, "index") ? o->index : NULL;
    const void *d;
    uint64_t dn;
    if (ix && ix->load(ix->ctx, IDX_FORMAT, &d, &dn) == 1) {
        if (from_index(s, d, dn) == 0) {
            if (o->log) o->log(o->log_ctx, "index loaded");
            return s;
        }
        free(s->ioff), free(s->foff), s->ioff = s->foff = NULL, s->n = 0;
        if (o->log) o->log(o->log_ctx, "index refused, scanning");
    }
    if (scan(s)) { say(why, why_size, "a damaged example stream"); ex_close(s); return NULL; }
    if (ix) {
        uint8_t *b = malloc(8 + s->n * 16);
        if (b) {
            memcpy(b, &s->n, 8);
            for (uint64_t i = 0; i < s->n; i++) memcpy(b + 8 + i * 16, &s->ioff[i], 8), memcpy(b + 16 + i * 16, &s->foff[i], 8);
            ix->save(ix->ctx, IDX_FORMAT, b, 8 + s->n * 16);
            free(b);
        }
    }
    return s;
}
static const char *opt_val(const char *const *o, const char *key) {
    size_t n = strlen(key);
    for (; o && *o; o++)
        if (!strncmp(*o, key, n) && (*o)[n] == '=') return *o + n + 1;
    return NULL;
}
static int name_cmp(const void *a, const void *b) { return strcmp(a, b); }
static void code_scan(NxgdSet *s, const char *dir) {
    DIR *d = dir ? opendir(dir) : NULL;
    if (!d) return;
    snprintf(s->code_dir, sizeof s->code_dir, "%s", dir);
    char p[1200];
    struct stat st;
    for (struct dirent *e; (e = readdir(d)) && s->ncode < EX_CODE_MAX;) {
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (e->d_name[0] == '.' || strlen(e->d_name) >= 64 || stat(p, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        snprintf(s->code_name[s->ncode++], 64, "%s", e->d_name);
    }
    closedir(d);
    qsort(s->code_name, (size_t)s->ncode, 64, name_cmp);
    for (int i = 0; i < s->ncode; i++) {
        snprintf(p, sizeof p, "%s/%s", dir, s->code_name[i]);
        s->code_size[i] = stat(p, &st) == 0 ? (uint64_t)st.st_size : 0;
    }
}
static int ex_code_count(NxgdSet *s) { return s->ncode; }
static int ex_code_stat(NxgdSet *s, int i, const char **name, uint64_t *size) {
    if (i < 0 || i >= s->ncode) return -1;
    *name = s->code_name[i], *size = s->code_size[i];
    return 0;
}
static int64_t ex_code_read(NxgdSet *s, int i, void *dst, uint64_t n, uint64_t off) {
    if (i < 0 || i >= s->ncode) return -1;
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", s->code_dir, s->code_name[i]);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    int64_t k = pread_all(fd, dst, n, off);
    close(fd);
    return k;
}

static NxgdImage *ex_image_open(NxgdSet *s, uint32_t which, char *why, size_t why_size) {
    if (which != NXGD_IMAGE_PROGRAM) { say(why, why_size, "no such image"); return NULL; }
    NxgdImage *im = calloc(1, sizeof *im);
    if (im) im->s = s;
    return im;
}
static uint64_t ex_image_size(NxgdImage *im) { return im->s->isize; }
static int64_t ex_image_read(NxgdImage *im, void *dst_, uint64_t n, uint64_t off) {
    NxgdSet *s = im->s;
    uint8_t *dst = dst_;
    if (off >= s->isize) return 0;
    if (n > s->isize - off) n = s->isize - off;
    if (!s->xmp) return pread_all(s->fd, dst, n, off);
    uint64_t lo = 0, hi = s->n;   // the last chunk starting at or before off
    while (hi - lo > 1) { uint64_t m = (lo + hi) / 2; if (s->ioff[m] <= off) lo = m; else hi = m; }
    uint64_t done = 0;
    for (uint64_t i = lo; done < n && i < s->n; i++) {
        uint64_t cs = s->ioff[i], ce = i + 1 < s->n ? s->ioff[i + 1] : s->isize;
        uint64_t a = off + done, take = (ce - a) < (n - done) ? ce - a : n - done;
        if (s->foff[i] & ZERO_BIT) memset(dst + done, 0, (size_t)take);
        else if (pread_all(s->fd, dst + done, take, s->foff[i] + (a - cs)) != (int64_t)take) return -1;
        done += take;
    }
    return (int64_t)done;
}
static void ex_image_close(NxgdImage *im) { free(im); }

// ABI 1.1: the game, then each update file given (newest first: the later in the list, the newer)
static int bid_of(const char *file, uint8_t bid[32]) {
    char p[1100];
    snprintf(p, sizeof p, "%s.code/main", file);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    int ok = fd >= 0 && pread_all(fd, bid, 32, 0x40) == 32;
    if (fd >= 0) close(fd);
    return ok;
}
static int ex_variants(const char *base, const char *const *updates, const char *const *options,
                       void (*cb)(void *ctx, const NxgdVariant *v), void *ctx, char *why, size_t why_size) {
    (void)options;
    if (ex_probe(base, NULL, NULL, NULL, 0) != 1 || is_upd(base)) { say(why, why_size, "not the game"); return -1; }
    int nu = 0, n = 0;
    while (updates && updates[nu]) nu++;
    for (int i = nu; i >= 0; i--) {
        const char *f = i ? updates[i - 1] : base;
        if (i && (!is_upd(f) || ex_probe(f, NULL, NULL, NULL, 0) != 1)) continue;
        NxgdVariant v;
        memset(&v, 0, sizeof v);
        v.size = sizeof v;
        v.kind = i ? NXGD_KIND_UPDATE : NXGD_KIND_BASE;
        v.title_id = EX_TITLE, v.version = (uint32_t)i << 16;
        v.has_build_id = (uint32_t)bid_of(f, v.build_id);
        snprintf(v.display_version, sizeof v.display_version, "%d.0.0", i + 1);
        v.update = i ? updates[i - 1] : NULL;
        char o1[1200];
        snprintf(o1, sizeof o1, "code=%s.code", f);
        const char *opts[2] = {o1, NULL};
        v.options = opts;
        cb(ctx, &v);
        n++;
    }
    return n;
}

// NXGD_EXAMPLE_BAD (the loader tests only): 1 a different ABI major, 2 a short table, 3 the entry refuses the host,
// 4 open fails, 5 no entry symbol, 6 a table naming another plug-in
#ifndef NXGD_EXAMPLE_BAD
#  define NXGD_EXAMPLE_BAD 0
#endif
#if NXGD_EXAMPLE_BAD == 4
static NxgdSet *ex_open_fail(const NxgdOpen *o, char *why, size_t why_size) { (void)ex_open; (void)o; say(why, why_size, "made to fail"); return NULL; }
#  define OPEN ex_open_fail
#else
#  define OPEN ex_open
#endif
static const NxgdPlugin table = {
    NXGD_EXAMPLE_BAD == 1 ? 2u : NXGLUE_GAMEDATA_ABI_MAJOR, NXGLUE_GAMEDATA_ABI_MINOR,
    NXGD_EXAMPLE_BAD == 2 ? (uint32_t)offsetof(NxgdPlugin, image_read) : (uint32_t)sizeof(NxgdPlugin), 0,
    NXGD_EXAMPLE_BAD == 6 ? "other" : "example", "1.0", "MIT",
    ex_probe, OPEN, ex_close, NULL, ex_code_count, ex_code_stat, ex_code_read,
    ex_image_open, ex_image_size, ex_image_read, NULL, ex_image_close,
    ex_variants,
};
_Static_assert(NXGLUE_GAMEDATA_ABI_MAJOR == 1, "written for game-data ABI 1");

#if NXGD_EXAMPLE_BAD == 5
NXGD_EXPORT const NxgdPlugin *nxglue_gamedata_plugin_v0(uint32_t host_major, uint32_t host_minor);
NXGD_EXPORT const NxgdPlugin *nxglue_gamedata_plugin_v0(uint32_t host_major, uint32_t host_minor) {
#else
NXGD_EXPORT const NxgdPlugin *nxglue_gamedata_plugin_v1(uint32_t host_major, uint32_t host_minor) {
#endif
    (void)host_minor;
    return host_major == 1 && NXGD_EXAMPLE_BAD != 3 ? &table : NULL;
}
