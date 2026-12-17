// The debug HUD's OS readings: see hud_sys.h.
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "hud_sys.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __linux__
#include <dirent.h>
#include <sys/syscall.h>
#include <unistd.h>

#define MAXT 256
static _Atomic int lib_tids[MAXT];
static _Atomic int n_lib;
static struct { int tid; int64_t ns; } seen[MAXT];
static int n_seen;
static int game_tid, game_ret;     // the picked thread; the one the last game_cpu_ns call answered for
static char game_comm[32];
static int present_tid;

static int my_tid(void) { return (int)syscall(SYS_gettid); }
static clockid_t clk_of(int tid) { return (clockid_t)(((~(unsigned)tid) << 3) | 6u); }  // CPUCLOCK_SCHED | PERTHREAD (kernel's MAKE_THREAD_CPUCLOCK)
static int64_t tid_ns(int tid) {
    struct timespec ts;
    if (clock_gettime(clk_of(tid), &ts) != 0) return -1;
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
static bool is_lib(int tid) {
    int n = atomic_load(&n_lib);
    for (int i = 0; i < n && i < MAXT; i++) if (atomic_load(&lib_tids[i]) == tid) return true;
    return false;
}
static bool read_line(const char *path, char *buf, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)cap, f) != NULL;
    fclose(f);
    if (ok) buf[strcspn(buf, "\n")] = 0;
    return ok;
}

void gfxhost__hud_sys_note_lib_thread(void) {
    int i = atomic_fetch_add(&n_lib, 1);
    if (i < MAXT) atomic_store(&lib_tids[i], my_tid());
}
int64_t gfxhost__hud_sys_self_cpu_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return -1;
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

void gfxhost__hud_sys_pick_game(const char *name) {
    present_tid = my_tid();
    DIR *d = opendir("/proc/self/task");
    if (!d) return;
    int best = 0, cur_delta_known = 0;
    int64_t best_delta = -1, cur_delta = 0;
    struct { int tid; int64_t ns; } now[MAXT];
    int nn = 0;
    struct dirent *e;
    while ((e = readdir(d)) && nn < MAXT) {
        int tid = atoi(e->d_name);
        if (tid <= 0) continue;
        int64_t ns = tid_ns(tid);
        if (ns < 0) continue;
        now[nn].tid = tid, now[nn].ns = ns, nn++;
        int64_t prev = -1;
        for (int i = 0; i < n_seen; i++) if (seen[i].tid == tid) { prev = seen[i].ns; break; }
        int64_t delta = prev >= 0 ? ns - prev : 0;
        if (tid == game_tid) cur_delta = delta, cur_delta_known = 1;
        if (tid == present_tid || is_lib(tid)) continue;
        char path[64], comm[32] = "";
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        bool have = read_line(path, comm, sizeof comm);
        if (have && !strncmp(comm, "nvnh-", 5)) continue;
        if (name && *name) {
            if (!have || !strstr(comm, name)) continue;
            delta += 1ll << 40;  // (a named thread beats every unnamed one)
        }
        if (delta > best_delta) best_delta = delta, best = tid;
    }
    closedir(d);
    n_seen = nn;
    for (int i = 0; i < nn; i++) seen[i].tid = now[i].tid, seen[i].ns = now[i].ns;
    if (!best) return;
    bool named = name && *name;
    int64_t bonus = named ? (1ll << 40) : 0;
    if (!game_tid || !cur_delta_known || (double)(best_delta - bonus) > 1.5 * (double)cur_delta) {
        if (best != game_tid) {
            game_tid = best;
            char path[64];
            snprintf(path, sizeof path, "/proc/self/task/%d/comm", best);
            if (!read_line(path, game_comm, sizeof game_comm)) game_comm[0] = 0;
        }
    }
}
int64_t gfxhost__hud_sys_game_cpu_ns(void) {
    if (!game_tid) return -1;
    if (game_tid != game_ret) { game_ret = game_tid; return -1; }
    return tid_ns(game_tid);
}
const char *gfxhost__hud_sys_game_name(void) { return game_comm; }

// The bench uncap's busy line (NXGLUE_BENCH=uncap, CONTRACTS §1.22): every thread's CPU time since the last call, the
// busiest `top` of them as "comm:<ms per wall second>" (own table: the HUD's pick keeps its own). Reads /proc once per
// thread: call at most once a second, bench mode only.
#define BMAXT 512
static struct { int tid; int64_t ns; } bseen[BMAXT];
static int n_bseen;
int gfxhost__hud_sys_bench_busy(char *out, size_t cap, double wall_s, int top, double *max_ms) {
    if (cap) out[0] = 0;
    if (max_ms) *max_ms = 0;
    if (wall_s <= 0) wall_s = 1;
    DIR *d = opendir("/proc/self/task");
    if (!d) return 0;
    static struct { int tid; int64_t ns; } now[BMAXT];
    static struct { int tid; int64_t d; } best[16];
    if (top > 16) top = 16;
    if (top < 1) top = 1;
    int nn = 0, nb = 0;
    int64_t total = 0;
    struct dirent *e;
    while ((e = readdir(d)) && nn < BMAXT) {
        int tid = atoi(e->d_name);
        if (tid <= 0) continue;
        int64_t ns = tid_ns(tid);
        if (ns < 0) continue;
        now[nn].tid = tid, now[nn].ns = ns, nn++;
        int64_t prev = -1;
        for (int i = 0; i < n_bseen; i++) if (bseen[i].tid == tid) { prev = bseen[i].ns; break; }
        if (prev < 0 || ns <= prev) continue;
        int64_t dl = ns - prev;
        total += dl;
        int k;   // (insertion into the top list, busiest first)
        if (nb < top) k = nb++;
        else if (best[top - 1].d < dl) k = top - 1;
        else continue;
        while (k > 0 && best[k - 1].d < dl) best[k] = best[k - 1], k--;
        best[k].tid = tid, best[k].d = dl;
    }
    closedir(d);
    n_bseen = nn;
    for (int i = 0; i < nn; i++) bseen[i].tid = now[i].tid, bseen[i].ns = now[i].ns;
    size_t o = 0;
    for (int i = 0; i < nb && o + 48 < cap; i++) {
        char path[64], comm[32] = "?";
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", best[i].tid);
        if (!read_line(path, comm, sizeof comm)) snprintf(comm, sizeof comm, "tid%d", best[i].tid);
        for (char *c = comm; *c; c++) if (*c == ' ' || *c == ':' || *c == '=') *c = '_';
        o += (size_t)snprintf(out + o, cap - o, "%s%s:%.0f", i ? " " : "", comm, (double)best[i].d / 1e6 / wall_s);
    }
    if (max_ms && nb) *max_ms = (double)best[0].d / 1e6 / wall_s;
    if (o + 24 < cap) snprintf(out + o, cap - o, "%stotal:%.0f", o ? " " : "", (double)total / 1e6 / wall_s);
    return nb;
}

// ---- sysfs
static double read_num(const char *path) {
    char b[64];
    return read_line(path, b, sizeof b) ? atof(b) : -1;
}
static double cpu_ghz(void) {
    static int n = -1;
    if (n < 0) n = (int)sysconf(_SC_NPROCESSORS_CONF);
    double best = -1;
    for (int c = 0; c < n && c < 256; c++) {
        char p[96];
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", c);
        double k = read_num(p);  // kHz
        if (k > best) best = k;
    }
    return best > 0 ? best / 1e6 : -1;
}
static struct { char path[192]; int kind; bool scanned; } gpuf;  // kind: 1 Hz, 2 AMD pp_dpm_sclk
static double gpu_mhz(void) {
    if (!gpuf.scanned) {
        gpuf.scanned = true;
        DIR *d = opendir("/sys/class/devfreq");
        struct dirent *e;
        while (d && (e = readdir(d)))
            if (e->d_name[0] != '.' && (strstr(e->d_name, "gpu") || strstr(e->d_name, "mali") || strstr(e->d_name, "kgsl") || strstr(e->d_name, "panthor"))) {
                snprintf(gpuf.path, sizeof gpuf.path, "/sys/class/devfreq/%s/cur_freq", e->d_name), gpuf.kind = 1;
                break;
            }
        if (d) closedir(d);
        if (!gpuf.kind && access("/sys/class/kgsl/kgsl-3d0/gpuclk", R_OK) == 0)
            snprintf(gpuf.path, sizeof gpuf.path, "/sys/class/kgsl/kgsl-3d0/gpuclk"), gpuf.kind = 1;
        for (int i = 0; !gpuf.kind && i < 8; i++) {
            char p[96];
            snprintf(p, sizeof p, "/sys/class/drm/card%d/device/pp_dpm_sclk", i);
            if (access(p, R_OK) == 0) snprintf(gpuf.path, sizeof gpuf.path, "%s", p), gpuf.kind = 2;
        }
    }
    if (gpuf.kind == 1) {
        double hz = read_num(gpuf.path);
        return hz > 0 ? hz / 1e6 : -1;
    }
    if (gpuf.kind == 2) {
        FILE *f = fopen(gpuf.path, "r");
        char ln[96];
        double r = -1;
        while (f && fgets(ln, sizeof ln, f)) if (strchr(ln, '*')) { const char *c = strchr(ln, ':'); if (c) r = atof(c + 1); }  // "1: 800Mhz *"
        if (f) fclose(f);
        return r;
    }
    return -1;
}
static struct { char path[192]; bool scanned; } tempf;
static double temp_c(void) {
    if (!tempf.scanned) {
        tempf.scanned = true;
        static const char *const pref[] = {"gpu", "amdgpu", "cpu", "soc", "x86_pkg_temp", "k10temp", "big", "package"};
        for (unsigned k = 0; k < sizeof pref / sizeof *pref && !tempf.path[0]; k++) {
            for (int z = 0; z < 32 && !tempf.path[0]; z++) {
                char p[96], ty[64];
                snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/type", z);
                if (read_line(p, ty, sizeof ty) && strstr(ty, pref[k]))
                    snprintf(tempf.path, sizeof tempf.path, "/sys/class/thermal/thermal_zone%d/temp", z);
            }
            for (int h = 0; h < 16 && !tempf.path[0]; h++) {  // (AMD: hwmon)
                char p[96], nm[64];
                snprintf(p, sizeof p, "/sys/class/hwmon/hwmon%d/name", h);
                if (read_line(p, nm, sizeof nm) && !strcmp(nm, pref[k]))
                    snprintf(tempf.path, sizeof tempf.path, "/sys/class/hwmon/hwmon%d/temp1_input", h);
            }
        }
    }
    double t = tempf.path[0] ? read_num(tempf.path) : -1;
    return t > 0 ? t / 1000.0 : -1;
}
// The CPU the game thread last ran on (/proc/self/task/<tid>/stat field 39); -1 not known
static int game_cpu(void) {
    if (!game_tid) return -1;
    char p[64], b[512];
    snprintf(p, sizeof p, "/proc/self/task/%d/stat", game_tid);
    if (!read_line(p, b, sizeof b)) return -1;
    const char *q = strrchr(b, ')');   // (comm may hold spaces: count the fields after its closing parenthesis, field 3 on)
    if (!q) return -1;
    int f = 2;
    for (q++; *q && f < 39; q++) if (*q == ' ') f++;
    return f == 39 ? atoi(q) : -1;
}
void gfxhost__hud_sys_clocks(HudInfo *info) {
    info->cpu_ghz = cpu_ghz(), info->gpu_mhz = gpu_mhz(), info->temp_c = temp_c();
    int c = game_cpu();   // (the game thread's core: a game thread on a slow cluster shows; hud-clocks, owner 11-14)
    if (c >= 0) {
        char p[96];
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", c);
        double k = read_num(p);
        if (k > 0) info->cpu_ghz = k / 1e6;
    }
    long pg = sysconf(_SC_PHYS_PAGES), ps = sysconf(_SC_PAGESIZE);
    info->ram_total_mb = pg > 0 && ps > 0 ? (double)pg * (double)ps / 1048576.0 : -1;
}
int gfxhost__hud_sys_govs(char *out, size_t cap, int *ngov) {
    size_t o = 0;
    int n = 0;
    if (cap) out[0] = 0;
    for (int i = 0; i < 16 && o + 64 < cap; i++) {
        char p[96], cpus[64], gov[32];
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpufreq/policy%d/related_cpus", i);
        if (!read_line(p, cpus, sizeof cpus)) continue;
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_governor", i);
        if (!read_line(p, gov, sizeof gov)) snprintf(gov, sizeof gov, "?");
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_cur_freq", i);
        double k = read_num(p);
        char *sp = strchr(cpus, ' '), *last = strrchr(cpus, ' ');
        if (sp && last) *sp = 0;
        o += (size_t)snprintf(out + o, cap - o, "%scpu%s%s%s %.1f GHz %s", o ? ", " : "", cpus, sp ? "-" : "", sp ? last + 1 : "", k > 0 ? k / 1e6 : 0.0, gov);
        n++;
    }
    gpu_mhz();   // (finds the GPU's devfreq node)
    if (gpuf.kind == 1 && !strncmp(gpuf.path, "/sys/class/devfreq/", 19) && o + 48 < cap) {
        char p[200], gov[32];
        snprintf(p, sizeof p, "%.*s/governor", (int)(strrchr(gpuf.path, '/') - gpuf.path), gpuf.path);
        if (read_line(p, gov, sizeof gov)) o += (size_t)snprintf(out + o, cap - o, "%sgpu %.0f MHz %s", o ? ", " : "", gpu_mhz(), gov), n++;
    }
    if (ngov) *ngov = n;
    return (int)o;
}
#else
int gfxhost__hud_sys_govs(char *out, size_t cap, int *ngov) { if (cap) out[0] = 0; if (ngov) *ngov = 0; return 0; }
void gfxhost__hud_sys_note_lib_thread(void) {}
int64_t gfxhost__hud_sys_self_cpu_ns(void) { return -1; }
void gfxhost__hud_sys_pick_game(const char *name) { (void)name; }
int64_t gfxhost__hud_sys_game_cpu_ns(void) { return -1; }
const char *gfxhost__hud_sys_game_name(void) { return ""; }
void gfxhost__hud_sys_clocks(HudInfo *info) { info->cpu_ghz = info->gpu_mhz = info->temp_c = info->ram_total_mb = -1; }
int gfxhost__hud_sys_bench_busy(char *out, size_t cap, double wall_s, int top, double *max_ms) {
    (void)wall_s, (void)top;
    if (cap) out[0] = 0;
    if (max_ms) *max_ms = -1;
    return 0;
}
#endif
