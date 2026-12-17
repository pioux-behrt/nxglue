// tests/unit/t_gamedata.c: game-data sources (include/syshost_gamedata.h, syshost_romfs.h version 4, CONTRACTS 4.15).
// Design test plan items 1-5 for M1: the folder, its image written
// to a plain file and the same image through a slow block-cached reader all give the same image and file views, with
// and without mod layers; no source = the version 3 image; the source choice and its fallbacks; the cache under 8
// threads; corrupt images refused at open. Synthetic files made here only: no game data.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_gamedata.h"
#include "syshost_romfs.h"

#include <pthread.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <time.h>

static uint64_t rng = 0x6A09E667F3BCC909ull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static void mkdirs(const char *root, const char *rel) {  // mkdir -p root/rel
    char p[8192];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    for (char *s = p + strlen(root) + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}
static void put(const char *root, const char *rel, uint64_t size, uint32_t seed) {
    char p[8192];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    for (char *s = p + 1; *s; s++)   // mkdir -p of its folder
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    FILE *f = fopen(p, "wb");
    CHECKF(f != NULL, "can't write %s", p);
    uint8_t buf[4096];
    for (uint64_t done = 0; done < size;) {
        size_t n = size - done < sizeof buf ? (size_t)(size - done) : sizeof buf;
        for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)((done + i) * 131u + seed * 7u + ((done + i) >> 11));
        CHECK(fwrite(buf, 1, n, f) == n);
        done += n;
    }
    fclose(f);
}
static void put_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    CHECKF(f != NULL, "can't write %s", path);
    fputs(text, f);
    fclose(f);
}

// a random tree: case twins, empty files and folders, deep folders, assorted sizes (alignment), non-ASCII names
static void random_tree(const char *root) {
    mkdirs(root, "");
    put(root, "Data/Abc.bin", 33, 1);
    put(root, "Data/abc.bin", 34, 2);            // case twins
    put(root, "data/x", 5, 3);                   // a case-twin folder
    put(root, "empty.dat", 0, 0);
    put(root, "Data/empty2", 0, 0);
    put(root, "Message/ステージ名.msbt", 4097, 4);
    mkdirs(root, "EmptyDir");
    mkdirs(root, "Nest/EmptyChild/EmptyGrandchild");
    char rel[4096] = "Deep";
    for (int i = 0; i < 28; i++) strcat(rel, "/d");
    char f1[4200];
    snprintf(f1, sizeof f1, "%s/kept.bin", rel);
    put(root, f1, 300, 5);
    for (int d = 0; d < 6; d++)
        for (int i = 0; i < 40; i++) {
            snprintf(f1, sizeof f1, "Dir%d/%s%02d.%s", d, (i & 1) ? "f" : "F", i, (i % 3) ? "bin" : "szs");
            uint64_t sz = rnd() % 4 == 0 ? rnd() % 700000 : rnd() % 5000;   // a few above one block
            put(root, f1, sz, (uint32_t)(d * 100 + i));
        }
}

// ---- images and readers
static uint64_t img_hash(SyshostRomfs *r) {   // FNV-1a over the image view, read in odd-sized pieces
    uint64_t h = 0xCBF29CE484222325ull, size = syshost_romfs_size(r), step = 300007;
    uint8_t *buf = malloc(step);
    CHECK(buf != NULL);
    for (uint64_t off = 0; off < size; off += step) {
        int64_t k = syshost_romfs_read(r, buf, step, off);
        CHECK(k > 0);
        for (int64_t i = 0; i < k; i++) h = (h ^ buf[i]) * 0x100000001B3ull;
    }
    free(buf);
    return h;
}
// the image view to a file; zero chunks are skipped (a sparse file) so images past 4 GiB stay cheap
static void write_image(SyshostRomfs *r, const char *path) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    CHECK(fd >= 0);
    uint64_t size = syshost_romfs_size(r), step = 1u << 20;
    uint8_t *buf = malloc(step), *zero = calloc(1, step);
    CHECK(buf && zero);
    for (uint64_t off = 0; off < size; off += step) {
        int64_t k = syshost_romfs_read(r, buf, step, off);
        CHECK(k > 0);
        if (memcmp(buf, zero, (size_t)k)) CHECK(pwrite(fd, buf, (size_t)k, (off_t)off) == k);
    }
    CHECK(ftruncate(fd, (off_t)size) == 0);
    close(fd);
    free(buf), free(zero);
}
static uint8_t *image_bytes(SyshostRomfs *r, uint64_t *size) {
    *size = syshost_romfs_size(r);
    uint8_t *b = malloc(*size);
    CHECK(b != NULL);
    CHECK_EQ(syshost_romfs_read(r, b, *size, 0), *size);
    return b;
}

// a reader over bytes in memory: optionally slow, counting what it is asked for
typedef struct {
    uint8_t *buf;
    uint64_t size, bytes, reads;
    unsigned delay_us;
    int fail;          // 1: every read fails
} MemRd;
static int64_t mem_read(void *ctx, void *dst, uint64_t n, uint64_t off) {
    MemRd *m = ctx;
    if (m->fail) { errno = EIO; return -1; }
    if (m->delay_us) usleep(m->delay_us);
    if (off >= m->size) return 0;
    if (n > m->size - off) n = m->size - off;
    memcpy(dst, m->buf + off, (size_t)n);
    __atomic_fetch_add(&m->bytes, n, __ATOMIC_RELAXED);
    __atomic_fetch_add(&m->reads, 1, __ATOMIC_RELAXED);
    return (int64_t)n;
}
static int g_mem_closed;
static void mem_close(void *ctx) { (void)ctx; g_mem_closed++; }
static SyshostImageReader *mem_reader(MemRd *m, uint32_t unit) {
    SyshostImageReader *rd = calloc(1, sizeof *rd);
    CHECK(rd != NULL);
    *rd = (SyshostImageReader){sizeof *rd, 0, m, m->size, unit, 0, mem_read, NULL, NULL, mem_close};
    return rd;
}

static SyshostRomfs *open_folder_l(const char *folder, const SyshostRomfsLayer *L, uint32_t nl) {
    SyshostRomfsOpen o = {sizeof o, 0, folder, L, nl, 0, NULL};
    char why[256];
    SyshostRomfs *r = syshost_romfs_open(&o, why, sizeof why);
    CHECKF(r != NULL, "open %s: %s", folder, why);
    return r;
}
static SyshostRomfs *open_src_l(SyshostRomfsSource *s, const SyshostRomfsLayer *L, uint32_t nl) {
    CHECK(s != NULL);
    SyshostRomfsOpen o = {sizeof o, 0, NULL, L, nl, 0, s};
    char why[256];
    SyshostRomfs *r = syshost_romfs_open(&o, why, sizeof why);
    CHECKF(r != NULL, "open source: %s", why);
    return r;
}
static SyshostRomfs *open_image_file(const char *path, const SyshostRomfsLayer *L, uint32_t nl) {
    char why[256];
    SyshostImageReader *rd = syshost_gamedata_open_file(path, why, sizeof why);
    CHECKF(rd != NULL, "open_file: %s", why);
    SyshostRomfsSource *s = syshost_gamedata_image_source(rd, 0, why, sizeof why);
    CHECKF(s != NULL, "image_source: %s", why);
    return open_src_l(s, L, nl);
}
static void same_views(SyshostRomfs *a, SyshostRomfs *b) {
    CHECK_EQ(syshost_romfs_size(a), syshost_romfs_size(b));
    CHECK_EQ(syshost_romfs_file_count(a), syshost_romfs_file_count(b));
    SyshostRomfsStats sa = {.size = sizeof sa}, sb = {.size = sizeof sb};
    syshost_romfs_stats(a, &sa), syshost_romfs_stats(b, &sb);
    CHECK_EQ(sa.dirs, sb.dirs);
    CHECK_EQ(sa.mod_replaced, sb.mod_replaced); CHECK_EQ(sa.mod_added, sb.mod_added);
    CHECK_EQ(sa.mod_shadowed, sb.mod_shadowed); CHECK_EQ(sa.mod_skipped, sb.mod_skipped);
    for (uint32_t i = 0; i < syshost_romfs_file_count(a); i++) {
        SyshostRomfsFile fa, fb;
        CHECK(syshost_romfs_file(a, i, &fa) == 0 && syshost_romfs_file(b, i, &fb) == 0);
        CHECK_STR(fa.path, fb.path);
        CHECK_EQ(fa.start, fb.start); CHECK_EQ(fa.size, fb.size);
        CHECK_EQ(syshost_romfs_file_layer(a, i), syshost_romfs_file_layer(b, i));
        CHECK_EQ(syshost_romfs_file_replaced(a, i), syshost_romfs_file_replaced(b, i));
        CHECK_EQ(syshost_romfs_find(b, fa.path), i);
    }
}

// ---- 1. source equivalence (folder = plain image file = slow cached image), with layers and aliases
static void t_source_equivalence(void) {
    char folder[1024], image[1024];
    snprintf(folder, sizeof folder, "%s/romfs", th_tmpdir());
    snprintf(image, sizeof image, "%s/game.romfs", th_tmpdir());
    random_tree(folder);
    SyshostRomfs *f = open_folder_l(folder, NULL, 0);
    write_image(f, image);
    uint64_t hf = img_hash(f), isz;
    uint8_t *bytes = image_bytes(f, &isz);
    SyshostRomfs *p = open_image_file(image, NULL, 0);
    same_views(f, p);
    CHECK_EQ(img_hash(p), hf);
    SyshostRomfsFile x;
    CHECK(syshost_romfs_file(p, 0, &x) == 0 && x.host == NULL);   // (a source file has no host path)
    char d[512];
    syshost_romfs_describe(p, d, sizeof d);
    CHECKF(strstr(d, "romfs: source image ") && strstr(d, "(plain), no cache"), "%s", d);
    MemRd m = {bytes, isz, 0, 0, 0, 0};
    char why[256];
    SyshostRomfs *c = open_src_l(syshost_gamedata_image_source(mem_reader(&m, 0), 2, why, sizeof why), NULL, 0);
    same_views(f, c);
    CHECK_EQ(img_hash(c), hf);
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(c, &s);
    CHECK(s.src_kind == 1 && s.cache_blocks == 8 && s.cache_block_bytes == SYSHOST_GAMEDATA_BLOCK);
    CHECK(s.cache_misses > 0 && s.src_reads > 0 && s.src_read_bytes > 0);
    syshost_romfs_close(p), syshost_romfs_close(c);

    // mod layers + aliases on top: the same over all three
    char l1[1024], l2[1024];
    snprintf(l1, sizeof l1, "%s/mod1", th_tmpdir());
    snprintf(l2, sizeof l2, "%s/mod2", th_tmpdir());
    put(l1, "Data/Abc.bin", 900, 77);           // replaces (exact)
    put(l1, "Dir0/f01.BIN", 10, 78);            // case-fold replace
    put(l1, "New/n.bin", 12, 79);               // added
    put(l2, "Data/Abc.bin", 5, 80);             // shadowed by mod1
    put(l2, "empty.dat", 7, 81);                // replaces an empty file
    SyshostRomfsAlias al[] = {{"Alias/abc-copy.bin", "Data/Abc.bin"}, {"Data/abc.bin", "Message/ステージ名.msbt"}};
    SyshostRomfsLayer L[] = {{l1, "one", al, 2, 0}, {l2, "two", NULL, 0, 0}};
    SyshostRomfs *fl = open_folder_l(folder, L, 2);
    SyshostRomfs *pl = open_image_file(image, L, 2);
    m.bytes = m.reads = 0;
    SyshostRomfs *cl = open_src_l(syshost_gamedata_image_source(mem_reader(&m, 65536), 1, why, sizeof why), L, 2);
    SyshostRomfsStats sl = {.size = sizeof sl};
    syshost_romfs_stats(fl, &sl);
    CHECK(sl.mod_replaced >= 3 && sl.mod_added >= 2 && sl.mod_shadowed == 1);
    same_views(fl, pl), same_views(fl, cl);
    uint64_t hl = img_hash(fl);
    CHECK(hl != hf);
    CHECK_EQ(img_hash(pl), hl); CHECK_EQ(img_hash(cl), hl);
    // the alias of a replaced base file serves the base's own bytes, from the source
    int64_t ai = syshost_romfs_find(pl, "Alias/abc-copy.bin");
    CHECK(ai >= 0);
    SyshostRomfsFile af;
    syshost_romfs_file(pl, (uint32_t)ai, &af);
    CHECK(af.size == 33 && af.host == NULL);
    syshost_romfs_close(fl), syshost_romfs_close(pl), syshost_romfs_close(cl), syshost_romfs_close(f);
    free(bytes);
}

// 1b. a file over 4 GiB (sparse): offsets past 4 GiB in the source, spot ranges equal
static void t_source_huge(void) {
    char folder[1024], image[1024], p[1200];
    snprintf(folder, sizeof folder, "%s/romfs", th_tmpdir());
    snprintf(image, sizeof image, "%s/huge.romfs", th_tmpdir());
    mkdirs(th_tmpdir(), "romfs/Pack");
    const uint64_t big = (4ull << 30) + 4097;
    snprintf(p, sizeof p, "%s/Pack/big.pack", folder);
    int fd = open(p, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    CHECK(fd >= 0);
    if (ftruncate(fd, (off_t)big) != 0) { close(fd); TH_SKIP("no sparse 4 GB file here"); }
    CHECK(pwrite(fd, "HEAD", 4, 0) == 4 && pwrite(fd, "END-OF-BIG", 10, (off_t)(big - 10)) == 10);
    close(fd);
    put(folder, "Pack/z-after.bin", 777, 9);
    SyshostRomfs *f = open_folder_l(folder, NULL, 0);
    write_image(f, image);
    SyshostRomfs *s = open_image_file(image, NULL, 0);
    same_views(f, s);
    uint64_t size = syshost_romfs_size(f);
    CHECK(size > (4ull << 30));
    uint8_t a[70000], b[70000];
    uint64_t spots[] = {0, 0x200 - 3, big - 5, big + 0x200 - 100, size - 70000, size - 1};
    for (size_t i = 0; i < sizeof spots / sizeof *spots; i++) {
        int64_t ka = syshost_romfs_read(f, a, sizeof a, spots[i]), kb = syshost_romfs_read(s, b, sizeof b, spots[i]);
        CHECK(ka == kb && ka > 0 && !memcmp(a, b, (size_t)ka));
    }
    syshost_romfs_close(f), syshost_romfs_close(s);
}

// ---- 2. folder regression: no source = version 3 (a version 3 caller's struct size too)
static void t_folder_unchanged(void) {
    char folder[1024];
    snprintf(folder, sizeof folder, "%s/romfs", th_tmpdir());
    random_tree(folder);
    SyshostRomfs *a = open_folder_l(folder, NULL, 0);
    SyshostRomfsOpen o3 = {offsetof(SyshostRomfsOpen, source), 0, folder, NULL, 0, 0, NULL};
    char why[256];
    SyshostRomfs *b = syshost_romfs_open(&o3, why, sizeof why);
    CHECKF(b != NULL, "%s", why);
    same_views(a, b);
    CHECK_EQ(img_hash(a), img_hash(b));
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(a, &s);
    CHECK(s.src_kind == 0 && s.src_reads == 0 && s.cache_blocks == 0);
    SyshostRomfsFile x;
    CHECK(syshost_romfs_file(a, 0, &x) == 0 && x.host != NULL);
    char d[512];
    syshost_romfs_describe(a, d, sizeof d);
    CHECKF(!strncmp(d, "romfs: folder ", 14), "%s", d);
    syshost_romfs_close(a), syshost_romfs_close(b);
}

// ---- 3. choosing the source: gamedata.src, the override, the fallback rule
static SyshostRomfs *root_open(const char *root, const char *ov, uint32_t mode, char *note, size_t nn, char *why, size_t wn) {
    SyshostGamedataOpen o = {sizeof o, 0, root, NULL, 0, mode, 0, 0, ov, note, nn};
    return syshost_gamedata_open(&o, why, wn);
}
static bool is_source(SyshostRomfs *r) {
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    return s.src_kind == 1;
}
static void t_choose_source(void) {
    char root[1024], folder[1100], image[1100], src[1100], note[700], why[700], text[1400];
    snprintf(root, sizeof root, "%s/game", th_tmpdir());
    snprintf(folder, sizeof folder, "%s/romfs", root);
    snprintf(image, sizeof image, "%s/game.romfs", root);
    snprintf(src, sizeof src, "%s/gamedata.src", root);
    put(folder, "a.bin", 100, 1);
    put(folder, "Sub/b.bin", 200, 2);
    SyshostRomfs *f = open_folder_l(folder, NULL, 0);
    write_image(f, image);
    uint64_t hf = img_hash(f);
    syshost_romfs_close(f);
    // no gamedata.src: the folder
    SyshostRomfs *r = syshost_gamedata_open_root(root, NULL, 0, why, sizeof why);
    CHECKF(r && !is_source(r), "%s", why);
    syshost_romfs_close(r);
    // source = image (relative base, fingerprint right)
    struct stat st;
    CHECK(stat(image, &st) == 0);
    snprintf(text, sizeof text, "# made by setup\nsource = image\nbase = game.romfs\nfingerprint = %llu:%llu\n[options]\nx = 1\n",
             (unsigned long long)st.st_size, (unsigned long long)st.st_mtime);
    put_text(src, text);
    r = root_open(root, NULL, SYSHOST_GAMEDATA_AUTO, note, sizeof note, why, sizeof why);
    CHECKF(r && is_source(r) && !note[0], "%s / %s", why, note);
    CHECK_EQ(img_hash(r), hf);
    syshost_romfs_close(r);
    // mode folder and the override "folder": gamedata.src unread
    r = root_open(root, NULL, SYSHOST_GAMEDATA_FOLDER, note, sizeof note, why, sizeof why);
    CHECK(r && !is_source(r));
    syshost_romfs_close(r);
    r = root_open(root, "folder", SYSHOST_GAMEDATA_AUTO, note, sizeof note, why, sizeof why);
    CHECK(r && !is_source(r));
    syshost_romfs_close(r);
    // fingerprint changed: the folder, with the note
    snprintf(text, sizeof text, "source = image\nbase = %s\nfingerprint = %llu:%llu\n", image,
             (unsigned long long)st.st_size + 1, (unsigned long long)st.st_mtime);
    put_text(src, text);
    r = root_open(root, NULL, SYSHOST_GAMEDATA_AUTO, note, sizeof note, why, sizeof why);
    CHECKF(r && !is_source(r) && strstr(note, "changed since setup") && strstr(note, "using "), "%s", note);
    syshost_romfs_close(r);
    // a plug-in (none can be installed in this version): the folder, with the message
    put_text(src, "source = plugin:example\nbase = /nowhere/game.file\n");
    r = root_open(root, NULL, SYSHOST_GAMEDATA_AUTO, note, sizeof note, why, sizeof why);
    CHECKF(r && !is_source(r) && strstr(note, "optional plug-in 'example', which is not installed"), "%s", note);
    syshost_romfs_close(r);
    // the override names an image (sniffed) or a description file
    r = root_open(root, image, SYSHOST_GAMEDATA_AUTO, note, sizeof note, why, sizeof why);
    CHECK(r && is_source(r));
    syshost_romfs_close(r);
    char alt[1200];
    snprintf(alt, sizeof alt, "%s/alt.src", th_tmpdir());
    snprintf(text, sizeof text, "source = image\nbase = %s\n", image);
    put_text(alt, text);
    r = root_open(root, alt, SYSHOST_GAMEDATA_AUTO, note, sizeof note, why, sizeof why);
    CHECK(r && is_source(r));
    syshost_romfs_close(r);
    // a compressed image (zstd frame magic) is refused with its reason
    char zst[1200];
    snprintf(zst, sizeof zst, "%s/game.zst", th_tmpdir());
    put_text(zst, "\x28\xb5\x2f\xfd plus some bytes");
    CHECK(syshost_gamedata_open_file(zst, why, sizeof why) == NULL && strstr(why, "compressed"));
    // without the folder: the open fails with the reason
    put_text(src, "source = plugin:example\n");
    char cmd[1200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", folder);
    CHECK(system(cmd) == 0);
    r = root_open(root, NULL, SYSHOST_GAMEDATA_AUTO, note, sizeof note, why, sizeof why);
    CHECK(r == NULL && strstr(why, "plug-in 'example'") && strstr(why, "extract the game to folders"));
    put_text(src, "source = image\nbase = missing.romfs\n");
    CHECK(root_open(root, NULL, 0, note, sizeof note, why, sizeof why) == NULL && strstr(why, "missing.romfs"));
    put_text(src, "source = tape\n");
    CHECK(root_open(root, NULL, 0, note, sizeof note, why, sizeof why) == NULL && strstr(why, "unknown source 'tape'"));
    put_text(src, "source = image\nbase = game.romfs\n");    // (the image alone is enough)
    r = syshost_gamedata_open_root(root, NULL, 0, why, sizeof why);
    CHECKF(r && is_source(r), "%s", why);
    CHECK_EQ(img_hash(r), hf);
    syshost_romfs_close(r);
    CHECK(syshost_gamedata_open_root(NULL, NULL, 0, why, sizeof why) == NULL);
}

// ---- 4. the cache: 8 threads, random + sequential, against the bytes; counters add up; reads outside the lock
typedef struct { SyshostRomfs *r; const uint8_t *ref; uint64_t size; int id; int bad; } Job;
static void *reader_thread(void *u) {
    Job *j = u;
    uint64_t x = 0x9E3779B97F4A7C15ull * (uint64_t)(j->id + 1);
    uint8_t *buf = malloc(1u << 20);
    for (int i = 0; i < 400 && buf; i++) {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        uint64_t n = (j->id & 1) ? x % 70000 + 1 : (x % 8 == 0 ? (1u << 20) : x % 3000 + 1);
        uint64_t off = (j->id % 4 == 2) ? (uint64_t)i * 4099 % j->size : x % j->size;   // some sequential
        int64_t k = syshost_romfs_read(j->r, buf, n, off);
        uint64_t want = off + n > j->size ? j->size - off : n;
        if (k != (int64_t)want || memcmp(buf, j->ref + off, (size_t)want)) j->bad++;
    }
    free(buf);
    return NULL;
}
typedef struct { SyshostRomfs *r; uint64_t off; int64_t got; } Spot;
static void *spot_thread(void *u) {
    Spot *s = u;
    uint8_t b;
    s->got = syshost_romfs_read(s->r, &b, 1, s->off);
    return NULL;
}
static void t_cache_threads(void) {
    char folder[1024];
    snprintf(folder, sizeof folder, "%s/romfs", th_tmpdir());
    random_tree(folder);
    SyshostRomfs *f = open_folder_l(folder, NULL, 0);
    uint64_t isz;
    uint8_t *bytes = image_bytes(f, &isz);
    syshost_romfs_close(f);
    MemRd m = {bytes, isz, 0, 0, 30, 0};
    char why[256];
    SyshostRomfs *r = open_src_l(syshost_gamedata_image_source(mem_reader(&m, 32768), 1, why, sizeof why), NULL, 0);
    uint64_t parse_bytes = m.bytes;
    pthread_t t[8];
    Job j[8];
    for (int i = 0; i < 8; i++) { j[i] = (Job){r, bytes, isz, i, 0}; CHECK(pthread_create(&t[i], NULL, reader_thread, &j[i]) == 0); }
    for (int i = 0; i < 8; i++) { pthread_join(t[i], NULL); EXPECT_EQ(j[i].bad, 0); }
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    CHECK_EQ(s.cache_blocks, 32u); CHECK_EQ(s.cache_block_bytes, 32768u);
    CHECK(s.cache_hits > 0 && s.cache_misses > 0 && s.cache_bypass_bytes > 0);
    // every byte the reader gave after the parse is a bypass or a block fill (no partial-block reads: memory ok)
    CHECK_EQ(m.bytes - parse_bytes, s.cache_bypass_bytes + s.cache_fill_bytes);
    syshost_romfs_close(r);
    // reads run outside the shard lock: 8 misses on one shard (blocks 8 apart), each 80 ms, overlap in time
    MemRd slow = {bytes, isz, 0, 0, 80000, 0};
    r = open_src_l(syshost_gamedata_image_source(mem_reader(&slow, 4096), 1, why, sizeof why), NULL, 0);
    Spot sp[8];
    int n = 0;
    uint64_t last_blk = UINT64_MAX;
    for (uint32_t i = 0; i < syshost_romfs_file_count(r) && n < 8; i++) {
        SyshostRomfsFile x;
        syshost_romfs_file(r, i, &x);
        uint64_t blk = x.start / 4096;
        if (x.size && blk % 8 == 1 && blk != last_blk) sp[n] = (Spot){r, x.start, 0}, n++, last_blk = blk;
    }
    CHECK_EQ(n, 8);
    double t0 = now_s();
    for (int i = 0; i < 8; i++) CHECK(pthread_create(&t[i], NULL, spot_thread, &sp[i]) == 0);
    for (int i = 0; i < 8; i++) { pthread_join(t[i], NULL); CHECK_EQ(sp[i].got, 1); }
    double dt = now_s() - t0;
    CHECKF(dt < 0.40, "8 misses on one shard took %.0f ms (serialised: 640)", dt * 1e3);
    syshost_romfs_close(r);
    free(bytes);
}

// ---- 5. corrupt images: refused at open with a reason, never indexed
static void t_corrupt(void) {
    char folder[1024];
    snprintf(folder, sizeof folder, "%s/romfs", th_tmpdir());
    put(folder, "a.bin", 100, 1);
    put(folder, "b.bin", 50, 2);
    put(folder, "Sub/c.bin", 70, 3);
    SyshostRomfs *f = open_folder_l(folder, NULL, 0);
    uint64_t isz;
    uint8_t *good = image_bytes(f, &isz);
    syshost_romfs_close(f);
    uint64_t hv[10];
    memcpy(hv, good, sizeof hv);
    uint8_t *img = malloc(isz);
    CHECK(img != NULL);
    uint32_t root_file;
    memcpy(&root_file, good + hv[3] + 12, 4);
    uint32_t sub;
    memcpy(&sub, good + hv[3] + 8, 4);
    struct { const char *what, *want; uint64_t at, len, size_cut; uint8_t val[8]; } cases[] = {
        {"truncated", "a table past the end", 0, 0, 1, {0}},
        {"header size", "not a RomFS image", 0, 8, 0, {0x51}},
        {"dir table past end", "a table past the end", 3 * 8, 8, 0, {0xF0, 0xFF, 0xFF, 0x0F}},
        {"file data past end", "file data past the end", hv[7] + root_file + 8, 8, 0, {0, 0, 0, 0, 1}},
        {"file loop", "a loop", hv[7] + root_file + 4, 4, 0, {0}},   // (val filled below: its own offset)
        {"folder loop", "a folder loop", hv[3] + sub + 8, 4, 0, {0}},   // Sub's first child = Sub (val below)
        {"name length", "a file name outside its table", hv[7] + root_file + 28, 4, 0, {0, 0, 0, 0x7F}},
        {"slash in a name", "a bad name", hv[7] + root_file + 0x20, 1, 0, {'/'}},
    };
    memcpy(cases[4].val, &root_file, 4);
    memcpy(cases[5].val, &sub, 4);
    int closed0 = g_mem_closed;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        memcpy(img, good, isz);
        if (cases[i].len) memcpy(img + cases[i].at, cases[i].val, (size_t)cases[i].len);
        MemRd m = {img, isz - (cases[i].size_cut ? 1 : 0), 0, 0, 0, 0};
        char why[256] = "";
        SyshostRomfsSource *s = syshost_gamedata_image_source(mem_reader(&m, 0), 0, why, sizeof why);
        CHECKF(s == NULL && strstr(why, cases[i].want), "%s: got '%s'", cases[i].what, why);
    }
    CHECK_EQ(g_mem_closed - closed0, (int)(sizeof cases / sizeof *cases));   // (each reader closed once)
    // a reader that fails, and a truncated image file on disk
    MemRd bad = {good, isz, 0, 0, 0, 1};
    char why[256];
    CHECK(syshost_gamedata_image_source(mem_reader(&bad, 0), 0, why, sizeof why) == NULL && why[0]);
    char image[1200];
    snprintf(image, sizeof image, "%s/cut.romfs", th_tmpdir());
    FILE *o = fopen(image, "wb");
    CHECK(o && fwrite(good, 1, (size_t)(isz - 9), o) == isz - 9);
    fclose(o);
    SyshostImageReader *rd = syshost_gamedata_open_file(image, why, sizeof why);
    CHECKF(rd != NULL, "%s", why);
    CHECK(syshost_gamedata_image_source(rd, 0, why, sizeof why) == NULL && strstr(why, "cut.romfs (plain): a table past the end"));
    // a source whose read fails later: the image read gives -1
    MemRd late = {good, isz, 0, 0, 0, 0};
    SyshostRomfs *r = open_src_l(syshost_gamedata_image_source(mem_reader(&late, 0), 0, why, sizeof why), NULL, 0);
    late.fail = 1;
    uint8_t buf[64];
    CHECK(syshost_romfs_read(r, buf, sizeof buf, 0x200) == -1);
    CHECK(syshost_romfs_read(r, buf, 16, 0) == 16);   // (the header is the handle's own)
    syshost_romfs_close(r);
    free(img), free(good);
}

static const th_case cases[] = {
    TH_CASE(t_source_equivalence, "CONTRACTS 4.15 / design s12 test 1: folder = image file = cached image, with layers"),
    TH_CASE(t_source_huge, "design s12 test 1: a file over 4 GiB through the image source"),
    TH_CASE(t_folder_unchanged, "design s12 test 2: no source = the version 3 image"),
    TH_CASE(t_choose_source, "CONTRACTS 4.15 / design s12 test 3: gamedata.src, override, fallback"),
    TH_CASE(t_cache_threads, "design s12 test 4: the block cache, 8 threads"),
    TH_CASE(t_corrupt, "design s12 test 5: corrupt images refused at open"),
};
TH_MAIN(cases)
