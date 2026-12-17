/* nxglue_logpolicy.h: one logging policy for every nxglue port (owner 12-03 core-log: "they should all be the same;
 * that should be controlled in nxglue instead of the port"). Design: research/core-log-20261203.md.
 *
 *   1. stdout and stderr always stay where the process was started with them (a terminal, a launcher's pipe, a
 *      script's file). The library never takes them away (before: no terminal + a data root = the log only in a file).
 *   2. Plus one log file, the same place and name for every port:
 *        NXGLUE_LOG_FILE=<path>   that file
 *        NXGLUE_LOG_FILE=1 / on   the standard file: <data root>/logs/<code>.log  (code = the env prefix, lower case)
 *        NXGLUE_LOG_FILE=0 / off  no file
 *        unset                    the standard file when stderr is not a terminal (a desktop or launcher start),
 *                                 none with a terminal or in dev mode (an "extracted" folder in the working directory
 *                                 and no data root asked for)
 *      The file gets a copy of both streams (a tee process: it outlives a crash of the game, so the backtrace is in the
 *      file). The previous run's file is kept as <file>.1 (NXGLUE_LOG_APPEND=1: append instead, no rotation).
 *   3. The first line is "[log] v1 file=<path|-> append=<0|1> tee=<0|1|inherited>" (stderr, so in the file too).
 *      The run-ident line (core/rt, CONTRACTS core/rt 14) and the [bench] lines (gfx-host / sys-host) follow on stderr.
 *   4. Env names: NXGLUE_* only (no port spelling). Deprecated (ends at v0.4.0, guarded by core/port/tests/t_port_log.c):
 *        <data root>/<log_name> (the old per-port file name) -> a symlink to logs/<code>.log
 *
 * Vendored: the canonical copy is shared/logpolicy/nxglue_logpolicy.h; sys-host carries the same bytes (COPIES.tsv,
 * tools/sync_shared.sh). Static inline, header only, POSIX (Linux and macOS; Windows keeps its file next to the .exe).
 * Needs nxglue_envbool.h included first.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NXGLUE_LOGPOLICY_H_V1
#define NXGLUE_LOGPOLICY_H_V1
#ifndef _WIN32
#include "nxplat_proc.h"   /* (shared/plat: the tee's wait) */
#include "nxplat_time.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NXGLUE_LOG_VERSION 1
/* The deprecated aliases (owner rule: mark and guard deprecations): t_port_log fails once VERSION reaches this. */
#define NXGLUE_LOG_LEGACY_UNTIL "0.4.0"
#define NXGLUE_LOG_TEE_ENV "NXGLUE_LOG_TEE"   /* set in the process after the tee starts: a re-exec does not tee twice */
#define NXGLUE_LOG_TEE_PID_ENV "NXGLUE_LOG_TEE_PID"   /* the tee process (nxglue_log_finish waits for it, also after a re-exec) */

enum { NXGLUE_LOG_NONE = 0, NXGLUE_LOG_DEFAULT = 1, NXGLUE_LOG_PATH = 2 };

/* What the policy wants: NONE, DEFAULT (<data root>/logs/<code>.log) or PATH (*path = NXGLUE_LOG_FILE's value). */
static inline int nxglue_log_want(int terminal, int dev_mode, const char **path) {
    const char *v = getenv("NXGLUE_LOG_FILE");
    *path = NULL;
    if (v && *v) {
        int b = nxglue_env_bool(v, 1);
        if (!b) return NXGLUE_LOG_NONE;
        if (!strcmp(v, "1") || !strcasecmp(v, "on") || !strcasecmp(v, "true") || !strcasecmp(v, "yes")) return NXGLUE_LOG_DEFAULT;
        *path = v;
        return NXGLUE_LOG_PATH;
    }
    return terminal || dev_mode ? NXGLUE_LOG_NONE : NXGLUE_LOG_DEFAULT;
}

/* NXGLUE_LOG_APPEND (one name for every port) */
static inline int nxglue_log_append(void) {
    const char *v = getenv("NXGLUE_LOG_APPEND");
    return v && *v ? nxglue_env_bool(v, 0) : 0;
}

/* The standard file: <dir>/logs/<code>.log, code = prefix in lower case ("EXAMPLE" -> example.log). 0: does not fit. */
static inline int nxglue_log_default_path(char *buf, size_t cap, const char *dir, const char *prefix) {
    char code[64];
    size_t i = 0;
    for (; prefix && prefix[i] && i + 1 < sizeof code; i++) code[i] = (char)(prefix[i] >= 'A' && prefix[i] <= 'Z' ? prefix[i] + 32 : prefix[i]);
    code[i] = 0;
    if (!i) memcpy(code, "nxglue", 7), i = 6;
    size_t dl = strlen(dir), need = dl + 6 + i + 5;   /* <dir>/logs/<code>.log + NUL */
    if (need > cap) return 0;
    memcpy(buf, dir, dl), memcpy(buf + dl, "/logs/", 6), memcpy(buf + dl + 6, code, i), memcpy(buf + dl + 6 + i, ".log", 5);
    return 1;
}

static inline void nxglue_log__mkdirs(const char *file) {
    char d[1024];
    snprintf(d, sizeof d, "%s", file);
    char *sl = strrchr(d, '/');
    if (!sl || sl == d) return;
    *sl = 0;
    for (char *c = d + 1; *c; c++)
        if (*c == '/') { *c = 0; mkdir(d, 0755); *c = '/'; }
    mkdir(d, 0755);
}

static inline void nxglue_log__put(int fd, const char *p, size_t n, int *ok) {
    while (*ok && n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { *ok = 0; return; }   /* (a closed pipe / full disk: stop that copy, keep the others) */
        p += w, n -= (size_t)w;
    }
}

/* The tee process: copies pipe a -> fd out_a and pipe b -> fd out_b, both to the file, until both pipes close (the
 * game ended or crashed). It ignores the quit signals so it drains what the game wrote last; a group SIGKILL ends it. */
static inline void nxglue_log__tee_child(int ra, int rb, int out_a, int out_b, int file) {
    signal(SIGINT, SIG_IGN), signal(SIGTERM, SIG_IGN), signal(SIGHUP, SIG_IGN), signal(SIGQUIT, SIG_IGN), signal(SIGPIPE, SIG_IGN);
    struct pollfd p[2] = {{.fd = ra, .events = POLLIN}, {.fd = rb, .events = POLLIN}};
    int ok_a = 1, ok_b = 1, ok_f = 1, open_n = 2;
    char buf[16384];
    while (open_n) {
        if (poll(p, 2, -1) < 0) { if (errno == EINTR) continue; break; }
        for (int i = 0; i < 2; i++) {
            if (p[i].fd < 0 || !(p[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t n = read(p[i].fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { close(p[i].fd); p[i].fd = -1; open_n--; continue; }
            nxglue_log__put(i ? out_b : out_a, buf, (size_t)n, i ? &ok_b : &ok_a);
            nxglue_log__put(file, buf, (size_t)n, &ok_f);
        }
    }
    _exit(0);
}

/* Start the policy: first thing in main(), before any thread. path NULL = no file (stdout / stderr untouched apart
 * from line buffering). legacy_link: the old per-port file (<data root>/<log_name>) made a symlink to path (deprecated;
 * NULL = none). Returns 1 tee started, 2 inherited (a re-exec of a process that tees), 0 no file, -1 failed (the
 * reason on stderr; stdout / stderr untouched). */
static inline int nxglue_log_start(const char *path, int append, const char *legacy_link) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);
    const char *inh = getenv(NXGLUE_LOG_TEE_ENV);
    if (inh && *inh) { fprintf(stderr, "[log] v%d file=%s append=1 tee=inherited\n", NXGLUE_LOG_VERSION, inh); return 2; }
    if (!path || !*path) { fprintf(stderr, "[log] v%d file=- append=0 tee=0\n", NXGLUE_LOG_VERSION); return 0; }
    nxglue_log__mkdirs(path);
    if (!append) {
        char old[1100];
        snprintf(old, sizeof old, "%s.1", path);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) rename(path, old);
    }
    int file = open(path, O_WRONLY | O_CREAT | O_CLOEXEC | (append ? O_APPEND : O_TRUNC), 0644);
    if (file < 0) { fprintf(stderr, "[log] v%d file=%s: %s (no log file)\n", NXGLUE_LOG_VERSION, path, strerror(errno)); return -1; }
    int pa[2], pb[2];
    if (pipe(pa) != 0) { close(file); return -1; }
    if (pipe(pb) != 0) { close(pa[0]), close(pa[1]), close(file); return -1; }
    fflush(stdout), fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) { close(pa[0]), close(pa[1]), close(pb[0]), close(pb[1]), close(file); return -1; }
    if (pid == 0) {
        close(pa[1]), close(pb[1]);
        nxglue_log__tee_child(pa[0], pb[0], STDOUT_FILENO, STDERR_FILENO, file);
    }
    close(pa[0]), close(pb[0]), close(file);
    dup2(pa[1], STDOUT_FILENO), dup2(pb[1], STDERR_FILENO);
    close(pa[1]), close(pb[1]);
    setenv(NXGLUE_LOG_TEE_ENV, path, 1);
    char pids[24];
    snprintf(pids, sizeof pids, "%ld", (long)pid);
    setenv(NXGLUE_LOG_TEE_PID_ENV, pids, 1);
    if (legacy_link && *legacy_link) {
        struct stat st;
        if (lstat(legacy_link, &st) != 0 || S_ISLNK(st.st_mode) || S_ISREG(st.st_mode)) {
            unlink(legacy_link);
            const char *rel = strrchr(path, '/');
            char tgt[1100];
            /* relative when the file sits in <dir of the link>/logs/ (survives a moved data folder) */
            size_t dl = (size_t)(strrchr(legacy_link, '/') ? strrchr(legacy_link, '/') - legacy_link : 0);
            if (rel && dl && !strncmp(path, legacy_link, dl) && !strncmp(path + dl, "/logs/", 6)) snprintf(tgt, sizeof tgt, "logs%s", rel);
            else snprintf(tgt, sizeof tgt, "%s", path);
            if (symlink(tgt, legacy_link) != 0) fprintf(stderr, "[log] legacy link %s: %s\n", legacy_link, strerror(errno));
        }
    }
    fprintf(stderr, "[log] v%d file=%s append=%d tee=1\n", NXGLUE_LOG_VERSION, path, append);
    return 1;
}

/* At the end of the process (an atexit handler, and before an _exit that skips it): the game's last lines reach the
 * file and the original stdout before the process is gone, so a script that reads them right after the exit has them.
 * Waits at most 2 s for the tee. Safe to call more than once and without a tee. */
static inline void nxglue_log_finish(void) {
    const char *ps = getenv(NXGLUE_LOG_TEE_PID_ENV);
    long pid = ps ? strtol(ps, NULL, 10) : 0;
    if (pid <= 0) return;
    unsetenv(NXGLUE_LOG_TEE_PID_ENV);
    fflush(stdout), fflush(stderr);
    int nul = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (nul < 0) return;
    dup2(nul, STDOUT_FILENO), dup2(nul, STDERR_FILENO), close(nul);   /* (this process's ends of the pipes close) */
    for (int i = 0; i < 200; i++) {   /* 2 s */
        if (nxplat_proc_wait((NxplatProc)pid, false, NULL) != 0) return;   /* (ended, or not our child) */
        nxplat_sleep_ns(10 * 1000 * 1000);
    }
}
#endif /* !_WIN32 */
#endif
