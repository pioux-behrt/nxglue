// sys-host platform layer, Windows (include/syshost_plat.h, CONTRACTS 4.4).
// SPDX-License-Identifier: MIT
#if defined(_WIN32)
#include "nxplat_vm.h"       // (shared/plat: the OS primitives; Windows policy stays here)
#include "nxplat_thread.h"
#include "nxplat_time.h"
#include "nxplat_proc.h"
#include "nxplat_fs.h"
#include <windows.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psapi.h>
#include <shellapi.h>
#include <timeapi.h>
#include <io.h>
#include <signal.h>

#include "syshost_plat_compat.h"
#include "plat_internal.h"

// ---- guest address space
// The window is reserved up front. Pages are committed on first access by the exception handler below (64 KB at a
// time), like Linux's lazily backed anonymous mapping: the commit charge follows what the guest touches, not its
// heap size. syshost_plat_commit commits up front only where something besides the CPU needs the pages: module images
// (loader), the HLE heap, heap ranges the GPU imports (gfx-host commit / os_write_begin hooks), and buffers the OS
// reads or writes (pread / pwrite: the OS does not fault on reserved pages, it fails the call).
static uint64_t g_lo, g_hi;
#define COMMIT_CHUNK 0x10000ull

static bool lazy_commit(uint64_t a) {
    if (a < g_lo || a >= g_hi) return false;
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_RESERVE) return false;
    uint64_t base = a & ~(COMMIT_CHUNK - 1);
    return nxplat_vm_commit((void *)(uintptr_t)base, COMMIT_CHUNK, NXPLAT_PROT_RW) == 0;
}

static bool g_report_crashes;

static LONG CALLBACK vectored_handler(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || er->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    uint64_t fa = er->ExceptionInformation[1];
    if (lazy_commit(fa)) return EXCEPTION_CONTINUE_EXECUTION;
    if (g_report_crashes && hh_plat_fault_watch(fa, ep->ContextRecord->Rip)) return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}

// The window keeps write tracking (MEM_WRITE_WATCH: the Vulkan renderer's vertex / index cache re-copies only pages the
// CPU wrote, runtime/nvn/vulkan/exec.c). Without it (refused): no tracking, the renderer reads guest memory in place.
static bool g_write_watch;

bool syshost_plat_reserve_guest(uint64_t lo, uint64_t hi) {
    unsigned f = NXPLAT_VM_NORESERVE | NXPLAT_VM_NOREPLACE;
    void *p = nxplat_vm_reserve((void *)(uintptr_t)lo, hi - lo, NXPLAT_PROT_RW, f | NXPLAT_VM_WRITE_WATCH);
    if (p) g_write_watch = true;
    else p = nxplat_vm_reserve((void *)(uintptr_t)lo, hi - lo, NXPLAT_PROT_RW, f);
    if (!p) return false;
    g_lo = lo;
    g_hi = hi;
    AddVectoredExceptionHandler(1, vectored_handler);
    return true;
}

void syshost_plat_os_write(uint64_t addr, uint64_t size) { (void)addr; (void)size; }  // (no soft write tracking here)
void syshost_plat_os_write_begin(uint64_t addr, uint64_t size) { (void)addr; (void)size; }
void syshost_plat_os_write_end(void) {}
int syshost_plat_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max, uint64_t *page) {
    if (!g_write_watch || addr < g_lo || addr + size > g_hi || max <= 0) return -1;
    ULONG_PTR n = (ULONG_PTR)max;
    DWORD gran = 4096;
    if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, (void *)(uintptr_t)addr, (SIZE_T)size, (PVOID *)pages, &n, &gran) != 0) return -1;
    *page = gran;
    if (n >= (ULONG_PTR)max) ResetWriteWatch((void *)(uintptr_t)addr, (SIZE_T)size);  // (more than fit: caller takes all)
    return (int)n;
}

// Decommit everything: the range stays reserved, and pages come back zeroed when committed again (lazily).
bool syshost_plat_reset_guest(uint64_t lo, uint64_t hi) {
    return nxplat_vm_decommit((void *)(uintptr_t)lo, hi - lo) == 0;
}

// Only the still-reserved parts of the range are committed (committed pages keep their protection); outside the
// window: nothing (not guest memory).
void syshost_plat_commit(uint64_t addr, uint64_t size) {
    if (!size) return;
    uint64_t a = addr & ~0xFFFull, e = (addr + size + 0xFFF) & ~0xFFFull;
    if (a < g_lo) a = g_lo;
    if (e > g_hi) e = g_hi;
    while (a < e) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi)) return;
        uint64_t re = (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
        if (re > e) re = e;
        if (mi.State == MEM_RESERVE && nxplat_vm_commit((void *)(uintptr_t)a, re - a, NXPLAT_PROT_RW) != 0)
            fprintf(stderr, "[plat] commit %llx+%llx failed (%lu)\n", (unsigned long long)a,
                    (unsigned long long)(re - a), GetLastError());
        a = re;
    }
}

int syshost_plat_protect(uint64_t addr, uint64_t size, int prot) {
    int p = prot == SYSHOST_PLAT_PROT_NONE ? NXPLAT_PROT_NONE : prot == SYSHOST_PLAT_PROT_READ ? NXPLAT_PROT_R : NXPLAT_PROT_RW;
    if (addr >= g_lo && addr < g_hi) syshost_plat_commit(addr, size);
    return nxplat_vm_protect((void *)(uintptr_t)addr, size, p);
}

// ---- time
uint64_t syshost_plat_now_ns(void) { return nxplat_now_ns(); }

void syshost_plat_sleep_until_ns(uint64_t t) {
    int y;
    t = hh_plat_bench_vsync_deadline(t, syshost_plat_now_ns(), &y);   // (NXGLUE_BENCH=uncap on the vsync timer only)
    if (y) { nxplat_yield(); return; }
    nxplat_sleep_until_ns(t);
}

void syshost_plat_thread_realtime(uint64_t period_ns) {
    (void)period_ns;
    hh_plat_bench_vsync_mark();
    nxplat_thread_fifo(1);
}

// ---- process
// Release builds are GUI-subsystem executables (no console window): stdout / stderr go to <log_name> next to the
// exe, and a fatal error shows a message box (syshost_plat_fatal_notice) instead of vanishing. Processes started by this one
// (a re-exec for a fresh address layout) append to the same log.
static char g_log_path[MAX_PATH];

static void log_to_file_without_console(void) {
    if (GetStdHandle(STD_ERROR_HANDLE) && GetStdHandle(STD_ERROR_HANDLE) != INVALID_HANDLE_VALUE) return;  // console / pipe
    char exe[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, exe, sizeof exe);
    if (!n || n >= sizeof exe) return;
    char *slash = strrchr(exe, '\\');
    if (slash) slash[1] = 0;
    snprintf(g_log_path, sizeof g_log_path, "%s%s", exe, hh_plat.log_name);
    bool append = nxglue_env_bool(getenv("NXGLUE_LOG_APPEND"), 0);
    if (!freopen(g_log_path, append ? "ab" : "wb", stderr)) { g_log_path[0] = 0; return; }
    setvbuf(stderr, NULL, _IONBF, 0);
    _dup2(_fileno(stderr), _fileno(stdout));
    _putenv_s("NXGLUE_LOG_APPEND", "1");
}

#include "cpu_x86.h"
// SYSHOST_PLAT_F_REQUIRE_X86V3: the port's lifted code is built for x86-64-v3 (AVX2, FMA, BMI2): say so instead of crashing
// with an illegal instruction on an older CPU.
static void require_cpu(void) {
    if (!(hh_plat.flags & SYSHOST_PLAT_F_REQUIRE_X86V3)) return;
    if (hh_plat_cpu_x86v3()) return;
    char text[256];
    snprintf(text, sizeof text, "%s needs a CPU with AVX2 (Intel Haswell / 2013 or newer, AMD Excavator / Zen or newer).",
             hh_plat.app_name);
    MessageBoxA(NULL, text, hh_plat.app_name, MB_ICONERROR | MB_OK);
    ExitProcess(1);
}

// Heap corruption ends the process from inside the heap (0xC0000374), with no exception to report and often long
// after the write that did it: NXGLUE_DEBUG_TEST=heapcheck=1 validates the heap at these checks and stops at the first
// that finds it broken (slow).
uint64_t syshost_plat_private_bytes(void) {
    PROCESS_MEMORY_COUNTERS_EX m = {.cb = sizeof m};
    return K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&m, sizeof m) ? m.PrivateUsage : 0;
}

uint64_t syshost_plat_heap_bytes(void) {  // (committed in the process's heaps: malloc, and drivers' own heaps)
    HANDLE h[64];
    DWORD n = GetProcessHeaps(64, h);
    uint64_t sum = 0;
    for (DWORD i = 0; i < n && i < 64; i++) {
        HEAP_SUMMARY s = {.cb = sizeof s};
        if (HeapSummary(h[i], 0, &s)) sum += s.cbCommitted;
    }
    return sum;
}

// <prefix>_HEAP_HIST=<frame>: the allocated blocks of the process's heaps by size (the sizes holding the most bytes): a
// leak shows as many blocks of one size
void syshost_plat_heap_histogram(void) {
    enum { N = 1 << 14 };
    static struct { uint64_t size, count; } tab[N];
    memset(tab, 0, sizeof tab);
    HANDLE h[64];
    DWORD nh = GetProcessHeaps(64, h);
    uint64_t blocks = 0, bytes = 0, other = 0;
    for (DWORD i = 0; i < nh && i < 64; i++) {
        if (!HeapLock(h[i])) continue;
        PROCESS_HEAP_ENTRY e = {0};
        while (HeapWalk(h[i], &e)) {
            if (!(e.wFlags & PROCESS_HEAP_ENTRY_BUSY)) continue;
            uint64_t sz = e.cbData;
            blocks++, bytes += sz;
            uint32_t s = (uint32_t)((sz * 0x9E3779B97F4A7C15ull) >> 50) & (N - 1), probes = 0;
            while (tab[s].count && tab[s].size != sz && ++probes < N) s = (s + 1) & (N - 1);
            if (probes >= N) { other += sz; continue; }
            tab[s].size = sz, tab[s].count++;
        }
        HeapUnlock(h[i]);
    }
    fprintf(stderr, "[heap] %d heaps, %llu blocks, %llu MB (sizes not counted: %llu MB); most bytes:\n", (int)nh,
            (unsigned long long)blocks, (unsigned long long)(bytes >> 20), (unsigned long long)(other >> 20));
    for (int k = 0; k < 16; k++) {
        int best = -1;
        for (int s = 0; s < N; s++)
            if (tab[s].count && (best < 0 || tab[s].size * tab[s].count > tab[best].size * tab[best].count)) best = s;
        if (best < 0) break;
        fprintf(stderr, "[heap]   %llu bytes x %llu = %llu MB\n", (unsigned long long)tab[best].size,
                (unsigned long long)tab[best].count, (unsigned long long)(tab[best].size * tab[best].count >> 20));
        tab[best].count = 0;
    }
}

uint64_t syshost_plat_guest_bytes(void) {  // (the committed regions of the window)
    uint64_t sum = 0;
    MEMORY_BASIC_INFORMATION mi;
    for (uint64_t a = g_lo; a < g_hi && VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi); a = (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize)
        if (mi.State == MEM_COMMIT) sum += mi.RegionSize;
    return sum;
}

void syshost_plat_heap_check(const char *where) {
    static int on = -1;
    if (on < 0) on = nxglue_env_bool(hh_plat_env("NXGLUE_DEBUG_TEST:heapcheck"), 0);
    if (on && !HeapValidate(GetProcessHeap(), 0, NULL)) {
        fprintf(stderr, "FATAL: heap corrupted (found at %s)\n", where);
        hh_plat_fatal_trace();
    }
}

// Fatal error (the port's fatal path): the last FATAL / exception line of the log in a message box, when there is no
// console (show_fatal, else MessageBox).
static void os_box(const char *title, const char *text) { MessageBoxA(NULL, text, title, MB_ICONERROR | MB_OK); }
void syshost_plat_fatal_notice(void) { hh_plat_fatal_show(g_log_path, os_box); }

void hh_plat_os_init(void) {
    log_to_file_without_console();
    require_cpu();
    _fmode = _O_BINARY;  // fopen/open default to binary (the runtime's "r"/"w" files are binary or LF text)
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    SetConsoleOutputCP(CP_UTF8);
    // NXGLUE_AFFINITY=<mask> (tests): only these logical processors, as on a CPU with fewer cores (0x55: 4 cores, 0x5: 2)
    if (getenv("NXGLUE_AFFINITY")) SetProcessAffinityMask(GetCurrentProcess(), (DWORD_PTR)strtoull(getenv("NXGLUE_AFFINITY"), NULL, 0));
    timeBeginPeriod(1);  // 1 ms Sleep / condition-variable timeouts (default 15.6 ms)
    // Opt out of EcoQoS and of Windows 11 ignoring the timer resolution while the window is occluded.
    PROCESS_POWER_THROTTLING_STATE pt = {
        .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
        .ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION,
        .StateMask = 0,
    };
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pt, sizeof pt);
}

// (Windows installed on a Steam Deck: the firmware's maker)
bool syshost_plat_is_steam_deck(void) {
    char v[64] = "";
    DWORD n = sizeof v;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS", "SystemManufacturer", RRF_RT_REG_SZ, NULL, v, &n) != ERROR_SUCCESS)
        return false;
    return !strncmp(v, "Valve", 5);
}

bool syshost_plat_exe_path(char *buf, size_t size) { return nxplat_self_exe(buf, size); }

// No exec() on Windows: nxplat_exec starts the new process and stands in for it until it ends (shared/plat).
void syshost_plat_exec(char *const argv[]) { nxplat_exec(argv); }

// ---- diagnostics
// DLL frames are named module+offset; frames in our own executable are left to the caller, which maps
// them to guest functions (runtime/dispatch.c) - mingw builds carry DWARF, not PDB symbols.
const char *syshost_plat_symbol(uint64_t pc, uint64_t *offset) {
    static __thread char name[MAX_PATH];
    HMODULE m;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)(uintptr_t)pc, &m))
        return NULL;
    if (m == GetModuleHandleA(NULL)) return NULL;
    char path[MAX_PATH];
    if (!GetModuleFileNameA(m, path, sizeof path)) return NULL;
    const char *b = strrchr(path, '\\');
    snprintf(name, sizeof name, "%s", b ? b + 1 : path);
    if (offset) *offset = pc - (uint64_t)(uintptr_t)m;
    return name;
}


void syshost_plat_print_backtrace(void) {
    void *bt[64];
    USHORT n = RtlCaptureStackBackTrace(0, 64, bt, NULL);
    uint64_t exe = (uint64_t)(uintptr_t)GetModuleHandleA(NULL);
    for (int i = 0; i < n; i++) {
        uint64_t pc = (uint64_t)(uintptr_t)bt[i], off = 0;
        const char *s = hh_plat.host_fn_name ? hh_plat.host_fn_name(pc, &off) : NULL;  // (game functions first: the OS names the game DLL only as a whole)
        if (!s) s = syshost_plat_symbol(pc, &off);
        if (s) fprintf(stderr, "  #%-2d %016llx %s+%llx\n", i, (unsigned long long)pc, s, (unsigned long long)off);
        else fprintf(stderr, "  #%-2d %016llx %s+%llx\n", i, (unsigned long long)pc, hh_plat.exe_label,
                     (unsigned long long)(pc - exe));
    }
}

static LONG WINAPI unhandled_filter(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    uint64_t fa = er->NumberParameters >= 2 ? er->ExceptionInformation[1] : 0;
    char what[48];
    snprintf(what, sizeof what, "exception %08lx", er->ExceptionCode);
    // x64 has no link register: report the return address on top of the stack (valid at function entry).
    uint64_t lr = 0;
    MEMORY_BASIC_INFORMATION mi;
    if (VirtualQuery((void *)(uintptr_t)ep->ContextRecord->Rsp, &mi, sizeof mi) && mi.State == MEM_COMMIT)
        lr = *(uint64_t *)(uintptr_t)ep->ContextRecord->Rsp;
    hh_plat_fault_report(what, fa, ep->ContextRecord->Rip, lr);
}

// abort() and the C runtime's invalid-parameter check end the process with a fast fail (0xC0000409) that no exception
// filter sees: report those as well (the fatal path puts SIGABRT back to the default before its own abort)
static void abort_handler(int sig) {
    (void)sig;
    fprintf(stderr, "\n*** abort()\n");
    hh_plat_fatal_trace();
}
static void invalid_parameter(const wchar_t *expr, const wchar_t *fn, const wchar_t *file, unsigned line, uintptr_t r) {
    (void)expr, (void)fn, (void)file, (void)line, (void)r;  // (all NULL in the release C runtime)
    fprintf(stderr, "\n*** C runtime: invalid parameter\n");
    hh_plat_fatal_trace();
}

void syshost_plat_crash_handler_install(void) {
    ULONG guarantee = 64 << 10;  // room for the report after a stack overflow
    SetThreadStackGuarantee(&guarantee);
    if (g_report_crashes) return;
    g_report_crashes = true;
    SetUnhandledExceptionFilter(unhandled_filter);
    signal(SIGABRT, abort_handler);
    _set_invalid_parameter_handler(invalid_parameter);
}

void syshost_plat_crash_handler_uninstall(void) {}  // (no per-thread allocation here)

// ---- POSIX shims (win_compat.h)
// The OS does not fault on reserved pages (ReadFile / WriteFile fail with ERROR_NOACCESS instead): guest buffers
// are committed first.
static ssize_t prw(int fd, void *buf, size_t n, off_t off, bool write) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    syshost_plat_commit((uint64_t)(uintptr_t)buf, n);
    size_t done = 0;
    while (done < n) {
        OVERLAPPED ov = {0};
        uint64_t o = (uint64_t)off + done;
        ov.Offset = (DWORD)o;
        ov.OffsetHigh = (DWORD)(o >> 32);
        DWORD chunk = n - done > 0x40000000 ? 0x40000000 : (DWORD)(n - done), got = 0;
        BOOL ok = write ? WriteFile(h, (const char *)buf + done, chunk, &got, &ov)
                        : ReadFile(h, (char *)buf + done, chunk, &got, &ov);
        if (!ok) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            return done ? (ssize_t)done : -1;
        }
        if (!got) break;
        done += got;
    }
    return (ssize_t)done;
}
ssize_t pread(int fd, void *buf, size_t n, off_t off) { return prw(fd, buf, n, off, false); }
ssize_t pwrite(int fd, const void *buf, size_t n, off_t off) { return prw(fd, (void *)buf, n, off, true); }

// ---- child processes (shared/plat nxplat_spawn: one job that ends with this process; CFG off on request)
SyshostPlatProc syshost_plat_spawn(const char *const argv[], const char *log_path, bool append_log) {
    NxplatSpawn o = {.log_path = log_path, .append_log = append_log, .new_group = true};
    return (SyshostPlatProc)nxplat_spawn(argv, &o);
}

SyshostPlatProc syshost_plat_spawn_no_cfg(const char *const argv[], const char *log_path, bool append_log, unsigned long *error) {
    unsigned long e = 0;
    NxplatSpawn o = {.log_path = log_path, .append_log = append_log, .new_group = true, .no_cfg = &e};
    SyshostPlatProc p = (SyshostPlatProc)nxplat_spawn(argv, &o);
    if (error) *error = e;
    return p;
}

void syshost_plat_proc_kill(SyshostPlatProc p) {  // (what it started ends with this process: the job)
    nxplat_proc_stop((NxplatProc)p, true);
    nxplat_proc_wait((NxplatProc)p, true, NULL);
}

int syshost_plat_proc_wait(SyshostPlatProc p, bool block) {
    NxplatExit e;
    int r = nxplat_proc_wait((NxplatProc)p, block, &e);
    if (r == 0) return -1;
    if (r < 0) return 255;  // (not a process we can wait for: ended as far as the caller is concerned)
    return e.code;
}

bool syshost_plat_remove_tree(const char *dir) { return nxplat_fs_remove_tree(dir); }

// End the process at once, skipping DLL teardown (from an atexit handler, after flushing). Exit status 0.
void syshost_plat_terminate(void) { TerminateProcess(GetCurrentProcess(), 0); }

// Thread names: not set on Windows (SetThreadDescription needs a wide string and Windows 10 1607).
void syshost_plat_thread_name(const char *name) { nxplat_thread_name(name); }
void syshost_plat_thread_guest(int prio) { (void)prio; }
void syshost_plat_thread_perf_core(int role) { (void)role; }
void syshost_plat_thread_default_core(void) {}
#else
typedef int hh_plat_windows_unused;  // (not Windows: this file is empty)
#endif
