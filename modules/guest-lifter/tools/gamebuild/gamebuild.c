// tools/gamebuild/gamebuild.c: builds a port's game code library from the player's own dump, as a child process of
// the port's setup (sys-host setup engine) or by hand. SPDX-License-Identifier: MIT
//
// Generator (glgen) per module -> chunk C files -> compiler per unit (zig cc or a clang) -> the
// module tables + the port's entry file -> link -> <out>, then <out>.id (the commit mark). Progress, phases, notes
// and errors go as tab-separated lines to the --progress pipe (CONTRACTS r7, r13 "gamebuild"); human log lines go to
// stderr. Started from a port's gamebuild.c (PROVENANCE.md), rewritten as a standalone
// tool: port facts come from a build profile, objects are kept by key so a stopped build resumes, outputs are
// written atomically, children run in their own process groups and die with the tool.
//
// gamebuild --profile <gamebuild.profile> --dump <dir> --work <dir> --out <lib> --id <GAMELIB_ID>
//           [--jobs N|auto|quiet|fastest] [--target <triple>] [--cpu-level v2|v3] [--builder <dir>] [--resume]
//           [--cpu auto|generic] [--cpumap <file>]   (default auto, owner 11-27; --cpu-level implies generic)
// gamebuild --probe [--cpumap <file>]        this machine's CPU probe and the flags it maps to (cpuprobe.h)
// gamebuild --check-cpu <lib> [--cpumap f]   0 ok, 10 this CPU maps to other flags now (rebuild; safe to run),
//                                            11 the library needs features this CPU lacks (never run it)
//           [--progress <pipe>] [--debug none|lines|full] [--keep-work] [--pack <dir>]
// Exit: 0 ok, 2 stopped (SIGTERM/SIGINT/SIGHUP or parent death; objects kept), 3 input problem, 4 tool missing,
//       5 build failed (generator, compile or link), 6 out of space, 7 not enough memory (under the RAM floor),
//       8 this CPU is below the support floor (cpuprobe.h cp_floor_met: ARMv8.2+lse+crc+rdm+rcpc+dotprod+fp16 / x86-64-v3; any build
//       for this machine, whatever --cpu says, before any build starts; owner 11-27: no fallback build).
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include "nxglue_debug.h"
#include "gbos.h"         // (the OS file: processes, locks, signals, file-system calls; gbos_posix.c / gbos_win.c)

#include "sha256.h"
#include "cpuprobe.h"

#define GAMEBUILD_VERSION "1"   // build profile format and progress protocol version (nxp 1)
#define MAXP 4096
enum { EX_OK = 0, EX_STOPPED = 2, EX_INPUT = 3, EX_TOOL = 4, EX_BUILD = 5, EX_SPACE = 6, EX_RAM = 7, EX_CPU = 8 };

// ------------------------------------------------------------------ small helpers
static int g_pfd = -1;  // --progress <name>
static double now_s(void) { return gbos_now(); }
static double g_t0;

static void logf_(const char *fmt, ...) {
    char b[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[gamebuild %6.1f] %s\n", now_s() - g_t0, b);
    fflush(stderr);
}
#define LOGF logf_

// one protocol line: words joined by tabs (tabs and newlines inside a word become spaces)
static void emit(const char *first, ...) {
    if (g_pfd < 0) return;
    char line[4096];
    size_t n = 0;
    va_list ap;
    va_start(ap, first);
    for (const char *w = first; w; w = va_arg(ap, const char *)) {
        if (w != first && n < sizeof line - 1) line[n++] = '\t';
        for (const char *c = w; *c && n < sizeof line - 2; c++) line[n++] = (*c == '\t' || *c == '\n' || *c == '\r') ? ' ' : *c;
    }
    va_end(ap);
    line[n++] = '\n';
    for (size_t off = 0; off < n;) {
        ssize_t k = write(g_pfd, line + off, n - off);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) { g_pfd = -1; break; }  // (the reader is gone: keep building, the log still has it)
        off += (size_t)k;
    }
}
static const char *kv(char *buf, size_t n, const char *k, const char *fmt, ...) {
    int m = snprintf(buf, n, "%s=", k);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf + m, n - (size_t)m, fmt, ap);
    va_end(ap);
    return buf;
}

static bool exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0;
}
static bool is_dir(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
static unsigned long long fsize(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 ? (unsigned long long)st.st_size : 0;
}
static int mkdirs(const char *p) {
    char b[MAXP];
    snprintf(b, sizeof b, "%s", p);
    for (char *c = b + 1; *c; c++)
        if (*c == '/') { *c = 0; gbos_mkdir(b); *c = '/'; }
    return gbos_mkdir(b) == 0 || errno == EEXIST ? 0 : -1;
}
static void dirname_of(const char *p, char *out, size_t n) {
    snprintf(out, n, "%s", p);
    char *s = strrchr(out, '/');
    if (s && s != out) *s = 0;
    else if (s) s[1] = 0;
    else snprintf(out, n, ".");
}
static bool write_file_atomic(const char *path, const char *text) {
    char tmp[MAXP];
    snprintf(tmp, sizeof tmp, "%s.part", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fputs(text, f) >= 0;
    ok = fflush(f) == 0 && ok;
    ok = gbos_fsync(fileno(f)) && ok;
    ok = fclose(f) == 0 && ok;
    if (!ok || !gbos_rename(tmp, path)) { unlink(tmp); return false; }
    return true;
}
// strcasestr (GNU; not in every C library)
static const char *ci_strstr(const char *h, const char *n) {
    size_t l = strlen(n);
    for (; *h; h++) {
        size_t i = 0;
        while (i < l && h[i] && (h[i] | 0x20) == (n[i] | 0x20)) i++;
        if (i == l) return h;
    }
    return l ? NULL : h;
}
static bool read_small(const char *path, char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t k = fread(out, 1, n - 1, f);
    fclose(f);
    out[k] = 0;
    while (k && (out[k - 1] == '\n' || out[k - 1] == '\r')) out[--k] = 0;
    return true;
}
static void log_tail(const char *path, char *out, size_t n) {  // last non-empty line of a log
    out[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char buf[8192];
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, size > (long)sizeof buf - 1 ? size - (long)sizeof buf + 1 : 0, SEEK_SET);
    size_t k = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[k] = 0;
    while (k && (buf[k - 1] == '\n' || buf[k - 1] == '\r')) buf[--k] = 0;
    char *nl = strrchr(buf, '\n');
    snprintf(out, n, "%s", nl ? nl + 1 : buf);
}
static void log_first_error(const char *path, char *out, size_t n) {  // first "error" line of a compiler log
    out[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof line, f))
        if (strstr(line, "error")) {
            line[strcspn(line, "\r\n")] = 0;
            snprintf(out, n, "%s", line);
            break;
        }
    fclose(f);
    if (!out[0]) log_tail(path, out, n);
}

// ------------------------------------------------------------------ word lists
typedef struct { char **v; int n, cap; } Args;
static void add(Args *a, const char *s) {
    if (a->n + 2 > a->cap) {
        a->cap = a->cap ? a->cap * 2 : 32;
        a->v = (char **)realloc(a->v, sizeof *a->v * (size_t)a->cap);
    }
    a->v[a->n++] = strdup(s);
    a->v[a->n] = NULL;
}
static void add_words(Args *a, const char *s) {  // space-separated, no quoting (as the profile writes them)
    char *b = strdup(s), *save = NULL;
    for (char *t = strtok_r(b, " \t", &save); t; t = strtok_r(NULL, " \t", &save)) add(a, t);
    free(b);
}
static void args_free(Args *a) {
    for (int i = 0; i < a->n; i++) free(a->v[i]);
    free(a->v);
    memset(a, 0, sizeof *a);
}

// ------------------------------------------------------------------ the build profile
// gamebuild.profile: `key = value` lines, `#` comments; written by the port's build (mk/gamebuild.mk). Paths are
// relative to the profile's folder; {here} = that folder, {builder} = the builder folder.
typedef struct {
    char here[MAXP], builder[MAXP];
    char id[128], lib[256], exefs[256];
    char modules[1024], optional[512], hle_modules[512], hle[MAXP], hle_keep[MAXP];
    char genargs[2048], generator[MAXP], cc[MAXP], target[128];
    char cflags[2048], cflags_v2[512], cflags_v3[512], link[1024], entry[MAXP], include[4 * MAXP];
    char weights[512], coldmode[32], patches[MAXP];
    char sdkbind[MAXP], sdkbind_profile[MAXP], sdk_bind[128], sdk_bind_deny[256], sdk_include[4 * MAXP];  // (r11)
    unsigned sdk_keep;
    unsigned ram_per_job_mb, ram_floor_mb, work_mb, lib_mb, cache_mb;
    unsigned long long c_bytes;
} Profile;

static const char *const PROFILE_KEYS[] = {
    "gamebuild", "id", "lib", "exefs", "modules", "optional", "hle_modules", "hle", "hle_keep", "genargs", "generator", "cc",
    "target", "cflags", "cflags_v2", "cflags_v3", "link", "entry", "include", "weights", "coldmode",
    "ram_per_job_mb", "ram_floor_mb", "work_mb", "lib_mb", "c_bytes", "patches", "cache_mb",
    "sdkbind", "sdkbind_profile", "sdk_bind", "sdk_bind_deny", "sdk_include", "sdk_keep", NULL};

static void expand(const Profile *p, const char *in, char *out, size_t n) {  // {here} {builder}
    size_t o = 0;
    for (const char *c = in; *c && o < n - 1;) {
        const char *rep = NULL;
        size_t skip = 0;
        if (!strncmp(c, "{here}", 6)) rep = p->here, skip = 6;
        else if (!strncmp(c, "{builder}", 9)) rep = p->builder, skip = 9;
        if (rep) {
            o += (size_t)snprintf(out + o, n - o, "%s", rep);
            if (o >= n) o = n - 1;
            c += skip;
        } else out[o++] = *c++;
    }
    out[o] = 0;
}
static void path_of(const Profile *p, const char *v, char *out, size_t n) {  // relative to the profile's folder
    char e[MAXP];
    expand(p, v, e, sizeof e);
    if (!e[0] || gbos_is_abs(e)) snprintf(out, n, "%s", e);  // (Windows: C:\... / \\server too, W5)
    else snprintf(out, n, "%s/%s", p->here, e);
}
// a command (words): {here}/{builder} expanded, a relative first word with a '/' is the profile folder's
static void cmd_of(const Profile *p, const char *v, Args *a) {
    char e[MAXP];
    expand(p, v, e, sizeof e);
    Args w = {0};
    add_words(&w, e);
    for (int i = 0; i < w.n; i++) {
        if (i == 0 && !gbos_is_abs(w.v[0]) && strchr(w.v[0], '/')) {
            char q[MAXP];
            snprintf(q, sizeof q, "%s/%s", p->here, w.v[0]);
            add(a, q);
        } else add(a, w.v[i]);
    }
    args_free(&w);
}

static int profile_load(const char *path, Profile *p, char *why, size_t wn) {
    memset(p, 0, sizeof *p);
    char rp[MAXP];
    if (!gbos_realpath(path, rp, sizeof rp)) { snprintf(why, wn, "no build profile at %s", path); return EX_INPUT; }
    dirname_of(rp, p->here, sizeof p->here);
    snprintf(p->exefs, sizeof p->exefs, "exefs");
    snprintf(p->coldmode, sizeof p->coldmode, "optnone");
    snprintf(p->link, sizeof p->link, "-shared");
    p->ram_per_job_mb = 1024, p->work_mb = 1024, p->lib_mb = 128;
    FILE *f = fopen(rp, "rb");
    if (!f) { snprintf(why, wn, "can't read %s", rp); return EX_INPUT; }
    char line[8192];
    int ln = 0;
    bool version = false;
    while (fgets(line, sizeof line, f)) {
        ln++;
        char *h = strchr(line, '#');
        if (h && (h == line || h[-1] == ' ' || h[-1] == '\t')) *h = 0;
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        char *k = line;
        while (*k == ' ' || *k == '\t') k++;
        if (!*k) continue;
        if (!eq) { fclose(f); snprintf(why, wn, "%s:%d: not key = value", rp, ln); return EX_INPUT; }
        *eq = 0;
        char *v = eq + 1;
        for (char *e = eq - 1; e >= k && (*e == ' ' || *e == '\t'); e--) *e = 0;
        while (*v == ' ' || *v == '\t') v++;
        for (char *e = v + strlen(v) - 1; e >= v && (*e == ' ' || *e == '\t'); e--) *e = 0;
        int known = 0;
        for (int i = 0; PROFILE_KEYS[i]; i++) known |= !strcmp(k, PROFILE_KEYS[i]);
        if (!known) { fclose(f); snprintf(why, wn, "%s:%d: unknown key %s", rp, ln, k); return EX_INPUT; }
#define S(name) else if (!strcmp(k, #name)) snprintf(p->name, sizeof p->name, "%s", v)
#define U(name) else if (!strcmp(k, #name)) p->name = (unsigned)strtoul(v, NULL, 10)
        if (!strcmp(k, "gamebuild")) {
            if (strcmp(v, GAMEBUILD_VERSION)) { fclose(f); snprintf(why, wn, "%s: gamebuild = %s, this tool reads %s", rp, v, GAMEBUILD_VERSION); return EX_INPUT; }
            version = true;
        }
        S(id); S(lib); S(exefs); S(modules); S(optional); S(hle_modules); S(hle); S(hle_keep); S(genargs); S(generator); S(cc);
        S(target); S(cflags); S(cflags_v2); S(cflags_v3); S(link); S(entry); S(include); S(weights); S(coldmode);
        S(patches); S(sdkbind); S(sdkbind_profile); S(sdk_bind); S(sdk_bind_deny); S(sdk_include); U(sdk_keep); U(ram_per_job_mb); U(ram_floor_mb); U(work_mb); U(lib_mb); U(cache_mb);
        else if (!strcmp(k, "c_bytes")) p->c_bytes = strtoull(v, NULL, 10);
#undef S
#undef U
    }
    fclose(f);
    if (!version) { snprintf(why, wn, "%s: first key must be gamebuild = %s", rp, GAMEBUILD_VERSION); return EX_INPUT; }
    if (!p->modules[0] || !p->generator[0] || !p->entry[0] || !p->lib[0]) {
        snprintf(why, wn, "%s: modules, generator, entry and lib are required", rp);
        return EX_INPUT;
    }
    if (strcmp(p->coldmode, "optnone")) {  // (licm goes through tools/coldcc.sh in make; not in this tool yet)
        snprintf(why, wn, "%s: coldmode = %s is not supported by gamebuild %s (optnone only)", rp, p->coldmode, GAMEBUILD_VERSION);
        return EX_INPUT;
    }
    if (!p->ram_floor_mb) p->ram_floor_mb = 1536 + p->ram_per_job_mb;
    return 0;
}

// ------------------------------------------------------------------ device facts (NXGLUE_DEBUG_TEST=gamebuild.sysfs: test root)
static const char *sysroot(void) {
    const char *r = nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.sysfs");
    return r ? r : "";
}
static long mem_available_mb(void) {
    const char *fake = nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.fake_memavail_mb");
    if (fake) return atol(fake);
    char p[MAXP];
    snprintf(p, sizeof p, "%s/proc/meminfo", sysroot());
    FILE *f = fopen(p, "rb");
    if (!f) return gbos_mem_available_mb();  // (no /proc: the OS's own call)
    char line[256];
    long kb = -1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "MemAvailable: %ld kB", &kb) == 1) break;
    fclose(f);
    return kb < 0 ? -1 : kb / 1024;
}
static int ncores(void) { return gbos_ncores(); }
// the hottest CPU/SoC thermal zone in degrees C (-1 = none). Zones of other parts (Wi-Fi, battery, NVMe, modem,
// PMIC) are left out: they are not what the build heats.
static int max_temp_c(void) {
    char d[MAXP];
    snprintf(d, sizeof d, "%s/sys/class/thermal", sysroot());
    DIR *dir = opendir(d);
    if (!dir) return -1;
    static const char *const skip[] = {"wifi", "iwl", "ath", "battery", "bat", "charger", "nvme", "modem", "pmic", "usb", NULL};
    int best = -1;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (strncmp(e->d_name, "thermal_zone", 12)) continue;
        char p[MAXP + 300], type[128], t[64];
        snprintf(p, sizeof p, "%s/%s/type", d, e->d_name);
        if (!read_small(p, type, sizeof type)) continue;
        bool other = false;
        for (int i = 0; skip[i]; i++) other |= ci_strstr(type, skip[i]) != NULL;
        if (other) continue;
        snprintf(p, sizeof p, "%s/%s/temp", d, e->d_name);
        if (!read_small(p, t, sizeof t)) continue;
        long mc = atol(t);
        int c = (int)(mc > 1000 ? mc / 1000 : mc);
        if (c > best && c < 150) best = c;
    }
    closedir(dir);
    return best;
}
// a device-tree SoC board without a fan the kernel knows of: passively cooled (jobs capped at 4)
static bool passive_soc(void) {
    char p[MAXP];
    snprintf(p, sizeof p, "%s/sys/firmware/devicetree/base", sysroot());
    if (!is_dir(p)) return false;
    snprintf(p, sizeof p, "%s/sys/class/thermal", sysroot());
    DIR *dir = opendir(p);
    bool fan = false;
    if (dir) {
        struct dirent *e;
        while ((e = readdir(dir)) && !fan) {
            if (strncmp(e->d_name, "cooling_device", 14)) continue;
            char q[MAXP + 300], type[128];
            snprintf(q, sizeof q, "%s/%s/type", p, e->d_name);
            if (read_small(q, type, sizeof type) && ci_strstr(type, "fan")) fan = true;
        }
        closedir(dir);
    }
    return !fan;
}
static long free_mb(const char *path) {
    const char *fake = nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.fake_free_mb");
    if (fake) return atol(fake);
    return gbos_free_mb(path);
}

// ------------------------------------------------------------------ child processes
// Every child runs in its own group and dies with the tool, its own children too, so `zig cc` and the clang it
// starts both end when the tool is stopped or killed (gbos: POSIX = the --child runner, this same binary, leading its
// process group under PR_SET_PDEATHSIG; Windows = a job object per child).
static volatile sig_atomic_t g_stop;  // a stop request (gbos_on_stop: SIGTERM / SIGINT / SIGHUP, parent death)

static char g_self[MAXP];
#define MAXCH 128
static GbosProc g_kids[MAXCH];
static int g_nkids;

static GbosProc spawn(char *const *argv, const char *log, const char *const *env) {
    GbosProc pid = gbos_spawn(g_self, argv, log, env);
    if (pid && g_nkids < MAXCH) g_kids[g_nkids++] = pid;
    return pid;
}
// one child's result without blocking: -1 still running, else exit code (128+sig for a signal)
static int poll_kid(GbosProc pid) {
    int r = gbos_poll(pid);
    if (r < 0) return -1;
    for (int i = 0; i < g_nkids; i++)
        if (g_kids[i] == pid) { g_kids[i] = g_kids[--g_nkids]; break; }
    return r;
}
static void stop_all(void) {  // a stop to every child (each ends its group: TERM, KILL after 2 s), then reap
    for (int i = 0; i < g_nkids; i++) gbos_stop(g_kids[i], false);
    double t = now_s();
    while (g_nkids && now_s() - t < 5.0) {
        for (int i = 0; i < g_nkids; i++)
            if (poll_kid(g_kids[i]) >= 0) i--;
        gbos_sleep_ms(20);
    }
    for (int i = 0; i < g_nkids; i++) gbos_stop(g_kids[i], true);
    while (g_nkids) { gbos_reap(g_kids[0]); g_kids[0] = g_kids[--g_nkids]; }
}
static int wait_kid(GbosProc pid) {
    int r;
    while ((r = poll_kid(pid)) < 0) {
        if (g_stop) return -2;
        gbos_sleep_ms(20);
    }
    return r;
}

// ------------------------------------------------------------------ work folder
static const char *g_rm_root;
static bool rm_cb(const char *p, unsigned long long size, double mtime, bool dir, void *ctx) {
    (void)size, (void)mtime, (void)ctx;
    if (strncmp(p, g_rm_root, strlen(g_rm_root))) return true;  // (never outside the work folder)
    if (dir) rmdir(p);
    else unlink(p);
    return true;
}
static void rm_tree(const char *dir) {  // inside our own work folder only; symlinks are removed, not followed
    g_rm_root = dir;
    gbos_walk(dir, rm_cb, NULL);
}
static void rm_sub(const char *work, const char *sub) {
    char p[MAXP];
    snprintf(p, sizeof p, "%s/%s", work, sub);
    if (exists(p)) rm_tree(p);
}
// the work folder is ours when it is new, empty, or carries our mark
static bool work_is_ours(const char *work) {
    if (!exists(work)) return true;
    char m[MAXP];
    snprintf(m, sizeof m, "%s/.gamebuild-work", work);
    if (exists(m)) return true;
    DIR *d = opendir(work);
    if (!d) return false;
    struct dirent *e;
    bool empty = true;
    while ((e = readdir(d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) { empty = false; break; }
    closedir(d);
    return empty;
}

// ------------------------------------------------------------------ units
typedef struct {
    char stem[96], src[MAXP], rel[MAXP], obj[MAXP], key_path[MAXP], log[MAXP], dep[MAXP];
    unsigned long long bytes;
    bool generated, entry, sdk;  // sdk: sdkbind's thunks.c (kept in sdkbind.local, own -I)
    int state;  // 0 queued, 1 running, 2 done
    int gen;    // the module (index into gens) of a generated unit, -1 for the entry and the SDK thunks
    double started;
    GbosProc pid;
    char ukey[65], key[65];  // unit key (stage 1), object key
} Unit;
typedef struct { Unit *u; int n, cap; } Units;

static Unit *add_unit(Units *us, const char *work, const char *src, const char *stem, bool generated) {
    if (us->n == us->cap) {
        us->cap = us->cap ? us->cap * 2 : 128;
        us->u = (Unit *)realloc(us->u, sizeof *us->u * (size_t)us->cap);
    }
    Unit *u = &us->u[us->n++];
    memset(u, 0, sizeof *u);
    snprintf(u->stem, sizeof u->stem, "%s", stem);
    snprintf(u->src, sizeof u->src, "%s", src);
    snprintf(u->obj, sizeof u->obj, "%s/obj/%s.o", work, stem);
    snprintf(u->key_path, sizeof u->key_path, "%s/obj/%s.key", work, stem);
    snprintf(u->log, sizeof u->log, "%s/log/%s.log", work, stem);
    snprintf(u->dep, sizeof u->dep, "%s/log/%s.d", work, stem);
    // generated C is compiled by its path in the work folder (the tool runs there): objects do not carry the folder
    size_t wl = strlen(work);
    snprintf(u->rel, sizeof u->rel, "%s", generated && !strncmp(src, work, wl) && src[wl] == '/' ? src + wl + 1 : src);
    u->generated = generated;
    u->gen = -1;
    u->bytes = fsize(src);
    return u;
}

// ------------------------------------------------------------------ content keys + the object cache (CONTRACTS r8)
// An object is keyed by what goes into it, never by GAMELIB_ID: stage 1 (the "unit key") = the compiler's identity,
// every argument the compiler gets (the source by its compile path), the environment variables a compiler reads, and
// the unit's C; the manifest man/<unit key> lists the headers that compile read (the compiler's -MD file); the
// object key = the unit key + those headers' hashes as they are now. Objects live in <cache>/<target>/obj, are
// hard-linked into the work folder and outlive the build, so a lifter update recompiles only the units whose C
// changed. The same for the link: <cache>/<target>/lib/<link key>.so, link key = the objects' keys in link order +
// the compiler and the link flags.
static bool sha_file(const char *path, char out[65]) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    Sha256 s;
    sha256_init(&s);
    static char buf[1 << 16];
    size_t k;
    while ((k = fread(buf, 1, sizeof buf, f)) > 0) sha256_add(&s, buf, k);
    fclose(f);
    sha256_hex(&s, out);
    return true;
}
static void sha_str(Sha256 *s, const char *t) { sha256_add(s, t, strlen(t)), sha256_add(s, "\n", 1); }

typedef struct { char *path; char hash[65]; bool ok; } HdrMemo;  // a header's hash, once per run
static HdrMemo *g_hdr;
static int g_nhdr, g_caphdr;
static const char *hdr_hash(const char *path) {  // NULL: the header is gone
    for (int i = 0; i < g_nhdr; i++)
        if (!strcmp(g_hdr[i].path, path)) return g_hdr[i].ok ? g_hdr[i].hash : NULL;
    if (g_nhdr == g_caphdr) {
        g_caphdr = g_caphdr ? 2 * g_caphdr : 64;
        g_hdr = (HdrMemo *)realloc(g_hdr, sizeof *g_hdr * (size_t)g_caphdr);
    }
    HdrMemo *h = &g_hdr[g_nhdr++];
    h->path = strdup(path);
    h->ok = sha_file(path, h->hash);
    return h->ok ? h->hash : NULL;
}

typedef struct {
    char dir[MAXP];        // <cache>/<target>
    char compiler[65];     // the compiler's identity (binary hash + --version)
    char ccargs[1024];     // the compiler command's words after the binary (zig: cc -target <triple>)
    char env[2048];        // compiler environment variables that are set
    char incdirs[4 * MAXP];   // the -I folders (absolute), for a compiler that writes no -MD file
    unsigned long long used;  // bytes of objects + library used by this run
    Args used_files;          // their paths (the prune never takes them)
} Cache;
static int str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static Args *g_inc_files;
static bool inc_cb(const char *p, unsigned long long size, double mtime, bool dir, void *ctx) {
    (void)size, (void)mtime, (void)ctx;
    if (!dir && g_inc_files) add(g_inc_files, p);
    return true;
}
static void cache_path(const Cache *c, const char *sub, const char *key, const char *ext, char *out, size_t n) {
    snprintf(out, n, "%s/%s/%.2s/%s%s", c->dir, sub, key, key, ext);
}
static void touch(const char *p) { gbos_touch(p); }  // (LRU: mtime = last use)
static void cache_used(Cache *c, const char *p) { add(&c->used_files, p), touch(p); }

// a file into place: hard link, else copy (another file system); the target is replaced atomically
static bool place_file(const char *from, const char *to, bool copy) {
    char tmp[MAXP + 32];
    snprintf(tmp, sizeof tmp, "%s.%ld.tmp", to, gbos_pid());
    unlink(tmp);
    if (copy || !gbos_link(from, tmp)) {
        int in = open(from, O_RDONLY | O_BINARY), out = in >= 0 ? open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_BINARY, 0644) : -1;
        bool ok = in >= 0 && out >= 0;
        static char buf[1 << 16];
        ssize_t k;
        while (ok && (k = read(in, buf, sizeof buf)) > 0) ok = write(out, buf, (size_t)k) == k;
        if (ok && k < 0) ok = false;
        if (in >= 0) close(in);
        if (out >= 0 && close(out) != 0) ok = false;
        if (!ok) { unlink(tmp); return false; }
    }
    if (!gbos_rename(tmp, to)) { unlink(tmp); return false; }
    return true;
}

// the compiler's -MD file: the paths after "target:"; "\ " = a space in a name, "\<newline>" = go on
static int read_deps(const char *path, char ***out) {
    *out = NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)(n > 0 ? n : 0) + 1);
    size_t got = n > 0 ? fread(b, 1, (size_t)n, f) : 0;
    fclose(f);
    b[got] = 0;
    char *p = strstr(b, ": ");
    if (!p) p = strchr(b, ':');
    int cnt = 0, cap = 0;
    char **v = NULL, tok[MAXP];
    size_t tl = 0;
    for (p = p ? p + 1 : b + got;; p++) {
        bool end = !*p, sep = end || *p == ' ' || *p == '\t' || *p == '\n' || *p == '\r';
        if (*p == '\\' && (p[1] == '\n' || (p[1] == '\r' && p[2] == '\n'))) { p += p[1] == '\r' ? 2 : 1; sep = true; }
        else if (*p == '\\' && p[1] == ' ') p++;
        else if (*p == '$' && p[1] == '$') p++;
        if (sep) {
            if (tl) {
                tok[tl] = 0;
                if (cnt == cap) cap = cap ? 2 * cap : 64, v = (char **)realloc(v, sizeof *v * (size_t)cap);
                v[cnt++] = strdup(tok);
                tl = 0;
            }
            if (end) break;
        } else if (tl < sizeof tok - 1) tok[tl++] = *p;
    }
    free(b);
    *out = v;
    return cnt;
}

// stage 1: compiler + its words + the flags this unit gets + environment + the source path and its C
static void unit_key(Unit *u, const Cache *c, const char *flags) {
    Sha256 s;
    sha256_init(&s);
    sha_str(&s, "gamebuild-unit 1");
    sha_str(&s, c->compiler), sha_str(&s, c->ccargs), sha_str(&s, flags), sha_str(&s, c->env), sha_str(&s, u->rel);
    FILE *f = fopen(u->src, "rb");
    if (f) {
        static char buf[1 << 16];
        size_t k;
        while ((k = fread(buf, 1, sizeof buf, f)) > 0) sha256_add(&s, buf, k);
        fclose(f);
    }
    sha256_hex(&s, u->ukey);
}
// stage 2 from the manifest (the headers as they are now); false: no manifest, or a header is gone
static bool object_key(Cache *c, Unit *u) {
    char man[MAXP + 200];
    cache_path(c, "man", u->ukey, "", man, sizeof man);
    FILE *f = fopen(man, "rb");
    if (!f) return false;
    char line[MAXP + 100];
    Sha256 s;
    sha256_init(&s);
    sha_str(&s, "gamebuild-object 1");
    sha_str(&s, u->ukey);
    bool ok = fgets(line, sizeof line, f) && !strncmp(line, "gbman 1", 7);
    while (ok && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0]) continue;
        const char *h = hdr_hash(line);
        if (!h) { ok = false; break; }
        sha_str(&s, line), sha_str(&s, h);
    }
    fclose(f);
    if (ok) sha256_hex(&s, u->key), cache_used(c, man);
    return ok;
}
// a kept object for this unit -> linked into the work folder
static bool cache_take(Cache *c, Unit *u) {
    if (!object_key(c, u)) return false;
    char o[MAXP + 200];
    cache_path(c, "obj", u->key, ".o", o, sizeof o);
    if (!exists(o) || !place_file(o, u->obj, false)) return false;
    cache_used(c, o);
    c->used += fsize(o);
    write_file_atomic(u->key_path, u->key);
    return true;
}
// a finished compile (<part>, its -MD file) -> the manifest, the object in the cache, linked into the work folder
static bool cache_put(Cache *c, Unit *u, const char *part) {
    char **deps = NULL;
    int nd = read_deps(u->dep, &deps);
    Args lines = {0};
    if (nd < 0) {  // no -MD file (a compiler without it): every file in the include folders counts
        g_inc_files = &lines;
        char inc[sizeof c->incdirs];
        snprintf(inc, sizeof inc, "%s", c->incdirs);
        char *save = NULL;
        for (char *t = strtok_r(inc, " ", &save); t; t = strtok_r(NULL, " ", &save)) gbos_walk(t, inc_cb, NULL);
        g_inc_files = NULL;
        qsort(lines.v, (size_t)lines.n, sizeof *lines.v, str_cmp);
    }
    for (int i = 0; i < nd; i++) {
        if (!strcmp(deps[i], u->rel) || !strcmp(deps[i], u->src)) { free(deps[i]); continue; }  // (its C: in the unit key)
        bool dup = false;
        for (int k = 0; k < lines.n && !dup; k++) dup = !strcmp(lines.v[k], deps[i]);
        if (!dup) add(&lines, deps[i]);
        free(deps[i]);
    }
    free(deps);
    char man[MAXP + 200], d[MAXP + 200];
    cache_path(c, "man", u->ukey, "", man, sizeof man);
    dirname_of(man, d, sizeof d), mkdirs(d);
    size_t cap = 64;
    for (int i = 0; i < lines.n; i++) cap += strlen(lines.v[i]) + 1;
    char *text = (char *)malloc(cap);
    size_t tl = (size_t)snprintf(text, cap, "gbman 1\n");
    for (int i = 0; i < lines.n; i++) tl += (size_t)snprintf(text + tl, cap - tl, "%s\n", lines.v[i]);
    bool ok = write_file_atomic(man, text);
    free(text);
    args_free(&lines);
    if (!ok || !object_key(c, u)) return false;
    char o[MAXP + 200];
    cache_path(c, "obj", u->key, ".o", o, sizeof o);
    dirname_of(o, d, sizeof d), mkdirs(d);
    if (!place_file(part, o, false)) return false;
    unlink(part);
    cache_used(c, o);
    c->used += fsize(o);
    return place_file(o, u->obj, false) && write_file_atomic(u->key_path, u->key);
}

// the compiler's identity: a hash of its binary (+ the version it prints); remembered in <cache>/compilers.tsv by
// file identity (device, inode, size, mtime) so the 160 MB zig binary is read once per update. A packed compiler
// (ident = {builder}/zig.tar.xz) is known by its archive: the unpacked binary is new each build, the archive is not.
static void run_capture(char *const *argv, char *out, size_t n) { gbos_capture(argv, out, n); }
// "<file identity>:<path>" (gbos_stamp: device, inode, size, mtime), zeros when the file is not there
static void file_stamp(const char *real, char *out, size_t n) {
    char id[256];
    if (!gbos_stamp(real, id, sizeof id)) snprintf(id, sizeof id, "0:0:0:0.000000000");
    snprintf(out, n, "%s:%s", id, real);
}
static void compiler_identity(const Args *cc, const char *ident, const char *cache_root, char out[65]) {
    char real[MAXP], stamp[MAXP + 200], tsv[MAXP + 32];
    const char *idp = ident && *ident ? ident : cc->v[0];
    char ide[MAXP];
    snprintf(ide, sizeof ide, "%s%s", idp, gbos_exe());  // (Windows: a program named without its .exe)
    if (!gbos_realpath(idp, real, sizeof real) && !gbos_realpath(ide, real, sizeof real)) snprintf(real, sizeof real, "%s", idp);
    file_stamp(real, stamp, sizeof stamp);
    snprintf(tsv, sizeof tsv, "%s/compilers.tsv", cache_root);
    FILE *f = fopen(tsv, "rb");
    char line[MAXP + 300];
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *tab = strrchr(line, '\t');
        if (tab && strlen(tab + 1) == 64 && (size_t)(tab - line) == strlen(stamp) && !strncmp(line, stamp, strlen(stamp))) {
            snprintf(out, 65, "%s", tab + 1);
            fclose(f);
            return;
        }
    }
    if (f) fclose(f);
    char bin[65] = "none", ver[4096];
    sha_file(real, bin);
    Args a = {0};
    for (int i = 0; i < cc->n; i++) add(&a, cc->v[i]);
    add(&a, "--version");
    run_capture(a.v, ver, sizeof ver);
    args_free(&a);
    Sha256 s;
    sha256_init(&s);
    sha_str(&s, "gamebuild-compiler 1"), sha_str(&s, bin), sha_str(&s, ver);
    if (ident && *ident) sha_str(&s, "packed");
    sha256_hex(&s, out);
    mkdirs(cache_root);
    if ((f = fopen(tsv, "ab"))) { fprintf(f, "%s\t%s\n", stamp, out); fclose(f); }
}
// environment variables a compiler or zig reads (set ones only, name=value)
static void compiler_env(char *out, size_t n) {
    static const char *const names[] = {"CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "LIBRARY_PATH",
        "COMPILER_PATH", "GCC_EXEC_PREFIX", "SOURCE_DATE_EPOCH", "CCC_OVERRIDE_OPTIONS", "ZIG_LIB_DIR", "ZIG_LIBC",
        "SDKROOT", "MACOSX_DEPLOYMENT_TARGET", NULL};
    size_t o = 0;
    out[0] = 0;
    for (int i = 0; names[i]; i++) {
        const char *v = getenv(names[i]);
        if (v) o += (size_t)snprintf(out + o, o < n ? n - o : 0, "%s=%s\n", names[i], v);
    }
}

// LRU prune of <cache>/<target>: newest two libraries kept; then the oldest files not used by this run go until the
// folder is under cap bytes. Skipped (not waited for) when another build holds the folder's lock.
typedef struct { char *path; unsigned long long size; double mtime; bool lib, used; } CFile;
static CFile *g_cf;
static int g_ncf, g_capcf;
static bool cf_cb(const char *p, unsigned long long size, double mtime, bool dir, void *ctx) {
    (void)ctx;
    if (dir || strstr(p, ".tmp")) return true;
    if (g_ncf == g_capcf) g_capcf = g_capcf ? 2 * g_capcf : 1024, g_cf = (CFile *)realloc(g_cf, sizeof *g_cf * (size_t)g_capcf);
    CFile *c = &g_cf[g_ncf++];
    c->path = strdup(p), c->size = size, c->mtime = mtime;
    c->lib = strstr(p, "/lib/") && strstr(p, ".so"), c->used = false;
    return true;
}
static int cf_cmp(const void *a, const void *b) {
    double x = ((const CFile *)a)->mtime, y = ((const CFile *)b)->mtime;
    return x < y ? -1 : x > y;
}
static void cache_prune(Cache *c, unsigned long long cap, int *removed, unsigned long long *size_after) {
    *removed = 0, *size_after = 0;
    char lk[MAXP + 16];
    snprintf(lk, sizeof lk, "%s/.lock", c->dir);
    int fd = gbos_lock_open(lk);
    if (fd < 0 || gbos_lock(fd, GBOS_LOCK_EX | GBOS_LOCK_NB) != 0) { if (fd >= 0) close(fd); return; }
    g_ncf = 0;
    const char *subs[] = {"obj", "man", "lib", NULL};
    for (int i = 0; subs[i]; i++) {
        char d[MAXP + 8];
        snprintf(d, sizeof d, "%s/%s", c->dir, subs[i]);
        if (is_dir(d)) gbos_walk(d, cf_cb, NULL);
    }
    qsort(g_cf, (size_t)g_ncf, sizeof *g_cf, cf_cmp);
    qsort(c->used_files.v, (size_t)c->used_files.n, sizeof *c->used_files.v, str_cmp);
    for (int i = 0; i < g_ncf; i++) {
        const char *key = g_cf[i].path;
        if (c->used_files.n && bsearch(&key, c->used_files.v, (size_t)c->used_files.n, sizeof *c->used_files.v, str_cmp))
            g_cf[i].used = true;
    }
    unsigned long long total = 0;
    int libs = 0;
    for (int i = 0; i < g_ncf; i++) total += g_cf[i].size;
    for (int i = g_ncf - 1; i >= 0; i--)  // (newest first: libraries past the second go)
        if (g_cf[i].lib && ++libs > 2 && !g_cf[i].used && unlink(g_cf[i].path) == 0) total -= g_cf[i].size, g_cf[i].path[0] = 0, (*removed)++;
    for (int i = 0; i < g_ncf && total > cap; i++) {  // (oldest use first)
        if (!g_cf[i].path[0] || g_cf[i].used) continue;
        if (unlink(g_cf[i].path) == 0) total -= g_cf[i].size, (*removed)++;
    }
    for (int i = 0; i < g_ncf; i++) free(g_cf[i].path);
    *size_after = total;
    close(fd);
}

// ------------------------------------------------------------------ generator modules
typedef struct {
    char name[64], base[32], nso[MAXP], out[MAXP], log[MAXP];
    bool hle;
    double weight;
    GbosProc pid;
    int exit;          // -1 running
    int files, queued; // chunk files complete / put in units
    bool table;
    unsigned long long ci, n;
    unsigned long long code_in;   // the module's code in the dump: the NSO text segment (its file size if not an NSO)
    unsigned long long obj_bytes; // its compiled objects so far (bytes)
    int units, units_done;        // its units known so far / compiled
} Gen;

// a module's code size: the NSO header's text segment size (u32 LE at 0x18), else the file's size
static unsigned long long module_code_bytes(const char *path) {
    unsigned char h[0x40];
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(h, 1, sizeof h, f);
    fclose(f);
    if (n == sizeof h && !memcmp(h, "NSO0", 4))
        return (unsigned long long)h[0x18] | (unsigned long long)h[0x19] << 8 | (unsigned long long)h[0x1a] << 16 | (unsigned long long)h[0x1b] << 24;
    return fsize(path);
}
// a unit's object is in place (compiled or taken from the cache): count its size for its module and the total
static void unit_out(Gen *gens, const Unit *u, unsigned long long *total) {
    unsigned long long b = fsize(u->obj);
    *total += b;
    if (u->gen >= 0) gens[u->gen].obj_bytes += b, gens[u->gen].units_done++;
}
// `code module=<name> mod_in=B mod_out=B mod_units=D/N out=B`: the module compiling now (the last one a compile started
// for; "-" before the first), its code in the dump, its objects so far, and all objects so far (CONTRACTS r7)
static void emit_code(const Gen *gens, int cur, unsigned long long total) {
    char a[96], b[64], c[64], d[64], e[64];
    const Gen *g = cur >= 0 ? &gens[cur] : NULL;
    emit("code", kv(a, sizeof a, "module", "%s", g ? g->name : "-"), kv(b, sizeof b, "mod_in", "%llu", g ? g->code_in : 0),
         kv(c, sizeof c, "mod_out", "%llu", g ? g->obj_bytes : 0), kv(d, sizeof d, "mod_units", "%d/%d", g ? g->units_done : 0, g ? g->units : 0),
         kv(e, sizeof e, "out", "%llu", total), NULL);
}

static void read_gen_log(Gen *g) {  // the generator's "<name>: progress <done>/<all> files <n>" lines (stderr)
    FILE *f = fopen(g->log, "rb");
    if (!f) return;
    static char buf[1 << 16];
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, size > (long)sizeof buf - 1 ? size - (long)sizeof buf + 1 : 0, SEEK_SET);
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    const char *last = NULL;
    for (const char *p = strstr(buf, ": progress "); p; p = strstr(p + 1, ": progress ")) last = p;
    unsigned long long ci, all;
    int files;
    if (last && sscanf(last, ": progress %llu/%llu files %d", &ci, &all, &files) == 3) {
        g->ci = ci, g->n = all;
        if (files > g->files) g->files = files;
    }
}

static bool word_in(const char *list, const char *w) {
    char b[1024];
    snprintf(b, sizeof b, "%s", list);
    char *save = NULL;
    for (char *t = strtok_r(b, " ,", &save); t; t = strtok_r(NULL, " ,", &save))
        if (!strcmp(t, w)) return true;
    return false;
}
static double weight_of(const Profile *p, const char *m, int nmods) {
    char b[512];
    snprintf(b, sizeof b, "%s", p->weights);
    char *save = NULL;
    for (char *t = strtok_r(b, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
        char *c = strchr(t, ':');
        if (c && (size_t)(c - t) == strlen(m) && !strncmp(t, m, strlen(m))) return atof(c + 1);
    }
    return 1.0 / nmods;
}

// ------------------------------------------------------------------ options
typedef struct {
    const char *profile, *dump, *work, *out, *id, *jobs, *target, *cpu_level, *builder, *debug, *pack, *cache, *cache_mb;
    const char *toolchains;
    const char *cpu, *cpumap, *check_cpu;
    bool probe;
    bool resume, keep_work;
} Opts;

static void usage(void) {
    fprintf(stderr,
            "usage: gamebuild --profile <gamebuild.profile> --dump <dir> --work <dir> --out <lib> --id <GAMELIB_ID>\n"
            "       [--jobs N|auto|quiet|fastest] [--target <triple>] [--cpu-level v2|v3] [--builder <dir>]\n"
            "       [--resume] [--progress <pipe>] [--debug none|lines|full] [--keep-work] [--cache <dir>|none] [--cache-mb N]\n"
            "       [--toolchains <dir>|none]   (the shared compiler store; default: one per user)\n"
            "       [--cpu auto|generic] [--cpumap <file>]   (default auto; with --cpu-level: generic)\n"
            "       gamebuild --probe [--cpumap <file>] | --check-cpu <lib> [--cpumap <file>]\n"
            "exit: 0 ok, 2 stopped, 3 input problem, 4 tool missing, 5 build failed, 6 out of space, 7 not enough memory,\n"
            "      8 CPU below the support floor\n");
}

static const char *host_triple(void) { return gbos_host_triple(); }

// the builder folder: --builder, NXGLUE_DEBUG_TEST=gamebuild.builder, else the folder above this tool (builder/bin/gamebuild)
static void find_builder(const Opts *o, char *out, size_t n) {
    const char *e = nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.builder");
    if (o->builder) snprintf(out, n, "%s", o->builder);
    else if (e && *e) snprintf(out, n, "%s", e);
    else {
        char d[MAXP], up[MAXP];
        dirname_of(g_self, d, sizeof d);
        dirname_of(d, up, sizeof up);
        char z[MAXP + 16], zp[MAXP + 16];
        snprintf(z, sizeof z, "%s/zig", up), snprintf(zp, sizeof zp, "%s/%s", up, gbos_zig_pack());  // (unpacked or packed)
        snprintf(out, n, "%s", is_dir(z) || exists(zp) ? up : d);
    }
}

// ------------------------------------------------------------------ the shared compiler store (zig-store, owner 12-05)
// Every port ships its packed zig ({builder}/zig.tar.xz, zig-pack; Windows kits zig.zip: gbos_zig_pack). The first build on a machine unpacks it ONCE into a
// per-user store that every port shares; later builds (any port, any update that ships the same archive) run the compiler
// from there: no unpack, no second copy. No download: a port only ever installs the archive it ships.
//   where  --toolchains <dir> | NXGLUE_DEBUG_TEST=gamebuild.toolchains ("none": off) | a builder folder named .nxbuilder (the boards' shared
//          ports/.nxbuilder): NO store (owner 12-06 "as today": each build unpacks its packed zig into its work folder and
//          deletes it at the end, success, failure or stop; a store an earlier version made there is removed) | Linux ${XDG_DATA_HOME:-~/.local/share}/nxglue/toolchains |
//          macOS ~/Library/Application Support/nxglue/toolchains | Windows %LOCALAPPDATA%/nxglue/toolchains (gbos_user_data)
//   key    the content: zig-<zig version>-<host>-<16 hex of the archive's sha256> (builder.sh packs reproducibly, so the
//          same trimmed tree = the same archive = the same key); <entry>/.nxglue-toolchain names the full sha256
//   install under <store>/.locks/<key16>.lock (flock, exclusive): unpacked into <store>/.tmp-<key16>-<pid>, checked, renamed
//          to the entry; a second build that starts at the same time waits for it and then uses the entry
//   use    a build holds its entry's lock shared while it runs; refs/<port> (one per data folder: the out library's
//          folder) names the entry its last finished build used
//   prune  after a finished build: refs whose data folder is gone are dropped; entries no ref names and nobody holds are
//          removed (safe: every port ships its own archive, so the worst case is one unpack on its next build)
//   else   the store can't be made / written / has no room / the unpack there fails -> the build unpacks into its work
//          folder (zig-pack step 1), with the same exit codes
static void rm_tree(const char *dir);
static int store_lock(const char *store, const char *key16, int how, double wait_s);
// a store the first zig-store version made under a board's <builder>/toolchains: only what that code created, and only
// when no build holds an entry; the folder goes when it is empty
static void legacy_store_remove(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *nm = e->d_name;
        if (strncmp(nm, "zig-", 4) && strncmp(nm, ".tmp-", 5) && strncmp(nm, ".trash-", 7) && strcmp(nm, "refs") &&
            strcmp(nm, "archives.tsv"))
            continue;
        char q[MAXP + 300];
        snprintf(q, sizeof q, "%s/%s", dir, nm);
        if (!strncmp(nm, "zig-", 4) && strlen(nm) > 16) {   // (held by a running build of the old kind: left)
            int fd = store_lock(dir, nm + strlen(nm) - 16, GBOS_LOCK_EX, 0);
            if (fd < 0) continue;
            rm_tree(q);
            close(fd);
        } else if (is_dir(q)) rm_tree(q);
        else unlink(q);
    }
    closedir(d);
    { char lk[MAXP + 32]; snprintf(lk, sizeof lk, "%s/.locks", dir); if (is_dir(lk)) rm_tree(lk); }   // (last: removing entries takes locks)
    rmdir(dir);   // (only when empty: anything else in it is not ours)
}
static void store_root(const char *opt, const char *builder, char *out, size_t n, bool *board) {
    out[0] = 0;
    *board = false;
    const char *e = opt ? opt : nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.toolchains");
    if (e && !strcmp(e, "none")) return;
    if (e && *e) { snprintf(out, n, "%s", e); return; }
    char rb[MAXP];
    if (builder && *builder && gbos_realpath(builder, rb, sizeof rb)) {
        const char *b = strrchr(rb, '/');
        if (b && !strcmp(b + 1, ".nxbuilder") && gbos_can_write(rb)) {
            char old[MAXP + 16];
            snprintf(old, sizeof old, "%s/toolchains", rb);
            legacy_store_remove(old);
            *board = true;
            return;
        }
    }
    char ud[MAXP];
    gbos_user_data(ud, sizeof ud);  // (Linux ${XDG_DATA_HOME:-~/.local/share}, macOS ~/Library/Application Support, Windows %LOCALAPPDATA%)
    if (ud[0] && gbos_is_abs(ud)) snprintf(out, n, "%s/nxglue/toolchains", ud);
}
// the archive's sha256, remembered in <store>/archives.tsv by file identity (one 40 MB read per port update)
static bool archive_sha(const char *archive, const char *store, char out[65]) {
    char real[MAXP], stamp[MAXP + 200], tsv[MAXP + 32], line[MAXP + 300];
    if (!gbos_realpath(archive, real, sizeof real)) return false;
    file_stamp(real, stamp, sizeof stamp);
    snprintf(tsv, sizeof tsv, "%s/archives.tsv", store);
    FILE *f = fopen(tsv, "rb");
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *tab = strrchr(line, '\t');
        if (tab && strlen(tab + 1) == 64 && (size_t)(tab - line) == strlen(stamp) && !strncmp(line, stamp, strlen(stamp))) {
            snprintf(out, 65, "%s", tab + 1);
            fclose(f);
            return true;
        }
    }
    if (f) fclose(f);
    if (!sha_file(real, out)) return false;
    if ((f = fopen(tsv, "ab"))) { fprintf(f, "%s\t%s\n", stamp, out); fclose(f); }
    return true;
}
// the zig version from {builder}/VERSION ("zig = 0.17.0"); "x" when it is not there
static void builder_zig_version(const char *builder, char *out, size_t n) {
    char p[MAXP + 16], line[256];
    snprintf(out, n, "x");
    snprintf(p, sizeof p, "%s/VERSION", builder);
    FILE *f = fopen(p, "rb");
    while (f && fgets(line, sizeof line, f)) {
        char k[64], v[64];
        if (sscanf(line, " %63[^= ] = %63s", k, v) == 2 && !strcmp(k, "zig")) {
            size_t j = 0;
            for (const char *c = v; *c && j + 1 < n; c++)
                if ((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || *c == '.' || *c == '-' || *c == '+')
                    out[j++] = *c;
            out[j] = 0;
            if (!j) snprintf(out, n, "x");
            break;
        }
    }
    if (f) fclose(f);
}
// flock with a deadline that a stop ends: the fd, -1 (no lock), -2 (stopped)
static int store_lock(const char *store, const char *key16, int how, double wait_s) {
    char p[MAXP + 64];
    snprintf(p, sizeof p, "%s/.locks/%s.lock", store, key16);
    int fd = gbos_lock_open(p);
    if (fd < 0) return -1;
    double t0 = now_s();
    for (;;) {
        if (gbos_lock(fd, how | GBOS_LOCK_NB) == 0) return fd;
        if (errno != EWOULDBLOCK && errno != EINTR) break;
        if (g_stop) { close(fd); return -2; }
        if (now_s() - t0 >= wait_s) break;
        gbos_sleep_ms(100);
    }
    close(fd);
    return -1;
}
// the packed compiler into <dir>/zig (gbos_unpack_argv: POSIX xz | tar, else tar -J; Windows tar.exe on the zip).
// 0 ok, -2 stopped, else the exit (or 1: no zig/zig after it)
static int unpack_zig(const char *archive, const char *dir, const char *log) {
    char *ua[16];
    gbos_unpack_argv(archive, dir, ua, 16);
    GbosProc up = spawn(ua, log, NULL);
    int ur = up > 0 ? wait_kid(up) : 127;
    if (ur == -2) return -2;
    char fl[MAXP + 32], zz[MAXP + 32];
    snprintf(fl, sizeof fl, "%s/.unpack-failed", dir), snprintf(zz, sizeof zz, "%s/zig/zig", dir);
    if (ur != 0) return ur;
    return exists(fl) || !gbos_can_run(zz) ? 1 : 0;
}
static bool entry_complete(const char *entry, const char *sha) {
    char p[MAXP + 32], t[1024], want[80];
    snprintf(p, sizeof p, "%s/zig/zig", entry);
    if (!gbos_can_run(p)) return false;
    snprintf(p, sizeof p, "%s/.nxglue-toolchain", entry);
    if (!read_small(p, t, sizeof t)) return false;
    snprintf(want, sizeof want, "sha256 = %s\n", sha);
    return strstr(t, want) != NULL;
}
// the store entry for this archive (installed now if needed): 0 = entry in out and *lockfd held shared for the build,
// -1 = no store (the caller unpacks into the work folder), -2 = stopped
static int store_use(const char *store, const char *archive, const char *builder, char *out, size_t n, int *lockfd) {
    out[0] = 0, *lockfd = -1;
    char p[MAXP + 32], sha[65], ver[64], key16[17], name[160];
    snprintf(p, sizeof p, "%s/.locks", store);
    if (mkdirs(store) != 0 || mkdirs(p) != 0 || !gbos_can_write(store)) {
        LOGF("compiler store %s: can't be made or written (%s); unpacking into the work folder", store, strerror(errno));
        return -1;
    }
    if (!archive_sha(archive, store, sha)) { LOGF("compiler store: can't read %s; unpacking into the work folder", archive); return -1; }
    snprintf(key16, sizeof key16, "%.16s", sha);
    builder_zig_version(builder, ver, sizeof ver);
    const char *host = host_triple();
    snprintf(name, sizeof name, "zig-%s-%s-%s", ver, host[0] ? host : "host", key16);
    snprintf(out, n, "%s/%s", store, name);
    // (the same archive with another VERSION text: an entry ending in this key is the same compiler)
    if (!exists(out)) {
        DIR *d = opendir(store);
        struct dirent *e;
        size_t kl = strlen(key16);
        while (d && (e = readdir(d))) {
            size_t l = strlen(e->d_name);
            if (!strncmp(e->d_name, "zig-", 4) && l > kl + 1 && e->d_name[l - kl - 1] == '-' && !strcmp(e->d_name + l - kl, key16)) {
                snprintf(out, n, "%s/%s", store, e->d_name);
                break;
            }
        }
        if (d) closedir(d);
    }
    int fd = store_lock(store, key16, GBOS_LOCK_SH, 1200);
    if (fd == -2) return -2;
    if (fd >= 0 && entry_complete(out, sha)) {
        *lockfd = fd;
        LOGF("compiler: shared store %s (unpacked already: no unpack)", out);
        emit("note", "zig=store", NULL);
        return 0;
    }
    if (fd >= 0) close(fd);
    // install: one build per key at a time; a build that waited here finds the entry made
    fd = store_lock(store, key16, GBOS_LOCK_EX, 1200);
    if (fd == -2) return -2;
    if (fd < 0) { LOGF("compiler store: no lock on %s; unpacking into the work folder", key16); out[0] = 0; return -1; }
    if (entry_complete(out, sha)) {
        gbos_lock(fd, GBOS_LOCK_SH), *lockfd = fd;
        LOGF("compiler: shared store %s (unpacked by another build: no unpack)", out);
        emit("note", "zig=store", NULL);
        return 0;
    }
    snprintf(out, n, "%s/%s", store, name);
    {   // leftovers of this key: a stopped or killed install, an entry with no marker
        DIR *d = opendir(store);
        struct dirent *e;
        char pre[40];
        snprintf(pre, sizeof pre, ".tmp-%s-", key16);
        while (d && (e = readdir(d)))
            if (!strncmp(e->d_name, pre, strlen(pre))) { char q[MAXP + 300]; snprintf(q, sizeof q, "%s/%s", store, e->d_name); rm_tree(q); }
        if (d) closedir(d);
        if (exists(out)) rm_tree(out);
    }
    struct stat ps;
    long need = stat(archive, &ps) == 0 ? (long)((5 * (unsigned long long)ps.st_size) >> 20) + 16 : 1024, fr = free_mb(store);
    if (fr >= 0 && fr < need) {
        LOGF("compiler store %s: %ld MB free, %ld MB needed; unpacking into the work folder", store, fr, need);
        close(fd), out[0] = 0;
        return -1;
    }
    char tmp[MAXP + 64], log[MAXP + 64];
    snprintf(tmp, sizeof tmp, "%s/.tmp-%s-%ld", store, key16, gbos_pid());
    snprintf(log, sizeof log, "%s/.locks/%s.unpack.log", store, key16);
    if (mkdirs(tmp) != 0) { LOGF("compiler store: can't make %s; unpacking into the work folder", tmp); close(fd), out[0] = 0; return -1; }
    emit("note", "zig=unpack", NULL);
    double t0 = now_s();
    int ur = unpack_zig(archive, tmp, log);
    if (ur == -2) { rm_tree(tmp), close(fd), out[0] = 0; return -2; }
    char man[MAXP + 64], text[MAXP + 600], ms[48];
    snprintf(man, sizeof man, "%s/.nxglue-toolchain", tmp);
    snprintf(text, sizeof text, "toolchain = zig\nversion = %s\nhost = %s\nsha256 = %s\nfrom = %s\nunpack_ms = %.0f\n", ver,
             host[0] ? host : "host", sha, archive, 1000.0 * (now_s() - t0));
    if (ur != 0 || !write_file_atomic(man, text) || !gbos_rename(tmp, out)) {
        LOGF("compiler store: unpacking %s into %s failed (exit %d; %s); unpacking into the work folder", archive, store, ur, log);
        rm_tree(tmp), close(fd), out[0] = 0;
        return -1;
    }
    gbos_lock(fd, GBOS_LOCK_SH), *lockfd = fd;
    LOGF("compiler: unpacked %s into the shared store %s in %.1f s", archive, out, now_s() - t0);
    emit("note", kv(ms, sizeof ms, "zig_unpack_ms", "%.0f", 1000.0 * (now_s() - t0)), "zig=store", NULL);
    return 0;
}
// after a finished build: refs/<port> = the entry this build used; drop refs of data folders that are gone; remove
// entries no ref names that no build holds
static void store_after(const char *store, const char *entry, const char *out_lib) {
    char rd[MAXP + 16], od[MAXP], rp[MAXP + 64], key[65], text[MAXP + 200];
    snprintf(rd, sizeof rd, "%s/refs", store);
    if (mkdirs(rd) != 0) return;
    dirname_of(out_lib, od, sizeof od);
    Sha256 s;
    sha256_init(&s), sha_str(&s, od), sha256_hex(&s, key);
    const char *en = strrchr(entry, '/');
    en = en ? en + 1 : entry;
    snprintf(rp, sizeof rp, "%s/%.16s", rd, key);
    snprintf(text, sizeof text, "%s\t%s\n", en, od);
    write_file_atomic(rp, text);
    // names in use
    char **keep = NULL;
    int nk = 0, ck = 0;
    DIR *d = opendir(rd);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char q[MAXP + 300], t[MAXP + 200];
        snprintf(q, sizeof q, "%s/%s", rd, e->d_name);
        if (!read_small(q, t, sizeof t)) continue;
        t[strcspn(t, "\r\n")] = 0;
        char *tab = strchr(t, '\t');
        if (!tab) continue;
        *tab = 0;
        if (!is_dir(tab + 1)) { unlink(q), LOGF("compiler store: %s is gone; its reference (%s) dropped", tab + 1, t); continue; }
        if (nk == ck) ck = ck ? 2 * ck : 8, keep = realloc(keep, (size_t)ck * sizeof *keep);
        keep[nk++] = strdup(t);
    }
    if (d) closedir(d);
    d = opendir(store);
    while (d && (e = readdir(d))) {
        const char *nm = e->d_name;
        bool tmp = !strncmp(nm, ".tmp-", 5), trash = !strncmp(nm, ".trash-", 7);
        if (strncmp(nm, "zig-", 4) && !tmp && !trash) continue;
        bool used = false;
        for (int i = 0; i < nk && !used; i++) used = !strcmp(keep[i], nm);
        if (used || !strcmp(nm, en)) continue;
        char q[MAXP + 300], k16[17] = "";
        snprintf(q, sizeof q, "%s/%s", store, nm);
        if (trash) { rm_tree(q); continue; }
        size_t l = strlen(nm);
        if (tmp && l >= 5 + 16) snprintf(k16, sizeof k16, "%.16s", nm + 5);
        else if (!tmp && l > 16) snprintf(k16, sizeof k16, "%s", nm + l - 16);
        if (!k16[0]) continue;
        int fd = store_lock(store, k16, GBOS_LOCK_EX, 0);   // (held: a build uses or installs it; left for the next prune)
        if (fd < 0) continue;
        char tr[MAXP + 340];
        snprintf(tr, sizeof tr, "%s/.trash-%s-%ld", store, nm, gbos_pid());
        if (gbos_rename(q, tr)) {
            rm_tree(tr);
            if (!tmp) LOGF("compiler store: removed %s (no installed port uses it)", nm);
        }
        close(fd);
    }
    if (d) closedir(d);
    for (int i = 0; i < nk; i++) free(keep[i]);
    free(keep);
}

// the compiler: profile cc (default {builder}/zig/zig cc); zig gets an explicit target (its own libc headers)
typedef struct { Args cc; bool zig; } Compiler;
static void compiler_args(const Compiler *c, Args *a) {
    for (int i = 0; i < c->cc.n; i++) add(a, c->cc.v[i]);
}

static void add_cflags(Args *a, const Compiler *c, const char *flags) {
    Args w = {0};
    add_words(&w, flags);
    for (int i = 0; i < w.n; i++) {
        // zig cc reads -march=<cpu> with its own CPU names (x86_64_v3) and takes "-<feature>" off the end, so
        // x86-64-v3 would be CPU "x86": pass it as -mcpu with the zig name (as the port tool it started from did)
        // AArch64 -march=armv8.N-a[+f...] (the floor flags, CP_FLOOR_A64_CFLAGS) is zig's
        // -mcpu=generic+v8_Na[+f...], with clang's fp16 = zig's fullfp16
        int maj = 0, mnr = 0, used = 0;
        if (c->zig && sscanf(w.v[i], "-march=armv%d.%d-a%n", &maj, &mnr, &used) == 2 && used > 0 &&
            (w.v[i][used] == 0 || w.v[i][used] == '+')) {
            char cpu[200];
            int k = snprintf(cpu, sizeof cpu, "-mcpu=generic+v%d_%da", maj, mnr);
            for (const char *f = w.v[i] + used; *f == '+' && k < (int)sizeof cpu - 1;) {
                const char *e = strchr(f + 1, '+');
                size_t fl = e ? (size_t)(e - f - 1) : strlen(f + 1);
                bool fp16 = fl == 4 && !strncmp(f + 1, "fp16", 4);
                k += snprintf(cpu + k, sizeof cpu - (size_t)k, "+%.*s", fp16 ? 8 : (int)fl, fp16 ? "fullfp16" : f + 1);
                f = e ? e : f + 1 + fl;
            }
            add(a, cpu);
        } else if (c->zig && !strncmp(w.v[i], "-march=", 7)) {
            char cpu[160];
            snprintf(cpu, sizeof cpu, "-mcpu=%s", w.v[i] + 7);
            for (char *ch = cpu + 6; *ch; ch++) if (*ch == '-') *ch = '_';
            add(a, cpu);
        } else add(a, w.v[i]);
    }
    args_free(&w);
}

// ------------------------------------------------------------------ the CPU probe (cpuprobe.h)
static void cpumap_path(const Opts *o, char *out, size_t n) {  // --cpumap, else <builder>/cpumap.tsv
    if (o->cpumap) { snprintf(out, n, "%s", o->cpumap); return; }
    char b[MAXP];
    find_builder(o, b, sizeof b);
    snprintf(out, n, "%s/cpumap.tsv", b);
}
// <lib>.cpu: what the library was built for (written before <lib>.id, the commit mark)
static bool cpu_file_read(const char *lib, char *mode, char *probe, char *flags, char *needs, size_t n) {
    char p[MAXP + 8], line[4096];
    snprintf(p, sizeof p, "%s.cpu", lib);
    FILE *f = fopen(p, "r");
    mode[0] = probe[0] = flags[0] = needs[0] = 0;
    if (!f) return false;
    bool ok = fgets(line, sizeof line, f) && !strncmp(line, "gamebuild-cpu 1", 15);
    while (ok && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *sp = strchr(line, ' ');
        const char *v = sp ? sp + 1 : "";
        if (sp) *sp = 0;
        if (!strcmp(line, "mode")) snprintf(mode, n, "%s", v);
        else if (!strcmp(line, "probe")) snprintf(probe, n, "%s", v);
        else if (!strcmp(line, "flags")) snprintf(flags, n, "%s", v);
        else if (!strcmp(line, "needs")) snprintf(needs, n, "%s", v);
    }
    fclose(f);
    return ok;
}
static int cpu_cmd(const Opts *o) {
    char map[MAXP], probe[2048];
    cpumap_path(o, map, sizeof map);
    cp_probe(probe, sizeof probe);
    CpuPick k;
    cp_pick(probe, map, true, &k);
    if (o->probe) {
        printf("probe %s\nflags %s\nneeds %s\ntune %s\nwhy %s\nmap %s\n", k.probe, k.flags, k.needs, k.tune, k.why, map);
        char fm[512], fmsg[700];
        if (cp_floor_met(probe, fm, sizeof fm, fmsg, sizeof fmsg)) printf("floor ok %s\n", !strcmp(k.arch, "aarch64") ? CP_FLOOR_A64_NAME : CP_FLOOR_X86_NAME);
        else printf("floor below %s missing %s\n", !strcmp(k.arch, "aarch64") ? CP_FLOOR_A64_NAME : CP_FLOOR_X86_NAME, fm);
        return 0;
    }
    char mode[2048], sp[2048], sf[2048], sn[2048], miss[768];
    if (!cpu_file_read(o->check_cpu, mode, sp, sf, sn, sizeof sp) || strcmp(mode, "auto")) {
        printf("ok generic build\n");
        return 0;
    }
    if (!cp_needs_met(probe, sn, miss, sizeof miss)) { printf("unsafe needs %s\n", miss); return 11; }
    if (strcmp(sf, k.flags)) { printf("stale built %s, now %s\n", sf[0] ? sf : "generic", k.flags[0] ? k.flags : "generic"); return 10; }
    printf("ok %s\n", sf[0] ? sf : "generic");
    return 0;
}
static bool cpu_word(const char *w) { return !strncmp(w, "-mcpu=", 6) || !strncmp(w, "-march=", 7) || !strncmp(w, "-mtune=", 7); }

// ------------------------------------------------------------------ main
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--child")) return gbos_child_main(argc, argv);
    g_t0 = now_s();
    gbos_self_exe(argv[0], g_self, sizeof g_self);

    Opts o = {0};
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
#define OPT(flag, field) else if (!strcmp(a, flag)) { if (!v) { usage(); return EX_INPUT; } o.field = v; i++; }
        if (!strcmp(a, "--resume")) o.resume = true;
        else if (!strcmp(a, "--keep-work")) o.keep_work = true;
        else if (!strcmp(a, "--progress")) {  // (the caller's named pipe: POSIX FIFO, Windows \\.\pipe\...; or a file)
            if (!v) { usage(); return EX_INPUT; }
            if ((g_pfd = gbos_progress_open(v)) < 0) LOGF("progress pipe %s: can't open it (%s); progress goes to the log only", v, strerror(errno));
            i++;
        }
        OPT("--profile", profile) OPT("--dump", dump) OPT("--work", work) OPT("--out", out) OPT("--id", id)
        OPT("--jobs", jobs) OPT("--target", target) OPT("--cpu-level", cpu_level) OPT("--builder", builder)
        OPT("--debug", debug) OPT("--pack", pack) OPT("--cache", cache) OPT("--cache-mb", cache_mb) OPT("--toolchains", toolchains)
        OPT("--cpu", cpu) OPT("--cpumap", cpumap) OPT("--check-cpu", check_cpu)
        else if (!strcmp(a, "--probe")) o.probe = true;
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) { usage(); return 0; }
        else if (!strcmp(a, "--version")) { printf("gamebuild %s\n", GAMEBUILD_VERSION); return 0; }
        else { fprintf(stderr, "gamebuild: unknown argument %s\n", a); usage(); return EX_INPUT; }
#undef OPT
    }
    if (o.probe || o.check_cpu) return cpu_cmd(&o);
    if (o.cpu && strcmp(o.cpu, "generic") && strcmp(o.cpu, "auto")) { fprintf(stderr, "gamebuild: --cpu generic or auto\n"); return EX_INPUT; }
    if (o.cpu && !strcmp(o.cpu, "auto") && o.cpu_level) { fprintf(stderr, "gamebuild: --cpu auto and --cpu-level: one of them\n"); return EX_INPUT; }
    // owner 11-27 (cpumap-use): the on-device build uses this CPU to the full by default. No --cpu = auto, unless
    // --cpu-level picks a level by hand (then generic + that level, as before). Builds for another --target, with
    // another compiler than the builder's zig, or on an unknown CPU stay generic (cp_pick); the buildbox and gate builds
    // do not run gamebuild (ports build their game code with make), so they stay generic.
    if (!o.cpu) o.cpu = o.cpu_level ? "generic" : "auto";
    gbos_on_stop(&g_stop);  // (TERM / INT / HUP, the app's death: stop as on a cancel; objects kept)
    emit("nxp", GAMEBUILD_VERSION, NULL);
    char why[2048] = "", b1[256], b2[256], b3[256], b4[256], b5[256];
#define FAIL(code, phase, ...) do { snprintf(why, sizeof why, __VA_ARGS__); emit("fail", phase, why, NULL); LOGF("failed (%s): %s", phase, why); rc = code; goto out; } while (0)
    int rc = 0;
    // (`out` reads these: set before the first FAIL)
    char zig_store[MAXP] = "", zig_entry[MAXP] = "";
    int zig_lock = -1;
    bool zig_board = false;   // boards (.nxbuilder): the unpacked compiler is a temp of this build, deleted at the end
    bool cc_android = false;  // an Android target: bionic comes from {builder}/sysroot (ZIG_LIBC), zig has no copy
    Profile P;
    Units units = {0};
    Gen gens[16];
    int ngen = 0;
    char work[MAXP] = "", out_lib[MAXP] = "", out_id[MAXP] = "";
    bool work_made = false;

    if (o.pack) FAIL(EX_INPUT, "input", "--pack: device packs are not built yet (deferred)");
    if (!o.profile || !o.dump || !o.work || !o.out || !o.id) { usage(); FAIL(EX_INPUT, "input", "--profile, --dump, --work, --out and --id are required"); }
    if ((rc = profile_load(o.profile, &P, why, sizeof why))) { emit("fail", "input", why, NULL); LOGF("%s", why); goto out; }
    find_builder(&o, P.builder, sizeof P.builder);
    if (P.id[0] && strcmp(P.id, o.id)) FAIL(EX_INPUT, "input", "the build profile is for game code %s, the app needs %s", P.id, o.id);
    if (!is_dir(o.dump)) FAIL(EX_INPUT, "input", "no game files folder %s", o.dump);
    static char dump_abs[MAXP];
    if (gbos_realpath(o.dump, dump_abs, sizeof dump_abs)) o.dump = dump_abs;  // (the tool works inside the work folder)

    // the tools
    Args gen_cmd = {0};
    cmd_of(&P, P.generator, &gen_cmd);
    if (gen_cmd.n == 0 || !gbos_can_run(gen_cmd.v[0]))
        FAIL(EX_TOOL, "input", "the game code generator is missing (%s)", gen_cmd.n ? gen_cmd.v[0] : "none");
    Compiler C = {0};
    // the packed compiler (zig-pack, owner 12-05): a builder folder may ship zig as {builder}/zig.tar.xz instead of the
    // unpacked {builder}/zig/ (55 MB instead of ~240 MB on disk). It is unpacked into the work folder when the build
    // starts (<work>/zig, below) and goes with the work folder when the build ends. Default compiler only.
    char zig_pack[MAXP] = "";
    if (!P.cc[0]) {
        char zp[MAXP + 16];
        snprintf(zp, sizeof zp, "%s/zig/zig", P.builder);
        if (!gbos_can_run(zp)) {
            snprintf(zig_pack, sizeof zig_pack, "%s/%s", P.builder, gbos_zig_pack());
            if (!exists(zig_pack)) zig_pack[0] = 0;
        }
    }
    {
        Args cc = {0};
        cmd_of(&P, P.cc[0] ? P.cc : "{builder}/zig/zig cc", &cc);
        if (zig_pack[0] && cc.n) LOGF("compiler: %s (packed: unpacked once into the shared compiler store, else into the work folder)", zig_pack);
        else if (cc.n == 0 || !gbos_can_run(cc.v[0])) FAIL(EX_TOOL, "input", "the compiler is missing (%s)", cc.n ? cc.v[0] : "none");
        const char *base = strrchr(cc.v[0], '/');
        base = base ? base + 1 : cc.v[0];
        C.zig = (!strcmp(base, "zig") || !strcmp(base, "zig.exe")) && cc.n > 1 && !strcmp(cc.v[1], "cc");
        const char *target = o.target ? o.target : P.target[0] ? P.target : host_triple();
        for (int i = 0; i < cc.n; i++) add(&C.cc, cc.v[i]);
        if (C.zig && target[0]) add(&C.cc, "-target"), add(&C.cc, target);
        // Android: zig links static by default when it has no libc of its own for the target; bionic is shared-only
        if (C.zig && strstr(target, "-android")) cc_android = true, add(&C.cc, "-dynamic");
        else if (!C.zig && o.target) { char t[200]; snprintf(t, sizeof t, "--target=%s", o.target); add(&C.cc, t); }
        // zig cc picks a build mode from -O: -O1 and up define NDEBUG, -O0 turns UBSan on (runtime linked). gcc/clang and
        // the make build (shared/zig-cc) do neither: the same two flags go first, so a profile -DNDEBUG / -fsanitize= still wins
        if (C.zig) add(&C.cc, "-UNDEBUG"), add(&C.cc, "-fno-sanitize=undefined");
        args_free(&cc);
    }
    char entry[MAXP], hle[MAXP] = "", hle_keep[MAXP] = "";
    // The port's hand-written instruction patches (glgen --patches, one per file: `patches = a.tsv [b_local.tsv]`, the
    // order mk/guestlifter.mk passes them). The A32 lane (generator `glgen a32`) has no patch table and no --no-patches.
    bool gen_a32 = gen_cmd.n > 1 && !strcmp(gen_cmd.v[1], "a32");
    char patches[4][MAXP];
    int npatches = 0;
    if (P.patches[0] && strcmp(P.patches, "none")) {
        if (gen_a32) FAIL(EX_INPUT, "input", "patches = %s: the A32 generator has no patch table (only patches = none)", P.patches);
        Args pw = {0};
        add_words(&pw, P.patches);
        if (pw.n > 4) { args_free(&pw); FAIL(EX_INPUT, "input", "patches: at most 4 files (%d given)", pw.n); }
        for (int i = 0; i < pw.n; i++) {
            path_of(&P, pw.v[i], patches[npatches], sizeof patches[0]);
            if (!exists(patches[npatches])) {
                char miss[MAXP];
                snprintf(miss, sizeof miss, "%s", patches[npatches]);
                args_free(&pw);
                FAIL(EX_TOOL, "input", "the game code patch file is missing (%s)", miss);
            }
            npatches++;
        }
        args_free(&pw);
    }
    path_of(&P, P.entry, entry, sizeof entry);
    if (!exists(entry)) FAIL(EX_TOOL, "input", "the game code entry file is missing (%s)", entry);
    if (P.hle[0]) {
        path_of(&P, P.hle, hle, sizeof hle);
        if (!exists(hle)) FAIL(EX_TOOL, "input", "the HLE list is missing (%s)", hle);
    }
    if (P.hle_keep[0]) {  // (the names of the HLE list whose lifted body is kept: glgen --hle-keep, guest-lifter CONTRACTS r18)
        if (!hle[0]) FAIL(EX_TOOL, "input", "hle_keep without an hle list");
        path_of(&P, P.hle_keep, hle_keep, sizeof hle_keep);
        if (!exists(hle_keep)) FAIL(EX_TOOL, "input", "the HLE keep list is missing (%s)", hle_keep);
    }
    // SDK binding (r11): the profile enables it with sdk_bind (anything but off); sdkbind then runs before the generator
    bool sdk_on = P.sdk_bind[0] && strcmp(P.sdk_bind, "off");
    Args sb_cmd = {0};
    char sb_prof[MAXP] = "", sdkdir[MAXP + 32] = "", sb_thunks[MAXP + 64] = "";
    if (sdk_on) {
        cmd_of(&P, P.sdkbind[0] ? P.sdkbind : "{builder}/bin/sdkbind", &sb_cmd);
        if (sb_cmd.n == 0 || !gbos_can_run(sb_cmd.v[0])) FAIL(EX_TOOL, "input", "sdk_bind is on and the SDK bind tool is missing (%s)", sb_cmd.n ? sb_cmd.v[0] : "none");
        path_of(&P, P.sdkbind_profile, sb_prof, sizeof sb_prof);
        if (!P.sdkbind_profile[0] || !exists(sb_prof)) FAIL(EX_TOOL, "input", "sdk_bind is on and sdkbind_profile is missing (%s)", sb_prof);
    }
    // the compile flags: profile cflags (+ the CPU level's), -I for each include folder, debug info
    char cflags[4096];
    snprintf(cflags, sizeof cflags, "%s", P.cflags);
    if (o.cpu_level) {
        const char *extra = !strcmp(o.cpu_level, "v2") ? P.cflags_v2 : !strcmp(o.cpu_level, "v3") ? P.cflags_v3 : NULL;
        if (!extra) FAIL(EX_INPUT, "input", "--cpu-level %s: v2 or v3", o.cpu_level);
        if (extra[0]) { size_t l = strlen(cflags); snprintf(cflags + l, sizeof cflags - l, " %s", extra); }
    }
    // --cpu auto: this machine's probe -> flags (the builder's cpumap.tsv); they replace the profile's -mcpu/-march/-mtune.
    // Only for a build for this machine (no --target other than the host's).
    {  // owner 11-27: a build for this machine below the support floor (cpuprobe.h cp_floor_met) is refused before anything starts,
       // whatever --cpu / --cpu-level say (no fallback build at v2 / v8.0). Builds for another arch are not judged here.
        const char *tt = o.target ? o.target : P.target[0] ? P.target : host_triple();
        char ta[32], probe[2048], fm[512], fmsg[700];
        snprintf(ta, sizeof ta, "%.*s", (int)strcspn(tt, "-"), tt);
#if defined(__x86_64__)
        const char *ha = "x86_64";
#elif defined(__aarch64__)
        const char *ha = "aarch64";
#else
        const char *ha = "";
#endif
        if (!strcmp(ta, ha)) {
            cp_probe(probe, sizeof probe);
            if (!cp_floor_met(probe, fm, sizeof fm, fmsg, sizeof fmsg)) FAIL(EX_CPU, "cpu", "%s (probe %s)", fmsg, probe);
        }
    }
    CpuPick cpk;
    memset(&cpk, 0, sizeof cpk);
    bool cpu_auto = o.cpu && !strcmp(o.cpu, "auto"), cpu_here = false;  // (cpu_here: the probe applied to this machine)
    if (cpu_auto) {
        char map[MAXP], probe[2048];
        cpumap_path(&o, map, sizeof map);
        cp_probe(probe, sizeof probe);
        const char *tt = o.target ? o.target : P.target[0] ? P.target : host_triple();
        char ta[32];
        snprintf(ta, sizeof ta, "%.*s", (int)strcspn(tt, "-"), tt);
#if defined(__x86_64__)
        const char *ha = "x86_64";
#elif defined(__aarch64__)
        const char *ha = "aarch64";
#else
        const char *ha = "";
#endif
        if (strcmp(ta, ha)) {
            snprintf(cpk.probe, sizeof cpk.probe, "%s", probe), snprintf(cpk.why, sizeof cpk.why, "generic: a %s build on another machine", ta);
        } else cp_pick(probe, map, C.zig, &cpk), cpu_here = C.zig;
        if (cpk.flags[0]) {
            Args w = {0};
            add_words(&w, cflags);
            size_t l = 0;
            for (int i = 0; i < w.n; i++) if (!cpu_word(w.v[i])) l += (size_t)snprintf(cflags + l, l < sizeof cflags ? sizeof cflags - l : 0, "%s%s", l ? " " : "", w.v[i]);
            args_free(&w);
            if (l < sizeof cflags) snprintf(cflags + l, sizeof cflags - l, " %s", cpk.flags);
        }
        LOGF("cpu: %s; flags %s (probe %s)", cpk.why, cpk.flags[0] ? cpk.flags : "the profile's", cpk.probe);
        emit("note", kv(b1, sizeof b1, "cpu", "%s", cpk.flags[0] ? "probed" : "generic"), kv(b2, sizeof b2, "cpu_flags", "%s", cpk.flags), NULL);
    }
    {
        char inc[4 * MAXP];
        snprintf(inc, sizeof inc, "%s", P.include);
        char *save = NULL;
        for (char *t = strtok_r(inc, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
            char d[MAXP];
            path_of(&P, t, d, sizeof d);
            if (!is_dir(d)) FAIL(EX_TOOL, "input", "the game code headers are missing (%s)", d);
            size_t l = strlen(cflags);
            snprintf(cflags + l, sizeof cflags - l, " -I%s", d);
        }
        const char *dbg = o.debug ? o.debug : nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.debug");
        if (C.zig) {  // zig cc puts full debug info in every object by default: players get none
            size_t l = strlen(cflags);
            snprintf(cflags + l, sizeof cflags - l, " %s", dbg && !strcmp(dbg, "full") ? "-g" : dbg && !strcmp(dbg, "lines") ? "-gline-tables-only" : "-g0");
        }
    }

    // the modules present in the dump (in the library table order of the profile)
    {
        char mods[1024];
        snprintf(mods, sizeof mods, "%s", P.modules);
        int nm = 0;
        for (char *c = mods; *c; c++) nm += *c == '@';
        char *save = NULL;
        for (char *t = strtok_r(mods, " ", &save); t && ngen < 16; t = strtok_r(NULL, " ", &save)) {
            char *at = strchr(t, '@');
            if (!at) FAIL(EX_INPUT, "input", "profile modules: %s is not name@0xBASE", t);
            *at = 0;
            Gen *g = &gens[ngen];
            memset(g, 0, sizeof *g);
            snprintf(g->name, sizeof g->name, "%s", t);
            snprintf(g->base, sizeof g->base, "%s", at + 1);
            snprintf(g->nso, sizeof g->nso, "%s/%s/%s", o.dump, P.exefs, t);
            if (!exists(g->nso)) {
                if (word_in(P.optional, t)) { LOGF("module %s: not in the game files (optional)", t); continue; }
                FAIL(EX_INPUT, "input", "the game files have no %s/%s", P.exefs, t);
            }
            g->hle = word_in(P.hle_modules, t) && hle[0];
            g->weight = weight_of(&P, t, nm);
            g->exit = -1;
            g->code_in = module_code_bytes(g->nso);
            ngen++;
        }
    }
    char modules_def[512];
    {
        int n = snprintf(modules_def, sizeof modules_def, "-DGAMELIB_MODULES=");
        for (int i = 0; i < ngen; i++) n += snprintf(modules_def + n, sizeof modules_def - (size_t)n, "%sX(%s)", i ? " " : "", gens[i].name);
    }

    // the work folder, the build key (what every object depends on besides its own C)
    if (!gbos_realpath(o.work, work, sizeof work)) {
        if (mkdirs(o.work) != 0) FAIL(EX_INPUT, "input", "can't make the work folder %s: %s", o.work, strerror(errno));
        work_made = true;
        if (!gbos_realpath(o.work, work, sizeof work)) FAIL(EX_INPUT, "input", "work folder %s", o.work);
    }
    if (!work_is_ours(work)) FAIL(EX_INPUT, "input", "%s is not a gamebuild work folder (no .gamebuild-work in it, not empty)", work);
    // the packed compiler runs from the shared store (zig-store: unpacked once per machine, store_use), else from the work
    // folder (unpacked below). Its path is part of the build key, the same each build of one archive.
    if (zig_pack[0]) {
        store_root(o.toolchains, P.builder, zig_store, sizeof zig_store, &zig_board);
        if (zig_store[0]) {
            int sr = store_use(zig_store, zig_pack, P.builder, zig_entry, sizeof zig_entry, &zig_lock);
            if (sr == -2) goto stopped;
            if (sr != 0) zig_entry[0] = 0;
        }
        char zb[MAXP + 16];
        if (zig_entry[0]) snprintf(zb, sizeof zb, "%s/zig/zig", zig_entry);
        else snprintf(zb, sizeof zb, "%s/zig/zig", work);
        free(C.cc.v[0]);
        C.cc.v[0] = strdup(zb);
    }
    {
        char od[MAXP];
        dirname_of(o.out, od, sizeof od);
        mkdirs(od);
        char rd[MAXP];
        if (!gbos_realpath(od, rd, sizeof rd)) FAIL(EX_INPUT, "input", "output folder %s", od);
        const char *b = strrchr(o.out, '/');
        snprintf(out_lib, sizeof out_lib, "%s/%s", rd, b ? b + 1 : o.out);
        snprintf(out_id, sizeof out_id, "%s.id", out_lib);
    }
    char build_key[65];
    {
        Sha256 s;
        sha256_init(&s);
        char sdk_part[700];
        snprintf(sdk_part, sizeof sdk_part, "sdkbind %s|%s|%u|%s", P.sdk_bind, P.sdk_bind_deny, P.sdk_keep, P.sdk_include);
        const char *parts[] = {"gamebuild " GAMEBUILD_VERSION, P.genargs, cflags, modules_def, sdk_part, NULL};  // (no GAMELIB_ID)
        for (int i = 0; parts[i]; i++) sha256_add(&s, parts[i], strlen(parts[i])), sha256_add(&s, "\n", 1);
        for (int i = 0; i < C.cc.n; i++) sha256_add(&s, C.cc.v[i], strlen(C.cc.v[i])), sha256_add(&s, " ", 1);
        char sz[64];
        snprintf(sz, sizeof sz, "\n%llu", fsize(zig_pack[0] ? zig_pack : C.cc.v[0]));  // (another compiler: other objects)
        sha256_add(&s, sz, strlen(sz));
        sha256_hex(&s, build_key);
    }
    {
        char kp[MAXP], old[128];
        snprintf(kp, sizeof kp, "%s/build.key", work);
        bool same = read_small(kp, old, sizeof old) && !strcmp(old, build_key);
        if (!o.resume || !same) {
            if (o.resume) LOGF("resume: the build key changed, starting over");
            rm_sub(work, "obj"), rm_sub(work, "gen"), rm_sub(work, "log"), rm_sub(work, "zig-cache"), rm_sub(work, "cache");
            emit("note", "resume=0", NULL);
        } else {
            rm_sub(work, "gen"), rm_sub(work, "log");  // (the generator writes the C again; objects are kept)
            emit("note", "resume=1", NULL);
        }
        char m[MAXP];
        snprintf(m, sizeof m, "%s/.gamebuild-work", work);
        if (!exists(m)) write_file_atomic(m, "gamebuild work folder: deleted after a finished build\n");
        char s1[MAXP], s2[MAXP], s3[MAXP];
        snprintf(s1, sizeof s1, "%s/obj", work), snprintf(s2, sizeof s2, "%s/gen", work), snprintf(s3, sizeof s3, "%s/log", work);
        mkdirs(s1), mkdirs(s2), mkdirs(s3);
        if (!write_file_atomic(kp, build_key)) FAIL(EX_SPACE, "input", "can't write in %s", work);
        // stale partial objects of a stopped run
        DIR *d = opendir(s1);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)))
                if (strstr(e->d_name, ".part")) { char q[MAXP + 300]; snprintf(q, sizeof q, "%s/%s", s1, e->d_name); unlink(q); }
            closedir(d);
        }
    }
    (void)work_made;
    if (zig_pack[0] && !zig_entry[0]) {  // the packed compiler -> <work>/zig (kept for a resume of the same archive; else unpacked again)
        char stamp[256], zd[MAXP + 16], zt[MAXP + 16], mk[MAXP + 32], got[256], ul[MAXP + 32], pst[200];
        if (!gbos_stamp(zig_pack, pst, sizeof pst)) FAIL(EX_TOOL, "input", "the compiler is missing (%s)", zig_pack);
        snprintf(stamp, sizeof stamp, "zig-pack 2 %s", pst);
        snprintf(zd, sizeof zd, "%s/zig", work), snprintf(zt, sizeof zt, "%s/zig.unpack", work);
        snprintf(mk, sizeof mk, "%s/.unpacked-from", zd), snprintf(ul, sizeof ul, "%s/log/zig-unpack.log", work);
        if (read_small(mk, got, sizeof got) && !strcmp(got, stamp) && gbos_can_run(C.cc.v[0])) {
            LOGF("compiler: unpacked already (%s)", zd);
        } else {
            rm_sub(work, "zig"), rm_sub(work, "zig.unpack");
            // room: the unpacked tree is ~4.5x the archive (xz); with the work folder's own need on top
            long need = (long)((5 * fsize(zig_pack)) >> 20) + (long)P.work_mb, fw0 = free_mb(work);
            if (fw0 >= 0 && fw0 < need)
                FAIL(EX_SPACE, "input", "not enough disk space in %s: %ld MB free, %ld MB needed (the compiler is unpacked there)", work, fw0, need);
            emit("note", "zig=unpack", NULL);
            if (mkdirs(zt) != 0) FAIL(EX_SPACE, "input", "can't make %s: %s", zt, strerror(errno));
            double t0 = now_s();
            int ur = unpack_zig(zig_pack, zt, ul);
            if (ur == -2) goto stopped;
            if (ur != 0)
                FAIL(EX_TOOL, "input", "can't unpack the compiler %s (exit %d; %s)", zig_pack, ur, ul);
            char from[MAXP + 32];
            snprintf(from, sizeof from, "%s/zig", zt);
            if (!gbos_rename(from, zd)) FAIL(EX_SPACE, "input", "can't move the unpacked compiler to %s: %s", zd, strerror(errno));
            rm_sub(work, "zig.unpack");
            if (!write_file_atomic(mk, stamp)) FAIL(EX_SPACE, "input", "can't write in %s", zd);
            char ms[48];
            LOGF("compiler: unpacked %s in %.1f s", zig_pack, now_s() - t0);
            emit("note", kv(ms, sizeof ms, "zig_unpack_ms", "%.0f", 1000.0 * (now_s() - t0)), NULL);
        }
    }

    // the object cache: --cache, NXGLUE_DEBUG_TEST=gamebuild.cache, else <the library's folder>/.nxbuilder/cache (the port's data
    // root: portable installs keep it next to the game); "none" = inside the work folder (gone after success)
    Cache K;
    memset(&K, 0, sizeof K);
    const char *target_name = o.target ? o.target : P.target[0] ? P.target : host_triple();
    char cache_root[MAXP];
    {
        const char *cr = o.cache ? o.cache : nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.cache");
        bool none = cr && !strcmp(cr, "none");
        if (none) snprintf(cache_root, sizeof cache_root, "%s/cache", work);
        else if (cr && *cr) snprintf(cache_root, sizeof cache_root, "%s", cr);
        else {
            char od[MAXP];
            dirname_of(out_lib, od, sizeof od);
            snprintf(cache_root, sizeof cache_root, "%s/.nxbuilder/cache", od);
        }
        if (mkdirs(cache_root) != 0) FAIL(EX_INPUT, "input", "can't make the object cache %s: %s", cache_root, strerror(errno));
        char rc_[MAXP];
        if (gbos_realpath(cache_root, rc_, sizeof rc_)) snprintf(cache_root, sizeof cache_root, "%s", rc_);
        char tn[128];
        snprintf(tn, sizeof tn, "%s", target_name[0] ? target_name : "host");
        for (char *ch = tn; *ch; ch++) if (*ch == '/' || *ch == ' ') *ch = '_';
        snprintf(K.dir, sizeof K.dir, "%s/%s", cache_root, tn);
        mkdirs(K.dir);
        compiler_identity(&C.cc, zig_pack, cache_root, K.compiler);
        size_t l = 0;
        for (int i = 1; i < C.cc.n; i++) l += (size_t)snprintf(K.ccargs + l, l < sizeof K.ccargs ? sizeof K.ccargs - l : 0, "%s ", C.cc.v[i]);
        compiler_env(K.env, sizeof K.env);
        if (cpu_auto && cpk.flags[0]) {  // (the objects are for this probe: the key holds it, not only the flags)
            size_t e = strlen(K.env);
            snprintf(K.env + e, sizeof K.env - e, "cpu %s\n", cpk.probe);
        }
        if (strstr(cflags, "native")) {  // (-march=native / -mcpu=native: the objects depend on this CPU)
            FILE *ci = fopen("/proc/cpuinfo", "rb");
            char line[4096];
            bool m = false, fl = false;
            while (ci && fgets(line, sizeof line, ci) && !(m && fl)) {
                if (!m && !strncmp(line, "model name", 10)) m = true;
                else if (!fl && (!strncmp(line, "flags", 5) || !strncmp(line, "Features", 8))) fl = true;
                else continue;
                size_t e = strlen(K.env);
                snprintf(K.env + e, sizeof K.env - e, "%s", line);
            }
            if (ci) fclose(ci);
        }
        char inc[4 * MAXP];
        snprintf(inc, sizeof inc, "%s", P.include);
        char *save = NULL;
        l = 0;
        for (char *t = strtok_r(inc, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
            char d[MAXP];
            path_of(&P, t, d, sizeof d);
            l += (size_t)snprintf(K.incdirs + l, l < sizeof K.incdirs ? sizeof K.incdirs - l : 0, "%s ", d);
        }
        LOGF("object cache %s (compiler %.16s)", K.dir, K.compiler);
        emit("note", kv(b1, sizeof b1, "cache", "%s", none ? "none" : K.dir), NULL);
    }
    if (chdir(work) != 0) FAIL(EX_INPUT, "input", "work folder %s: %s", work, strerror(errno));

    // guards: memory and disk (device facts), then the job count
    long mem = mem_available_mb();
    int cores = ncores();
    bool passive = passive_soc();
    if (mem >= 0 && mem < (long)P.ram_floor_mb)
        FAIL(EX_RAM, "input", "not enough free memory: %ld MB, this game needs %u MB to build", mem, P.ram_floor_mb);
    long fw = free_mb(work), fo;
    {
        char od[MAXP];
        dirname_of(out_lib, od, sizeof od);
        fo = free_mb(od);
    }
    if (fw >= 0 && fw < (long)P.work_mb) FAIL(EX_SPACE, "input", "not enough disk space in %s: %ld MB free, %u MB needed", work, fw, P.work_mb);
    if (fo >= 0 && fo < (long)(2 * P.lib_mb)) FAIL(EX_SPACE, "input", "not enough disk space for the game code: %ld MB free, %u MB needed", fo, 2 * P.lib_mb);
    int jobs_max;  // what the RAM allows
    {
        long by_ram = mem < 0 ? cores : (mem - 1536) / (long)(P.ram_per_job_mb ? P.ram_per_job_mb : 1024);
        if (by_ram < 1) by_ram = 1;
        const char *j = o.jobs ? o.jobs : "auto";
        int want;
        if (!strcmp(j, "auto")) want = passive && cores > 4 ? 4 : cores;
        else if (!strcmp(j, "quiet")) want = cores / 2 > 0 ? cores / 2 : 1;
        else if (!strcmp(j, "fastest")) want = cores;
        else if (atoi(j) > 0) want = atoi(j);
        else FAIL(EX_INPUT, "input", "--jobs %s: a number, auto, quiet or fastest", j);
        if (want > 64) want = 64;
        jobs_max = want < by_ram ? want : (int)by_ram;
        LOGF("jobs %d (%s; %d cores, %ld MB available, %u MB a job%s)", jobs_max, j, cores, mem, P.ram_per_job_mb, passive ? ", passively cooled SoC" : "");
        emit("note", kv(b1, sizeof b1, "jobs", "%d", jobs_max), kv(b2, sizeof b2, "cores", "%d", cores),
             kv(b3, sizeof b3, "mem_mb", "%ld", mem), kv(b4, sizeof b4, "passive", "%d", passive), NULL);
    }
    int temp_hi = nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.temp_high") ? atoi(nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.temp_high")) : 80;
    int temp_lo = nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.temp_low") ? atoi(nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.temp_low")) : 70;
    double temp_step_s = nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.temp_step_s") ? atof(nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.temp_step_s")) : 15.0;

    unlink(out_id);  // (the old library is never taken for this build's while it runs)
    char zc[MAXP];
    snprintf(zc, sizeof zc, "%s/zig-cache", work);
    // Android: the kit's NDK sysroot (builder.sh android: sysroot/ + libc-aarch64.txt, paths relative to sysroot/) as
    // zig's libc file, written with absolute paths into the work folder
    char zlibc[MAXP] = "";
    if (cc_android) {
        char tmpl[MAXP], line[MAXP * 2], text[MAXP * 8] = "";
        snprintf(tmpl, sizeof tmpl, "%s/sysroot/libc-aarch64.txt", P.builder);
        FILE *f = fopen(tmpl, "r");
        if (!f) FAIL(EX_TOOL, "input", "Android target, but the builder has no NDK sysroot (%s)", tmpl);
        size_t tl = 0;
        while (fgets(line, sizeof line, f) && tl < sizeof text - 1) {
            char *eq = strchr(line, '=');
            if (eq && !strncmp(eq + 1, "usr/", 4)) tl += (size_t)snprintf(text + tl, sizeof text - tl, "%.*s=%s/sysroot/%s", (int)(eq - line), line, P.builder, eq + 1);
            else tl += (size_t)snprintf(text + tl, sizeof text - tl, "%s", line);
        }
        fclose(f);
        snprintf(zlibc, sizeof zlibc, "%s/libc.txt", work);
        if (tl >= sizeof text || !write_file_atomic(zlibc, text)) FAIL(EX_TOOL, "input", "can't write %s", zlibc);
    }
    const char *cc_env[] = {"ZIG_GLOBAL_CACHE_DIR", zc, "ZIG_LOCAL_CACHE_DIR", zc, zlibc[0] ? "ZIG_LIBC" : NULL, zlibc, NULL};
    const char *gen_env[] = {"PYTHONDONTWRITEBYTECODE", "1", NULL};
    char mainlog[MAXP];
    snprintf(mainlog, sizeof mainlog, "%s/log", work);
    emit("log", mainlog, NULL);
    LOGF("generator %s, compiler %s%s, target %s, work %s, out %s, id %s", gen_cmd.v[0], C.cc.v[0], C.zig ? " cc" : "",
         o.target ? o.target : P.target[0] ? P.target : host_triple(), work, out_lib, o.id);
    {  // the instruction set target as the compiler gets it: the triple + the CPU words after add_cflags (zig's names)
        Args w = {0};
        add_cflags(&w, &C, cflags);
        char cpu[600], tb[200], cb[620];
        size_t l = 0;
        cpu[0] = 0;
        for (int i = 0; i < w.n; i++)
            if (cpu_word(w.v[i]) && l < sizeof cpu) l += (size_t)snprintf(cpu + l, sizeof cpu - l, "%s%s", l ? " " : "", w.v[i]);
        args_free(&w);
        emit("isa", kv(tb, sizeof tb, "triple", "%s", o.target ? o.target : P.target[0] ? P.target : host_triple()),
             kv(cb, sizeof cb, "cpu", "%s", cpu[0] ? cpu : "default"), NULL);
        LOGF("isa: %s %s", tb + 7, cpu[0] ? cpu : "(compiler default)");
    }

    // 0. sdkbind (r11): its outputs (hle-<module>.txt, thunks.c, ...) are inputs of the generator and of the units
    char sdk_flags[sizeof cflags + 4 * MAXP + 32], sdk_cflags[sizeof cflags + 4 * MAXP + 16];
    snprintf(sdk_cflags, sizeof sdk_cflags, "%s", cflags);
    if (sdk_on) {
        snprintf(sdkdir, sizeof sdkdir, "%s/sdkbind.local", work);
        rm_sub(work, "sdkbind.local");
        mkdirs(sdkdir);
        emit("phase", "read", "Reading the game code", NULL);
        char slog[MAXP + 32];
        snprintf(slog, sizeof slog, "%s/log/sdkbind.log", work);
        char exefs_dir[MAXP + 300];
        snprintf(exefs_dir, sizeof exefs_dir, "%s/%s", o.dump, P.exefs);
        Args a = {0};
        for (int k = 0; k < sb_cmd.n; k++) add(&a, sb_cmd.v[k]);
        add(&a, "--profile"), add(&a, sb_prof), add(&a, "--exefs"), add(&a, exefs_dir), add(&a, "--out"), add(&a, sdkdir);
        add(&a, "--sdk-bind"), add(&a, P.sdk_bind);
        if (P.sdk_bind_deny[0]) add(&a, "--deny"), add(&a, P.sdk_bind_deny);
        if (P.sdk_keep) add(&a, "--keep");
        GbosProc sp = spawn(a.v, slog, gen_env);
        args_free(&a);
        int sr = sp > 0 ? wait_kid(sp) : 255;
        if (sr == -2) goto stopped;
        if (sr != 0) {
            char last[400];
            log_tail(slog, last, sizeof last);
            emit("log", slog, NULL);
            FAIL(EX_BUILD, "read", "sdkbind failed (exit %d): %s", sr, last);
        }
        snprintf(sb_thunks, sizeof sb_thunks, "%s/thunks.c", sdkdir);
        if (!exists(sb_thunks)) FAIL(EX_BUILD, "read", "sdkbind wrote no thunks.c");
        char inc[4 * MAXP];
        snprintf(inc, sizeof inc, "%s", P.sdk_include);
        char *sv = NULL;
        for (char *t = strtok_r(inc, " ", &sv); t; t = strtok_r(NULL, " ", &sv)) {
            char d[MAXP];
            path_of(&P, t, d, sizeof d);
            if (!is_dir(d)) FAIL(EX_TOOL, "input", "the SDK thunk headers are missing (%s)", d);
            size_t l = strlen(sdk_cflags);
            snprintf(sdk_cflags + l, sizeof sdk_cflags - l, " -I%s", d);
        }
        LOGF("sdkbind: %s, plan in %s", P.sdk_bind, sdkdir);
    }
    snprintf(sdk_flags, sizeof sdk_flags, "%s -MD", sdk_cflags);

    // 1. the generator, every module at once; their finished files compile while it goes on
    emit("phase", "read", "Reading the game code", NULL);
    emit("step", "Reading the game code", NULL);
    double t_read0 = now_s(), t_read1 = 0, t_comp0 = 0, t_comp1 = 0, t_link0 = 0;
    for (int i = 0; i < ngen; i++) {
        Gen *g = &gens[i];
        snprintf(g->out, sizeof g->out, "%s/gen/%s", work, g->name);
        snprintf(g->log, sizeof g->log, "%s/log/gen_%s.log", work, g->name);
        Args a = {0};
        for (int k = 0; k < gen_cmd.n; k++) add(&a, gen_cmd.v[k]);
        add(&a, g->name), add(&a, g->nso), add(&a, g->base), add(&a, g->out);
        if (g->hle) add(&a, "--hle"), add(&a, hle);
        if (g->hle && hle_keep[0]) add(&a, "--hle-keep"), add(&a, hle_keep);
        if (sdk_on) {  // the names sdkbind binds in this module (a second --hle list; --hle-keep for dual builds)
            char sbh[MAXP + 96];
            snprintf(sbh, sizeof sbh, "%s/hle-%s.txt", sdkdir, g->name);
            if (exists(sbh)) {
                add(&a, "--hle"), add(&a, sbh);
                if (P.sdk_keep) add(&a, "--hle-keep"), add(&a, sbh);
            }
        }
        add_words(&a, P.genargs);
        for (int k = 0; k < npatches; k++) add(&a, "--patches"), add(&a, patches[k]);
        if (!npatches && !gen_a32 && !strcmp(P.patches, "none")) add(&a, "--no-patches");
        g->pid = spawn(a.v, g->log, gen_env);
        args_free(&a);
        if (g->pid <= 0) FAIL(EX_TOOL, "read", "the game code generator didn't start");
    }

    int units_done = 0, units_reused = 0, nrun = 0, limit = jobs_max;
    unsigned long long done_bytes = 0;
    unsigned long long out_bytes = 0, last_code_out = ~0ull;  // compiled objects so far (the `code` line)
    int cur_gen = -1, last_code_gen = -2;
    double last_code_emit = 0;
    double rate = 0;  // bytes of C per second per job (EWMA over finished units)
    double last_emit = 0, last_guard = 0, last_temp_change = 0, last_note = 0;
    unsigned long long last_done_emit = ~0ull;
    int shown_pm = 0, temp = -1;
    bool mem_low = false, compile_phase = false;
    bool link_reused = false;
    char entry_extra[600], unit_flags[sizeof cflags + 16];
    snprintf(unit_flags, sizeof unit_flags, "%s -MD", cflags);
    snprintf(entry_extra, sizeof entry_extra, "%s", modules_def);
    Unit *eu = add_unit(&units, work, entry, "gamelib_entry", false);
    eu->entry = true;
    int tui = -1;
    if (sdk_on) {  // thunks.c stays where sdkbind wrote it (never unlinked); compiled with its own -I, keyed by its C
        Unit *tu = add_unit(&units, work, sb_thunks, "sdkbind_thunks", false);
        snprintf(tu->rel, sizeof tu->rel, "sdkbind.local/thunks.c");
        tu->sdk = true;
        tui = units.n - 1;
    }

    while (!g_stop) {
        double t = now_s();
        // generator progress, newly finished files
        bool gens_done = true;
        double gen_frac = 0, wsum = 0;
        for (int i = 0; i < ngen; i++) {
            Gen *g = &gens[i];
            if (g->exit < 0) {
                read_gen_log(g);
                int r = poll_kid(g->pid);
                if (r >= 0) {
                    g->exit = r;
                    read_gen_log(g);
                    if (r != 0) {
                        char last[400];
                        log_tail(g->log, last, sizeof last);
                        emit("log", g->log, NULL);
                        FAIL(EX_BUILD, "read", "the generator failed on %s (exit %d): %s", g->name, r, last);
                    }
                    // the chunk files on disk count too: the A32 lane (glgen a32) prints no "progress ... files N"
                    // lines (only "wrote N chunks"), so without this its chunks were never compiled
                    for (char cs[MAXP];; g->files++) {
                        snprintf(cs, sizeof cs, "%s/%s_%03d.c", g->out, g->name, g->files);
                        if (!exists(cs)) break;
                    }
                    LOGF("generator %s done: %d files", g->name, g->files);
                }
            }
            if (g->exit != 0) gens_done = false;
            for (; g->queued < g->files; g->queued++) {
                char src[MAXP], stem[96];
                snprintf(stem, sizeof stem, "%s_%03d", g->name, g->queued);
                snprintf(src, sizeof src, "%s/%s.c", g->out, stem);
                add_unit(&units, work, src, stem, true)->gen = i, g->units++;
            }
            if (g->exit == 0 && !g->table) {
                char src[MAXP], stem[96];
                snprintf(stem, sizeof stem, "%s_table", g->name);
                snprintf(src, sizeof src, "%s/%s.c", g->out, stem);
                if (!exists(src)) FAIL(EX_BUILD, "read", "the generator wrote no %s_table.c", g->name);
                add_unit(&units, work, src, stem, true)->gen = i, g->units++;
                g->table = true;
            }
            gen_frac += g->weight * (g->exit == 0 ? 1.0 : g->n ? (double)g->ci / (double)g->n : 0);
            wsum += g->weight;
        }
        if (wsum > 0) gen_frac /= wsum;
        if (gens_done && !t_read1) {
            t_read1 = t;
            LOGF("generator finished: %d units", units.n);
        }

        // guards: temperature (one job less above temp_hi, one more below temp_lo), memory, disk
        if (t - last_guard >= 2.0) {
            last_guard = t;
            temp = max_temp_c();
            if (temp >= temp_hi && limit > 1 && t - last_temp_change >= temp_step_s) {
                limit--, last_temp_change = t;
                emit("note", kv(b1, sizeof b1, "temp", "%d", temp), kv(b2, sizeof b2, "jobs", "%d", limit), NULL);
                LOGF("%d C: %d jobs", temp, limit);
            } else if (temp >= 0 && temp < temp_lo && limit < jobs_max && t - last_temp_change >= temp_step_s) {
                limit++, last_temp_change = t;
                emit("note", kv(b1, sizeof b1, "temp", "%d", temp), kv(b2, sizeof b2, "jobs", "%d", limit), NULL);
                LOGF("%d C: %d jobs", temp, limit);
            }
            long m = mem_available_mb();
            if (m >= 0 && !mem_low && m < 768) { mem_low = true; emit("note", kv(b1, sizeof b1, "mem_mb", "%ld", m), "mem_low=1", NULL); LOGF("%ld MB free: no new compiles", m); }
            else if (mem_low && m >= 1536) { mem_low = false; emit("note", kv(b1, sizeof b1, "mem_mb", "%ld", m), "mem_low=0", NULL); }
            long f = free_mb(work);
            if (f >= 0 && f < 64) FAIL(EX_SPACE, "compile", "the disk is full (%ld MB free in %s)", f, work);
            if (t - last_note >= 30.0) {
                last_note = t;
                emit("note", kv(b1, sizeof b1, "temp", "%d", temp), kv(b2, sizeof b2, "jobs", "%d", limit),
                     kv(b3, sizeof b3, "mem_mb", "%ld", m), kv(b4, sizeof b4, "free_mb", "%ld", f), NULL);
            }
        }

        // compiles: queued units, the biggest first once the generator is done (shorter tail); the entry last
        int cap = mem_low ? (nrun > 0 ? nrun : 1) : limit;
        while (nrun < cap) {
            int pick = -1;
            for (int k = 1; k < units.n; k++) {
                if (units.u[k].state) continue;
                if (pick < 0) pick = k;
                if (!gens_done) break;
                if (units.u[k].bytes > units.u[pick].bytes) pick = k;
            }
            if (pick < 0) break;
            Unit *u = &units.u[pick];
            u->bytes = fsize(u->src);
            unit_key(u, &K, u->sdk ? sdk_flags : unit_flags);
            if (cache_take(&K, u)) {
                u->state = 2, units_done++, units_reused++, done_bytes += u->bytes;
                unit_out(gens, u, &out_bytes);
                if (u->gen >= 0) cur_gen = u->gen;
                if (u->generated) unlink(u->src);
                continue;
            }
            unlink(u->key_path), unlink(u->dep);
            char part[MAXP + 16];
            snprintf(part, sizeof part, "%s.%ld.part", u->obj, gbos_pid());
            Args a = {0};
            compiler_args(&C, &a);
            add_cflags(&a, &C, u->sdk ? sdk_cflags : cflags);  // (no GAMELIB_ID: generated code doesn't read it, and it would key every object)
            add(&a, "-MD"), add(&a, "-MF"), add(&a, u->dep);
            add(&a, "-c"), add(&a, u->rel), add(&a, "-o"), add(&a, part);
            u->pid = spawn(a.v, u->log, cc_env);
            args_free(&a);
            if (u->pid <= 0) FAIL(EX_TOOL, "compile", "the compiler didn't start");
            u->state = 1, u->started = t, nrun++;
            if (u->gen >= 0) cur_gen = u->gen;
            if (!compile_phase) {
                compile_phase = true, t_comp0 = t;
                emit("phase", "compile", "Recompiling the game code", NULL);
                emit("step", "Recompiling the game code", NULL);
            }
        }
        for (int k = 1; k < units.n; k++) {
            Unit *u = &units.u[k];
            if (u->state != 1) continue;
            int r = poll_kid(u->pid);
            if (r < 0) continue;
            nrun--;
            if (g_stop) break;
            char part[MAXP + 16];
            snprintf(part, sizeof part, "%s.%ld.part", u->obj, gbos_pid());
            if (r != 0) {
                char first[400];
                log_first_error(u->log, first, sizeof first);
                emit("log", u->log, NULL);
                unlink(part);
                FAIL(EX_BUILD, "compile", "%s.c: %s", u->stem, first);
            }
            if (!cache_put(&K, u, part)) FAIL(EX_SPACE, "compile", "can't keep %s.o", u->stem);
            u->state = 2, units_done++, done_bytes += u->bytes;
            unit_out(gens, u, &out_bytes);
            double el = t - u->started;
            if (el > 0.5 && u->bytes) {
                double r1 = (double)u->bytes / el;
                rate = rate > 0 ? 0.8 * rate + 0.2 * r1 : r1;
            }
            if (u->generated) unlink(u->src);  // (generated C, done with: not kept)
        }
        if (g_stop) break;
        bool all_done = gens_done && nrun == 0;
        for (int k = 1; k < units.n && all_done; k++) all_done = units.u[k].state == 2;
        if (all_done) break;

        // progress: bytes of C compiled (+ the running units' share), of all C (an estimate while the generator
        // still writes); permille = 0.15 x generator + 0.80 x compile (link = the rest), never backwards
        if (t - last_emit >= 0.5) {
            unsigned long long written = 0, inflight = 0;
            int running = 0;
            for (int k = 1; k < units.n; k++) {
                written += units.u[k].bytes;
                if (units.u[k].state == 1) {
                    running++;
                    double r1 = rate > 0 ? rate : 60000.0;
                    double est = (t - units.u[k].started) * r1, cap9 = 0.9 * (double)units.u[k].bytes;
                    inflight += (unsigned long long)(est < cap9 ? est : cap9);
                }
            }
            double est_total = gens_done ? (double)written : gen_frac > 0.02 ? (double)written / gen_frac : (double)P.c_bytes;
            if (est_total < (double)written) est_total = (double)written;
            double cf = est_total > 0 ? (double)(done_bytes + inflight) / est_total : 0;
            if (cf > 1) cf = 1;
            double f = 0.15 * gen_frac + 0.80 * cf;
            if (gen_frac == 0 && units_done == 0) f = 0.03 * ((t - t_read0) / (t - t_read0 + 20));
            int pm = (int)(f * 1000);
            if (pm > shown_pm) shown_pm = pm;
            emit("total", kv(b1, sizeof b1, "units", "%d", units.n), kv(b2, sizeof b2, "bytes", "%.0f", est_total),
                 kv(b3, sizeof b3, "final", "%d", gens_done), NULL);
            if (done_bytes + inflight != last_done_emit || t - last_emit >= 10.0) {
                emit("done", kv(b1, sizeof b1, "units", "%d", units_done), kv(b2, sizeof b2, "bytes", "%llu", done_bytes + inflight),
                     kv(b3, sizeof b3, "running", "%d", running), kv(b4, sizeof b4, "permille", "%d", shown_pm),
                     kv(b5, sizeof b5, "gen", "%d", (int)(gen_frac * 1000)), NULL);
                last_done_emit = done_bytes + inflight;
            }
            if (cur_gen != last_code_gen || out_bytes != last_code_out || t - last_code_emit >= 10.0) {
                emit_code(gens, cur_gen, out_bytes);
                last_code_gen = cur_gen, last_code_out = out_bytes, last_code_emit = t;
            }
            last_emit = t;
        }
        gbos_sleep_ms(50);
    }
    if (g_stop) goto stopped;
    t_comp1 = now_s();

    // 2. the entry (the modules' tables), then link
    t_link0 = now_s();
    emit("phase", "link", "Finishing", NULL);
    emit("step", "Finishing", NULL);
    if (shown_pm < 950) shown_pm = 950;
    {
        unsigned long long all = 0;
        for (int k = 1; k < units.n; k++) all += units.u[k].bytes;
        emit("total", kv(b1, sizeof b1, "units", "%d", units.n), kv(b2, sizeof b2, "bytes", "%llu", all), "final=1", NULL);
    }
    emit("done", kv(b1, sizeof b1, "units", "%d", units_done), kv(b2, sizeof b2, "bytes", "%llu", done_bytes), "running=1",
         kv(b4, sizeof b4, "permille", "%d", shown_pm), "gen=1000", NULL);
    {
        Unit *u = &units.u[0];
        char idd[200], eflags[sizeof cflags + 800];
        snprintf(idd, sizeof idd, "-DGAMELIB_ID=\"%s\"", o.id);
        snprintf(eflags, sizeof eflags, "%s %s %s", unit_flags, idd, entry_extra);
        unit_key(u, &K, eflags);
        if (!cache_take(&K, u)) {
            unlink(u->dep);
            char part[MAXP + 16];
            snprintf(part, sizeof part, "%s.%ld.part", u->obj, gbos_pid());
            Args a = {0};
            compiler_args(&C, &a);
            add_cflags(&a, &C, cflags);
            add(&a, idd), add(&a, modules_def), add(&a, "-MD"), add(&a, "-MF"), add(&a, u->dep);
            add(&a, "-c"), add(&a, u->src), add(&a, "-o"), add(&a, part);
            GbosProc p = spawn(a.v, u->log, cc_env);
            args_free(&a);
            int r = p > 0 ? wait_kid(p) : 255;
            if (r == -2) goto stopped;
            if (r != 0) {
                char first[400];
                log_first_error(u->log, first, sizeof first);
                emit("log", u->log, NULL);
                FAIL(EX_BUILD, "link", "gamelib_entry.c: %s", first);
            }
            if (!cache_put(&K, u, part)) FAIL(EX_SPACE, "link", "can't keep gamelib_entry.o");
        } else units_reused++;
        units_done++;
        unit_out(gens, u, &out_bytes);
        emit_code(gens, cur_gen, out_bytes);  // the final sizes (every object, the entry too)
    }
    {
        char rsp[MAXP], llog[MAXP], part[MAXP + 16];
        snprintf(rsp, sizeof rsp, "%s/link.rsp", work);
        snprintf(llog, sizeof llog, "%s/log/link.log", work);
        snprintf(part, sizeof part, "%s.part", out_lib);
        FILE *f = fopen(rsp, "wb");
        if (!f) FAIL(EX_SPACE, "link", "can't write %s", rsp);
        // a fixed order (entry, then each module's chunks and table in the profile's module order), whatever order
        // the generator wrote them in: the same dump and flags link the same library
        fprintf(f, "\"%s\"\n", units.u[0].obj);
        if (tui >= 0) fprintf(f, "\"%s\"\n", units.u[tui].obj);
        for (int i = 0; i < ngen; i++) {
            for (int c = 0; c < gens[i].files; c++) fprintf(f, "\"%s/obj/%s_%03d.o\"\n", work, gens[i].name, c);
            fprintf(f, "\"%s/obj/%s_table.o\"\n", work, gens[i].name);
        }
        fclose(f);
        // the link key: compiler, its words, the link flags, environment, the objects' keys in link order
        Sha256 ls;
        sha256_init(&ls);
        sha_str(&ls, "gamebuild-link 1"), sha_str(&ls, K.compiler), sha_str(&ls, K.ccargs), sha_str(&ls, P.link), sha_str(&ls, K.env);
        sha_str(&ls, units.u[0].key);
        if (tui >= 0) sha_str(&ls, units.u[tui].key);
        for (int i = 0; i < ngen; i++)
            for (int c = 0; c <= gens[i].files; c++) {
                char stem[96];
                if (c < gens[i].files) snprintf(stem, sizeof stem, "%s_%03d", gens[i].name, c);
                else snprintf(stem, sizeof stem, "%s_table", gens[i].name);
                for (int k = 1; k < units.n; k++)
                    if (!strcmp(units.u[k].stem, stem)) { sha_str(&ls, units.u[k].key); break; }
            }
        char lkey[65], lcache[MAXP + 200];
        sha256_hex(&ls, lkey);
        cache_path(&K, "lib", lkey, ".so", lcache, sizeof lcache);
        if (exists(lcache) && place_file(lcache, part, true)) {  // (a copy: the app's library never shares the cache's file)
            link_reused = true, cache_used(&K, lcache);
            K.used += fsize(lcache);
            LOGF("link: the same objects as a kept library (%.16s), not linked again", lkey);
        } else {
            Args a = {0};
            compiler_args(&C, &a);
            add_words(&a, P.link);
            char at[MAXP + 2];
            snprintf(at, sizeof at, "@%s", rsp);
            add(&a, "-o"), add(&a, part), add(&a, at);
            GbosProc p = spawn(a.v, llog, cc_env);
            args_free(&a);
            int r = p > 0 ? wait_kid(p) : 255;
            if (r == -2) { unlink(part); goto stopped; }
            if (r != 0) {
                char last[400];
                log_tail(llog, last, sizeof last);
                emit("log", llog, NULL);
                unlink(part);
                FAIL(EX_BUILD, "link", "linking failed (exit %d): %s", r, last);
            }
            char d[MAXP + 200];
            dirname_of(lcache, d, sizeof d), mkdirs(d);
            if (place_file(part, lcache, true)) K.used += fsize(lcache), cache_used(&K, lcache);  // (no room: not kept, no error)
        }
        int fd = open(part, O_RDONLY | O_BINARY);
        if (fd >= 0) { gbos_fsync(fd); close(fd); }
        if (!gbos_rename(part, out_lib)) FAIL(EX_SPACE, "link", "can't save %s: %s", out_lib, strerror(errno));
        {  // <lib>.cpu: what the library is built for (gamebuild --check-cpu reads it at start)
            char cpf[MAXP + 8], cpt[6144];
            snprintf(cpf, sizeof cpf, "%s.cpu", out_lib);
            snprintf(cpt, sizeof cpt, "gamebuild-cpu 1\nmode %s\nprobe %s\nflags %s\nneeds %s\n", cpu_here ? "auto" : "generic",  // (auto even when the pick is generic: a later map or CPU change reports 10)
                     cpk.probe, cpk.flags, cpk.needs);
            if (!write_file_atomic(cpf, cpt)) FAIL(EX_SPACE, "link", "can't save %s", cpf);
        }
        char idt[160];
        snprintf(idt, sizeof idt, "%s\n", o.id);
        if (!write_file_atomic(out_id, idt)) FAIL(EX_SPACE, "link", "can't save %s", out_id);  // (last: the commit mark)
    }
    {
        double t = now_s();
        char s[64], r1[64], c1[64], l1[64], u1[64], re[64], jb[64];
        snprintf(s, sizeof s, "seconds=%.0f", t - g_t0);
        snprintf(r1, sizeof r1, "read=%.0f", (t_read1 ? t_read1 : t) - t_read0);
        snprintf(c1, sizeof c1, "compile=%.0f", t_comp0 ? t_comp1 - t_comp0 : 0);
        snprintf(l1, sizeof l1, "link=%.0f", t - t_link0);
        snprintf(u1, sizeof u1, "units=%d", units.n);
        snprintf(re, sizeof re, "reused=%d", units_reused);
        snprintf(jb, sizeof jb, "jobs=%d", jobs_max);
        char lb[MAXP + 8], lr[32], cm[64];
        snprintf(lb, sizeof lb, "lib=%s", out_lib);
        snprintf(lr, sizeof lr, "linked=%d", !link_reused);
        // the cache's LRU prune: --cache-mb, profile cache_mb, else twice what this build used (+ 64 MB)
        unsigned long long cap = 2 * K.used + (64ull << 20);
        const char *cmb = o.cache_mb ? o.cache_mb : NULL;
        if (cmb) cap = strtoull(cmb, NULL, 10) << 20;
        else if (P.cache_mb) cap = (unsigned long long)P.cache_mb << 20;
        if (nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.cache_kb")) cap = strtoull(nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.cache_kb"), NULL, 10) << 10;  // (tests)
        int removed = 0;
        unsigned long long after = 0;
        cache_prune(&K, cap, &removed, &after);
        snprintf(cm, sizeof cm, "cache_mb=%llu", (after + (1ull << 19)) >> 20);
        emit("note", cm, kv(b1, sizeof b1, "pruned", "%d", removed), NULL);
        emit("done", kv(b1, sizeof b1, "units", "%d", units_done), kv(b2, sizeof b2, "bytes", "%llu", done_bytes), "running=0", "permille=1000", "gen=1000", NULL);
        emit("ok", lb, s, r1, c1, l1, u1, re, jb, lr, NULL);
        LOGF("done: %s %s %s %s %s %s %s %s %s (pruned %d)", s, r1, c1, l1, u1, re, jb, lr, cm, removed);
    }
    if (zig_entry[0]) store_after(zig_store, zig_entry, out_lib);  // (refs/<port> + prune of entries no port uses)
    if (!o.keep_work) rm_tree(work);
    rc = EX_OK;
    goto out;

stopped:
    stop_all();
    {
        int kept = 0;
        for (int k = 0; k < units.n; k++) kept += units.u[k].state == 2;
        char k1[64], s1[64];
        snprintf(k1, sizeof k1, "kept=%d", kept);
        snprintf(s1, sizeof s1, "seconds=%.0f", now_s() - g_t0);
        emit("stopped", k1, s1, NULL);
        LOGF("stopped: %d units kept in %s", kept, work);
    }
    rc = EX_STOPPED;

out:
    if (g_nkids) stop_all();
    if (zig_board && !o.keep_work && work[0] && is_dir(work)) rm_sub(work, "zig"), rm_sub(work, "zig.unpack");
    if (rc != EX_OK && rc != EX_STOPPED && g_stop) rc = EX_STOPPED;
    free(units.u);
    return rc;
}
