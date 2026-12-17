// tests/unit/t_savebak.c: rolling save backups (include/syshost_savebak.h) on synthetic save trees. No game files.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_savebak.h"

#include <dirent.h>

static time_t g_clock = 1000000000;
static time_t fake_now(void) { return g_clock; }

static void put(const char *dir, const char *rel, size_t n, int seed) {
    char p[600];
    snprintf(p, sizeof p, "%s/%s", dir, rel);
    for (char *c = p + 1; *c; c++) if (*c == '/') { *c = 0; mkdir(p, 0755); *c = '/'; }
    FILE *f = fopen(p, "wb");
    CHECK(f != NULL);
    for (size_t i = 0; i < n; i++) fputc((int)((i * 7 + (size_t)seed) & 0xff), f);
    fclose(f);
    // distinct mtimes so a rewrite within one second still changes the signature
    struct timespec ts[2] = {{g_clock, 0}, {g_clock + seed, 0}};
    CHECK(utimensat(AT_FDCWD, p, ts, 0) == 0);
}
static int count_dir(const char *dir) {
    int n = 0;
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n++;
    closedir(d);
    return n;
}
static int read_first(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    int c = fgetc(f);
    fclose(f);
    return c;
}
static SyshostSaveBak *open_bak(const char *root, int keep, uint64_t cap, uint64_t synclim, uint32_t flags) {
    static char save[512];
    snprintf(save, sizeof save, "%s/save_1", root);
    SyshostSaveBakConfig c = {.size = sizeof c, .flags = flags, .save_dir = save, .keep = keep, .min_interval_s = 100,
                              .cap_bytes = cap, .sync_limit_bytes = synclim, .now = fake_now};
    SyshostSaveBak *b = syshost_savebak_open(&c);
    CHECK(b != NULL);
    return b;
}
static const char *sub(const char *r, const char *n) {
    static char b[4][600];
    static int k;
    char *p = b[k++ & 3];
    snprintf(p, 600, "%s/%s", r, n);
    mkdir(p, 0755);
    return p;
}
static void mk_save(const char *root, int seed) {
    char d[512];
    snprintf(d, sizeof d, "%s/save_1", root);
    mkdir(d, 0755);
    put(d, "savedata/slot0.bin", 3000, seed);
    put(d, "savedata/meta/index.bin", 200, seed + 1);
}

static void t_commit_makes_sibling_copy(void) {
    const char *r = th_tmpdir();
    mk_save(r, 1);
    SyshostSaveBak *b = open_bak(r, 3, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_BOOT) == SYSHOST_SAVEBAK_MADE);
    char names[4][SYSHOST_SAVEBAK_NAME_MAX];
    CHECK(syshost_savebak_list(b, names, 4) == 1);
    CHECK(strcmp(names[0], "20010909-014640") == 0);   // UTC stamp of the fake clock
    char p[700], q[700];
    snprintf(p, sizeof p, "%s/save_1.backups/%s/savedata/slot0.bin", r, names[0]);
    snprintf(q, sizeof q, "%s/save_1/savedata/slot0.bin", r);
    CHECK(read_first(p) == read_first(q));
    struct stat a, c;   // sub folders and file times are kept
    snprintf(p, sizeof p, "%s/save_1.backups/%s/savedata/meta/index.bin", r, names[0]);
    snprintf(q, sizeof q, "%s/save_1/savedata/meta/index.bin", r);
    CHECK(stat(p, &a) == 0 && stat(q, &c) == 0 && a.st_size == c.st_size && a.st_mtime == c.st_mtime);
    syshost_savebak_close(b);
}
static void t_rotation_keeps_n_newest(void) {
    const char *r = th_tmpdir();
    mk_save(r, 1);
    SyshostSaveBak *b = open_bak(r, 3, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    for (int i = 0; i < 6; i++) {
        g_clock += 200;
        char d[512];
        snprintf(d, sizeof d, "%s/save_1", r);
        put(d, "savedata/slot0.bin", 3000, 10 + i);
        CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_COMMIT) == SYSHOST_SAVEBAK_MADE);
    }
    char names[8][SYSHOST_SAVEBAK_NAME_MAX];
    CHECK(syshost_savebak_list(b, names, 8) == 3);
    CHECK(strcmp(names[0], names[1]) > 0 && strcmp(names[1], names[2]) > 0);   // newest first
    char p[700];
    snprintf(p, sizeof p, "%s/save_1.backups/%s/savedata/slot0.bin", r, names[0]);
    CHECK(read_first(p) == (int)((0 * 7 + 15) & 0xff));   // the last write (seed 15)
    SyshostSaveBakStats st;
    syshost_savebak_stats(b, &st);
    CHECK(st.made == 6 && st.pruned == 3);
    syshost_savebak_close(b);
}
static void t_throttle_and_unchanged(void) {
    const char *r = th_tmpdir();
    mk_save(r, 1);
    SyshostSaveBak *b = open_bak(r, 3, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_BOOT) == SYSHOST_SAVEBAK_MADE);
    char d[512];
    snprintf(d, sizeof d, "%s/save_1", r);
    put(d, "savedata/slot0.bin", 3000, 20);
    g_clock += 10;   // inside min_interval_s (100): a commit is throttled, a player request is not
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_COMMIT) == SYSHOST_SAVEBAK_SKIPPED);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_NOW) == SYSHOST_SAVEBAK_MADE);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_NOW) == SYSHOST_SAVEBAK_SKIPPED);   // nothing changed
    g_clock += 500;
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_COMMIT) == SYSHOST_SAVEBAK_SKIPPED);   // still unchanged
    syshost_savebak_close(b);
    // a new boot: the newest copy equals the folder, so the boot snapshot is skipped (no duplicate every launch)
    g_clock += 1000;
    b = open_bak(r, 3, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_BOOT) == SYSHOST_SAVEBAK_SKIPPED);
    syshost_savebak_close(b);
}
static void t_off_and_empty(void) {
    const char *r = th_tmpdir();
    mk_save(r, 1);
    SyshostSaveBak *b = open_bak(r, 0, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);   // keep 0 = off
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_NOW) == SYSHOST_SAVEBAK_SKIPPED);
    char p[600];
    snprintf(p, sizeof p, "%s/save_1.backups", r);
    CHECK(count_dir(p) == -1);   // nothing created
    syshost_savebak_close(b);
    const char *r2 = sub(r, "two");
    char d[600];
    snprintf(d, sizeof d, "%s/save_1", r2);
    mkdir(d, 0755);   // an empty save folder
    b = open_bak(r2, 3, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_BOOT) == SYSHOST_SAVEBAK_SKIPPED);
    syshost_savebak_close(b);
}
static void t_keep_clamped_and_env(void) {
    const char *r = th_tmpdir();
    mk_save(r, 1);
    SyshostSaveBak *b = open_bak(r, 99, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    CHECK(syshost_savebak_keep(b) == 10);
    syshost_savebak_close(b);
    setenv("NXGLUE_SAVE_BACKUPS", "5", 1);
    b = open_bak(r, -1, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    CHECK(syshost_savebak_keep(b) == 5);
    syshost_savebak_close(b);
    unsetenv("NXGLUE_SAVE_BACKUPS");
    b = open_bak(r, -1, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    CHECK(syshost_savebak_keep(b) == 3);
    syshost_savebak_close(b);
}
static void t_crash_mid_copy_leftover_removed(void) {
    const char *r = th_tmpdir();
    mk_save(r, 1);
    char bd[600], p[700];
    snprintf(bd, sizeof bd, "%s/save_1.backups", r);
    mkdir(bd, 0755);
    snprintf(p, sizeof p, "%s/.tmp-20010909-014640", bd);   // what a killed copy leaves
    mkdir(p, 0755);
    put(p, "savedata/slot0.bin", 100, 1);
    SyshostSaveBak *b = open_bak(r, 3, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    CHECK(count_dir(bd) == 0);   // removed at open, and never listed as a copy
    char names[4][SYSHOST_SAVEBAK_NAME_MAX];
    CHECK(syshost_savebak_list(b, names, 4) == 0);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_BOOT) == SYSHOST_SAVEBAK_MADE);
    CHECK(syshost_savebak_list(b, names, 4) == 1);
    syshost_savebak_close(b);
}
static void t_failed_copy_leaves_nothing(void) {
    const char *r = th_tmpdir();
    mk_save(r, 1);
    char d[600];
    snprintf(d, sizeof d, "%s/save_1/savedata/slot0.bin", r);
    CHECK(chmod(d, 0) == 0);   // unreadable file: the copy fails half way
    if (geteuid() == 0) TH_SKIP("root reads anything");
    SyshostSaveBak *b = open_bak(r, 3, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_BOOT) == SYSHOST_SAVEBAK_FAILED);
    char bd[600];
    snprintf(bd, sizeof bd, "%s/save_1.backups", r);
    CHECK(count_dir(bd) == 0);   // no temp folder, no half copy
    SyshostSaveBakStats st;
    syshost_savebak_stats(b, &st);
    CHECK(st.failed == 1 && st.made == 0);
    syshost_savebak_close(b);
}
static void t_cap_rotates_and_refuses(void) {
    const char *r = th_tmpdir();
    mk_save(r, 1);   // ~3200 bytes
    SyshostSaveBak *b = open_bak(r, 10, 7000, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);   // cap holds two copies
    char d[600];
    snprintf(d, sizeof d, "%s/save_1", r);
    for (int i = 0; i < 5; i++) {
        g_clock += 200;
        put(d, "savedata/slot0.bin", 3000, 30 + i);
        CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_COMMIT) == SYSHOST_SAVEBAK_MADE);
    }
    char names[12][SYSHOST_SAVEBAK_NAME_MAX];
    CHECK(syshost_savebak_list(b, names, 12) == 2);   // 5 made, the cap kept the newest two
    syshost_savebak_close(b);
    // a folder bigger than the whole cap is refused, not copied
    const char *r2 = sub(r, "two");
    mk_save(r2, 1);
    b = open_bak(r2, 3, 1000, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_NOW) == SYSHOST_SAVEBAK_FAILED);
    CHECK(syshost_savebak_list(b, names, 12) == 0);
    syshost_savebak_close(b);
}
static void t_same_second_gets_suffix(void) {
    const char *r = th_tmpdir();
    mk_save(r, 1);
    SyshostSaveBak *b = open_bak(r, 5, 0, 0, SYSHOST_SAVEBAK_F_SYNC_ONLY);
    char d[600];
    snprintf(d, sizeof d, "%s/save_1", r);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_NOW) == SYSHOST_SAVEBAK_MADE);
    put(d, "savedata/slot0.bin", 3000, 40);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_NOW) == SYSHOST_SAVEBAK_MADE);   // same fake second
    char names[4][SYSHOST_SAVEBAK_NAME_MAX];
    CHECK(syshost_savebak_list(b, names, 4) == 2);
    CHECK(strstr(names[0], "-2") != NULL);   // sorts after the first
    syshost_savebak_close(b);
}
static void t_big_folder_uses_worker(void) {
    const char *r = th_tmpdir();
    mk_save(r, 1);
    SyshostSaveBak *b = open_bak(r, 3, 0, 1000, 0);   // sync limit 1000 bytes: this 3.2 KB folder goes to the worker
    int rc = syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_BOOT);
    CHECK(rc == SYSHOST_SAVEBAK_ASYNC);
    syshost_savebak_wait(b);
    char names[4][SYSHOST_SAVEBAK_NAME_MAX];
    CHECK(syshost_savebak_list(b, names, 4) == 1);
    SyshostSaveBakStats st;
    syshost_savebak_stats(b, &st);
    CHECK(st.made == 1 && st.torn == 0);
    // a second one is possible after the first finished and the folder changed
    char d[600];
    snprintf(d, sizeof d, "%s/save_1", r);
    g_clock += 200;
    put(d, "savedata/slot0.bin", 3000, 50);
    CHECK(syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_COMMIT) == SYSHOST_SAVEBAK_ASYNC);
    syshost_savebak_close(b);   // close waits
    b = open_bak(r, 3, 0, 1000, 0);
    CHECK(syshost_savebak_list(b, names, 4) == 2);
    syshost_savebak_close(b);
}
static void t_hitch_commit_small_save(void) {
    const char *r = th_tmpdir();
    char d[600];
    snprintf(d, sizeof d, "%s/save_1", r);
    mkdir(d, 0755);
    put(d, "savedata/slot0.bin", 200000, 1);   // a realistic 200 KB save
    put(d, "savedata/slot1.bin", 200000, 2);
    SyshostSaveBak *b = open_bak(r, 3, 0, 0, 0);
    // The claim: a normal commit has no hitch, i.e. it stays on the sync path (no worker, no fsync stall), so EVERY call is
    // fast. A loaded box adds random preemption spikes (seen 3.5-9.7 ms worst-of-20 with 16 busy loops) but never makes every
    // call slow, so the check uses the MEDIAN call time over 60 commits, not the worst. A real regression (an inline slow
    // path) shifts the whole distribution and the median with it. (The worst call is printed for the log.)
    enum { N = 60 };
    uint32_t us[N], worst = 0;
    for (int i = 0; i < N; i++) {
        g_clock += 200;
        put(d, "savedata/slot0.bin", 200000, 60 + i);
        syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_COMMIT);
        SyshostSaveBakStats st;
        syshost_savebak_stats(b, &st);
        us[i] = st.last_us;
        if (st.last_us > worst) worst = st.last_us;
    }
    for (int i = 1; i < N; i++) {   // insertion sort
        uint32_t v = us[i];
        int j = i - 1;
        for (; j >= 0 && us[j] > v; j--) us[j + 1] = us[j];
        us[j + 1] = v;
    }
    fprintf(stderr, "hitch: median commit call %u us, worst %u us (400 KB folder, sync path)\n", us[N / 2], worst);
    CHECK(us[N / 2] < 2000);
    syshost_savebak_close(b);
}
static void t_setting_reader(void) {
    unsetenv("NXGLUE_SAVE_BACKUPS");
    CHECK(syshost_savebak_keep_setting(NULL) == 3);
    setenv("NXGLUE_SAVE_BACKUPS", "0", 1);
    CHECK(syshost_savebak_keep_setting(NULL) == 0);
    setenv("NXGLUE_SAVE_BACKUPS", "25", 1);
    CHECK(syshost_savebak_keep_setting(NULL) == 10);
    setenv("NXGLUE_SAVE_BACKUPS", "x", 1);
    CHECK(syshost_savebak_keep_setting(NULL) == 3);
    setenv("NXGLUE_SAVE_BACKUPS", "-4", 1);
    CHECK(syshost_savebak_keep_setting(NULL) == 0);
}
static void t_bad_config(void) {
    SyshostSaveBakConfig c = {.size = sizeof c};
    CHECK(syshost_savebak_open(&c) == NULL);   // no save_dir
    CHECK(syshost_savebak_open(NULL) == NULL);
    c.size = 4;
    c.save_dir = "x";
    CHECK(syshost_savebak_open(&c) == NULL);
    CHECK(syshost_savebak_snapshot(NULL, SYSHOST_SAVEBAK_NOW) == SYSHOST_SAVEBAK_FAILED);
}

static const th_case cases[] = {
    TH_CASE(t_commit_makes_sibling_copy, "savebak"), TH_CASE(t_rotation_keeps_n_newest, "savebak"),
    TH_CASE(t_throttle_and_unchanged, "savebak"),    TH_CASE(t_off_and_empty, "savebak"),
    TH_CASE(t_keep_clamped_and_env, "savebak"),      TH_CASE(t_crash_mid_copy_leftover_removed, "savebak"),
    TH_CASE(t_failed_copy_leaves_nothing, "savebak"), TH_CASE(t_cap_rotates_and_refuses, "savebak"),
    TH_CASE(t_same_second_gets_suffix, "savebak"),   TH_CASE(t_big_folder_uses_worker, "savebak"),
    TH_CASE(t_hitch_commit_small_save, "savebak"),   TH_CASE(t_bad_config, "savebak"), TH_CASE(t_setting_reader, "savebak"),
};
TH_MAIN(cases)
