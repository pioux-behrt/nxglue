// tests/unit/t_gamedata_plugin.c: game-data plug-ins (include/nxglue_gamedata.h, CONTRACTS 4.15, M3). The example
// plug-in (examples/gamedata_plugin, a test fixture) serves a plain image and an "example stream" whose chunk table
// it keeps in the host's index store; the loader refuses broken plug-ins with their reason and falls back to the
// folder; the index store is keyed, checked and replaced whole. Synthetic files made here only: no game data.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "gamedata_int.h"
#include "syshost_dump.h"
#include "syshost_gamedata.h"
#include "syshost_romfs.h"
#include "setup_int.h"

#include <pthread.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <time.h>
#include <utime.h>

#ifndef EXAMPLE_PLUGIN
#  error "EXAMPLE_PLUGIN: the example plug-in's path (Makefile)"
#endif

static uint64_t rng = 0xBB67AE8584CAA73Bull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }

static void build_dir(char *out, size_t n) {   // the folder of the example plug-in (= the build folder)
    snprintf(out, n, "%s", EXAMPLE_PLUGIN);
    *strrchr(out, '/') = 0;
}
static void put(const char *root, const char *rel, uint64_t size, uint32_t seed, int zeros) {
    char p[4096];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    FILE *f = fopen(p, "wb");
    CHECKF(f != NULL, "can't write %s", p);
    for (uint64_t i = 0; i < size; i++) fputc(zeros ? 0 : (int)((i * 131u + seed * 7u + (i >> 9)) & 0xFF), f);
    fclose(f);
}
static void put_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    CHECKF(f != NULL, "can't write %s", path);
    fputs(text, f);
    fclose(f);
}
static uint64_t img_hash(SyshostRomfs *r) {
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
static void write_image(SyshostRomfs *r, const char *path) {
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    uint64_t size = syshost_romfs_size(r);
    uint8_t *b = malloc(size);
    CHECK(b != NULL);
    CHECK_EQ(syshost_romfs_read(r, b, size, 0), size);
    CHECK(fwrite(b, 1, size, f) == size);
    fclose(f), free(b);
}
static bool is_source(SyshostRomfs *r) {
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    return s.src_kind == 1;
}
static void describe(SyshostRomfs *r, char *buf, size_t n) { syshost_romfs_describe(r, buf, n); }

// a game folder: romfs/ (optional), game.romfs (its image), game.xmp (the example stream of it)
typedef struct { char root[1024], folder[1100], image[1100], xmp[1100], src[1100]; uint64_t hash; } Game;
static void make_game(Game *g, const char *name, bool keep_folder) {
    snprintf(g->root, sizeof g->root, "%s/%s", th_tmpdir(), name);
    snprintf(g->folder, sizeof g->folder, "%s/romfs", g->root);
    snprintf(g->image, sizeof g->image, "%s/game.romfs", g->root);
    snprintf(g->xmp, sizeof g->xmp, "%s/game.xmp", g->root);
    snprintf(g->src, sizeof g->src, "%s/gamedata.src", g->root);
    put(g->folder, "a.bin", 100, 1, 0);
    put(g->folder, "Sub/b.bin", 200000, 2, 0);
    put(g->folder, "Sub/zeros.bin", 300000, 0, 1);   // whole zero chunks in the stream
    put(g->folder, "Stage/c.szs", 777777, 3, 0);
    for (int i = 0; i < 30; i++) {
        char rel[64];
        snprintf(rel, sizeof rel, "Many/f%02d.bin", i);
        put(g->folder, rel, rnd() % 9000, (uint32_t)i, 0);
    }
    SyshostRomfsOpen o = {sizeof o, 0, g->folder, NULL, 0, 0, NULL};
    char why[300], bd[1024], cmd[4000];
    SyshostRomfs *f = syshost_romfs_open(&o, why, sizeof why);
    CHECKF(f != NULL, "%s", why);
    write_image(f, g->image);
    g->hash = img_hash(f);
    syshost_romfs_close(f);
    build_dir(bd, sizeof bd);
    snprintf(cmd, sizeof cmd, "'%s/xmp_pack' '%s' '%s' 16 > /dev/null", bd, g->image, g->xmp);
    CHECK(system(cmd) == 0);
    if (!keep_folder) {
        snprintf(cmd, sizeof cmd, "rm -rf '%s'", g->folder);
        CHECK(system(cmd) == 0);
    }
}
static void write_src(const Game *g, const char *base, const char *plugin, const char *extra) {
    char t[4000];
    snprintf(t, sizeof t, "source = plugin:example\nbase = %s\nplugin = %s\n%s", base, plugin, extra ? extra : "");
    put_text(g->src, t);
}
static SyshostRomfs *open_root(const Game *g, char *note, size_t nn, char *why, size_t wn) {
    SyshostGamedataOpen o = {sizeof o, 0, g->root, NULL, 0, SYSHOST_GAMEDATA_AUTO, 0, 0, NULL, note, nn};
    note[0] = 0;
    return syshost_gamedata_open(&o, why, wn);
}
static bool idx_exists(const Game *g) {
    char p[1200];
    struct stat st;
    snprintf(p, sizeof p, "%s/%s/example.idx", g->root, SYSHOST_GDIDX_DIR);
    return stat(p, &st) == 0;
}

// ---- the plain image through the plug-in = the folder; the source line names the plug-in
static void t_plugin_plain(void) {
    Game g;
    make_game(&g, "plain", false);
    write_src(&g, "game.romfs", EXAMPLE_PLUGIN, NULL);
    char note[700], why[700], d[2000];
    SyshostRomfs *r = open_root(&g, note, sizeof note, why, sizeof why);
    CHECKF(r && is_source(r) && !note[0], "%s / %s", why, note);
    CHECK_EQ(img_hash(r), g.hash);
    describe(r, d, sizeof d);
    CHECKF(strstr(d, "plug-in example 1.0 (MIT") != NULL, "%s", d);
    CHECK(!idx_exists(&g));   // (a plain image needs no index: none saved)
    syshost_romfs_close(r);
}

// ---- the example stream: index built at the first open, loaded at the next, rebuilt when the file or the index
// changes, never used with index=0; the image is the same every time
static void t_plugin_index(void) {
    Game g;
    make_game(&g, "stream", false);
    write_src(&g, "game.xmp", EXAMPLE_PLUGIN, NULL);
    char note[700], why[700], d[2000], p[1200];
    SyshostRomfs *r = open_root(&g, note, sizeof note, why, sizeof why);
    CHECKF(r && is_source(r), "%s / %s", why, note);
    describe(r, d, sizeof d);
    CHECKF(strstr(d, "index built") != NULL, "%s", d);
    CHECK_EQ(img_hash(r), g.hash);
    syshost_romfs_close(r);
    CHECK(idx_exists(&g));
    r = open_root(&g, note, sizeof note, why, sizeof why);
    CHECKF(r != NULL, "%s", why);
    describe(r, d, sizeof d);
    CHECKF(strstr(d, "index loaded") != NULL, "%s", d);
    CHECK_EQ(img_hash(r), g.hash);
    syshost_romfs_close(r);
    // the game file's mtime moves: the key differs, a new index
    struct utimbuf ut = {time(NULL) - 1000, time(NULL) - 1000};
    CHECK(utime(g.xmp, &ut) == 0);
    r = open_root(&g, note, sizeof note, why, sizeof why);
    CHECKF(r != NULL, "%s", why);
    describe(r, d, sizeof d);
    CHECKF(strstr(d, "index built") != NULL, "%s", d);
    syshost_romfs_close(r);
    // a damaged index (one payload byte): its hash fails, the plug-in scans and saves a good one
    snprintf(p, sizeof p, "%s/%s/example.idx", g.root, SYSHOST_GDIDX_DIR);
    FILE *f = fopen(p, "r+b");
    CHECK(f != NULL);
    fseek(f, -3, SEEK_END);
    int c = fgetc(f);
    fseek(f, -3, SEEK_END);
    fputc(c ^ 0x5A, f);
    fclose(f);
    r = open_root(&g, note, sizeof note, why, sizeof why);
    CHECKF(r != NULL, "%s", why);
    describe(r, d, sizeof d);
    CHECKF(strstr(d, "index built") != NULL, "%s", d);
    CHECK_EQ(img_hash(r), g.hash);
    syshost_romfs_close(r);
    // an option is part of the key; index=0: the plug-in neither loads nor saves
    write_src(&g, "game.xmp", EXAMPLE_PLUGIN, "[options]\nindex = 0\n");
    r = open_root(&g, note, sizeof note, why, sizeof why);
    CHECKF(r != NULL, "%s", why);
    describe(r, d, sizeof d);
    CHECKF(strstr(d, "index none") != NULL, "%s", d);
    CHECK_EQ(img_hash(r), g.hash);
    syshost_romfs_close(r);
    // no temporary files left
    char cmd[1400];
    snprintf(cmd, sizeof cmd, "ls '%s/%s' | grep -q tmp", g.root, SYSHOST_GDIDX_DIR);
    CHECK(system(cmd) != 0);
}

// ---- broken plug-ins: each refused with its reason; with romfs/ there the folder is used and the note says why
static void t_plugin_refused(void) {
    Game g, h;
    make_game(&g, "refused", true);
    make_game(&h, "refused-nofolder", false);
    char bd[1024], pl[1200], note[700], why[700];
    build_dir(bd, sizeof bd);
    static const struct { int bad; const char *want; } cases[] = {
        {1, "ABI major differs"}, {2, "too short"}, {3, "needs a newer nxglue"},
        {4, "made to fail"}, {5, "has no nxglue_gamedata_plugin_v1"}, {6, "different plug-in"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        snprintf(pl, sizeof pl, "%s/gdbad/nxglue-gamedata-bad%d.so", bd, cases[i].bad);
        write_src(&g, "game.xmp", pl, NULL);
        SyshostRomfs *r = open_root(&g, note, sizeof note, why, sizeof why);
        CHECKF(r && !is_source(r), "bad %d: %s", cases[i].bad, why);
        CHECKF(strstr(note, cases[i].want) && strstr(note, "using"), "bad %d: note '%s'", cases[i].bad, note);
        CHECK_EQ(img_hash(r), g.hash);
        syshost_romfs_close(r);
        write_src(&h, "game.xmp", pl, NULL);
        r = open_root(&h, note, sizeof note, why, sizeof why);
        CHECKF(!r && strstr(why, cases[i].want), "bad %d no folder: '%s'", cases[i].bad, why);
    }
    // not installed (explicit path missing), and a bad name
    write_src(&h, "game.xmp", "/nonexistent/nxglue-gamedata-example.so", NULL);
    SyshostRomfs *r = open_root(&h, note, sizeof note, why, sizeof why);
    CHECKF(!r && strstr(why, "plug-in 'example', which is not installed"), "%s", why);
    put_text(h.src, "source = plugin:Bad/Name\nbase = game.xmp\n");
    r = open_root(&h, note, sizeof note, why, sizeof why);
    CHECKF(!r && strstr(why, "only a-z"), "%s", why);
    // a file the plug-in does not read (probe 0)
    char other[1200];
    snprintf(other, sizeof other, "%s/other.bin", h.root);
    put_text(other, "not a game file at all, just text");
    write_src(&h, "other.bin", EXAMPLE_PLUGIN, NULL);
    r = open_root(&h, note, sizeof note, why, sizeof why);
    CHECKF(!r && strstr(why, "does not read"), "%s", why);
    // a moved game file: the fingerprint check comes first
    write_src(&h, "game.xmp", EXAMPLE_PLUGIN, "fingerprint = 1:2\n");
    r = open_root(&h, note, sizeof note, why, sizeof why);
    CHECKF(!r && strstr(why, "changed since setup"), "%s", why);
}

// ---- the index store itself: key, format and hash checked; concurrent saves and loads see a whole index
typedef struct { const char *root; int id; int bad; } StoreArg;
static void *store_thread(void *u) {
    StoreArg *a = u;
    uint8_t buf[50000];
    for (int it = 0; it < 40; it++) {
        if (a->id < 2) {
            memset(buf, a->id ? 0xB1 : 0xA0, sizeof buf);
            syshost_gdidx_save(a->root, "conc", "k", 1, buf, sizeof buf - (size_t)a->id * 1000);
        } else {
            void *d;
            uint64_t n;
            if (syshost_gdidx_load(a->root, "conc", "k", 1, &d, &n)) {
                uint8_t v = ((uint8_t *)d)[0];
                bool ok = (v == 0xA0 && n == 50000) || (v == 0xB1 && n == 49000);
                for (uint64_t i = 0; ok && i < n; i++) ok = ((uint8_t *)d)[i] == v;
                if (!ok) a->bad++;
                free(d);
            }
        }
    }
    return NULL;
}
static void t_index_store(void) {
    char root[1100];
    snprintf(root, sizeof root, "%s/store", th_tmpdir());
    mkdir(root, 0755);
    void *d;
    uint64_t n;
    CHECK_EQ(syshost_gdidx_load(root, "x", "key-1", 1, &d, &n), 0);   // nothing saved
    CHECK_EQ(syshost_gdidx_save(root, "x", "key-1", 1, "hello", 5), 0);
    CHECK_EQ(syshost_gdidx_load(root, "x", "key-1", 1, &d, &n), 1);
    CHECK(n == 5 && !memcmp(d, "hello", 5));
    free(d);
    CHECK_EQ(syshost_gdidx_load(root, "x", "key-2", 1, &d, &n), 0);   // other key
    CHECK_EQ(syshost_gdidx_load(root, "x", "key-1", 2, &d, &n), 0);   // other format
    CHECK_EQ(syshost_gdidx_save(root, "x", "key-1", 1, "", 0), 0);    // empty is allowed
    CHECK_EQ(syshost_gdidx_load(root, "x", "key-1", 1, &d, &n), 1);
    CHECK_EQ(n, 0);
    free(d);
    CHECK(syshost_gdidx_save("/nonexistent/root", "x", "k", 1, "a", 1) == -1);   // not stored, not fatal
    pthread_t t[4];
    StoreArg a[4];
    for (int i = 0; i < 4; i++) a[i] = (StoreArg){root, i, 0}, pthread_create(&t[i], NULL, store_thread, &a[i]);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    CHECK_EQ(a[2].bad + a[3].bad, 0);
}

// ---- 8 threads of random reads through the plug-in (block cache in front, the stream's chunks behind)
typedef struct { SyshostRomfs *r; const uint8_t *want; uint64_t size; int bad; uint64_t seed; } RdArg;
static void *read_thread(void *u) {
    RdArg *a = u;
    uint8_t buf[300000];
    uint64_t s = a->seed;
    for (int i = 0; i < 400; i++) {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        uint64_t off = s % a->size, n = 1 + (s >> 40) % (i & 1 ? 300000 : 5000);
        if (n > a->size - off) n = a->size - off;
        if (syshost_romfs_read(a->r, buf, n, off) != (int64_t)n || memcmp(buf, a->want + off, (size_t)n)) a->bad++;
    }
    return NULL;
}
static void t_plugin_threads(void) {
    Game g;
    make_game(&g, "threads", false);
    write_src(&g, "game.xmp", EXAMPLE_PLUGIN, NULL);
    char note[700], why[700];
    SyshostGamedataOpen o = {sizeof o, 0, g.root, NULL, 0, SYSHOST_GAMEDATA_AUTO, 1, 0, NULL, note, sizeof note};   // 1 MB: evictions
    SyshostRomfs *r = syshost_gamedata_open(&o, why, sizeof why);
    CHECKF(r && is_source(r), "%s", why);
    uint64_t size = syshost_romfs_size(r);
    uint8_t *want = malloc(size);
    CHECK(want != NULL);
    CHECK_EQ(syshost_romfs_read(r, want, size, 0), size);
    pthread_t t[8];
    RdArg a[8];
    for (int i = 0; i < 8; i++) a[i] = (RdArg){r, want, size, 0, 0x9E3779B97F4A7C15ull * (uint64_t)(i + 1)}, pthread_create(&t[i], NULL, read_thread, &a[i]);
    int bad = 0;
    for (int i = 0; i < 8; i++) pthread_join(t[i], NULL), bad += a[i].bad;
    CHECK_EQ(bad, 0);
    SyshostRomfsStats st = {.size = sizeof st};
    syshost_romfs_stats(r, &st);
    CHECKF(st.cache_blocks > 0 && st.cache_misses > 0 && st.cache_hits > 0, "cache %u blocks, %llu hits, %llu misses",
           st.cache_blocks, (unsigned long long)st.cache_hits, (unsigned long long)st.cache_misses);
    syshost_romfs_close(r);
    free(want);
}

// ---- M4: no extracted folders. Code files written to exefs/ from the plug-in, kept when current, rewritten when the
// game file's code changes (stale extra modules removed); the RomFS marker check through the plug-in source
static bool same_file(const char *a, const char *b) {
    char cmd[2600];
    snprintf(cmd, sizeof cmd, "cmp -s '%s' '%s'", a, b);
    return system(cmd) == 0;
}
static void put_nso(const char *dir, uint32_t seed) {   // a made-up "main": random bytes after an NSO0 magic
    char p[1300];
    put(dir, "main", 70000, seed, 0);
    snprintf(p, sizeof p, "%s/main", dir);
    FILE *f = fopen(p, "r+b");
    CHECK(f != NULL);
    fwrite("NSO0", 1, 4, f);
    fclose(f);
}
static void t_plugin_exefs(void) {
    Game g;
    make_game(&g, "exefs", false);   // (no romfs/ folder)
    char code[1200], ex[1200], a[1300], b[1300], extra[1400], why[700];
    snprintf(code, sizeof code, "%s/pkgcode", g.root);
    snprintf(ex, sizeof ex, "%s/exefs", g.root);
    put_nso(code, 11);
    put(code, "main.npdm", 900, 12, 0);
    put(code, "sdk", 123457, 13, 0);
    snprintf(extra, sizeof extra, "[options]\ncode = %s\n", code);
    // a folder install (no gamedata.src): nothing to do
    CHECK_EQ(syshost_gamedata_exefs(g.root, NULL, why, sizeof why), 0);
    write_src(&g, "game.xmp", EXAMPLE_PLUGIN, extra);
    CHECKF(syshost_gamedata_exefs(g.root, NULL, why, sizeof why) == 1, "%s", why);
    static const char *const names[] = {"main", "main.npdm", "sdk"};
    for (int i = 0; i < 3; i++) {
        snprintf(a, sizeof a, "%s/%s", code, names[i]), snprintf(b, sizeof b, "%s/%s", ex, names[i]);
        CHECKF(same_file(a, b), "%s", names[i]);
    }
    CHECKF(syshost_gamedata_exefs(g.root, NULL, why, sizeof why) == 0, "current: %s", why);   // current: no write
    // the game file's code changes (a new main header, a module gone, a stale module present): rewritten
    put_nso(code, 99);
    snprintf(a, sizeof a, "%s/sdk", code), remove(a);
    put(ex, "subsdk9", 10, 1, 0);
    CHECKF(syshost_gamedata_exefs(g.root, NULL, why, sizeof why) == 1, "%s", why);
    snprintf(a, sizeof a, "%s/main", code), snprintf(b, sizeof b, "%s/main", ex);
    CHECK(same_file(a, b));
    struct stat st;
    snprintf(b, sizeof b, "%s/sdk", ex);
    CHECK(stat(b, &st) != 0);
    snprintf(b, sizeof b, "%s/subsdk9", ex);
    CHECK(stat(b, &st) != 0);
    // the RomFS through the source: a file, a folder, a missing path; "folder" override = no source
    CHECK_EQ(syshost_gamedata_has(g.root, NULL, "Stage/c.szs"), 1);
    CHECK_EQ(syshost_gamedata_has(g.root, NULL, "/Sub"), 1);
    CHECK_EQ(syshost_gamedata_has(g.root, NULL, "Su"), 0);
    CHECK_EQ(syshost_gamedata_has(g.root, NULL, ""), 1);
    CHECK_EQ(syshost_gamedata_has(g.root, "folder", "a.bin"), -1);
    // the dump check: exefs/ deleted, no romfs/: still a whole dump (marker found through the plug-in)
    char cmd[1400];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", ex);
    CHECK(system(cmd) == 0);
    SyshostDumpExpect e = {.size = sizeof e, .romfs_marker = "Stage"};
    SyshostDumpReport r = {.size = sizeof r};
    uint32_t pr = syshost_dump_check(g.root, &e, &r);
    CHECKF((pr & (SYSHOST_DUMP_NO_EXEFS | SYSHOST_DUMP_NO_MAIN | SYSHOST_DUMP_NO_ROMFS)) == 0, "problems 0x%x", pr);
    snprintf(a, sizeof a, "%s/main", code), snprintf(b, sizeof b, "%s/main", ex);
    CHECK(same_file(a, b));
    e.romfs_marker = "NoSuchFolder";
    pr = syshost_dump_check(g.root, &e, &r);
    CHECK(pr & SYSHOST_DUMP_NO_ROMFS);
    // a plug-in that serves no code files, and a moved game file: errors with the reason, exefs/ left alone
    write_src(&g, "game.xmp", EXAMPLE_PLUGIN, NULL);
    CHECKF(syshost_gamedata_exefs(g.root, NULL, why, sizeof why) == -1 && strstr(why, "no code files"), "%s", why);
    write_src(&g, "game.xmp", EXAMPLE_PLUGIN, "fingerprint = 1:2\n");
    CHECKF(syshost_gamedata_exefs(g.root, NULL, why, sizeof why) == -1 && strstr(why, "changed since setup"), "%s", why);
    CHECK(stat(b, &st) == 0);
}


// ---- setup with a game FILE (nsp-import, owner 12-03 I): a plug-in beside the data folder reads it; the update
// beside it is paired; the variant the port plays is written to <data dir>/gamefile/gamedata.src, exefs/ follows;
// a missing keys file, an unknown version and no plug-in each give their page; copy-as-folders = the same files
static bool file_has(const char *path, const char *needle) {
    char b[8192] = "";
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    return strstr(b, needle) != NULL;
}
static void read_bid(const char *main_path, uint8_t out[8]) {
    FILE *f = fopen(main_path, "rb");
    CHECK(f != NULL);
    CHECK(fseek(f, 0x40, SEEK_SET) == 0 && fread(out, 1, 8, f) == 8);
    fclose(f);
}
static void put_npdm(const char *dir) {   // a made-up main.npdm the dump check reads: META, ACI0 at 0x80, a title id
    uint8_t m[0x200] = {0};
    uint32_t aci = 0x80;
    uint64_t tid = 0x0100000000ABC000ull;
    memcpy(m, "META", 4), memcpy(m + 0x70, &aci, 4), memcpy(m + 0x80, "ACI0", 4), memcpy(m + 0x90, &tid, 8);
    char p[1300];
    snprintf(p, sizeof p, "%s/main.npdm", dir);
    FILE *f = fopen(p, "wb");
    CHECK(f != NULL && fwrite(m, 1, sizeof m, f) == sizeof m);
    if (f) fclose(f);
}
static void t_setup_gamefile(void) {
    Game g;
    make_game(&g, "sgf", true);
    char data[1200], roms[1200], game[1300], upd[1300], code[1400], cmd[6000], why[600], a[1500], b[1500];
    snprintf(data, sizeof data, "%s/sgf-data", th_tmpdir());
    snprintf(roms, sizeof roms, "%s/sgf-roms", th_tmpdir());
    snprintf(game, sizeof game, "%s/My Game [v0].nsp", roms);
    snprintf(upd, sizeof upd, "%s/updates/My Game.upd.nsp", roms);
    snprintf(cmd, sizeof cmd, "rm -rf '%s' '%s' && mkdir -p '%s/plugins' '%s/updates' && cp '%s' '%s/plugins/' && cp '%s' '%s' && cp '%s' '%s'",
             data, roms, data, roms, EXAMPLE_PLUGIN, data, g.xmp, game, g.image, upd);
    CHECK(system(cmd) == 0);
    snprintf(code, sizeof code, "%s.code", game);
    put_nso(code, 21), put_npdm(code), put(code, "sdk", 5000, 23, 0);
    snprintf(code, sizeof code, "%s.code", upd);
    put_nso(code, 31), put_npdm(code), put(code, "sdk", 6000, 33, 0);
    uint8_t bids[2][8];
    snprintf(a, sizeof a, "%s.code/main", game), read_bid(a, bids[0]);
    snprintf(a, sizeof a, "%s.code/main", upd), read_bid(a, bids[1]);
    CHECK(memcmp(bids[0], bids[1], 8) != 0);
    static const char *const names[] = {"1.0.0", "1.4.0"};
    SyshostSetupPort p;
    memset(&p, 0, sizeof p);
    p.size = sizeof p, p.game = "Test Game", p.data_dir = data, p.version_names = names + 1;
    p.expect = (SyshostDumpExpect){.size = sizeof p.expect, .n_build_ids = 1, .build_ids = (const uint8_t(*)[8])bids[1],
                                   .title_id = "0100000000ABC000", .romfs_marker = "Stage"};
    char src[1300], gf[1300];
    snprintf(gf, sizeof gf, "%s/gamefile", data);
    snprintf(src, sizeof src, "%s/gamedata.src", gf);
    // the scan's look: nothing written
    SuValid v;
    su_pkg_peek(&p, game, &v);
    struct stat st;
    CHECKF(v.problem == 0 && !memcmp(v.rep.build_id, bids[1], 8) && stat(gf, &st) != 0, "peek: problem %u", v.problem);
    // picked: the update the port plays, paired from updates/
    su_validate(&p, game, &v);
    CHECKF(v.problem == 0, "problem %u (%s / %s)", v.problem, v.detail, v.hint);
    CHECKF(!strcmp(v.root, gf) && !strcmp(v.file, game), "root %s file %s", v.root, v.file);
    CHECK(file_has(src, "source = plugin:example") && file_has(src, "base = ") && file_has(src, "update = ") &&
          file_has(src, "My Game.upd.nsp.code") && file_has(src, "[options]"));
    snprintf(a, sizeof a, "%s.code/main", upd), snprintf(b, sizeof b, "%s/exefs/main", gf);
    CHECK(same_file(a, b));
    CHECK(!memcmp(v.rep.build_id, bids[1], 8));
    // the port plays the game alone: no update line, the game's code
    p.expect.build_ids = (const uint8_t(*)[8])bids[0], p.version_names = names;
    su_validate(&p, game, &v);
    CHECKF(v.problem == 0, "base: problem %u (%s)", v.problem, v.hint);
    CHECK(!file_has(src, "update = ") && file_has(src, "[v0].nsp.code"));
    snprintf(a, sizeof a, "%s.code/main", game);
    CHECK(same_file(a, b));
    // a folder picked that holds the game file (no extracted folders): the same
    su_validate(&p, roms, &v);
    CHECKF(v.problem == 0 && !strcmp(v.file, game), "folder: problem %u file %s", v.problem, v.file);
    // a version the port does not play: the page names what was found and asks for the update file
    static const uint8_t other[1][8] = {{1, 2, 3, 4, 5, 6, 7, 8}};
    p.expect.build_ids = other;
    su_validate(&p, game, &v);
    CHECKF(v.problem == SYSHOST_SETUP_PR_WRONG_VERSION && !strcmp(v.detail, "2.0.0") && strstr(v.hint, "update file"),
           "wrong version: %u '%s' '%s'", v.problem, v.detail, v.hint);
    // the plug-in needs a file that is missing (keys): PR_KEYS with its label
    snprintf(a, sizeof a, "%s/need.nsp", roms);
    put_text(a, "NXGDNEED and more bytes after the magic");
    su_validate(&p, a, &v);
    CHECKF(v.problem == SYSHOST_SETUP_PR_KEYS && strstr(v.detail, "made-up test file") && strstr(v.hint, "not found"),
           "keys: %u '%s' '%s'", v.problem, v.detail, v.hint);
    // the browser lists the game files (and folders first)
    SuEntry *e;
    int err, n = su_list_dir(roms, 0, &e, &err), files = 0, dirs = 0;
    for (int i = 0; i < n; i++) files += e[i].file && e[i].game, dirs += !e[i].file;
    CHECKF(n == 4 && dirs == 2 && files == 2 && !e[0].file, "list: %d entries, %d files", n, files);
    free(e);
    // copy as folders: the RomFS through the plug-in into romfs/, gamedata.src set aside; the folder serves the game
    p.expect.build_ids = (const uint8_t(*)[8])bids[0];
    su_validate(&p, game, &v);
    CHECK(su_pkg_is_file_install(gf));
    CHECKF(su_pkg_copy(gf, NULL, NULL, NULL, why, sizeof why) == 0, "%s", why);
    CHECK(!su_pkg_is_file_install(gf));
    snprintf(a, sizeof a, "%s/romfs/Stage/c.szs", gf), snprintf(b, sizeof b, "%s/Stage/c.szs", g.folder);
    CHECK(same_file(a, b));
    Game cg = g;
    snprintf(cg.root, sizeof cg.root, "%s", gf);
    char note[300];
    SyshostRomfs *r = open_root(&cg, note, sizeof note, why, sizeof why);
    CHECKF(r && !is_source(r) && img_hash(r) == g.hash, "%s", why);
    if (r) syshost_romfs_close(r);
    // a plug-in is installed but reads no such file (damaged, compressed, another kind): a plain reason, never "install it"
    snprintf(a, sizeof a, "%s/other.nsp", roms);
    put_text(a, "not a file any plug-in here reads");
    su_validate(&p, a, &v);
    CHECKF(v.problem == SYSHOST_SETUP_PR_PACKAGED && strstr(v.hint, "No game-file plug-in here reads it"), "unread file: %u '%s'",
           v.problem, v.hint);
    // no plug-in installed: a package-looking file gets the old page (extract it first)
    snprintf(cmd, sizeof cmd, "rm -rf '%s/plugins' '%s'", data, gf);
    CHECK(system(cmd) == 0);
    su_validate(&p, game, &v);
    CHECKF(v.problem == SYSHOST_SETUP_PR_PACKAGED && !v.hint[0], "no plug-in: %u", v.problem);
    CHECK(stat(gf, &st) != 0);
}

static const th_case cases[] = {
    TH_CASE(t_plugin_plain, "CONTRACTS 4.15 M3: a plain image through the example plug-in = the folder"),
    TH_CASE(t_plugin_index, "CONTRACTS 4.15 M3: index built, loaded, rebuilt when stale or damaged, off by option"),
    TH_CASE(t_plugin_refused, "CONTRACTS 4.15 M3 / design s12 test 3: broken plug-ins refused, folder fallback"),
    TH_CASE(t_index_store, "CONTRACTS 4.15 M3: the index store's key, format, hash and whole-file replace"),
    TH_CASE(t_plugin_exefs, "design s6 / M4: code files to exefs/ from the plug-in, RomFS marker through the source"),
    TH_CASE(t_setup_gamefile, "nsp-import 12-03: setup with a game file through a plug-in (pick, pair, variant, keys, copy)"),
    TH_CASE(t_plugin_threads, "design s12 test 4: 8 threads through a plug-in source and the block cache"),
};
TH_MAIN(cases)
