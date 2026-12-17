// tests/unit/t_paths.c: the data root rule and the game-file guards (include/syshost_paths.h; H8 11-22)
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_paths.h"
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_tmp[512];
static void tmp_root(void) {
    if (g_tmp[0]) return;
    snprintf(g_tmp, sizeof g_tmp, "/tmp/t_paths.XXXXXX");
    const char *t = getenv("TMPDIR");
    if (t && *t) snprintf(g_tmp, sizeof g_tmp, "%s/t_paths.XXXXXX", t);
    CHECK(mkdtemp(g_tmp) != NULL);
}
static void mk(const char *fmt, const char *a) { char p[1024]; snprintf(p, sizeof p, fmt, g_tmp, a); CHECK(mkdir(p, 0755) == 0 || access(p, F_OK) == 0); }
static void touch(const char *rel) { char p[1024]; snprintf(p, sizeof p, "%s/%s", g_tmp, rel); FILE *f = fopen(p, "wb"); CHECK(f != NULL); fputs("x", f); fclose(f); }
static SyshostPathsConfig cfg(void) {
    return (SyshostPathsConfig){.size = sizeof(SyshostPathsConfig), .flags = SYSHOST_PATHS_F_NO_CHDIR, .env_prefix = "TPATHS",
                                .app_name = "tpaths-recomp", .data_dir_name = "tpaths-recomp", .bundle_id = "io.example.tpaths"};
}

static void t_invalid(void) {
    SyshostPathsConfig c = cfg();
    CHECK(syshost_paths_init(NULL, NULL, 0) == SYSHOST_PATHS_E_INVALID);
    c.size = 8;
    CHECK(syshost_paths_init(&c, NULL, 0) == SYSHOST_PATHS_E_INVALID);
    c = cfg(), c.env_prefix = NULL;
    CHECK(syshost_paths_init(&c, NULL, 0) == SYSHOST_PATHS_E_INVALID);
}

// 1 env > 2 profile > 3 dev (starting folder) > 4 default (XDG)
static void t_order(void) {
    tmp_root();
    char start[1024], p[1100];
    CHECK(getcwd(start, sizeof start) != NULL);
    SyshostPathsConfig c = cfg();
    mk("%s/%s", "env"), mk("%s/%s", "prof"), mk("%s/%s", "dev"), mk("%s/dev/%s", "extracted"), mk("%s/%s", "plain");
    snprintf(p, sizeof p, "%s/env", g_tmp);
    setenv("NXGLUE_DATA_ROOT", p, 1);
    char prof[1100];
    snprintf(prof, sizeof prof, "%s/prof", g_tmp);
    c.root = prof;
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_ENV);
    CHECK_STR(syshost_paths_data_root(), p);
    unsetenv("NXGLUE_DATA_ROOT");
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_PROFILE && !syshost_paths_dev_mode());
    CHECK_STR(syshost_paths_data_root(), prof);
    c.root = NULL;
    snprintf(p, sizeof p, "%s/dev", g_tmp);
    CHECK(chdir(p) == 0);
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_DEV_START && syshost_paths_dev_mode());
    CHECK_STR(syshost_paths_data_root(), p);
    snprintf(p, sizeof p, "%s/plain", g_tmp);
    CHECK(chdir(p) == 0);
    char xdg[1100], want[1200];
    snprintf(xdg, sizeof xdg, "%s/xdg", g_tmp);
    setenv("XDG_DATA_HOME", xdg, 1);
    setenv("NXGLUE_DATA_XDG", "1", 1);   // (Linux: XDG is opt-in since row 30; t_portable has the portable default)
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_DEFAULT && !syshost_paths_dev_mode());
    unsetenv("NXGLUE_DATA_XDG");          // (xdg/tpaths-recomp exists now: kept as an earlier install's)
    snprintf(want, sizeof want, "%s/tpaths-recomp", xdg);
    CHECK_STR(syshost_paths_data_root(), want);   // (made: xdg/ did not exist)
    struct stat st;
    CHECK(stat(want, &st) == 0 && S_ISDIR(st.st_mode));
    c.flags = 0;   // the working directory becomes the root
    CHECK(syshost_paths_init(&c, NULL, 0) == 0);
    char cwd[1100];
    CHECK(getcwd(cwd, sizeof cwd) && !strcmp(cwd, want));
    c.dev_marker = "gamefiles";   // another marker: the starting folder has it now
    mk("%s/xdg/tpaths-recomp/%s", "gamefiles");
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_DEV_START);
    unsetenv("XDG_DATA_HOME");
    CHECK(chdir(start) == 0);
}

#if !defined(_WIN32) && !defined(__APPLE__)
// Linux rule 4 (row 30): portable next to the AppImage file / the executable; XDG when asked for or already there;
// the driver caches follow a portable root unless the player set them
static void t_portable(void) {
    tmp_root();
    char start[1024], p[1100], want[1200], exe[1100];
    CHECK(getcwd(start, sizeof start) != NULL);
    mk("%s/%s", "plain2");
    snprintf(p, sizeof p, "%s/plain2", g_tmp);
    CHECK(chdir(p) == 0);
    snprintf(p, sizeof p, "%s/xdg2", g_tmp);
    setenv("XDG_DATA_HOME", p, 1);
    unsetenv("MESA_SHADER_CACHE_DIR"), unsetenv("__GL_SHADER_DISK_CACHE_PATH"), unsetenv("NXGLUE_DATA_XDG");
    SyshostPathsConfig c = cfg();
    char envroot[1100];
    snprintf(envroot, sizeof envroot, "%s/plain2", g_tmp);
    setenv("NXGLUE_DATA_ROOT", envroot, 1);
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_ENV);   // (fills the executable's folder)
    unsetenv("NXGLUE_DATA_ROOT");
    snprintf(exe, sizeof exe, "%s", syshost_paths_exe_dir());
    CHECK(exe[0] == '/');
    unsetenv("MESA_SHADER_CACHE_DIR"), unsetenv("__GL_SHADER_DISK_CACHE_PATH");
    // an AppImage: next to the file, in <data_dir_name>; the driver caches there (absolute: F_NO_CHDIR)
    setenv("APPDIR", exe, 1);
    snprintf(p, sizeof p, "%s/Tpaths-x86_64.AppImage", g_tmp);
    setenv("APPIMAGE", p, 1);
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_PORTABLE && !syshost_paths_dev_mode());
    snprintf(want, sizeof want, "%s/tpaths-recomp", g_tmp);
    CHECK_STR(syshost_paths_data_root(), want);
    snprintf(want, sizeof want, "%s/tpaths-recomp/cache/driver", g_tmp);
    CHECK_STR(getenv("MESA_SHADER_CACHE_DIR"), want);
    CHECK_STR(getenv("__GL_SHADER_DISK_CACHE_PATH"), want);
    struct stat st;
    CHECK(stat(want, &st) == 0 && S_ISDIR(st.st_mode));
    // the working directory is the root: Mesa's value is relative (the cache key stays when the folder moves)
    unsetenv("MESA_SHADER_CACHE_DIR"), setenv("__GL_SHADER_DISK_CACHE_PATH", "/players/own", 1);
    c.flags = 0;
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_PORTABLE);
    CHECK_STR(getenv("MESA_SHADER_CACHE_DIR"), "cache/driver");
    CHECK_STR(getenv("__GL_SHADER_DISK_CACHE_PATH"), "/players/own");   // (the player's value stays)
    c.flags = SYSHOST_PATHS_F_NO_CHDIR;
    CHECK(chdir(start) == 0);
    // APPIMAGE inherited by a program outside APPDIR: not an AppImage; the executable's folder
    setenv("APPDIR", "/no/such/mount", 1);
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_PORTABLE);
    CHECK_STR(syshost_paths_data_root(), exe);
    // F_PORTABLE_SUBDIR (an app package's unit): <exe folder>/<data_dir_name>, not the exe folder itself
    c.flags |= SYSHOST_PATHS_F_PORTABLE_SUBDIR;
    unsetenv("MESA_SHADER_CACHE_DIR"), unsetenv("__GL_SHADER_DISK_CACHE_PATH");
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_PORTABLE);
    snprintf(want, sizeof want, "%s/tpaths-recomp", exe);
    CHECK_STR(syshost_paths_data_root(), want);
    snprintf(p, sizeof p, "%s/cache/driver", want), rmdir(p);
    snprintf(p, sizeof p, "%s/cache", want), rmdir(p);
    rmdir(want);
    c.flags &= ~SYSHOST_PATHS_F_PORTABLE_SUBDIR;
    unsetenv("MESA_SHADER_CACHE_DIR"), unsetenv("__GL_SHADER_DISK_CACHE_PATH");
    unsetenv("APPDIR"), unsetenv("APPIMAGE");
    // XDG: asked for by env or profile flag, or the XDG folder exists already (an earlier install's)
    snprintf(want, sizeof want, "%s/xdg2/tpaths-recomp", g_tmp);
    setenv("NXGLUE_DATA_XDG", "1", 1);
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_DEFAULT);
    CHECK_STR(syshost_paths_data_root(), want);
    setenv("NXGLUE_DATA_XDG", "0", 1);   // (0: not asked; the folder exists now, so it is kept)
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_DEFAULT);
    CHECK(rmdir(want) == 0);
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_PORTABLE);
    c.flags |= SYSHOST_PATHS_F_XDG;
    CHECK(syshost_paths_init(&c, NULL, 0) == 0 && syshost_paths_source() == SYSHOST_PATHS_SRC_DEFAULT);
    unsetenv("NXGLUE_DATA_XDG"), unsetenv("XDG_DATA_HOME"), unsetenv("MESA_SHADER_CACHE_DIR"), unsetenv("__GL_SHADER_DISK_CACHE_PATH");
}
#endif

// a data root that cannot be made: E_ROOT with the player's text, nothing recorded
static void t_unwritable(void) {
    tmp_root();
    touch("afile");
    char p[1100], why[600];
    snprintf(p, sizeof p, "%s/afile/below", g_tmp);
    setenv("NXGLUE_DATA_ROOT", p, 1);
    SyshostPathsConfig c = cfg();
    CHECK(syshost_paths_init(&c, why, sizeof why) == SYSHOST_PATHS_E_ROOT);
    CHECK(strstr(why, "tpaths-recomp can't write to its data folder") && strstr(why, p));
    CHECK(syshost_paths_source() == 0 && !syshost_paths_data_root()[0]);
    unsetenv("NXGLUE_DATA_ROOT");
}

// only <root>/<marker> itself, only listed names, never a link
static void t_remove_guards(void) {
    tmp_root();
    mk("%s/%s", "gd"), mk("%s/gd/%s", "extracted"), mk("%s/gd/extracted/%s", "exefs"), mk("%s/gd/extracted/%s", "keep");
    touch("gd/extracted/exefs/main"), touch("gd/extracted/game.so"), touch("gd/extracted/save.dat");
    char root[1100], ex[1200], p[1300];
    snprintf(root, sizeof root, "%s/gd", g_tmp);
    setenv("NXGLUE_DATA_ROOT", root, 1);
    static const char *const files[] = {"exefs", "romfs", "game.so", NULL};
    SyshostPathsConfig c = cfg();
    c.game_files = files;
    CHECK(syshost_paths_init(&c, NULL, 0) == 0);
    unsetenv("NXGLUE_DATA_ROOT");
    snprintf(ex, sizeof ex, "%s/extracted", root);
    CHECK(syshost_paths_game_files_size(ex) == 2);   // exefs/main + game.so, one byte each
    CHECK(!syshost_paths_remove_game_file(ex, "save.dat"));   // not a game file
    CHECK(!syshost_paths_remove_game_file(root, "exefs"));    // not <root>/extracted
    snprintf(p, sizeof p, "%s/linked", g_tmp);
    CHECK(symlink(ex, p) == 0);
    CHECK(!syshost_paths_remove_game_file(p, "exefs"));       // a linked game folder
    CHECK(syshost_paths_remove_game_files(ex));
    snprintf(p, sizeof p, "%s/exefs", ex);
    CHECK(access(p, F_OK) != 0);
    snprintf(p, sizeof p, "%s/save.dat", ex);
    CHECK(access(p, F_OK) == 0);   // anything else stays (and so does the folder)
}

static void t_resource(void) {
    tmp_root();
    char start[1024], out[1200];
    CHECK(getcwd(start, sizeof start) != NULL);
    mk("%s/%s", "src"), mk("%s/src/%s", "tools");
    touch("src/tools/helper");
    char p[1100];
    snprintf(p, sizeof p, "%s/src", g_tmp);
    CHECK(chdir(p) == 0);
    setenv("NXGLUE_DATA_ROOT", p, 1);
    SyshostPathsConfig c = cfg();
    CHECK(syshost_paths_init(&c, NULL, 0) == 0);
    unsetenv("NXGLUE_DATA_ROOT");
    CHECK(syshost_paths_resource("no-such-file", "tools/helper", out, sizeof out) && strstr(out, "/src/tools/helper"));
    CHECK(!syshost_paths_resource("no-such-file", NULL, out, sizeof out));
    CHECK(!syshost_paths_resource(NULL, "tools/helper", out, 4));   // too small
    CHECK(chdir(start) == 0);
}

static const th_case cases[] = {
    TH_CASE(t_invalid, "paths: bad config"),
    TH_CASE(t_order, "paths: env > profile > dev > default"),
#if !defined(_WIN32) && !defined(__APPLE__)
    TH_CASE(t_portable, "paths: Linux portable default, XDG opt-in, driver caches"),
#endif
    TH_CASE(t_unwritable, "paths: unwritable root"),
    TH_CASE(t_remove_guards, "paths: game-file delete guards"),
    TH_CASE(t_resource, "paths: shipped resources"),
};
TH_MAIN(cases)
