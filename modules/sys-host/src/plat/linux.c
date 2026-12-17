// sys-host platform layer, Linux (include/syshost_plat.h, CONTRACTS 4.4). x86-64 and aarch64.
// SPDX-License-Identifier: MIT
#if defined(__linux__)
#define _GNU_SOURCE
#include "nxplat_vm.h"       // (shared/plat: the OS primitives; Linux policy stays here)
#include "nxplat_thread.h"
#include "nxplat_time.h"
#include "nxplat_proc.h"
#include "nxplat_dl.h"
#include "nxplat_fs.h"
#include <malloc.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <linux/userfaultfd.h>
#include <stdatomic.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "plat_internal.h"
#include "nxglue_logpolicy.h"   // (shared/logpolicy: the one log policy, vendored copy)


// ---- page write tracking (syshost_plat_written_pages), on by default from the first query (NXGLUE_WRITE_TRACKING=off: off; gfx-host's region
// mirrors use it on copy paths: NXGLUE_DEBUG_FEATURE=region_mirror). Two ways, re-implemented from LASRecomp's Linux layer:
// - default (auto): the kernel's. The guest window is registered with a userfaultfd in asynchronous write-protect mode: the kernel
//   lifts a page's protection at its first write (also its own writes: file reads into guest memory) and remembers it;
//   PAGEMAP_SCAN lists a range's written pages and protects them again in one call (Linux 6.7+). Where that is
//   missing: the soft way below. The probe logs why each way was not taken.
//   (=kernel: the kernel's way only, never soft; =soft: the soft way only; for A/B runs.) Not used, measured 11-25
//   (research/write-tracking-tiers-20261125.md): userfaultfd's synchronous write protection (a handler thread takes
//   each fault: 10-12 us per fault against soft's 4-5 us on x86 and arm64) and soft-dirty bits (/proc/self/clear_refs
//   clears the whole process: 14 ms with 2 GB resident on x86; arm64 has none).
// - =soft: mprotect + SIGSEGV. A query protects the pages it covered read-only; the first CPU write to one faults,
//   crash_handler (soft_fault) records it and gives write access back. The kernel's own writes would fail on a
//   protected page instead: syshost_plat_os_write opens the range first (file reads, services/fs.c). The GPU's mapping is not
//   the CPU's page table: a driver pinning such pages for writing (a host-pointer import) goes through
//   syshost_plat_os_write_begin / _end (gfx-host's os_write_begin).
// Only pages a query covered are ever protected: memory nobody asks about never faults. Hot pages (soft): a page
// written again after each of its last SOFT_HOT_MIN re-arms stays open for the next 2..32 queries of it (reported
// written each time, the safe side), then is armed once more to see whether it is still written
// (NXGLUE_DEBUG_TEST=soft_hot=0: off). Each fault costs 4-13 us on the boards; a buffer the game rewrites every frame took
// 17k of them a second (one port on a Nova, ROCKNIX).
#ifndef UFFD_USER_MODE_ONLY
#define UFFD_USER_MODE_ONLY 1
#endif
#ifndef UFFD_FEATURE_WP_UNPOPULATED
#define UFFD_FEATURE_WP_UNPOPULATED (1 << 13)
#endif
#ifndef UFFD_FEATURE_WP_ASYNC
#define UFFD_FEATURE_WP_ASYNC (1 << 15)
#endif
typedef struct { uint64_t start, end, categories; } WtRegion;  // (linux/fs.h's PAGEMAP_SCAN ABI, spelled out)
typedef struct {
    uint64_t size, flags, start, end, walk_end, vec, vec_len, max_pages;
    uint64_t category_inverted, category_mask, category_anyof_mask, return_mask;
} WtScan;
#define WT_PAGEMAP_SCAN _IOWR('f', 16, WtScan)
#define WT_PAGE_IS_WRITTEN (1 << 1)
#define WT_SCAN_WP_MATCHING (1 << 0)
#define WT_SCAN_CHECK_WPASYNC (1 << 1)
static int g_uffd = -1, g_pagemap = -1;
static _Atomic uint64_t g_wt_queries, g_wt_pages;
static uint64_t g_wt_lo, g_wt_hi, g_wt_page;
static uint64_t g_track_lo, g_track_hi;  // (the guest window: tracking starts at the first query, track_start)
static pthread_once_t g_track_once = PTHREAD_ONCE_INIT;
static void track_start(void);

static void wt_off(const char *why) {
    fprintf(stderr, "[plat] no kernel page write tracking: %s (%s)\n", why, strerror(errno));
    if (g_pagemap >= 0) close(g_pagemap);
    if (g_uffd >= 0) close(g_uffd);
    g_pagemap = g_uffd = -1;
}
static bool wt_register(uint64_t lo, uint64_t hi) {
    struct uffdio_register r = {.range = {.start = lo, .len = hi - lo}, .mode = UFFDIO_REGISTER_MODE_WP};
    return ioctl(g_uffd, UFFDIO_REGISTER, &r) == 0;
}
// A userfaultfd, each way in turn: the syscall for user-mode faults only (Linux 5.11+; allowed with
// vm.unprivileged_userfaultfd=0), the plain syscall (older kernels refuse that flag: EINVAL), then /dev/userfaultfd
// (Linux 6.1+: for a sandbox or seccomp profile that denies the syscall but grants the device).
static int wt_uffd_open(const char **how) {
    int fd = (int)syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY);
    *how = "syscall, user-mode faults";
    if (fd < 0 && errno == EINVAL) fd = (int)syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK), *how = "syscall";
    if (fd < 0 && errno != ENOSYS) {
        int e = errno, dev = open("/dev/userfaultfd", O_RDWR | O_CLOEXEC);
        if (dev >= 0) {
            fd = ioctl(dev, _IO(0xAA, 0x00), O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY), *how = "/dev/userfaultfd";
            close(dev);
        } else errno = e;
    }
    return fd;
}
// Self-test on a scratch mapping before the guest window is registered: a page written after a scan is listed by
// the next scan, the others not, and the scan after that lists nothing. A kernel that fails it is not used.
static bool wt_selftest(void) {
    uint64_t pg = (uint64_t)nxplat_page_size();
    uint8_t *m = nxplat_vm_reserve(NULL, 4 * pg, NXPLAT_PROT_RW, 0);
    if (!m) return false;
    bool ok = false;
    uint64_t lo = (uintptr_t)m, hi = lo + 4 * pg;
    struct uffdio_register r = {.range = {.start = lo, .len = hi - lo}, .mode = UFFDIO_REGISTER_MODE_WP};
    if (ioctl(g_uffd, UFFDIO_REGISTER, &r) == 0) {
        WtRegion v[4];
        int n[3];
        for (int k = 0; k < 3; k++) {
            if (k == 1) m[2 * pg + 9] = 1;
            WtScan sc = {.size = sizeof sc, .flags = WT_SCAN_WP_MATCHING | WT_SCAN_CHECK_WPASYNC, .start = lo, .end = hi,
                         .vec = (uintptr_t)v, .vec_len = 4, .category_mask = WT_PAGE_IS_WRITTEN, .return_mask = WT_PAGE_IS_WRITTEN};
            n[k] = ioctl(g_pagemap, WT_PAGEMAP_SCAN, &sc);
            if (k == 1) ok = n[1] == 1 && v[0].start == lo + 2 * pg && v[0].end == lo + 3 * pg;
        }
        ok = ok && n[0] >= 0 && n[2] == 0;
        struct uffdio_range ur = {.start = lo, .len = hi - lo};
        ioctl(g_uffd, UFFDIO_UNREGISTER, &ur);
    }
    nxplat_vm_release(m, 4 * pg);
    return ok;
}
static bool wt_init(uint64_t lo, uint64_t hi) {
    const char *how;
    if (NXPLAT_ANDROID) { wt_off("userfaultfd write protection: not on Android yet (A4)"); return false; }
    g_uffd = wt_uffd_open(&how);
    if (g_uffd < 0) { wt_off("userfaultfd (kernel without CONFIG_USERFAULTFD, or denied)"); return false; }
    struct uffdio_api api = {.api = UFFD_API, .features = UFFD_FEATURE_WP_ASYNC | UFFD_FEATURE_WP_UNPOPULATED};
    if (ioctl(g_uffd, UFFDIO_API, &api)) { wt_off("asynchronous write protection needs Linux 6.7"); return false; }
    g_pagemap = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    if (g_pagemap < 0) { wt_off("/proc/self/pagemap"); return false; }
    if (!wt_selftest()) { errno = 0; wt_off("PAGEMAP_SCAN self-test failed (needs Linux 6.7)"); return false; }
    if (!wt_register(lo, hi)) { wt_off("register"); return false; }
    g_wt_lo = lo, g_wt_hi = hi, g_wt_page = (uint64_t)nxplat_page_size();
    fprintf(stderr, "[plat] page write tracking: kernel (userfaultfd asynchronous write protection + PAGEMAP_SCAN; %s)\n", how);
    return true;
}

enum { SOFT_NONE, SOFT_ARMED, SOFT_RELEASING, SOFT_OPEN, SOFT_ARMING };
// (page states: never ours, protected, being opened, open again, being protected. Only the thread that moved a page
//  into RELEASING or ARMING changes its protection, so the state never says OPEN while the page is still protected:
//  a query publishes ARMED only after its mprotect, and a fault or os_write that meets ARMING waits for it)
static _Atomic uint8_t *g_soft_state, *g_soft_written;    // one byte per 4K page of [g_soft_lo, g_soft_hi)
static _Atomic uint8_t *g_soft_streak, *g_soft_skip;      // (hot pages: re-arms in a row that faulted; queries left open)
static bool g_soft_hot = true;
#define SOFT_HOT_MIN 3
static uint64_t g_soft_lo, g_soft_hi;
static _Atomic uint64_t g_soft_faults, g_soft_queries, g_soft_protects, g_soft_kept;
static _Atomic int g_soft_hold, g_soft_inflight;
#define SOFT_PAGE 4096ull

static void soft_init(uint64_t lo, uint64_t hi) {
    uint64_t n = (hi - lo) / SOFT_PAGE;
    g_soft_state = calloc(n, 1), g_soft_written = calloc(n, 1);  // (untouched parts cost nothing)
    g_soft_streak = calloc(n, 1), g_soft_skip = calloc(n, 1);
    if (!g_soft_state || !g_soft_written || !g_soft_streak || !g_soft_skip) {
        free((void *)g_soft_state), free((void *)g_soft_written), free((void *)g_soft_streak), free((void *)g_soft_skip);
        g_soft_state = g_soft_written = g_soft_streak = g_soft_skip = NULL;
        return;
    }
    const char *hot = hh_plat_env("NXGLUE_DEBUG_TEST:soft_hot");
    g_soft_hot = !hot || !*hot || atoi(hot) != 0;
    g_soft_lo = lo, g_soft_hi = hi;
    fprintf(stderr, "[plat] page write tracking: soft (mprotect + SIGSEGV) over %llx-%llx%s\n", (unsigned long long)lo,
            (unsigned long long)hi, g_soft_hot ? "" : " (hot pages off)");
}
static bool soft_release(uint64_t p) {  // page p writable again (on return), counted written; false: not ours
    for (;;) {
        uint8_t st = SOFT_ARMED;
        if (atomic_compare_exchange_strong(&g_soft_state[p], &st, SOFT_RELEASING)) {
            atomic_store(&g_soft_written[p], 1);  // (before it opens: a query that sees it open sees it written)
            nxplat_vm_protect((void *)(uintptr_t)(g_soft_lo + p * SOFT_PAGE), SOFT_PAGE, NXPLAT_PROT_RW);
            atomic_store(&g_soft_state[p], SOFT_OPEN);
            atomic_fetch_add(&g_soft_faults, 1);
            return true;
        }
        // (another thread opens or protects it: wait for it. ARMED again: a query re-armed it meanwhile, open it here)
        while (st == SOFT_RELEASING || st == SOFT_ARMING) st = atomic_load(&g_soft_state[p]);
        if (st != SOFT_ARMED) return st != SOFT_NONE;  // (OPEN: another thread opened it, the write retries)
    }
}
static bool soft_fault(uint64_t fa) {
    if (!g_soft_state || fa < g_soft_lo || fa >= g_soft_hi) return false;
    return soft_release((fa - g_soft_lo) / SOFT_PAGE);
}
void syshost_plat_os_write(uint64_t addr, uint64_t size) {
    if (!g_soft_state || !size || addr >= g_soft_hi || addr + size <= g_soft_lo) return;
    uint64_t a = addr < g_soft_lo ? g_soft_lo : addr, b = addr + size > g_soft_hi ? g_soft_hi : addr + size;
    for (uint64_t p = (a - g_soft_lo) / SOFT_PAGE; p <= (b - 1 - g_soft_lo) / SOFT_PAGE; p++) {
        uint8_t st = atomic_load(&g_soft_state[p]);  // (not only ARMED: a page being protected or opened is waited for)
        if (st != SOFT_NONE && st != SOFT_OPEN) soft_release(p);
    }
}
void syshost_plat_os_write_begin(uint64_t addr, uint64_t size) {  // (queries protect nothing meanwhile: all written, the safe side)
    if (!g_soft_state) return;
    atomic_fetch_add(&g_soft_hold, 1);
    while (atomic_load(&g_soft_inflight)) nxplat_yield();
    syshost_plat_os_write(addr, size);
}
void syshost_plat_os_write_end(void) {
    if (g_soft_state) atomic_fetch_sub(&g_soft_hold, 1);
}
// An open page a query covers: true = keep it open this time (marked written), false = arm it. (Two queries of one page
// at once may race on its counters: either answer is safe, the page states are untouched here.)
static bool soft_hot_keep(uint64_t p) {
    uint8_t s = atomic_load_explicit(&g_soft_skip[p], memory_order_relaxed);
    if (s > 1) {
        atomic_store_explicit(&g_soft_skip[p], s - 1, memory_order_relaxed);
        atomic_store(&g_soft_written[p], 1);
        return true;
    }
    if (s == 1) {  // (the probe: armed again; marked first, since writes while it was open took no fault)
        atomic_store_explicit(&g_soft_skip[p], 0, memory_order_relaxed);
        atomic_store(&g_soft_written[p], 1);
        return false;
    }
    uint8_t k = atomic_load_explicit(&g_soft_streak[p], memory_order_relaxed);
    if (k < 15) atomic_store_explicit(&g_soft_streak[p], ++k, memory_order_relaxed);
    if (k < SOFT_HOT_MIN) return false;
    unsigned open_for = 1u << (k - SOFT_HOT_MIN + 1);
    atomic_store_explicit(&g_soft_skip[p], (uint8_t)(1 + (open_for > 32 ? 32 : open_for)), memory_order_relaxed);
    atomic_fetch_add(&g_soft_kept, 1);
    return true;  // (its mark is still set from the fault)
}
static int soft_written_pages_(uint64_t addr, uint64_t size, uint64_t *pages, int max) {
    uint64_t first = (addr - g_soft_lo) / SOFT_PAGE, last = (addr + size - 1 - g_soft_lo) / SOFT_PAGE;
    for (uint64_t p = first; p <= last;) {  // runs of pages to arm: protected first (one mprotect each), then the marks taken
        // (a run of open pages, each claimed ARMING by compare-exchange - a page another query took meanwhile ends the
        //  run - and counted written: a page no query covered before was never protected, so whatever was written there
        //  is unseen (as the kernel's way does for pages present at registration); an open page was written since it was
        //  armed (its mark may have gone to a query that met it RELEASING); and a write that lands before the mprotect
        //  below takes no fault: marked here, this query reports it. A hot open page stays open and ends the run.
        //  Each page is looked at once: the page that ended a run is not looked at again)
        uint64_t q = p;
        for (uint8_t st; q <= last; q++) {
            st = atomic_load(&g_soft_state[q]);
            if (st == SOFT_ARMED) { atomic_store_explicit(&g_soft_streak[q], 0, memory_order_relaxed); break; }  // (not written since)
            if (st != SOFT_NONE && st != SOFT_OPEN) break;
            if (g_soft_hot && st == SOFT_OPEN && soft_hot_keep(q)) break;
            if (!atomic_compare_exchange_strong(&g_soft_state[q], &st, SOFT_ARMING)) break;
            atomic_store(&g_soft_written[q], 1);
        }
        if (q > p) {
            // (ARMED is published only after the protection: a fault or os_write meanwhile waits on ARMING, so a release
            //  can never run between the state and the mprotect and leave the page OPEN but read-only - every write to it
            //  would then fault forever)
            if (nxplat_vm_protect((void *)(uintptr_t)(g_soft_lo + p * SOFT_PAGE), (q - p) * SOFT_PAGE, NXPLAT_PROT_R)) {
                static int warned;
                if (warned++ < 5) fprintf(stderr, "[plat] soft tracking: mprotect %llx +%llu pages failed: %s\n",
                                          (unsigned long long)(g_soft_lo + p * SOFT_PAGE), (unsigned long long)(q - p), strerror(errno));
                for (uint64_t i = p; i < q; i++) atomic_store(&g_soft_written[i], 1), atomic_store(&g_soft_state[i], SOFT_OPEN);
            } else
                for (uint64_t i = p; i < q; i++) atomic_store(&g_soft_state[i], SOFT_ARMED);
            atomic_fetch_add(&g_soft_protects, 1);
        }
        p = q + 1;
    }
    int n = 0;
    for (uint64_t p = first; p <= last; p++)
        if (atomic_load(&g_soft_written[p]) && atomic_exchange(&g_soft_written[p], 0)) {
            if (n < max) pages[n] = g_soft_lo + p * SOFT_PAGE;
            n++;
        }
    uint64_t q = atomic_fetch_add(&g_soft_queries, 1);
    static uint64_t last_log;
    uint64_t now = syshost_plat_now_ns();
    if (now - last_log > 10000000000ull) {
        fprintf(stderr, "[plat] soft tracking, last 10 s: %llu queries, %llu protects, %llu faults, %llu hot\n", (unsigned long long)q,
                (unsigned long long)atomic_exchange(&g_soft_protects, 0), (unsigned long long)atomic_exchange(&g_soft_faults, 0),
                (unsigned long long)atomic_exchange(&g_soft_kept, 0));
        atomic_store(&g_soft_queries, 0);
        last_log = now;
    }
    return n < max ? n : max;
}
static int soft_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max) {
    if (addr < g_soft_lo || addr + size > g_soft_hi || max <= 0) return -1;
    atomic_fetch_add(&g_soft_inflight, 1);
    int n;
    if (atomic_load(&g_soft_hold)) {  // (a driver is pinning: protect nothing, every page counts as written)
        uint64_t first = (addr - g_soft_lo) / SOFT_PAGE, last = (addr + size - 1 - g_soft_lo) / SOFT_PAGE;
        n = 0;
        // (an armed page faults on its next write and is marked again: its mark may go; an open page takes no fault, so
        //  its mark stays set and the first query after the pin reports it: a write after this query is not lost.
        //  The order - clear, then look - keeps a write that arms-to-opens the page meanwhile marked.)
        for (uint64_t p = first; p <= last && n < max; p++) {
            atomic_store(&g_soft_written[p], 0);
            if (atomic_load(&g_soft_state[p]) != SOFT_ARMED) atomic_store(&g_soft_written[p], 1);
            pages[n++] = g_soft_lo + p * SOFT_PAGE;
        }
    } else n = soft_written_pages_(addr, size, pages, max);
    atomic_fetch_sub(&g_soft_inflight, 1);
    return n;
}

// ---- guest address space
// Everything readable/writable from the start, like macOS: the guest maps at 4K granularity, and untouched pages
// cost nothing (MAP_NORESERVE: the 12 GB window doesn't count against overcommit).
bool syshost_plat_reserve_guest(uint64_t lo, uint64_t hi) {
    if (!nxplat_vm_reserve((void *)(uintptr_t)lo, hi - lo, NXPLAT_PROT_RW, NXPLAT_VM_NORESERVE | NXPLAT_VM_NOREPLACE)) return false;
    g_track_lo = lo, g_track_hi = hi;  // (tracking starts at the first query: track_start)
    return true;
}

// Write tracking is on by default (NXGLUE_WRITE_TRACKING=off turns it off, =soft forces the soft way), but it only starts
// at the first syshost_plat_written_pages call: paths that never ask (pools imported in place) never register the window or
// take a fault. gfx-host asks only for a consumer that needs it (exec.c pt_init: region mirrors on copy paths, the
// vertex cache, the storage write watch); its texture upload checks use it only once it is on, so with the pools
// imported (libmali) nothing starts it. Starting late is exact: the first query of a page reports it as written
// (kernel: present pages registered late carry no write-protect bit; soft: a page no query covered before).
static void track_start(void) {
    const char *wt = getenv("NXGLUE_WRITE_TRACKING");   // auto (unset, empty, any other word) | kernel | soft | off
    if (!g_track_hi || (wt && !strcmp(wt, "off"))) return;
    if (wt && !strcmp(wt, "soft")) soft_init(g_track_lo, g_track_hi);
    else if (!wt_init(g_track_lo, g_track_hi)) {
        if (wt && !strcmp(wt, "kernel")) fprintf(stderr, "[plat] page write tracking: off (NXGLUE_WRITE_TRACKING=kernel)\n");
        else soft_init(g_track_lo, g_track_hi);
    }
}

// Fresh zero pages over the whole window (the old ones are released at once). The new mapping is registered again;
// soft tracking forgets its pages (all open now, none written: the core drops what it keyed by guest memory).
bool syshost_plat_reset_guest(uint64_t lo, uint64_t hi) {
    if (nxplat_vm_reserve((void *)(uintptr_t)lo, hi - lo, NXPLAT_PROT_RW, NXPLAT_VM_NORESERVE | NXPLAT_VM_FIXED) != (void *)(uintptr_t)lo)
        return false;
    if (g_uffd >= 0 && !wt_register(lo, hi)) wt_off("register after reset");
    if (g_soft_state && lo < g_soft_hi && hi > g_soft_lo) {
        uint64_t a = lo < g_soft_lo ? g_soft_lo : lo, b = hi > g_soft_hi ? g_soft_hi : hi;
        for (uint64_t p = (a - g_soft_lo) / SOFT_PAGE; p < (b - g_soft_lo) / SOFT_PAGE; p++)
            if (atomic_load(&g_soft_state[p]) || atomic_load(&g_soft_skip[p]) || atomic_load(&g_soft_streak[p])) {
                atomic_store(&g_soft_state[p], SOFT_NONE), atomic_store(&g_soft_written[p], 0);
                atomic_store(&g_soft_streak[p], 0), atomic_store(&g_soft_skip[p], 0);
            }
    }
    return true;
}

void syshost_plat_commit(uint64_t addr, uint64_t size) { (void)addr; (void)size; }

int syshost_plat_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max, uint64_t *page) {
    pthread_once(&g_track_once, track_start);
    if (g_soft_state) { *page = SOFT_PAGE; return soft_written_pages(addr, size, pages, max); }
    if (g_pagemap < 0 || addr < g_wt_lo || addr + size > g_wt_hi || max <= 0) return -1;
    WtRegion v[64];
    uint64_t at = addr, end = addr + size;
    int n = 0;
    while (at < end && n < max) {
        WtScan sc = {.size = sizeof sc, .flags = WT_SCAN_WP_MATCHING | WT_SCAN_CHECK_WPASYNC, .start = at, .end = end,
                     .vec = (uintptr_t)v, .vec_len = 64, .max_pages = (uint64_t)(max - n),
                     .category_mask = WT_PAGE_IS_WRITTEN, .return_mask = WT_PAGE_IS_WRITTEN};
        int r = ioctl(g_pagemap, WT_PAGEMAP_SCAN, &sc);  // (stops early when vec or max_pages fills: walk_end)
        if (r < 0 || sc.walk_end <= at) return -1;
        for (int i = 0; i < r; i++)
            for (uint64_t q = v[i].start; q < v[i].end && n < max; q += g_wt_page) pages[n++] = q;
        at = sc.walk_end;
    }
    if (at < end) {  // (more than fit: protect the rest too, the caller takes all)
        struct uffdio_writeprotect wp = {.range = {.start = addr, .len = size}, .mode = UFFDIO_WRITEPROTECT_MODE_WP};
        ioctl(g_uffd, UFFDIO_WRITEPROTECT, &wp);
    }
    *page = g_wt_page;
    uint64_t qn = atomic_fetch_add(&g_wt_queries, 1);
    atomic_fetch_add(&g_wt_pages, (uint64_t)n);
    static _Atomic uint64_t last_log;
    uint64_t now = syshost_plat_now_ns(), ll = atomic_load(&last_log);
    if (now - ll > 10000000000ull && atomic_compare_exchange_strong(&last_log, &ll, now))
        fprintf(stderr, "[plat] kernel tracking, last 10 s: %llu queries, %llu written pages\n", (unsigned long long)qn + 1,
                (unsigned long long)atomic_exchange(&g_wt_pages, 0)), atomic_store(&g_wt_queries, 0);
    return n;
}

int syshost_plat_protect(uint64_t addr, uint64_t size, int prot) {
    int p = prot == SYSHOST_PLAT_PROT_NONE ? NXPLAT_PROT_NONE : prot == SYSHOST_PLAT_PROT_READ ? NXPLAT_PROT_R : NXPLAT_PROT_RW;
    return nxplat_vm_protect((void *)(uintptr_t)addr, size, p);
}

// ---- time
uint64_t syshost_plat_now_ns(void) { return nxplat_now_ns(); }

void syshost_plat_sleep_until_ns(uint64_t t) {
    int y;
    t = hh_plat_bench_vsync_deadline(t, syshost_plat_now_ns(), &y);   // (NXGLUE_BENCH=uncap on the vsync timer only)
    if (__builtin_expect(y, 0)) { nxplat_yield(); return; }
    nxplat_sleep_until_ns(t);
}

// Real-time scheduling where the user may have it (rtkit / limits.conf), else just a higher priority: keeps the
// vsync thread on time while the guest threads load every core.
void syshost_plat_thread_realtime(uint64_t period_ns) {
    (void)period_ns;
    hh_plat_bench_vsync_mark();
    if (nxplat_thread_fifo(1) == 0) return;
    nxplat_thread_nice(-10);  // (per thread on Linux; fails quietly without CAP_SYS_NICE)
}

// ---- big and little cores (LASRecomp #533)
// The scheduler places a thread by its recent load, so a game or render thread that idles for part of each frame
// often lands on a little core: on an RK3588 (4x Cortex-A55 + 4x A76) LAS's main thread ran on an A55 most of the time
// and missed its frames. A core's class: its cpu_capacity (arm64, from the device tree), else its highest frequency.
// "Big" = every class above the lowest, within the process affinity. NXGLUE_PCORE=0: off.
static pthread_once_t pcore_once = PTHREAD_ONCE_INIT;
static NxplatCpuSet pcore_set, pcore_all;  // the big cores; the process's own cores (syshost_plat_thread_default_core)
static int pcore_n;  // 0: no selection (off, not hybrid, or the affinity allows only one class)

static long cpu_sysfs_long(int cpu, const char *file) {
    char p[96], b[32];
    snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/%s", cpu, file);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    long v = fgets(b, sizeof b, f) ? atol(b) : -1;
    fclose(f);
    return v;
}

#if !defined(__aarch64__)  // (Intel hybrid only)
// "0-7,16-23" (a sysfs cpu list) into a set; the number of cpus, or -1 when the file is missing / empty
static int cpulist_read(const char *path, NxplatCpuSet *set) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char b[256];
    bool ok = fgets(b, sizeof b, f) != NULL;
    fclose(f);
    if (!ok) return -1;
    nxplat_cpuset_zero(set);
    int n = 0;
    for (char *p = b; *p && *p != '\n';) {
        char *q;
        long lo = strtol(p, &q, 10), hi = lo;
        if (q == p) break;
        if (*q == '-') hi = strtol(q + 1, &q, 10);
        for (long c = lo; c <= hi && c < NXPLAT_CPUS; c++) nxplat_cpuset_set(set, (int)c), n++;
        p = *q == ',' ? q + 1 : q;
    }
    return n ? n : -1;
}
#endif

static void pcore_log_set(const char *how, int ncpu) {
    char list[256] = "";
    size_t n = 0;
    for (int c = 0; c < NXPLAT_CPUS; c++)
        if (nxplat_cpuset_isset(&pcore_set, c) && n < sizeof list - 8) n += (size_t)snprintf(list + n, sizeof list - n, "%s%d", n ? "," : "", c);
    fprintf(stderr, "[pcore] big.LITTLE / hybrid CPU (%s): game threads on cores %s (%d of %d)\n", how, list, pcore_n, ncpu);
}

static void pcore_init(void) {
    const char *e = getenv("NXGLUE_PCORE");
    if (!nxglue_env_bool(e, 1)) { fprintf(stderr, "[pcore] off (NXGLUE_PCORE=0): default scheduling\n"); return; }
    NxplatCpuSet allowed;
    if (nxplat_process_affinity(&allowed) != 0) return;
    pcore_all = allowed;
    int ncpu = nxplat_cpuset_count(&allowed);
    char how[96];
#if defined(__aarch64__)
    // arm64: each core's capacity from the device tree; big = every class above the lowest (RK3588: A76 4-7;
    // QCS6490: the A78s)
    long cap[NXPLAT_CPUS], lo = -1, hi = -1;
    for (int c = 0; c < NXPLAT_CPUS; c++) {
        cap[c] = nxplat_cpuset_isset(&allowed, c) ? cpu_sysfs_long(c, "cpu_capacity") : -1;
        if (cap[c] <= 0) continue;
        if (lo < 0 || cap[c] < lo) lo = cap[c];
        if (cap[c] > hi) hi = cap[c];
    }
    if (lo > 0 && hi > lo) {
        nxplat_cpuset_zero(&pcore_set);
        for (int c = 0; c < NXPLAT_CPUS; c++)
            if (cap[c] > lo) nxplat_cpuset_set(&pcore_set, c), pcore_n++;
        snprintf(how, sizeof how, "cpu_capacity %ld..%ld", lo, hi);
        pcore_log_set(how, ncpu);
        return;
    }
    if (lo > 0) { fprintf(stderr, "[pcore] %d cores of one capacity: default scheduling\n", ncpu); return; }
#else
    // Intel hybrid: the kernel lists the P and E cores (these files exist only on a hybrid CPU)
    NxplatCpuSet pc, ec;
    if (cpulist_read("/sys/devices/cpu_core/cpus", &pc) > 0 && cpulist_read("/sys/devices/cpu_atom/cpus", &ec) > 0) {
        nxplat_cpuset_and(&pcore_set, &pc, &allowed);
        nxplat_cpuset_and(&ec, &ec, &allowed);
        if (nxplat_cpuset_count(&pcore_set) && nxplat_cpuset_count(&ec)) {
            pcore_n = nxplat_cpuset_count(&pcore_set);
            pcore_log_set("cpu_core / cpu_atom", ncpu);
            return;
        }
        fprintf(stderr, "[pcore] hybrid CPU, but the affinity allows one kind only: default scheduling\n");
        return;
    }
#endif
    // Otherwise each core's highest frequency, and only a large gap counts (a desktop's favoured cores report a few
    // percent more than the rest; pinning the game to those one or two would be a big regression): big and little when
    // the slowest is under 80 % of the fastest, big = every core within 80 % of the fastest
    long f[NXPLAT_CPUS], flo = -1, fhi = -1;
    for (int c = 0; c < NXPLAT_CPUS; c++) {
        f[c] = nxplat_cpuset_isset(&allowed, c) ? cpu_sysfs_long(c, "cpufreq/cpuinfo_max_freq") : -1;
        if (f[c] <= 0) continue;
        if (flo < 0 || f[c] < flo) flo = f[c];
        if (f[c] > fhi) fhi = f[c];
    }
    if (flo <= 0 || flo * 5 >= fhi * 4) {
        fprintf(stderr, "[pcore] %d cores of one class (highest frequency %ld..%ld kHz): default scheduling\n", ncpu, flo, fhi);
        return;
    }
    nxplat_cpuset_zero(&pcore_set);
    for (int c = 0; c < NXPLAT_CPUS; c++)
        if (f[c] > 0 && f[c] * 5 >= fhi * 4) nxplat_cpuset_set(&pcore_set, c), pcore_n++;
    snprintf(how, sizeof how, "highest frequency %ld..%ld kHz", flo, fhi);
    pcore_log_set(how, ncpu);
}

void syshost_plat_thread_default_core(void) {
    pthread_once(&pcore_once, pcore_init);
    if (pcore_n) nxplat_thread_affinity_set(&pcore_all);
}

// The game's own threads join the big cores too: its frame work isn't only on the main thread (LAS on an RK3588:
// vblanks missed in 11-12 % of 2 s windows with the guest threads free, 2 % on the A76s). On the Switch the game owns
// its cores as well.
void syshost_plat_thread_name(const char *name) { nxplat_thread_name(name); }  // (cut to 15 bytes: a longer name is refused)

void syshost_plat_thread_guest(int prio) {
    (void)prio;
    pthread_once(&pcore_once, pcore_init);
    if (!pcore_n) return;
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("NXGLUE_PCORE_GUEST");
        on = !e || !*e || atoi(e) != 0;
        fprintf(stderr, "[pcore] guest threads: %s\n", on ? "big cores" : "all cores (NXGLUE_PCORE_GUEST=0)");
    }
    nxplat_thread_affinity_set(on ? &pcore_set : &pcore_all);
}

void syshost_plat_thread_perf_core(int role) {
    pthread_once(&pcore_once, pcore_init);
    if (!pcore_n) return;
    bool ok = nxplat_thread_affinity_set(&pcore_set) == 0;
    static int logged;  // (once per role)
    static const char *const names[] = {"game", "render", "vsync"};
    if (role < 0 || role > 2 || (__atomic_fetch_or(&logged, 1 << role, __ATOMIC_RELAXED) & (1 << role))) return;
    fprintf(stderr, "[pcore] %s thread: %s\n", names[role], ok ? "big cores" : "affinity refused (default scheduling)");
}

// ---- process
// The log (shared/logpolicy/nxglue_logpolicy.h, one policy for every port, owner 12-03 core-log): stdout / stderr stay
// where they were; a copy of both goes to <data root>/logs/<code>.log when there is no terminal (a desktop or launcher
// start), or to NXGLUE_LOG_FILE. The data root: NXGLUE_DATA_ROOT, else the portable folder or
// $XDG_DATA_HOME/<data_dir_name> (~/.local/share/<data_dir_name>); an "extracted" folder in the working directory and
// no data root = dev mode, no file unless NXGLUE_LOG_FILE asks. A re-exec (fresh address layout) keeps the same tee.
static char g_log_path[1024];

static void log_data_dir(char *dir, size_t size, bool dev) {
    const char *env = getenv("NXGLUE_DATA_ROOT"), *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    struct stat st;
    if (env && *env) { snprintf(dir, size, "%s", env); return; }
    if (dev) { if (!getcwd(dir, size)) snprintf(dir, size, "."); return; }
    // the same rule as front/paths.c (rule 4): the XDG folder when it already exists or is asked for, else the portable
    // folder (the program's folder; next to the AppImage file) when it is writable. Creating the XDG folder here first
    // would make paths.c see "an earlier install" and never go portable.
    char xd[900], pd[900];
    if (xdg && *xdg == '/') snprintf(xd, sizeof xd, "%s/%s", xdg, hh_plat.data_dir_name);
    else snprintf(xd, sizeof xd, "%s/.local/share/%s", home && *home ? home : "/tmp", hh_plat.data_dir_name);
    const char *ox = getenv("NXGLUE_DATA_XDG"), *ai = getenv("APPIMAGE"), *ad = getenv("APPDIR");
    const bool want_xdg = (ox && *ox && strcmp(ox, "0")) || stat(xd, &st) == 0;
    pd[0] = 0;
    if (!want_xdg && syshost_plat_exe_path(pd, sizeof pd)) {
        char *sl = strrchr(pd, '/');
        if (sl) *sl = 0;
        size_t al = ad ? strlen(ad) : 0;
        if (ai && *ai == '/' && al && !strncmp(pd, ad, al) && (pd[al] == '/' || !pd[al])) {
            const char *s2 = strrchr(ai, '/');
            snprintf(pd, sizeof pd, "%.*s/%s", (int)(s2 - ai), ai, hh_plat.data_dir_name);
        }
        for (char *c = pd + 1; *c; c++)
            if (*c == '/') { *c = 0; mkdir(pd, 0755); *c = '/'; }
        mkdir(pd, 0755);
        if (access(pd, W_OK) != 0) pd[0] = 0;
    }
    snprintf(dir, size, "%s", pd[0] ? pd : xd);
}

static void log_policy_start(void) {
    struct stat st;
    const char *env = getenv("NXGLUE_DATA_ROOT"), *p = NULL;
    const bool dev = !(env && *env) && stat("extracted", &st) == 0 && S_ISDIR(st.st_mode);
    const int want = nxglue_log_want(isatty(STDERR_FILENO), dev, &p);
    char dir[900], legacy[1024];
    legacy[0] = 0;
    if (want == NXGLUE_LOG_PATH) snprintf(g_log_path, sizeof g_log_path, "%s", p);
    else if (want == NXGLUE_LOG_DEFAULT) {
        log_data_dir(dir, sizeof dir, dev);
        if (!nxglue_log_default_path(g_log_path, sizeof g_log_path, dir, hh_plat.env_prefix)) g_log_path[0] = 0;
        // deprecated (ends at v0.4.0): the port's old file name <data root>/<log_name> as a link to the standard file
        if (g_log_path[0] && hh_plat_log_named && !strchr(hh_plat.log_name, '/'))
            snprintf(legacy, sizeof legacy, "%s/%s", dir, hh_plat.log_name);
    }
    const bool append = nxglue_log_append();
    if (nxglue_log_start(g_log_path[0] ? g_log_path : NULL, append, legacy[0] ? legacy : NULL) < 0) g_log_path[0] = 0;
    else if (getenv(NXGLUE_LOG_TEE_ENV)) snprintf(g_log_path, sizeof g_log_path, "%s", getenv(NXGLUE_LOG_TEE_ENV));
    atexit(nxglue_log_finish);
}

#if defined(__x86_64__)
#include "cpu_x86.h"
// SYSHOST_PLAT_F_REQUIRE_X86V3: the port's lifted code is built for x86-64-v3 (AVX2, FMA, BMI2): say so instead of crashing
// with an illegal instruction on an older CPU.
static void require_cpu(void) {
    if (!(hh_plat.flags & SYSHOST_PLAT_F_REQUIRE_X86V3)) return;
    if (hh_plat_cpu_x86v3()) return;
    fprintf(stderr, "FATAL: %s needs a CPU with AVX2 (Intel Haswell / 2013 or newer, AMD Excavator / Zen or newer).\n",
            hh_plat.app_name);
    exit(1);
}
#else
static void require_cpu(void) {}
#endif

void hh_plat_os_init(void) {
    // A fixed mmap threshold: glibc's dynamic one rises to the largest freed mmap chunk (FFmpeg's ~3 MB frame
    // buffers), after which those come from the arenas and fragment them; the attract loop's movies grew the host
    // heap ~8 MB per showing with the bytes in use flat. NXGLUE_DEBUG_TEST=malloc_default=1 keeps glibc's default.
#ifdef M_MMAP_THRESHOLD  // (glibc; bionic's allocator has no such knob)
    if (!nxglue_env_bool(hh_plat_env("NXGLUE_DEBUG_TEST:malloc_default"), 0)) mallopt(M_MMAP_THRESHOLD, 256 << 10);
#endif
    if (hh_plat.flags & SYSHOST_PLAT_F_QUIT_HANDLER) hh_plat_quit_handler_install();
    log_policy_start();
    require_cpu();
}

// (inside an AppImage: the binary in its mount, which stays mounted while this process lives - re-exec included)
// Steam's game mode sets SteamDeck=1; the board says Valve (Jupiter: LCD, Galileo: OLED)
bool syshost_plat_is_steam_deck(void) {
    const char *e = getenv("SteamDeck");
    if (e && atoi(e) == 1) return true;
    char v[64] = "";
    FILE *f = fopen("/sys/class/dmi/id/board_vendor", "r");
    if (f) { if (!fgets(v, sizeof v, f)) v[0] = 0; fclose(f); }
    return !strncmp(v, "Valve", 5);
}

bool syshost_plat_exe_path(char *buf, size_t size) { return nxplat_self_exe(buf, size); }

void syshost_plat_exec(char *const argv[]) { nxplat_exec(argv); }  // (argv NULL: ourselves again, /proc/self/cmdline)

// ---- diagnostics
// Exported symbols only (the Makefile links with -rdynamic); frames in the generated code are left to the caller,
// which maps them to guest functions (runtime/dispatch.c). Static runtime functions come out as the nearest guest
// function, so backtrace lines also give the offset in the executable (addr2line -fe <exe> <offset>).
const char *syshost_plat_symbol(uint64_t pc, uint64_t *offset) {
    NxplatDlInfo di;
    if (nxplat_dl_addr((void *)(uintptr_t)pc, &di) != 0 || !di.sym) return NULL;
    if (offset) *offset = pc - (uint64_t)di.sym_addr;
    return di.sym;
}

// Fatal error without a terminal: say so in a message box rather than vanishing (the details are in the log).
uint64_t syshost_plat_private_bytes(void) { return 0; }
uint64_t syshost_plat_guest_bytes(void) { return 0; }
uint64_t syshost_plat_heap_bytes(void) { return 0; }
void syshost_plat_heap_histogram(void) {}
void syshost_plat_heap_check(const char *where) { (void)where; }

const char *hh_plat_log_path(void) { return g_log_path; }
void syshost_plat_fatal_notice(void) { hh_plat_fatal_show(g_log_path, NULL); }  // (no terminal: show_fatal)


void syshost_plat_print_backtrace(void) {
    void *bt[64];
#if defined(__ANDROID__) && __ANDROID_API__ < 33  // (bionic's backtrace() is API 33+; the Android back end is plan A4)
    int n = 0;
    fprintf(stderr, "[backtrace] not available on this Android API level\n");
#else
    int n = backtrace(bt, 64);
#endif
    NxplatDlInfo self;
    nxplat_dl_addr((void *)&g_log_path, &self);  // (a static of this executable: its base)
    for (int i = 0; i < n; i++) {
        uint64_t pc = (uint64_t)(uintptr_t)bt[i], off = 0;
        NxplatDlInfo di;
        if (nxplat_dl_addr(bt[i], &di) != 0) di.module = NULL;
        bool ours = di.base && di.base == self.base;
        const char *s = syshost_plat_symbol(pc, &off);
        if (!s && ours && hh_plat.host_fn_name) s = hh_plat.host_fn_name(pc, &off);
        const char *mod = di.module ? (strrchr(di.module, '/') ? strrchr(di.module, '/') + 1 : di.module) : "?";
        uint64_t moff = pc - (uint64_t)di.base;
        if (s && ours) fprintf(stderr, "  #%-2d %016llx %s+%llx (%s+%llx)\n", i, (unsigned long long)pc, s,
                               (unsigned long long)off, hh_plat.exe_label, (unsigned long long)moff);
        else if (s) fprintf(stderr, "  #%-2d %016llx %s+%llx (%s)\n", i, (unsigned long long)pc, s, (unsigned long long)off, mod);
        else fprintf(stderr, "  #%-2d %016llx %s+%llx\n", i, (unsigned long long)pc, mod, (unsigned long long)moff);
    }
}

static void crash_handler(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = ctx;
    static volatile int depth;
    if (sig == SIGABRT && depth++ > 0) { signal(SIGABRT, SIG_DFL); abort(); }  // (nested: just die)
    uint64_t fa = (uint64_t)(uintptr_t)si->si_addr;
#if defined(__aarch64__)
    uint64_t pc = uc->uc_mcontext.pc, lr = uc->uc_mcontext.regs[30];
#else
    // x86-64 has no link register: report the return address on top of the stack (valid at function entry)
    uint64_t pc = (uint64_t)uc->uc_mcontext.gregs[REG_RIP], sp = (uint64_t)uc->uc_mcontext.gregs[REG_RSP], lr = 0;
    if (sig != SIGSEGV || (fa & ~0xFFFull) != (sp & ~0xFFFull)) lr = *(uint64_t *)(uintptr_t)sp;
#endif
    if (sig == SIGSEGV && soft_fault(fa)) return;  // (soft page write tracking: the write retries on an open page)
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
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
}

// A guest thread that ends gives back its alternate signal stack (1 MB each; the attract loop starts about ten
// short-lived guest threads per showing, which was ~10 MB of host heap per showing, more in RSS with fragmentation).
void syshost_plat_crash_handler_uninstall(void) {
    stack_t old, off = {.ss_flags = SS_DISABLE};
    if (sigaltstack(&off, &old) == 0 && old.ss_sp && !(old.ss_flags & SS_ONSTACK)) free(old.ss_sp);
}

// ---- child processes (its own process group: syshost_plat_proc_kill ends what it starts, e.g. a compiler's own child)
SyshostPlatProc syshost_plat_spawn(const char *const argv[], const char *log_path, bool append_log) {
    NxplatSpawn o = {.log_path = log_path, .append_log = append_log, .new_group = true};
    return (SyshostPlatProc)nxplat_spawn(argv, &o);
}

void syshost_plat_proc_kill(SyshostPlatProc p) {
    nxplat_proc_stop((NxplatProc)p, true);
    nxplat_proc_wait((NxplatProc)p, true, NULL);
}

int syshost_plat_proc_wait(SyshostPlatProc p, bool block) {
    NxplatExit e;
    int r = nxplat_proc_wait((NxplatProc)p, block, &e);
    if (r == 0) return -1;
    if (r < 0) return 255;
    return e.signal ? 255 : e.code;
}

bool syshost_plat_remove_tree(const char *dir) { return nxplat_fs_remove_tree(dir); }

// End the process at once, skipping the library teardown: as on Windows, the GPU driver's threads crashed in exit()
// while the game's threads still submitted work.
void syshost_plat_terminate(void) { nxglue_log_finish(); _exit(0); }
#else
typedef int hh_plat_linux_unused;  // (not Linux: this file is empty)
#endif
