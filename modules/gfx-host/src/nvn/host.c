// gfx-host internal: the host table and its standalone defaults (no port: real time, no settings, no write tracking).
// Settings come only from the port (GfxhostHost.setting, filled from its snapshot): the core reads no environment
//.
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "host.h"
#include "../capture/capture.h"

static uint64_t d_now_ns(void *hc) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static void d_sleep_until_ns(void *hc, uint64_t t) {
    struct timespec ts = {(time_t)(t / 1000000000ull), (long)(t % 1000000000ull)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
}
static void d_delay_ns(void *hc, uint64_t ns) { d_sleep_until_ns(hc, d_now_ns(hc) + ns); }
static uint64_t d_thread_cpu_ns(void *hc) {
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static int d_cpu_count(void *hc) { long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int)n : 0; }
static void d_thread_hint(void *hc, uint32_t kind, int32_t arg) { (void)kind, (void)arg; }
static uint64_t d_current_thread_id(void *hc) { return (uint64_t)pthread_self(); }
static int d_unwinding(void *hc) { return 0; }
static __thread uint64_t d_blocked;
static void d_add_blocked_ns(void *hc, uint64_t ns) { d_blocked += ns; }
static uint64_t d_blocked_ns(void *hc) { return d_blocked; }
static uint64_t d_heap_size(void *hc) { return 0; }
static void d_commit(void *hc, uint32_t r, uint64_t o, uint64_t n) { (void)r, (void)o, (void)n; }
static int d_reset_guest(void *hc, uint32_t r, uint64_t o, uint64_t n) { (void)r, (void)o, (void)n; return 0; }
static int d_written_pages(void *hc, uint32_t r, uint64_t o, uint64_t n, uint64_t *p, int max, uint64_t *page) {
    (void)r, (void)o, (void)n, (void)p, (void)max, (void)page;
    return -1;  // no write tracking
}
static void d_soft_write_tracking(void *hc, uint32_t r, uint64_t o, uint64_t n) { (void)r, (void)o, (void)n; }
static void d_write_tracking_off(void *hc, uint32_t r, const char *why) { (void)r, (void)why; }
static void d_os_write_begin(void *hc, uint32_t r, uint64_t o, uint64_t n) { (void)r, (void)o, (void)n; }
static void d_os_write_end(void *hc, uint32_t r) { (void)r; }
static uint64_t d_call_guest(void *hc, void *gc, uint64_t addr, const uint64_t *a, uint32_t n) {
    (void)hc, (void)gc, (void)a, (void)n;
    gfxhost__fatal("no host: guest call to %#llx\n", (unsigned long long)addr);
}
// The status exit() was given, for the default terminate: the core's exit handlers end the process through it
// (vulkan/device.c quick_exit_handler), so without this every exit(n) ended with status 0. glibc only (on_exit, see
// gfxhost__on_exit); elsewhere, and when terminate is called outside exit(), it stays 0.
static volatile int exit_status;
static void d_terminate(void *hc) { _Exit(exit_status); }
static int32_t d_option(void *hc, uint32_t id) { (void)id; return 0; }
static const char *d_setting(void *hc, const char *k) { (void)k; return NULL; }  // (no port: every knob unset)
static const char *d_build_id(void *hc) { return "gfx-host"; }
static const char *d_romfs_dir(void *hc) { return NULL; }
static void d_log(void *hc, int level, const char *msg) { (void)level; fputs(msg, stderr); }
static void d_fatal(void *hc, const char *msg) { fputs(msg, stderr); abort(); }
static void d_device_created(void *hc, const GfxhostDeviceInfo *info) { (void)info; }
static void d_frame_end(void *hc, uint64_t frame) { (void)frame; }
static int d_debug_frame_request(void *hc) { return 0; }
static void d_hang_hooks(void *hc, bool (*check)(uint64_t, char *, size_t), void (*state)(const char *)) { (void)check, (void)state; }

GfxhostHost gfxhost__host = {
    .size = sizeof(GfxhostHost),
    .now_ns = d_now_ns, .sleep_until_ns = d_sleep_until_ns, .delay_ns = d_delay_ns, .delay_precise_ns = d_delay_ns, .thread_cpu_ns = d_thread_cpu_ns,
    .cpu_count = d_cpu_count, .thread_hint = d_thread_hint, .current_thread_id = d_current_thread_id,
    .unwinding = d_unwinding, .add_blocked_ns = d_add_blocked_ns, .blocked_ns = d_blocked_ns,
    .heap_size = d_heap_size, .commit = d_commit, .reset_guest = d_reset_guest, .written_pages = d_written_pages,
    .soft_write_tracking = d_soft_write_tracking, .write_tracking_off = d_write_tracking_off,
    .os_write_begin = d_os_write_begin, .os_write_end = d_os_write_end, .call_guest = d_call_guest,
    .terminate = d_terminate, .option = d_option, .setting = d_setting, .build_id = d_build_id, .romfs_dir = d_romfs_dir,
    .log = d_log, .fatal = d_fatal, .device_created = d_device_created, .frame_end = d_frame_end,
    .debug_frame_request = d_debug_frame_request, .hang_hooks = d_hang_hooks,
};

// Guest regions (include/gfxhost.h): kept as the port gave them; the core uses the heap region only (stage A)
#define GFXHOST__MAX_REGIONS 32
GfxhostGuestRegion gfxhost__heap = {.size = sizeof(GfxhostGuestRegion)};  // (no heap until the port gives one)
// The write-tracked region outside the heap (the first non-heap region the port flags GFXHOST_MEM_WRITES_TRACKED with a
// track page; the core port: the whole guest window). track_page 0: none. Texture checks outside the heap
// (GFXHOST_TRACK_OUTSIDE) ask the port about it by its own id and base (host.h gfxhost__written_pages_in).
GfxhostGuestRegion gfxhost__wtrack;
static GfxhostGuestRegion regions[GFXHOST__MAX_REGIONS];
static uint32_t n_regions;
bool gfxhost__gpu_integrated;
bool gfxhost__gpu_discrete;
uint64_t gfxhost__gpu_device_local_bytes;
int gfxhost__gpu_memory_known;   // (set last, release: gfxhost_device_memory)

// The host's RAM in bytes (Linux /proc/meminfo MemTotal; 0 where not known): memtrace's growth stop, the render-scale
// budget on integrated GPUs
uint64_t gfxhost__sys_mem_bytes(void) {
    FILE *f = fopen("/proc/meminfo", "r");
    unsigned long long kb = 0;
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f)) if (sscanf(line, "MemTotal: %llu kB", &kb) == 1) break;
        fclose(f);
    }
    return (uint64_t)kb * 1024;
}

static void region_log(const char *what, const GfxhostGuestRegion *r) {
    char b[256];
    snprintf(b, sizeof b, "[gfxhost] guest region %u (kind %u) %s: %#llx + %#llx, track page %u%s\n", r->id, r->kind, what,
             (unsigned long long)r->guest_base, (unsigned long long)r->reserved_len, r->track_page,
             r->kind == GFXHOST_MEM_HEAP ? ""
             : (r->flags & GFXHOST_MEM_WRITES_TRACKED) && r->track_page ? " - write-tracked (GFXHOST_TRACK_OUTSIDE)" : " - not used yet");
    gfxhost__host.log(gfxhost__host.host_ctx, 2, b);
}

uint64_t gfxhost__guest_lo, gfxhost__guest_hi;  // (host.h gfxhost__in_guest)
bool gfxhost__guest_ilp32;
static void guest_span(void) {
    uint64_t lo = UINT64_MAX, hi = 0;
    for (uint32_t i = 0; i < n_regions; i++) {
        if (regions[i].guest_base < lo) lo = regions[i].guest_base;
        if (regions[i].guest_base + regions[i].reserved_len > hi) hi = regions[i].guest_base + regions[i].reserved_len;
    }
    gfxhost__guest_lo = hi ? lo : 0;
    gfxhost__guest_hi = hi;
    gfxhost__wtrack = (GfxhostGuestRegion){0};
    for (uint32_t i = 0; i < n_regions; i++)
        if (regions[i].kind != GFXHOST_MEM_HEAP && (regions[i].flags & GFXHOST_MEM_WRITES_TRACKED) && regions[i].track_page) {
            gfxhost__wtrack = regions[i];
            break;
        }
}

static void guest_map(const GfxhostGuestRegion *in) {

    GfxhostGuestRegion r = {.size = sizeof r};
    memcpy(&r, in, in->size < sizeof r ? in->size : sizeof r);
    r.size = sizeof r;
    for (uint32_t i = 0; i < n_regions; i++)
        if (regions[i].id == r.id) { regions[i] = r; goto placed; }
    if (n_regions == GFXHOST__MAX_REGIONS) gfxhost__fatal("[gfxhost] more than %d guest regions\n", GFXHOST__MAX_REGIONS);
    regions[n_regions++] = r;
placed:
    if (r.kind == GFXHOST_MEM_HEAP) gfxhost__heap = r;
    guest_span();
    if (r.kind != GFXHOST_MEM_HEAP) region_log("mapped", &r);
}

void gfxhost__core_guest_resize(GfxhostInstance *inst, uint32_t id, uint64_t committed_len) {
    (void)inst;
    for (uint32_t i = 0; i < n_regions; i++)
        if (regions[i].id == id) {
            regions[i].committed_len = committed_len;
            if (regions[i].kind == GFXHOST_MEM_HEAP) gfxhost__heap.committed_len = committed_len;
        }
}

void gfxhost__core_guest_unmap(GfxhostInstance *inst, uint32_t id) {
    (void)inst;
    for (uint32_t i = 0; i < n_regions; i++)
        if (regions[i].id == id) {
            if (regions[i].kind == GFXHOST_MEM_HEAP && gfxhost__heap.id == id) gfxhost__fatal("[gfxhost] the guest heap was unmapped\n");
            regions[i] = regions[--n_regions];
            guest_span();
            return;
        }
}

static void set_host_init(const GfxhostHostInit *i) {
    if (i->size < offsetof(GfxhostHostInit, regions) + sizeof(void *)) return;
    for (uint32_t k = 0; k < i->region_count; k++) guest_map(&i->regions[k]);
    if (i->size >= offsetof(GfxhostHostInitEx, flags) + sizeof(uint32_t))  // (include/gfxhost_next.h)
        gfxhost__guest_ilp32 = (((const GfxhostHostInitEx *)i)->flags & GFXHOST_INIT_GUEST_ILP32) != 0;
}
void gfxhost__core_guest_map(GfxhostInstance *inst, const GfxhostGuestRegion *r) { (void)inst; guest_map(r); }

// Per-field copy: entries the port leaves NULL keep their defaults; fields past the port's size count as NULL.
#define GFXHOST__HOST_FNS(X) X(g2h) X(now_ns) X(sleep_until_ns) X(delay_ns) X(delay_precise_ns) X(thread_cpu_ns) \
    X(cpu_count) X(thread_hint) X(current_thread_id) X(unwinding) X(add_blocked_ns) X(blocked_ns) X(heap_size) \
    X(commit) X(reset_guest) X(written_pages) X(soft_write_tracking) X(write_tracking_off) X(os_write_begin) \
    X(os_write_end) X(call_guest) X(terminate) X(option) X(setting) X(build_id) X(romfs_dir) X(log) X(fatal) \
    X(device_created) X(frame_end) X(debug_frame_request) X(hang_hooks) X(reserved_create_surface) X(window_size)
#define GFXHOST__SZ(f) + sizeof(((GfxhostHost *)0)->f)
_Static_assert(offsetof(GfxhostHost, g2h) GFXHOST__HOST_FNS(GFXHOST__SZ) == sizeof(GfxhostHost), "GFXHOST__HOST_FNS must list every GfxhostHost entry");
#define GFXHOST__HAS(h, f) ((h)->size >= offsetof(GfxhostHost, f) + sizeof((h)->f))
static void set_host(const GfxhostHost *h) {
    if (GFXHOST__HAS(h, host_ctx)) gfxhost__host.host_ctx = h->host_ctx;
#define GFXHOST__CP(f) if (GFXHOST__HAS(h, f) && h->f) gfxhost__host.f = h->f;
    GFXHOST__HOST_FNS(GFXHOST__CP)
#undef GFXHOST__CP
}

// ---- the guest-visible clock
static uint64_t (*g_guest_clock)(void *ctx);
static void *g_guest_clock_ctx;
void gfxhost__core_set_guest_clock(uint64_t (*fn)(void *ctx), void *ctx) { g_guest_clock = fn, g_guest_clock_ctx = ctx; }
uint64_t gfxhost__core_guest_now_ns(void) { return g_guest_clock ? g_guest_clock(g_guest_clock_ctx) : gfxhost__now_ns(); }

// ---- process exit (host.h)
bool gfxhost__core_owned;
void (*gfxhost__core_on_present_recorded)(uint64_t frame);
void (*gfxhost__core_on_frame_executed)(uint64_t frame, uint64_t draws);
void (*gfxhost__core_on_marker)(const void *payload, uint32_t len);
void (*gfxhost__core_on_guest_wait)(void *guest_ctx, uint64_t ns);
#define GFXHOST__MAX_EXIT 8
static void (*exit_fns[GFXHOST__MAX_EXIT])(void);
static int n_exit;
static pthread_mutex_t exit_mu = PTHREAD_MUTEX_INITIALIZER;
#ifdef __GLIBC__
static void on_exit_status(int status, void *fn) { exit_status = status; ((void (*)(void))fn)(); }
#endif
void gfxhost__on_exit(void (*fn)(void)) {
    if (!gfxhost__core_owned) {  // (stage A: as before; on glibc on_exit - the same list as atexit - also gives the status)
#ifdef __GLIBC__
        on_exit(on_exit_status, (void *)fn);
#else
        atexit(fn);
#endif
        return;
    }
    pthread_mutex_lock(&exit_mu);
    int full = n_exit == GFXHOST__MAX_EXIT;
    if (!full) exit_fns[n_exit++] = fn;
    pthread_mutex_unlock(&exit_mu);
    if (full) gfxhost__fatal("[gfxhost] more than %d core exit handlers\n", GFXHOST__MAX_EXIT);
}
void gfxhost__core_run_exit_handlers(void) {  // (newest first, as atexit runs them; each once)
    for (;;) {
        pthread_mutex_lock(&exit_mu);
        void (*fn)(void) = n_exit ? exit_fns[--n_exit] : NULL;
        pthread_mutex_unlock(&exit_mu);
        if (!fn) return;
        fn();
    }
}

// ---- instance, entry points, resets
struct GfxhostInstance { uint32_t magic; };
static GfxhostInstance the_instance;
GfxhostInstance *gfxhost__inst;

typedef struct { const char *name; GfxhostProc fn; } GfxhostProcEntry;
extern const GfxhostProcEntry gfxhost__procs[];      // (build/<arch>/gen/tables.c, sorted by name)
extern const uint32_t gfxhost__n_procs;
extern void (*const gfxhost__resets[])(void);
extern const uint32_t gfxhost__n_resets;

GfxhostInstance *gfxhost__core_create(const GfxhostHost *host, const GfxhostHostInit *init) {
    if (gfxhost__inst) return NULL;  // (one at a time for now)
    if (host) set_host(host);
    if (init) set_host_init(init);
    the_instance.magic = 0x4e564b31;  // "NVK1"
    return gfxhost__inst = &the_instance;
}
void gfxhost__core_destroy(GfxhostInstance *inst) { if (inst && inst == gfxhost__inst) gfxhost__inst = NULL; }
void gfxhost__core_reset(GfxhostInstance *inst) {
    (void)inst;
    for (uint32_t i = 0; i < gfxhost__n_resets; i++) gfxhost__resets[i]();
}
GfxhostProc gfxhost__core_proc(GfxhostInstance *inst, const char *name) {
    (void)inst;
    uint32_t lo = 0, hi = gfxhost__n_procs;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(name, gfxhost__procs[mid].name);
        if (!c) return gfxhost__cap_wrap(mid, gfxhost__procs[mid].fn);  // (capture off: fn itself; src/capture/)
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}
uint32_t gfxhost__core_proc_count(GfxhostInstance *inst) { (void)inst; return gfxhost__n_procs; }
const char *gfxhost__core_proc_name(GfxhostInstance *inst, uint32_t i) { (void)inst; return i < gfxhost__n_procs ? gfxhost__procs[i].name : NULL; }

void gfxhost__fatal(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    gfxhost__host.fatal(gfxhost__host.host_ctx, buf);
    abort();  // (a host fatal must not return)
}

// LZ4 block decompression (from LASRecomp runtime/loader.c, MIT, unchanged).
size_t gfxhost__lz4_decompress(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen) {
    const uint8_t *s = src, *se = src + srclen;
    uint8_t *d = dst, *de = dst + dstlen;
    while (s < se) {
        uint8_t tok = *s++;
        size_t lit = tok >> 4;
        if (lit == 15) { uint8_t b; do { b = *s++; lit += b; } while (b == 255); }
        if (d + lit > de || s + lit > se) break;
        memcpy(d, s, lit);
        d += lit; s += lit;
        if (s >= se) break;
        size_t off = s[0] | (s[1] << 8);
        s += 2;
        size_t ml = tok & 15;
        if (ml == 15) { uint8_t b; do { b = *s++; ml += b; } while (b == 255); }
        ml += 4;
        uint8_t *m = d - off;
        if (m < dst || d + ml > de) break;
        while (ml--) *d++ = *m++;
    }
    return d - dst;
}

// (item 8) whether a guest address is inside one of the regions the port gave (debug walks)
bool gfxhost__core_in_regions(uint64_t a) {
    for (uint32_t i = 0; i < n_regions; i++)
        if (a >= regions[i].guest_base && a - regions[i].guest_base < regions[i].reserved_len) return true;
    return false;
}
