// sys-host: the host platform layer (CONTRACTS section 4.4, SYSHOST_ABI 4). What a static recompilation's runtime needs
// from the host OS, the same for every port: the guest address window (reserve / reset / commit / protect), page
// write tracking, a monotonic clock and precise sleeps, thread names and big-core placement, the crash handler with a
// per-thread alternate signal stack, the log file when there is no terminal, child processes, backtraces and memory
// counters. Process-global (no SyshostInstance: the platform exists before any instance): syshost_plat_init first
// thing in main(), then any call from any thread. Linux (x86-64, aarch64), macOS and Windows; links no SDL.
// The port tells it its env prefix, brand strings and callbacks (SyshostPlatConfig); sys-host knows no port.
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_PLAT_H
#define SYSHOST_PLAT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)
#include "syshost.h"

#ifdef __cplusplus
extern "C" {
#endif


// SyshostPlatConfig.flags
#define SYSHOST_PLAT_F_QUIT_HANDLER  0x1u  // SIGINT / SIGTERM / SIGHUP (Windows: Ctrl+C, Ctrl+Break, console close) set a flag
                                           // (syshost_plat_quit_requested); a second one (POSIX: 500 ms or more after the first;
                                           // a repeat sooner is the same request), or 6 s without an exit (POSIX),
                                           // ends the process (set before SDL_Init)
#define SYSHOST_PLAT_F_REQUIRE_X86V3 0x2u  // x86-64: stop at init with a message when the CPU lacks AVX2 / FMA / BMI2
                                           // (the port's lifted code is built for x86-64-v3)

typedef struct SyshostPlatConfig {
    uint32_t size, abi;           // sizeof(SyshostPlatConfig), NXGLUE_ABI
    uint32_t flags;               // SYSHOST_PLAT_F_*
    uint32_t reserved;            // 0
    const char *env_prefix;       // "MYAPP": the port in plat messages (the knobs are NXGLUE_<X>: CONTRACTS 4.4)
    const char *app_name;         // the name users see: FATAL text and message-box title ("my-recomp")
    const char *exe_label;        // the executable's name in backtrace lines ("(Label+offset)")
    const char *data_dir_name;    // Linux: the log goes to $XDG_DATA_HOME/<this> (~/.local/share/<this>) without a terminal
    const char *bundle_id;        // macOS: ~/Library/Application Support/<this> (NULL: data_dir_name)
    const char *log_name;         // the log file's name ("MyRecomp.log"); Windows: next to the .exe
    // Crash handler callbacks (any may be NULL). They run in a signal handler / exception filter: keep them short.
    // fault_watch: true = the fault was handled (a watchpoint page), resume.
    bool (*fault_watch)(uint64_t fault_addr, uint64_t host_pc);
    // fault_report: report and end the process; must not return (NULL: a FATAL line, the backtrace, abort)
    void (*fault_report)(const char *what, uint64_t fault_addr, uint64_t host_pc, uint64_t host_lr);
    // fatal_trace: the port's fatal path (Windows: heap corruption, abort(), CRT invalid parameter); must not return
    void (*fatal_trace)(void);
    // host_fn_name: names a pc in the executable the OS cannot name (static functions, lifted code), NULL if unknown
    const char *(*host_fn_name)(uint64_t pc, uint64_t *offset);
    // fatal_extra: a paragraph to add to the fatal message (mods in use, a driver hint), or NULL. fatal_line: the last
    // "FATAL: " line of the log ("" when none)
    const char *(*fatal_extra)(const char *fatal_line);
    // show_fatal: show the fatal message (an SDL message box). NULL: Windows MessageBox, elsewhere stderr only
    void (*show_fatal)(const char *title, const char *text);
} SyshostPlatConfig;

// ---- process
// First thing in main(): copies cfg (strings copied, callbacks kept). Once per process: a second call changes
// nothing and returns SYSHOST_OK. SYSHOST_E_INVALID: cfg NULL or too small, flags unknown, reserved not 0;
// SYSHOST_E_ABI: cfg->abi outside [SYSHOST_PLAT_ABI_FIRST, SYSHOST_ABI]. NULL strings take neutral defaults.
// Linux: the malloc mmap threshold is fixed at 256 KB (NXGLUE_DEBUG_TEST=malloc_default=1: glibc's dynamic one), stdout and
// stderr go to the log without a terminal, the quit handler and the CPU check per flags.
SYSHOST_API int syshost_plat_init(const SyshostPlatConfig *cfg);
SYSHOST_API bool syshost_plat_exe_path(char *buf, size_t size);
SYSHOST_API bool syshost_plat_is_steam_deck(void);         // Valve's handheld (SteamDeck=1, or the board vendor)
SYSHOST_API void syshost_plat_exec(char *const argv[]);    // replace the process (NULL = same command line); returns only on failure
SYSHOST_API void syshost_plat_terminate(void);             // end the process now, skipping library teardown (exit status 0)
SYSHOST_API int syshost_plat_quit_requested(void);         // SYSHOST_PLAT_F_QUIT_HANDLER: the signal number, 0 before one
// Child processes: stdout + stderr go to log_path (NULL = /dev/null); a process group of its own (kill ends what it started)
typedef intptr_t SyshostPlatProc;  // 0 = failed to start
SYSHOST_API SyshostPlatProc syshost_plat_spawn(const char *const argv[], const char *log_path, bool append_log);
#ifdef _WIN32
// The same with Control Flow Guard off for the child (a code generator); error: 0, or why it ran with CFG
SYSHOST_API SyshostPlatProc syshost_plat_spawn_no_cfg(const char *const argv[], const char *log_path, bool append_log,
                                                      unsigned long *error);
#endif
SYSHOST_API int syshost_plat_proc_wait(SyshostPlatProc p, bool block);  // exit code, or -1 while running (block = false)
SYSHOST_API void syshost_plat_proc_kill(SyshostPlatProc p);             // end it and what it started (no wait needed)
SYSHOST_API bool syshost_plat_remove_tree(const char *dir);             // rm -rf

// ---- guest address space
// Claim [lo, hi) for the guest at exactly that address, readable / writable (pages may be backed lazily).
SYSHOST_API bool syshost_plat_reserve_guest(uint64_t lo, uint64_t hi);
// Back [addr, addr+size) of the window before the OS or a GPU driver uses it (file reads, host imports); a no-op where
// the window is backed from the start (Windows commits lazily on first touch: commit charge is taken here).
SYSHOST_API void syshost_plat_commit(uint64_t addr, uint64_t size);
// In-place reboot: every page of [lo, hi) back to zero (and unbacked), the window still claimed.
SYSHOST_API bool syshost_plat_reset_guest(uint64_t lo, uint64_t hi);
// The pages of [addr, addr+size) the CPU wrote since the last call over them, their addresses into pages[] (at most
// max), the tracking reset for the range. Returns the count (max: maybe more), or -1 where there is no tracking
// (macOS; Linux with NXGLUE_WRITE_TRACKING=off). *page: the page size. Linux: kernel (userfaultfd WP + PAGEMAP_SCAN,
// 6.7+) or soft (mprotect + SIGSEGV), started at the first call; Windows: MEM_WRITE_WATCH.
SYSHOST_API int syshost_plat_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max, uint64_t *page);
// The OS (not the CPU) about to write guest memory (file reads): soft tracking opens the range first.
// _begin / _end: a driver pinning the range for writing (queries protect nothing meanwhile).
SYSHOST_API void syshost_plat_os_write(uint64_t addr, uint64_t size);
SYSHOST_API void syshost_plat_os_write_begin(uint64_t addr, uint64_t size);
SYSHOST_API void syshost_plat_os_write_end(void);
enum { SYSHOST_PLAT_PROT_NONE = 0, SYSHOST_PLAT_PROT_READ = 1, SYSHOST_PLAT_PROT_RW = 3 };
SYSHOST_API int syshost_plat_protect(uint64_t addr, uint64_t size, int prot);  // 0 on success
#define SYSHOST_PLAT_PAGE 0x4000ull  // the largest page size dealt with (macOS 16K; a multiple of 4K)

// ---- time
SYSHOST_API uint64_t syshost_plat_now_ns(void);              // monotonic
SYSHOST_API void syshost_plat_sleep_until_ns(uint64_t t);    // precise wait for syshost_plat_now_ns() >= t
SYSHOST_API void syshost_plat_thread_realtime(uint64_t period_ns);  // a periodic timing thread (vsync)

// ---- threads
// Big and little cores (arm64 big.LITTLE by cpu_capacity, Intel hybrid by cpu_core / cpu_atom, else a large max
// frequency gap): critical threads held to the big ones (Linux; NXGLUE_PCORE=0: off). _thread_guest: a guest thread
// (NXGLUE_PCORE_GUEST=0: guest threads on all cores); _thread_perf_core: one of the host's critical threads (a role
// below); _thread_default_core: the calling thread on all of the process's cores again. No-ops on macOS / Windows.
enum { SYSHOST_PLAT_PERF_GAME, SYSHOST_PLAT_PERF_RENDER, SYSHOST_PLAT_PERF_VSYNC };
SYSHOST_API void syshost_plat_thread_name(const char *name);  // the calling thread's name (15 characters kept)
SYSHOST_API void syshost_plat_thread_guest(int prio);
SYSHOST_API void syshost_plat_thread_perf_core(int role);
SYSHOST_API void syshost_plat_thread_default_core(void);


// ---- CPU / GPU governors for the game's run (owner 12-12)
// Once per process, at game start (core/port calls it before the first boot; a second call does nothing). Setting
// NXGLUE_GOVERNOR (player env, then the port profile [hos] governor): auto (default: on for Linux aarch64 boards,
// off on x86-64 desktops, where the OS governs), on, off. On, and when the process may write the nodes (root on
// ROCKNIX / Batocera; never sudo): every cpufreq policy to performance, every GPU devfreq node to its SoC's governor
// (device-fact table in src/plat/governor.c; performance and userspace are kept, the node must offer the choice).
// The old values come back when the process ends, on every path (exit, signal, crash, SIGKILL, exec): a forked
// restorer waits on a pipe the game holds. Logs one line: `[gov] cpu <old>-><new> gpu <node> <old>-><new> (...;
// restored on exit)`, or why nothing changed; the restorer logs `[gov] restored ...`. No-op on macOS / Windows.
SYSHOST_API void syshost_plat_governors_start(void);

// ---- diagnostics
// The name of the exported host function containing pc, NULL if unknown.
SYSHOST_API const char *syshost_plat_symbol(uint64_t pc, uint64_t *offset);
SYSHOST_API void syshost_plat_print_backtrace(void);  // to stderr (host_fn_name names the executable's own frames)
SYSHOST_API uint64_t syshost_plat_private_bytes(void);  // memory committed by this process (0 where unknown)
SYSHOST_API uint64_t syshost_plat_guest_bytes(void);    // ... of it in the guest window (0 where unknown)
SYSHOST_API uint64_t syshost_plat_heap_bytes(void);     // ... of it in the process's heaps (0 where unknown)
SYSHOST_API void syshost_plat_heap_histogram(void);     // the heaps' blocks by size, to stderr (Windows)
SYSHOST_API void syshost_plat_heap_check(const char *where);  // NXGLUE_DEBUG_TEST=heapcheck=1: stop at the first corrupt heap (Windows)
// A fatal error is about to end the process: tell the user when there is no terminal (show_fatal / message box).
SYSHOST_API void syshost_plat_fatal_notice(void);
// The crash handler, per thread where the OS needs it: install allocates the thread's 1 MB alternate signal stack,
// uninstall (at the end of that thread) frees it. Pair them on every thread that installs.
SYSHOST_API void syshost_plat_crash_handler_install(void);
SYSHOST_API void syshost_plat_crash_handler_uninstall(void);
// (ABI 7) A fault note: a layer between the port and the OS that owns memory the crash handler cannot explain (core/rt's
// bridge: the guard page below each fiber's host stack) registers one function. A fault the handler reports (not
// resumed by fault_watch) calls it with the fault address first, before fault_report and the FATAL line; it writes its
// own line ("[fiber] host stack overflow ...") when it knows the address. It must be async-signal-safe. NULL: none.
// Any thread, any time, before or without syshost_plat_init; the last call wins.
SYSHOST_API void syshost_plat_set_fault_note(bool (*note)(uint64_t fault_addr));

#ifdef _WIN32
#define SYSHOST_PLAT_EXE_SUFFIX ".exe"
#else
#define SYSHOST_PLAT_EXE_SUFFIX ""
#endif

#ifdef __cplusplus
}
#endif
#endif
