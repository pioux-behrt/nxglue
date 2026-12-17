// tests/unit/t_dump.c: the dump check (include/syshost_dump.h) on synthetic folders: no game files, headers made here.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_dump.h"

#include <sys/stat.h>

static const uint8_t BID_A[8] = {0xa1, 0xb2, 0xc3, 0xd4, 0xe5, 0xf6, 0x07, 0x18};
static const uint8_t BID_B[8] = {1, 2, 3, 4, 5, 6, 7, 8};

static void put(const char *dir, const char *rel, const void *data, size_t n) {
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, rel);
    FILE *f = fopen(p, "wb");
    CHECK(f != NULL);
    if (n) CHECK(fwrite(data, 1, n, f) == n);
    fclose(f);
}
static void mk(const char *dir, const char *rel) {
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, rel);
    CHECK(mkdir(p, 0755) == 0);
}
static void nso(const char *dir, const uint8_t bid[8]) {
    uint8_t h[0x100] = {'N', 'S', 'O', '0'};
    memcpy(h + 0x40, bid, 8);
    put(dir, "exefs/main", h, sizeof h);
}
static void npdm(const char *dir, uint64_t title) {
    uint8_t m[0x100] = {'M', 'E', 'T', 'A'};
    m[0x70] = 0x80;   // ACI0 at 0x80
    memcpy(m + 0x80, "ACI0", 4);
    for (int i = 0; i < 8; i++) m[0x90 + i] = (uint8_t)(title >> (8 * i));
    put(dir, "exefs/main.npdm", m, sizeof m);
}
static void full(const char *d) {   // a complete dump: main (BID_A), npdm, sdk, romfs/StageData/x (5000 bytes)
    mk(d, "exefs");
    nso(d, BID_A);
    npdm(d, 0x0100ABCD00002000ull);
    put(d, "exefs/sdk", "x", 1);
    mk(d, "romfs");
    mk(d, "romfs/StageData");
    static uint8_t z[5000];
    put(d, "romfs/StageData/x", z, sizeof z);
}
static SyshostDumpExpect expect(void) {
    static const char *const parts[] = {"sdk", NULL};
    static const uint8_t ids[2][8] = {{0xa1, 0xb2, 0xc3, 0xd4, 0xe5, 0xf6, 0x07, 0x18}, {9, 9, 9, 9, 9, 9, 9, 9}};
    return (SyshostDumpExpect){.size = sizeof(SyshostDumpExpect), .title_id = "0100abcd00002000", .n_build_ids = 2,
                               .build_ids = ids, .exefs_parts = parts, .romfs_marker = "StageData", .romfs_floor = 4000,
                               .measure_dir = 1};
}
#define REPORT(r) SyshostDumpReport r = {.size = sizeof r}

static void t_missing_dir(void) {
    SyshostDumpExpect e = expect();
    REPORT(r);
    char p[512];
    snprintf(p, sizeof p, "%s/nothing", th_tmpdir());
    CHECK_EQ(syshost_dump_check(p, &e, &r), SYSHOST_DUMP_NO_DIR);
    CHECK_EQ(r.build_index, -1);
}
static void t_empty_dir(void) {
    SyshostDumpExpect e = expect();
    REPORT(r);
    CHECK_EQ(syshost_dump_check(th_tmpdir(), &e, &r), SYSHOST_DUMP_NO_EXEFS | SYSHOST_DUMP_NO_ROMFS);
}
static void t_complete(void) {
    full(th_tmpdir());
    SyshostDumpExpect e = expect();
    REPORT(r);
    CHECK_EQ(syshost_dump_check(th_tmpdir(), &e, &r), 0);
    CHECK_STR(r.title_id, "0100ABCD00002000");
    CHECK_EQ(r.build_index, 0);
    CHECK(!memcmp(r.build_id, BID_A, 8));
    CHECK_EQ(r.reserved_romfs_image, 0);
    CHECK_EQ(r.romfs_bytes, 5000);
    CHECK_STR(r.missing_part, "");
}
static void t_romfs_image_ignored(void) {  // with the folder a romfs.bin never counts; without it only an image stands in (until v0.4)
    full(th_tmpdir());
    static uint8_t z[4500];
    put(th_tmpdir(), "romfs.bin", z, sizeof z);
    SyshostDumpExpect e = expect();
    REPORT(r);
    CHECK_EQ(syshost_dump_check(th_tmpdir(), &e, &r), 0);
    CHECK_EQ(r.reserved_romfs_image, 0);
    CHECK_EQ(r.romfs_bytes, 5000);
    char a[1100], b[1100];
    snprintf(a, sizeof a, "%s/romfs", th_tmpdir()), snprintf(b, sizeof b, "%s/romfs-moved", th_tmpdir());
    CHECK(rename(a, b) == 0);
    CHECK(syshost_dump_check(th_tmpdir(), &e, &r) & SYSHOST_DUMP_NO_ROMFS);   // (zeros: not an image)
    z[0] = 0x50;   // an older version's romfs.bin (the 0x50 header): passes, syshost_romfs_open reads it (owner 12-05)
    put(th_tmpdir(), "romfs.bin", z, sizeof z);
    CHECK_EQ(syshost_dump_check(th_tmpdir(), &e, &r) & SYSHOST_DUMP_NO_ROMFS, 0);
    z[0] = 0;
}
static void t_partial
(void) {
    const char *d = th_tmpdir();
    mk(d, "exefs");
    nso(d, BID_A);           // (no npdm, no sdk)
    mk(d, "romfs");          // (no StageData: not a real romfs)
    SyshostDumpExpect e = expect();
    REPORT(r);
    CHECK_EQ(syshost_dump_check(d, &e, &r), SYSHOST_DUMP_EXEFS_PART | SYSHOST_DUMP_NO_ROMFS);
    CHECK_STR(r.missing_part, "main.npdm");
    npdm(d, 0x0100ABCD00002000ull);
    CHECK_EQ(syshost_dump_check(d, &e, &r), SYSHOST_DUMP_EXEFS_PART | SYSHOST_DUMP_NO_ROMFS);
    CHECK_STR(r.missing_part, "sdk");
    e.romfs_marker = NULL;   // (any romfs/ folder; an empty one is below the floor)
    CHECK_EQ(syshost_dump_check(d, &e, &r), SYSHOST_DUMP_EXEFS_PART | SYSHOST_DUMP_ROMFS_SMALL);
}
static void t_not_an_executable(void) {
    full(th_tmpdir());
    put(th_tmpdir(), "exefs/main", "ELF?", 4);
    SyshostDumpExpect e = expect();
    REPORT(r);
    CHECK_EQ(syshost_dump_check(th_tmpdir(), &e, &r), SYSHOST_DUMP_NO_MAIN);
}
static void t_title_and_version(void) {
    full(th_tmpdir());
    nso(th_tmpdir(), BID_B);
    SyshostDumpExpect e = expect();
    REPORT(r);
    CHECK_EQ(syshost_dump_check(th_tmpdir(), &e, &r), SYSHOST_DUMP_VERSION_BAD);   // (this title, another build)
    CHECK_EQ(r.build_index, -1);
    npdm(th_tmpdir(), 0x0100000000001000ull);
    CHECK_EQ(syshost_dump_check(th_tmpdir(), &e, &r), SYSHOST_DUMP_TITLE);          // (another game: no version bit)
    CHECK_STR(r.title_id, "0100000000001000");
    e.title_id = NULL, e.n_build_ids = 0;                                          // (anything goes)
    CHECK_EQ(syshost_dump_check(th_tmpdir(), &e, &r), 0);
    static const uint8_t two[1][8] = {{1, 2, 3, 4, 5, 6, 7, 8}};
    e.build_ids = two, e.n_build_ids = 1;
    CHECK_EQ(syshost_dump_check(th_tmpdir(), &e, &r), 0);
    CHECK_EQ(r.build_index, 0);
}
static void t_bad_args(void) {
    SyshostDumpExpect e = expect();
    REPORT(r);
    r.romfs_bytes = 77;
    CHECK_EQ(syshost_dump_check(NULL, &e, &r), SYSHOST_DUMP_NO_DIR);
    CHECK_EQ(syshost_dump_check(th_tmpdir(), NULL, &r), SYSHOST_DUMP_NO_DIR);
    e.size = 8;
    CHECK_EQ(syshost_dump_check(th_tmpdir(), &e, &r), SYSHOST_DUMP_NO_DIR);
    CHECK_EQ(r.romfs_bytes, 77);   // (untouched)
}
static void t_dir_bytes(void) {
    full(th_tmpdir());
    char p[512];
    snprintf(p, sizeof p, "%s/romfs", th_tmpdir());
    CHECK_EQ(syshost_dump_dir_bytes(p), 5000);
    snprintf(p, sizeof p, "%s/none", th_tmpdir());
    CHECK_EQ(syshost_dump_dir_bytes(p), 0);
}
// version 2: the tree copy (a port's setup page copying the player's folder in): files, sub folders, hidden names skipped,
// the progress ends at the total
static uint64_t g_done, g_total; static int g_calls;
static void on_progress(void *ctx, uint64_t done, uint64_t total) { (void)ctx; g_done = done, g_total = total, g_calls++; }
static void t_copy_tree(void) {
    full(th_tmpdir());
    char src[512], dst[512], p[600];
    snprintf(src, sizeof src, "%s/romfs", th_tmpdir());
    snprintf(p, sizeof p, "%s/.DS_Store", src);
    FILE *f = fopen(p, "wb"); CHECK(f != NULL); if (f) { fputs("x", f); fclose(f); }
    snprintf(dst, sizeof dst, "%s/copy", th_tmpdir());
    g_done = g_total = 0, g_calls = 0;
    CHECK_EQ(syshost_dump_copy_tree(src, dst, on_progress, NULL), 0);
    CHECK_EQ(syshost_dump_dir_bytes(dst), 5000);
    CHECK_EQ(g_total, 5000);        // (the hidden file is neither copied nor counted)
    CHECK_EQ(g_done, 5000);
    CHECK(g_calls > 0);
    snprintf(p, sizeof p, "%s/.DS_Store", dst);
    struct stat st;
    CHECK(stat(p, &st) != 0);
    CHECK_EQ(syshost_dump_copy_tree(src, dst, NULL, NULL), 0);   // (again over itself: replaced, not doubled)
    CHECK_EQ(syshost_dump_dir_bytes(dst), 5000);
    snprintf(p, sizeof p, "%s/none", th_tmpdir());
    CHECK_EQ(syshost_dump_copy_tree(p, dst, NULL, NULL), -1);
    CHECK_EQ(syshost_dump_copy_tree(NULL, dst, NULL, NULL), -1);
}
// the bits keep gfx-host's GFXHOST_SETUP_DUMP_* values (gfxhost_setup.h, CONTRACTS r39 §1.21)
static void t_bits_match_gfxhost(void) {
    CHECK_EQ(SYSHOST_DUMP_NO_DIR, 0x001); CHECK_EQ(SYSHOST_DUMP_NO_EXEFS, 0x002); CHECK_EQ(SYSHOST_DUMP_NO_MAIN, 0x004);
    CHECK_EQ(SYSHOST_DUMP_EXEFS_PART, 0x008); CHECK_EQ(SYSHOST_DUMP_NO_ROMFS, 0x010); CHECK_EQ(SYSHOST_DUMP_ROMFS_SMALL, 0x020);
    CHECK_EQ(SYSHOST_DUMP_TITLE, 0x040); CHECK_EQ(SYSHOST_DUMP_VERSION_BAD, 0x080);
}
static const th_case cases[] = {
    TH_CASE(t_missing_dir, "dump-check"), TH_CASE(t_empty_dir, "dump-check"), TH_CASE(t_complete, "dump-check"),
    TH_CASE(t_romfs_image_ignored, "dump-check"), TH_CASE(t_partial, "dump-check"), TH_CASE(t_not_an_executable, "dump-check"),
    TH_CASE(t_title_and_version, "dump-check"), TH_CASE(t_bad_args, "dump-check"), TH_CASE(t_dir_bytes, "dump-check"),
    TH_CASE(t_bits_match_gfxhost, "dump-check"), TH_CASE(t_copy_tree, "dump-check"),
};
TH_MAIN(cases)
