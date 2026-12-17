// sys-host platform layer: the CPU and GPU governors for the game's run (owner 12-12; CONTRACTS 4.4,
// include/syshost_plat.h syshost_plat_governors_start). When the process may write the governor nodes (root on
// ROCKNIX / Batocera; never sudo), the CPU policies go to performance and each GPU devfreq node to its device fact's
// governor; the old values are restored when the process ends, on every path (exit, signals, crash, SIGKILL): a
// small forked restorer waits on a pipe whose only write end the game holds, and puts the values back when it closes.
// SPDX-License-Identifier: MIT
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE   // (pipe2)
#endif
#include "plat_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

const char *syshost__setting(const SyshostInstance *inst, const char *name);   // (front: env, then profile [hos])

// GPU device facts: the SoC (a /proc/device-tree/compatible entry) and the governor its GPU devfreq runs a game with.
// performance and userspace (a pinned clock: a bench, the player) are never replaced; any other governor (dmc_* /
// rknpu_*: other devices' governors that never raise a GPU clock, powersave, a slow ondemand) is.
static const struct { const char *compat, *gpu, *why; } k_gpu_facts[] = {
    // RK3588 / RK3588S Mali G610 (rock5, Supernova): the node offers rknpu_ondemand dmc_ondemand userspace powersave
    // performance simple_ondemand; ROCKNIX runemu.sh puts dmc_ondemand back after every ES game (GPU held at 300 MHz
    // of 1 GHz, research/rock5-furball-20fps-20261210.md section 1). simple_ondemand scales it (owner's 12-10 fix).
    {"rockchip,rk3588", "simple_ondemand", "RK3588 Mali"},
    // QCS6490 / QCM6490 Adreno 643 (Dragon): userspace and simple_ondemand only
    {"qcom,qcm6490", "simple_ondemand", "QCM6490 Adreno"},
    {"qcom,qcs6490", "simple_ondemand", "QCS6490 Adreno"},
};
#define GOV_DEFAULT_GPU "simple_ondemand"   // another SoC: its own scaling governor, else performance

#define GOV_MAX 24
typedef struct { char path[200], old[40], set[40]; } GovNode;
static GovNode g_node[GOV_MAX];
static int g_n, g_started;
static char g_root[512];               // NXGLUE_DEBUG_TEST:gov_root: a fake sysfs / procfs tree (tests); "" = /
static char g_restored[512];           // the restorer's log line, written before the fork (async-signal-safe child)
static int g_wfd = -1;                 // the pipe's write end: the restorer restores when it closes

static bool rd(const char *path, char *b, size_t n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t k = read(fd, b, n - 1);
    close(fd);
    if (k < 0) return false;
    b[k] = 0;
    while (k > 0 && (b[k - 1] == '\n' || b[k - 1] == ' ')) b[--k] = 0;
    return true;
}
static bool wr(const char *path, const char *v) {   // (async-signal-safe: the restorer uses it)
    int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);   // (O_TRUNC: a plain file in tests; sysfs ignores it)
    if (fd < 0) return false;
    size_t n = strlen(v);
    ssize_t k = write(fd, v, n);
    close(fd);
    return k == (ssize_t)n;
}
static bool has_word(const char *list, const char *w) {
    size_t n = strlen(w);
    for (const char *p = list; (p = strstr(p, w)) != NULL; p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == 0 || p[n] == ' ' || p[n] == '\n')) return true;
    return false;
}
static void at_root(char *out, size_t cap, const char *path) { snprintf(out, cap, "%s%s", g_root, path); }

// The SoC's GPU governor (device fact table), "" when the device tree names none of them
static const char *gpu_fact(const char **why) {
    char p[600], dt[1024];
    at_root(p, sizeof p, "/proc/device-tree/compatible");
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    ssize_t k = fd >= 0 ? read(fd, dt, sizeof dt - 1) : -1;
    if (fd >= 0) close(fd);
    *why = "no device fact";
    if (k <= 0) return "";
    dt[k] = 0;
    for (const char *s = dt; s < dt + k; s += strlen(s) + 1)   // (NUL-separated entries)
        for (size_t i = 0; i < sizeof k_gpu_facts / sizeof *k_gpu_facts; i++)
            if (!strcmp(s, k_gpu_facts[i].compat)) { *why = k_gpu_facts[i].why; return k_gpu_facts[i].gpu; }
    return "";
}

// One governor node: what it should run (want; "" = leave it), set if it may be written. Appends "<old>-><new>" (or
// "<old>") to sum unless the same text is there already. Returns -1 not writable, 0 left, 1 set.
static int one(const char *gov, const char *avail_file, const char *want, char *sum, size_t cap) {
    char cur[40], avail[400], txt[100];
    if (!rd(gov, cur, sizeof cur)) return 0;
    if (!rd(avail_file, avail, sizeof avail)) avail[0] = 0;
    int r = 0;
    const char *to = cur;
    bool keep = !*want || !strcmp(cur, want) || !strcmp(cur, "performance") || !strcmp(cur, "userspace") ||
                !has_word(avail, want);
    if (!keep) {
        if (access(gov, W_OK) != 0) r = -1;
        else if (g_n < GOV_MAX && wr(gov, want)) {
            GovNode *n = &g_node[g_n++];
            snprintf(n->path, sizeof n->path, "%s", gov);
            snprintf(n->old, sizeof n->old, "%s", cur);
            snprintf(n->set, sizeof n->set, "%s", want);
            to = want, r = 1;
        }
    }
    if (to == cur) snprintf(txt, sizeof txt, "%s", cur);
    else snprintf(txt, sizeof txt, "%s->%s", cur, to);
    size_t l = strlen(sum), t = strlen(txt);
    bool dup = false;   // (the same text for every policy: once)
    for (const char *p = sum; (p = strstr(p, txt)) != NULL; p += t)
        if ((p == sum || p[-1] == '/') && (p[t] == 0 || p[t] == '/')) { dup = true; break; }
    if (!dup) snprintf(sum + l, cap - l, "%s%s", l ? "/" : "", txt);
    return r;
}

// The restorer (forked twice, so init reaps it): its own session (a process-group kill of the game misses it), the
// terminal's signals ignored, every descriptor closed but the pipe and a stderr that is a file or terminal. A stderr
// pipe (the log tee, a launcher's tee) is closed too, or the reader would wait for the restorer, which waits for the
// game: the line then goes to the log file (appended), if there is one. EOF on the pipe = the game is gone (any
// exit, a signal, SIGKILL, an exec): each node still on our value gets its old one back. Only async-signal-safe
// calls (the game has threads when it forks).
static char g_logp[1024];
static void restorer(int rfd) {
    setsid();
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGINT, &sa, NULL), sigaction(SIGTERM, &sa, NULL), sigaction(SIGHUP, &sa, NULL), sigaction(SIGPIPE, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL), sigaction(SIGTSTP, &sa, NULL);
    struct stat st;
    bool keep2 = fstat(2, &st) == 0 && !S_ISFIFO(st.st_mode) && !S_ISSOCK(st.st_mode);
    for (int fd = 0; fd < 4096; fd++) if (fd != rfd && (fd != 2 || !keep2)) close(fd);
    prctl(PR_SET_NAME, "nxglue-gov", 0, 0, 0);
    char b[16];
    for (;;) {
        ssize_t k = read(rfd, b, sizeof b);
        if (k == 0 || (k < 0 && errno != EINTR)) break;
    }
    for (int i = 0; i < g_n; i++) {
        char cur[40];
        if (rd(g_node[i].path, cur, sizeof cur) && !strcmp(cur, g_node[i].set)) wr(g_node[i].path, g_node[i].old);
    }
    int out = keep2 ? 2 : g_logp[0] ? open(g_logp, O_WRONLY | O_APPEND | O_CLOEXEC) : -1;
    if (out >= 0) {
        ssize_t w = write(out, g_restored, strlen(g_restored));
        (void)w;
    }
    _exit(0);
}
static bool restorer_start(void) {
    int p[2];
    const char *lp = hh_plat_log_path();
    snprintf(g_logp, sizeof g_logp, "%s", lp ? lp : "");
    if (pipe2(p, O_CLOEXEC) != 0) return false;
    pid_t c = fork();
    if (c < 0) { close(p[0]), close(p[1]); return false; }
    if (c == 0) {
        close(p[1]);
        pid_t g = fork();
        if (g == 0) restorer(p[0]);
        _exit(g < 0 ? 1 : 0);
    }
    close(p[0]);
    int st = 0;
    while (waitpid(c, &st, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) { close(p[1]); return false; }
    g_wfd = p[1];   // (kept open for the process's life; O_CLOEXEC: an exec restores too)
    return true;
}
static void restore_now(void) {   // (no restorer: put the values back at once)
    for (int i = 0; i < g_n; i++) wr(g_node[i].path, g_node[i].old);
    g_n = 0;
}

void syshost_plat_governors_start(void) {
    if (g_started++) return;
    const char *mode = syshost__setting(NULL, "NXGLUE_GOVERNOR");
    const char *root = syshost__setting(NULL, "NXGLUE_DEBUG_TEST:gov_root");
    snprintf(g_root, sizeof g_root, "%s", root ? root : "");
    if (!mode || !*mode) mode = "auto";
    bool on;
    if (!strcmp(mode, "on")) on = true;
    else if (!strcmp(mode, "off")) on = false;
    else {
        if (strcmp(mode, "auto")) fprintf(stderr, "[gov] NXGLUE_GOVERNOR=%s: not auto, on or off; auto\n", mode);
#if defined(__aarch64__)
        on = true;    // (boards: the game sets what it needs)
#else
        on = false;   // (x86-64 desktops: the OS governs)
#endif
    }
    if (!on) {
        fprintf(stderr, "[gov] off (NXGLUE_GOVERNOR=%s%s): the OS governs\n", mode, strcmp(mode, "off") ? ", x86-64" : "");
        return;
    }
    char cpu[200] = "", gpu[300] = "", p[600], a[600];
    int nw = 0;
    for (int i = 0; i < 64; i++) {   // (cpufreq policies: policy<first cpu of the cluster>)
        snprintf(a, sizeof a, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_governor", i);
        at_root(p, sizeof p, a);
        if (access(p, F_OK) != 0) continue;
        snprintf(a, sizeof a, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_available_governors", i);
        char av[600];
        at_root(av, sizeof av, a);
        nw += one(p, av, "performance", cpu, sizeof cpu) < 0;
    }
    const char *why, *fact = gpu_fact(&why);
    char dir[600];
    at_root(dir, sizeof dir, "/sys/class/devfreq");
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL) {
        if (!strstr(e->d_name, "gpu")) continue;
        char gov[900], av[900], avail[400], sum[200] = "";
        snprintf(gov, sizeof gov, "%s/%s/governor", dir, e->d_name);
        snprintf(av, sizeof av, "%s/%s/available_governors", dir, e->d_name);
        const char *want = fact;
        if (!*want) want = rd(av, avail, sizeof avail) && has_word(avail, GOV_DEFAULT_GPU) ? GOV_DEFAULT_GPU : "performance";
        nw += one(gov, av, want, sum, sizeof sum) < 0;
        size_t l = strlen(gpu);
        snprintf(gpu + l, sizeof gpu - l, "%s%s %s", l ? ", " : "", e->d_name, sum);
    }
    if (d) closedir(d);
    if (!cpu[0]) snprintf(cpu, sizeof cpu, "none");
    if (!gpu[0]) snprintf(gpu, sizeof gpu, "none");
    if (g_n == 0) {
        fprintf(stderr, "[gov] cpu %s gpu %s: %s\n", cpu, gpu,
                nw ? "not writable (not root), left to the OS" : "already set, nothing to change");
        return;
    }
    // the restorer's line: old values back (each node still on our value)
    char back[300] = "";
    for (int i = 0; i < g_n; i++) {   // (the node's folder: policy<N> or the devfreq device)
        char t[200];
        snprintf(t, sizeof t, "%s", g_node[i].path);
        char *s = strrchr(t, '/');
        if (s) *s = 0;
        s = strrchr(t, '/');
        size_t l = strlen(back);
        snprintf(back + l, sizeof back - l, "%s%s %s->%s", l ? ", " : "", s ? s + 1 : t, g_node[i].set, g_node[i].old);
    }
    snprintf(g_restored, sizeof g_restored, "[gov] restored (the game ended): %s\n", back);
    if (!restorer_start()) {
        restore_now();
        fprintf(stderr, "[gov] cpu %s gpu %s: no restorer (fork failed), put back, left to the OS\n", cpu, gpu);
        return;
    }
    fprintf(stderr, "[gov] cpu %s gpu %s (%s; restored on exit)%s\n", cpu, gpu, *fact ? why : "no device fact",
            nw ? " (some nodes not writable)" : "");
}

#else
void syshost_plat_governors_start(void) {}   // (macOS, Windows: the OS governs)
#endif
