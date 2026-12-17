// G0: the one log policy (shared/logpolicy/nxglue_logpolicy.h, owner 12-03 core-log; design research/core-log-20261203.md):
// which file, the env names and their deprecated aliases, the tee (stdout / stderr kept, a copy in the file, a crash's
// last lines kept), rotation, the re-exec marker, and the deprecation guard. SPDX-License-Identifier: MIT
#include "th.h"
#include "nxglue_envbool.h"
#include "nxglue_logpolicy.h"
#include <limits.h>
#include <sys/wait.h>

static void clear_env(void) {
    unsetenv("NXGLUE_LOG_FILE"), unsetenv("NXGLUE_LOG_APPEND"), unsetenv("TLOG_LOG_APPEND");
    unsetenv(NXGLUE_LOG_TEE_ENV), unsetenv(NXGLUE_LOG_TEE_PID_ENV);
}

static void t_log_want(void) {
    clear_env();
    const char *p = "x";
    CHECK(nxglue_log_want(1, 0, &p) == NXGLUE_LOG_NONE && !p);      // a terminal: no file
    CHECK(nxglue_log_want(0, 1, &p) == NXGLUE_LOG_NONE);            // dev mode: no file
    CHECK(nxglue_log_want(0, 0, &p) == NXGLUE_LOG_DEFAULT);         // a launcher / desktop start: the standard file
    setenv("NXGLUE_LOG_FILE", "0", 1);
    CHECK(nxglue_log_want(0, 0, &p) == NXGLUE_LOG_NONE);
    setenv("NXGLUE_LOG_FILE", "off", 1);
    CHECK(nxglue_log_want(0, 0, &p) == NXGLUE_LOG_NONE);
    setenv("NXGLUE_LOG_FILE", "1", 1);
    CHECK(nxglue_log_want(1, 1, &p) == NXGLUE_LOG_DEFAULT);         // asked for: even with a terminal / in dev mode
    setenv("NXGLUE_LOG_FILE", "/x/y.log", 1);
    CHECK(nxglue_log_want(1, 0, &p) == NXGLUE_LOG_PATH);
    CHECK_STR(p, "/x/y.log");
    clear_env();
}

static void t_log_default_path(void) {
    char b[256];
    CHECK(nxglue_log_default_path(b, sizeof b, "/d", "EXAMPLE"));
    CHECK_STR(b, "/d/logs/example.log");
    CHECK(nxglue_log_default_path(b, sizeof b, "/d", NULL));
    CHECK_STR(b, "/d/logs/nxglue.log");
    char longdir[300];
    memset(longdir, 0x61, sizeof longdir - 1), longdir[0] = 0x2f, longdir[sizeof longdir - 1] = 0;
    CHECK(!nxglue_log_default_path(b, sizeof b, longdir, "EXAMPLE"));   // does not fit: no file
}

static void t_log_append_alias(void) {
    clear_env();
    CHECK(nxglue_log_append() == 0);
    setenv("TLOG_LOG_APPEND", "1", 1);                               // a port spelling is not read (one env prefix)
    CHECK(nxglue_log_append() == 0);
    setenv("NXGLUE_LOG_APPEND", "1", 1);
    CHECK(nxglue_log_append() == 1);
    unsetenv("TLOG_LOG_APPEND");
    clear_env();
}

static char *slurp(const char *path) {
    static char buf[65536];
    buf[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return buf;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

// a process with stdout + stderr on a pipe (as under a launcher); body runs there; returns what that pipe got
static char *run_piped(void (*body)(const char *dir), const char *dir, int *status) {
    static char out[65536];
    int pp[2];
    CHECK(pipe(pp) == 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(pp[0]);
        dup2(pp[1], 1), dup2(pp[1], 2), close(pp[1]);
        body(dir);
        _exit(0);
    }
    close(pp[1]);
    size_t n = 0;
    ssize_t r;
    while ((r = read(pp[0], out + n, sizeof out - 1 - n)) > 0) n += (size_t)r;   // EOF once the game AND the tee ended
    out[n] = 0;
    close(pp[0]);
    waitpid(pid, status, 0);
    return out;
}

static void body_ok(const char *dir) {
    clear_env();
    char f[PATH_MAX], legacy[PATH_MAX];
    snprintf(f, sizeof f, "%s/logs/tlog.log", dir);
    snprintf(legacy, sizeof legacy, "%s/Tlog.log", dir);
    if (nxglue_log_start(f, 0, legacy) != 1) _exit(3);
    printf("OUT-LINE\n");
    fprintf(stderr, "ERR-LINE\n");
    nxglue_log_finish();
}

static void t_log_tee(void) {
    const char *dir = th_tmpdir();
    char f[PATH_MAX], legacy[PATH_MAX];
    snprintf(f, sizeof f, "%s/logs/tlog.log", dir);
    snprintf(legacy, sizeof legacy, "%s/Tlog.log", dir);
    int st;
    char *out = run_piped(body_ok, dir, &st);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    // stdout / stderr kept (the owner's rule: always), the file has the same lines
    CHECK(strstr(out, "OUT-LINE\n") && strstr(out, "ERR-LINE\n") && strstr(out, "[log] v1 file="));
    char *fl = slurp(f);
    CHECK(strstr(fl, "OUT-LINE\n") && strstr(fl, "ERR-LINE\n") && strstr(fl, "tee=1"));
    // the deprecated per-port name is a link to the standard file
    char tgt[PATH_MAX] = {0};
    CHECK(readlink(legacy, tgt, sizeof tgt - 1) > 0);
    CHECK_STR(tgt, "logs/tlog.log");
    CHECK(strstr(slurp(legacy), "OUT-LINE"));
    // a second run keeps the previous file as .1 (rotation) and starts a new one
    out = run_piped(body_ok, dir, &st);
    char f1[PATH_MAX + 8];
    snprintf(f1, sizeof f1, "%s.1", f);
    CHECK(strstr(slurp(f1), "OUT-LINE"));
    CHECK(strstr(slurp(f), "OUT-LINE"));
}

static void body_crash(const char *dir) {
    clear_env();
    char f[PATH_MAX];
    snprintf(f, sizeof f, "%s/c.log", dir);
    if (nxglue_log_start(f, 0, NULL) != 1) _exit(3);
    fprintf(stderr, "BEFORE-CRASH\n");
    signal(SIGABRT, SIG_DFL);
    abort();   // no atexit, no finish: the tee still drains
}

static void t_log_crash_kept(void) {
    const char *dir = th_tmpdir();
    char f[PATH_MAX];
    snprintf(f, sizeof f, "%s/c.log", dir);
    int st;
    char *out = run_piped(body_crash, dir, &st);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT);
    CHECK(strstr(out, "BEFORE-CRASH"));                              // (the read above ends when the tee ends)
    CHECK(strstr(slurp(f), "BEFORE-CRASH"));
}

static void body_inherited(const char *dir) {
    clear_env();
    setenv(NXGLUE_LOG_TEE_ENV, "/somewhere/x.log", 1);
    char f[PATH_MAX];
    snprintf(f, sizeof f, "%s/never.log", dir);
    _exit(nxglue_log_start(f, 0, NULL) == 2 && access(f, F_OK) != 0 ? 0 : 4);
}

static void t_log_reexec_inherits(void) {
    int st;
    char *out = run_piped(body_inherited, th_tmpdir(), &st);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK(strstr(out, "tee=inherited"));
}

static void body_none(const char *dir) {
    (void)dir;
    clear_env();
    if (nxglue_log_start(NULL, 0, NULL) != 0) _exit(5);
    printf("PLAIN\n");
}

static void t_log_no_file(void) {
    int st;
    char *out = run_piped(body_none, th_tmpdir(), &st);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK(strstr(out, "file=- ") && strstr(out, "PLAIN\n"));
}

// Owner rule (carry dropped plan steps): the deprecated aliases end at NXGLUE_LOG_LEGACY_UNTIL. Once VERSION reaches it,
// this fails until the <log_name> link is deleted (shared/logpolicy + sys-host plat/linux.c).
static void t_log_deprecations_guard(void) {
    char *v = slurp(NXGLUE_VERSION_FILE);
    int a = 0, b = 0, c = 0, ua = 0, ub = 0, uc = 0;
    CHECK(sscanf(v, "%d.%d.%d", &a, &b, &c) >= 2);
    CHECK(sscanf(NXGLUE_LOG_LEGACY_UNTIL, "%d.%d.%d", &ua, &ub, &uc) == 3);
    long have = a * 10000L + b * 100L + c, until = ua * 10000L + ub * 100L + uc;
    if (have >= until) {
        fprintf(stderr, "deprecated log aliases past v%s: delete the <log_name> link\n", NXGLUE_LOG_LEGACY_UNTIL);
        CHECK(have < until);
    }
}

static const th_case cases[] = {
    TH_CASE(t_log_want, "core-log policy 2"),
    TH_CASE(t_log_default_path, "core-log policy 2"),
    TH_CASE(t_log_append_alias, "core-log policy 4"),
    TH_CASE(t_log_tee, "core-log policy 1-3"),
    TH_CASE(t_log_crash_kept, "core-log policy 2"),
    TH_CASE(t_log_reexec_inherits, "core-log policy 2"),
    TH_CASE(t_log_no_file, "core-log policy 1"),
    TH_CASE(t_log_deprecations_guard, "core-log policy 4"),
};
TH_MAIN(cases)
