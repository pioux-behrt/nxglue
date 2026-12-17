// sys-host: the data root and shipped resources (include/syshost_paths.h). The rule is the one 14 ports carried in
// runtime/paths.c (the ports' copies as the reference), with the port's values in SyshostPathsConfig.
// SPDX-License-Identifier: MIT
#define _DEFAULT_SOURCE 1   // (lstat, realpath)
#include "syshost_paths.h"
#include "syshost_plat.h"
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define SEP "\\"
#define mkdir_(p) _mkdir(p)
#else
#define SEP "/"
#define mkdir_(p) mkdir(p, 0755)
#endif
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define HP_MAX_FILES 32
static struct {
    char root[1024], start[1024], exe_dir[1024], marker[64];
    const char *files[HP_MAX_FILES + 1];
    char file_buf[HP_MAX_FILES][96];
    uint32_t source;
} g_hp;

static const char *const k_default_files[] = {"exefs", "romfs", ".gamebuild", ".extract", "extract.log", "xci_secure",
                                              "nso_raw", "update_pfs", ".DS_Store", NULL};

static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static int exists(const char *p) { struct stat st; return stat(p, &st) == 0; }
#ifdef _WIN32
static int is_link(const char *p) { DWORD a = GetFileAttributesA(p); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT); }
static int resolve(const char *p, char *out, size_t n) { return _fullpath(out, p, n) != NULL; }
#define path_eq(a, b) (_stricmp(a, b) == 0)
#else
static int is_link(const char *p) { struct stat st; return lstat(p, &st) == 0 && S_ISLNK(st.st_mode); }
static int resolve(const char *p, char *out, size_t n) {
    char buf[PATH_MAX];
    if (!realpath(p, buf)) return 0;
    return (size_t)snprintf(out, n, "%s", buf) < n;
}
#define path_eq(a, b) (strcmp(a, b) == 0)
#endif
static int is_dir_in(const char *dir, const char *rel) {
    char p[1100];
    snprintf(p, sizeof p, "%s" SEP "%s", dir, rel);
    return is_dir(p);
}
static void mkdirs(const char *path) {
    char p[1024];
    snprintf(p, sizeof p, "%s", path);
    for (char *c = p + 1; *c; c++)
        if (*c == '/' || *c == '\\') { char s = *c; *c = 0; mkdir_(p); *c = s; }
    mkdir_(p);
}
static int writable(const char *dir) {
    char t[1100];
    snprintf(t, sizeof t, "%s" SEP ".write_test", dir);
    FILE *f = fopen(t, "wb");
    if (!f) return 0;
    fclose(f);
    remove(t);
    return 1;
}
static const char *src_name(uint32_t s) {
    static const char *const n[] = {"?", "env", "profile", "dev: starting folder", "dev: next to the program", "default",
                                    "portable: next to the program"};
    return s < 7 ? n[s] : "?";
}
#if !defined(_WIN32) && !defined(__APPLE__)
// rule 4 on Linux: the portable folder. An AppImage (the runtime sets APPIMAGE and APPDIR, and this program runs from
// inside APPDIR: a child that only inherited them doesn't count) keeps it next to the AppImage file, since its own
// folder is the read-only mount; else the executable's folder (the tarball's tree), or with F_PORTABLE_SUBDIR its
// <data_dir_name> subfolder (an app package: one executable, many ports).
static int portable_dir(const char *name, uint32_t flags, char *out, size_t n) {
    const char *ai = getenv("APPIMAGE"), *ad = getenv("APPDIR");
    size_t al = ad ? strlen(ad) : 0;
    if (ai && *ai == '/' && al && !strncmp(g_hp.exe_dir, ad, al) && (g_hp.exe_dir[al] == '/' || !g_hp.exe_dir[al])) {
        const char *s = strrchr(ai, '/');
        return (size_t)snprintf(out, n, "%.*s/%s", (int)(s - ai), ai, name) < n;
    }
    if (flags & SYSHOST_PATHS_F_PORTABLE_SUBDIR) return g_hp.exe_dir[0] && (size_t)snprintf(out, n, "%s/%s", g_hp.exe_dir, name) < n;
    return g_hp.exe_dir[0] && (size_t)snprintf(out, n, "%s", g_hp.exe_dir) < n;
}
// portable mode: the driver shader caches go into the data root too (a player's own values stay). Mesa's is relative
// (the working directory is the root) so the value, which is part of gfx-host's driver-env cache key, doesn't change
// when the folder moves; with F_NO_CHDIR it has to be absolute.
static void driver_cache_env(uint32_t flags) {
    char d[1100];
    snprintf(d, sizeof d, "%s/cache/driver", g_hp.root);
    const char *m = getenv("MESA_SHADER_CACHE_DIR"), *g = getenv("__GL_SHADER_DISK_CACHE_PATH");
    if (!m || !*m || !g || !*g) mkdirs(d);
    if (!m || !*m) setenv("MESA_SHADER_CACHE_DIR", (flags & SYSHOST_PATHS_F_NO_CHDIR) ? d : "cache/driver", 1);
    if (!g || !*g) setenv("__GL_SHADER_DISK_CACHE_PATH", d, 1);
    fprintf(stderr, "[paths] driver caches: MESA_SHADER_CACHE_DIR=%s __GL_SHADER_DISK_CACHE_PATH=%s%s\n",
            getenv("MESA_SHADER_CACHE_DIR"), getenv("__GL_SHADER_DISK_CACHE_PATH"), (m && *m) || (g && *g) ? " (player's kept)" : "");
}
#endif

int syshost_paths_init(const SyshostPathsConfig *c, char *why, size_t n) {
    if (why && n) why[0] = 0;
    if (!c || c->size < sizeof(SyshostPathsConfig) || !c->env_prefix || !*c->env_prefix || !c->data_dir_name || !*c->data_dir_name)
        return SYSHOST_PATHS_E_INVALID;
    memset(&g_hp, 0, sizeof g_hp);
    snprintf(g_hp.marker, sizeof g_hp.marker, "%s", c->dev_marker && *c->dev_marker ? c->dev_marker : "extracted");
    const char *const *gf = c->game_files ? c->game_files : k_default_files;
    uint32_t nf = 0;
    for (; gf[nf] && nf < HP_MAX_FILES; nf++) snprintf(g_hp.file_buf[nf], sizeof g_hp.file_buf[nf], "%s", gf[nf]), g_hp.files[nf] = g_hp.file_buf[nf];
    g_hp.files[nf] = NULL;
    if (!getcwd(g_hp.start, sizeof g_hp.start)) g_hp.start[0] = 0;
    if (syshost_plat_exe_path(g_hp.exe_dir, sizeof g_hp.exe_dir)) {
        char *s = strrchr(g_hp.exe_dir, '/'), *b = strrchr(g_hp.exe_dir, '\\');
        if (b > s) s = b;
        if (s) *s = 0;
    } else g_hp.exe_dir[0] = 0;
    const char *app = c->app_name && *c->app_name ? c->app_name : c->data_dir_name;
    char env[96], root[1024];
    snprintf(env, sizeof env, "NXGLUE_DATA_ROOT");   // (a launcher setting: one name for every port, S2L F1)
    const char *e = getenv(env);
    if (e && *e) snprintf(root, sizeof root, "%s", e), g_hp.source = SYSHOST_PATHS_SRC_ENV;
    else if (c->root && *c->root) snprintf(root, sizeof root, "%s", c->root), g_hp.source = SYSHOST_PATHS_SRC_PROFILE;
    else if (is_dir(g_hp.marker)) snprintf(root, sizeof root, "%s", g_hp.start), g_hp.source = SYSHOST_PATHS_SRC_DEV_START;
    else if (g_hp.exe_dir[0] && (snprintf(root, sizeof root, ".." SEP "%s", g_hp.marker), is_dir_in(g_hp.exe_dir, root)))
        snprintf(root, sizeof root, "%s" SEP "..", g_hp.exe_dir), g_hp.source = SYSHOST_PATHS_SRC_DEV_EXE;
    else {
        g_hp.source = SYSHOST_PATHS_SRC_DEFAULT;
#ifdef _WIN32
        snprintf(root, sizeof root, "%s", g_hp.exe_dir);
#elif defined(__APPLE__)
        const char *home = getenv("HOME");
        snprintf(root, sizeof root, "%s/Library/Application Support/%s", home && *home ? home : "/tmp",
                 c->bundle_id && *c->bundle_id ? c->bundle_id : c->data_dir_name);
#else
        const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
        if (xdg && *xdg == '/') snprintf(root, sizeof root, "%s/%s", xdg, c->data_dir_name);
        else snprintf(root, sizeof root, "%s/.local/share/%s", home && *home ? home : "/tmp", c->data_dir_name);
        snprintf(env, sizeof env, "NXGLUE_DATA_XDG");
        const char *ox = getenv(env);
        const int want_xdg = (c->flags & SYSHOST_PATHS_F_XDG) || (ox && *ox && strcmp(ox, "0"));
        char port[1024];
        if (want_xdg) fprintf(stderr, "[paths] XDG data folder asked for (%s)\n", (c->flags & SYSHOST_PATHS_F_XDG) ? "profile" : env);
        else if (is_dir(root)) fprintf(stderr, "[paths] %s exists (an earlier install): kept\n", root);
        else if (portable_dir(c->data_dir_name, c->flags, port, sizeof port)) {
            mkdirs(port);
            if (is_dir(port) && writable(port)) snprintf(root, sizeof root, "%s", port), g_hp.source = SYSHOST_PATHS_SRC_PORTABLE;
            else fprintf(stderr, "[paths] %s can't be written: the XDG data folder instead\n", port);
        }
#endif
    }
    mkdirs(root);
    char abs[1024];
    int ok = is_dir(root) && writable(root) && resolve(root, abs, sizeof abs);
    if (ok && !(c->flags & SYSHOST_PATHS_F_NO_CHDIR)) ok = chdir(abs) == 0;
    if (!ok) {
        if (why && n) {
#ifdef _WIN32
            snprintf(why, n, "%s can't write to its folder:\n%s\n\nIt keeps game files, saves and caches next to the program. "
                     "Move its folder somewhere you can write to (e.g. Documents or Desktop, not Program Files) and start it again.", app, root);
#else
            snprintf(why, n, "%s can't write to its data folder:\n%s", app, root);
#endif
        }
        g_hp.source = 0;
        return SYSHOST_PATHS_E_ROOT;
    }
    snprintf(g_hp.root, sizeof g_hp.root, "%s", abs);
    fprintf(stderr, "[paths] data: %s (%s)\n", g_hp.root, src_name(g_hp.source));
#if !defined(_WIN32) && !defined(__APPLE__)
    if (g_hp.source == SYSHOST_PATHS_SRC_PORTABLE) driver_cache_env(c->flags);
#endif
    return SYSHOST_PATHS_OK;
}

const char *syshost_paths_data_root(void) { return g_hp.root; }
uint32_t syshost_paths_source(void) { return g_hp.source; }
int syshost_paths_dev_mode(void) { return g_hp.source == SYSHOST_PATHS_SRC_DEV_START || g_hp.source == SYSHOST_PATHS_SRC_DEV_EXE; }
const char *syshost_paths_exe_dir(void) { return g_hp.exe_dir; }

int syshost_paths_resource(const char *name, const char *dev_rel, char *out, size_t n) {
    char c[4][1100] = {{0}};
    if (name && g_hp.exe_dir[0]) {
        snprintf(c[0], sizeof c[0], "%s" SEP "%s", g_hp.exe_dir, name);
        snprintf(c[1], sizeof c[1], "%s" SEP ".." SEP "Resources" SEP "%s", g_hp.exe_dir, name);   // .app/Contents/Resources
    }
    if (dev_rel) {
        if (g_hp.start[0]) snprintf(c[2], sizeof c[2], "%s" SEP "%s", g_hp.start, dev_rel);
        if (g_hp.exe_dir[0]) snprintf(c[3], sizeof c[3], "%s" SEP ".." SEP "%s", g_hp.exe_dir, dev_rel);   // build/<port> -> the tree
    }
    for (int i = 0; i < 4; i++)
        if (c[i][0] && exists(c[i])) return out && (size_t)snprintf(out, n, "%s", c[i]) < n;   // (as is: a venv python stays a link)
    return 0;
}

// game_dir must be <data root>/<marker>, a real folder (a dev worktree's linked folder is refused)
static int game_dir_ok(const char *game_dir) {
    char want[1100], got[1100];
    snprintf(want, sizeof want, "%s" SEP "%s", g_hp.root, g_hp.marker);
    if (!g_hp.root[0] || !game_dir || is_link(game_dir) || !resolve(game_dir, got, sizeof got)) return 0;
    return path_eq(want, got);
}
static int known_file(const char *name) {
    for (int i = 0; g_hp.files[i]; i++) if (!strcmp(name, g_hp.files[i])) return 1;
    return 0;
}

int syshost_paths_remove_game_file(const char *game_dir, const char *name) {
    if (!name || !known_file(name) || !game_dir_ok(game_dir)) {
        fprintf(stderr, "[paths] refusing to delete %s/%s (not app-created game files in the data root)\n", game_dir ? game_dir : "?", name ? name : "?");
        return 0;
    }
    char p[1100];
    snprintf(p, sizeof p, "%s" SEP "%s", game_dir, name);
    if (!exists(p) && !is_link(p)) return 1;
    if (is_link(p)) { fprintf(stderr, "[paths] refusing to delete %s (a link)\n", p); return 0; }
    return is_dir(p) ? syshost_plat_remove_tree(p) : remove(p) == 0;   // (remove_tree doesn't follow links inside)
}

int syshost_paths_remove_game_files(const char *game_dir) {
    if (!game_dir_ok(game_dir)) {
        fprintf(stderr, "[paths] refusing to delete game files in %s (not <data root>/%s)\n", game_dir ? game_dir : "?", g_hp.marker);
        return 0;
    }
    int ok = 1;
    for (int i = 0; g_hp.files[i]; i++) ok &= syshost_paths_remove_game_file(game_dir, g_hp.files[i]);
    rmdir(game_dir);   // only if empty: anything else in there stays
    return ok;
}

static uint64_t tree_size(const char *p) {
    struct stat st;
    if (is_link(p) || stat(p, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) return (uint64_t)st.st_size;
    uint64_t n = 0;
    DIR *d = opendir(p);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char c[2048];
            snprintf(c, sizeof c, "%s" SEP "%s", p, e->d_name);
            n += tree_size(c);
        }
        closedir(d);
    }
    return n;
}
uint64_t syshost_paths_game_files_size(const char *game_dir) {
    uint64_t n = 0;
    char p[1100];
    for (int i = 0; game_dir && g_hp.files[i]; i++) {
        snprintf(p, sizeof p, "%s" SEP "%s", game_dir, g_hp.files[i]);
        n += tree_size(p);
    }
    return n;
}
