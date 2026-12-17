// sys-host platform layer: the config, env knobs, the fatal message, the quit handler (CONTRACTS 4.4).
// SPDX-License-Identifier: MIT
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../front/nxglue_debug.h"
#ifndef _WIN32
#include <unistd.h>
#endif
#include "plat_internal.h"
#include "nxplat_time.h"     // (shared/plat)

HhPlatCfg hh_plat = {
    .env_prefix = "SYSHOST", .app_name = "app", .exe_label = "app", .data_dir_name = "syshost-app",
    .bundle_id = "syshost-app", .log_name = "app.log",
};
static struct { char prefix[32], app[64], label[64], data[128], bundle[128], log[96]; } hh_plat_str;
static int hh_plat_inited;
int hh_plat_log_named;  // the port gave its own log_name (deprecated on Linux: the old file becomes a link)

static const char *keep(char *dst, size_t size, const char *s, const char *dflt) {
    if (!s || !*s) return dflt;
    snprintf(dst, size, "%s", s);
    return dst;
}

int syshost_plat_init(const SyshostPlatConfig *cfg) {
    if (!cfg || cfg->size < sizeof(SyshostPlatConfig) || cfg->reserved ||
        (cfg->flags & ~(SYSHOST_PLAT_F_QUIT_HANDLER | SYSHOST_PLAT_F_REQUIRE_X86V3)))
        return SYSHOST_E_INVALID;
    if (!NXGLUE_ABI_OK(cfg->abi)) return SYSHOST_E_ABI;   // (the one library version, S2L F2)
    if (hh_plat_inited++) return SYSHOST_OK;  // (once per process)
    hh_plat.flags = cfg->flags;
    hh_plat.env_prefix = keep(hh_plat_str.prefix, sizeof hh_plat_str.prefix, cfg->env_prefix, hh_plat.env_prefix);
    hh_plat.app_name = keep(hh_plat_str.app, sizeof hh_plat_str.app, cfg->app_name, hh_plat.app_name);
    hh_plat.exe_label = keep(hh_plat_str.label, sizeof hh_plat_str.label, cfg->exe_label, hh_plat.exe_label);
    hh_plat.data_dir_name = keep(hh_plat_str.data, sizeof hh_plat_str.data, cfg->data_dir_name, hh_plat.data_dir_name);
    hh_plat.bundle_id = keep(hh_plat_str.bundle, sizeof hh_plat_str.bundle, cfg->bundle_id, hh_plat.data_dir_name);
    // log_name NULL (core-log, owner 12-03: one name for every port): <prefix in lower case>.log, the standard file's name
    hh_plat_log_named = cfg->log_name && *cfg->log_name;
    if (hh_plat_log_named) hh_plat.log_name = keep(hh_plat_str.log, sizeof hh_plat_str.log, cfg->log_name, hh_plat.log_name);
    else {
        size_t i = 0;
        for (; hh_plat.env_prefix[i] && i + 5 < sizeof hh_plat_str.log; i++) {
            char c = hh_plat.env_prefix[i];
            hh_plat_str.log[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
        }
        memcpy(hh_plat_str.log + i, ".log", 5);
        hh_plat.log_name = hh_plat_str.log;
    }
    hh_plat.fault_watch = cfg->fault_watch;
    hh_plat.fault_report = cfg->fault_report;
    hh_plat.fatal_trace = cfg->fatal_trace;
    hh_plat.host_fn_name = cfg->host_fn_name;
    hh_plat.fatal_extra = cfg->fatal_extra;
    hh_plat.show_fatal = cfg->show_fatal;
    hh_plat_os_init();
#ifdef _WIN32
    setvbuf(stderr, NULL, _IONBF, 0);  // (the log's buffering, for every port: the Windows CRT treats _IOLBF as full buffering;
#endif                                 //  POSIX: line buffered, shared/logpolicy)
    // "served by" (dup_check): the port's platform calls are this library's (after os_init: into the log
    // file when there is no terminal)
    fprintf(stderr, "[syshost] platform layer: sys-host abi %u (prefix %s, flags 0x%x)\n", (unsigned)NXGLUE_ABI,
            hh_plat.env_prefix, (unsigned)hh_plat.flags);
    return SYSHOST_OK;
}

void hh_plat_env_name(char *buf, size_t size, const char *name) { snprintf(buf, size, "%s_%s", hh_plat.env_prefix, name); }
const char *hh_plat_env(const char *name) {
    if (nxglue_debug_is_key(name)) return nxglue_debug_key(name);   // (developer lists)
    char k[96];
    hh_plat_env_name(k, sizeof k, name);
    return getenv(k);
}

// ---- crash callbacks with their defaults
bool hh_plat_fault_watch(uint64_t fa, uint64_t pc) { return hh_plat.fault_watch && hh_plat.fault_watch(fa, pc); }
static bool (*volatile hh_fault_note)(uint64_t);  // (read in the signal handler: one pointer, no lock)
void syshost_plat_set_fault_note(bool (*note)(uint64_t fault_addr)) { hh_fault_note = note; }
void hh_plat_fault_report(const char *what, uint64_t fa, uint64_t pc, uint64_t lr) {
    bool (*note)(uint64_t) = hh_fault_note;
    if (note) note(fa);  // (its own line first: the report below then reads as its consequence)
    if (hh_plat.fault_report) hh_plat.fault_report(what, fa, pc, lr);
    fprintf(stderr, "FATAL: %s at %llx (host pc %llx, lr %llx)\n", what, (unsigned long long)fa, (unsigned long long)pc,
            (unsigned long long)lr);
    syshost_plat_print_backtrace();
    syshost_plat_fatal_notice();
    signal(SIGABRT, SIG_DFL);
    abort();
}
void hh_plat_fatal_trace(void) {
    if (hh_plat.fatal_trace) hh_plat.fatal_trace();
    syshost_plat_print_backtrace();
    syshost_plat_fatal_notice();
    signal(SIGABRT, SIG_DFL);
    abort();
}

// ---- the fatal message: the last FATAL line of the log (or an exception line), the port's paragraph, the log path
void hh_plat_fatal_show(const char *log_path, void (*os_box)(const char *title, const char *text)) {
    if (!log_path || !log_path[0]) return;
    fflush(stderr);
    char text[1600], fl[640] = "";
    snprintf(text, sizeof text, "%s stopped because of an error.", hh_plat.app_name);
    FILE *f = fopen(log_path, "rb");
    if (f) {
        static char tail[16384];
        fseek(f, 0, SEEK_END);
        long sz = ftell(f), from = sz > (long)sizeof tail - 1 ? sz - (long)sizeof tail + 1 : 0;
        fseek(f, from, SEEK_SET);
        size_t got = fread(tail, 1, sizeof tail - 1, f);
        tail[got] = 0;
        fclose(f);
        char *line = NULL;
        for (char *p = tail; (p = strstr(p, "FATAL: ")) != NULL; p++) line = p;
        if (!line) for (char *p = tail; (p = strstr(p, "*** ")) != NULL; p++) line = p;
        if (line) {
            char *end = strchr(line, '\n');
            if (end) *end = 0;
            snprintf(fl, sizeof fl, "%.600s", line);
            snprintf(text, sizeof text, "%s stopped because of an error:\n\n%s", hh_plat.app_name, fl);
        }
    }
    size_t l = strlen(text);
    const char *extra = hh_plat.fatal_extra ? hh_plat.fatal_extra(fl) : NULL;
    if (extra && *extra && l < sizeof text) l += (size_t)snprintf(text + l, sizeof text - l, "\n\n%s", extra);
    if (l < sizeof text) snprintf(text + l, sizeof text - l, "\n\nDetails: %s", log_path);
    if (hh_plat.show_fatal) hh_plat.show_fatal(hh_plat.app_name, text);
    else if (os_box) os_box(hh_plat.app_name, text);
}

// A message for the player from the library's services (the game-data check, svc_fs.c): stderr, then the port's box.
// title NULL: the app name.
void syshost__plat_message(const char *title, const char *text) {
    if (!text) return;
    fprintf(stderr, "%s\n", text);
    fflush(stderr);
    if (hh_plat.show_fatal) hh_plat.show_fatal(title && *title ? title : hh_plat.app_name, text);
}

// ---- the quit handler: SIGINT / SIGTERM / SIGHUP (POSIX) or Ctrl+C / Ctrl+Break / console close (Windows) set a flag the port polls; a second signal ends the process at once,
// and so does SIGALRM's default action 6 s after the first, so a harness never needs SIGKILL.
// POSIX: a repeat within QUIT_REPEAT_GRACE_MS of the first is the same request, not a second one. timeout(1) forwards
// its SIGTERM to the pid AND to its process group, so the game gets two in a few microseconds; when a busy thread took
// the first before the second was sent, the old handler ended the process (128 + 15) with no quit lines and no saved
// settings (pe-m1 quit smoke: 2 of 6 runs). A person pressing Ctrl+C again is slower than that; the 6 s alarm stays.
#ifndef _WIN32
#include <stdint.h>
#include <time.h>
#define QUIT_REPEAT_GRACE_MS 500
static volatile sig_atomic_t quit_sig;
static int64_t quit_t0_ms;  // (written before quit_sig, read after it; __atomic: two threads may run the handler at once)
static int64_t quit_now_ms(void) { return (int64_t)(nxplat_now_ns() / 1000000); }  // (clock_gettime: async-signal-safe)
static void quit_handler(int sig) {
    int64_t now = quit_now_ms();
    if (__atomic_load_n(&quit_sig, __ATOMIC_ACQUIRE)) {
        if (now - __atomic_load_n(&quit_t0_ms, __ATOMIC_RELAXED) >= QUIT_REPEAT_GRACE_MS) _exit(128 + sig);
        return;  // the same request delivered twice
    }
    __atomic_store_n(&quit_t0_ms, now, __ATOMIC_RELAXED);
    __atomic_store_n(&quit_sig, sig, __ATOMIC_RELEASE);
    alarm(6);
}
void hh_plat_quit_handler_install(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = quit_handler;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGINT, &sa, NULL);  // (before SDL_Init: SDL keeps a handler that is already set)
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);  // the terminal closed (ssh drop, a ports launcher's tty): the same clean quit
}
int syshost_plat_quit_requested(void) { return quit_sig; }
#else
#include <windows.h>
static volatile LONG quit_sig;
static BOOL WINAPI quit_ctrl(DWORD ev) {
    if (ev != CTRL_C_EVENT && ev != CTRL_BREAK_EVENT && ev != CTRL_CLOSE_EVENT) return FALSE;
    if (InterlockedExchange(&quit_sig, SIGINT) != 0) ExitProcess(128 + SIGINT);  // a second one: end at once
    return TRUE;  // handled: the port polls syshost_plat_quit_requested and leaves its loop
}
void hh_plat_quit_handler_install(void) { SetConsoleCtrlHandler(quit_ctrl, TRUE); }
int syshost_plat_quit_requested(void) { return (int)quit_sig; }
#endif

// ---- the bench uncap (plat_internal.h; owner 11-25 "universal uncap for benchmarks")
static _Thread_local int hh_vsync_marked;   // (this thread is a vsync timer: it called syshost_plat_thread_realtime)
static _Thread_local uint64_t hh_vsync_wake;
static int hh_uncap_hz = -2;                // -2 not read, -1 off, 0 no wait, else the timer rate

static int uncap_hz(void) {
    if (__builtin_expect(hh_uncap_hz != -2, 1)) return hh_uncap_hz;
    const char *u = getenv("NXGLUE_BENCH");   // off (unset) | unlocked | uncap | uncap:<hz> | uncap:immediate
    int v = -1;
    if (u && !strncmp(u, "uncap", 5) && (!u[5] || u[5] == ':')) {
        v = !u[5] ? 1000 : !strcmp(u + 6, "immediate") ? 0 : atoi(u + 6);
        if (v < 0) v = 0;
        if (v > 100000) v = 100000;
    }
    hh_uncap_hz = v;   // (a benign race: every reader computes the same value)
    return v;
}

void hh_plat_bench_vsync_mark(void) {
    hh_vsync_marked = 1;
    int hz = uncap_hz();
    if (hz < 0) return;
    static int said;
    if (!said) {
        said = 1;
        if (hz) fprintf(stderr, "[bench] uncap vsync-event: sys-host-fixed-%dHz (NXGLUE_BENCH=uncap: the port's vsync timer "
                                "thread ticks every %.3f ms instead of its display period; game clocks untouched)\n", hz, 1000.0 / hz);
        else fprintf(stderr, "[bench] uncap vsync-event: sys-host-immediate (NXGLUE_BENCH=uncap:immediate: "
                             "the port's vsync timer thread does not wait)\n");
    }
}

uint64_t hh_plat_bench_vsync_deadline(uint64_t t, uint64_t now, int *yield_only) {
    *yield_only = 0;
    if (__builtin_expect(!hh_vsync_marked, 1)) return t;
    int hz = uncap_hz();
    if (hz < 0) return t;
    if (!hz) { *yield_only = 1; return now; }
    uint64_t per = 1000000000ull / (uint64_t)hz, d = hh_vsync_wake + per;
    if (d < now) d = now;          // (late: no burst)
    if (d > t) d = t;              // (never later than the port asked)
    hh_vsync_wake = d;
    return d;
}
