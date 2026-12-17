// tests/unit/t_sysdata.c: system data archives (include/syshost_sysdata.h): the generated empty RomFS parses as a
// RomFS with a root folder and no files, a dumped archive in the folder always wins, the list and the setting.
// Synthetic files only: no console data.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_sysdata.h"
#include "syshost.h"
void syshost__profile_test_reload(void);   // (src/front/internal.h: read the port profile again)
const char *syshost__profile_get(const char *x);   // (src/front/internal.h: [hos] X of the port profile, raw)
#include "../../src/front/nxglue_debug.h"

#include <stdlib.h>
#include <sys/stat.h>

#define MII 0x0100000000000802ull
#define NOT_LISTED 0x0100000000000806ull

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

// A RomFS reader as a game's: header, the table bounds, the root entry by its hash bucket, its children.
static void parse_empty(const uint8_t *img, uint64_t size) {
    CHECK(size >= 0x50);
    uint64_t h[10];
    for (int i = 0; i < 10; i++) h[i] = rd64(img + 8 * i);
    EXPECT_EQ(h[0], 0x50);
    for (int t = 0; t < 4; t++) {  // dir hash, dir entries, file hash, file entries: inside the image, 4-aligned
        EXPECT(h[1 + 2 * t] >= 0x50);
        EXPECT(h[1 + 2 * t] + h[2 + 2 * t] <= size);
        EXPECT_EQ(h[1 + 2 * t] & 3, 0);
    }
    EXPECT(h[9] <= size);  // data offset
    // dir hash: every bucket is 0xFFFFFFFF or a valid entry offset; the root (offset 0) is reachable
    int root_seen = 0;
    for (uint64_t b = 0; b < h[2]; b += 4) {
        uint32_t e = rd32(img + h[1] + b);
        if (e == 0xFFFFFFFFu) continue;
        CHECK(e + 0x18 <= h[4]);
        if (e == 0) root_seen = 1;
    }
    EXPECT(root_seen);
    CHECK(h[4] >= 0x18);
    const uint8_t *root = img + h[3];
    EXPECT_EQ(rd32(root + 0), 0);             // parent: itself
    EXPECT_EQ(rd32(root + 4), 0xFFFFFFFFu);   // sibling
    EXPECT_EQ(rd32(root + 8), 0xFFFFFFFFu);   // child dir: none
    EXPECT_EQ(rd32(root + 12), 0xFFFFFFFFu);  // child file: none -> 0 files
    EXPECT_EQ(rd32(root + 20), 0);            // name length 0
    EXPECT_EQ(h[4], 0x18);                    // one dir entry: the root
    EXPECT_EQ(h[8], 0);                       // file table empty
    for (uint64_t b = 0; b < h[6]; b += 4) EXPECT_EQ(rd32(img + h[5] + b), 0xFFFFFFFFu);
}

static void t_empty_romfs_parses(void) {
    uint8_t img[SYSHOST_SYSDATA_EMPTY_SIZE + 16];
    memset(img, 0xAB, sizeof img);
    EXPECT_EQ(syshost_sysdata_empty_romfs(NULL, 0), SYSHOST_SYSDATA_EMPTY_SIZE);
    EXPECT_EQ(syshost_sysdata_empty_romfs(img, 16), SYSHOST_SYSDATA_EMPTY_SIZE);
    EXPECT_EQ(img[0], 0xAB);  // too small: untouched
    CHECK_EQ(syshost_sysdata_empty_romfs(img, sizeof img), SYSHOST_SYSDATA_EMPTY_SIZE);
    EXPECT_EQ(img[SYSHOST_SYSDATA_EMPTY_SIZE], 0xAB);  // nothing past its end
    parse_empty(img, SYSHOST_SYSDATA_EMPTY_SIZE);
}

static int logs;
static char last_log[1300];
static void logcb(void *u, const char *line) { (void)u; logs++; snprintf(last_log, sizeof last_log, "%s", line); }

static SyshostSysdata *open_id(const char *dir, uint64_t id, int32_t stand_in, char *why, size_t n) {
    SyshostSysdataOpen o = {.size = sizeof o, .stand_in = stand_in, .data_id = id, .dir = dir, .log = logcb};
    return syshost_sysdata_open(&o, why, n);
}

static void t_standin_when_missing(void) {
    char why[256];
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin", NULL);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", "0100000000000802");
    logs = 0;
    SyshostSysdata *s = open_id(th_tmpdir(), MII, -1, why, sizeof why);
    CHECKF(s != NULL, "no stand-in: %s", why);
    EXPECT_EQ(syshost_sysdata_kind(s), SYSHOST_SYSDATA_KIND_STANDIN);
    CHECK_EQ(syshost_sysdata_size(s), SYSHOST_SYSDATA_EMPTY_SIZE);
    EXPECT_EQ(logs, 1);
    EXPECT_STR(last_log, "sysarchive 0100000000000802: stand-in (empty)");
    uint8_t img[SYSHOST_SYSDATA_EMPTY_SIZE], ref[SYSHOST_SYSDATA_EMPTY_SIZE];
    EXPECT_EQ(syshost_sysdata_read(s, img, sizeof img, 0), sizeof img);
    syshost_sysdata_empty_romfs(ref, sizeof ref);
    EXPECT(!memcmp(img, ref, sizeof img));
    parse_empty(img, sizeof img);
    // reads past the end are short, at the end 0 (pread)
    EXPECT_EQ(syshost_sysdata_read(s, img, 64, SYSHOST_SYSDATA_EMPTY_SIZE - 16), 16);
    EXPECT_EQ(syshost_sysdata_read(s, img, 64, SYSHOST_SYSDATA_EMPTY_SIZE), 0);
    syshost_sysdata_close(s);
    // no file was written
    char p[512];
    snprintf(p, sizeof p, "%s/0100000000000802.romfs", th_tmpdir());
    struct stat sb;
    EXPECT(stat(p, &sb) != 0);
}

static void put(const char *path, const char *bytes) {
    FILE *f = fopen(path, "wb");
    CHECKF(f != NULL, "can't write %s", path);
    fputs(bytes, f);
    fclose(f);
}

static void t_dump_wins(void) {
    char p[512], why[256], b[64] = {0};
    snprintf(p, sizeof p, "%s/0100000000000802.romfs", th_tmpdir());
    put(p, "DUMPED-ARCHIVE-BYTES");  // not a RomFS: the bytes are served as they are
    logs = 0;
    for (int32_t mode = -1; mode <= 1; mode++) {
        SyshostSysdata *s = open_id(th_tmpdir(), MII, mode, why, sizeof why);
        CHECKF(s != NULL, "%s", why);
        EXPECT_EQ(syshost_sysdata_kind(s), SYSHOST_SYSDATA_KIND_DUMP);
        EXPECT_EQ(syshost_sysdata_size(s), 20);
        EXPECT_EQ(syshost_sysdata_read(s, b, sizeof b, 0), 20);
        EXPECT_STR(b, "DUMPED-ARCHIVE-BYTES");
        EXPECT_EQ(syshost_sysdata_read(s, b, 4, 7), 4);
        EXPECT(!memcmp(b, "ARCH", 4));
        syshost_sysdata_close(s);
    }
    EXPECT_EQ(logs, 3);
    EXPECT(strstr(last_log, "sysarchive 0100000000000802: dump ") == last_log);
    EXPECT(strstr(last_log, "(0 KB)") != NULL);
    // an id not on the list is served from its dump too (today's behaviour)
    snprintf(p, sizeof p, "%s/0100000000000806.romfs", th_tmpdir());
    put(p, "X");
    SyshostSysdata *s = open_id(th_tmpdir(), NOT_LISTED, -1, why, sizeof why);
    CHECK(s != NULL);
    EXPECT_EQ(syshost_sysdata_kind(s), SYSHOST_SYSDATA_KIND_DUMP);
    syshost_sysdata_close(s);
}

static void t_dump_upper_case_name(void) {
    char p[512], why[256];
    snprintf(p, sizeof p, "%s/010000000000080A.romfs", th_tmpdir());
    put(p, "UP");
    SyshostSysdata *s = open_id(th_tmpdir(), 0x010000000000080Aull, 0, why, sizeof why);
    CHECKF(s != NULL, "%s", why);
    EXPECT_EQ(syshost_sysdata_kind(s), SYSHOST_SYSDATA_KIND_DUMP);
    EXPECT_EQ(syshost_sysdata_size(s), 2);
    syshost_sysdata_close(s);
}

static void t_not_listed_unchanged(void) {
    char why[256];
    logs = 0;
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", "0x0100000000000801, 0100000000000802");
    EXPECT(syshost_sysdata_standin_listed(MII));
    EXPECT(!syshost_sysdata_standin_listed(NOT_LISTED));
    EXPECT(!syshost_sysdata_standin_listed(0));
    EXPECT(open_id(th_tmpdir(), NOT_LISTED, 1, why, sizeof why) == NULL);
    EXPECT(strstr(why, "no stand-in") != NULL);
    EXPECT_EQ(logs, 0);
}

static void t_setting_off(void) {
    char why[256];
    logs = 0;
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", "0100000000000802");
    EXPECT(open_id(th_tmpdir(), MII, 0, why, sizeof why) == NULL);  // the port says off
    EXPECT(strstr(why, "stand-in off") != NULL);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin", "0");   // -sysdata_standin
    EXPECT(open_id(th_tmpdir(), MII, -1, why, sizeof why) == NULL);
    SyshostSysdata *s = open_id(th_tmpdir(), MII, 1, why, sizeof why);  // the port's own value wins
    EXPECT(s != NULL);
    syshost_sysdata_close(s);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin", NULL);
    // a library constant (S2L F1c): a port alias spelling is not read
    setenv("PORTX_SYSDATA_STANDIN", "0", 1);
    SyshostSysdataOpen o = {.size = sizeof o, .stand_in = -1, .data_id = MII, .dir = th_tmpdir(), .prefix = "PORTX"};
    s = syshost_sysdata_open(&o, why, sizeof why);
    EXPECT(s != NULL);
    syshost_sysdata_close(s);
    unsetenv("PORTX_SYSDATA_STANDIN");
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", NULL);
    EXPECT_EQ(logs, 1);  // only the port-value open (an open without a log callback gives none; failed opens never log)
}

// The list is empty by default: no id gets the stand-in until the port's profile lists it.
static void t_list_empty_by_default(void) {
    char why[256];
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", NULL);
    setenv("NXGLUE_PROFILE", "none", 1);
    syshost__profile_test_reload();
    EXPECT(!syshost_sysdata_standin_listed(MII));
    EXPECT(open_id(th_tmpdir(), MII, 1, why, sizeof why) == NULL);
    EXPECT(strstr(why, "no stand-in") != NULL);
    unsetenv("NXGLUE_PROFILE");
}

// A library constant (S2L F1c): the profile key sysdata_standin_ids and its prefix alias are not read;
// the developer list alone lists ids.
static void t_profile_value(void) {
    char why[256], path[512];
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", NULL);
    snprintf(path, sizeof path, "%s/nxglue.profile", th_tmpdir());
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    fputs("# test profile\n[port]\nprefix = PROFX\n[hos]\nsysdata_standin_ids = 0100000000000802  # MiiModel\n", f);
    fclose(f);
    setenv("NXGLUE_PROFILE", path, 1);
    syshost__profile_test_reload();
    EXPECT(!syshost_sysdata_standin_listed(MII));
    EXPECT(open_id(th_tmpdir(), MII, -1, why, sizeof why) == NULL);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", "0100000000000802");
    EXPECT(syshost_sysdata_standin_listed(MII));
    EXPECT(!syshost_sysdata_standin_listed(NOT_LISTED));
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", NULL);
    unsetenv("NXGLUE_PROFILE");
    syshost__profile_test_reload();
    remove(path);
}

// the probe of t_profile_use: the profile file's [hos] sysdata_standin_ids line, read as a raw profile value
static int prof_has(void) { const char *v = syshost__profile_get("sysdata_standin_ids"); return v && strstr(v, "0100000000000802"); }
// syshost_profile_use (SYSHOST_ABI 14): the embedder names the profile file before the first lookup; the same file
// again is fine, another one after the read is SYSHOST_E_LOCKED; NXGLUE_PROFILE still wins.
static void t_profile_use(void) {
    char path[512], other[512];
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", NULL);
    unsetenv("NXGLUE_PROFILE");
    snprintf(path, sizeof path, "%s/unit-a.profile", th_tmpdir());
    snprintf(other, sizeof other, "%s/unit-b.profile", th_tmpdir());
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    fputs("[hos]\nsysdata_standin_ids = 0100000000000802\n", f);
    fclose(f);
    syshost__profile_test_reload();
    EXPECT_EQ(syshost_profile_use(path), SYSHOST_OK);
    EXPECT(prof_has());
    EXPECT_EQ(syshost_profile_use(path), SYSHOST_OK);              // the same file again
    EXPECT_EQ(syshost_profile_use(other), SYSHOST_E_LOCKED);       // too late for another one
    EXPECT(prof_has());                   // ... and nothing changed
    setenv("NXGLUE_PROFILE", "none", 1);                           // the launcher's choice wins
    syshost__profile_test_reload();
    EXPECT_EQ(syshost_profile_use(path), SYSHOST_OK);
    EXPECT(!prof_has());
    unsetenv("NXGLUE_PROFILE");
    syshost__profile_test_reload();
    EXPECT_EQ(syshost_profile_use("none"), SYSHOST_OK);            // "none": no profile
    EXPECT(!prof_has());
    syshost__profile_test_reload();
    EXPECT_EQ(syshost_profile_use(NULL), SYSHOST_OK);              // back to the default
    remove(path);
}

static void t_errors(void) {
    char why[64];
    EXPECT(syshost_sysdata_open(NULL, why, sizeof why) == NULL);
    SyshostSysdataOpen o = {.size = 8, .data_id = MII};
    EXPECT(syshost_sysdata_open(&o, why, sizeof why) == NULL);
    EXPECT_EQ(syshost_sysdata_kind(NULL), 0);
    EXPECT_EQ(syshost_sysdata_size(NULL), 0);
    EXPECT(syshost_sysdata_read(NULL, why, 1, 0) < 0);
    syshost_sysdata_close(NULL);
    char d[64];
    syshost_sysdata_describe(NULL, d, sizeof d);
    EXPECT_STR(d, "sysarchive: none");
    // a folder named like the archive is not a dump: no stand-in either (the player's dump is broken, say so)
    char p[512];
    snprintf(p, sizeof p, "%s/0100000000000802.romfs", th_tmpdir());
    mkdir(p, 0755);
    char w[600];
    EXPECT(open_id(th_tmpdir(), MII, 1, w, sizeof w) == NULL);
    EXPECT(strstr(w, "not a file") != NULL);
}

static const th_case cases[] = {
    TH_CASE(t_empty_romfs_parses, "syshost_sysdata.h: the empty RomFS: root folder, 0 files"),
    TH_CASE(t_standin_when_missing, "syshost_sysdata.h: listed id, no dump: stand-in, one log line, no file"),
    TH_CASE(t_dump_wins, "syshost_sysdata.h: a dumped archive always wins"),
    TH_CASE(t_dump_upper_case_name, "syshost_sysdata.h: dump file name in upper-case hex"),
    TH_CASE(t_not_listed_unchanged, "syshost_sysdata.h: id not on the list: today's behaviour"),
    TH_CASE(t_setting_off, "syshost_sysdata.h: NXGLUE_DEBUG_TEST=sysdata_standin, port value, no alias"),
    TH_CASE(t_list_empty_by_default, "syshost_sysdata.h: the stand-in list is empty by default"),
    TH_CASE(t_profile_value, "syshost_sysdata.h: the list from the port profile ([hos], [port] prefix), env wins"),
    TH_CASE(t_profile_use, "syshost_profile_use: the embedder's file, the same again, too late, env wins, none"),
    TH_CASE(t_errors, "syshost_sysdata.h: errors"),
};
TH_MAIN(cases)
