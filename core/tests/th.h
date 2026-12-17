// tests/th.h: a tiny single-header test harness (plain C11 + POSIX). From input-host tests/th.h (same authors, MIT; first from
// gfx-host tests/util/th.h), with expected failures (TH_XCASE) and the hw_ tag notes left as they were.
// SPDX-License-Identifier: MIT
//
// Each test runs in its own forked child, so a crash, a leaked instance (one per process, CONTRACTS §6) or a
// hung call can't affect the next test. Tests whose name starts with hw_ need real hardware (CONTRACTS §4, the hw
// tag) and are never run here.
//
// Verdicts. The child reports to the parent over a pipe that only the harness writes:
//   PASS  the test body returned, th_end_hook (if set) returned, and no EXPECT failed: the child then writes the
//         end marker 'P' and exits 0. Exit status 0 without the marker is a FAIL: something ended the process
//         mid-test (an exit(0) / _exit(0) in the library or a helper), so the checks after it never ran.
//   SKIP  TH_SKIP(reason): the child writes 'S' and the reason, then exits 77. Exit 77 without that is a FAIL.
//   FAIL  anything else: a failed CHECK (exit 1), failed EXPECTs, a signal, the timeout.
// Each test gets its own scratch folder (th_tmpdir()), made by the parent before the fork and removed by the parent
// after the child ends, whatever the verdict, so a failed CHECK leaves no temp folder behind.
//
// Usage, in one test file:
//     static void t_something(void) { CHECK(1 + 1 == 2); }
//     static const th_case cases[] = { TH_CASE(t_something, "CONTRACTS §0"), };
//     TH_MAIN(cases)
// Command line: an optional substring filter; a filter that matches no test is a failure (exit 1), unless
// TH_ALLOW_EMPTY=1 (tests/b2/run.sh sets it: it runs every binary with one filter and checks the total itself).
// Environment: TH_TIMEOUT, seconds per test: default 60; 0, empty or not a number gives the default (a timeout is
// never disabled); at most 3600. The parent enforces it too (SIGKILL), so a child that blocks SIGALRM still ends.
// Output: one line per test ("PASS name [ref]", "FAIL name [ref]", "SKIP name [ref]: reason") and a summary line
// "th-summary <file> total=N pass=N fail=N skip=N".
#pragma once
#if !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
// Windows (windows-android plan W3, G0 row wine-unit): no fork, so each test runs in a child process of this same
// executable (CreateProcess), told which case by the environment (TH__CASE, its scratch folder TH__TMP, its marker
// file TH__MARK: the verdict pipe's stand-in). Same verdicts, timeout (TerminateProcess) and output; an exception
// that ends the child is reported with its code. th_spawn_case runs a case named sub_* the same way with its stderr
// captured (normal runs skip those): the stand-in for a test's own fork.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#else
#include <ftw.h>
#include <sys/wait.h>
#endif

typedef void (*th_fn)(void);
typedef struct th_case {
    const char *name;
    th_fn fn;
    const char *ref;     // the CONTRACTS section / id the test checks
    const char *xfail;   // NULL, or why the test is expected to fail now (its milestone has not landed)
} th_case;
#define TH_CASE(fn, ref) { #fn, fn, ref, NULL }
// An expected failure (sys-host): a FAIL is reported as "XFAIL name [ref]: why" and does not fail the run; a PASS is
// "XPASS" and does fail it, so the mark is removed in the commit that makes the test pass (CONTRACTS 7.2).
#define TH_XCASE(fn, ref, why) { #fn, fn, ref, why }

#define TH_EXIT_PASS 0
#define TH_EXIT_FAIL 1
#define TH_EXIT_SKIP 77
#define TH_TIMEOUT_DEFAULT 60u
#define TH_TIMEOUT_MAX 3600u

static int th__soft_failures;
static const char *th__current;
static int th__marker_fd = -1;        // the child's end of the verdict pipe
static char th__tmp[200];             // this test's scratch folder (th_tmpdir)
// Called in the child after the test body returns and before the end marker: a check every test must pass at its
// end (b2.h: nothing the library made is still alive). It may CHECK (fail at once) or EXPECT.
static void (*th_end_hook)(void);

// The scratch folder of the running test ("" outside a test): removed by the parent when the test ends.
static inline const char *th_tmpdir(void) { return th__tmp; }

static inline void th__report(const char *file, int line, const char *fmt, ...) {
    va_list ap;
    fprintf(stdout, "    %s:%d: ", file, line);
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);
}

static inline void th__die(void) {
    fflush(stdout);
    fflush(stderr);
    _exit(TH_EXIT_FAIL);
}

// Fatal check: the test stops here.
#define CHECK(c) do { if (!(c)) { th__report(__FILE__, __LINE__, "CHECK failed: %s", #c); th__die(); } } while (0)
#define CHECKF(c, ...) do { if (!(c)) { th__report(__FILE__, __LINE__, __VA_ARGS__); th__die(); } } while (0)
// Non-fatal check: the test goes on and fails at its end.
#define EXPECT(c) do { if (!(c)) { th__report(__FILE__, __LINE__, "EXPECT failed: %s", #c); th__soft_failures++; } } while (0)

#define CHECK_EQ(a, b) do { uint64_t th_a_ = (uint64_t)(a), th_b_ = (uint64_t)(b); \
    if (th_a_ != th_b_) { th__report(__FILE__, __LINE__, "CHECK_EQ failed: %s == %s (0x%" PRIx64 " vs 0x%" PRIx64 ")", \
                                     #a, #b, th_a_, th_b_); th__die(); } } while (0)
#define EXPECT_EQ(a, b) do { uint64_t th_a_ = (uint64_t)(a), th_b_ = (uint64_t)(b); \
    if (th_a_ != th_b_) { th__report(__FILE__, __LINE__, "EXPECT_EQ failed: %s == %s (0x%" PRIx64 " vs 0x%" PRIx64 ")", \
                                     #a, #b, th_a_, th_b_); th__soft_failures++; } } while (0)
#define CHECK_STR(a, b) do { const char *th_a_ = (a), *th_b_ = (b); \
    if (!th_a_ || !th_b_ || strcmp(th_a_, th_b_) != 0) { th__report(__FILE__, __LINE__, \
        "CHECK_STR failed: %s == \"%s\" (got \"%s\")", #a, th_b_ ? th_b_ : "(null)", th_a_ ? th_a_ : "(null)"); \
        th__die(); } } while (0)
#define EXPECT_STR(a, b) do { const char *th_a_ = (a), *th_b_ = (b); \
    if (!th_a_ || !th_b_ || strcmp(th_a_, th_b_) != 0) { th__report(__FILE__, __LINE__, \
        "EXPECT_STR failed: %s == \"%s\" (got \"%s\")", #a, th_b_ ? th_b_ : "(null)", th_a_ ? th_a_ : "(null)"); \
        th__soft_failures++; } } while (0)

static inline void th__write_all(int fd, const char *p, size_t n) {
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return;
        p += w, n -= (size_t)w;
    }
}

// TH_SKIP(fmt, ...): the reason must start with the tag its tests/b2/expected-skips.txt entry gives ("B3: ...",
// "M1b: ..."); run.sh fails on a skip the list doesn't expect. A test may run its B2 checks first and skip the
// rest: an EXPECT that failed before the skip makes it a FAIL (no marker is written), never a SKIP.
__attribute__((format(printf, 1, 2), noreturn)) static inline void th__skip(const char *fmt, ...) {
    char reason[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(reason, sizeof reason, fmt, ap);
    va_end(ap);
    for (char *s = reason; *s; s++)
        if (*s == '\n') *s = ' ';
    if (th__soft_failures) {
        fprintf(stdout, "    %d check(s) failed before the skip (%s): FAIL\n", th__soft_failures, reason);
        fflush(stdout);
        fflush(stderr);
        _exit(TH_EXIT_FAIL);
    }
    fprintf(stdout, "    skip: %s\n", reason);
    fflush(stdout);
    fflush(stderr);
    if (th__marker_fd >= 0) {
        th__write_all(th__marker_fd, "S", 1);
        th__write_all(th__marker_fd, reason, strlen(reason));
    }
    _exit(TH_EXIT_SKIP);
}
#define TH_SKIP(...) th__skip(__VA_ARGS__)

// ---- the parent's side
#ifndef _WIN32
static inline int th__rm_cb(const char *p, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb, (void)flag, (void)ftw;
    remove(p);
    return 0;
}
static inline int th__open_cb(const char *p, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)ftw;
    if (flag == FTW_D || flag == FTW_DNR) chmod(p, (sb->st_mode & 07777) | 0700);   // a test may lock a folder
    return 0;
}
static inline void th__rmrf(const char *dir) {
    if (!dir[0]) return;
    nftw(dir, th__open_cb, 16, FTW_PHYS);
    nftw(dir, th__rm_cb, 16, FTW_DEPTH | FTW_PHYS);
}
#endif

static inline unsigned th__timeout(void) {
    const char *t = getenv("TH_TIMEOUT");
    char *end = NULL;
    unsigned long v = t && *t ? strtoul(t, &end, 10) : 0;
    if (!t || !*t || (end && *end) || v == 0) return TH_TIMEOUT_DEFAULT;   // never "no timeout"
    return v > TH_TIMEOUT_MAX ? TH_TIMEOUT_MAX : (unsigned)v;
}

enum { TH_V_PASS, TH_V_FAIL, TH_V_SKIP };
#ifndef _WIN32
static inline double th__now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

// runs c in a child; returns TH_V_*; reason gets the skip reason
static inline int th__run_one(const th_case *c, unsigned timeout, char *reason, size_t reason_n) {
    reason[0] = 0;
    char tmp[sizeof th__tmp];
    const char *base = getenv("TMPDIR");
    snprintf(tmp, sizeof tmp, "%s/th-XXXXXX", base && *base ? base : "/tmp");
    if (!mkdtemp(tmp)) { printf("    th: mkdtemp(%s): %s\n", tmp, strerror(errno)); return TH_V_FAIL; }
    int fds[2];
    if (pipe(fds) != 0) { perror("pipe"); th__rmrf(tmp); return TH_V_FAIL; }
    sigset_t chld, old;
    sigemptyset(&chld);
    sigaddset(&chld, SIGCHLD);
    sigprocmask(SIG_BLOCK, &chld, &old);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        sigprocmask(SIG_SETMASK, &old, NULL);
        close(fds[0]), close(fds[1]);
        th__rmrf(tmp);
        return TH_V_FAIL;
    }
    if (pid == 0) {
        sigprocmask(SIG_SETMASK, &old, NULL);
        close(fds[0]);
        th__marker_fd = fds[1];
        fcntl(th__marker_fd, F_SETFD, FD_CLOEXEC);
        snprintf(th__tmp, sizeof th__tmp, "%s", tmp);
        th__current = c->name;
        alarm(timeout);
        c->fn();
        if (th_end_hook) th_end_hook();
        fflush(stdout);
        fflush(stderr);
        if (th__soft_failures) _exit(TH_EXIT_FAIL);
        th__write_all(th__marker_fd, "P", 1);    // the end marker: the body returned normally
        _exit(TH_EXIT_PASS);
    }
    close(fds[1]);
    int st = 0, done = 0, timed_out = 0;
    double deadline = th__now() + timeout + 5.0;   // the child's alarm fires first; this is the backstop
    while (!done) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) { done = 1; break; }
        if (w < 0 && errno != EINTR) { perror("waitpid"); break; }
        double left = deadline - th__now();
        if (left <= 0) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
            timed_out = done = 1;
            break;
        }
        struct timespec ts = { (time_t)left, (long)((left - (double)(time_t)left) * 1e9) };
        sigtimedwait(&chld, NULL, &ts);
    }
    sigprocmask(SIG_SETMASK, &old, NULL);
    // the marker was written before the child exited, so it is in the pipe now; never block on it (a grandchild
    // that kept the write end open must not hang the run)
    char msg[600];
    size_t got = 0;
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    for (ssize_t r; got < sizeof msg - 1 && (r = read(fds[0], msg + got, sizeof msg - 1 - got)) > 0;) got += (size_t)r;
    msg[got] = 0;
    close(fds[0]);
    th__rmrf(tmp);
    if (!done) return TH_V_FAIL;
    if (timed_out) { printf("    killed by the harness: no exit after %u s (timeout)\n", timeout); return TH_V_FAIL; }
    if (WIFSIGNALED(st)) {
        int sig = WTERMSIG(st);
        printf("    killed by signal %d%s\n", sig, sig == SIGALRM ? " (timeout)" : "");
        return TH_V_FAIL;
    }
    if (!WIFEXITED(st)) return TH_V_FAIL;
    int code = WEXITSTATUS(st);
    if (code == TH_EXIT_PASS) {
        if (got == 1 && msg[0] == 'P') return TH_V_PASS;
        printf("    exit status 0 without the end marker: the process ended before the test body returned "
               "(an exit(0) / _exit(0) mid-test), so its later checks never ran\n");
        return TH_V_FAIL;
    }
    if (code == TH_EXIT_SKIP) {
        if (got > 1 && msg[0] == 'S') {
            size_t l = got - 1 < reason_n - 1 ? got - 1 : reason_n - 1;
            memcpy(reason, msg + 1, l);
            reason[l] = 0;
            return TH_V_SKIP;
        }
        printf("    exit status %d without TH_SKIP: not a skip\n", TH_EXIT_SKIP);
        return TH_V_FAIL;
    }
    if (code != TH_EXIT_FAIL) printf("    exit status %d\n", code);
    return TH_V_FAIL;
}
#else
static inline void th__rmrf(const char *dir) {
    if (!dir[0]) return;
    char pat[MAX_PATH + 8];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char p[MAX_PATH + 8];
            snprintf(p, sizeof p, "%s\\%s", dir, fd.cFileName);
            SetFileAttributesA(p, FILE_ATTRIBUTE_NORMAL);   // (a test may lock a file)
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) th__rmrf(p);
            else DeleteFileA(p);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
}
// a fresh scratch folder (TMPDIR, else the user's temp folder) and its marker file's path beside it
static inline int th__mktmp(char *tmp, size_t n, char *mark, size_t mn) {
    static unsigned seq;
    char base[MAX_PATH];
    const char *b = getenv("TMPDIR");
    if (b && *b) snprintf(base, sizeof base, "%s", b);
    else if (!GetTempPathA(sizeof base, base)) return 0;
    size_t bl = strlen(base);
    if (bl && (base[bl - 1] == '\\' || base[bl - 1] == '/')) base[bl - 1] = 0;
    for (int tries = 0; tries < 100; tries++) {
        snprintf(tmp, n, "%s\\th-%lu-%u", base, (unsigned long)GetCurrentProcessId(), seq++);
        if (CreateDirectoryA(tmp, NULL)) { snprintf(mark, mn, "%s.mark", tmp); DeleteFileA(mark); return 1; }
    }
    return 0;
}
static inline HANDLE th__inheritable(HANDLE h) {
    HANDLE d = NULL;
    if (h && h != INVALID_HANDLE_VALUE) DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d, 0, TRUE, DUPLICATE_SAME_ACCESS);
    return d;
}
// Run case `name` of this executable in a child; err_to: its stderr (NULL: ours). Returns 0 and the exit code, 1 on
// the timeout (the child is ended), -1 if it could not start.
static inline int th__spawn(const char *name, const char *tmp, const char *mark, HANDLE err_to, unsigned timeout, DWORD *code) {
    char exe[MAX_PATH], cmd[MAX_PATH + 4];
    if (!GetModuleFileNameA(NULL, exe, sizeof exe)) return -1;
    snprintf(cmd, sizeof cmd, "\"%s\"", exe);
    SetEnvironmentVariableA("TH__CASE", name);
    SetEnvironmentVariableA("TH__TMP", tmp);
    SetEnvironmentVariableA("TH__MARK", mark);
    STARTUPINFOA si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = th__inheritable(GetStdHandle(STD_INPUT_HANDLE));
    si.hStdOutput = th__inheritable(GetStdHandle(STD_OUTPUT_HANDLE));
    si.hStdError = err_to ? err_to : th__inheritable(GetStdHandle(STD_ERROR_HANDLE));
    PROCESS_INFORMATION pi;
    fflush(stdout);
    fflush(stderr);
    BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    SetEnvironmentVariableA("TH__CASE", NULL);
    SetEnvironmentVariableA("TH__TMP", NULL);
    SetEnvironmentVariableA("TH__MARK", NULL);
    if (si.hStdInput) CloseHandle(si.hStdInput);
    if (si.hStdOutput) CloseHandle(si.hStdOutput);
    if (!err_to && si.hStdError) CloseHandle(si.hStdError);
    if (!ok) { printf("    th: CreateProcess: error %lu\n", (unsigned long)GetLastError()); return -1; }
    int r = 0;
    // (the child has no alarm: the parent's wait is the timeout, as the POSIX backstop plus 5 s)
    if (WaitForSingleObject(pi.hProcess, (timeout + 5) * 1000u) == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 124);
        WaitForSingleObject(pi.hProcess, INFINITE);
        r = 1;
    }
    GetExitCodeProcess(pi.hProcess, code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return r;
}
static inline size_t th__read_file(const char *path, char *buf, size_t n) {
    size_t got = 0;
    FILE *f = fopen(path, "rb");
    if (f) { got = fread(buf, 1, n - 1, f); fclose(f); }
    buf[got] = 0;
    return got;
}
static inline int th__run_one(const th_case *c, unsigned timeout, char *reason, size_t reason_n) {
    reason[0] = 0;
    char tmp[sizeof th__tmp], mark[sizeof th__tmp + 8];
    if (!th__mktmp(tmp, sizeof tmp, mark, sizeof mark)) { printf("    th: no scratch folder\n"); return TH_V_FAIL; }
    DWORD code = 1;
    int r = th__spawn(c->name, tmp, mark, NULL, timeout, &code);
    char msg[600];
    size_t got = th__read_file(mark, msg, sizeof msg);
    DeleteFileA(mark);
    th__rmrf(tmp);
    if (r < 0) return TH_V_FAIL;
    if (r > 0) { printf("    killed by the harness: no exit after %u s (timeout)\n", timeout); return TH_V_FAIL; }
    if (code >= 0xC0000000u) { printf("    ended by exception 0x%08lx\n", (unsigned long)code); return TH_V_FAIL; }
    if (code == TH_EXIT_PASS) {
        if (got == 1 && msg[0] == 'P') return TH_V_PASS;
        printf("    exit status 0 without the end marker: the process ended before the test body returned "
               "(an exit(0) / _exit(0) mid-test), so its later checks never ran\n");
        return TH_V_FAIL;
    }
    if (code == TH_EXIT_SKIP) {
        if (got > 1 && msg[0] == 'S') {
            size_t l = got - 1 < reason_n - 1 ? got - 1 : reason_n - 1;
            memcpy(reason, msg + 1, l);
            reason[l] = 0;
            return TH_V_SKIP;
        }
        printf("    exit status %d without TH_SKIP: not a skip\n", TH_EXIT_SKIP);
        return TH_V_FAIL;
    }
    if (code != TH_EXIT_FAIL) printf("    exit status %lu\n", (unsigned long)code);
    return TH_V_FAIL;
}
// From inside a test: run this executable's case `name` (a sub_* case) in a child of its own, its stderr into err
// (NUL-terminated). Returns the child's exit code (an exception's code if one ended it); ~0u if it did not run.
__attribute__((unused)) static unsigned th_spawn_case(const char *name, char *err, size_t errn) {
    char tmp[sizeof th__tmp], mark[sizeof th__tmp + 8], epath[sizeof th__tmp + 8];
    if (!th__mktmp(tmp, sizeof tmp, mark, sizeof mark)) return ~0u;
    snprintf(epath, sizeof epath, "%s.err", tmp);
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE eh = CreateFileA(epath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD code = ~0u;
    int r = eh == INVALID_HANDLE_VALUE ? -1 : th__spawn(name, tmp, mark, eh, th__timeout(), &code);
    if (eh != INVALID_HANDLE_VALUE) CloseHandle(eh);
    if (err && errn) th__read_file(epath, err, errn);
    DeleteFileA(epath);
    DeleteFileA(mark);
    th__rmrf(tmp);
    return r < 0 ? ~0u : (unsigned)code;
}
// The child: run the one case the parent named, as the POSIX fork child does.
static inline int th__child(const th_case *cases, size_t n, const char *name) {
    const th_case *c = NULL;
    for (size_t i = 0; i < n && !c; i++)
        if (!strcmp(cases[i].name, name)) c = &cases[i];
    if (!c) { printf("    th: no case %s\n", name); return TH_EXIT_FAIL; }
    const char *tmp = getenv("TH__TMP"), *mark = getenv("TH__MARK");
    snprintf(th__tmp, sizeof th__tmp, "%s", tmp ? tmp : "");
    if (mark && *mark) th__marker_fd = _open(mark, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, _S_IREAD | _S_IWRITE);
    th__current = c->name;
    c->fn();
    if (th_end_hook) th_end_hook();
    fflush(stdout);
    fflush(stderr);
    if (th__soft_failures) _exit(TH_EXIT_FAIL);
    th__write_all(th__marker_fd, "P", 1);
    if (th__marker_fd >= 0) _close(th__marker_fd);
    _exit(TH_EXIT_PASS);
}
#endif

static inline int th_main(int argc, char **argv, const th_case *cases, size_t n, const char *file) {
    const char *filter = argc > 1 && argv[1][0] ? argv[1] : NULL;
    unsigned timeout = th__timeout();
    unsigned pass = 0, fail = 0, skip = 0, total = 0, xfail = 0, xpass = 0;
#ifndef _WIN32
    setvbuf(stdout, NULL, _IOLBF, 0);
#else
    setvbuf(stdout, NULL, _IONBF, 0);   // (UCRT has no line buffering, and _IOLBF with size 0 is an invalid parameter)
    const char *only = getenv("TH__CASE");
    if (only && *only) return th__child(cases, n, only);
#endif
    for (size_t i = 0; i < n; i++) {
        const th_case *c = &cases[i];
#ifdef _WIN32
        if (!strncmp(c->name, "sub_", 4)) continue;   // (run only by th_spawn_case)
#endif
        if (filter && !strstr(c->name, filter)) continue;
        total++;
        const char *hw = getenv("TH_HW");   // (TH_HW=1: the bench harness on a board, make test-hw)
        if (strncmp(c->name, "hw_", 3) == 0 && !(hw && strcmp(hw, "1") == 0)) {
            printf("SKIP %s [%s]: hw: needs a board; never run on lavapipe (CONTRACTS §4)\n", c->name, c->ref);
            skip++;
            continue;
        }
        printf("---- %s\n", c->name);
        char reason[512];
        int v = th__run_one(c, timeout, reason, sizeof reason);
        if (c->xfail && v == TH_V_PASS) { printf("XPASS %s [%s]: expected to fail (%s): remove the mark\n", c->name, c->ref, c->xfail); xpass++; }
        else if (c->xfail && v == TH_V_FAIL) { printf("XFAIL %s [%s]: %s\n", c->name, c->ref, c->xfail); xfail++; }
        else if (v == TH_V_PASS) { printf("PASS %s [%s]\n", c->name, c->ref); pass++; }
        else if (v == TH_V_SKIP) { printf("SKIP %s [%s]: %s\n", c->name, c->ref, reason); skip++; }
        else { printf("FAIL %s [%s]\n", c->name, c->ref); fail++; }
    }
    printf("th-summary %s total=%u pass=%u fail=%u skip=%u xfail=%u xpass=%u\n", file, total, pass, fail, skip, xfail, xpass);
    if (total == 0) {
        const char *empty = getenv("TH_ALLOW_EMPTY");
        if (!(empty && strcmp(empty, "1") == 0)) {
            printf("th: no test in %s matches \"%s\"\n", file, filter ? filter : "");
            return 1;
        }
    }
    return fail || xpass ? 1 : 0;
}

#define TH_MAIN(cases) \
    int main(int argc, char **argv) { return th_main(argc, argv, cases, sizeof(cases) / sizeof(cases[0]), __FILE__); }
