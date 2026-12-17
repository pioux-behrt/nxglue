// tools/gamebuild/gbos_posix.c: gbos.h for Linux, Android and macOS. SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "gbos.h"
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#define st_mtim st_mtimespec
#endif

double gbos_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
void gbos_sleep_ms(int ms) {
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}
long gbos_pid(void) { return (long)getpid(); }
void gbos_self_exe(const char *argv0, char *out, size_t n) {
#if defined(__linux__)
    ssize_t k = readlink("/proc/self/exe", out, n - 1);
    if (k > 0) { out[k] = 0; return; }
#elif defined(__APPLE__)
    uint32_t sz = (uint32_t)n;
    char tmp[PATH_MAX];
    if (_NSGetExecutablePath(out, &sz) == 0 && realpath(out, tmp)) { snprintf(out, n, "%s", tmp); return; }
#endif
    if (!gbos_realpath(argv0, out, n)) snprintf(out, n, "%s", argv0);
}
const char *gbos_host_triple(void) {
#if defined(__ANDROID__) && defined(__aarch64__)
    return "aarch64-linux-android";
#elif defined(__linux__) && defined(__x86_64__)
    return "x86_64-linux-gnu";
#elif defined(__linux__) && defined(__aarch64__)
    return "aarch64-linux-gnu";
#elif defined(__APPLE__) && defined(__aarch64__)
    return "aarch64-macos";
#elif defined(__APPLE__) && defined(__x86_64__)
    return "x86_64-macos";
#else
    return "";
#endif
}
const char *gbos_exe(void) { return ""; }
const char *gbos_zig_pack(void) { return "zig.tar.xz"; }
void gbos_user_data(char *out, size_t n) {
    out[0] = 0;
    const char *home = getenv("HOME");
#if defined(__APPLE__)
    if (home && *home == '/') snprintf(out, n, "%s/Library/Application Support", home);
#else
    const char *x = getenv("XDG_DATA_HOME");
    if (x && *x == '/') snprintf(out, n, "%s", x);
    else if (home && *home == '/') snprintf(out, n, "%s/.local/share", home);
#endif
}
static volatile sig_atomic_t *g_flag;
static void on_stop(int sig) { (void)sig; if (g_flag) *g_flag = 1; }
void gbos_on_stop(volatile sig_atomic_t *flag) {
    g_flag = flag;
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa = {0};
    sa.sa_handler = on_stop;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
#if defined(__linux__)
    prctl(PR_SET_PDEATHSIG, SIGTERM);  // (the app is killed: stop as on a cancel; objects kept)
#endif
}

int gbos_ncores(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n < 1 ? 1 : (int)n;
}
long gbos_mem_available_mb(void) { return -1; }
long gbos_free_mb(const char *path) {
    struct statvfs s;
    if (statvfs(path, &s) != 0) return -1;
    return (long)((unsigned long long)s.f_bavail * s.f_frsize / (1024 * 1024));
}

bool gbos_realpath(const char *p, char *out, size_t n) {
    char tmp[PATH_MAX];
    if (!realpath(p, tmp)) return false;
    snprintf(out, n, "%s", tmp);
    return true;
}
bool gbos_is_abs(const char *p) { return p[0] == '/'; }
int gbos_mkdir(const char *p) { return mkdir(p, 0755); }
bool gbos_rename(const char *from, const char *to) { return rename(from, to) == 0; }
bool gbos_link(const char *from, const char *to) { return link(from, to) == 0; }
bool gbos_fsync(int fd) { return fsync(fd) == 0; }
bool gbos_can_run(const char *p) { return access(p, X_OK) == 0; }
bool gbos_can_write(const char *dir) { return access(dir, W_OK) == 0; }
void gbos_touch(const char *p) { utimensat(AT_FDCWD, p, NULL, 0); }
bool gbos_stamp(const char *p, char *out, size_t n) {
    struct stat st;
    if (stat(p, &st) != 0) return false;
    snprintf(out, n, "%llu:%llu:%llu:%lld.%09ld", (unsigned long long)st.st_dev, (unsigned long long)st.st_ino,
             (unsigned long long)st.st_size, (long long)st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
    return true;
}
static GbosWalkFn g_walk;
static void *g_walk_ctx;
static int walk_cb(const char *p, const struct stat *st, int flag, struct FTW *f) {
    (void)f;
    if (flag == FTW_F || flag == FTW_SL)
        return g_walk(p, (unsigned long long)st->st_size, (double)st->st_mtim.tv_sec + st->st_mtim.tv_nsec / 1e9, false, g_walk_ctx) ? 0 : 1;
    if (flag == FTW_DP) return g_walk(p, 0, 0, true, g_walk_ctx) ? 0 : 1;
    return 0;
}
void gbos_walk(const char *dir, GbosWalkFn cb, void *ctx) {
    GbosWalkFn sw = g_walk;
    void *sc = g_walk_ctx;
    g_walk = cb, g_walk_ctx = ctx;
    nftw(dir, walk_cb, 16, FTW_DEPTH | FTW_PHYS);
    g_walk = sw, g_walk_ctx = sc;
}

int gbos_lock_open(const char *path) { return open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0666); }
int gbos_lock(int fd, int how) {
    return flock(fd, (how & GBOS_LOCK_EX ? LOCK_EX : LOCK_SH) | (how & GBOS_LOCK_NB ? LOCK_NB : 0));
}

// a FIFO (open for writing without blocking: no reader = no progress, never a hang), or a plain file
int gbos_progress_open(const char *name) {
    int fd = open(name, O_WRONLY | O_CREAT | O_TRUNC | O_NONBLOCK | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    return fd;
}

// Every child runs under a small runner (this same binary, --child): it is the leader of its own process group,
// dies with the tool (PR_SET_PDEATHSIG) and takes the whole group with it, so `zig cc` and the clang it starts
// both end when the tool is stopped or killed.
static volatile sig_atomic_t g_child_stop;
int gbos_child_main(int argc, char **argv) {  // gamebuild --child <ppid> <log> -- argv...
    if (argc < 5 || strcmp(argv[4], "--")) return 127;
    pid_t want_parent = (pid_t)atol(argv[2]);
    setpgid(0, 0);
#if defined(__linux__)
    prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
    if (getppid() != want_parent) return 126;  // (the tool died before we got here)
    int fd = open(argv[3], O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
    g_flag = &g_child_stop;
    struct sigaction sa = {0};
    sa.sa_handler = on_stop;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL), signal(SIGINT, SIG_DFL), signal(SIGHUP, SIG_DFL);
#if defined(__linux__)
        prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
        execvp(argv[5], argv + 5);
        fprintf(stderr, "gamebuild: can't run %s: %s\n", argv[5], strerror(errno));
        _exit(127);
    }
    if (pid < 0) return 125;
    int st = 0;
    double stop_at = 0;
    for (;;) {
        pid_t r = waitpid(pid, &st, g_child_stop ? WNOHANG : 0);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) break;
        if (g_child_stop) {
            double t = gbos_now();
            if (!stop_at) { stop_at = t; kill(-getpid(), SIGTERM); }       // (us too: the handler only sets the flag)
            else if (t - stop_at > 2.0) { kill(-getpid(), SIGKILL); }      // (and us: the group is gone)
            gbos_sleep_ms(20);
        }
    }
    if (g_child_stop) kill(-getpid(), SIGKILL);  // (anything the compiler left in the group)
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
}
GbosProc gbos_spawn(const char *self, char *const *argv, const char *log, const char *const *env) {
    char pp[32];
    snprintf(pp, sizeof pp, "%ld", (long)getpid());
    int n = 0;
    while (argv[n]) n++;
    char **a = calloc((size_t)n + 6, sizeof *a);
    if (!a) return 0;
    a[0] = (char *)self, a[1] = "--child", a[2] = pp, a[3] = (char *)log, a[4] = "--";
    for (int i = 0; i < n; i++) a[5 + i] = argv[i];
    pid_t pid = fork();
    if (pid == 0) {
        for (int i = 0; env && env[i]; i += 2) setenv(env[i], env[i + 1], 1);
        signal(SIGTERM, SIG_DFL), signal(SIGINT, SIG_DFL), signal(SIGHUP, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        execv(self, a);
        _exit(127);
    }
    free(a);
    return pid > 0 ? (GbosProc)pid : 0;
}
int gbos_poll(GbosProc p) {
    int st;
    pid_t r = waitpid((pid_t)p, &st, WNOHANG);
    if (r == 0) return -1;
    if (r < 0) return 255;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
}
void gbos_stop(GbosProc p, bool hard) {
    if (hard) kill(-(pid_t)p, SIGKILL), kill((pid_t)p, SIGKILL);
    else kill((pid_t)p, SIGTERM);  // (the runner ends its group: TERM, KILL after 2 s)
}
void gbos_reap(GbosProc p) { while (waitpid((pid_t)p, NULL, 0) < 0 && errno == EINTR) {} }
void gbos_capture(char *const *argv, char *out, size_t n) {
    out[0] = 0;
    int pfd[2];
    if (pipe(pfd) != 0) return;
    pid_t p = fork();
    if (p == 0) {
        int nul = open("/dev/null", O_RDWR);
        dup2(pfd[1], 1), dup2(nul, 2), dup2(nul, 0);
        close(pfd[0]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    size_t got = 0;
    ssize_t k;
    while (p > 0 && got < n - 1 && (k = read(pfd[0], out + got, n - 1 - got)) > 0) got += (size_t)k;
    out[got] = 0;
    close(pfd[0]);
    if (p > 0) waitpid(p, NULL, 0);
}
// xz | tar (GNU or busybox tar; xz is on every target incl. ROCKNIX, zstd is not), tar -J when there is no xz; an xz
// failure leaves <dir>/.unpack-failed (tar alone can't tell a cut stream)
void gbos_unpack_argv(const char *archive, const char *dir, char **argv, int max) {
    static const char *const ua[] = {
#if defined(__ANDROID__)
        "/system/bin/sh",
#else
        "/bin/sh",
#endif
        "-c",
        "if command -v xz >/dev/null 2>&1; then { xz -dc -- \"$1\" || echo xz > \"$2/.unpack-failed\"; } | tar -xf - -C \"$2\";"
        " else tar -xJf \"$1\" -C \"$2\"; fi", "sh", NULL};
    int k = 0;
    for (; ua[k] && k < max - 3; k++) argv[k] = (char *)ua[k];
    argv[k++] = (char *)archive, argv[k++] = (char *)dir, argv[k] = NULL;
}
