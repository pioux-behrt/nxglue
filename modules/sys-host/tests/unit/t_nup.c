// tests/unit/t_nup.c: the NUP reader (include/syshost_nup.h, CONTRACTS 4.15.1; NUP SPEC.md version 1). Synthetic
// NUP files written here only (no game data): the romfs view equals the same tree as a folder; the newest update
// over the base; zstd files read forward, backward and from 8 threads; our seek index (restores, damaged and
// foreign indexes); exefs extraction; the gamedata.src / override choice; bad files refused at open.
// zstd files are made with the system libzstd encoder when the test is built with it (HAVE_LIBZSTD; test only,
// the library has no encoder); without it the zstd cases skip.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_gamedata.h"
#include "syshost_nup.h"
#include "syshost_romfs.h"

#include <pthread.h>
#include <stdbool.h>
#include <sys/stat.h>
#ifdef HAVE_LIBZSTD
#  include <zstd.h>
#endif

// ---- SHA-256 for the TOC hash of the files written here
static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
#define R(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void sha256(const uint8_t *msg, size_t len, uint8_t out[32]) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    size_t total = ((len + 9 + 63) / 64) * 64;
    uint8_t *m = calloc(total, 1);
    memcpy(m, msg, len);
    m[len] = 0x80;
    for (int i = 0; i < 8; i++) m[total - 1 - i] = (uint8_t)((uint64_t)len * 8 >> (8 * i));
    for (size_t b = 0; b < total; b += 64) {
        uint32_t w[64], a[8];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)m[b + 4 * i] << 24 | (uint32_t)m[b + 4 * i + 1] << 16 | (uint32_t)m[b + 4 * i + 2] << 8 | m[b + 4 * i + 3];
        for (int i = 16; i < 64; i++)
            w[i] = w[i - 16] + (R(w[i - 15], 7) ^ R(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] + (R(w[i - 2], 17) ^ R(w[i - 2], 19) ^ (w[i - 2] >> 10));
        memcpy(a, h, sizeof a);
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = a[7] + (R(a[4], 6) ^ R(a[4], 11) ^ R(a[4], 25)) + ((a[4] & a[5]) ^ (~a[4] & a[6])) + K[i] + w[i];
            uint32_t t2 = (R(a[0], 2) ^ R(a[0], 13) ^ R(a[0], 22)) + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
            memmove(a + 1, a, 7 * sizeof a[0]);
            a[4] += t1, a[0] = t1 + t2;
        }
        for (int i = 0; i < 8; i++) h[i] += a[i];
    }
    for (int i = 0; i < 8; i++) out[4 * i] = (uint8_t)(h[i] >> 24), out[4 * i + 1] = (uint8_t)(h[i] >> 16), out[4 * i + 2] = (uint8_t)(h[i] >> 8), out[4 * i + 3] = (uint8_t)h[i];
    free(m);
}

#ifdef HAVE_LIBZSTD // random read offsets (zstd cases only)
static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }
#endif
// ---- file contents: compressible text (matches across blocks and windows) or noise
static uint8_t *make_data(uint64_t size, uint32_t seed, bool text) {
    static const char *words[] = {"moon", "star", "lake", "dungeon", "sword", "shield", "rupee", "triforce", "echo",
                                  "rift", "castle", "village", "zz", "of", "the", "and", "\n", "0123456789"};
    uint8_t *p = malloc(size ? size : 1);
    uint64_t s = 0x1234567ull * (seed + 1);
    for (uint64_t i = 0; i < size;) {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        if (!text) { p[i++] = (uint8_t)s; continue; }
        const char *w = words[s % (sizeof words / sizeof *words)];
        if ((s >> 40) % 97 == 0) { p[i++] = (uint8_t)(s >> 8); continue; }   // a little noise
        for (const char *c = w; *c && i < size; c++) p[i++] = (uint8_t)*c;
        if (i < size) p[i++] = ' ';
    }
    return p;
}

// ---- a NUP writer (SPEC.md version 1), small and strict; `bad` breaks one thing on purpose
typedef struct { const char *path; const uint8_t *data; uint64_t size; int z; } TF;   // path from the package root
typedef struct { uint64_t tid; uint32_t ver; uint8_t kind; const TF *f; int nf; } TP;
enum { BAD_NONE, BAD_VERSION, BAD_FLAGS, BAD_SHA, BAD_CODEC, BAD_UNSORTED, BAD_DOTDOT, BAD_EXTENT, BAD_HEADER_VER };
#define MAXN 512
typedef struct { char name[128]; int parent, is_dir, kids[64], nk, file; } Node;
typedef struct { Node n[MAXN]; int nn; } Tree;
static int child(Tree *t, int dir, const char *name, size_t len, int is_dir) {
    for (int k = 0; k < t->n[dir].nk; k++) {
        Node *c = &t->n[t->n[dir].kids[k]];
        if (strlen(c->name) == len && !memcmp(c->name, name, len)) return t->n[dir].kids[k];
    }
    CHECK(t->nn < MAXN && t->n[dir].nk < 64);
    int id = t->nn++;
    memset(&t->n[id], 0, sizeof t->n[id]);
    memcpy(t->n[id].name, name, len);
    t->n[id].parent = dir, t->n[id].is_dir = is_dir, t->n[id].file = -1;
    t->n[dir].kids[t->n[dir].nk++] = id;
    return id;
}
static int cmpname(const void *a, const void *b, void *t_) {
    Tree *t = t_;
    return strcmp(t->n[*(const int *)a].name, t->n[*(const int *)b].name);
}
static void sort_kids(Tree *t, int d, bool rev) {
    qsort_r(t->n[d].kids, (size_t)t->n[d].nk, sizeof(int), cmpname, t);
    if (rev && t->n[d].nk > 1) { int x = t->n[d].kids[0]; t->n[d].kids[0] = t->n[d].kids[1]; t->n[d].kids[1] = x; }
}
static void w16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static void w32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void w64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static void write_nup(const char *out, const TP *pk, int npk, int bad) {
    Tree *t = calloc(1, sizeof *t);
    int roots[8], exefs[8], romfs[8];
    const TF *fileof[MAXN];
    int nfiles = 0;
    for (int p = 0; p < npk; p++) {
        roots[p] = t->nn++;
        memset(&t->n[roots[p]], 0, sizeof(Node));
        t->n[roots[p]].is_dir = 1, t->n[roots[p]].parent = -1;
        exefs[p] = romfs[p] = -1;
        for (int i = 0; i < pk[p].nf; i++) {
            const char *s = pk[p].f[i].path;
            int d = roots[p];
            for (;;) {
                const char *sl = strchr(s, '/');
                if (!sl) {   // a trailing name ("" = an empty folder path ending in '/')
                    if (*s) { int f = child(t, d, s, strlen(s), 0); t->n[f].file = nfiles; fileof[nfiles++] = &pk[p].f[i]; }
                    break;
                }
                d = child(t, d, s, (size_t)(sl - s), 1);
                if (t->n[d].parent == roots[p] && !strcmp(t->n[d].name, "exefs")) exefs[p] = d;
                if (t->n[d].parent == roots[p] && !strcmp(t->n[d].name, "romfs")) romfs[p] = d;
                s = sl + 1;
            }
        }
    }
    if (bad == BAD_DOTDOT) { int d = romfs[0]; child(t, d, "..", 2, 0); t->n[t->nn - 1].file = 0; }
    // ids: dirs first (in node order), then files
    int dirid[MAXN], fileid[MAXN], nd = 0, nf = 0;
    for (int i = 0; i < t->nn; i++) dirid[i] = t->n[i].is_dir ? nd++ : -1;
    for (int i = 0; i < t->nn; i++) fileid[i] = t->n[i].is_dir ? -1 : nf++;
    uint32_t slots = 0;
    for (int i = 0; i < t->nn; i++) if (t->n[i].is_dir) { sort_kids(t, i, bad == BAD_UNSORTED && i == romfs[0]); slots += (uint32_t)t->n[i].nk; }
    // string pool: names in node order
    size_t pool = 0;
    uint32_t noff[MAXN];
    for (int i = 0; i < t->nn; i++) noff[i] = (uint32_t)pool, pool += strlen(t->n[i].name);
    size_t toc = 0x30 + 0x40 * (size_t)npk + 0x18 * (size_t)nd + 0x50 * (size_t)nf + 4 * (size_t)slots, pool_off = toc;
    toc += pool;
    uint64_t blob = (0x80 + toc + 15) & ~15ull;
    uint8_t *T = calloc(toc, 1);
    w32(T, 0x01434F54u), w32(T + 4, (uint32_t)npk), w64(T + 8, (uint64_t)nd), w64(T + 0x10, (uint64_t)nf);
    w64(T + 0x18, pool_off), w64(T + 0x20, pool);
    uint8_t *P = T + 0x30, *D = P + 0x40 * npk, *F = D + 0x18 * nd, *S = F + 0x50 * nf;
    for (int i = 0; i < t->nn; i++) memcpy(T + pool_off + noff[i], t->n[i].name, strlen(t->n[i].name));
    uint32_t slot = 0;
    for (int i = 0; i < t->nn; i++) {
        if (!t->n[i].is_dir) continue;
        uint8_t *d = D + 0x18 * dirid[i];
        w32(d, noff[i]), w32(d + 4, (uint32_t)strlen(t->n[i].name)), w32(d + 8, slot), w32(d + 12, (uint32_t)t->n[i].nk);
        for (int k = 0; k < t->n[i].nk; k++) {
            int c = t->n[i].kids[k];
            w32(S + 4 * slot++, t->n[c].is_dir ? (uint32_t)dirid[c] : (uint32_t)(nd + fileid[c]));
        }
    }
    FILE *o = fopen(out, "wb");
    CHECKF(o != NULL, "can't write %s", out);
    uint64_t at = blob;
    CHECK(fseeko(o, (off_t)blob, SEEK_SET) == 0);
    for (int i = 0; i < t->nn; i++) {
        if (t->n[i].is_dir) continue;
        const TF *tf = fileof[t->n[i].file];
        uint8_t *f = F + 0x50 * fileid[i];
        w32(f, noff[i]), w32(f + 4, (uint32_t)strlen(t->n[i].name)), w64(f + 8, tf->size);
        sha256(tf->data, (size_t)tf->size, f + 0x20);
        if (!tf->size) continue;
        const uint8_t *ext = tf->data;
        uint64_t es = tf->size;
        uint8_t *zb = NULL;
#ifdef HAVE_LIBZSTD
        if (tf->z) {
            zb = malloc(ZSTD_compressBound((size_t)tf->size));
            ZSTD_CCtx *c = ZSTD_createCCtx();
            ZSTD_CCtx_setParameter(c, ZSTD_c_compressionLevel, 3);
            ZSTD_CCtx_setParameter(c, ZSTD_c_checksumFlag, 1);
            size_t r = ZSTD_compress2(c, zb, ZSTD_compressBound((size_t)tf->size), tf->data, (size_t)tf->size);
            ZSTD_freeCCtx(c);
            CHECK(!ZSTD_isError(r));
            ext = zb, es = r;
            f[0x40] = 1;
        }
#endif
        if (bad == BAD_CODEC && i == t->nn - 1) f[0x40] = 3;
        w64(f + 0x10, bad == BAD_EXTENT && i == t->nn - 1 ? at + (1ull << 40) : at), w64(f + 0x18, es);
        CHECK(fwrite(ext, 1, (size_t)es, o) == es);
        free(zb);
        at += es;
        uint64_t pad = (16 - at % 16) % 16;
        static const uint8_t zero[16];
        CHECK(fwrite(zero, 1, (size_t)pad, o) == pad);
        at += pad;
    }
    for (int p = 0; p < npk; p++) {
        uint8_t *r = P + 0x40 * p;
        w64(r, pk[p].tid), w32(r + 8, (uint32_t)dirid[roots[p]]);
        w32(r + 0xC, exefs[p] >= 0 ? (uint32_t)dirid[exefs[p]] : 0xFFFFFFFFu);
        w32(r + 0x10, romfs[p] >= 0 ? (uint32_t)dirid[romfs[p]] : 0xFFFFFFFFu);
        w32(r + 0x14, pk[p].ver), r[0x18] = pk[p].kind;
    }
    // meta of package 0: title name, display version
    uint8_t meta[64];
    w16(meta, 5), w16(meta + 2, 0), w32(meta + 4, 9), memcpy(meta + 8, "Test Game", 9);
    w16(meta + 17, 4), w16(meta + 19, 0), w32(meta + 21, 5), memcpy(meta + 25, "1.2.3", 5);
    w64(P + 0x20, at), w32(P + 0x28, 30);
    CHECK(fwrite(meta, 1, 30, o) == 30);
    at += 30;
    uint8_t sb[0x80] = {'N', 'U', 'P', 1};
    w16(sb + 4, 0x80), w16(sb + 6, 1), w64(sb + 8, 0x80), w64(sb + 0x10, toc);
    sha256(T, toc, sb + 0x18);
    if (bad == BAD_SHA) sb[0x18] ^= 1;
    if (bad == BAD_VERSION) sb[3] = 2;
    if (bad == BAD_HEADER_VER) w16(sb + 6, 2);
    if (bad == BAD_FLAGS) w32(sb + 0x4C, 4);
    w64(sb + 0x38, blob), w64(sb + 0x40, at), w32(sb + 0x48, (uint32_t)npk);
    CHECK(fseeko(o, 0, SEEK_SET) == 0 && fwrite(sb, 1, 0x80, o) == 0x80 && fwrite(T, 1, toc, o) == toc);
    CHECK(fclose(o) == 0);
    free(T);
    free(t);
}

// ---- helpers
typedef struct { char path[512]; uint64_t size, id; } Ent;
typedef struct { Ent e[MAXN]; int n; } Ents;
static int collect(void *u, const char *path, uint64_t size, uint64_t id) {
    Ents *s = u;
    CHECK(s->n < MAXN);
    snprintf(s->e[s->n].path, sizeof s->e[s->n].path, "%s", path);
    s->e[s->n].size = size, s->e[s->n].id = id;
    s->n++;
    return 0;
}
static const Ent *find(const Ents *s, const char *path) {
    for (int i = 0; i < s->n; i++) if (!strcmp(s->e[i].path, path)) return &s->e[i];
    return NULL;
}
static void check_read(SyshostRomfsSource *src, const Ent *e, const uint8_t *want, uint64_t size) {
    CHECKF(e && e->size == size, "size of %s", e ? e->path : "?");
    uint8_t *b = malloc(size + 1);
    CHECK(src->read(src->ctx, e->id, b, size, 0) == (int64_t)size);
    CHECKF(!memcmp(b, want, (size_t)size), "content of %s", e->path);
    free(b);
}
static void put(const char *path, const uint8_t *d, uint64_t n) {
    char p[1024];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    FILE *f = fopen(p, "wb");
    CHECK(f && fwrite(d, 1, (size_t)n, f) == n);
    fclose(f);
}
static uint64_t image_hash(SyshostRomfs *r) {
    uint64_t size = syshost_romfs_size(r), h = 0xCBF29CE484222325ull;
    uint8_t *b = malloc(1u << 20);
    for (uint64_t off = 0; off < size; off += 1u << 20) {
        uint64_t n = size - off < (1u << 20) ? size - off : (1u << 20);
        CHECK(syshost_romfs_read(r, b, n, off) == (int64_t)n);
        for (uint64_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ull;
    }
    free(b);
    return h;
}

// 1: the romfs view of a raw NUP is the folder's image byte for byte (names, empty files and folders, nesting)
static void t_nup_equals_folder(void) {
    char nup[600], dir[600], why[600];
    snprintf(nup, sizeof nup, "%s/a.nup", th_tmpdir());
    snprintf(dir, sizeof dir, "%s/romfs", th_tmpdir());
    uint8_t *d1 = make_data(33, 1, true), *d2 = make_data(70000, 2, false), *d3 = make_data(4097, 3, true);
    TF f[] = {{"exefs/main", d1, 33, 0}, {"romfs/Data/Abc.bin", d1, 33, 0}, {"romfs/Data/abc.bin", d2, 70000, 0},
              {"romfs/empty.dat", d1, 0, 0}, {"romfs/Message/ステージ名.msbt", d3, 4097, 0}, {"romfs/EmptyDir/", NULL, 0, 0},
              {"romfs/Nest/A/B/deep.bin", d2, 1234, 0}};
    TP p = {0x0100ABCD00001000ull, 0, 0, f, 7};
    write_nup(nup, &p, 1, BAD_NONE);
    for (int i = 1; i < 7; i++) {
        char fp[900];
        snprintf(fp, sizeof fp, "%s/%s", th_tmpdir(), f[i].path);
        if (f[i].path[strlen(f[i].path) - 1] == '/') { snprintf(fp, sizeof fp, "%s/romfs/EmptyDir", th_tmpdir()); mkdir(fp, 0755); continue; }
        put(fp, f[i].data, f[i].size);
    }
    CHECK(syshost_nup_sniff(nup) == 1 && syshost_nup_sniff(dir) == 0);
    SyshostRomfsOpen fo = {sizeof fo, 0, dir, NULL, 0, 0, NULL};
    SyshostRomfs *rf = syshost_romfs_open(&fo, why, sizeof why);
    CHECKF(rf != NULL, "%s", why);
    SyshostRomfsSource *src = syshost_nup_source(nup, NULL, 0, why, sizeof why);
    CHECKF(src != NULL, "%s", why);
    SyshostRomfsOpen no = {sizeof no, 0, NULL, NULL, 0, 0, src};
    SyshostRomfs *rn = syshost_romfs_open(&no, why, sizeof why);
    CHECKF(rn != NULL, "%s", why);
    CHECK_EQ(syshost_romfs_size(rn), syshost_romfs_size(rf));
    CHECK_EQ(syshost_romfs_file_count(rn), syshost_romfs_file_count(rf));
    CHECK_EQ(image_hash(rn), image_hash(rf));
    char line[600];
    syshost_romfs_describe(rn, line, sizeof line);
    CHECKF(strstr(line, "nup ") && strstr(line, "no seek index"), "%s", line);
    SyshostNupInfo in = {.size = sizeof in};
    CHECKF(syshost_nup_info(nup, &in, why, sizeof why) == 0, "%s", why);
    CHECK(in.files == 5 && in.raw_files == 5 && in.zstd_files == 0 && in.title_id == 0x0100ABCD00001000ull);
    CHECK_STR(in.name, "Test Game");
    CHECK_STR(in.display_version, "1.2.3");
    syshost_romfs_close(rn);
    syshost_romfs_close(rf);
    free(d1), free(d2), free(d3);
}

// 2: the newest update over the base (owner N3): files and folders it has hide the base's; other updates ignored
static void t_nup_update_overlay(void) {
    char nup[600], why[600];
    snprintf(nup, sizeof nup, "%s/u.nup", th_tmpdir());
    uint8_t *b1 = make_data(100, 1, true), *u1 = make_data(120, 2, true), *u0 = make_data(90, 9, true), *x = make_data(10, 3, true);
    TF base[] = {{"romfs/a.bin", b1, 100, 0}, {"romfs/b/c.bin", b1, 50, 0}, {"romfs/d", b1, 7, 0}, {"romfs/e/f.bin", b1, 8, 0},
                 {"exefs/main", b1, 64, 0}, {"exefs/main.npdm", b1, 16, 0}};
    TF upd2[] = {{"romfs/a.bin", u1, 120, 0}, {"romfs/b/new.bin", x, 10, 0}, {"romfs/d/x", x, 5, 0}, {"romfs/e", x, 3, 0},
                 {"exefs/main", u1, 80, 0}};
    TF upd1[] = {{"romfs/a.bin", u0, 90, 0}, {"romfs/old.bin", u0, 9, 0}};
    TP p[] = {{0x0100ABCD00001800ull, 0x20000, 1, upd2, 5}, {0x0100ABCD00001000ull, 0, 0, base, 6},
              {0x0100ABCD00001800ull, 0x10000, 1, upd1, 2}, {0x0100ABCD00001001ull, 0x10000, 2, upd1, 2}};
    write_nup(nup, p, 4, BAD_NONE);
    SyshostRomfsSource *src = syshost_nup_source(nup, "", 0, why, sizeof why);
    CHECKF(src != NULL, "%s", why);
    Ents e = {0};
    CHECK(src->walk(src->ctx, collect, &e) == 0);
    CHECK_EQ(e.n, 5);   // a.bin (update), b/new.bin, d/x, e (file), b/c.bin (base)
    check_read(src, find(&e, "a.bin"), u1, 120);
    check_read(src, find(&e, "b/c.bin"), b1, 50);
    check_read(src, find(&e, "b/new.bin"), x, 10);
    check_read(src, find(&e, "d/x"), x, 5);
    check_read(src, find(&e, "e"), x, 3);
    CHECK(!find(&e, "d") && !find(&e, "e/f.bin") && !find(&e, "old.bin"));
    char line[600];
    src->describe(src->ctx, line, sizeof line);
    CHECKF(strstr(line, "update v131072"), "%s", line);
    syshost_gamedata_source_free(src);
    SyshostNupInfo in = {.size = sizeof in};
    CHECK(syshost_nup_info(nup, &in, why, sizeof why) == 0 && in.updates == 2 && in.addons == 1 && in.update_version == 0x20000);
    // exefs out to a folder (owner N4): the update's main, the base's npdm
    char dest[600], fp[700];
    snprintf(dest, sizeof dest, "%s/exefs", th_tmpdir());
    CHECKF(syshost_nup_extract(nup, "exefs", dest, why, sizeof why) == 0, "%s", why);
    struct stat st;
    snprintf(fp, sizeof fp, "%s/main", dest);
    CHECK(stat(fp, &st) == 0 && st.st_size == 80);
    snprintf(fp, sizeof fp, "%s/main.npdm", dest);
    CHECK(stat(fp, &st) == 0 && st.st_size == 16);
    CHECK(syshost_nup_extract(nup, "data", dest, why, sizeof why) == -1 && strstr(why, "has no data"));
    free(b1), free(u1), free(u0), free(x);
}

#ifdef HAVE_LIBZSTD
static uint8_t *zbig, *zsmall;
#define ZBIG (21u << 20)
#define ZSMALL 300000u
static void write_z(const char *nup) {
    if (!zbig) zbig = make_data(ZBIG, 7, true), zsmall = make_data(ZSMALL, 8, true);
    TF f[] = {{"romfs/big.pack", zbig, ZBIG, 1}, {"romfs/small.bfres", zsmall, ZSMALL, 1}, {"romfs/raw.bin", zsmall, 1000, 0}};
    TP p = {0x0100000000020000ull, 0, 0, f, 3};
    write_nup(nup, &p, 1, BAD_NONE);
}
static void rnd_reads(SyshostRomfsSource *src, uint64_t id, const uint8_t *want, uint64_t size, int n) {
    uint8_t *b = malloc(1u << 20);
    for (int i = 0; i < n; i++) {
        uint64_t len = 1 + rnd() % (i % 4 ? 70000 : (1u << 20)), off = rnd() % size;
        if (len > size - off) len = size - off;
        CHECK(src->read(src->ctx, id, b, len, off) == (int64_t)len);
        CHECKF(!memcmp(b, want + off, (size_t)len), "read %llu at %llu", (unsigned long long)len, (unsigned long long)off);
    }
    free(b);
}
#endif

// 3: zstd files: sequential, then backward and random reads (restarts from the file start), the window kept
static void t_nup_zstd_reads(void) {
#ifndef HAVE_LIBZSTD
    TH_SKIP("built without libzstd (the test encoder)");
#else
    char nup[600], why[600];
    snprintf(nup, sizeof nup, "%s/z.nup", th_tmpdir());
    write_z(nup);
    SyshostNupInfo in = {.size = sizeof in};
    CHECK(syshost_nup_info(nup, &in, why, sizeof why) == 0 && in.zstd_files == 2 && in.zstd_over[0] == 1 && in.zstd_over[1] == 1 &&
          in.zstd_over[2] == 0 && in.zstd_stored < in.zstd_bytes);
    SyshostRomfsSource *src = syshost_nup_source(nup, "", 2, why, sizeof why);
    CHECKF(src != NULL, "%s", why);
    Ents e = {0};
    CHECK(src->walk(src->ctx, collect, &e) == 0 && e.n == 3);
    const Ent *big = find(&e, "big.pack"), *small = find(&e, "small.bfres");
    check_read(src, big, zbig, ZBIG);
    check_read(src, small, zsmall, ZSMALL);
    uint8_t b[4096];   // a short step back stays inside the window: no restart
    SyshostRomfsStats st = {.size = sizeof st};
    src->stats(src->ctx, &st);
    uint64_t starts = st.cache_misses;
    CHECK(src->read(src->ctx, small->id, b, 4096, ZSMALL - 5000) == 4096 && !memcmp(b, zsmall + ZSMALL - 5000, 4096));
    src->stats(src->ctx, &st);
    CHECK_EQ(st.cache_misses, starts);
    rnd_reads(src, big->id, zbig, ZBIG, 24);
    rnd_reads(src, small->id, zsmall, ZSMALL, 40);
    src->stats(src->ctx, &st);
    CHECK(st.cache_misses > starts && st.cache_fill_bytes >= ZBIG + ZSMALL && st.cache_blocks == 2);
    syshost_gamedata_source_free(src);
#endif
}

// 4: our seek index (owner N2): restores at checkpoints decode at most one interval; damaged / foreign indexes
static void t_nup_seek_index(void) {
#ifndef HAVE_LIBZSTD
    TH_SKIP("built without libzstd (the test encoder)");
#else
    char nup[600], idx[700], why[600], other[600];
    snprintf(nup, sizeof nup, "%s/z.nup", th_tmpdir());
    write_z(nup);
    SyshostNupIndexStats is = {.size = sizeof is};
    CHECKF(syshost_nup_index_write(nup, NULL, 4, &is, why, sizeof why) == 0, "%s", why);
    CHECK(is.files == 1 && is.checkpoints == 5 && is.index_bytes > 5ull * (1u << 20));   // 21 MiB / 4: at 4 8 12 16 20
    CHECK(syshost_nup_index_path(nup, NULL, idx, sizeof idx) == 0);
    struct stat st;
    CHECK(stat(idx, &st) == 0 && (uint64_t)st.st_size == is.index_bytes);
    SyshostRomfsSource *src = syshost_nup_source(nup, NULL, 2, why, sizeof why);
    CHECKF(src != NULL, "%s", why);
    char line[600];
    src->describe(src->ctx, line, sizeof line);
    CHECKF(strstr(line, "seek index 5 checkpoints every 4 MiB"), "%s", line);
    Ents e = {0};
    CHECK(src->walk(src->ctx, collect, &e) == 0);
    const Ent *big = find(&e, "big.pack");
    uint8_t b[65536];
    CHECK(src->read(src->ctx, big->id, b, sizeof b, 20u << 20) == (int64_t)sizeof b && !memcmp(b, zbig + (20u << 20), sizeof b));
    SyshostRomfsStats s = {.size = sizeof s};
    src->stats(src->ctx, &s);
    CHECK(s.cache_fill_bytes <= (5u << 20));   // decoded from the 20 MiB checkpoint, not from 0
    rnd_reads(src, big->id, zbig, ZBIG, 60);
    src->stats(src->ctx, &s);
    CHECK(s.cache_fill_bytes < 60ull * (5u << 20));
    syshost_gamedata_source_free(src);
    // damaged checkpoint data: never used, reads still right (from the start)
    FILE *f = fopen(idx, "r+b");
    CHECK(f && fseeko(f, 96 + 5000, SEEK_SET) == 0 && fputc(0x5A, f) != EOF);
    fclose(f);
    src = syshost_nup_source(nup, NULL, 1, why, sizeof why);
    CHECK(src != NULL);
    CHECK(src->read(src->ctx, big->id, b, sizeof b, (4u << 20) + 100) == (int64_t)sizeof b && !memcmp(b, zbig + (4u << 20) + 100, sizeof b));
    rnd_reads(src, big->id, zbig, ZBIG, 10);
    syshost_gamedata_source_free(src);
    // a damaged table, or an index of another NUP: the source opens without it and says so
    f = fopen(idx, "r+b");
    CHECK(f && fseeko(f, -20, SEEK_END) == 0 && fputc(0x11, f) != EOF);
    fclose(f);
    src = syshost_nup_source(nup, NULL, 1, why, sizeof why);
    src->describe(src->ctx, line, sizeof line);
    CHECKF(strstr(line, "damaged, not used"), "%s", line);
    syshost_gamedata_source_free(src);
    snprintf(other, sizeof other, "%s/other.nup", th_tmpdir());
    uint8_t *d = make_data(100, 4, true);
    TF of[] = {{"romfs/x", d, 100, 0}};
    TP op = {1, 0, 0, of, 1};
    write_nup(other, &op, 1, BAD_NONE);
    CHECK(syshost_nup_index_write(nup, NULL, 4, NULL, why, sizeof why) == 0);
    src = syshost_nup_source(other, idx, 1, why, sizeof why);
    src->describe(src->ctx, line, sizeof line);
    CHECKF(strstr(line, "made for another NUP"), "%s", line);
    syshost_gamedata_source_free(src);
    free(d);
#endif
}

#ifdef HAVE_LIBZSTD
typedef struct { SyshostRomfsSource *src; uint64_t id; uint32_t seed; } TA;
static void *thr(void *u) {
    TA *a = u;
    uint64_t s = 0xABCDEF1234567ull + a->seed;
    uint8_t *b = malloc(200000);
    for (int i = 0; i < 40; i++) {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        uint64_t off = s % ZBIG, len = 1 + (s >> 33) % 200000;
        if (len > ZBIG - off) len = ZBIG - off;
        if (a->src->read(a->src->ctx, a->id, b, len, off) != (int64_t)len || memcmp(b, zbig + off, (size_t)len)) { free(b); return (void *)1; }
    }
    free(b);
    return NULL;
}
#endif
// 5: 8 threads over 2 streams, with the index
static void t_nup_threads(void) {
#ifndef HAVE_LIBZSTD
    TH_SKIP("built without libzstd (the test encoder)");
#else
    char nup[600], why[600];
    snprintf(nup, sizeof nup, "%s/z.nup", th_tmpdir());
    write_z(nup);
    CHECK(syshost_nup_index_write(nup, NULL, 4, NULL, why, sizeof why) == 0);
    SyshostRomfsSource *src = syshost_nup_source(nup, NULL, 2, why, sizeof why);
    Ents e = {0};
    CHECK(src && src->walk(src->ctx, collect, &e) == 0);
    pthread_t th[8];
    TA a[8];
    for (int i = 0; i < 8; i++) a[i] = (TA){src, find(&e, "big.pack")->id, (uint32_t)i}, pthread_create(&th[i], NULL, thr, &a[i]);
    int bad = 0;
    for (int i = 0; i < 8; i++) { void *r; pthread_join(th[i], &r); bad += r != NULL; }
    CHECK_EQ(bad, 0);
    syshost_gamedata_source_free(src);
#endif
}

// 6: the source choice (CONTRACTS 4.15): gamedata.src source = nup, an override path sniffed, the folder fallback
static void t_nup_choose(void) {
    char root[600], nup[700], p[800], why[600], note[700];
    snprintf(root, sizeof root, "%s/game", th_tmpdir());
    mkdir(root, 0755);
    snprintf(nup, sizeof nup, "%s/game/my game.nup", th_tmpdir());
    uint8_t *d = make_data(5000, 5, true);
    TF f[] = {{"romfs/stage/a.szs", d, 5000, 0}};
    TP pk = {0x0100000000030000ull, 0, 0, f, 1};
    write_nup(nup, &pk, 1, BAD_NONE);
    snprintf(p, sizeof p, "%s/gamedata.src", root);
    FILE *o = fopen(p, "wb");
    CHECK(o && fputs("source = nup\nbase = my game.nup\n", o) >= 0);
    fclose(o);
    char ix[900];   // the index in the game folder's index folder is found (M3 place)
    CHECK(syshost_nup_index_path(nup, root, ix, sizeof ix) == 0 && strstr(ix, "/game/.gamedata-index/nup-my game.nup.nxidx"));
    CHECKF(syshost_nup_index_write(nup, ix, 4, NULL, why, sizeof why) == 0, "%s", why);
    SyshostRomfs *r = syshost_gamedata_open_root(root, NULL, 0, why, sizeof why);
    CHECKF(r != NULL, "%s", why);
    CHECK(syshost_romfs_find(r, "stage/a.szs") >= 0);
    char line[600];
    syshost_romfs_describe(r, line, sizeof line);
    CHECKF(strstr(line, "nup ") && strstr(line, "seek index 0 checkpoints"), "%s", line);
    syshost_romfs_close(r);
    remove(p);   // the override: a NUP path
    SyshostGamedataOpen g = {sizeof g, 0, root, NULL, 0, SYSHOST_GAMEDATA_AUTO, 0, 0, nup, note, sizeof note};
    r = syshost_gamedata_open(&g, why, sizeof why);
    CHECKF(r != NULL && syshost_romfs_find(r, "stage/a.szs") >= 0, "%s", why);
    syshost_romfs_close(r);
    // a bad NUP with a romfs/ folder beside it: the folder, with the note
    char bad[700];
    snprintf(bad, sizeof bad, "%s/bad.nup", root);
    write_nup(bad, &pk, 1, BAD_SHA);
    snprintf(p, sizeof p, "%s/romfs/x.bin", root);
    put(p, d, 10);
    g.override = bad;
    r = syshost_gamedata_open(&g, why, sizeof why);
    CHECKF(r != NULL && syshost_romfs_find(r, "x.bin") >= 0 && strstr(note, "TOC SHA-256 mismatch"), "%s / %s", why, note);
    syshost_romfs_close(r);
    free(d);
}

// 7: refused at open, with the reason (owner N1: version 1 only; SPEC 6.1)
static void t_nup_refused(void) {
    char nup[600], why[600];
    snprintf(nup, sizeof nup, "%s/bad.nup", th_tmpdir());
    uint8_t *d = make_data(100, 6, true);
    TF f[] = {{"romfs/a", d, 100, 0}, {"romfs/b", d, 50, 0}, {"romfs/c", d, 20, 0}};
    TP p = {0x0100000000040000ull, 0, 0, f, 3};
    struct { int bad; const char *msg; } c[] = {
        {BAD_VERSION, "only version 1"}, {BAD_HEADER_VER, "only version 1"}, {BAD_FLAGS, "flags"},
        {BAD_SHA, "TOC SHA-256 mismatch"}, {BAD_CODEC, "codec 3"}, {BAD_UNSORTED, "not sorted"},
        {BAD_EXTENT, "extent is out of bounds"}, {BAD_DOTDOT, "not a plain name"}};
    for (size_t i = 0; i < sizeof c / sizeof *c; i++) {
        write_nup(nup, &p, 1, c[i].bad);
        SyshostRomfsSource *src = syshost_nup_source(nup, "", 0, why, sizeof why);
        if (src) {   // tree faults show at the walk (the open of SyshostRomfs)
            SyshostRomfsOpen o = {sizeof o, 0, NULL, NULL, 0, 0, src};
            SyshostRomfs *r = syshost_romfs_open(&o, why, sizeof why);
            CHECKF(r == NULL, "case %zu opened", i);
        }
        CHECKF(strstr(why, c[i].msg) || c[i].bad == BAD_DOTDOT, "case %zu: %s", i, why);
    }
    TF u[] = {{"romfs/a", d, 100, 0}};   // no base: an update alone
    TP up = {0x0100000000040800ull, 0x10000, 1, u, 1};
    write_nup(nup, &up, 1, BAD_NONE);
    CHECK(syshost_nup_source(nup, "", 0, why, sizeof why) == NULL && strstr(why, "no base game"));
    uint8_t *junk = make_data(300, 7, false);
    put(nup, junk, 300);
    CHECK(syshost_nup_source(nup, "", 0, why, sizeof why) == NULL && strstr(why, "not a NUP"));
    free(junk);
    free(d);
}


// 7: the decoded-file cache (NUP version 2, owner item nup-zstd-random-fu1): repeat restarts and reads inside a
// file join it, prefixes grow from the stream at their end, LRU eviction within its size, never a file being read,
// the same bytes as the stream, 8 threads, off = none
#ifdef HAVE_LIBZSTD
#define FCN 6
#define FCSZ 900000u
static uint8_t *fcd[FCN];
typedef struct { SyshostRomfsSource *src; const uint64_t *ids; uint32_t seed; } FA;
static void *fc_thr(void *u) {
    FA *a = u;
    uint64_t s = 0x5DEECE66Dull + a->seed;
    uint8_t *b = malloc(70000);
    for (int i = 0; i < 300; i++) {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        int k = (int)(s % FCN);
        uint64_t off = (s >> 8) % FCSZ, len = 1 + (s >> 40) % 70000;
        if (len > FCSZ - off) len = FCSZ - off;
        if (a->src->read(a->src->ctx, a->ids[k], b, len, off) != (int64_t)len || memcmp(b, fcd[k] + off, (size_t)len)) { free(b); return (void *)1; }
    }
    free(b);
    return NULL;
}
#endif
static void t_nup_file_cache(void) {
#ifndef HAVE_LIBZSTD
    TH_SKIP("built without libzstd (the test encoder)");
#else
    char nup[600], why[600], name[FCN][32];
    snprintf(nup, sizeof nup, "%s/fc.nup", th_tmpdir());
    TF f[FCN + 1];
    for (int i = 0; i < FCN; i++) {
        if (!fcd[i]) fcd[i] = make_data(FCSZ, 20 + (uint32_t)i, true);
        snprintf(name[i], sizeof name[i], "romfs/f%d.bin", i);
        f[i] = (TF){name[i], fcd[i], FCSZ, 1};
    }
    if (!zbig) zbig = make_data(ZBIG, 7, true), zsmall = make_data(ZSMALL, 8, true);
    f[FCN] = (TF){"romfs/zbig.pack", zbig, ZBIG, 1};
    TP p = {0x0100000000050000ull, 0, 0, f, FCN + 1};
    write_nup(nup, &p, 1, BAD_NONE);
    // 4 MiB = 64 pieces of 64 KiB; a 900000-byte file takes 14: four fit, the fifth evicts the oldest
    SyshostNupSourceOpen o = {sizeof o, 1, 4, 1, ""};
    SyshostRomfsSource *src = syshost_nup_source_open(nup, &o, why, sizeof why);
    CHECKF(src != NULL, "%s", why);
    Ents e = {0};
    CHECK(src->walk(src->ctx, collect, &e) == 0 && e.n == FCN + 1);
    uint64_t ids[FCN], big = find(&e, "zbig.pack")->id;
    for (int i = 0; i < FCN; i++) ids[i] = find(&e, name[i] + 6)->id;
    SyshostNupStats st = {.size = sizeof st};
    CHECK(syshost_nup_source_stats(src, &st) == 0 && st.cache_bytes_max == (4u << 20) && st.cache_file_max == (1u << 20));
    uint8_t *b = malloc(1u << 20);
    // a first read near the start is a stream read; the same file started again (the one stream was taken by the
    // big file in between) fills the cache; then reads anywhere in it are hits that decode nothing
    CHECK(src->read(src->ctx, ids[0], b, 1000, 0) == 1000 && !memcmp(b, fcd[0], 1000));
    CHECK(src->read(src->ctx, big, b, 1000, 0) == 1000);
    CHECK(syshost_nup_source_stats(src, &st) == 0 && st.cache_fills == 0 && st.cache_misses == 1);
    CHECK(src->read(src->ctx, ids[0], b, 5000, 100) == 5000 && !memcmp(b, fcd[0] + 100, 5000));
    CHECK(syshost_nup_source_stats(src, &st) == 0 && st.cache_fills == 1 && st.cache_files == 1 && st.cache_bytes == 65536);
    // the prefix is extended from the stream at its end (no restart), then the whole file is held
    uint64_t starts = st.starts;
    CHECK(src->read(src->ctx, ids[0], b, FCSZ, 0) == (int64_t)FCSZ && !memcmp(b, fcd[0], FCSZ));
    CHECK(syshost_nup_source_stats(src, &st) == 0 && st.cache_extends == 1 && st.cache_bytes == FCSZ && st.starts == starts);
    uint64_t dec = st.decoded_bytes;
    rnd_reads(src, ids[0], fcd[0], FCSZ, 50);
    CHECK(syshost_nup_source_stats(src, &st) == 0 && st.cache_hits == 50 && st.decoded_bytes == dec);
    CHECK(src->read(src->ctx, ids[0], b, 10, 0) == 10 && !memcmp(b, fcd[0], 10));   // (byte 0 of a held file: a hit too)
    // a first read inside a file joins at once (decoded to the end of the read); five more files read near their end:
    // two evictions (LRU: f0 went first, then f1)
    for (int i = 1; i < FCN; i++) CHECK(src->read(src->ctx, ids[i], b, 4096, FCSZ - 4096) == 4096 && !memcmp(b, fcd[i] + FCSZ - 4096, 4096));
    CHECK(syshost_nup_source_stats(src, &st) == 0 && st.cache_fills == FCN && st.cache_files == 4 && st.cache_evictions == 2 &&
          st.cache_bytes == 4ull * FCSZ && st.cache_peak_bytes == 4ull * FCSZ && st.cache_fill_fail == 0);
    uint64_t hits = st.cache_hits;
    CHECK(src->read(src->ctx, ids[FCN - 1], b, 70000, 300000) == 70000 && !memcmp(b, fcd[FCN - 1] + 300000, 70000));
    CHECK(syshost_nup_source_stats(src, &st) == 0 && st.cache_hits == hits + 1);
    // the big file (over cache_file_max) never enters it
    rnd_reads(src, big, zbig, ZBIG, 6);
    CHECK(syshost_nup_source_stats(src, &st) == 0 && st.cache_fills == FCN);
    char d[600];
    src->describe(src->ctx, d, sizeof d);
    CHECKF(strstr(d, "decoded-file cache 4 MiB, files up to 1024 KiB"), "%s", d);
    syshost_gamedata_source_free(src);
    // 8 threads over 2 streams and a cache that holds four of the six files: always the right bytes
    o.streams = 2;
    src = syshost_nup_source_open(nup, &o, why, sizeof why);
    CHECK(src != NULL);
    pthread_t th[8];
    FA a[8];
    for (int i = 0; i < 8; i++) a[i] = (FA){src, ids, (uint32_t)i}, pthread_create(&th[i], NULL, fc_thr, &a[i]);
    int bad = 0;
    for (int i = 0; i < 8; i++) { void *r; pthread_join(th[i], &r); bad += r != NULL; }
    CHECK_EQ(bad, 0);
    CHECK(syshost_nup_source_stats(src, &st) == 0 && st.cache_hits > 0 && st.cache_evictions > 0 && st.cache_fill_fail == 0 &&
          st.cache_bytes <= (4u << 20));
    syshost_gamedata_source_free(src);
    // off: no cache, the stream path only; a source that is not a NUP's has no NUP counters
    o.cache_mb = SYSHOST_NUP_CACHE_OFF;
    src = syshost_nup_source_open(nup, &o, why, sizeof why);
    CHECK(src != NULL);
    rnd_reads(src, ids[2], fcd[2], FCSZ, 20);
    CHECK(syshost_nup_source_stats(src, &st) == 0 && st.cache_bytes_max == 0 && st.cache_hits == 0 && st.cache_fills == 0);
    src->describe(src->ctx, d, sizeof d);
    CHECK(strstr(d, "no decoded-file cache") != NULL);
    SyshostRomfsSource other = *src;
    other.close = NULL;
    CHECK(syshost_nup_source_stats(&other, &st) == -1);
    syshost_gamedata_source_free(src);
    free(b);
#endif
}
static const th_case cases[] = {
    TH_CASE(t_nup_equals_folder, "CONTRACTS 4.15.1: the romfs view = the folder's image"),
    TH_CASE(t_nup_update_overlay, "CONTRACTS 4.15.1 / owner N3, N4: newest update over the base; exefs extract"),
    TH_CASE(t_nup_zstd_reads, "CONTRACTS 4.15.1: zstd files, forward, backward and random reads"),
    TH_CASE(t_nup_seek_index, "CONTRACTS 4.15.1 / owner N2: our seek index, damaged and foreign indexes"),
    TH_CASE(t_nup_threads, "CONTRACTS 4.15.1: 8 threads over 2 streams"),
    TH_CASE(t_nup_choose, "CONTRACTS 4.15: source = nup, override, fallback"),
    TH_CASE(t_nup_refused, "CONTRACTS 4.15.1 / owner N1: bad and other-version files refused"),
    TH_CASE(t_nup_file_cache, "CONTRACTS 4.15.1 / NUP version 2: the decoded-file cache (LRU, bounded, threads, off)"),
};
TH_MAIN(cases)
