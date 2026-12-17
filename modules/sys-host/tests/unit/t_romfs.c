// tests/unit/t_romfs.c: the virtual RomFS image (include/syshost_romfs.h) against a real image written by the ports'
// romfs_build() (tests/ref/romfs_build_ref.c), on synthetic folders made here: no game files.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "../ref/romfs_build_ref.h"
#include "syshost_romfs.h"

#include <pthread.h>
#include <sys/resource.h>
#include <sys/stat.h>

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }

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
    const char *slash = strrchr(rel, '/');
    if (slash) {
        char d[8192];
        snprintf(d, sizeof d, "%.*s", (int)(slash - rel), rel);
        mkdirs(root, d);
    }
    FILE *f = fopen(p, "wb");
    CHECKF(f != NULL, "can't write %s", p);
    uint8_t buf[4096];
    for (uint64_t done = 0; done < size;) {
        size_t n = size - done < sizeof buf ? (size_t)(size - done) : sizeof buf;
        for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)((done + i) * 31u + seed * 7u + ((done + i) >> 9));
        CHECK(fwrite(buf, 1, n, f) == n);
        done += n;
    }
    fclose(f);
}

// a mixed tree: what the ports' games have, and the edge cases
static void mixed_tree(const char *root) {
    put(root, "top.bin", 1, 1);
    put(root, "empty.dat", 0, 0);
    put(root, "StageData/W1/Stage1.szs", 70001, 2);
    put(root, "StageData/W1/Stage2.szs", 16, 3);
    put(root, "StageData/W1/empty2", 0, 0);
    put(root, "StageData/W2/a", 15, 4);
    put(root, "StageData/w2/a", 17, 5);           // case: W2 and w2 are two folders
    put(root, "StageData/Abc.bin", 33, 6);
    put(root, "StageData/abc.bin", 34, 7);
    put(root, "Message/ステージ名.msbt", 4097, 8);   // non-ASCII (UTF-8 bytes)
    put(root, "Message/Égal é.txt", 100, 9);
    put(root, "Message/z", 5000, 10);
    put(root, ".DS_Store", 10, 11);               // hidden: not the game's
    put(root, ".hidden/x", 10, 12);
    put(root, "Movie/.part", 10, 13);
    mkdirs(root, "EmptyDir");                     // empty folders stay in the tables
    mkdirs(root, "Nest/EmptyChild");
    // deep: 31 levels below the root is kept, a folder 33 down is left out (romfs_build's limit)
    char rel[4096] = "Deep";
    for (int i = 0; i < 30; i++) strcat(rel, "/d");
    char f1[4200];
    snprintf(f1, sizeof f1, "%s/kept.bin", rel);
    put(root, f1, 200, 14);
    snprintf(f1, sizeof f1, "%s/d/d/d/gone.bin", rel);
    put(root, f1, 200, 15);
    // a long name (RomFS names are any length)
    char name[300] = "Long/";
    for (int i = 0; i < 250; i++) strcat(name, "n");
    put(root, name, 3, 16);
    // a link to a file (followed, as romfs_build's stat does)
    char a[8192], b[8192];
    snprintf(a, sizeof a, "%s/StageData/W1/Stage2.szs", root);
    snprintf(b, sizeof b, "%s/StageData/link.szs", root);
    CHECK(symlink(a, b) == 0);
    // many files in one folder, assorted sizes (alignment)
    for (int i = 0; i < 300; i++) {
        snprintf(f1, sizeof f1, "Many/f%03d.bin", i);
        put(root, f1, rnd() % 3000, (uint32_t)i);
    }
}

static int fopen_image(const char *path, uint64_t *size) {
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    struct stat st;
    CHECK(fstat(fd, &st) == 0);
    *size = (uint64_t)st.st_size;
    return fd;
}

static void build_pair(char *folder, char *image, size_t n) {
    const char *t = th_tmpdir();
    snprintf(folder, n, "%s/romfs", t);
    snprintf(image, n, "%s/romfs.bin", t);
    mkdir(folder, 0755);
}

static SyshostRomfs *open_folder(const char *folder, uint32_t fds) {
    SyshostRomfsOpen o = {sizeof o, fds, folder, NULL, 0, 0, NULL};
    char why[256];
    SyshostRomfs *r = syshost_romfs_open(&o, why, sizeof why);
    CHECKF(r != NULL, "open: %s", why);
    return r;
}

// every byte, then random ranges, against the real image
static void compare(SyshostRomfs *r, int fd, uint64_t size, int ranges) {
    CHECK_EQ(syshost_romfs_size(r), size);
    size_t chunk = 1u << 20;
    uint8_t *a = malloc(chunk + 64), *b = malloc(chunk + 64);
    CHECK(a && b);
    for (uint64_t off = 0; off < size; off += chunk) {
        uint64_t n = size - off < chunk ? size - off : chunk;
        CHECK_EQ(syshost_romfs_read(r, a, n, off), n);
        CHECK(pread(fd, b, n, (off_t)off) == (ssize_t)n);
        CHECKF(!memcmp(a, b, n), "differs in [%llu, +%llu)", (unsigned long long)off, (unsigned long long)n);
    }
    for (int i = 0; i < ranges; i++) {
        uint64_t off = rnd() % (size + 100), n = rnd() % 5 == 0 ? rnd() % chunk : rnd() % 300;
        if (i % 7 == 0) off = size - (rnd() % 64);  // across the end
        int64_t got = syshost_romfs_read(r, a, n, off);
        ssize_t want = pread(fd, b, n, (off_t)off);
        CHECKF(got == (int64_t)want, "read %llu at %llu: %lld, image %lld", (unsigned long long)n, (unsigned long long)off,
               (long long)got, (long long)want);
        CHECKF(got <= 0 || !memcmp(a, b, (size_t)got), "differs at %llu +%llu", (unsigned long long)off, (unsigned long long)n);
    }
    free(a), free(b);
}

static void t_identical_mixed(void) {
    char folder[1024], image[1024], why[256];
    build_pair(folder, image, sizeof folder);
    mixed_tree(folder);
    CHECKF(romfs_build(folder, image, NULL, why, sizeof why), "romfs_build: %s", why);
    uint64_t size;
    int fd = fopen_image(image, &size);
    SyshostRomfs *r = open_folder(folder, 0);
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    EXPECT_EQ(s.data_bytes, romfs_dir_bytes(folder));
    compare(r, fd, size, 4000);
    syshost_romfs_close(r);
    close(fd);
}

// a tree of only one empty file, and one of zero-size files only
static void t_identical_small(void) {
    char folder[1024], image[1024], why[256];
    build_pair(folder, image, sizeof folder);
    put(folder, "a", 0, 0);
    put(folder, "b/c", 0, 0);
    CHECKF(romfs_build(folder, image, NULL, why, sizeof why), "romfs_build: %s", why);
    uint64_t size;
    int fd = fopen_image(image, &size);
    SyshostRomfs *r = open_folder(folder, 0);
    compare(r, fd, size, 500);
    syshost_romfs_close(r);
    close(fd);
}

// a deep tree like one game's (thousands of folders): many dirs, few files each
static void t_identical_deep(void) {
    char folder[1024], image[1024], why[256], rel[512];
    build_pair(folder, image, sizeof folder);
    for (int i = 0; i < 1500; i++) {
        int a = (int)(rnd() % 40), b = (int)(rnd() % 30), c = (int)(rnd() % 5);
        snprintf(rel, sizeof rel, "Obj%02d/Sub%02d/Lv%d/Model%04d.bfres", a, b, c, i);
        put(folder, rel, rnd() % 600, (uint32_t)i);
    }
    CHECKF(romfs_build(folder, image, NULL, why, sizeof why), "romfs_build: %s", why);
    uint64_t size;
    int fd = fopen_image(image, &size);
    SyshostRomfs *r = open_folder(folder, 16);
    compare(r, fd, size, 3000);
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    EXPECT(s.dirs > 1000);
    EXPECT(s.peak_fds <= 16);
    syshost_romfs_close(r);
    close(fd);
}

// ---- the game's own lookup: hash buckets in the image, read through syshost_romfs_read
static uint32_t g32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t g64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t hash(uint32_t parent, const char *s, size_t n) {
    uint32_t h = parent ^ 123456789u;
    for (size_t i = 0; i < n; i++) h = ((h >> 5) | (h << 27)) ^ (unsigned char)s[i];
    return h;
}
typedef struct { uint8_t *dh, *dm, *fh, *fm; uint64_t ndh, nfh, data; } Tabs;
static void tabs_load(SyshostRomfs *r, Tabs *t) {
    uint8_t h[0x50];
    CHECK_EQ(syshost_romfs_read(r, h, 0x50, 0), 0x50);
    uint64_t v[10];
    memcpy(v, h, sizeof v);
    CHECK_EQ(v[0], 0x50);
    t->dh = malloc(v[2]), t->dm = malloc(v[4]), t->fh = malloc(v[6]), t->fm = malloc(v[8]);
    CHECK_EQ(syshost_romfs_read(r, t->dh, v[2], v[1]), v[2]);
    CHECK_EQ(syshost_romfs_read(r, t->dm, v[4], v[3]), v[4]);
    CHECK_EQ(syshost_romfs_read(r, t->fh, v[6], v[5]), v[6]);
    CHECK_EQ(syshost_romfs_read(r, t->fm, v[8], v[7]), v[8]);
    t->ndh = v[2] / 4, t->nfh = v[6] / 4, t->data = v[9];
}
// path -> (start, size) by the buckets; false: not there
static bool lookup(const Tabs *t, const char *path, uint64_t *start, uint64_t *size) {
    uint32_t dir = 0;
    const char *s = path;
    for (const char *slash; (slash = strchr(s, '/')); s = slash + 1) {
        size_t n = (size_t)(slash - s);
        uint32_t e = g32(t->dh + 4 * (hash(dir, s, n) % t->ndh));
        while (e != 0xFFFFFFFFu && !(g32(t->dm + e) == dir && g32(t->dm + e + 20) == n && !memcmp(t->dm + e + 0x18, s, n)))
            e = g32(t->dm + e + 16);
        if (e == 0xFFFFFFFFu) return false;
        dir = e;
    }
    size_t n = strlen(s);
    uint32_t e = g32(t->fh + 4 * (hash(dir, s, n) % t->nfh));
    while (e != 0xFFFFFFFFu && !(g32(t->fm + e) == dir && g32(t->fm + e + 28) == n && !memcmp(t->fm + e + 0x20, s, n)))
        e = g32(t->fm + e + 24);
    if (e == 0xFFFFFFFFu) return false;
    *start = t->data + g64(t->fm + e + 8), *size = g64(t->fm + e + 16);
    return true;
}

static void t_listing(void) {
    char folder[1024], image[1024];
    build_pair(folder, image, sizeof folder);
    mixed_tree(folder);
    SyshostRomfs *r = open_folder(folder, 0);
    Tabs t;
    tabs_load(r, &t);
    static const char *const want[] = {"top.bin", "empty.dat", "StageData/W1/Stage1.szs", "StageData/W2/a", "StageData/w2/a",
                                       "StageData/Abc.bin", "StageData/abc.bin", "Message/ステージ名.msbt", "Message/Égal é.txt",
                                       "StageData/link.szs", "Many/f299.bin"};
    for (size_t i = 0; i < sizeof want / sizeof *want; i++) {
        uint64_t st, sz;
        CHECKF(lookup(&t, want[i], &st, &sz), "game lookup: %s not found", want[i]);
        int64_t k = syshost_romfs_find(r, want[i]);
        CHECKF(k >= 0, "find: %s", want[i]);
        SyshostRomfsFile f;
        CHECK(syshost_romfs_file(r, (uint32_t)k, &f) == 0);
        EXPECT_STR(f.path, want[i]);
        EXPECT_EQ(f.start, st);
        EXPECT_EQ(f.size, sz);
        EXPECT(f.host != NULL);
        if (sz) EXPECT_EQ(syshost_romfs_file_at(r, st + sz - 1), k);
    }
    EXPECT_EQ(syshost_romfs_find(r, "/StageData/W1/Stage2.szs") >= 0, 1);  // a leading '/' is fine
    static const char *const none[] = {".DS_Store", ".hidden/x", "Movie/.part", "stagedata/W1/Stage1.szs", "StageData/W1",
                                       "Deep/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/d/gone.bin"};
    for (size_t i = 0; i < sizeof none / sizeof *none; i++) {
        uint64_t st, sz;
        EXPECT(!lookup(&t, none[i], &st, &sz));
        EXPECT_EQ(syshost_romfs_find(r, none[i]), (uint64_t)-1);
    }
    // the kept deep file, and every listed file found by the game's lookup with the same bytes as its host file
    uint32_t n = syshost_romfs_file_count(r);
    EXPECT_EQ(n, 315);  // mixed_tree: 2 top, 3 W1, 2 W2/w2, 2 Abc/abc, 3 Message, Deep kept, Long, link, 300 Many
    for (uint32_t i = 0; i < n; i++) {
        SyshostRomfsFile f;
        CHECK(syshost_romfs_file(r, i, &f) == 0);
        uint64_t st, sz;
        CHECKF(lookup(&t, f.path, &st, &sz), "listed but not found: %s", f.path);
        EXPECT_EQ(st, f.start);
        if (i) { SyshostRomfsFile p; syshost_romfs_file(r, i - 1, &p); EXPECT(p.start + p.size <= f.start); }
        EXPECT_EQ(f.start % 16, 0);
    }
    EXPECT_EQ(syshost_romfs_file_at(r, 0), (uint64_t)-1);  // the header
    syshost_romfs_close(r);
}

// folder only: a romfs.bin beside the folder (a player's old image, here junk) is never read
static void t_ignores_image(void) {
    char folder[1024], image[1024], ref[1100], why[256];
    build_pair(folder, image, sizeof folder);
    mixed_tree(folder);
    snprintf(ref, sizeof ref, "%s/ref-image.bin", th_tmpdir());
    CHECKF(romfs_build(folder, ref, NULL, why, sizeof why), "romfs_build: %s", why);
    put(th_tmpdir(), "romfs.bin", 4096, 7);  // junk where the ports kept their image
    uint64_t size;
    int fd = fopen_image(ref, &size);
    SyshostRomfs *r = open_folder(folder, 0);
    compare(r, fd, size, 200);
    char line[512];
    syshost_romfs_describe(r, line, sizeof line);
    EXPECT(strstr(line, "romfs: folder ") == line);
    syshost_romfs_close(r);
    close(fd);
    SyshostRomfsOpen o = {sizeof o, 0, NULL, NULL, 0, 0, NULL};
    EXPECT(syshost_romfs_open(&o, why, sizeof why) == NULL);
    EXPECT(strstr(why, "no romfs folder") != NULL);
}

// owner 12-05: no folder, an older version's romfs.bin beside where it was: read in place (read only, until v0.4)
static void t_old_image_fallback(void) {
    char folder[1024], image[1024], why[256], cmd[1200];
    build_pair(folder, image, sizeof folder);
    mixed_tree(folder);
    CHECKF(romfs_build(folder, image, NULL, why, sizeof why), "romfs_build: %s", why);
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", folder);
    CHECK(system(cmd) == 0);
    uint64_t size;
    int fd = fopen_image(image, &size);
    SyshostRomfs *r = open_folder(folder, 0);
    compare(r, fd, size, 200);
    snprintf(cmd, sizeof cmd, "%s/", folder);
    SyshostRomfs *r2 = open_folder(cmd, 0);   // (a trailing slash finds it too)
    CHECK_EQ(syshost_romfs_size(r2), size);
    syshost_romfs_close(r2);
    syshost_romfs_close(r);
    close(fd);
    CHECK(unlink(image) == 0);   // neither: the folder error as before
    SyshostRomfsOpen o = {sizeof o, 0, folder, NULL, 0, 0, NULL};
    EXPECT(syshost_romfs_open(&o, why, sizeof why) == NULL);
    EXPECT(why[0] != 0);
}

static void t_errors(void) {
    char why[256], p[1100];
    SyshostRomfsOpen o = {sizeof o, 0, "/nonexistent/romfs", NULL, 0, 0, NULL};
    EXPECT(syshost_romfs_open(&o, why, sizeof why) == NULL);
    EXPECT(strstr(why, "can't read") != NULL);
    snprintf(p, sizeof p, "%s/emptyfs", th_tmpdir());
    mkdir(p, 0755);
    put(p, ".DS_Store", 3, 1);
    mkdirs(p, "only/dirs");
    o.folder = p;
    EXPECT(syshost_romfs_open(&o, why, sizeof why) == NULL);
    EXPECT(strstr(why, "no files") != NULL);
    o.size = 4;
    EXPECT(syshost_romfs_open(&o, why, sizeof why) == NULL);
    EXPECT(syshost_romfs_open(NULL, why, sizeof why) == NULL);
    put(p, "x", 10, 2);
    o.size = sizeof o;
    SyshostRomfs *r = syshost_romfs_open(&o, why, sizeof why);
    CHECK(r != NULL);
    uint8_t b[16];
    uint64_t size = syshost_romfs_size(r);
    EXPECT_EQ(syshost_romfs_read(r, b, 16, size), 0);
    EXPECT_EQ(syshost_romfs_read(r, b, 16, size + 1000), 0);
    EXPECT_EQ(syshost_romfs_read(r, b, 0, 0), 0);
    EXPECT_EQ(syshost_romfs_read(r, b, 16, size - 3), 3);
    // the host file goes away while the game runs: -1, not zeros
    snprintf(p + strlen(p), sizeof p - strlen(p), "/x");
    CHECK(unlink(p) == 0);
    EXPECT_EQ(syshost_romfs_read(r, b, 4, SYSHOST_ROMFS_DATA_START), (uint64_t)-1);
    syshost_romfs_close(r);
    syshost_romfs_close(NULL);
}

// as many files as the biggest port has (one game 8,701) with RLIMIT_NOFILE soft 1024: the LRU stays small
static void t_fd_cap(void) {
    char folder[1024], image[1024], rel[64], why[256];
    build_pair(folder, image, sizeof folder);
    for (int i = 0; i < 9000; i++) {
        snprintf(rel, sizeof rel, "Pack%02d/file%05d.bin", i % 50, i);
        put(folder, rel, 1 + (uint64_t)(i % 97), (uint32_t)i);
    }
    CHECKF(romfs_build(folder, image, NULL, why, sizeof why), "romfs_build: %s", why);
    struct rlimit rl;
    CHECK(getrlimit(RLIMIT_NOFILE, &rl) == 0);
    rl.rlim_cur = rl.rlim_max < 1024 ? rl.rlim_max : 1024;
    CHECK(setrlimit(RLIMIT_NOFILE, &rl) == 0);
    SyshostRomfs *r = open_folder(folder, 0);
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    EXPECT_EQ(s.nofile_soft, rl.rlim_cur);
    EXPECT_EQ(s.max_fds, 128);
    uint64_t size;
    int fd = fopen_image(image, &size);
    uint32_t n = syshost_romfs_file_count(r);
    CHECK_EQ(n, 9000);
    uint8_t a[128], b[128];
    for (uint32_t k = 0; k < 3 * n; k++) {  // every file, then random ones
        uint32_t i = k < n ? k : (uint32_t)(rnd() % n);
        SyshostRomfsFile f;
        syshost_romfs_file(r, i, &f);
        CHECK_EQ(syshost_romfs_read(r, a, f.size, f.start), f.size);
        CHECK(pread(fd, b, f.size, (off_t)f.start) == (ssize_t)f.size);
        CHECKF(!memcmp(a, b, f.size), "%s differs", f.path);
    }
    syshost_romfs_stats(r, &s);
    EXPECT(s.peak_fds <= 128);
    EXPECT(s.opens >= 9000);
    syshost_romfs_close(r);
    close(fd);
}

// many threads, few descriptors
typedef struct { SyshostRomfs *r; int fd; uint64_t size; uint64_t seed; int bad; } Job;
static void *worker(void *p) {
    Job *j = p;
    uint8_t a[9000], b[9000];
    for (int k = 0; k < 3000; k++) {
        j->seed ^= j->seed << 13, j->seed ^= j->seed >> 7, j->seed ^= j->seed << 17;
        uint64_t off = j->seed % j->size, n = (j->seed >> 32) % sizeof a;
        int64_t got = syshost_romfs_read(j->r, a, n, off);
        ssize_t want = pread(j->fd, b, n, (off_t)off);
        if (got != (int64_t)want || (got > 0 && memcmp(a, b, (size_t)got))) j->bad++;
    }
    return NULL;
}
static void t_threads(void) {
    char folder[1024], image[1024], why[256];
    build_pair(folder, image, sizeof folder);
    mixed_tree(folder);
    CHECKF(romfs_build(folder, image, NULL, why, sizeof why), "romfs_build: %s", why);
    SyshostRomfs *r = open_folder(folder, 4);
    uint64_t size;
    int fd = fopen_image(image, &size);
    pthread_t th[8];
    Job j[8];
    for (int i = 0; i < 8; i++) {
        j[i] = (Job){r, fd, size, 0x1234567ull * (uint64_t)(i + 1), 0};
        CHECK(pthread_create(&th[i], NULL, worker, &j[i]) == 0);
    }
    for (int i = 0; i < 8; i++) { pthread_join(th[i], NULL); EXPECT_EQ(j[i].bad, 0); }
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    EXPECT(s.peak_fds <= 4);
    EXPECT_EQ(s.reads, 8 * 3000);
    syshost_romfs_close(r);
    close(fd);
}

// a few huge archives (one game: 83 files, 6.7 GB): offsets past 4 GiB, sparse files so the test writes ~nothing
static void t_huge_files(void) {
    char folder[1024], p[1200];
    snprintf(folder, sizeof folder, "%s/romfs", th_tmpdir());
    mkdirs(th_tmpdir(), "romfs/Pack");
    const uint64_t big = 3ull << 30;
    for (int i = 0; i < 2; i++) {
        snprintf(p, sizeof p, "%s/Pack/big%d.pack", folder, i);
        int fd = open(p, O_CREAT | O_WRONLY | O_TRUNC, 0644);
        CHECK(fd >= 0);
        if (ftruncate(fd, (off_t)big) != 0) { close(fd); TH_SKIP("no sparse 3 GB file here"); }
        char tag[16];
        snprintf(tag, sizeof tag, "END-OF-BIG%d", i);
        CHECK(pwrite(fd, tag, 16, (off_t)(big - 16)) == 16);
        CHECK(pwrite(fd, "HEAD", 4, 0) == 4);
        close(fd);
    }
    put(folder, "Pack/small.bin", 5, 1);
    SyshostRomfs *r = open_folder(folder, 0);
    int64_t k = syshost_romfs_find(r, "Pack/big1.pack");
    CHECK(k >= 0);
    SyshostRomfsFile f;
    syshost_romfs_file(r, (uint32_t)k, &f);
    EXPECT(f.start >= big);  // (its end is past 6 GiB: offsets above 4 GiB)
    char b[32] = {0};
    EXPECT_EQ(syshost_romfs_read(r, b, 16, f.start + big - 16), 16);
    EXPECT_STR(b, "END-OF-BIG1");
    EXPECT_EQ(syshost_romfs_read(r, b, 4, f.start), 4);
    EXPECT(!memcmp(b, "HEAD", 4));
    EXPECT_EQ(syshost_romfs_file_at(r, f.start + (1ull << 31)), k);
    // the game's lookup through the tables at the end of the 6 GB image
    Tabs t;
    tabs_load(r, &t);
    uint64_t st, sz;
    CHECK(lookup(&t, "Pack/small.bin", &st, &sz));
    EXPECT_EQ(sz, 5);
    EXPECT(st > (6ull << 30));
    syshost_romfs_close(r);
}

// ---- mod layers (SYSHOST_ROMFS_VERSION 3, CONTRACTS 4.12)
#include <stddef.h>
static SyshostRomfs *open_layers(const char *folder, const SyshostRomfsLayer *L, uint32_t n) {
    SyshostRomfsOpen o = {sizeof o, 0, folder, L, n, 0, NULL};
    char why[256];
    SyshostRomfs *r = syshost_romfs_open(&o, why, sizeof why);
    CHECKF(r != NULL, "open: %s", why);
    return r;
}
static void read_file(SyshostRomfs *r, const char *path, char *out, size_t n) {   // (small text files)
    int64_t i = syshost_romfs_find(r, path);
    CHECKF(i >= 0, "%s not in the image", path);
    SyshostRomfsFile f;
    CHECK(syshost_romfs_file(r, (uint32_t)i, &f) == 0);
    CHECK(f.size < n);
    CHECK_EQ(syshost_romfs_read(r, out, f.size, f.start), f.size);
    out[f.size] = 0;
}
static void put_text(const char *root, const char *rel, const char *text) {
    char p[8192];
    mkdir(root, 0755);
    snprintf(p, sizeof p, "%s/%s", root, rel);
    const char *slash = strrchr(rel, '/');
    if (slash) {
        char d[8192];
        snprintf(d, sizeof d, "%.*s", (int)(slash - rel), rel);
        mkdirs(root, d);
    }
    FILE *f = fopen(p, "wb");
    CHECK(f != NULL);
    fputs(text, f);
    fclose(f);
}

// a version 2 caller (the struct without the layer fields) and a v3 one with no layer: both the image of the folder
static void t_layers_v2_callers(void) {
    char folder[1024], image[1024], why[256];
    build_pair(folder, image, sizeof folder);
    mixed_tree(folder);
    CHECKF(romfs_build(folder, image, NULL, why, sizeof why), "romfs_build: %s", why);
    uint64_t size;
    int fd = fopen_image(image, &size);
    SyshostRomfsOpen o2 = {(uint32_t)offsetof(SyshostRomfsOpen, layers), 0, folder, NULL, 0, 0, NULL};
    SyshostRomfs *r = syshost_romfs_open(&o2, why, sizeof why);
    CHECKF(r != NULL, "v2 open: %s", why);
    compare(r, fd, size, 500);
    SyshostRomfsStats s2;
    memset(&s2, 0xEE, sizeof s2);
    s2.size = (uint32_t)offsetof(SyshostRomfsStats, mod_layers);
    syshost_romfs_stats(r, &s2);   // (a v2 caller's struct: only its own bytes are written)
    EXPECT_EQ(s2.files, syshost_romfs_file_count(r));
    EXPECT_EQ(s2.mod_layers, 0xEEEEEEEEu);
    syshost_romfs_close(r);
    SyshostRomfsLayer none = {0};
    r = open_layers(folder, &none, 0);
    compare(r, fd, size, 500);
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    EXPECT_EQ(s.mod_layers, 0);
    EXPECT_EQ(syshost_romfs_conflicts(r, NULL), 0);
    char line[512];
    syshost_romfs_describe(r, line, sizeof line);
    EXPECT(strstr(line, "mods:") == NULL);
    syshost_romfs_close(r);
    close(fd);
}

// two layers over the mixed tree give exactly the image of the folder merged by hand (top layer applied last)
static void t_layers_merged_image(void) {
    const char *t = th_tmpdir();
    char base[1024], a[1024], b[1024], merged[1024], image[1024], why[256];
    snprintf(base, sizeof base, "%s/base", t), snprintf(a, sizeof a, "%s/modA", t), snprintf(b, sizeof b, "%s/modB", t);
    snprintf(merged, sizeof merged, "%s/merged", t), snprintf(image, sizeof image, "%s/merged.bin", t);
    mkdir(base, 0755), mkdir(merged, 0755), mkdir(a, 0755), mkdir(b, 0755);
    uint64_t seed = rng;   // (mixed_tree draws random sizes: the same draws for both)
    mixed_tree(base);
    rng = seed;
    mixed_tree(merged);
    // (its link.szs points at Stage2, which the layers replace: by hand it becomes a copy of the base Stage2)
    char ln[1100];
    snprintf(ln, sizeof ln, "%s/StageData/link.szs", merged);
    CHECK(unlink(ln) == 0);
    put(merged, "StageData/link.szs", 16, 3);
    // A (top): a bigger, a smaller and an emptied replacement, a new file in a new nested folder, a new top file
    put(a, "StageData/W1/Stage2.szs", 9000, 21);
    put(a, "StageData/W1/Stage1.szs", 5, 22);
    put(a, "Message/z", 0, 0);
    put(a, "NewData/Deep/One/new.bin", 777, 23);
    put(a, "zz-new.txt", 12, 24);
    // B (below): the same Stage2 (shadowed by A), its own replacement and an addition
    put(b, "StageData/W1/Stage2.szs", 50, 31);
    put(b, "StageData/W2/a", 99, 32);
    put(b, "NewData/b.bin", 3, 33);
    // by hand: B first, then A over it
    put(merged, "StageData/W1/Stage2.szs", 9000, 21);
    put(merged, "StageData/W1/Stage1.szs", 5, 22);
    put(merged, "Message/z", 0, 0);
    put(merged, "NewData/Deep/One/new.bin", 777, 23);
    put(merged, "zz-new.txt", 12, 24);
    put(merged, "StageData/W2/a", 99, 32);
    put(merged, "NewData/b.bin", 3, 33);
    CHECKF(romfs_build(merged, image, NULL, why, sizeof why), "romfs_build: %s", why);
    uint64_t size;
    int fd = fopen_image(image, &size);
    SyshostRomfsLayer L[2] = {{a, "mod-a", NULL, 0, 0}, {b, "mod-b", NULL, 0, 0}};
    SyshostRomfs *r = open_layers(base, L, 2);
    compare(r, fd, size, 2000);
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    EXPECT_EQ(s.mod_layers, 2);
    EXPECT_EQ(s.mod_files, 8);
    EXPECT_EQ(s.mod_replaced, 4);   // A: Stage2, Stage1, z; B: W2/a
    EXPECT_EQ(s.mod_added, 3);      // A: new.bin, zz-new.txt; B: b.bin
    EXPECT_EQ(s.mod_shadowed, 1);   // B's Stage2
    EXPECT_EQ(s.mod_dirs, 3);       // NewData, Deep, One
    const SyshostRomfsConflict *rows;
    CHECK_EQ(syshost_romfs_conflicts(r, &rows), 1);
    EXPECT_STR(rows[0].path, "StageData/W1/Stage2.szs");
    EXPECT_EQ(rows[0].winner, 0);
    CHECK_EQ(rows[0].n_losers, 1);
    EXPECT_EQ(rows[0].losers[0], 1);
    EXPECT_STR(syshost_romfs_layer_name(r, 1), "mod-b");
    EXPECT_STR(syshost_romfs_layer_name(r, 2), "");
    int64_t k = syshost_romfs_find(r, "StageData/W2/a");
    CHECK(k >= 0);
    EXPECT_EQ(syshost_romfs_file_layer(r, (uint32_t)k), 1);
    k = syshost_romfs_find(r, "top.bin");
    CHECK(k >= 0);
    EXPECT_EQ(syshost_romfs_file_layer(r, (uint32_t)k), (uint64_t)(int64_t)-1);
    // the game's own lookup through the rebuilt tables
    Tabs tb;
    tabs_load(r, &tb);
    uint64_t st, sz;
    CHECK(lookup(&tb, "NewData/Deep/One/new.bin", &st, &sz));
    EXPECT_EQ(sz, 777);
    CHECK(lookup(&tb, "StageData/W1/Stage2.szs", &st, &sz));
    EXPECT_EQ(sz, 9000);
    char line[512];
    syshost_romfs_describe(r, line, sizeof line);
    EXPECT(strstr(line, "; mods: 2 layers, 8 files, 4 replaced, 3 added, 1 shadowed, 0 skipped") != NULL);
    syshost_romfs_close(r);
    close(fd);
}

// case: a single case-insensitive base match keeps the base spelling; two candidates: added as new
static void t_layers_case_fold(void) {
    const char *t = th_tmpdir();
    char base[1024], a[1024], buf[64];
    snprintf(base, sizeof base, "%s/base", t), snprintf(a, sizeof a, "%s/mod", t);
    mkdir(base, 0755);
    mixed_tree(base);   // has Message/z, StageData/Abc.bin + StageData/abc.bin, StageData/W2 + StageData/w2
    put_text(a, "MESSAGE/Z", "zz");          // one match (folder and file): Message/z
    put_text(a, "stagedata/ABC.BIN", "ab");  // folder StageData by case; two file candidates: new
    put_text(a, "STAGEDATA/W2/a", "w2");     // STAGEDATA -> StageData by case, then W2 exact (w2 is not looked at)
    SyshostRomfsLayer L = {a, "case", NULL, 0, 0};
    SyshostRomfs *r = open_layers(base, &L, 1);
    read_file(r, "Message/z", buf, sizeof buf);
    EXPECT_STR(buf, "zz");
    EXPECT(syshost_romfs_find(r, "MESSAGE/Z") < 0);
    read_file(r, "StageData/ABC.BIN", buf, sizeof buf);
    EXPECT_STR(buf, "ab");
    EXPECT(syshost_romfs_find(r, "StageData/Abc.bin") >= 0);
    EXPECT(syshost_romfs_find(r, "StageData/abc.bin") >= 0);
    // STAGEDATA -> StageData (one folder), then W2 exact
    read_file(r, "StageData/W2/a", buf, sizeof buf);
    EXPECT_STR(buf, "w2");
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    EXPECT_EQ(s.mod_replaced, 2);
    EXPECT_EQ(s.mod_added, 1);
    EXPECT_EQ(s.mod_ambiguous, 1);
    EXPECT_EQ(s.mod_dirs, 0);
    Tabs tb;
    tabs_load(r, &tb);
    uint64_t st, sz;
    CHECK(lookup(&tb, "StageData/ABC.BIN", &st, &sz));
    EXPECT_EQ(sz, 2);
    syshost_romfs_close(r);
}

// aliases: a base file's own bytes at a new path and at a replaced one; a missing source is skipped
static void t_layers_alias(void) {
    const char *t = th_tmpdir();
    char base[1024], a[1024], buf[64];
    snprintf(base, sizeof base, "%s/base", t), snprintf(a, sizeof a, "%s/mod", t);
    put_text(base, "Text/en/menu.txt", "Start\n");
    put_text(base, "Text/fr/menu.txt", "Commencer\n");
    put_text(base, "Text/de/menu.txt", "Starten\n");
    put_text(a, "Text/fr/menu.txt", "Mod FR\n");   // the mod replaces fr too: aliases still serve the base fr bytes
    SyshostRomfsAlias al[4] = {
        {"Text/en/menu.txt", "Text/fr/menu.txt"},      // replace en with base fr
        {"/Text/new/menu.txt", "text/DE/menu.txt"},   // new folder + path; from by case
        {"Text/en/x.txt", "Text/none.txt"},           // missing: skipped
        {"Text/../evil.txt", "Text/de/menu.txt"},     // unsafe: skipped
    };
    SyshostRomfsLayer L = {a, "alias", al, 4, 0};
    SyshostRomfs *r = open_layers(base, &L, 1);
    read_file(r, "Text/en/menu.txt", buf, sizeof buf);
    EXPECT_STR(buf, "Commencer\n");
    read_file(r, "Text/fr/menu.txt", buf, sizeof buf);
    EXPECT_STR(buf, "Mod FR\n");
    read_file(r, "Text/new/menu.txt", buf, sizeof buf);
    EXPECT_STR(buf, "Starten\n");
    EXPECT(syshost_romfs_find(r, "Text/en/x.txt") < 0);
    EXPECT(syshost_romfs_find(r, "evil.txt") < 0);
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    EXPECT_EQ(s.mod_replaced, 2);
    EXPECT_EQ(s.mod_added, 1);
    EXPECT_EQ(s.mod_skipped, 2);
    // an alias-only layer (no folder) under a layer that has the path: shadowed
    SyshostRomfsLayer L2[2] = {{a, "top", NULL, 0, 0}, {NULL, "below", al, 1, 0}};
    syshost_romfs_close(r);
    put_text(a, "Text/en/menu.txt", "Top EN\n");
    r = open_layers(base, L2, 2);
    read_file(r, "Text/en/menu.txt", buf, sizeof buf);
    EXPECT_STR(buf, "Top EN\n");
    const SyshostRomfsConflict *rows;
    CHECK_EQ(syshost_romfs_conflicts(r, &rows), 1);
    EXPECT_STR(rows[0].path, "Text/en/menu.txt");
    EXPECT_EQ(rows[0].losers[0], 1);
    syshost_romfs_close(r);
}

// unsafe names, the reserved delete suffix, hidden files, symlinks in and out of the layer folder
static void t_layers_unsafe(void) {
    const char *t = th_tmpdir();
    char base[1024], a[1024], out[1024], p[2048], q[2048], buf[64];
    snprintf(base, sizeof base, "%s/base", t), snprintf(a, sizeof a, "%s/mod", t), snprintf(out, sizeof out, "%s/outside", t);
    put_text(base, "a.txt", "base\n");
    put_text(a, "back\\slash.txt", "x");
    put_text(a, "a.txt.nxmod-delete", "x");
    put_text(a, ".hidden", "x");
    put_text(a, "inside.txt", "inside\n");
    put_text(out, "secret.txt", "secret\n");
    snprintf(p, sizeof p, "%s/secret.txt", out), snprintf(q, sizeof q, "%s/link-out.txt", a);
    CHECK(symlink(p, q) == 0);
    snprintf(p, sizeof p, "%s/inside.txt", a), snprintf(q, sizeof q, "%s/link-in.txt", a);
    CHECK(symlink(p, q) == 0);
    snprintf(q, sizeof q, "%s/dir-out", a);
    CHECK(symlink(out, q) == 0);
    char longname[300];
    memset(longname, 'n', 256), longname[256] = 0;
    snprintf(p, sizeof p, "%s/%s", a, longname);
    FILE *f = fopen(p, "wb");
    if (f) fclose(f);   // (a file system that refuses 256-byte names: nothing to skip)
    SyshostRomfsLayer L = {a, "unsafe", NULL, 0, 0};
    SyshostRomfs *r = open_layers(base, &L, 1);
    EXPECT(syshost_romfs_find(r, "back\\slash.txt") < 0);
    EXPECT(syshost_romfs_find(r, "a.txt.nxmod-delete") < 0);
    EXPECT(syshost_romfs_find(r, ".hidden") < 0);
    EXPECT(syshost_romfs_find(r, "link-out.txt") < 0);
    EXPECT(syshost_romfs_find(r, "dir-out/secret.txt") < 0);
    read_file(r, "link-in.txt", buf, sizeof buf);
    EXPECT_STR(buf, "inside\n");
    read_file(r, "a.txt", buf, sizeof buf);
    EXPECT_STR(buf, "base\n");
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    EXPECT_EQ(s.mod_added, 2);   // inside.txt, link-in.txt
    EXPECT(s.mod_skipped >= 4);  // backslash, delete suffix, link-out, dir-out (+ the long name)
    syshost_romfs_close(r);
    // too many layers
    SyshostRomfsLayer *many = calloc(SYSHOST_ROMFS_LAYERS_MAX + 1, sizeof *many);
    CHECK(many != NULL);
    SyshostRomfsOpen o = {sizeof o, 0, base, many, SYSHOST_ROMFS_LAYERS_MAX + 1, 0, NULL};
    char why[128];
    EXPECT(syshost_romfs_open(&o, why, sizeof why) == NULL);
    EXPECT_STR(why, "too many layers");
    free(many);
}

static const th_case cases[] = {
    TH_CASE(t_identical_mixed, "syshost_romfs.h: byte-identical to romfs_build"),
    TH_CASE(t_identical_small, "syshost_romfs.h: empty files only"),
    TH_CASE(t_identical_deep, "syshost_romfs.h: deep tree, 16 fds"),
    TH_CASE(t_listing, "syshost_romfs.h: tables, find, file_at"),
    TH_CASE(t_ignores_image, "syshost_romfs.h: folder only, a romfs.bin beside it unread"),
    TH_CASE(t_old_image_fallback, "syshost_romfs.h: no folder, an older romfs.bin read in place"),
    TH_CASE(t_errors, "syshost_romfs.h: errors"),
    TH_CASE(t_fd_cap, "syshost_romfs.h: 9000 files, nofile 1024"),
    TH_CASE(t_threads, "syshost_romfs.h: 8 threads, 4 fds"),
    TH_CASE(t_huge_files, "syshost_romfs.h: offsets past 4 GiB"),
    TH_CASE(t_layers_v2_callers, "CONTRACTS 4.12: v2 callers, no layer = the v2 image"),
    TH_CASE(t_layers_merged_image, "CONTRACTS 4.12: top wins, image = the folder merged by hand"),
    TH_CASE(t_layers_case_fold, "CONTRACTS 4.12: case fold, base spelling, ambiguous"),
    TH_CASE(t_layers_alias, "CONTRACTS 4.12: aliases"),
    TH_CASE(t_layers_unsafe, "CONTRACTS 4.12: unsafe names and symlinks"),
};
TH_MAIN(cases)
