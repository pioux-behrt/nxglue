// core/port: the app's own game list (ports-in-monorepo U3, OWNER 12-09 "two ways to start the app"). `nxglue` with no
// --port opens the list of the player's added games (official title from their own dump's control data, section 11) and
// "Add game"; `nxglue --port <code>` still goes straight into one game. This file is the part without a window:
//   identify  a dump the player points at (a folder: the folder itself or one up to three levels below it holding
//             exefs/main; a game file: NSP / XCI through sys-host's setup check and the installed game-file plug-ins),
//             from the dump's own title id (exefs/main.npdm) and main build id, never the folder name; the unit whose
//             title it is, and whether that unit plays the version (else the versions it plays)
//   registry  the player's games.tsv (<library>/games.tsv; <library> = --library <dir>, else $XDG_CONFIG_HOME/nxglue,
//             else ~/.config/nxglue): one row per port code, written by temporary file + rename
//   launchers per-game frontend entries (`nxglue --port <code>`) from the library launcher template shipped in the app
//             (share/nxglue/launcher/gen-launcher.sh): a board launcher in the ports folder (Batocera and ROCKNIX read the
//             same folder), or a desktop launcher + .desktop entry (Steam's "Add a Non-Steam Game" lists those)
//   CLI       --games, --add-game <path> [--no-build], --write-launchers <board|desktop> [<dir>] (app.c calls it)
// sys-host is reached through weak references (the unit tests link this file without it; every app links sys-host):
// without it a game file cannot be read and no official title is read. SPDX-License-Identifier: MIT
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include "nxplat_proc.h"   // (shared/plat)
#ifndef _WIN32
#include <unistd.h>
#endif
#include "port_int.h"
#include "syshost.h"
#include "syshost_setup.h"

#if defined(__ELF__)
#pragma weak syshost_setup_explain
#pragma weak syshost_game_identity_dir
#define GAMES_SYS(f) (f != NULL)
#else
#define GAMES_SYS(f) 1
#endif

static const char *ucode(const NxglueUnit *u) {
    return u->code ? u->code : u->port && u->port->names.exe_label ? u->port->names.exe_label : "?";
}
static bool is_dir(const char *p) { struct stat st; return p && stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static bool is_file(const char *p) { struct stat st; return p && stat(p, &st) == 0 && S_ISREG(st.st_mode); }
static void mkdirs(const char *path) {
    char p[1100];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}
static void msg(NxglueAppGame *g, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void msg(NxglueAppGame *g, const char *fmt, ...) {
    if (g->n_msg >= NXGLUE_APP_GAME_MSGS) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g->msg[g->n_msg++], sizeof g->msg[0], fmt, ap);
    va_end(ap);
}
static void hex8(const uint8_t b[8], char out[17]) {
    for (int i = 0; i < 8; i++) snprintf(out + 2 * i, 3, "%02X", b[i]);
}

// ---- the dump root: dir itself, or the first folder up to 3 levels below it that holds exefs/main (names sorted)
static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static bool find_root(const char *dir, int depth, char *out, size_t n) {
    char p[1300];
    snprintf(p, sizeof p, "%s/exefs/main", dir);
    if (is_file(p)) { snprintf(out, n, "%s", dir); return true; }
    snprintf(p, sizeof p, "%s/exefs", dir);
    if (is_dir(p)) { snprintf(out, n, "%s", dir); return true; }   // (exefs/ without main: a damaged dump, said below)
    if (depth >= 3) return false;
    DIR *d = opendir(dir);
    if (!d) return false;
    char *names[256];
    int k = 0;
    struct dirent *e;
    while ((e = readdir(d)) && k < 256) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (is_dir(p)) names[k++] = strdup(e->d_name);
    }
    closedir(d);
    qsort(names, (size_t)k, sizeof *names, cmp_str);
    bool hit = false;
    for (int i = 0; i < k; i++) {
        if (!hit && names[i]) {
            snprintf(p, sizeof p, "%s/%s", dir, names[i]);
            hit = find_root(p, depth + 1, out, n);
        }
        free(names[i]);
    }
    return hit;
}

// the unit's facts as the setup engine's port (sys-host's check of a game file, or of a folder's parts and romfs)
typedef struct GamesPort {
    SyshostSetupPort sp;
    NxgluePortSetupFacts f;
    char data[1100];
} GamesPort;
static void games_port(const NxglueUnit *u, const char *data_dir, GamesPort *gp) {
    memset(gp, 0, sizeof *gp);
    nxglue_port_setup_facts(u->port, false, &gp->f);
    snprintf(gp->data, sizeof gp->data, "%s", data_dir);
    gp->sp.size = sizeof gp->sp;
    gp->sp.game = u->port->names.app_name;
    gp->sp.expect = (SyshostDumpExpect){.size = sizeof(SyshostDumpExpect), .n_build_ids = gp->f.n_builds, .title_id = gp->f.title_id,
                                        .build_ids = (const uint8_t (*)[8])gp->f.build_ids, .exefs_parts = gp->f.parts,
                                        .romfs_marker = u->port->setup.romfs_marker};
    gp->sp.version_names = gp->f.versions;
    gp->sp.data_dir = gp->data;
    gp->sp.lib_id = u->port->rt.gamelib_id;
}
static void explain_msgs(NxglueAppGame *g, const SyshostSetupView *v) {
    if (v->title[0]) msg(g, "%s", v->title);
    for (uint32_t i = 0; i < v->n_body; i++) msg(g, "%s", v->body[i]);
}
static void versions_line(NxglueAppGame *g, const NxglueUnit *u) {
    char want[160] = "";
    for (uint32_t i = 0; i < u->port->rt.nbuilds; i++) {
        const NxrtBuildId *b = &u->port->rt.builds[i];
        if (b->flags & NXRT_BUILD_DEV) continue;
        snprintf(want + strlen(want), sizeof want - strlen(want), "%s%s", want[0] ? ", " : "", b->version ? b->version : "?");
    }
    msg(g, "%s plays version %s. Put that version's update with the game (or dump it again with it), then add it again.",
        u->port->names.app_name ? u->port->names.app_name : ucode(u), want[0] ? want : "(none listed)");
}
static void read_identity(NxglueAppGame *g, const char *root) {
    if (!GAMES_SYS(syshost_game_identity_dir) || !root[0]) return;
    char dir[1300];
    snprintf(dir, sizeof dir, "%s/control", root);
    SyshostGameIdentity id = {.size = sizeof id};
    if (syshost_game_identity_dir(NULL, dir, 0, &id) != SYSHOST_OK) return;
    snprintf(g->title, sizeof g->title, "%s", id.title);
    for (char *c = g->title; *c; c++) if (*c == '\t' || *c == '\n' || *c == '\r') *c = ' ';
    snprintf(g->icon, sizeof g->icon, "%s", id.icon_path);
}

int nxglue_app_identify(const NxglueUnit *const *units, uint32_t n, const char *path, const char *probe_dir, NxglueAppGame *g) {
    if (!g) return NXGLUE_APP_GAME_E_INVALID;
    memset(g, 0, sizeof *g);
    g->status = NXGLUE_APP_GAME_E_NOT_FOUND;
    if (!path || !*path) { msg(g, "No game files chosen"); return g->status; }
    char abs[sizeof g->dump];   // (absolute, symlinks resolved: the registry row and the run name the same folder from any cwd)
    path = nxglue_port__abs_path(path, abs, sizeof abs);
    snprintf(g->dump, sizeof g->dump, "%s", path);
    struct stat st;
    if (stat(path, &st) != 0) {
        g->status = errno == EACCES ? NXGLUE_APP_GAME_E_DAMAGED : NXGLUE_APP_GAME_E_NOT_FOUND;
        msg(g, errno == EACCES ? "This folder can't be read" : "Nothing is there now");
        msg(g, "%.150s", path);
        return g->status;
    }
    if (S_ISREG(st.st_mode)) {   // ---- a game file: sys-host's check with each unit's facts (the plug-in reads it)
        if (!GAMES_SYS(syshost_setup_explain)) {
            g->status = NXGLUE_APP_GAME_E_PACKAGED;
            msg(g, "This is a packaged copy");
            msg(g, "Extract it first with your own tools and keys, then choose the folder.");
            return g->status;
        }
        for (uint32_t i = 0; i < n; i++) {
            if (!units[i] || !units[i]->port) continue;
            GamesPort gp;
            char data[1100];
            snprintf(data, sizeof data, "%s/%s", probe_dir && *probe_dir ? probe_dir : ".", ucode(units[i]));
            mkdirs(data);
            games_port(units[i], data, &gp);
            SyshostSetupView v = {.size = sizeof v};
            int pr = syshost_setup_explain(&gp.sp, path, &v);
            if (pr == SYSHOST_SETUP_PR_WRONG_GAME) continue;
            g->unit = units[i];
            snprintf(g->code, sizeof g->code, "%s", ucode(units[i]));
            g->title_id = units[i]->port->rt.title_id;
            if (pr == 0) {
                g->status = NXGLUE_APP_GAME_OK;
                snprintf(g->root, sizeof g->root, "%s", path);
                snprintf(g->title, sizeof g->title, "%s", units[i]->port->names.app_name ? units[i]->port->names.app_name : g->code);
                // the build the plug-in's chosen variant wrote as exefs/ (sys-host's game folder <data>/gamefile): its id and the
                // unit's name for it, so the list shows them like a folder dump's (the plug-in's own display version is not needed)
                char gf[1200];
                snprintf(gf, sizeof gf, "%s/gamefile", gp.data);
                if (nxglue_app_main_build_id(gf, g->build) == 0) {
                    const NxglueUnit *u = units[i];
                    for (uint32_t b = 0; b < u->port->rt.nbuilds; b++)
                        if (!memcmp(u->port->rt.builds[b].id, g->build, 8)) g->version = u->port->rt.builds[b].version;
                } else {
                    memset(g->build, 0, sizeof g->build);
                }
                return g->status;
            }
            g->status = pr == SYSHOST_SETUP_PR_WRONG_VERSION ? NXGLUE_APP_GAME_E_VERSION
                      : pr == SYSHOST_SETUP_PR_INCOMPLETE ? NXGLUE_APP_GAME_E_DAMAGED : NXGLUE_APP_GAME_E_PACKAGED;
            if (pr == SYSHOST_SETUP_PR_PACKAGED || pr == SYSHOST_SETUP_PR_KEYS || pr == SYSHOST_SETUP_PR_NOT_FOUND) g->unit = NULL, g->code[0] = 0;
            explain_msgs(g, &v);
            if (g->status == NXGLUE_APP_GAME_E_VERSION) versions_line(g, units[i]);
            return g->status;
        }
        g->status = NXGLUE_APP_GAME_E_UNSUPPORTED;
        msg(g, "This app does not play that game");
        msg(g, "No port in this app plays the game in %.120s.", path);
        return g->status;
    }
    // ---- a folder: its own title id and main build id
    if (!find_root(path, 0, g->root, sizeof g->root)) {
        g->status = NXGLUE_APP_GAME_E_NOT_FOUND;
        msg(g, "No game files here");
        msg(g, "Choose the folder that holds exefs/ (main, main.npdm) and romfs/, or a game file.");
        return g->status;
    }
    g->title_id = nxglue_app_npdm_title_id(g->root);
    if (!g->title_id) {
        g->status = NXGLUE_APP_GAME_E_DAMAGED;
        msg(g, "These game files are damaged");
        msg(g, "exefs/main.npdm is missing or can't be read. Extract the whole game again.");
        return g->status;
    }
    if (nxglue_app_main_build_id(g->root, g->build) != 0) {
        g->status = NXGLUE_APP_GAME_E_DAMAGED;
        msg(g, "These game files are damaged");
        msg(g, "exefs/main is missing or is not a game program. Extract the whole game again.");
        return g->status;
    }
    const NxglueUnit *u = NULL, *near = NULL;
    for (uint32_t i = 0; i < n && !u; i++) {
        if (!units[i] || !units[i]->port) continue;
        if (units[i]->port->rt.title_id == g->title_id) u = units[i];
        else if ((units[i]->port->rt.title_id & ~0xFFFull) == (g->title_id & ~0xFFFull)) near = units[i];
    }
    if (!u && near) {   // (an update or add-on's own id: the base game is what is played)
        g->status = NXGLUE_APP_GAME_E_UPDATE_ONLY;
        g->unit = near;
        snprintf(g->code, sizeof g->code, "%s", ucode(near));
        msg(g, "Only the update?");
        msg(g, "This looks like an update or add-on (title %016llX), not the base game. Choose the base game's files.",
            (unsigned long long)g->title_id);
        return g->status;
    }
    if (!u) {
        g->status = NXGLUE_APP_GAME_E_UNSUPPORTED;
        msg(g, "This app does not play that game");
        msg(g, "Found title %016llX: no port in this app plays it.", (unsigned long long)g->title_id);
        return g->status;
    }
    g->unit = u;
    snprintf(g->code, sizeof g->code, "%s", ucode(u));
    for (uint32_t i = 0; i < u->port->rt.nbuilds; i++)
        if (!memcmp(u->port->rt.builds[i].id, g->build, 8)) g->version = u->port->rt.builds[i].version;
    if (!nxglue_app_build_known(u, g->build) || (g->version == NULL && u->port->rt.nbuilds)) {
        char h[17];
        hex8(g->build, h);
        g->status = NXGLUE_APP_GAME_E_VERSION;
        msg(g, "Another version of %.60s", u->port->names.app_name ? u->port->names.app_name : g->code);
        msg(g, "Found main build %s.", h);
        versions_line(g, u);
        return g->status;
    }
    // the unit plays it: sys-host's check of the parts and the romfs (the setup page's own words for a problem)
    if (GAMES_SYS(syshost_setup_explain)) {
        GamesPort gp;
        games_port(u, probe_dir && *probe_dir ? probe_dir : ".", &gp);
        SyshostSetupView v = {.size = sizeof v};
        int pr = syshost_setup_explain(&gp.sp, g->root, &v);
        if (pr > 0) {
            g->status = pr == SYSHOST_SETUP_PR_UPDATE_ONLY ? NXGLUE_APP_GAME_E_UPDATE_ONLY : NXGLUE_APP_GAME_E_DAMAGED;
            explain_msgs(g, &v);
            return g->status;
        }
    }
    g->status = NXGLUE_APP_GAME_OK;
    snprintf(g->title, sizeof g->title, "%s", u->port->names.app_name ? u->port->names.app_name : g->code);
    read_identity(g, g->root);
    return g->status;
}

// ---- the registry
int nxglue_app_library_dir(const char *given, char *out, size_t n) {
    if (!out || !n) return -1;
    out[0] = 0;
    const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
    int w;
    if (given && *given) w = snprintf(out, n, "%s", given);
    else if (x && *x) w = snprintf(out, n, "%s/nxglue", x);
    else if (h && *h) w = snprintf(out, n, "%s/.config/nxglue", h);
    else return -1;
    if (w < 0 || (size_t)w >= n) { out[0] = 0; return -1; }
    mkdirs(out);
    return is_dir(out) ? 0 : -1;
}

static void field(char **s, char *out, size_t n) {
    char *t = strchr(*s, '\t');
    size_t k = t ? (size_t)(t - *s) : strlen(*s);
    if (k >= n) k = n - 1;
    memcpy(out, *s, k), out[k] = 0;
    *s = t ? t + 1 : *s + strlen(*s);
}
int nxglue_app_games_load(const char *library, NxglueAppGame *rows, int cap) {
    char p[1100], line[4800];
    snprintf(p, sizeof p, "%s/games.tsv", library);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    int k = 0;
    while (k < cap && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        NxglueAppGame *g = &rows[k];
        memset(g, 0, sizeof *g);
        char *s = line, tid[24], bid[24], ver[40];
        field(&s, g->code, sizeof g->code);
        field(&s, tid, sizeof tid), field(&s, bid, sizeof bid), field(&s, ver, sizeof ver);
        field(&s, g->dump, sizeof g->dump), field(&s, g->title, sizeof g->title), field(&s, g->icon, sizeof g->icon);
        if (!g->code[0] || !strcmp(g->code, "code")) continue;
        g->title_id = strtoull(tid, NULL, 16);
        for (int i = 0; i < 8 && strlen(bid) >= 16; i++) {
            char b[3] = {bid[2 * i], bid[2 * i + 1], 0};
            g->build[i] = (uint8_t)strtoul(b, NULL, 16);
        }
        snprintf(g->version_text, sizeof g->version_text, "%s", ver);
        k++;
    }
    fclose(f);
    return k;
}
int nxglue_app_games_put(const char *library, const NxglueAppGame *g) {
    if (!library || !g || !g->code[0]) return -1;
    static NxglueAppGame rows[64];
    int n = nxglue_app_games_load(library, rows, 64), at = n;
    for (int i = 0; i < n; i++) if (!strcmp(rows[i].code, g->code)) at = i;
    if (at >= 64) return -1;
    rows[at] = *g;
    if (g->version && !g->version_text[0]) snprintf(rows[at].version_text, sizeof rows[at].version_text, "%s", g->version);
    if (at == n) n++;
    char p[1100], tmp[1120];
    snprintf(p, sizeof p, "%s/games.tsv", library);
    snprintf(tmp, sizeof tmp, "%s.tmp%d", p, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fprintf(f, "# nxglue: the player's added games (written by nxglue; the dump's own facts, nothing shipped)\n");
    fprintf(f, "code\ttitle_id\tbuild\tversion\tdump\ttitle\ticon\n");
    for (int i = 0; i < n; i++) {
        char h[17];
        hex8(rows[i].build, h);
        fprintf(f, "%s\t%016llX\t%s\t%s\t%s\t%s\t%s\n", rows[i].code, (unsigned long long)rows[i].title_id, h, rows[i].version_text,
                rows[i].dump, rows[i].title, rows[i].icon);
    }
    bool ok = fflush(f) == 0;
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp, p) != 0) { remove(tmp); return -1; }
    return 0;
}

// ---- frontend entries (the library launcher template in the app: <exe>/../share/nxglue/launcher)
static bool exe_dir(char *out, size_t n) {
#ifdef __linux__
    char exe[4096];
    ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (k <= 0) return false;
    exe[k] = 0;
    char *s = strrchr(exe, '/');
    if (!s) return false;
    *s = 0;
    return (size_t)snprintf(out, n, "%s", exe) < n;
#else
    (void)out, (void)n;
    return false;
#endif
}
#ifndef _WIN32
static int spawn_wait(char *const argv[], const char *out_file) {
    NxplatSpawn o = {.log_path = out_file, .inherit_out = !out_file};
    NxplatProc p = nxplat_spawn((const char *const *)argv, &o);
    NxplatExit e;
    if (!p || nxplat_proc_wait(p, true, &e) != 1) return -1;
    return e.signal ? -1 : e.code;
}
#endif
static void safe_name(const char *in, char *out, size_t n) {   // a file name from a title: no '/', no control characters
    size_t k = 0;
    for (const char *c = in; *c && k + 1 < n; c++) out[k++] = (*c == '/' || (unsigned char)*c < 0x20 || *c == '"' || *c == '\\') ? '_' : *c;
    out[k] = 0;
    if (!k || out[0] == '.') snprintf(out, n, "game");
}
// the unit's data root as the binary itself picks it (`--port <code> --list-settings`: its "[paths] data: X (" line)
static bool unit_data_root(const char *exe, const char *code, const char *tmpdir, char *out, size_t n) {
#ifndef _WIN32
    char log[1200];
    snprintf(log, sizeof log, "%s/.data-root-%s.txt", tmpdir, code);
    char *argv[] = {(char *)"/usr/bin/env", (char *)"SDL_VIDEO_DRIVER=offscreen", (char *)exe, (char *)"--port", (char *)code,
                    (char *)"--list-settings", NULL};   // (no window: the child's own environment only)
    spawn_wait(argv, log);
    FILE *f = fopen(log, "r");
    if (!f) return false;
    char line[1600];
    bool hit = false;
    while (!hit && fgets(line, sizeof line, f)) {
        const char *k = strstr(line, "[paths] data: ");
        if (!k) continue;
        k += 14;
        const char *e = strstr(k, " (");
        size_t m = e ? (size_t)(e - k) : strcspn(k, "\n");
        if (m < n) memcpy(out, k, m), out[m] = 0, hit = true;
    }
    fclose(f);
    remove(log);
    return hit;
#else
    (void)exe, (void)code, (void)tmpdir, (void)out, (void)n;
    return false;
#endif
}
int nxglue_app_write_launchers(const char *library, const char *target, const char *out_dir, const char *only_code, FILE *report) {
#ifdef _WIN32
    (void)library, (void)target, (void)out_dir, (void)only_code;
    if (report) fprintf(report, "launchers: not on Windows yet\n");
    return -1;
#else
    char ed[4096], gen[4200], self[4200];
    if (!exe_dir(ed, sizeof ed)) { if (report) fprintf(report, "launchers: the app's folder is unknown\n"); return -1; }
    snprintf(gen, sizeof gen, "%s/../share/nxglue/launcher/gen-launcher.sh", ed);
    if (!is_file(gen)) { if (report) fprintf(report, "launchers: no launcher template in this app (%s)\n", gen); return -1; }
    bool board = !strcmp(target, "board") || !strcmp(target, "batocera") || !strcmp(target, "rocknix");
    if (!board && strcmp(target, "desktop")) { if (report) fprintf(report, "launchers: target is board or desktop\n"); return -1; }
    char dir[1100], scripts[1100];
    if (out_dir && *out_dir) snprintf(dir, sizeof dir, "%s", out_dir);
    else if (board) snprintf(dir, sizeof dir, "%s", is_dir("/userdata/roms/ports") ? "/userdata/roms/ports" : "/storage/roms/ports");
    else {
        const char *x = getenv("XDG_DATA_HOME"), *h = getenv("HOME");
        if (x && *x) snprintf(dir, sizeof dir, "%s/applications", x);
        else snprintf(dir, sizeof dir, "%s/.local/share/applications", h ? h : ".");
    }
    mkdirs(dir);
    snprintf(scripts, sizeof scripts, "%s/launchers", library);
    if (!board) mkdirs(scripts);
    static NxglueAppGame rows[64];
    int n = nxglue_app_games_load(library, rows, 64), wrote = 0, failed = 0;
    char app_root[4200];
    snprintf(app_root, sizeof app_root, "%s/..", ed);
    char *rr = realpath(app_root, NULL);
    if (rr) snprintf(app_root, sizeof app_root, "%s", rr), free(rr);
    for (int i = 0; i < n; i++) {
        const NxglueAppGame *g = &rows[i];
        if (only_code && *only_code && strcmp(only_code, g->code)) continue;
        char prof[4300], name[300], out[1500], data[1200];
        snprintf(prof, sizeof prof, "%s/../share/nxglue/ports/%s/nxglue.profile", ed, g->code);
        if (!is_file(prof)) { if (report) fprintf(report, "launchers: %s: not in this app (no %s)\n", g->code, prof); failed++; continue; }
        const char *exe_name = "nxglue";   // (the app's one executable holds every unit, A64 and A32: owner 12-13)
        snprintf(self, sizeof self, "%s/%s", ed, exe_name);
        if (!unit_data_root(self, g->code, library, data, sizeof data)) { if (report) fprintf(report, "launchers: %s: the app did not name its data folder\n", g->code); failed++; continue; }
        safe_name(g->title[0] ? g->title : g->code, name, sizeof name);
        const char *appimage = getenv("APPIMAGE");   // (an AppImage: its own AppRun, the template's appimage kind, takes --port)
        const bool via_appimage = !board && appimage && *appimage;
        if (board) snprintf(out, sizeof out, "%s/%s.sh", dir, name);
        else snprintf(out, sizeof out, "%s/nxglue-%s.sh", scripts, g->code);
        char *argv[] = {(char *)"/bin/bash", gen, (char *)"--profile", prof, (char *)"--target", (char *)(board ? "board" : "desktop"),
                        (char *)"--binary", (char *)exe_name, (char *)"--gamedir", app_root, (char *)"--bindir", (char *)"bin",
                        (char *)"--data", data, (char *)"--arg", (char *)"", (char *)"--probe", (char *)"bin/nxlprobe", (char *)"-o", out, NULL};
        int rc = via_appimage ? 0 : spawn_wait(argv, NULL);
        if (via_appimage) snprintf(out, sizeof out, "%s\" --port \"%s", appimage, g->code);
        if (rc != 0) { if (report) fprintf(report, "launchers: %s: gen-launcher.sh exit %d\n", g->code, rc); failed++; continue; }
        if (!board) {   // the .desktop entry (desktop menus; Steam's "Add a Non-Steam Game" lists these)
            char de[1500], tmp[1520], icon[1300] = "";
            snprintf(icon, sizeof icon, "%s/identity/%s.png", data, g->code);
            if (!is_file(icon)) icon[0] = 0;
            snprintf(de, sizeof de, "%s/nxglue-%s.desktop", dir, g->code);
            snprintf(tmp, sizeof tmp, "%s.tmp", de);
            FILE *f = fopen(tmp, "w");
            if (!f) { failed++; continue; }
            fprintf(f, "[Desktop Entry]\nType=Application\nName=%s\nExec=\"%s\"\nTerminal=false\nCategories=Game;\n%s%s%s"
                       "X-nxglue-Port=%s\nX-nxglue-Generated=nxglue --write-launchers desktop (launcher template)\n",
                    g->title[0] ? g->title : g->code, out, icon[0] ? "Icon=" : "", icon, icon[0] ? "\n" : "", g->code);
            bool ok = fclose(f) == 0;
            if (!ok || rename(tmp, de) != 0) { remove(tmp); failed++; continue; }
            if (report) fprintf(report, "launchers: %s: %s + %s\n", g->code, out, de);
        } else if (report) fprintf(report, "launchers: %s: %s\n", g->code, out);
        wrote++;
    }
    if (report && !wrote && !failed) fprintf(report, "launchers: no added game%s%s\n", only_code ? " " : "", only_code ? only_code : "");
    return failed ? -1 : wrote;
#endif
}

// ---- the command line (no window)
int nxglue_app_games_cli(const NxglueAppCli *c) {
    uint32_t n;
    const NxglueUnit *const *units = nxglue_app_units(&n);
    char lib[1100];
    if (nxglue_app_library_dir(c->library, lib, sizeof lib) != 0) {
        fprintf(stderr, "nxglue: no folder for the game list (--library <dir>)\n");
        return SYSHOST_EXIT_DATA_ROOT;
    }
    if (c->add) {
        static NxglueAppGame g;
        char probe[1200];
        snprintf(probe, sizeof probe, "%s/probe", lib);
        int st = nxglue_app_identify(units, n, c->add, probe, &g);
        for (uint32_t i = 0; i < g.n_msg; i++) fprintf(stderr, "nxglue: %s%s\n", i ? "  " : "", g.msg[i]);
        if (st != NXGLUE_APP_GAME_OK) {
            fprintf(stderr, "nxglue: add-game %s: not added (%s)\n", g.dump, nxglue_app_game_status_name(st));
            return SYSHOST_EXIT_NO_GAMEDATA;
        }
        if (nxglue_app_games_put(lib, &g) != 0) { fprintf(stderr, "nxglue: can't write %s/games.tsv\n", lib); return SYSHOST_EXIT_DATA_ROOT; }
        char h[17];
        hex8(g.build, h);
        // (logs keep the port code and the title id, never the official title: section 11)
        fprintf(stderr, "nxglue: added %s (title %016llX, version %s, build %s) from %s\n", g.code, (unsigned long long)g.title_id,
                g.version ? g.version : "?", h, g.dump);
        if (c->no_build) return 0;
        // the game code: the unit's own setup with this dump (review, the app's shipped builder, the cached library)
        if (c->exec_unit) return c->exec_unit(g.code, g.dump);
        return 0;
    }
    if (c->write_launchers) return nxglue_app_write_launchers(lib, c->write_launchers, c->launcher_dir, c->code, stdout) < 0 ? 1 : 0;
    static NxglueAppGame rows[64];
    int k = nxglue_app_games_load(lib, rows, 64);
    printf("# nxglue games (%s/games.tsv): %d added\n", lib, k);
    for (int i = 0; i < k; i++) {
        bool here = false;
        for (uint32_t j = 0; j < n; j++) if (units[j] && !strcmp(ucode(units[j]), rows[i].code)) here = true;
        printf("%-12s %016llX %-8s %s%s\n", rows[i].code, (unsigned long long)rows[i].title_id, rows[i].version_text, rows[i].title,
               here ? "" : "  (not in this executable)");
    }
    printf("# ports in this executable:");
    for (uint32_t j = 0; j < n; j++) printf(" %s", ucode(units[j]));
    printf("\n");
    for (uint32_t j = 0; j < n; j++) {   // (what each plays: its title id and versions)
        const NxgluePort *p = units[j] ? units[j]->port : NULL;
        if (!p) continue;
        printf("# port %s %016llX", ucode(units[j]), (unsigned long long)p->rt.title_id);
        for (uint32_t i = 0; i < p->rt.nbuilds; i++)
            if (!(p->rt.builds[i].flags & NXRT_BUILD_DEV)) printf(" %s", p->rt.builds[i].version ? p->rt.builds[i].version : "?");
        printf("\n");
    }
    fflush(stdout);
    return 0;
}

const char *nxglue_app_game_status_name(int st) {
    switch (st) {
    case NXGLUE_APP_GAME_OK: return "ok";
    case NXGLUE_APP_GAME_E_NOT_FOUND: return "no game files";
    case NXGLUE_APP_GAME_E_UNSUPPORTED: return "unsupported game";
    case NXGLUE_APP_GAME_E_VERSION: return "wrong version";
    case NXGLUE_APP_GAME_E_DAMAGED: return "damaged or incomplete dump";
    case NXGLUE_APP_GAME_E_PACKAGED: return "game file not readable";
    case NXGLUE_APP_GAME_E_UPDATE_ONLY: return "update only";
    default: return "invalid";
    }
}
