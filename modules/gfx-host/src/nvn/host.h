// gfx-host internal: the host interface as the core calls it (include/gfxhost.h GfxhostHost). Every service the library
// needs from the port or the OS goes through gfxhost__host; it starts filled with standalone defaults (host.c), and
// the port replaces entries through gfxhost_create(). Included last by nvn.h.
#pragma once
#include "nxglue_envbool.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "gfxhost.h"
#include "gfxhost_ilp32.h"  // (GfxhostHostInitEx)

extern GfxhostHost gfxhost__host;

// The core's bodies of the stage-A calls (include/gfxhost.h). The public names are a wrapper built only into
// libgfxhost.a (src/nvn/entry/names.c), so the core's objects can sit next to the B2 API, whose gfxhost_create /
// destroy / reset / proc* differ, in the testing library's bridge. M1b removes the wrapper.
GfxhostInstance *gfxhost__core_create(const GfxhostHost *host, const GfxhostHostInit *init);
void gfxhost__core_destroy(GfxhostInstance *inst);
void gfxhost__core_reset(GfxhostInstance *inst);
void gfxhost__core_guest_map(GfxhostInstance *inst, const GfxhostGuestRegion *region);
void gfxhost__core_guest_resize(GfxhostInstance *inst, uint32_t id, uint64_t committed_len);
void gfxhost__core_guest_unmap(GfxhostInstance *inst, uint32_t id);
// The guest-visible clock (what nvnDeviceGetCurrentTimestampInNanoseconds returns): the host's now_ns unless a
// front end sets one (the C0 bridge: the instance's guest clock, B2 set_guest_clock). Set before any guest call.
void gfxhost__core_set_guest_clock(uint64_t (*fn)(void *ctx), void *ctx);
uint64_t gfxhost__core_guest_now_ns(void);
// Process exit. Stage A (LASRecomp, libgfxhost.a) is the default: each exit handler is handed to
// atexit at the moment the core registers it, as it always was, and the core's threads run detached. An owner (the
// B2 bridge, C2) sets gfxhost__core_owned before the core's first use: then the core keeps its handlers itself and
// its threads stay joinable, and gfxhost__core_shutdown (device.c) stops and joins every core thread and runs the
// handlers, newest first. The core itself never calls atexit.
extern bool gfxhost__core_owned;
// Frames (an owner's hooks; NULL in stage A). recorded: the guest's present, on its thread,
// before the frame is queued. executed: the frame's work submitted, on the thread that ran the present (the render
// thread, or the manual runner), with the draws since the last one.
extern void (*gfxhost__core_on_present_recorded)(uint64_t frame);
extern void (*gfxhost__core_on_frame_executed)(uint64_t frame, uint64_t draws);
extern bool gfxhost__core_manual_render;  // (rqueue.c) an owned core under MANUAL_RENDER: no render thread
// The varying renumbering (device.c, exec.c). -1 (stage A): the core decides at device creation from the
// device-policy row NXGLUE_DEBUG_FEATURE=varying_compact (src/device/policy.c) and the host's setting of that name. 0 / 1: an
// owner's effective value of the row (the C0 bridge: the instance's setting, policy or default), set before the
// device is adopted. varying_counts: the pairs renumbered and the pairs kept as they were (a bail-out) so far.
extern int gfxhost__core_varying_compact;
void gfxhost__core_varying_counts(uint64_t *renumbered, uint64_t *kept);
// (an owner's render thread; NULL in stage A) the render loop fn is handed to a thread the owner
// made and placed (its RENDER role) instead of a pthread_create of the core's own: 0 = it runs fn(NULL) on that
// thread, *th = that thread; else the core starts its own as before. The owner joins its thread; the core's
// gfxhost__rq_join waits until fn has returned.
extern int (*gfxhost__core_render_host)(void *(*fn)(void *), pthread_t *th);
// Owner markers in the command stream (cmdbuf.c, exec.c). Only an owned core keeps the
// registry of live command buffers, so in stage A nothing below finds a buffer and the marker op is never recorded.
// find: 1 = guest is a live NVNcommandBuffer (*recording set). current: the buffer the calling thread is recording
// (begun on this thread and not ended), else 0. marker: payload (len <= GFXHOST__CORE_MARKER_MAX) copied into a
// marker record at guest's current position: 0, -1 not found / not recording, -2 no room without asking the guest
// for memory. draws: draw records recorded into guest so far (the E_LIMIT count of gfxhost_cmd_marker). on_marker:
// called where the executor reaches a marker record (each time the list is executed), with its payload.
#define GFXHOST__CORE_MARKER_MAX 256u
int gfxhost__core_cmdbuf_find(uint64_t guest, int *recording);
uint64_t gfxhost__core_cmdbuf_current(void);
int gfxhost__core_cmdbuf_marker(uint64_t guest, const void *payload, uint32_t len);
uint64_t gfxhost__core_cmdbuf_draws(uint64_t guest);
extern void (*gfxhost__core_on_marker)(const void *payload, uint32_t len);
// Guest waits (stage A never calls or sets these). cancel_waits: every guest wait an owned core
// has open (nvnSyncWait, nvnQueueFinish) returns now as if timed out; later waits block normally. on_guest_wait (an
// owner's hook, NULL in stage A): after each such wait, on the guest thread, with the GfxhostArgs.guest_ctx of the
// call and the ns it took (gfxhost_blocked_ns).
void gfxhost__core_cancel_waits(void);
bool gfxhost__core_in_regions(uint64_t guest_addr);   // (M1b) inside a region the port gave
extern void (*gfxhost__core_on_guest_wait)(void *guest_ctx, uint64_t ns);
void gfxhost__on_exit(void (*fn)(void));
void gfxhost__core_run_exit_handlers(void);
void gfxhost__core_shutdown(void);
GfxhostProc gfxhost__core_proc(GfxhostInstance *inst, const char *nvn_name);
uint32_t gfxhost__core_proc_count(GfxhostInstance *inst);
const char *gfxhost__core_proc_name(GfxhostInstance *inst, uint32_t i);
extern GfxhostInstance *gfxhost__inst;  // (one instance at a time for now)
extern GfxhostGuestRegion gfxhost__heap;  // the GFXHOST_MEM_HEAP region (stage A: the only one the core uses)
extern GfxhostGuestRegion gfxhost__wtrack;  // the write-tracked region outside the heap (track_page 0: none; host.c)
extern bool gfxhost__gpu_discrete;
extern uint64_t gfxhost__gpu_device_local_bytes;  // (the largest DEVICE_LOCAL heap)
extern int gfxhost__gpu_memory_known;
extern bool gfxhost__gpu_integrated;  // (the device is an integrated GPU: set at device creation)
uint64_t gfxhost__sys_mem_bytes(void);  // the host's RAM (0: not known)

// ---- time and threads
static inline uint64_t gfxhost__now_ns(void) { return gfxhost__host.now_ns(gfxhost__host.host_ctx); }
static inline void gfxhost__sleep_until_ns(uint64_t t) { gfxhost__host.sleep_until_ns(gfxhost__host.host_ctx, t); }
static inline void gfxhost__sleep_ms(uint32_t ms) { gfxhost__host.delay_ns(gfxhost__host.host_ctx, (uint64_t)ms * 1000000ull); }  // (was SDL_Delay)
static inline void gfxhost__sleep_rel_ns(uint64_t ns) { gfxhost__host.delay_precise_ns(gfxhost__host.host_ctx, ns); }               // (was SDL_DelayPrecise)
static inline uint64_t gfxhost__thread_cpu_ns(void) { return gfxhost__host.thread_cpu_ns(gfxhost__host.host_ctx); }
static inline int gfxhost__cpu_count(void) { return gfxhost__host.cpu_count(gfxhost__host.host_ctx); }
static inline void gfxhost__thread_hint(uint32_t kind, int32_t arg) { gfxhost__host.thread_hint(gfxhost__host.host_ctx, kind, arg); }
static inline uint64_t gfxhost__current_thread_id(void) { return gfxhost__host.current_thread_id(gfxhost__host.host_ctx); }
static inline bool gfxhost__unwinding(void) { return gfxhost__host.unwinding(gfxhost__host.host_ctx) != 0; }
static inline void gfxhost__add_blocked_ns(uint64_t ns) { gfxhost__host.add_blocked_ns(gfxhost__host.host_ctx, ns); }
static inline uint64_t gfxhost__blocked_ns(void) { return gfxhost__host.blocked_ns(gfxhost__host.host_ctx); }

// ---- guest memory
static inline uint64_t gfxhost__heap_size(void) { return gfxhost__host.heap_size(gfxhost__host.host_ctx); }
// (the core still works in guest addresses inside the heap region: converted to region + offset here)
#define GFXHOST__HOFF(a) ((a) - gfxhost__heap.guest_base)
// The guest address span: from the lowest guest_base to the highest end of the regions the port mapped (the heap
// and, for the LAS Recomp lineage ports, the whole guest window as a second region). With no region at all every address
// counts as guest memory, so a port that maps none keeps working.
extern uint64_t gfxhost__guest_lo, gfxhost__guest_hi;
extern bool gfxhost__guest_ilp32;  // GFXHOST_INIT_GUEST_ILP32: pointers in guest memory are 32 bits wide
static inline bool gfxhost__in_guest(uint64_t a) {
    return gfxhost__guest_hi == 0 || (a >= gfxhost__guest_lo && a < gfxhost__guest_hi);
}
// A pointer the game stored in guest memory (a struct field, or element i of an array such as NVNtexture *const *):
// 8 bytes, or 4 for an ILP32 guest. The guest address is the host address (identity mapping).
static inline uint64_t gfxhost__guest_ptr(const void *field) {
    return gfxhost__guest_ilp32 ? *(const uint32_t *)field : *(const uint64_t *)field;
}
static inline uint64_t gfxhost__guest_ptr_at(const void *array, uint32_t i) {
    return gfxhost__guest_ilp32 ? ((const uint32_t *)array)[i] : ((const uint64_t *)array)[i];
}
static inline void gfxhost__commit(uint64_t a, uint64_t n) { gfxhost__host.commit(gfxhost__host.host_ctx, gfxhost__heap.id, GFXHOST__HOFF(a), n); }
static inline bool gfxhost__reset_guest(uint64_t lo, uint64_t hi) {
    return gfxhost__host.reset_guest(gfxhost__host.host_ctx, gfxhost__heap.id, GFXHOST__HOFF(lo), hi - lo) != 0;
}
static inline int gfxhost__written_pages(uint64_t a, uint64_t n, uint64_t *pages, int max, uint64_t *page) {
    return gfxhost__host.written_pages(gfxhost__host.host_ctx, gfxhost__heap.id, GFXHOST__HOFF(a), n, pages, max, page);
}
// The same query on another region the port flags GFXHOST_MEM_WRITES_TRACKED (gfxhost__wtrack): by its own id and base
static inline int gfxhost__written_pages_in(const GfxhostGuestRegion *r, uint64_t a, uint64_t n, uint64_t *pages, int max, uint64_t *page) {
    return gfxhost__host.written_pages(gfxhost__host.host_ctx, r->id, a - r->guest_base, n, pages, max, page);
}
static inline void gfxhost__soft_write_tracking(uint64_t lo, uint64_t hi) {
    gfxhost__host.soft_write_tracking(gfxhost__host.host_ctx, gfxhost__heap.id, GFXHOST__HOFF(lo), hi - lo);
}
static inline void gfxhost__write_tracking_off(const char *why) { gfxhost__host.write_tracking_off(gfxhost__host.host_ctx, gfxhost__heap.id, why); }
static inline void gfxhost__os_write_begin(uint64_t a, uint64_t n) { gfxhost__host.os_write_begin(gfxhost__host.host_ctx, gfxhost__heap.id, GFXHOST__HOFF(a), n); }
static inline void gfxhost__os_write_end(void) { gfxhost__host.os_write_end(gfxhost__host.host_ctx, gfxhost__heap.id); }
// Guest code from inside the NVN call c (the command memory callback). To the guest this is a nested AAPCS64 call on
// the same thread, so the port may reuse the register file that c->x / c->v view (it loads args into x0.., and the
// callee may clobber every caller-saved register). The library keeps its own arguments: the view's x0-x8 and v0-v7
// are saved here and put back after, so the proc reads A(i) / AF(i) as before the call (CONTRACTS §1.9, r20).
// Paid only when a callback fires.
static inline uint64_t gfxhost__call_guest(GfxhostArgs *c, uint64_t addr, const uint64_t *args, uint32_t n) {
    uint64_t x[9];
    uint8_t v[8 * 16];
    memcpy(x, c->x, sizeof x);
    if (c->v) memcpy(v, c->v, sizeof v);
    uint64_t r = gfxhost__host.call_guest(gfxhost__host.host_ctx, c->guest_ctx, addr, args, n);
    memcpy(c->x, x, sizeof x);
    if (c->v) memcpy(c->v, v, sizeof v);
    return r;
}

// ---- process, settings, hooks
static inline void gfxhost__terminate(void) { gfxhost__host.terminate(gfxhost__host.host_ctx); }
// The GFXHOST_OPT_* values: the [video] settings list's (settings_video.c) once the port fetched the lists or GFXHOST_<X>
// is set (render scale, upscaler, anti-aliasing), else the port's (CONTRACTS §1.20)
int gfxhost__sv_option(uint32_t opt, int32_t *v);
// device facts known (device.c): the resolution's default becomes Match display on a discrete GPU while nothing stored it
void gfxhost__sv_device_facts(bool discrete);
// generic AO (settings_video.c): pass_rules.c binds the ao rows (returns the stored value to start them with, -1 none);
// device.c names a Mali / Adreno device (no AO as a quality preset member there, owner 12-01)
int32_t gfxhost__sv_ao_bind(void (*set)(int on), int (*get)(void));
void gfxhost__sv_ao_device(bool mobile);

// Upscaler row value gsr1 (Snapdragon GSR 1 in FSR 1's place; settings.tsv, CONTRACTS 1.20 additive): library-internal, the
// public GFXHOST_UPSCALE_* list (gfxhost_entry.h) is unchanged, so no HOST_ABI step
#define GFXHOST_UPSCALE_GSR1 3

static inline int32_t gfxhost__option(uint32_t id) {
    int32_t v;
    if (gfxhost__sv_option(id, &v)) return v;
    return gfxhost__host.option(gfxhost__host.host_ctx, id);
}
static inline const char *gfxhost__getenv(const char *k) { return gfxhost__host.setting(gfxhost__host.host_ctx, k); }
// Library defaults of settings every port used to carry (owner 11-27, portdrift-defaults): an unset value reads as these.
#define GFXHOST_DEFAULT_MEM_CAP_MB 6144L        // NXGLUE_DEBUG_TUNE=mem_cap_mb (0 = no cap, set explicitly)
#define GFXHOST_DEFAULT_SCALE_DRS_TARGETS 1     // GFXHOST_SCALE_DRS_TARGETS
// software: a CPU Vulkan device (lavapipe), whose heap usage is the whole hosts RAM use, not the processs GPU
// memory: no default cap there (an explicit value still applies).
static inline long gfxhost__mem_cap_mb(int software) {  // no libc parse in a header: leading decimal digits, like the other settings ints
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:mem_cap_mb");
    if (!e || !*e) return software ? 0 : GFXHOST_DEFAULT_MEM_CAP_MB;
    long v = 0; int neg = (*e == '-'); if (neg || *e == '+') e++;
    while (*e >= '0' && *e <= '9') v = v * 10 + (*e++ - '0');
    return neg ? -v : v;
}
// A boolean setting: 0/1/on/off/true/false/yes/no, empty or unset = def (shared/envbool; never test presence).
static inline int gfxhost__env_on(const char *k, int def) { return nxglue_env_bool(gfxhost__getenv(k), def); }
static inline const char *gfxhost__build_id(void) { return gfxhost__host.build_id(gfxhost__host.host_ctx); }
static inline const char *gfxhost__romfs_dir(void) { return gfxhost__host.romfs_dir(gfxhost__host.host_ctx); }
void gfxhost__fatal(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
size_t gfxhost__lz4_decompress(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen);

// The guest heap's place: the port's heap region
#undef HEAP_BASE
#define HEAP_BASE (gfxhost__heap.guest_base)
#undef HEAP_MAX
#define HEAP_MAX (gfxhost__heap.reserved_len)

// The core's diagnostic lines: one write per line to stderr (unbuffered there, so a formatted line is one fwrite, not
// many small writes). The function is LAS Recomp's rt_log (MIT, LICENSE.LASRecomp), now the library's own.
static inline void __attribute__((format(printf, 1, 2))) gfxhost__stderr_line(const char *fmt, ...) {
    char b[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof b) { fwrite(b, 1, (size_t)n, stderr); return; }
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);  // (longer: as before)
    va_end(ap);
}
#undef LOG
#define LOG(...) gfxhost__stderr_line(__VA_ARGS__)

// Data cache maintenance by address range (aarch64 Linux: clean, or clean + invalidate, to the point of coherency;
// elsewhere nothing): guest memory the GPU reads through a non-coherent mapping. From LAS Recomp's plat_cache_op.
static inline void gfxhost__cache_op(uint64_t addr, uint64_t size, bool invalidate) {
#if defined(__aarch64__) && defined(__linux__)
    static uint64_t line;
    if (!size) return;
    if (!line) { uint64_t ctr; __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr)); line = 4ull << ((ctr >> 16) & 0xF); }
    if (invalidate) __asm__ volatile("dsb sy" ::: "memory");
    for (uint64_t a = addr & ~(line - 1); a < addr + size; a += line) {
        if (invalidate) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
        else __asm__ volatile("dc cvac, %0" ::"r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)addr; (void)size; (void)invalidate;
#endif
}

#undef FATAL
#define FATAL(...) gfxhost__fatal(__VA_ARGS__)
#undef ENV
#define ENV(name) ({ static const char *env_v_; static int env_i_; if (!env_i_) { env_v_ = gfxhost__getenv(name); env_i_ = 1; } env_v_; })

// NVN entry points: NVN(name) { ... } defines gfxhost__p_<name>, collected into the name table at build time
// (tools/gen_tables.sh: no linker sections, no --whole-archive). Arguments through the AAPCS64 view (gfxhost.h).
#define GFXHOST__V(c, i) ((uint8_t *)(c)->v + 16 * (i))
// In-place reboot: GFXHOST_ON_RESET(fn) { ... } runs from gfxhost_reset() (was LAS Recomp's RT_ON_RESET section)
#define GFXHOST_ON_RESET(fn) void gfxhost__reset_##fn(void); void gfxhost__reset_##fn(void)
