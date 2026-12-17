// gfx-host: the instance's half of the C0 core bridge (src/bridge/bridge.h). Testing
// builds only: the release library has no core, and this file compiles to nothing there (make nm-check checks the
// release archive for core symbols). M1b deletes it.
//
// The core is a process singleton: attached once, at the first gfxhost_proc that finds an entry point,
// on that instance's VkDevice, and never torn down; its threads are not the library's threads (gfxhost_threads
// doesn't list them) until C2 makes them joinable. When that instance is destroyed, its VkDevice and VkInstance
// stay with the core (waited idle, not destroyed): gfxhost_test_live reports them as bridge_vk. Another instance in
// the same process gets no entry point (GFXHOST_E_UNSUPPORTED). The core reads its knobs through the snapshot the
// instance had when it was attached, by the knob's GFXHOST_ name (the core asks for no other name).
// SPDX-License-Identifier: MIT
#include "api.h"

#ifdef GFXHOST_TESTING
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bridge/bridge.h"

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_attached;
static uint64_t g_serial;            // the instance the core was attached to
static GfxhostInstance *g_owner;     // that instance while it lives (the core's log goes to it), else NULL
static int g_held;                   // its VkDevice and VkInstance are the core's now (that instance destroyed)
// the knobs, copied at attach (plain malloc: the core's state, not the instance's host allocations)
static char **g_keys, **g_vals;
static uint32_t g_nset;
static uint64_t g_last_guest_ns;     // the guest clock's last value, held once the instance is gone

static void b_log(void *ctx, int level, const char *msg) {
    (void)ctx;
    char line[2048];
    snprintf(line, sizeof line, "%s", msg);
    size_t n = strlen(line);
    while (n && line[n - 1] == '\n') line[--n] = 0;
    // the core's info lines are stage-A diagnostics: DEBUG here (D12). (Only what the core sends through its host
    // table arrives here; its LOG lines still go straight to stderr, src/nvn/host.h gfxhost__stderr_line.)
    uint32_t lv = level <= 0 ? GFXHOST_LOG_ERROR : level == 1 ? GFXHOST_LOG_WARN : GFXHOST_LOG_DEBUG;
    pthread_mutex_lock(&g_mu);
    if (g_owner) gfxhost__log(g_owner, lv, "[core] %s", line);
    else if (lv <= GFXHOST_LOG_WARN) fprintf(stderr, "gfx-host [core] %s\n", line);
    pthread_mutex_unlock(&g_mu);
}

static const char *b_setting(void *ctx, const char *key) {
    (void)ctx;
    for (uint32_t i = 0; i < g_nset; i++)
        if (!strcmp(g_keys[i], key)) return g_vals[i];
    return NULL;
}

static void copy_settings(GfxhostInstance *inst) {
    g_keys = calloc(inst->setting_count + 1, sizeof *g_keys);
    g_vals = calloc(inst->setting_count + 1, sizeof *g_vals);
    if (!g_keys || !g_vals) return;
    for (uint32_t i = 0; i < inst->setting_count; i++) {
        char *k = strdup(inst->settings[i].key), *v = strdup(inst->settings[i].value);
        if (!k || !v) { free(k), free(v); continue; }
        g_keys[g_nset] = k, g_vals[g_nset++] = v;
    }
}

// (held for the whole attach, so a second P thread's gfxhost_proc waits until the core is ready)
static pthread_mutex_t g_attach_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t b_guest_now(void *ctx) {   // (the guest clock is lock-free and outlives no instance: see detach)
    (void)ctx;
    pthread_mutex_lock(&g_mu);
    GfxhostInstance *o = g_owner;
    uint64_t t = o ? gfxhost__guest_now_ns(o) : g_last_guest_ns;
    if (o) g_last_guest_ns = t;
    pthread_mutex_unlock(&g_mu);
    return t;
}

// frames (D16): the core's present hooks, for the instance it is attached to (none once that one is destroyed)
static void b_recorded(void *ctx, uint64_t frame) {
    (void)ctx, (void)frame;
    pthread_mutex_lock(&g_mu);
    GfxhostInstance *o = g_owner;
    pthread_mutex_unlock(&g_mu);
    if (o) gfxhost__frame_recorded(o);   // (destroy stops the core before it clears g_owner: o outlives the call)
}
static void b_executed(void *ctx, uint64_t frame, uint64_t draws) {
    (void)ctx, (void)frame;
    pthread_mutex_lock(&g_mu);
    GfxhostInstance *o = g_owner;
    pthread_mutex_unlock(&g_mu);
    if (o) gfxhost__frame_executed(o, draws);
}

static void b_image(void *ctx, uint64_t frame, VkImage image, VkFormat format, uint32_t w, uint32_t h) {
    (void)ctx, (void)frame;
    pthread_mutex_lock(&g_mu);
    GfxhostInstance *o = g_owner;
    pthread_mutex_unlock(&g_mu);
    if (o) gfxhost__present_frame(o, image, (uint32_t)format, w, h);
}

static void b_scale(void *ctx, uint32_t gw, uint32_t gh, float *sx, float *sy) {
    (void)ctx;
    pthread_mutex_lock(&g_mu);
    GfxhostInstance *o = g_owner;
    pthread_mutex_unlock(&g_mu);
    if (o) gfxhost__render_scale_of(o, gw, gh, sx, sy);
}

static void b_marker(void *ctx, const void *p, uint32_t len) {
    (void)ctx;
    pthread_mutex_lock(&g_mu);
    GfxhostInstance *o = g_owner;
    pthread_mutex_unlock(&g_mu);
    if (o) gfxhost__marker_exec(o, p, len);
}

// guest waits and device loss (C4, D28). With no instance (destroyed: the core is stopped then) a submission is
// refused as lost, so nothing waits for it.
static VkResult b_submit2(void *ctx, const VkSubmitInfo2 *si, VkFence fence) {
    (void)ctx;
    pthread_mutex_lock(&g_mu);
    GfxhostInstance *o = g_owner;
    pthread_mutex_unlock(&g_mu);
    return o ? gfxhost__queue_submit2(o, si, fence) : VK_ERROR_DEVICE_LOST;
}
static void b_lost(void *ctx, const char *why) {
    (void)ctx;
    pthread_mutex_lock(&g_mu);
    GfxhostInstance *o = g_owner;
    pthread_mutex_unlock(&g_mu);
    if (o) gfxhost__device_lost(o, why);
}
static void b_guest_wait(void *ctx, void *guest_ctx, uint64_t ns) {
    (void)ctx;
    pthread_mutex_lock(&g_mu);
    GfxhostInstance *o = g_owner;
    pthread_mutex_unlock(&g_mu);
    if (o) gfxhost__guest_blocked_add(o, guest_ctx, ns);
}
static uint64_t b_call_guest(void *ctx, void *guest_ctx, uint64_t addr, const uint64_t *args, uint32_t n) {
    (void)ctx;
    pthread_mutex_lock(&g_mu);
    GfxhostInstance *o = g_owner;
    pthread_mutex_unlock(&g_mu);
    // (a guest thread inside an NVN call: the instance outlives it, destroy waits for the game's threads)
    return o && o->host.call_guest ? o->host.call_guest(o->host.host_ctx, guest_ctx, addr, args, n) : 0;
}
void gfxhost__bridge_cancel_waits(void) { gfxhost__bridge_core_cancel_waits(); }

static int b_render_host(void *ctx, void *(*fn)(void *), pthread_t *th) {
    (void)ctx;
    pthread_mutex_lock(&g_mu);
    GfxhostInstance *o = g_owner;
    pthread_mutex_unlock(&g_mu);
    return o ? gfxhost__render_host(o, fn, th) : -1;
}

uint32_t gfxhost__bridge_run_frames(GfxhostInstance *inst, uint32_t n) {
    if (!inst->core_attached || !n) return 0;
    return gfxhost__bridge_core_run_frames(n);
}

GfxhostResult gfxhost__bridge_need(GfxhostInstance *inst, const char *call) {
    pthread_mutex_lock(&g_attach_mu);
    pthread_mutex_lock(&g_mu);
    if (g_attached) {
        int mine = g_serial == inst->serial;
        pthread_mutex_unlock(&g_mu);
        pthread_mutex_unlock(&g_attach_mu);
        return mine ? GFXHOST_OK : gfxhost__fail(GFXHOST_E_UNSUPPORTED, call,
            "the NVN core is attached to an earlier instance of this process (C0 bridge: one per process until C2)");
    }
    copy_settings(inst);
    g_attached = 1, g_serial = inst->serial, g_owner = inst;
    pthread_mutex_unlock(&g_mu);
    GfxhostBridgeHost h = {.log = b_log, .setting = b_setting, .guest_now_ns = b_guest_now,
                           .present_recorded = b_recorded, .frame_executed = b_executed, .frame_image = b_image,
                           .render_scale = b_scale, .marker = b_marker, .render_host = b_render_host,
                           .queue_submit2 = b_submit2, .device_lost = b_lost, .guest_wait = b_guest_wait,
                           .call_guest = b_call_guest,
                           .manual_render = (inst->test_flags & GFXHOST_TEST_MANUAL_RENDER) != 0,
                           .pcache = inst->pcache};
    const char *vc = gfxhost__setting_lookup(inst, "NXGLUE_DEBUG_FEATURE:varying_compact", NULL);
    h.varying_compact = vc && atoi(vc) != 0;
    h.guest_ilp32 = (inst->flags & GFXHOST_CFG_GUEST_ILP32) != 0;
    for (uint32_t i = 0; i < inst->region_count; i++) {   // the heap: the first GFXHOST_MEM_HEAP region, identity-mapped
        const GfxhostGuestRegion *r = &inst->regions[i];
        if (r->kind != GFXHOST_MEM_HEAP) continue;
        if ((uint64_t)(uintptr_t)r->host_base != r->guest_base) {
            gfxhost__log(inst, GFXHOST_LOG_WARN, "%s: heap region %u is not identity-mapped (guest %#llx, host %p): "
                         "the stage-A core gets no guest heap", call, r->id, (unsigned long long)r->guest_base, r->host_base);
            break;
        }
        h.heap_id = r->id, h.heap_base = r->guest_base, h.heap_len = r->reserved_len;
        break;
    }
    gfxhost__log(inst, GFXHOST_LOG_DEBUG, "%s: attaching the stage-A core (C0 bridge) to %s", call, inst->dev.name);
    gfxhost__bridge_attach(&h, inst->vki, &inst->vk, inst->ts_bits);
    inst->core_attached = 1;
    pthread_mutex_unlock(&g_attach_mu);
    return GFXHOST_OK;
}

// ---- the usage manifest's nvn rows (CONTRACTS §3): every entry point gfxhost_proc hands out is a
// counting thunk in front of the core's function, one per table index (the table is under 1024 entries)
#define GFXHOST__BT_MAX 1024u
static GfxhostProc g_real[GFXHOST__BT_MAX];
static _Atomic uint64_t g_calls[GFXHOST__BT_MAX];
// After loss (CONTRACTS §1.9 GfxhostProc row, D28) an NVN call is a no-op that returns NVN's success value, so the
// game reaches the port's destroy: x0 = 1 for the calls whose result is a success flag (the Initialize calls and
// the other NVNboolean ones the core answers true), else x0 = 0 and v0 = 0 (an already-signaled result,
// no error, a zero query). (The core's table has no entry-point lookup: the port resolves names with gfxhost_proc.)
enum { BT_LOST_ZERO, BT_LOST_TRUE };
static uint8_t g_lost_ans[GFXHOST__BT_MAX];
static atomic_int g_core_lost;
void gfxhost__bridge_lost(void) { atomic_store(&g_core_lost, 1); }
static uint8_t lost_answer(const char *n) {
    static const char *const yes[] = { "nvnProgramSetShaders", "nvnMemoryPoolMapVirtual", "nvnQueueWaitSync",
                                       "nvnProgramSetSubroutineLinkage", "nvnDeviceRegisterFastClear" };
    size_t l = strlen(n), s = strlen("Initialize");
    if (l > s && !strcmp(n + l - s, "Initialize")) return BT_LOST_TRUE;
    for (size_t k = 0; k < sizeof yes / sizeof yes[0]; k++)
        if (!strncmp(n, yes[k], strlen(yes[k]))) return BT_LOST_TRUE;
    return BT_LOST_ZERO;
}
static void bt_call(uint32_t i, GfxhostArgs *a) {
    atomic_fetch_add_explicit(&g_calls[i], 1, memory_order_relaxed);
    if (atomic_load_explicit(&g_core_lost, memory_order_acquire)) {
        a->x[0] = g_lost_ans[i] == BT_LOST_TRUE ? 1 : 0;
        if (a->v) memset(a->v, 0, 16);
        return;
    }
    g_real[i](a);
}
#define BT1(h) static void bt_##h(GfxhostArgs *a) { bt_call(0x##h, a); }
#define BT16(h) BT1(h##0) BT1(h##1) BT1(h##2) BT1(h##3) BT1(h##4) BT1(h##5) BT1(h##6) BT1(h##7) \
                BT1(h##8) BT1(h##9) BT1(h##a) BT1(h##b) BT1(h##c) BT1(h##d) BT1(h##e) BT1(h##f)
#define BT256(h) BT16(h##0) BT16(h##1) BT16(h##2) BT16(h##3) BT16(h##4) BT16(h##5) BT16(h##6) BT16(h##7) \
                 BT16(h##8) BT16(h##9) BT16(h##a) BT16(h##b) BT16(h##c) BT16(h##d) BT16(h##e) BT16(h##f)
BT256(0) BT256(1) BT256(2) BT256(3)
#define TE1(h) bt_##h,
#define TE16(h) TE1(h##0) TE1(h##1) TE1(h##2) TE1(h##3) TE1(h##4) TE1(h##5) TE1(h##6) TE1(h##7) \
                TE1(h##8) TE1(h##9) TE1(h##a) TE1(h##b) TE1(h##c) TE1(h##d) TE1(h##e) TE1(h##f)
#define TE256(h) TE16(h##0) TE16(h##1) TE16(h##2) TE16(h##3) TE16(h##4) TE16(h##5) TE16(h##6) TE16(h##7) \
                 TE16(h##8) TE16(h##9) TE16(h##a) TE16(h##b) TE16(h##c) TE16(h##d) TE16(h##e) TE16(h##f)
static const GfxhostProc g_thunks[GFXHOST__BT_MAX] = { TE256(0) TE256(1) TE256(2) TE256(3) };

static int32_t proc_index(const char *name) {   // the table is sorted by name
    uint32_t lo = 0, hi = gfxhost__bridge_proc_count();
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(name, gfxhost__bridge_proc_name(mid));
        if (!c) return (int32_t)mid;
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return -1;
}

GfxhostProc gfxhost__bridge_lookup(const char *nvn_name) {
    GfxhostBridgeProc p = gfxhost__bridge_proc(nvn_name);
    GfxhostProc out;
    memcpy(&out, &p, sizeof out);
    int32_t i = out ? proc_index(nvn_name) : -1;
    if (i < 0 || (uint32_t)i >= GFXHOST__BT_MAX) return out;   // (uncounted: past the thunks)
    g_lost_ans[i] = lost_answer(nvn_name);
    g_real[i] = out;   // (the same value every time: a race between two lookups writes it twice)
    return g_thunks[i];
}

// after loss (Q4, D31). The owner's core is already in its lost mode (lost.c), so its counting thunk is a no-op;
// any other instance gets a plain no-op with the entry point's answer (its pointer never reaches the core).
static void bt_lost_zero(GfxhostArgs *a) { a->x[0] = 0; if (a->v) memset(a->v, 0, 16); }
static void bt_lost_true(GfxhostArgs *a) { a->x[0] = 1; if (a->v) memset(a->v, 0, 16); }
GfxhostProc gfxhost__bridge_lookup_lost(GfxhostInstance *inst, const char *nvn_name) {
    GfxhostBridgeProc p = gfxhost__bridge_proc(nvn_name);
    if (!p) return NULL;
    int32_t i = proc_index(nvn_name);
    if (inst->core_attached && atomic_load(&g_core_lost) && i >= 0 && (uint32_t)i < GFXHOST__BT_MAX) {
        GfxhostProc real;
        memcpy(&real, &p, sizeof real);
        g_lost_ans[i] = lost_answer(nvn_name);
        g_real[i] = real;
        return g_thunks[i];
    }
    return lost_answer(nvn_name) == BT_LOST_TRUE ? bt_lost_true : bt_lost_zero;
}

int gfxhost__bridge_usage(GfxhostInstance *inst, uint32_t i, uint64_t *calls, const char **name, const char **subsystem) {
    pthread_mutex_lock(&g_mu);
    int mine = g_attached && g_serial == inst->serial;
    pthread_mutex_unlock(&g_mu);
    if (!mine || i >= gfxhost__bridge_proc_count() || i >= GFXHOST__BT_MAX) return 0;
    *calls = atomic_load_explicit(&g_calls[i], memory_order_relaxed);
    *name = gfxhost__bridge_proc_name(i);
    *subsystem = gfxhost__bridge_proc_subsystem(i);
    return 1;
}
int gfxhost__bridge_varying_counts(GfxhostInstance *inst, uint64_t *renumbered, uint64_t *kept) {
    pthread_mutex_lock(&g_mu);
    int mine = g_attached && g_serial == inst->serial;
    pthread_mutex_unlock(&g_mu);
    *renumbered = *kept = 0;
    if (!mine) return 0;
    gfxhost__bridge_core_varying_counts(renumbered, kept);
    return 1;
}
uint32_t gfxhost__bridge_count(void) { return gfxhost__bridge_proc_count(); }
const char *gfxhost__bridge_name(uint32_t i) { return gfxhost__bridge_proc_name(i); }

// (destroy, right after the library's own threads are joined: no core thread runs past this; D15)
void gfxhost__bridge_stop(GfxhostInstance *inst) {
    if (!inst->core_attached) return;
    gfxhost__log(inst, GFXHOST_LOG_DEBUG, "gfxhost_destroy: stopping the stage-A core (its threads joined)");
    gfxhost__bridge_shutdown();   // (while its log still reaches this instance)
}

void gfxhost__bridge_release(GfxhostInstance *inst) {
    if (!inst->core_attached) return;
    pthread_mutex_lock(&g_mu);
    g_owner = NULL, g_held = 1;
    pthread_mutex_unlock(&g_mu);
    if (inst->vk.dev) vkDeviceWaitIdle(inst->vk.dev);
    gfxhost__log(inst, GFXHOST_LOG_DEBUG, "gfxhost_destroy: the VkDevice and VkInstance stay with the C0 bridge's core");
    inst->vk.dev = VK_NULL_HANDLE;
    inst->vki = VK_NULL_HANDLE;
}

// markers (D27): only the instance the core is attached to has the guest's command buffers
int gfxhost__mk_find(GfxhostInstance *inst, uint64_t cb, int *recording) {
    return inst->core_attached && gfxhost__bridge_cmdbuf_find(cb, recording);
}
uint64_t gfxhost__mk_current(GfxhostInstance *inst) { return inst->core_attached ? gfxhost__bridge_cmdbuf_current() : 0; }
int gfxhost__mk_record(GfxhostInstance *inst, uint64_t cb, const void *p, uint32_t len) {
    return inst->core_attached ? gfxhost__bridge_cmdbuf_marker(cb, p, len) : -1;
}
uint64_t gfxhost__mk_draws(GfxhostInstance *inst, uint64_t cb) {
    return inst->core_attached ? gfxhost__bridge_cmdbuf_draws(cb) : 0;
}

uint64_t gfxhost__bridge_held_vk(void) {
    pthread_mutex_lock(&g_mu);
    uint64_t h = (uint64_t)g_held;
    pthread_mutex_unlock(&g_mu);
    return h;
}
#else
// a release library has no core until M1b: no command buffer is known, as in B2
int gfxhost__mk_find(GfxhostInstance *inst, uint64_t cb, int *recording) { (void)inst, (void)cb, (void)recording; return 0; }
uint64_t gfxhost__mk_current(GfxhostInstance *inst) { (void)inst; return 0; }
int gfxhost__mk_record(GfxhostInstance *inst, uint64_t cb, const void *p, uint32_t len) {
    (void)inst, (void)cb, (void)p, (void)len;
    return -1;
}
uint64_t gfxhost__mk_draws(GfxhostInstance *inst, uint64_t cb) { (void)inst, (void)cb; return 0; }
#endif
