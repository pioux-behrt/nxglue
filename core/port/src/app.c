// core/port: the app's port units (ports-in-monorepo 9.1 / 9.2, CONTRACTS core/port 2.4). One app links one or more
// port units (the width header's NxglueUnit, listed in the link's unit section); main() (app_main.c) picks one per run:
// --port <code>, else the game folder's title id (exefs/main.npdm), else the only unit; the folder's main build id must be
// one of the unit's builds (U2). One port runs per process. In an app package the selected unit's data folder
// (<exe folder>/../share/nxglue/ports/<code>/: nxglue.profile, gamebuild.profile) is handed to the entry.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#include "port_int.h"
#include "nxglue.h"   // nxglue_version_string (--version)

// ---- the unit section (weak bounds on ELF: a link without units has none)
#ifdef __APPLE__
extern const NxglueUnit *const nxglue_app__start[] __asm__("section$start$__DATA$__nxglue_units");
extern const NxglueUnit *const nxglue_app__stop[] __asm__("section$end$__DATA$__nxglue_units");
#elif defined(__linux__)
extern const NxglueUnit *const __start_nxglue_units[] __attribute__((weak));
extern const NxglueUnit *const __stop_nxglue_units[] __attribute__((weak));
#define nxglue_app__start __start_nxglue_units
#define nxglue_app__stop __stop_nxglue_units
#else
__attribute__((section(".nxu$a"), used)) static const NxglueUnit *const nxglue_app__start[1];
__attribute__((section(".nxu$z"), used)) static const NxglueUnit *const nxglue_app__stop[1];
#endif

const NxglueUnit *const *nxglue_app_units(uint32_t *count) {
    const NxglueUnit *const *a = nxglue_app__start, *const *b = nxglue_app__stop;
    __asm__("" : "+r"(a), "+r"(b));   // separate objects: keep the compiler from reasoning about them
#if !defined(__APPLE__) && !defined(__linux__)
    a++;                              // (PE/COFF: skip the start marker; the linker may pad with zeros, skipped below)
#endif
    uint32_t n = a && b > a ? (uint32_t)(b - a) : 0;
    if (count) *count = n;
    return n ? a : NULL;
}

static bool unit_named(const NxglueUnit *u, const char *code) {
    if (u->code && !strcmp(u->code, code)) return true;
    const char *label = u->port ? u->port->names.exe_label : NULL;
    return label && !strcmp(label, code);
}

const NxglueUnit *nxglue_app_select(const NxglueUnit *const *units, uint32_t n, const char *code, uint64_t title_id,
                                    const NxglueUnit **other, const char **why) {
    const NxglueUnit *by_title = NULL, *u = NULL;
    const char *w = NULL;
    if (other) *other = NULL;
    for (uint32_t i = 0; title_id && i < n && !by_title; i++)
        if (units[i] && units[i]->port && units[i]->port->rt.title_id == title_id) by_title = units[i];
    if (code && *code) {
        for (uint32_t i = 0; i < n && !u; i++)
            if (units[i] && unit_named(units[i], code)) u = units[i];
        if (!u) w = "this app has no port of that code";
        else if (by_title && by_title != u) w = "the game folder holds another port's game", u = NULL;
    } else if (!n) {
        w = "this app holds no port";
    } else if (n == 1) {
        u = units[0];   // (one port: as a port executable always was; the boot check logs a title mismatch)
    } else if (by_title) {
        u = by_title;
    } else {
        w = title_id ? "no port of this app plays the game in that folder" : "this app holds more than one port: name one with --port <code>";
    }
    if (!u && other) *other = by_title;
    if (why) *why = w;
    return u;
}

uint64_t nxglue_app_npdm_title_id(const char *game_folder) {
    if (!game_folder || !*game_folder) return 0;
    char path[4200];
    snprintf(path, sizeof path, "%s/exefs/main.npdm", game_folder);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t meta[0x80], aci[0x18];
    uint64_t id = 0;
    uint32_t aci_off;
    if (fread(meta, 1, sizeof meta, f) == sizeof meta && !memcmp(meta, "META", 4)) {
        memcpy(&aci_off, meta + 0x70, 4);
        if (!fseek(f, (long)aci_off, SEEK_SET) && fread(aci, 1, sizeof aci, f) == sizeof aci && !memcmp(aci, "ACI0", 4))
            memcpy(&id, aci + 0x10, 8);
    }
    fclose(f);
    return id;
}

int nxglue_app_main_build_id(const char *game_folder, uint8_t out[8]) {
    if (!game_folder || !*game_folder) return -1;
    char path[4200];
    snprintf(path, sizeof path, "%s/exefs/main", game_folder);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t h[0x48];
    size_t n = fread(h, 1, sizeof h, f);
    fclose(f);
    if (n != sizeof h || memcmp(h, "NSO0", 4)) return -1;
    memcpy(out, h + 0x40, 8);
    return 0;
}

bool nxglue_app_build_known(const NxglueUnit *u, const uint8_t id[8]) {
    const NxgluePort *p = u ? u->port : NULL;
    if (!p || !p->rt.nbuilds || !p->rt.builds) return true;   // (a port without a build table: the entry decides)
    for (uint32_t i = 0; i < p->rt.nbuilds; i++)
        if (!memcmp(p->rt.builds[i].id, id, 8)) return true;
    return false;
}

static const char *unit_code(const NxglueUnit *u) {
    return u->code ? u->code : u->port && u->port->names.exe_label ? u->port->names.exe_label : "?";
}

// ---- the run's profile file and unit folder (the entry reads them: port.c profile_hand_in, the setup's gamebuild.profile)
static char g_profile_file[1024];
static bool g_profile_given;
static char g_unit_dir[1024];

int nxglue_port_profile_file(const char *path) {
    if (!path) { g_profile_given = false, g_profile_file[0] = 0; return 0; }
    if (strlen(path) >= sizeof g_profile_file) return -1;
    snprintf(g_profile_file, sizeof g_profile_file, "%s", path);
    g_profile_given = true;
    return 0;
}
const char *nxglue_port__profile_path(void) { return g_profile_given ? g_profile_file : NULL; }

int nxglue_port_unit_dir(const char *dir) {
    if (!dir || !*dir) { g_unit_dir[0] = 0; return 0; }
    if (strlen(dir) >= sizeof g_unit_dir) return -1;
    char prof[sizeof g_unit_dir + 32];
    snprintf(prof, sizeof prof, "%s/nxglue.profile", dir);
    struct stat st;
    if (stat(prof, &st) == 0 && nxglue_port_profile_file(prof) != 0) return -1;
    snprintf(g_unit_dir, sizeof g_unit_dir, "%s", dir);
    return 0;
}
const char *nxglue_port__unit_dir_path(void) { return g_unit_dir[0] ? g_unit_dir : NULL; }

int nxglue_app_unit_dir(const NxglueUnit *u, char *out, size_t n) {
    if (!u || !out || !n) return -1;
    out[0] = 0;
#ifdef __linux__
    char exe[4096];
    ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (k <= 0) return -1;
    exe[k] = 0;
    char *slash = strrchr(exe, '/');
    if (!slash) return -1;
    *slash = 0;
    int w = snprintf(out, n, "%s/../share/nxglue/ports/%s", exe, unit_code(u));
    struct stat st;
    if (w < 0 || (size_t)w >= n || stat(out, &st) != 0 || !S_ISDIR(st.st_mode)) { out[0] = 0; return -1; }
    return 0;
#else
    return -1;   // (Windows / macOS packages: v0.4.0)
#endif
}

// ---- the game list (U3): list mode state for the entry, and the re-exec of a chosen unit
static const char *g_list_library, *g_list_shots, *g_list_shot_add;
static char g_list_dir[1100];
static int g_window_flag = -1;   // the run's --fullscreen (1) / --windowed (0), passed on to the unit; -1 none
const char *nxglue_port__list_library(void) { return g_list_library; }
const char *nxglue_port__list_shots(void) { return g_list_shots; }
const char *nxglue_port__list_shot_add(void) { return g_list_shot_add; }

int nxglue_app__guest_windows(uint64_t *lo, uint64_t *hi, int cap, const NxgluePort **first) {
    uint32_t n;
    const NxglueUnit *const *u = nxglue_app_units(&n);
    int k = 0;
    *first = NULL;
    // (insertion by start keeps the windows sorted; each new window is merged at once with the ones it overlaps or
    //  touches, so cap bounds the DISTINCT ranges, never the unit count: an app of 19 units has 2, 12-13 drop-standalone gate)
    for (uint32_t i = 0; i < n; i++) {
        if (!u[i] || !u[i]->port) continue;
        const NxrtLayout *l = &u[i]->port->rt.layout;
        if (!*first) *first = u[i]->port;
        uint64_t a = l->guest_lo, b = l->guest_hi;
        int s = 0;
        while (s < k && hi[s] < a) s++;   // (the first window that ends at or after the new start)
        int e = s;
        while (e < k && lo[e] <= b) {     // (every window from s that starts at or before the new end overlaps or touches)
            if (lo[e] < a) a = lo[e];
            if (hi[e] > b) b = hi[e];
            e++;
        }
        if (e == s) {                     // (no overlap: a range of its own at s)
            if (k == cap) return -1;
            for (int j = k; j > s; j--) lo[j] = lo[j - 1], hi[j] = hi[j - 1];
            k++;
        } else if (e - s > 1) {           // (it joins several: they become one at s)
            for (int j = s + 1; j + (e - s - 1) < k; j++) lo[j] = lo[j + e - s - 1], hi[j] = hi[j + e - s - 1];
            k -= e - s - 1;
        }
        lo[s] = a, hi[s] = b;
    }
    return k;
}

static bool holds(const char *code) {
    uint32_t n;
    const NxglueUnit *const *u = nxglue_app_units(&n);
    for (uint32_t i = 0; i < n; i++) if (u[i] && unit_named(u[i], code)) return true;
    return false;
}
// The data root of a game the list starts (CONTRACTS core/port 2.5, 12-10): <list root>/games/<code>, the list root
// being --data-root <dir> when the list got one (the board's game list launcher: <gamedir>/data), else <library>/list;
// absolute, never the app's install folder (the unit's portable default: 12-10 Hat Trick wrote its ini, cache and
// game code into usr/bin/hattrick-recomp). The dump: absolute, symlinks resolved (the run's data root becomes its cwd).
static char g_list_root[1200];          // the list's own root, absolute ("" until nxglue_app_main names it)
static const char *g_library_arg;       // --library (absolute) for the default list root
int nxglue_app__unit_argv(const char *exe, const char *code, const char *dump, char **av, int cap) {
    static char root[1300], dabs[4096];
    if (!exe || !code || cap < 12) return -1;
    if (!g_list_root[0]) {
        char lib[1100];
        if (nxglue_app_library_dir(g_library_arg, lib, sizeof lib) != 0) return -1;
        char t[1200];
        snprintf(t, sizeof t, "%s/list", lib);
        const char *r = nxglue_port__abs_path(t, g_list_root, sizeof g_list_root);
        if (r != g_list_root) snprintf(g_list_root, sizeof g_list_root, "%s", r);
    }
    if ((size_t)snprintf(root, sizeof root, "%s/games/%s", g_list_root, code) >= sizeof root) return -1;
    int n = 0;
    av[n++] = (char *)exe, av[n++] = (char *)"--port", av[n++] = (char *)code;
    av[n++] = (char *)"--data-root", av[n++] = root;
    if (dump && *dump) av[n++] = (char *)"--dump", av[n++] = (char *)nxglue_port__abs_path(dump, dabs, sizeof dabs);
    if (g_window_flag >= 0) av[n++] = (char *)(g_window_flag ? "--fullscreen" : "--windowed");
    av[n] = NULL;
    return n;
}
int nxglue_app__exec_unit(const char *code, const char *dump) {
#ifdef __linux__
    char exe[4096];
    ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (k <= 0) return 1;
    exe[k] = 0;
    if (!holds(code)) {   // (one executable holds every unit of the app, A64 and A32: owner 12-13)
        fprintf(stderr, "[games] port %s is not in this app\n", code);
        return 1;
    }
    char *av[16];
    if (nxglue_app__unit_argv(exe, code, dump, av, 16) < 0) {
        fprintf(stderr, "[games] no data folder for %s (--library / --data-root)\n", code);
        return 1;
    }
    fprintf(stderr, "[games] run %s --port %s --data-root %s%s\n", exe, code, av[4], dump && *dump ? " --dump <the added game>" : "");
    fflush(NULL);
    execv(exe, av);
    fprintf(stderr, "[games] could not start %s: %s\n", exe, strerror(errno));
#else
    (void)code, (void)dump;
#endif
    return 1;
}

static const char nxglue_app_usage[] =
    "usage: %s                      the game list: your added games, Add game, Add to the system menu\n"
    "       %s --port <code> [...]  one game straight away (--port <code> --help: its options)\n"
    "  --library <dir>          the game list's folder (default $XDG_CONFIG_HOME/nxglue, ~/.config/nxglue)\n"
    "  --data-root <dir>        the game list's own settings and log folder (default <library>/list)\n"
    "  --games                  print the added games and the ports in this app\n"
    "  --version                print the nxglue version and end\n"
    "  --add-game <path>        add a game from your dump (a folder or a game file), then build it; --no-build: add only\n"
    "  --write-launchers board|desktop [--launcher-dir <dir>] [--port <code>]\n"
    "                           one menu entry per added game (board: the Ports folder; desktop: ~/.local/share/applications)\n"
    "  --fullscreen, --windowed this run (passed on to the game)\n";

int nxglue_app_main(int argc, char **argv) {
    const char *code = NULL, *folder = NULL;
    NxglueAppCli cli = {.exec_unit = nxglue_app__exec_unit};
    bool games = false, others = false, list_ls = false;
    const char *list_root = NULL;   // (no --port: --data-root <dir> is the game list's own root, CONTRACTS core/port 2.5)
    g_window_flag = -1;
    int o = 1;
    for (int i = 1; i < argc; i++) {   // (--port and the list's options leave argv; the entry's own options keep their values)
        const char *a = argv[i];
        if (!strcmp(a, "--port") && i + 1 < argc) { code = argv[++i]; continue; }
        if (!strncmp(a, "--port=", 7)) { code = a + 7; continue; }
        if (!strcmp(a, "--library") && i + 1 < argc) { cli.library = argv[++i]; continue; }
        if (!strcmp(a, "--add-game") && i + 1 < argc) { cli.add = argv[++i]; continue; }
        if (!strcmp(a, "--write-launchers") && i + 1 < argc) { cli.write_launchers = argv[++i]; continue; }
        if (!strcmp(a, "--launcher-dir") && i + 1 < argc) { cli.launcher_dir = argv[++i]; continue; }
        if (!strcmp(a, "--shots") && i + 1 < argc) { g_list_shots = argv[++i]; continue; }
        if (!strcmp(a, "--shot-add") && i + 1 < argc) { g_list_shot_add = argv[++i]; continue; }
        if (!strcmp(a, "--no-build")) { cli.no_build = true; continue; }
        if (!strcmp(a, "--games")) { games = true; continue; }
        if (!code && (!strcmp(a, "--help") || !strcmp(a, "-h") || !strcmp(a, "--version"))) {   // (with --port: the entry's own)
            bool later = false;
            for (int j = i + 1; j < argc; j++) later |= !strcmp(argv[j], "--port") || !strncmp(argv[j], "--port=", 7);
            if (!later && a[2] == 'v') { printf("nxglue %s\n", nxglue_version_string()); return 0; }
            if (!later) { printf(nxglue_app_usage, argv[0], argv[0]); return 0; }
        }
        if (!strcmp(a, "--fullscreen")) g_window_flag = 1;
        else if (!strcmp(a, "--windowed")) g_window_flag = 0;
        else if (!strcmp(a, "--data-root") && i + 1 < argc) list_root = argv[i + 1];   // (the launchers' own argument)
        else if (!strcmp(a, "--list-settings")) list_ls = true;   // (launcher --check: the list's unit answers, no window)
        else others = true;
        argv[o++] = argv[i];
        if ((!strcmp(a, "--set") || !strcmp(a, "--prepare-shaders") || !strcmp(a, "--dump") || !strcmp(a, "--data-root") ||
             !strcmp(a, "--build-dir")) && i + 1 < argc) {
            if (!strcmp(a, "--build-dir")) folder = argv[i + 1];
            argv[o++] = argv[++i];
        } else if (a[0] != '-') {
            folder = a;   // (the positional game folder; the last one wins, as the entry's parser)
        }
    }
    argv[o] = NULL;
    // (the list's folders absolute: the list's unit makes its root the working directory before a game starts)
    static char lib_abs[1100], root_abs[1200];
    if (cli.library && cli.library[0] != '/') cli.library = nxglue_port__abs_path(cli.library, lib_abs, sizeof lib_abs);
    if (list_root && list_root[0] != '/') list_root = nxglue_port__abs_path(list_root, root_abs, sizeof root_abs);
    g_library_arg = cli.library;
    g_list_root[0] = 0;
    if (list_root) snprintf(g_list_root, sizeof g_list_root, "%s", list_root);
    uint32_t n;
    const NxglueUnit *const *units = nxglue_app_units(&n);
    if (games || cli.add || cli.write_launchers) {   // the list's command line: no window, no unit runs (but --add-game's build)
        cli.code = code;
        return nxglue_app_games_cli(&cli);
    }
    if (!code && !others && n) {   // `nxglue` alone (window flags, --data-root, --list-settings allowed): the game list
        if (nxglue_app_library_dir(cli.library, g_list_dir, sizeof g_list_dir - 8) != 0) {
            fprintf(stderr, "%s: no folder for the game list (--library <dir>)\n", argv[0]);
            return 5;   // (SYSHOST_EXIT_DATA_ROOT)
        }
        g_list_library = g_list_dir;
        static char root[1200], *lav[8];
        // (the host unit's settings and log: the list's own root, --data-root <dir> when given, else <library>/list;
        // the registry games.tsv stays in the library folder either way)
        if (list_root) snprintf(root, sizeof root, "%s", list_root);
        else snprintf(root, sizeof root, "%s/list", g_list_dir);
        int k = 0;
        lav[k++] = argv[0], lav[k++] = (char *)"--data-root", lav[k++] = root;
        if (g_window_flag >= 0) lav[k++] = (char *)(g_window_flag ? "--fullscreen" : "--windowed");
        if (list_ls) lav[k++] = (char *)"--list-settings";
        lav[k] = NULL;
        const NxglueUnit *h = units[0];
        if (h->size < sizeof(NxglueUnit) || !NXGLUE_ABI_OK(h->abi) || !h->run || !h->port) {
            fprintf(stderr, "%s: port unit %s was built for another nxglue library version\n", argv[0], unit_code(h));
            return 2;
        }
        char dir[1024];
        if (nxglue_app_unit_dir(h, dir, sizeof dir) == 0) nxglue_port_unit_dir(dir);
        fprintf(stderr, "[games] the game list (%u port%s in this executable), list folder %s, data root %s\n", n, n == 1 ? "" : "s",
                g_list_dir, root);
        return h->run(h, k, lav);
    }
    const NxglueUnit *other = NULL;
    const char *why = NULL;
    const NxglueUnit *u = nxglue_app_select(units, n, code, nxglue_app_npdm_title_id(folder), &other, &why);
    if (u && (u->size < sizeof(NxglueUnit) || !NXGLUE_ABI_OK(u->abi) || !u->run || !u->port)) {
        fprintf(stderr, "%s: port unit %s was built for another nxglue library version (NXGLUE_ABI %u, this app %u)\n", argv[0], unit_code(u),
                u->abi, (unsigned)NXGLUE_ABI);
        return 2;
    }
    uint8_t bid[8];
    if (u && nxglue_app_main_build_id(folder, bid) == 0 && !nxglue_app_build_known(u, bid)) {
        fprintf(stderr, "%s: the game in %s is a version %s does not play (main build id %02X%02X%02X%02X%02X%02X%02X%02X).\n",
                argv[0], folder, u->port->names.app_name ? u->port->names.app_name : unit_code(u),
                bid[0], bid[1], bid[2], bid[3], bid[4], bid[5], bid[6], bid[7]);
        fprintf(stderr, "Versions it plays:");
        for (uint32_t i = 0; i < u->port->rt.nbuilds; i++)
            fprintf(stderr, " %s", u->port->rt.builds[i].version ? u->port->rt.builds[i].version : "?");
        fprintf(stderr, "\n");
        return 2;
    }
    if (u) {
        char dir[1024];
        if (nxglue_app_unit_dir(u, dir, sizeof dir) == 0 && nxglue_port_unit_dir(dir) != 0)
            fprintf(stderr, "%s: unit folder path too long: %s\n", argv[0], dir);
        return u->run(u, o, argv);
    }
    fprintf(stderr, "%s: %s%s%s.\n", argv[0], why ? why : "no port", code ? ": " : "", code ? code : "");
    if (other)
        fprintf(stderr, "The game in %s is %s's: start it with that port's launcher (--port %s).\n", folder ? folder : "the game folder",
                other->port->names.app_name ? other->port->names.app_name : unit_code(other), unit_code(other));
    fprintf(stderr, "Ports in this app:\n");
    for (uint32_t i = 0; i < n; i++)
        fprintf(stderr, "  --port %-16s %s (title %016llX)\n", unit_code(units[i]),
                units[i]->port && units[i]->port->names.app_name ? units[i]->port->names.app_name : "",
                units[i]->port ? (unsigned long long)units[i]->port->rt.title_id : 0ull);
    return 2;
}
