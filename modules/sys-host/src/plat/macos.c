// sys-host platform layer, macOS (include/syshost_plat.h, CONTRACTS 4.4).
// SPDX-License-Identifier: MIT
#if defined(__APPLE__)
#include <crt_externs.h>
#include <sched.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <unistd.h>

#include "plat_internal.h"

static mach_timebase_info_data_t tb;

// Started from Finder there is no terminal: stdout / stderr go to <log_name> in the data folder
// (NXGLUE_DATA_ROOT, else ~/Library/Application Support/<bundle_id>). Processes started by this one (the re-exec for a fresh address layout) append to the same log.
#include <fcntl.h>
#include <sys/stat.h>
static void log_to_file_without_terminal(void) {
    if (isatty(STDERR_FILENO)) return;
    char dir[900], path[1024];
    const char *env = getenv("NXGLUE_DATA_ROOT"), *home = getenv("HOME");
    struct stat st;
    if (env && *env) snprintf(dir, sizeof dir, "%s", env);
    else if (stat("extracted", &st) == 0 && S_ISDIR(st.st_mode)) return;  // dev mode: wherever stderr goes already
    else snprintf(dir, sizeof dir, "%s/Library/Application Support/%s", home && *home ? home : "/tmp", hh_plat.bundle_id);
    for (char *c = dir + 1; *c; c++)
        if (*c == '/') { *c = 0; mkdir(dir, 0755); *c = '/'; }
    mkdir(dir, 0755);
    snprintf(path, sizeof path, "%s/%s", dir, hh_plat.log_name);
    bool append = nxglue_env_bool(getenv("NXGLUE_LOG_APPEND"), 0);
    // open first: a failed freopen would close stderr (the unusable-data-folder message would go nowhere)
    int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC | (append ? O_APPEND : O_TRUNC), 0644);
    if (fd < 0) return;
    fflush(stderr); fflush(stdout);
    dup2(fd, STDERR_FILENO); dup2(fd, STDOUT_FILENO); close(fd);
    setenv("NXGLUE_LOG_APPEND", "1", 1);
}

void hh_plat_os_init(void) {
    if (hh_plat.flags & SYSHOST_PLAT_F_QUIT_HANDLER) hh_plat_quit_handler_install();
    log_to_file_without_terminal();
}

bool syshost_plat_reserve_guest(uint64_t lo, uint64_t hi) {
    // Everything readable/writable: macOS pages are 16K but the guest maps at 4K granularity.
    // Untouched pages cost nothing.
    mach_vm_address_t a = lo;
    return mach_vm_allocate(mach_task_self(), &a, hi - lo, VM_FLAGS_FIXED) == KERN_SUCCESS;
}

// Fresh zero pages over the whole window (the old ones are released at once).
bool syshost_plat_reset_guest(uint64_t lo, uint64_t hi) {
    mach_vm_address_t a = lo;
    return mach_vm_allocate(mach_task_self(), &a, hi - lo, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE) == KERN_SUCCESS;
}

void syshost_plat_commit(uint64_t addr, uint64_t size) { (void)addr; (void)size; }

void syshost_plat_os_write(uint64_t addr, uint64_t size) { (void)addr; (void)size; }  // (no soft write tracking here)
void syshost_plat_os_write_begin(uint64_t addr, uint64_t size) { (void)addr; (void)size; }
void syshost_plat_os_write_end(void) {}
int syshost_plat_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max, uint64_t *page) {  // (no write tracking)
    (void)addr; (void)size; (void)pages; (void)max; (void)page;
    return -1;
}

int syshost_plat_protect(uint64_t addr, uint64_t size, int prot) {
    int p = prot == SYSHOST_PLAT_PROT_NONE ? PROT_NONE : prot == SYSHOST_PLAT_PROT_READ ? PROT_READ : PROT_READ | PROT_WRITE;
    return mprotect((void *)(uintptr_t)addr, size, p);
}

uint64_t syshost_plat_now_ns(void) {
    if (!tb.denom) mach_timebase_info(&tb);
    return mach_absolute_time() * tb.numer / tb.denom;
}

void syshost_plat_sleep_until_ns(uint64_t t) {
    if (!tb.denom) mach_timebase_info(&tb);
    int y;
    t = hh_plat_bench_vsync_deadline(t, syshost_plat_now_ns(), &y);   // (NXGLUE_BENCH=uncap on the vsync timer only)
    if (__builtin_expect(y, 0)) { sched_yield(); return; }
    mach_wait_until(t * tb.denom / tb.numer);
}

// Real-time (time-constraint) thread: exempt from the timer coalescing macOS applies to
// ordinary threads when the app isn't frontmost, which otherwise stretches 16ms waits to ~100ms.
void syshost_plat_thread_realtime(uint64_t period_ns) {
    hh_plat_bench_vsync_mark();
    if (!tb.denom) mach_timebase_info(&tb);
    uint64_t period = period_ns * tb.denom / tb.numer;
    thread_time_constraint_policy_data_t pol = {
        .period = (uint32_t)period,
        .computation = (uint32_t)(period / 20),
        .constraint = (uint32_t)(period / 4),
        .preemptible = 1,
    };
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&pol,
                      THREAD_TIME_CONSTRAINT_POLICY_COUNT);
}

bool syshost_plat_is_steam_deck(void) { return false; }

bool syshost_plat_exe_path(char *buf, size_t size) {
    uint32_t len = (uint32_t)size;
    return _NSGetExecutablePath(buf, &len) == 0;
}

void syshost_plat_exec(char *const argv[]) {
    if (argv) { execv(argv[0], argv); return; }
    char path[4096];
    if (syshost_plat_exe_path(path, sizeof path)) execv(path, *_NSGetArgv());
}

const char *syshost_plat_symbol(uint64_t pc, uint64_t *offset) {
    Dl_info di = {0};
    if (!dladdr((void *)(uintptr_t)pc, &di) || !di.dli_sname) return NULL;
    if (offset) *offset = pc - (uint64_t)(uintptr_t)di.dli_saddr;
    return di.dli_sname;
}

uint64_t syshost_plat_private_bytes(void) { return 0; }
uint64_t syshost_plat_guest_bytes(void) { return 0; }
uint64_t syshost_plat_heap_bytes(void) { return 0; }
void syshost_plat_heap_histogram(void) {}
void syshost_plat_heap_check(const char *where) { (void)where; }
void syshost_plat_fatal_notice(void) {}  // (the log / terminal shows it)

void syshost_plat_print_backtrace(void) {
    void *bt[64];
    int n = backtrace(bt, 64);
    char **syms = backtrace_symbols(bt, n);
    for (int i = 0; i < n; i++) fprintf(stderr, "  %s\n", syms[i]);
}

static void crash_handler(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = ctx;
    static volatile int depth;
    if (sig == SIGABRT && depth++ > 0) { signal(SIGABRT, SIG_DFL); abort(); }  // (nested: just die - the report
                                                                               // itself aborting looped, 5.7 GB log)
    uint64_t fa = (uint64_t)si->si_addr;
    uint64_t pc = uc->uc_mcontext->__ss.__pc, lr = uc->uc_mcontext->__ss.__lr;
    if (hh_plat_fault_watch(fa, pc)) return;
    char what[32];
    snprintf(what, sizeof what, "signal %d", sig);
    hh_plat_fault_report(what, fa, pc, lr);
}

void syshost_plat_crash_handler_install(void) {
    stack_t ss = {.ss_sp = malloc(1 << 20), .ss_size = 1 << 20};
    sigaltstack(&ss, NULL);
    struct sigaction sa = {0};
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
}

// A guest thread that ends gives back its alternate signal stack (1 MB each; the attract loop starts about ten
// short-lived guest threads per showing, which was ~10 MB of host heap per showing, more in RSS with fragmentation).
void syshost_plat_crash_handler_uninstall(void) {
    stack_t old, off = {.ss_flags = SS_DISABLE};
    if (sigaltstack(&off, &old) == 0 && old.ss_sp && !(old.ss_flags & SS_ONSTACK)) free(old.ss_sp);
}

// ---- child processes
#include <fcntl.h>
#include <ftw.h>
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;

SyshostPlatProc syshost_plat_spawn(const char *const argv[], const char *log_path, bool append_log) {
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, log_path ? log_path : "/dev/null",
                                     O_WRONLY | O_CREAT | (append_log ? O_APPEND : O_TRUNC), 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_t at;  // (its own process group: syshost_plat_proc_kill ends what it starts, e.g. a compiler's own child)
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&at, 0);
    pid_t pid;
    int rc = posix_spawn(&pid, argv[0], &fa, &at, (char *const *)argv, environ);
    posix_spawnattr_destroy(&at);
    posix_spawn_file_actions_destroy(&fa);
    return rc ? 0 : (SyshostPlatProc)pid;
}

void syshost_plat_proc_kill(SyshostPlatProc p) {
    kill(-(pid_t)p, SIGKILL);
    waitpid((pid_t)p, NULL, 0);
}

int syshost_plat_proc_wait(SyshostPlatProc p, bool block) {
    int st = 0;
    pid_t r = waitpid((pid_t)p, &st, block ? 0 : WNOHANG);
    if (r == 0) return -1;
    if (r < 0) return 255;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 255;
}

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb, (void)flag, (void)ftw;
    return remove(path);
}
bool syshost_plat_remove_tree(const char *dir) { return nftw(dir, rm_entry, 16, FTW_DEPTH | FTW_PHYS) == 0; }

void syshost_plat_thread_name(const char *name) { pthread_setname_np(name); }
// (no big-core placement here: the scheduler's QoS classes do it)
void syshost_plat_thread_guest(int prio) { (void)prio; }
void syshost_plat_thread_perf_core(int role) { (void)role; }
void syshost_plat_thread_default_core(void) {}
void syshost_plat_terminate(void) { _exit(0); }
#else
typedef int hh_plat_macos_unused;  // (not macOS: this file is empty)
#endif
