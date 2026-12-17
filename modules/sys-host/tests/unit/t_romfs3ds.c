// tests/unit/t_romfs3ds.c: the 3DS RomFS layout and 3DS images as sources (include/syshost_romfs.h version 5,
// include/syshost_gamedata.h version 2, CONTRACTS 4.15.2). The served CTR image is checked with this file's own
// level-3 reader (header, tables, hash lookups by UTF-16 name, data bytes); a CTR image read back as a source (bare
// level 3, behind a synthetic IVFC header, from a file and through gamedata.src) gives the same tree; layout NX is
// unchanged; bad 3DS images are refused. Synthetic files made here only: no game data.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_gamedata.h"
#include "syshost_romfs.h"

#include <stdbool.h>
#include <sys/stat.h>

static void put(const char *root, const char *rel, uint64_t size, uint32_t seed) {
    char p[8192];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    for (char *s = p + 1; *s; s++)   // mkdir -p of its folder
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    FILE *f = fopen(p, "wb");
    CHECKF(f != NULL, "can't write %s", p);
    for (uint64_t i = 0; i < size; i++) fputc((int)(uint8_t)(i * 131u + seed * 7u + (i >> 9)), f);
    fclose(f);
}
static void mkdir_p(const char *root, const char *rel) {
    char p[8192];
    snprintf(p, sizeof p, "%s/%s/", root, rel);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
}
// a tree with what the 3DS layout has to get right: non-ASCII names (2-, 3- and 4-byte UTF-8, the last a surrogate
// pair in UTF-16), sizes that need padding, empty files and folders, nesting, many entries (bucket counts past 19)
static void tree(const char *root) {
    put(root, "a.bin", 33, 1);
    put(root, "b.bin", 0, 0);
    put(root, "Data/Stage/W1-1.szs", 4097, 2);
    put(root, "Data/Stage/W1-2.szs", 16, 3);
    put(root, "Message/\xc3\xa9t\xc3\xa9.msbt", 100, 4);                 // été
    put(root, "Message/\xe3\x82\xb9\xe3\x83\x86.msbt", 70001, 5);       // ステ
    put(root, "Message/\xf0\x9f\x8d\x84.bin", 7, 6);                    // U+1F344 (surrogate pair)
    mkdir_p(root, "EmptyDir");
    mkdir_p(root, "Nest/Child/Grandchild");
    put(root, "Nest/Child/x", 1, 7);
    char rel[64];
    for (int i = 0; i < 40; i++) {
        snprintf(rel, sizeof rel, "Many/f%02d.dat", i);
        put(root, rel, (uint64_t)(i * 37 % 300), (uint32_t)(10 + i));
    }
}

// ---- this file's own level-3 reader
static uint32_t u32at(const uint8_t *b, uint64_t o) { uint32_t v; memcpy(&v, b + o, 4); return v; }
static uint64_t u64at(const uint8_t *b, uint64_t o) { uint64_t v; memcpy(&v, b + o, 8); return v; }
static int to16(const char *s, size_t n, uint16_t *u) {   // valid UTF-8 only (the test's own names)
    int k = 0;
    const unsigned char *p = (const unsigned char *)s;
    for (size_t i = 0; i < n;) {
        uint32_t c = p[i];
        if (c < 0x80) i += 1;
        else if (c < 0xE0) c = (c & 0x1F) << 6 | (p[i + 1] & 0x3F), i += 2;
        else if (c < 0xF0) c = (c & 0x0F) << 12 | (p[i + 1] & 0x3F) << 6 | (p[i + 2] & 0x3F), i += 3;
        else c = (c & 0x07) << 18 | (p[i + 1] & 0x3F) << 12 | (p[i + 2] & 0x3F) << 6 | (p[i + 3] & 0x3F), i += 4;
        if (c >= 0x10000) c -= 0x10000, u[k++] = (uint16_t)(0xD800 | c >> 10), u[k++] = (uint16_t)(0xDC00 | (c & 0x3FF));
        else u[k++] = (uint16_t)c;
    }
    return k;
}
static uint32_t h16(uint32_t parent, const uint16_t *u, int n) {
    uint32_t h = parent ^ 123456789u;
    for (int i = 0; i < n; i++) h = ((h >> 5) | (h << 27)) ^ u[i];
    return h;
}
static bool name_is(const uint8_t *e, uint32_t len, const uint16_t *u, int n) {
    if (len != 2u * (uint32_t)n) return false;
    for (int i = 0; i < n; i++)
        if ((uint16_t)(e[2 * i] | e[2 * i + 1] << 8) != u[i]) return false;
    return true;
}
// one entry by hash: the table's bucket chain (next at +nx, name length at +nx + 4, name at nm)
static uint32_t chain(const uint8_t *img, uint32_t hoff, uint32_t hsz, uint32_t moff, uint32_t parent, const uint16_t *u,
                      int n, uint32_t nx, uint32_t nm) {
    uint32_t e = u32at(img, hoff + 4 * (h16(parent, u, n) % (hsz / 4)));
    for (int guard = 0; e != 0xFFFFFFFFu && guard < 100000; guard++) {
        const uint8_t *p = img + moff + e;
        if (u32at(p, 0) == parent && name_is(p + nm, u32at(p, nx + 4), u, n)) return e;
        e = u32at(p, nx);
    }
    return 0xFFFFFFFFu;
}
// a path in a level-3 image: 0 found (data offset from the image start, size), -1 none
static int ctr_lookup(const uint8_t *img, const char *path, uint64_t *off, uint64_t *size) {
    uint32_t dir = 0;
    uint16_t u[512];
    const char *s = path;
    for (const char *sl; (sl = strchr(s, '/')); s = sl + 1) {
        int n = to16(s, (size_t)(sl - s), u);
        dir = chain(img, u32at(img, 4), u32at(img, 8), u32at(img, 12), dir, u, n, 16, 0x18);
        if (dir == 0xFFFFFFFFu) return -1;
    }
    int n = to16(s, strlen(s), u);
    uint32_t f = chain(img, u32at(img, 20), u32at(img, 24), u32at(img, 28), dir, u, n, 24, 0x20);
    if (f == 0xFFFFFFFFu) return -1;
    const uint8_t *e = img + u32at(img, 28) + f;
    *off = u32at(img, 36) + u64at(e, 8), *size = u64at(e, 16);
    return 0;
}
// counts the entries reachable from the root by child / sibling links
static void ctr_count(const uint8_t *img, uint32_t d, uint32_t *nd, uint32_t *nf, int depth) {
    CHECK(depth < 40);
    const uint8_t *e = img + u32at(img, 12) + d;
    (*nd)++;
    for (uint32_t f = u32at(e, 12); f != 0xFFFFFFFFu; f = u32at(img + u32at(img, 28) + f, 4)) (*nf)++;
    for (uint32_t c = u32at(e, 8); c != 0xFFFFFFFFu; c = u32at(img + u32at(img, 12) + c, 4)) ctr_count(img, c, nd, nf, depth + 1);
}

// ---- helpers
static uint8_t *image_bytes(SyshostRomfs *r, uint64_t *size) {
    *size = syshost_romfs_size(r);
    uint8_t *b = malloc(*size ? *size : 1);
    CHECK(b != NULL);
    CHECK_EQ(syshost_romfs_read(r, b, *size, 0), *size);
    return b;
}
static SyshostRomfs *open_l(const char *folder, SyshostRomfsSource *src, uint32_t layout, const SyshostRomfsLayer *L,
                            uint32_t nl) {
    SyshostRomfsOpen o = {sizeof o, 0, folder, L, nl, layout, src};
    char why[256];
    SyshostRomfs *r = syshost_romfs_open(&o, why, sizeof why);
    CHECKF(r != NULL, "open: %s", why);
    return r;
}
typedef struct { uint8_t *buf; uint64_t size; } MemRd;
static int64_t mem_read(void *ctx, void *dst, uint64_t n, uint64_t off) {
    MemRd *m = ctx;
    if (off >= m->size) return 0;
    if (n > m->size - off) n = m->size - off;
    memcpy(dst, m->buf + off, (size_t)n);
    return (int64_t)n;
}
static SyshostRomfsSource *mem_source(MemRd *m, char *why, size_t wn) {
    SyshostImageReader *rd = calloc(1, sizeof *rd);
    CHECK(rd != NULL);
    *rd = (SyshostImageReader){sizeof *rd, 0, m, m->size, 0, 0, mem_read, NULL, NULL, NULL};
    return syshost_gamedata_image_source(rd, 0, why, wn);
}
// a synthetic IVFC header in front of a level-3 image (level 3 at 0x1000, block 4 KiB), trailing filler after it
static uint8_t *ivfc_wrap(const uint8_t *l3, uint64_t n, uint64_t *out) {
    uint64_t total = 0x1000 + n + 0x2000;
    uint8_t *b = calloc(1, total);
    CHECK(b != NULL);
    memcpy(b, "IVFC", 4);
    uint32_t ver = 0x10000, mhs = 0x20, log2 = 12;
    uint64_t l3off = 0, l3size = n;
    memcpy(b + 4, &ver, 4), memcpy(b + 8, &mhs, 4);
    memcpy(b + 0x3C, &l3off, 8), memcpy(b + 0x44, &l3size, 8), memcpy(b + 0x4C, &log2, 4);
    memcpy(b + 0x1000, l3, n);
    memset(b + 0x1000 + n, 0xA5, 0x2000);   // (hash levels after level 3: never part of the tree)
    *out = total;
    return b;
}
static void write_file(const char *path, const uint8_t *b, uint64_t n) {
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK(fwrite(b, 1, n, f) == n);
    fclose(f);
}
static void same_files(SyshostRomfs *a, SyshostRomfs *b) {
    CHECK_EQ(syshost_romfs_size(a), syshost_romfs_size(b));
    CHECK_EQ(syshost_romfs_file_count(a), syshost_romfs_file_count(b));
    for (uint32_t i = 0; i < syshost_romfs_file_count(a); i++) {
        SyshostRomfsFile fa, fb;
        CHECK(syshost_romfs_file(a, i, &fa) == 0 && syshost_romfs_file(b, i, &fb) == 0);
        CHECK_STR(fa.path, fb.path);
        CHECK_EQ(fa.start, fb.start);
        CHECK_EQ(fa.size, fb.size);
    }
}

// ---- 1. the CTR image of a folder, read with the test's own level-3 reader
static void t_ctr_layout(void) {
    char root[4096];
    snprintf(root, sizeof root, "%s/romfs", th_tmpdir());
    tree(root);
    SyshostRomfs *r = open_l(root, NULL, SYSHOST_ROMFS_LAYOUT_CTR, NULL, 0);
    uint64_t n;
    uint8_t *img = image_bytes(r, &n);
    // header: 0x28, then the four tables back to back, then the data from the next 16-byte boundary
    CHECK_EQ(u32at(img, 0), 0x28u);
    CHECK_EQ(u32at(img, 4), 0x28u);
    CHECK_EQ(u32at(img, 12), u32at(img, 4) + u32at(img, 8));
    CHECK_EQ(u32at(img, 20), u32at(img, 12) + u32at(img, 16));
    CHECK_EQ(u32at(img, 28), u32at(img, 20) + u32at(img, 24));
    CHECK_EQ(u32at(img, 36), (u32at(img, 28) + u32at(img, 32) + 15) & ~15u);
    SyshostRomfsStats st = {.size = sizeof st};
    syshost_romfs_stats(r, &st);
    CHECK_EQ(st.layout, SYSHOST_ROMFS_LAYOUT_CTR);
    CHECK_EQ(st.data_start, (uint64_t)u32at(img, 36));
    CHECK_EQ(st.src_format, SYSHOST_ROMFS_FMT_NONE);
    // the root is in the dir hash table under (0, "")
    CHECK_EQ(chain(img, u32at(img, 4), u32at(img, 8), u32at(img, 12), 0, NULL, 0, 16, 0x18), 0u);
    // every file: found by hash, at the start the handle gives, with its host bytes; 16-byte aligned
    uint32_t nf = syshost_romfs_file_count(r);
    CHECK_EQ(nf, 48u);
    for (uint32_t i = 0; i < nf; i++) {
        SyshostRomfsFile f;
        CHECK(syshost_romfs_file(r, i, &f) == 0);
        uint64_t off = 0, size = 0;
        CHECKF(ctr_lookup(img, f.path, &off, &size) == 0, "%s not found by hash", f.path);
        CHECK_EQ(off, f.start);
        CHECK_EQ(size, f.size);
        CHECK_EQ(off % 16, 0u);
        CHECK(off + size <= n);
        char hp[8192];
        snprintf(hp, sizeof hp, "%s/%s", root, f.path);
        FILE *h = fopen(hp, "rb");
        CHECK(h != NULL);
        for (uint64_t k = 0; k < size; k++) CHECK_EQ((uint8_t)fgetc(h), img[off + k]);
        fclose(h);
    }
    uint64_t off, size;
    CHECK(ctr_lookup(img, "Message/\xf0\x9f\x8d\x84.bin", &off, &size) == 0 && size == 7);
    CHECK(ctr_lookup(img, "Message/missing.bin", &off, &size) == -1);
    CHECK(ctr_lookup(img, "message/\xc3\xa9t\xc3\xa9.msbt", &off, &size) == -1);   // (case matters)
    // child / sibling links reach every folder and file once (root, EmptyDir, Data, Data/Stage, Message, Many,
    // Nest, Nest/Child, Nest/Child/Grandchild)
    uint32_t cd = 0, cf = 0;
    ctr_count(img, 0, &cd, &cf, 0);
    CHECK_EQ(cd, 9u);
    CHECK_EQ(cf, 48u);
    CHECK_EQ(st.dirs, 9u);
    char d[512];
    syshost_romfs_describe(r, d, sizeof d);
    CHECKF(strstr(d, ", 3ds layout:") != NULL, "%s", d);
    free(img);
    syshost_romfs_close(r);
}

// ---- 2. a CTR image as a source: bare level 3, behind IVFC, from a file, through gamedata.src: the same tree
static void t_ctr_source(void) {
    char root[4096], why[256];
    snprintf(root, sizeof root, "%s/romfs", th_tmpdir());
    tree(root);
    SyshostRomfs *ref = open_l(root, NULL, SYSHOST_ROMFS_LAYOUT_CTR, NULL, 0);
    SyshostRomfs *refnx = open_l(root, NULL, SYSHOST_ROMFS_LAYOUT_NX, NULL, 0);
    uint64_t n, nnx;
    uint8_t *img = image_bytes(ref, &n), *imgnx = image_bytes(refnx, &nnx);
    // bare level 3 in memory
    MemRd m = {img, n};
    SyshostRomfsSource *s = mem_source(&m, why, sizeof why);
    CHECKF(s != NULL, "%s", why);
    SyshostRomfs *r = open_l(NULL, s, SYSHOST_ROMFS_LAYOUT_CTR, NULL, 0);
    SyshostRomfsStats st = {.size = sizeof st};
    syshost_romfs_stats(r, &st);
    CHECK_EQ(st.src_format, SYSHOST_ROMFS_FMT_CTR_L3);
    same_files(ref, r);
    uint64_t n2;
    uint8_t *img2 = image_bytes(r, &n2);
    CHECK(n2 == n && memcmp(img, img2, n) == 0);   // (the same tree gives the same layout)
    free(img2);
    syshost_romfs_close(r);
    // the same source laid out as NX = the folder's NX image
    MemRd m2 = {img, n};
    r = open_l(NULL, mem_source(&m2, why, sizeof why), SYSHOST_ROMFS_LAYOUT_NX, NULL, 0);
    img2 = image_bytes(r, &n2);
    CHECK(n2 == nnx && memcmp(imgnx, img2, nnx) == 0);
    free(img2);
    syshost_romfs_close(r);
    // behind IVFC, written to a file: syshost_gamedata_open_file detects it
    uint64_t wn;
    uint8_t *w = ivfc_wrap(img, n, &wn);
    char ip[4200];
    snprintf(ip, sizeof ip, "%s/game.romfs", th_tmpdir());
    write_file(ip, w, wn);
    SyshostImageReader *rd = syshost_gamedata_open_file(ip, why, sizeof why);
    CHECKF(rd != NULL, "open_file: %s", why);
    s = syshost_gamedata_image_source(rd, 0, why, sizeof why);
    CHECKF(s != NULL, "%s", why);
    r = open_l(NULL, s, SYSHOST_ROMFS_LAYOUT_CTR, NULL, 0);
    syshost_romfs_stats(r, &st);
    CHECK_EQ(st.src_format, SYSHOST_ROMFS_FMT_CTR_IVFC);
    same_files(ref, r);
    img2 = image_bytes(r, &n2);
    CHECK(n2 == n && memcmp(img, img2, n) == 0);
    free(img2);
    char d[512];
    syshost_romfs_describe(r, d, sizeof d);
    CHECKF(strstr(d, "3ds ivfc") != NULL, "%s", d);
    syshost_romfs_close(r);
    // a game folder whose gamedata.src names the IVFC image; layout CTR asked through SyshostGamedataOpen
    char gr[4200], gp[4300];
    snprintf(gr, sizeof gr, "%s/game", th_tmpdir());
    mkdir(gr, 0755);
    snprintf(gp, sizeof gp, "%s/gamedata.src", gr);
    FILE *f = fopen(gp, "w");
    CHECK(f != NULL);
    fprintf(f, "source = image\nbase = ../game.romfs\n");
    fclose(f);
    char note[256] = "";
    SyshostGamedataOpen go = {.size = sizeof go, .data_root = gr, .note = note, .note_size = sizeof note,
                              .layout = SYSHOST_ROMFS_LAYOUT_CTR};
    r = syshost_gamedata_open(&go, why, sizeof why);
    CHECKF(r != NULL, "gamedata_open: %s", why);
    syshost_romfs_stats(r, &st);
    CHECK_EQ(st.layout, SYSHOST_ROMFS_LAYOUT_CTR);
    CHECK_EQ(st.src_format, SYSHOST_ROMFS_FMT_CTR_IVFC);
    same_files(ref, r);
    syshost_romfs_close(r);
    // layout 0 (a version 1 caller: the field was reserved, 0): NX
    go.layout = 0;
    r = syshost_gamedata_open(&go, why, sizeof why);
    CHECKF(r != NULL, "gamedata_open layout 0: %s", why);
    same_files(refnx, r);
    syshost_romfs_close(r);
    free(w), free(img), free(imgnx);
    syshost_romfs_close(ref), syshost_romfs_close(refnx);
}

// ---- 3. mod layers over a CTR image: replaced and added files found by hash
static void t_ctr_layers(void) {
    char root[4096], mod[4200];
    snprintf(root, sizeof root, "%s/romfs", th_tmpdir());
    snprintf(mod, sizeof mod, "%s/mod", th_tmpdir());
    tree(root);
    put(mod, "Data/Stage/W1-1.szs", 5, 99);   // replaces
    put(mod, "Data/New/\xc3\xa9.bin", 3, 98); // adds a folder and a file
    SyshostRomfsLayer L[1] = {{mod, "m", NULL, 0, 0}};
    SyshostRomfs *r = open_l(root, NULL, SYSHOST_ROMFS_LAYOUT_CTR, L, 1);
    uint64_t n, off, size;
    uint8_t *img = image_bytes(r, &n);
    CHECK(ctr_lookup(img, "Data/Stage/W1-1.szs", &off, &size) == 0 && size == 5);
    CHECK_EQ(img[off], (uint8_t)(99 * 7));
    CHECK(ctr_lookup(img, "Data/New/\xc3\xa9.bin", &off, &size) == 0 && size == 3);
    SyshostRomfsStats st = {.size = sizeof st};
    syshost_romfs_stats(r, &st);
    CHECK_EQ(st.mod_replaced, 1u);
    CHECK_EQ(st.mod_added, 1u);
    free(img);
    syshost_romfs_close(r);
}

// ---- 4. layout NX unchanged: layout 0 = a version 4 caller's struct, byte for byte; an unknown layout refused
static void t_nx_unchanged(void) {
    char root[4096], why[256];
    snprintf(root, sizeof root, "%s/romfs", th_tmpdir());
    tree(root);
    SyshostRomfsOpen o4 = {offsetof(SyshostRomfsOpen, layout), 0, root, NULL, 0, 0, NULL};   // (a version 2 caller's size)
    SyshostRomfs *a = syshost_romfs_open(&o4, why, sizeof why);
    CHECKF(a != NULL, "%s", why);
    SyshostRomfs *b = open_l(root, NULL, SYSHOST_ROMFS_LAYOUT_NX, NULL, 0);
    uint64_t na, nb;
    uint8_t *ia = image_bytes(a, &na), *ib = image_bytes(b, &nb);
    CHECK(na == nb && memcmp(ia, ib, na) == 0);
    uint64_t h0;
    memcpy(&h0, ia, 8);
    CHECK_EQ(h0, 0x50u);
    SyshostRomfsStats st = {.size = sizeof st};
    syshost_romfs_stats(b, &st);
    CHECK_EQ(st.layout, SYSHOST_ROMFS_LAYOUT_NX);
    CHECK_EQ(st.data_start, (uint64_t)SYSHOST_ROMFS_DATA_START);
    char d[512];
    syshost_romfs_describe(b, d, sizeof d);
    CHECKF(strstr(d, "3ds") == NULL, "%s", d);
    free(ia), free(ib);
    syshost_romfs_close(a), syshost_romfs_close(b);
    SyshostRomfsOpen bad = {sizeof bad, 0, root, NULL, 0, 7, NULL};
    CHECK(syshost_romfs_open(&bad, why, sizeof why) == NULL);
    CHECK_STR(why, "unknown layout");
}

// ---- 5. a folder name that is not UTF-8: stored with U+FFFD per bad byte (CTR)
static void t_ctr_bad_utf8(void) {
    char root[4096];
    snprintf(root, sizeof root, "%s/romfs", th_tmpdir());
    put(root, "ok.bin", 4, 1);
    put(root, "bad\xff.bin", 4, 2);
    SyshostRomfs *r = open_l(root, NULL, SYSHOST_ROMFS_LAYOUT_CTR, NULL, 0);
    uint64_t n, off, size;
    uint8_t *img = image_bytes(r, &n);
    CHECK(ctr_lookup(img, "ok.bin", &off, &size) == 0);
    CHECK(ctr_lookup(img, "bad\xef\xbf\xbd.bin", &off, &size) == 0 && size == 4);   // (U+FFFD in UTF-8)
    free(img);
    syshost_romfs_close(r);
}

// ---- 6. bad 3DS images refused at open, with a reason
static void t_ctr_corrupt(void) {
    char root[4096], why[256];
    snprintf(root, sizeof root, "%s/romfs", th_tmpdir());
    put(root, "Dir/file.bin", 40, 1);
    SyshostRomfs *ref = open_l(root, NULL, SYSHOST_ROMFS_LAYOUT_CTR, NULL, 0);
    uint64_t n;
    uint8_t *img = image_bytes(ref, &n);
    syshost_romfs_close(ref);
    uint8_t *b = malloc(n);
    CHECK(b != NULL);
    uint32_t fmeta = u32at(img, 28), dmeta = u32at(img, 12), v;
    struct { const char *what; uint32_t at; uint32_t val; } cases[] = {
        {"a table past the end", 32, 0x7FFFFFF0u},          // file entries size
        {"an odd name length", fmeta + 28, 7},              // (the one file's name length)
        {"a lone surrogate", fmeta + 0x20, 0x0000DC00u},    // (its first unit)
        {"a folder loop", dmeta + 0x18 + 8, 0},             // Dir's first child = the root
        {"data past the end", fmeta + 16, 0x7FFFFFFFu},     // the file's size
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        memcpy(b, img, n);
        v = cases[i].val;
        if (cases[i].at == fmeta + 0x20) { uint16_t u = 0xDC00; memcpy(b + cases[i].at, &u, 2); }
        else memcpy(b + cases[i].at, &v, 4);
        MemRd m = {b, n};
        why[0] = 0;
        SyshostRomfsSource *s = mem_source(&m, why, sizeof why);
        CHECKF(s == NULL, "%s: accepted", cases[i].what);
        CHECKF(why[0] != 0, "%s: no reason", cases[i].what);
    }
    // a bad IVFC: wrong version, level-3 block size out of range
    uint64_t wn;
    uint8_t *w = ivfc_wrap(img, n, &wn);
    v = 0x20000;
    memcpy(w + 4, &v, 4);
    MemRd m = {w, wn};
    CHECK(mem_source(&m, why, sizeof why) == NULL);
    CHECKF(strstr(why, "IVFC version") != NULL, "%s", why);
    v = 0x10000, memcpy(w + 4, &v, 4);
    v = 40, memcpy(w + 0x4C, &v, 4);
    CHECK(mem_source(&m, why, sizeof why) == NULL);
    CHECKF(strstr(why, "block size") != NULL, "%s", why);
    free(w), free(b), free(img);
}

static const th_case cases[] = {
    TH_CASE(t_ctr_layout, "CONTRACTS 4.15.2: the CTR layout (header, tables, UTF-16 hash lookups, data)"),
    TH_CASE(t_ctr_source, "CONTRACTS 4.15.2: 3DS images as sources (level 3, IVFC, file, gamedata.src)"),
    TH_CASE(t_ctr_layers, "CONTRACTS 4.15.2 / 4.12: mod layers over the CTR layout"),
    TH_CASE(t_nx_unchanged, "CONTRACTS 4.15.2: layout NX = version 4, unknown layout refused"),
    TH_CASE(t_ctr_bad_utf8, "CONTRACTS 4.15.2: a name that is not UTF-8 (U+FFFD)"),
    TH_CASE(t_ctr_corrupt, "CONTRACTS 4.15.2: bad 3DS images refused"),
};
TH_MAIN(cases)
