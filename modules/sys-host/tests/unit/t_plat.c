// tests/unit/t_plat.c: the platform layer (CONTRACTS 4.4), Linux. Each case runs in its own child (th.h), so
// syshost_plat_init's once-per-process state is fresh per case. SPDX-License-Identifier: MIT
#include "../th.h"
#include <malloc.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include "syshost_plat.h"
#include "plat_internal.h"
#include "../../src/front/nxglue_debug.h"

// The layer sends stderr to a log in the data folder when stderr is no terminal, except in dev mode (an "extracted"
// folder in the working directory): each case works in its scratch folder, in dev mode, so nothing lands in $HOME.
static SyshostPlatConfig cfg_of(const char *prefix) {
    char d[1024];
    snprintf(d, sizeof d, "%s/extracted", th_tmpdir());
    mkdir(d, 0755);
    CHECK(chdir(th_tmpdir()) == 0);
    SyshostPlatConfig c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c, c.abi = NXGLUE_ABI;
    c.env_prefix = prefix, c.app_name = "test-app", c.exe_label = "TestApp", c.data_dir_name = "test-app", c.log_name = "TestApp.log";
    return c;
}
// stderr into a file of the test's scratch folder (the layer logs there); returns its path
static int saved_stderr = -1;
static const char *stderr_to_file(void) {
    static char p[1024];
    snprintf(p, sizeof p, "%s/stderr.txt", th_tmpdir());
    fflush(stderr);
    saved_stderr = dup(2);
    CHECK(freopen(p, "w", stderr) != NULL);
    setvbuf(stderr, NULL, _IONBF, 0);
    return p;
}
static bool file_has(const char *path, const char *needle) {  // (stderr back where it was first: CHECK lines)
    fflush(stderr);
    if (saved_stderr >= 0) dup2(saved_stderr, 2), close(saved_stderr), saved_stderr = -1;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    static char b[65536];
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    return strstr(b, needle) != NULL;
}

static void t_plat_config_checks(void) {
    SyshostPlatConfig c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(NULL), SYSHOST_E_INVALID);
    c.size = 8;
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_E_INVALID);
    c = cfg_of("TPFX"), c.flags = 0x80;
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_E_INVALID);
    c = cfg_of("TPFX"), c.reserved = 1;
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_E_INVALID);
    c = cfg_of("TPFX"), c.abi = 0;
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_E_ABI);
    c.abi = NXGLUE_ABI + 1;
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_E_ABI);
    c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    CHECK_STR(hh_plat.env_prefix, "TPFX");
    c.env_prefix = "OTHER";  // once per process: the second call changes nothing
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    CHECK_STR(hh_plat.env_prefix, "TPFX");
}

static void t_plat_strings_copied(void) {
    char prefix[16] = "CPYP", app[16] = "copy-app";
    SyshostPlatConfig c = cfg_of(prefix);
    c.app_name = app, c.exe_label = NULL;
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    strcpy(prefix, "XXXX"), strcpy(app, "xxxx");
    CHECK_STR(hh_plat.env_prefix, "CPYP");
    CHECK_STR(hh_plat.app_name, "copy-app");
    CHECK_STR(hh_plat.exe_label, "app");  // (a neutral default)
}

static void t_plat_clock(void) {
    uint64_t a = syshost_plat_now_ns(), b = syshost_plat_now_ns();
    CHECK(b >= a);
    uint64_t t = syshost_plat_now_ns() + 5000000;  // 5 ms
    syshost_plat_sleep_until_ns(t);
    uint64_t c = syshost_plat_now_ns();
    CHECK(c >= t);
    CHECK(c - t < 50000000);  // (woke within 50 ms: a loaded host, not a precision test)
    syshost_plat_sleep_until_ns(a);  // (a time already past returns at once)
    CHECK(syshost_plat_now_ns() - c < 50000000);
}

static void *name_thread(void *arg) {
    (void)arg;
    syshost_plat_thread_name("hh-name-test-0123456789");
    static char got[32];
    pthread_getname_np(pthread_self(), got, sizeof got);
    return got;
}
static void t_plat_thread_name(void) {
    pthread_t t;
    void *r;
    CHECK(pthread_create(&t, NULL, name_thread, NULL) == 0);
    pthread_join(t, &r);
    CHECK_STR((const char *)r, "hh-name-test-01");  // (15 characters kept)
}

// The sigstack leak (port-runtime 20261115): every thread that installs frees its 1 MB stack at uninstall
static void *altstack_thread(void *arg) {
    int *ok = arg;
    syshost_plat_crash_handler_install();
    stack_t ss;
    *ok = sigaltstack(NULL, &ss) == 0 && !(ss.ss_flags & SS_DISABLE) && ss.ss_size == (1u << 20) && ss.ss_sp;
    syshost_plat_crash_handler_uninstall();
    *ok = *ok && sigaltstack(NULL, &ss) == 0 && (ss.ss_flags & SS_DISABLE);
    return NULL;
}
static void t_plat_altstack_freed(void) {
    SyshostPlatConfig c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    int ok = 0;
    pthread_t t;
    CHECK(pthread_create(&t, NULL, altstack_thread, &ok) == 0);
    pthread_join(t, NULL);
    CHECK(ok);
    size_t before = mallinfo2().hblkhd;  // (1 MB blocks are mmapped: a leak shows here)
    for (int i = 0; i < 64; i++) {
        CHECK(pthread_create(&t, NULL, altstack_thread, &ok) == 0);
        pthread_join(t, NULL);
        CHECK(ok);
    }
    size_t after = mallinfo2().hblkhd;
    CHECK(after < before + (8u << 20));  // (64 threads without the free: +64 MB)
}

static void t_plat_pcore_env(void) {
    const char *log = stderr_to_file();
    setenv("NXGLUE_PCORE", "0", 1);
    SyshostPlatConfig c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    syshost_plat_thread_guest(0);
    CHECK(file_has(log, "[pcore] off (NXGLUE_PCORE=0)"));
}

static void t_plat_malloc_threshold(void) {
    // the fixed 256 KB mmap threshold: a 512 KB block is mmapped at once (glibc's dynamic threshold starts at 128 KB
    // too, so the knob's effect is checked by the env spelling only: NXGLUE_DEBUG_TEST=malloc_default read, not crashing)
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:malloc_default", "1");
    SyshostPlatConfig c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    void *p = malloc(512u << 10);
    CHECK(p != NULL);
    free(p);
}

#define WIN_LO 0x2a00000000ull   // below 2^38: also fits a 39-bit-VA kernel (Rock 5B, ROCKNIX kernel)
#define WIN_SZ (16ull << 20)
static void t_plat_tracking_off(void) {
    setenv("NXGLUE_WRITE_TRACKING", "off", 1);
    SyshostPlatConfig c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    CHECK(syshost_plat_reserve_guest(WIN_LO, WIN_LO + WIN_SZ));
    uint64_t pages[8], pg = 0;
    CHECK_EQ(syshost_plat_written_pages(WIN_LO, 0x10000, pages, 8, &pg), -1);
}

static void written_case(const char *mode) {
    if (mode) setenv("NXGLUE_WRITE_TRACKING", mode, 1);
    const char *log = stderr_to_file();
    SyshostPlatConfig c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    syshost_plat_crash_handler_install();  // (the soft way's faults go through it)
    CHECK(syshost_plat_reserve_guest(WIN_LO, WIN_LO + WIN_SZ));
    volatile uint8_t *g = (volatile uint8_t *)(uintptr_t)WIN_LO;
    g[0] = 1;
    uint64_t pages[64], pg = 0;
    int n = syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg);
    if (n < 0) { TH_SKIP("no write tracking on this host"); }
    if (mode) CHECK(file_has(log, "page write tracking: soft"));
    CHECK(pg == 4096 || pg == 16384);
    CHECK(n >= 1 && pages[0] == WIN_LO);  // (the first look: what was written before counts written)
    CHECK_EQ(syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg), 0);
    g[3 * pg + 5] = 7;
    n = syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg);
    CHECK_EQ(n, 1);
    CHECK(pages[0] == WIN_LO + 3 * pg);
    CHECK_EQ(syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg), 0);
    syshost_plat_os_write(WIN_LO + 5 * pg, 16);  // (the OS writes: soft opens the page, counted written)
    memset((void *)(uintptr_t)(WIN_LO + 5 * pg), 9, 16);
    n = syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg);
    CHECK_EQ(n, 1);
    CHECK(pages[0] == WIN_LO + 5 * pg);
    // reset: every page zero again, the window still claimed
    CHECK(syshost_plat_reset_guest(WIN_LO, WIN_LO + WIN_SZ));
    CHECK_EQ(g[3 * pg + 5], 0);
    g[0] = 2;
    CHECK_EQ(g[0], 2);
    syshost_plat_crash_handler_uninstall();
}
static void t_plat_written_pages_soft(void) { written_case("soft"); }
// review F1 (11-21): a query made while a driver pins (os_write_begin) must not drop the mark of a page that is open:
// an open page takes no fault, so a write after that query is seen only through its mark.
static void t_plat_soft_query_under_pin(void) {
    setenv("NXGLUE_WRITE_TRACKING", "soft", 1);
    SyshostPlatConfig c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    syshost_plat_crash_handler_install();
    CHECK(syshost_plat_reserve_guest(WIN_LO, WIN_LO + WIN_SZ));
    volatile uint8_t *g = (volatile uint8_t *)(uintptr_t)WIN_LO;
    uint64_t pages[64], pg = 0;
    CHECK(syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg) >= 0);   // (first look: every page armed)
    CHECK_EQ(pg, 4096);
    CHECK_EQ(syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg), 0);
    syshost_plat_os_write_begin(WIN_LO + 5 * pg, 16);   // (the driver pins page 5: it opens, counted written)
    CHECK_EQ(syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg), 16);   // (under the pin: every page)
    syshost_plat_os_write_end();
    g[5 * pg + 1] = 3;   // (page 5 is open: no fault)
    int n = syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg);
    CHECK(n >= 1);
    bool seen = false;
    for (int i = 0; i < n && i < 64; i++) seen |= pages[i] == WIN_LO + 5 * pg;
    CHECK(seen);
    CHECK_EQ(syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg), 0);   // (armed again: quiet)
    g[2 * pg] = 4;   // (an armed page: its fault marks it)
    n = syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg);
    CHECK_EQ(n, 1);
    CHECK(pages[0] == WIN_LO + 2 * pg);
    syshost_plat_crash_handler_uninstall();
}
static void t_plat_written_pages_default(void) { written_case(NULL); }

static void t_plat_protect(void) {
    SyshostPlatConfig c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    CHECK(syshost_plat_reserve_guest(WIN_LO, WIN_LO + WIN_SZ));
    CHECK(!syshost_plat_reserve_guest(WIN_LO, WIN_LO + WIN_SZ));  // (already taken: never over another mapping)
    CHECK_EQ(syshost_plat_protect(WIN_LO, SYSHOST_PLAT_PAGE, SYSHOST_PLAT_PROT_READ), 0);
    CHECK_EQ(syshost_plat_protect(WIN_LO, SYSHOST_PLAT_PAGE, SYSHOST_PLAT_PROT_RW), 0);
    syshost_plat_commit(WIN_LO, SYSHOST_PLAT_PAGE);
}

// the crash handler: a watched fault resumes, an unwatched one reaches fault_report
static volatile uint64_t watch_addr, bad_addr = 0x10;
static bool watch_cb(uint64_t fa, uint64_t pc) {
    (void)pc;
    if (fa != watch_addr) return false;
    syshost_plat_protect(watch_addr & ~(SYSHOST_PLAT_PAGE - 1), SYSHOST_PLAT_PAGE, SYSHOST_PLAT_PROT_RW);
    return true;
}
static void report_cb(const char *what, uint64_t fa, uint64_t pc, uint64_t lr) {
    (void)pc, (void)lr;
    _exit(fa == 0x10 && strstr(what, "signal 11") ? 42 : 43);
}
static void t_plat_crash_handler(void) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        SyshostPlatConfig c = cfg_of("TPFX");
        c.fault_watch = watch_cb, c.fault_report = report_cb;
        if (syshost_plat_init(&c) != SYSHOST_OK) _exit(2);
        syshost_plat_crash_handler_install();
        if (!syshost_plat_reserve_guest(WIN_LO, WIN_LO + WIN_SZ)) _exit(3);
        watch_addr = WIN_LO + 0x100;
        syshost_plat_protect(WIN_LO, SYSHOST_PLAT_PAGE, SYSHOST_PLAT_PROT_NONE);
        *(volatile uint8_t *)(uintptr_t)watch_addr = 5;  // (watched: resumes)
        if (*(volatile uint8_t *)(uintptr_t)watch_addr != 5) _exit(4);
        *(volatile int *)(uintptr_t)bad_addr = 1;  // (not watched: fault_report)
        _exit(5);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 42);
}

// the fault note (ABI 7): a reported fault calls it with the fault address before fault_report; a resumed one never
static volatile uint64_t noted = 1;
static bool note_cb(uint64_t fa) { noted = fa; return true; }
static void report_after_note_cb(const char *what, uint64_t fa, uint64_t pc, uint64_t lr) {
    (void)what, (void)pc, (void)lr;
    _exit(noted == fa && fa == 0x10 ? 42 : noted == 1 ? 44 : 43);
}
static void t_plat_fault_note(void) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        syshost_plat_set_fault_note(note_cb);  // (before init: allowed)
        SyshostPlatConfig c = cfg_of("TPFX");
        c.fault_watch = watch_cb, c.fault_report = report_after_note_cb;
        if (syshost_plat_init(&c) != SYSHOST_OK) _exit(2);
        syshost_plat_crash_handler_install();
        if (!syshost_plat_reserve_guest(WIN_LO, WIN_LO + WIN_SZ)) _exit(3);
        watch_addr = WIN_LO + 0x100;
        syshost_plat_protect(WIN_LO, SYSHOST_PLAT_PAGE, SYSHOST_PLAT_PROT_NONE);
        *(volatile uint8_t *)(uintptr_t)watch_addr = 5;  // (watched: resumes, no note)
        if (noted != 1) _exit(4);
        *(volatile int *)(uintptr_t)bad_addr = 1;  // (reported: the note first)
        _exit(5);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 42);
}

static void t_plat_quit_handler(void) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        SyshostPlatConfig c = cfg_of("TPFX");
        c.flags = SYSHOST_PLAT_F_QUIT_HANDLER;
        if (syshost_plat_init(&c) != SYSHOST_OK) _exit(2);
        if (syshost_plat_quit_requested()) _exit(3);
        raise(SIGINT);
        if (syshost_plat_quit_requested() != SIGINT) _exit(4);
        alarm(0);
        raise(SIGTERM);  // a repeat at once (timeout(1) signals the pid and its group): the same request, no exit
        raise(SIGTERM);
        if (syshost_plat_quit_requested() != SIGINT) _exit(6);
        struct timespec gap = {0, 600 * 1000000L};
        while (nanosleep(&gap, &gap) != 0) {}
        raise(SIGHUP);  // (a second signal after the grace: the process ends at once, 128 + 1; old code: 143 above)
        _exit(5);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 128 + SIGHUP);
}

static void t_plat_quit_hup(void) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        SyshostPlatConfig c = cfg_of("TPFX");
        c.flags = SYSHOST_PLAT_F_QUIT_HANDLER;
        if (syshost_plat_init(&c) != SYSHOST_OK) _exit(2);
        raise(SIGHUP);  // a closed terminal sets the flag like SIGINT (no default exit)
        if (syshost_plat_quit_requested() != SIGHUP) _exit(4);
        _exit(0);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static char shown[2048], shown_title[64];
static void show_cb(const char *title, const char *text) {
    snprintf(shown_title, sizeof shown_title, "%s", title);
    snprintf(shown, sizeof shown, "%s", text);
}
static const char *extra_cb(const char *line) { return strstr(line, "boom") ? "Mods are on (extra)." : NULL; }
static void t_plat_fatal_message(void) {
    SyshostPlatConfig c = cfg_of("TPFX");
    c.show_fatal = show_cb, c.fatal_extra = extra_cb;
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    char log[1024];
    snprintf(log, sizeof log, "%s/x.log", th_tmpdir());
    FILE *f = fopen(log, "w");
    CHECK(f != NULL);
    fprintf(f, "line one\nFATAL: first\nmore\nFATAL: boom here\ntrailer\n");
    fclose(f);
    hh_plat_fatal_show(log, NULL);
    CHECK_STR(shown_title, "test-app");
    CHECK(strstr(shown, "test-app stopped because of an error:\n\nFATAL: boom here\n\nMods are on (extra).") == shown);
    CHECK(strstr(shown, "Details: ") && strstr(shown, "/x.log"));
    shown[0] = 0;
    hh_plat_fatal_show("", NULL);  // (no log: a terminal shows it, nothing to say)
    CHECK_STR(shown, "");
}

static void t_plat_spawn_wait(void) {
    char log[1024];
    snprintf(log, sizeof log, "%s/child.log", th_tmpdir());
    const char *argv[] = {"/bin/sh", "-c", "echo hello-child; exit 3", NULL};
    SyshostPlatProc p = syshost_plat_spawn(argv, log, false);
    CHECK(p != 0);
    CHECK_EQ(syshost_plat_proc_wait(p, true), 3);
    CHECK(file_has(log, "hello-child"));
    const char *argv2[] = {"/bin/sh", "-c", "sleep 30", NULL};
    p = syshost_plat_spawn(argv2, NULL, false);
    CHECK(p != 0);
    CHECK_EQ(syshost_plat_proc_wait(p, false), -1);
    syshost_plat_proc_kill(p);
    char d[1024];
    snprintf(d, sizeof d, "%s/tree", th_tmpdir());
    mkdir(d, 0755);
    char e[1100];
    snprintf(e, sizeof e, "%s/a", d), mkdir(e, 0755);
    CHECK(syshost_plat_remove_tree(d));
    struct stat st;
    CHECK(stat(d, &st) != 0);
}

static void t_plat_exe_path_symbol(void) {
    char p[4096];
    CHECK(syshost_plat_exe_path(p, sizeof p));
    CHECK(strstr(p, "t_plat") != NULL);
    uint64_t off = 0;
    const char *s = syshost_plat_symbol((uint64_t)(uintptr_t)&malloc, &off);  // (libc's exported malloc)
    CHECK(s && strstr(s, "malloc"));
}

// Movie decoder crash (11-25): a decoder thread re-arms a soft-tracked page during its release: two writers fault on one page while a query re-arms it. The loser of the fault race
// waited out the winner's release, then found the page ARMED again and called the fault not ours: a stray SIGSEGV
// (stock: dies within a second on the buildbox). A page armed again is still ours: the write retries.
// The os_write case also catches a hang (11-25, G0 on a loaded 5700G): a query stored ARMED before its mprotect; an
// os_write that opened the page in between left it OPEN but read-only, so the writer faulted forever (killed by the
// harness timeout). Queries now claim pages ARMING and publish ARMED after the mprotect; faults and os_write wait on it.
static _Atomic int sr_stop;
static void *sr_writer(void *a) {
    syshost_plat_crash_handler_install();
    volatile uint64_t *g = (volatile uint64_t *)(uintptr_t)(WIN_LO + 8 * (uintptr_t)a);
    while (!atomic_load(&sr_stop)) *g = *g + 1;
    syshost_plat_crash_handler_uninstall();
    return NULL;
}
static void *sr_oswrite(void *a) {
    (void)a;
    while (!atomic_load(&sr_stop)) syshost_plat_os_write(WIN_LO + 64, 8);
    return NULL;
}
static void soft_race_case(bool os, bool hot) {
    setenv("NXGLUE_WRITE_TRACKING", "soft", 1);
    if (!hot) nxglue_debug_setenv("NXGLUE_DEBUG_TEST:soft_hot", "0");  // (hot pages stay open: the race needs faults)
    SyshostPlatConfig c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    syshost_plat_crash_handler_install();
    CHECK(syshost_plat_reserve_guest(WIN_LO, WIN_LO + WIN_SZ));
    uint64_t pages[8], pg = 0;
    CHECK(syshost_plat_written_pages(WIN_LO, 4096, pages, 8, &pg) >= 0);
    pthread_t a, b;
    atomic_store(&sr_stop, 0);
    CHECK(pthread_create(&a, NULL, sr_writer, (void *)0) == 0);
    CHECK(pthread_create(&b, NULL, os ? sr_oswrite : sr_writer, (void *)1) == 0);
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    do { syshost_plat_written_pages(WIN_LO, 4096, pages, 8, &pg); clock_gettime(CLOCK_MONOTONIC, &t); }
    while (t.tv_sec - t0.tv_sec < 2);
    atomic_store(&sr_stop, 1);
    pthread_join(a, NULL), pthread_join(b, NULL);
    syshost_plat_crash_handler_uninstall();
}
static void t_plat_soft_fault_race(void) { soft_race_case(false, false); }
static void t_plat_soft_oswrite_race(void) { soft_race_case(true, false); }
static void t_plat_soft_hot_race(void) { soft_race_case(false, true); }

// hot pages (11-25): a page written after every query stays open, reported written each time; a write after any query
// is seen by the next one, through every keep / probe step; once the writes stop, it goes quiet within 2+32+2 queries.
static void t_plat_soft_hot(void) {
    setenv("NXGLUE_WRITE_TRACKING", "soft", 1);
    SyshostPlatConfig c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    syshost_plat_crash_handler_install();
    CHECK(syshost_plat_reserve_guest(WIN_LO, WIN_LO + WIN_SZ));
    volatile uint8_t *g = (volatile uint8_t *)(uintptr_t)WIN_LO;
    uint64_t pages[64], pg = 0;
    CHECK(syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg) >= 0);
    CHECK_EQ(syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg), 0);
    for (int r = 0; r < 100; r++) {
        g[3 * pg + (r & 63)] = (uint8_t)r;
        if (r % 7 == 3) g[9 * pg] = 1;  // (a cold page: faults now and then, never hot)
        int n = syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg);
        bool cold = r % 7 == 3;
        CHECK_EQ(n, cold ? 2 : 1);
        CHECK(pages[0] == WIN_LO + 3 * pg);
        if (cold) CHECK(pages[1] == WIN_LO + 9 * pg);
    }
    int quiet = -1;
    for (int r = 0; r < 40 && quiet < 0; r++)
        if (syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg) == 0) quiet = r;
    CHECK(quiet >= 0);
    CHECK_EQ(syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg), 0);
    g[3 * pg] = 1;  // (armed again: its fault marks it)
    CHECK_EQ(syshost_plat_written_pages(WIN_LO, 0x10000, pages, 64, &pg), 1);
    CHECK(pages[0] == WIN_LO + 3 * pg);
    syshost_plat_crash_handler_uninstall();
}
// =kernel: the kernel way or nothing, never soft (A/B runs)
static void t_plat_tracking_kernel_only(void) {
    setenv("NXGLUE_WRITE_TRACKING", "kernel", 1);
    const char *log = stderr_to_file();
    SyshostPlatConfig c = cfg_of("TPFX");
    CHECK_EQ(syshost_plat_init(&c), SYSHOST_OK);
    CHECK(syshost_plat_reserve_guest(WIN_LO, WIN_LO + WIN_SZ));
    uint64_t pages[8], pg = 0;
    int n = syshost_plat_written_pages(WIN_LO, 0x10000, pages, 8, &pg);
    CHECK(!file_has(log, "page write tracking: soft"));
    if (n < 0) CHECK(file_has(log, "page write tracking: off (NXGLUE_WRITE_TRACKING=kernel)"));
    else CHECK(file_has(log, "page write tracking: kernel"));
}

// The bench uncap (NXGLUE_BENCH=uncap:<hz>): the vsync timer thread (it called thread_realtime) ticks at
// <hz>; any other thread's sleep is untouched. Child process: the knob is read once.
static void *uncap_timer(void *arg) {
    uint64_t *out = arg;
    syshost_plat_thread_realtime(16666667);
    uint64_t t0 = syshost_plat_now_ns(), next = t0;
    for (int i = 0; i < 30; i++) next += 16666667, syshost_plat_sleep_until_ns(next);   // (30 display periods: 500 ms)
    *out = syshost_plat_now_ns() - t0;
    return NULL;
}
static void t_plat_bench_uncap_vsync(void) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        setenv("NXGLUE_BENCH", "uncap:1000", 1);
        pthread_t th;
        uint64_t timer_ns = 0;
        if (pthread_create(&th, NULL, uncap_timer, &timer_ns)) _exit(2);
        uint64_t t0 = syshost_plat_now_ns();
        syshost_plat_sleep_until_ns(t0 + 20000000);   // (not the timer thread: the full 20 ms)
        uint64_t other = syshost_plat_now_ns() - t0;
        pthread_join(th, NULL);
        if (other < 20000000) _exit(3);
        if (timer_ns >= 200000000 || timer_ns < 25000000) _exit(4);   // (30 ticks at 1 kHz: ~30 ms, never the 500 ms)
        _exit(0);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
    pid = fork();   // (off: the timer thread keeps its period)
    CHECK(pid >= 0);
    if (pid == 0) {
        unsetenv("NXGLUE_BENCH");
        pthread_t th;
        uint64_t timer_ns = 0;
        if (pthread_create(&th, NULL, uncap_timer, &timer_ns)) _exit(2);
        pthread_join(th, NULL);
        _exit(timer_ns >= 490000000 ? 0 : 5);
    }
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}


// ---- governors (owner 12-12): a fake sysfs tree under NXGLUE_DEBUG_TEST:gov_root
static void gov_put(const char *rel, const char *text, size_t n) {
    char p[1400], d[1400];
    snprintf(p, sizeof p, "%s/gov%s", th_tmpdir(), rel);
    snprintf(d, sizeof d, "mkdir -p '%s'", p);
    *strrchr(d, '/') = 0, strcat(d, "'");
    CHECK(system(d) == 0);
    FILE *f = fopen(p, "w");
    CHECK(f != NULL);
    fwrite(text, 1, n ? n : strlen(text), f);
    fclose(f);
}
static const char *gov_get(const char *rel) {
    static char b[128];
    char p[1400];
    snprintf(p, sizeof p, "%s/gov%s", th_tmpdir(), rel);
    FILE *f = fopen(p, "r");
    b[0] = 0;
    if (f) { if (!fgets(b, sizeof b, f)) b[0] = 0; fclose(f); }
    b[strcspn(b, "\n")] = 0;
    return b;
}
#define GOV_CPU0 "/sys/devices/system/cpu/cpufreq/policy0/scaling_governor"
#define GOV_CPU4 "/sys/devices/system/cpu/cpufreq/policy4/scaling_governor"
#define GOV_GPU "/sys/class/devfreq/fb000000.gpu/governor"
#define GOV_DMC "/sys/class/devfreq/dmc/governor"
static void gov_tree(const char *cpu, const char *gpu, bool rk3588) {
    const char *ca = "ondemand powersave performance schedutil\n";
    const char *ga = "rknpu_ondemand dmc_ondemand userspace powersave performance simple_ondemand\n";
    gov_put(GOV_CPU0, cpu, 0), gov_put("/sys/devices/system/cpu/cpufreq/policy0/scaling_available_governors", ca, 0);
    gov_put(GOV_CPU4, cpu, 0), gov_put("/sys/devices/system/cpu/cpufreq/policy4/scaling_available_governors", ca, 0);
    gov_put(GOV_GPU, gpu, 0), gov_put("/sys/class/devfreq/fb000000.gpu/available_governors", ga, 0);
    gov_put(GOV_DMC, "dmc_ondemand\n", 0), gov_put("/sys/class/devfreq/dmc/available_governors", ga, 0);
    static const char rk[] = "radxa,rock-5b\0rockchip,rk3588\0", other[] = "acme,board\0acme,soc\0";
    gov_put("/proc/device-tree/compatible", rk3588 ? rk : other, rk3588 ? sizeof rk - 1 : sizeof other - 1);
}
// The game: starts the governors, says so on a pipe, then ends as told (k: SIGKILL from the parent, x: exit, a: abort)
static pid_t gov_game(const char *mode, char how, const char *log) {
    int p[2];
    CHECK(pipe(p) == 0);
    pid_t c = fork();
    CHECK(c >= 0);
    if (c == 0) {
        close(p[0]);
        char root[1200];
        snprintf(root, sizeof root, "%s/gov", th_tmpdir());
        nxglue_debug_setenv("NXGLUE_DEBUG_TEST:gov_root", root);
        if (mode) setenv("NXGLUE_GOVERNOR", mode, 1); else unsetenv("NXGLUE_GOVERNOR");
        if (!freopen(log, "w", stderr)) _exit(3);
        setvbuf(stderr, NULL, _IONBF, 0);
        syshost_plat_governors_start();
        syshost_plat_governors_start();   // (once per process)
        if (write(p[1], "r", 1) != 1) _exit(4);
        if (how == 'x') exit(0);
        if (how == 'a') { signal(SIGABRT, SIG_DFL); abort(); }
        for (;;) pause();
    }
    close(p[1]);
    char b;
    CHECK(read(p[0], &b, 1) == 1);
    close(p[0]);
    return c;
}
static bool gov_wait(const char *rel, const char *want) {   // (the restorer runs after the game is gone)
    for (int i = 0; i < 300; i++) {
        if (!strcmp(gov_get(rel), want)) return true;
        usleep(10000);
    }
    return false;
}
static bool log_has(const char *path, const char *needle) {
    for (int i = 0; i < 300; i++) {   // (the restorer's line comes a moment after the game ends)
        FILE *f = fopen(path, "r");
        static char b[8192];
        size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
        if (f) fclose(f);
        b[n] = 0;
        if (strstr(b, needle)) return true;
        usleep(10000);
    }
    return false;
}
static void t_plat_governors_kill9(void) {   // set, then SIGKILL: the restorer puts the old values back
    char log[1200];
    snprintf(log, sizeof log, "%s/gov.log", th_tmpdir());
    gov_tree("ondemand\n", "dmc_ondemand\n", true);
    pid_t g = gov_game("on", 'k', log);
    CHECK_STR(gov_get(GOV_CPU0), "performance");
    CHECK_STR(gov_get(GOV_CPU4), "performance");
    CHECK_STR(gov_get(GOV_GPU), "simple_ondemand");
    CHECK_STR(gov_get(GOV_DMC), "dmc_ondemand");   // (not a GPU node)
    CHECK(log_has(log, "[gov] cpu ondemand->performance gpu fb000000.gpu dmc_ondemand->simple_ondemand (RK3588 Mali; restored on exit)"));
    kill(g, SIGKILL);
    waitpid(g, NULL, 0);
    CHECK(gov_wait(GOV_CPU0, "ondemand"));
    CHECK(gov_wait(GOV_CPU4, "ondemand"));
    CHECK(gov_wait(GOV_GPU, "dmc_ondemand"));
    CHECK(log_has(log, "[gov] restored (the game ended): policy0 performance->ondemand, policy4 performance->ondemand, fb000000.gpu simple_ondemand->dmc_ondemand"));
}
static void t_plat_governors_exit_abort(void) {   // a normal exit and an abort restore too
    char log[1200];
    snprintf(log, sizeof log, "%s/gov.log", th_tmpdir());
    for (int k = 0; k < 2; k++) {
        gov_tree("schedutil\n", "powersave\n", false);
        pid_t g = gov_game("on", k ? 'a' : 'x', log);
        int st = 0;
        waitpid(g, &st, 0);
        CHECK(k ? WIFSIGNALED(st) : WIFEXITED(st));
        CHECK(gov_wait(GOV_CPU0, "schedutil"));
        CHECK(gov_wait(GOV_GPU, "powersave"));
        CHECK(log_has(log, "gpu fb000000.gpu powersave->simple_ondemand (no device fact; restored on exit)"));
    }
}
static void t_plat_governors_kept(void) {   // performance / userspace kept; a value changed meanwhile is not clobbered
    char log[1200];
    snprintf(log, sizeof log, "%s/gov.log", th_tmpdir());
    gov_tree("performance\n", "userspace\n", true);
    pid_t g = gov_game("on", 'k', log);
    CHECK(log_has(log, "[gov] cpu performance gpu fb000000.gpu userspace: already set, nothing to change"));
    kill(g, SIGKILL), waitpid(g, NULL, 0);
    gov_tree("ondemand\n", "performance\n", true);
    g = gov_game("on", 'k', log);
    CHECK_STR(gov_get(GOV_CPU0), "performance");
    CHECK_STR(gov_get(GOV_GPU), "performance");
    gov_put(GOV_CPU4, "powersave\n", 0);   // (the player's change during the run stays)
    kill(g, SIGKILL), waitpid(g, NULL, 0);
    CHECK(gov_wait(GOV_CPU0, "ondemand"));
    usleep(100000);
    CHECK_STR(gov_get(GOV_CPU4), "powersave");
}
static void t_plat_governors_off(void) {   // off, and auto on x86-64: nothing touched
    char log[1200];
    snprintf(log, sizeof log, "%s/gov.log", th_tmpdir());
    gov_tree("ondemand\n", "dmc_ondemand\n", true);
    pid_t g = gov_game("off", 'x', log);
    waitpid(g, NULL, 0);
    CHECK(log_has(log, "[gov] off (NXGLUE_GOVERNOR=off): the OS governs"));
    CHECK_STR(gov_get(GOV_CPU0), "ondemand");
    CHECK_STR(gov_get(GOV_GPU), "dmc_ondemand");
#if defined(__x86_64__)
    g = gov_game(NULL, 'x', log);
    waitpid(g, NULL, 0);
    CHECK(log_has(log, "[gov] off (NXGLUE_GOVERNOR=auto, x86-64): the OS governs"));
    CHECK_STR(gov_get(GOV_CPU0), "ondemand");
#endif
    if (geteuid() == 0) return;   // (root writes a read-only file)
    char p[1400];
    snprintf(p, sizeof p, "%s/gov%s", th_tmpdir(), GOV_CPU0), chmod(p, 0444);
    snprintf(p, sizeof p, "%s/gov%s", th_tmpdir(), GOV_CPU4), chmod(p, 0444);
    snprintf(p, sizeof p, "%s/gov%s", th_tmpdir(), GOV_GPU), chmod(p, 0444);
    g = gov_game("on", 'x', log);
    waitpid(g, NULL, 0);
    CHECK(log_has(log, "[gov] cpu ondemand gpu fb000000.gpu dmc_ondemand: not writable (not root), left to the OS"));
}
static const th_case cases[] = {
    TH_CASE(t_plat_config_checks, "CONTRACTS 4.4"),
    TH_CASE(t_plat_strings_copied, "CONTRACTS 4.4"),
    TH_CASE(t_plat_clock, "CONTRACTS 4.4"),
    TH_CASE(t_plat_bench_uncap_vsync, "CONTRACTS 4.4 (bench uncap)"),
    TH_CASE(t_plat_thread_name, "CONTRACTS 4.4"),
    TH_CASE(t_plat_altstack_freed, "CONTRACTS 4.4"),
    TH_CASE(t_plat_pcore_env, "CONTRACTS 4.4"),
    TH_CASE(t_plat_malloc_threshold, "CONTRACTS 4.4"),
    TH_CASE(t_plat_tracking_off, "CONTRACTS 4.4"),
    TH_CASE(t_plat_written_pages_soft, "CONTRACTS 4.4"),
    TH_CASE(t_plat_soft_query_under_pin, "CONTRACTS 4.4; review F1"),
    TH_CASE(t_plat_soft_fault_race, "CONTRACTS 4.4"),
    TH_CASE(t_plat_soft_oswrite_race, "CONTRACTS 4.4"),
    TH_CASE(t_plat_soft_hot_race, "CONTRACTS 4.4"),
    TH_CASE(t_plat_soft_hot, "CONTRACTS 4.4"),
    TH_CASE(t_plat_tracking_kernel_only, "CONTRACTS 4.4"),
    TH_CASE(t_plat_written_pages_default, "CONTRACTS 4.4"),
    TH_CASE(t_plat_protect, "CONTRACTS 4.4"),
    TH_CASE(t_plat_crash_handler, "CONTRACTS 4.4"),
    TH_CASE(t_plat_fault_note, "CONTRACTS 4.4 (r13)"),
    TH_CASE(t_plat_quit_handler, "CONTRACTS 4.4"),
    TH_CASE(t_plat_quit_hup, "CONTRACTS 4.4"),
    TH_CASE(t_plat_fatal_message, "CONTRACTS 4.4"),
    TH_CASE(t_plat_spawn_wait, "CONTRACTS 4.4"),
    TH_CASE(t_plat_exe_path_symbol, "CONTRACTS 4.4"),
    TH_CASE(t_plat_governors_kill9, "CONTRACTS 4.4 (governors)"),
    TH_CASE(t_plat_governors_exit_abort, "CONTRACTS 4.4 (governors)"),
    TH_CASE(t_plat_governors_kept, "CONTRACTS 4.4 (governors)"),
    TH_CASE(t_plat_governors_off, "CONTRACTS 4.4 (governors)"),
};
TH_MAIN(cases)
