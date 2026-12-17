// SPDX-License-Identifier: MIT
// gfx-host: ask a desktop Linux OS for CPU performance while the game runs (NXGLUE_PERF_HOLD = auto | off).
// Why: a desktop on a balanced power profile may never raise the CPU clock for a game's bursty frame work. On an
// i5-12600K (Intel HWP, EPP balance_performance, tuned "balanced") the cores sat at 0.8-1.1 GHz during play and Sleeper
// Hit ran at 30 fps; with one P-core held busy it ran at 60 (research closet-recorder-pre-20261120). What we ask for:
//   1. Feral GameMode (session bus com.feralinteractive.GameMode RegisterGame(pid)): the player installed it to be used;
//   2. else power-profiles-daemon or tuned-ppd (system bus net.hadess.PowerProfiles, then
//      org.freedesktop.UPower.PowerProfiles): HoldProfile("performance", reason, app id), the cookie kept and released at
//      exit; the daemon also drops it when our bus connection closes (the process ended or crashed);
//   3. else nothing, and the log says so.
// auto is desktop Linux only (a device fact): never on ROCKNIX / Batocera (the boards set their own clocks), the Steam
// Deck (Steam owns its power), on battery, or without a session D-Bus. The D-Bus client is libsystemd's sd-bus, opened
// with dlopen at run time: no build or link dependency; without it the log says so and nothing happens. Once at the
// game's start, never on a frame path.
#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "perf_hold.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#if defined(__linux__) && !defined(__ANDROID__)
#include <dirent.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#define PH_LINUX 1
#endif

static int g_started;  // (every OS: gfxhost__perf_hold_start reads it)
#ifdef PH_LINUX
static int path_exists(const char *root, const char *p) {
    char b[512];
    struct stat st;
    snprintf(b, sizeof b, "%s%s", root, p);
    return stat(b, &st) == 0;
}
static int read_line(const char *root, const char *p, char *out, size_t n) {
    char b[512];
    snprintf(b, sizeof b, "%s%s", root, p);
    FILE *f = fopen(b, "r");
    if (!f) return 0;
    int ok = fgets(out, (int)n, f) != NULL;
    fclose(f);
    if (ok) out[strcspn(out, "\r\n")] = 0;
    return ok;
}
static int file_has(const char *root, const char *p, const char *needle) {
    char b[512], line[256];
    snprintf(b, sizeof b, "%s%s", root, p);
    FILE *f = fopen(b, "r");
    if (!f) return 0;
    int hit = 0;
    while (!hit && fgets(line, sizeof line, f)) hit = strcasestr(line, needle) != NULL;
    fclose(f);
    return hit;
}
// Running on battery: a system battery (not a pad's or a mouse's: scope Device) discharging
static int on_battery(const char *root) {
    char d[512];
    snprintf(d, sizeof d, "%s/sys/class/power_supply", root);
    DIR *dir = opendir(d);
    if (!dir) return 0;
    int bat = 0;
    struct dirent *e;
    while (!bat && (e = readdir(dir))) {
        if (e->d_name[0] == '.') continue;
        char p[400], v[64];
        snprintf(p, sizeof p, "/sys/class/power_supply/%.200s/type", e->d_name);
        if (!read_line(root, p, v, sizeof v) || strcmp(v, "Battery")) continue;
        snprintf(p, sizeof p, "/sys/class/power_supply/%.200s/scope", e->d_name);
        if (read_line(root, p, v, sizeof v) && !strcmp(v, "Device")) continue;
        snprintf(p, sizeof p, "/sys/class/power_supply/%.200s/status", e->d_name);
        if (read_line(root, p, v, sizeof v) && !strcmp(v, "Discharging")) bat = 1;
    }
    closedir(dir);
    return bat;
}
#endif

int gfxhost__perf_hold_desktop(const char *root, int session_bus, char *why, size_t n) {
    if (!root) root = "";
    const char *no = NULL;
#ifndef PH_LINUX
    no = "not Linux";
#else
    if (path_exists(root, "/storage") || file_has(root, "/etc/os-release", "ROCKNIX")) no = "ROCKNIX (/storage)";
    else if (path_exists(root, "/usr/share/batocera") || path_exists(root, "/userdata") ||
             file_has(root, "/etc/os-release", "batocera"))
        no = "Batocera";
    else if (file_has(root, "/sys/class/dmi/id/board_vendor", "Valve") || file_has(root, "/etc/os-release", "steamos"))
        no = "Steam Deck / SteamOS";
    else if (on_battery(root)) no = "on battery";
    else if (!session_bus) no = "no session D-Bus";
#endif
    if (why && n) snprintf(why, n, "%s", no ? no : "desktop Linux");
    return no == NULL;
}

#ifdef PH_LINUX
// ---- sd-bus, opened at run time (libsystemd.so.0; the prototypes as systemd documents them)
typedef struct sd_bus sd_bus;
typedef struct sd_bus_message sd_bus_message;
typedef struct { const char *name, *message; int need_free; char pad[32]; } ph_bus_error;  // (sd_bus_error + room)
static struct {
    void *so;
    int (*open_system)(sd_bus **);
    int (*open_user)(sd_bus **);
    int (*call_method)(sd_bus *, const char *, const char *, const char *, const char *, ph_bus_error *,
                       sd_bus_message **, const char *, ...);
    int (*msg_read)(sd_bus_message *, const char *, ...);
    sd_bus_message *(*msg_unref)(sd_bus_message *);
    void (*error_free)(ph_bus_error *);
    sd_bus *(*close_unref)(sd_bus *);
    int (*get_prop_string)(sd_bus *, const char *, const char *, const char *, const char *, ph_bus_error *, char **);
    int (*set_timeout)(sd_bus *, uint64_t);  // (systemd 240+; optional)
} sd;
static int sd_load(void) {
    if (sd.so) return 1;
    void *so = dlopen("libsystemd.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!so) return 0;
#define SYM(f, n) (*(void **)&sd.f = dlsym(so, n))
    int ok = SYM(open_system, "sd_bus_open_system") && SYM(open_user, "sd_bus_open_user") &&
             SYM(call_method, "sd_bus_call_method") && SYM(msg_read, "sd_bus_message_read") &&
             SYM(msg_unref, "sd_bus_message_unref") && SYM(error_free, "sd_bus_error_free") &&
             SYM(close_unref, "sd_bus_flush_close_unref") && SYM(get_prop_string, "sd_bus_get_property_string");
    SYM(set_timeout, "sd_bus_set_method_call_timeout");
#undef SYM
    if (!ok) { dlclose(so); memset(&sd, 0, sizeof sd); return 0; }
    sd.so = so;
    return 1;
}
static sd_bus *bus_open(int system) {
    sd_bus *b = NULL;
    if ((system ? sd.open_system : sd.open_user)(&b) < 0) return NULL;
    if (sd.set_timeout) sd.set_timeout(b, 2000000);  // (2 s: a stuck daemon never holds up the game's start)
    return b;
}

static const struct { const char *dest, *path, *iface; } g_ppd[] = {
    {"net.hadess.PowerProfiles", "/net/hadess/PowerProfiles", "net.hadess.PowerProfiles"},
    {"org.freedesktop.UPower.PowerProfiles", "/org/freedesktop/UPower/PowerProfiles", "org.freedesktop.UPower.PowerProfiles"},
};
#define GM_DEST "com.feralinteractive.GameMode"
#define GM_PATH "/com/feralinteractive/GameMode"
static enum { PH_NONE, PH_GAMEMODE, PH_PPD } g_method;
static sd_bus *g_bus;      // (held open for the whole run: the PPD hold lives as long as this connection)
static uint32_t g_cookie;
static int g_ppd_i;
static pid_t g_pid;

// A daemon that is not there (the normal state on boards and minimal desktops) reads "absent"; any other reply is
// shortened to the last part of its bus error name. Neither carries the words warn/error: the line is information.
static int ph_absent(const ph_bus_error *e) {
    return e->name && (!strcmp(e->name, "org.freedesktop.DBus.Error.ServiceUnknown") ||
                       !strcmp(e->name, "org.freedesktop.DBus.Error.NameHasNoOwner") ||
                       !strcmp(e->name, "org.freedesktop.DBus.Error.UnknownObject"));
}
static const char *ph_why(const ph_bus_error *e) {
    if (!e->name) return "call failed";
    if (ph_absent(e)) return "absent";
    const char *d = strrchr(e->name, '.');
    return d ? d + 1 : e->name;
}
// GameMode: RegisterGame(i pid) -> i (0 registered, -1 refused)
static int try_gamemode(char *note, size_t n) {
    sd_bus *b = bus_open(0);
    if (!b) { snprintf(note, n, "gamemode: no session bus"); return 0; }
    ph_bus_error e = {0};
    sd_bus_message *r = NULL;
    int32_t res = -1;
    pid_t pid = getpid();
    int rc = sd.call_method(b, GM_DEST, GM_PATH, GM_DEST, "RegisterGame", &e, &r, "i", (int32_t)pid);
    if (rc >= 0 && sd.msg_read(r, "i", &res) < 0) res = -1;
    if (rc < 0) snprintf(note, n, "gamemode: %s", ph_why(&e));
    else if (res != 0) snprintf(note, n, "gamemode: RegisterGame refused (%d)", (int)res);
    if (r) sd.msg_unref(r);
    sd.error_free(&e);
    if (rc < 0 || res != 0) { sd.close_unref(b); return 0; }
    g_bus = b, g_pid = pid, g_method = PH_GAMEMODE;
    return 1;
}
// power-profiles-daemon / tuned-ppd: HoldProfile(s profile, s reason, s app id) -> u cookie
static int try_ppd(char *note, size_t n) {
    sd_bus *b = bus_open(1);
    if (!b) { size_t l = strlen(note); if (l < n) snprintf(note + l, n - l, "%sppd: no system bus", l ? "; " : ""); return 0; }
    const char *app = gfxhost__getenv("NXGLUE_DEBUG_TEST:perf_hold_app");  // (the port's name; a port default)
    if (!app || !*app) app = "gfx-host";
    for (int i = 0; i < (int)(sizeof g_ppd / sizeof g_ppd[0]); i++) {
        ph_bus_error e = {0};
        sd_bus_message *r = NULL;
        uint32_t cookie = 0;
        int rc = sd.call_method(b, g_ppd[i].dest, g_ppd[i].path, g_ppd[i].iface, "HoldProfile", &e, &r, "sss",
                                "performance", "game running", app);
        if (rc >= 0 && sd.msg_read(r, "u", &cookie) < 0) rc = -1;
        if (rc < 0) {
            size_t l = strlen(note);
            // (a daemon that answers but cannot name the caller, e.g. polkit refused a remote ssh session, replies with a
            // free-text message of its own: not echoed, it reads "declined")
            if (l < n) snprintf(note + l, n - l, "%s%s: %s", l ? "; " : "", g_ppd[i].dest,
                                ph_absent(&e) || !e.name ? ph_why(&e) : "declined (no active desktop session?)");
        }
        // (the daemon is there and said no: the other name is the same daemon, so stop)
        int said_no = rc < 0 && e.name && strcmp(e.name, "org.freedesktop.DBus.Error.ServiceUnknown") &&
                      strcmp(e.name, "org.freedesktop.DBus.Error.NameHasNoOwner") &&
                      strcmp(e.name, "org.freedesktop.DBus.Error.UnknownObject");
        if (r) sd.msg_unref(r);
        sd.error_free(&e);
        if (rc >= 0) { g_bus = b, g_cookie = cookie, g_ppd_i = i, g_method = PH_PPD; return 1; }
        if (said_no) break;
    }
    sd.close_unref(b);
    return 0;
}
#endif

void gfxhost__perf_hold_stop(void) {
#ifdef PH_LINUX
    if (!g_bus) return;
    ph_bus_error e = {0};
    int rc = 0;
    if (g_method == PH_GAMEMODE)
        rc = sd.call_method(g_bus, GM_DEST, GM_PATH, GM_DEST, "UnregisterGame", &e, NULL, "i", (int32_t)g_pid);
    else if (g_method == PH_PPD)
        rc = sd.call_method(g_bus, g_ppd[g_ppd_i].dest, g_ppd[g_ppd_i].path, g_ppd[g_ppd_i].iface, "ReleaseProfile", &e,
                            NULL, "u", g_cookie);
    LOG("[perf-hold] released (%s)%s%s\n", g_method == PH_GAMEMODE ? "gamemode" : g_ppd[g_ppd_i].dest,
        rc < 0 ? ": " : "", rc < 0 ? (e.name ? e.name : "call failed") : "");
    sd.error_free(&e);
    sd.close_unref(g_bus);
    g_bus = NULL, g_method = PH_NONE;
#endif
}

void gfxhost__perf_hold_start(void) {
    if (g_started) return;
    g_started = 1;
    const char *v = gfxhost__getenv("NXGLUE_PERF_HOLD");
    if (v && *v && strcmp(v, "auto")) {
        if (strcmp(v, "off") && strcmp(v, "0")) LOG("[perf-hold] NXGLUE_PERF_HOLD=%s unknown (auto or off): off\n", v);
        else LOG("[perf-hold] off (NXGLUE_PERF_HOLD=%s)\n", v);
        return;
    }
#ifdef PH_LINUX
    // (the session bus socket: a file fact; the core reads no environment outside driver_env.c, B2 f54)
    char sb[64];
    snprintf(sb, sizeof sb, "/run/user/%u/bus", (unsigned)getuid());
    int session = path_exists("", sb);
    char why[64];
    if (!gfxhost__perf_hold_desktop("", session, why, sizeof why)) { LOG("[perf-hold] not asked: %s\n", why); return; }
    if (!sd_load()) { LOG("[perf-hold] none: no libsystemd.so.0 (sd-bus) on this system\n"); return; }
    char note[384] = "";
    if (try_gamemode(note, sizeof note)) {
        LOG("[perf-hold] method=gamemode (com.feralinteractive.GameMode RegisterGame pid %d)\n", (int)g_pid);
    } else if (try_ppd(note, sizeof note)) {
        char *prof = NULL;
        ph_bus_error e = {0};
        sd.get_prop_string(g_bus, g_ppd[g_ppd_i].dest, g_ppd[g_ppd_i].path, g_ppd[g_ppd_i].iface, "ActiveProfile", &e, &prof);
        LOG("[perf-hold] method=ppd (%s HoldProfile performance, cookie %u; active profile now %s)\n", g_ppd[g_ppd_i].dest,
            g_cookie, prof ? prof : "?");
        free(prof);
        sd.error_free(&e);
    } else {
        LOG("[perf-hold] none: %s\n", note[0] ? note : "no GameMode, no power profiles daemon");
        return;
    }
    gfxhost__on_exit(gfxhost__perf_hold_stop);
#else
    LOG("[perf-hold] not asked: not Linux\n");
#endif
}
