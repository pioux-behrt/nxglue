// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/objects.c (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// NVN objects, builders, and state objects (everything except command recording).
#include <stddef.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "nvn.h"
#include "devinfo.h"
#include "rqueue.h"
#include "shader_prep.h"
#include "guest_mem_log.h"
#include "regions.h"
#include "xfb.h"

static uint64_t next_debug_id = 1;
// A texture or view in a depth / stencil mode other than depth (NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL; its value, 1,
// is UNVERIFIED: the first non-zero one is logged): set once, never cleared. vulkan/exec.c looks at the bound
// textures' modes (stencil_slots) only after it is set, so games that never use the mode pay nothing per draw.
bool nvn_stencil_mode_seen;
static void stencil_mode_note(uint32_t mode, const char *where) {
    if (!mode || __atomic_load_n(&nvn_stencil_mode_seen, __ATOMIC_RELAXED)) return;
    __atomic_store_n(&nvn_stencil_mode_seen, true, __ATOMIC_RELAXED);
    LOG("[nvn] depth / stencil mode %u first set (%s): bound textures in it read their stencil aspect\n", mode, where);
}

// NXGLUE_DEBUG_LOG=log_flags=1: the first object of each kind with a given flags value (texture: with each format and target)
// is logged once, "[flags] <kind> ...", with the caller: a census of the flag bits a game uses.
static void flags_census(const char *kind, uint32_t flags, uint32_t fmt, uint32_t target, const char *more, uint64_t lr) {
    static int on = -1;
    if (on < 0) on = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_flags") && atoi(gfxhost__getenv("NXGLUE_DEBUG_LOG:log_flags")) != 0;
    if (!on) return;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static uint64_t seen[4096];
    static int n;
    uint64_t k = ((uint64_t)(uint8_t)kind[0] << 56) ^ ((uint64_t)flags << 16) ^ ((uint64_t)fmt << 4) ^ target;
    pthread_mutex_lock(&mu);
    int i = 0;
    while (i < n && seen[i] != k) i++;
    bool fresh = i == n && n < 4096;
    if (fresh) seen[n++] = k;
    pthread_mutex_unlock(&mu);
    if (fresh) LOG("[flags] %s flags %#x fmt %#x target %u %s lr %llx\n", kind, flags, fmt, target, more, (unsigned long long)lr);
}

// ================================================================== device
// NVNdeviceInfo -> value
// The API version a game checks at device creation: major == 53, minor >= the version of the NVN headers it was
// built with. 207 is what LASRecomp's game asks for; a later SDK's game asks for more (one game, NVN 8.2:
// 312). GFXHOST_API_MINOR (a port: its own name, or a default through GfxhostHost.setting) raises it.
// NVN 55 (SDK 16) games check major == 55 instead (one game: 55.15). GFXHOST_API_MAJOR=55 reports
// it, and with it NVN 55's NVNdeviceInfo numbering: SDK 16 added names inside the list, so from 21 on the same number
// asks for something else.
void gfxhost__apiver_resolve(const char *emaj, const char *emin, uint32_t *api_major, uint32_t *api_minor, char *src, size_t srclen);
static uint32_t g_api_major, g_api_minor;
static char g_api_src[160];
static pthread_once_t g_api_once = PTHREAD_ONCE_INIT;
static void api_resolve_once(void) {
    gfxhost__apiver_resolve(ENV("GFXHOST_API_MAJOR"), ENV("GFXHOST_API_MINOR"), &g_api_major, &g_api_minor, g_api_src, sizeof g_api_src);
}
static uint32_t api_minor(void) { pthread_once(&g_api_once, api_resolve_once); return g_api_minor; }
// The rest is the X1's measured table (devinfo.h). [0x36], the ZCull save-area alignment, is one a game is known
// to need: its pool allocator rounds the save area for nvnCommandBufferSaveZCullData up to it and never returned
// with 0 (seen at a first transparent-depth pass), although the ZCull size we report is 0 and the save is a no-op.
static uint32_t api_major(void) { pthread_once(&g_api_once, api_resolve_once); return g_api_major; }
// GFXHOST_DEVINFO="<index>:<value>[,...]" (a port default through GfxhostHost.setting, or the user) replaces table
// entries the game's own NVN version answers differently: the GLSLC GPU-code versions a driver takes are the linked
// NVN's, not the hardware's (one game, NVN 6.4: shader code 1.15, the measured table says at most 1.14).
static bool devinfo_override(uint32_t which, uint32_t *v) {
    const char *e = ENV("GFXHOST_DEVINFO");
    for (const char *p = e; p && *p;) {
        char *q;
        unsigned long i = strtoul(p, &q, 0);
        if (*q != ':') break;
        unsigned long val = strtoul(q + 1, &q, 0);
        if (i == which) { *v = (uint32_t)val; return true; }
        p = *q == ',' ? q + 1 : q + strlen(q);
    }
    return false;
}
static uint32_t device_integer(uint32_t which) {
    uint32_t v;
    if (devinfo_override(which, &v)) return v;
    if (which == 0) return api_major();
    if (which == 1) return api_minor();
    // NVN 55 (SDK 16.2): the values the SDK 16.2 driver answers (its nvnDeviceGetInteger jump table over 0..0x62), as
    // read out by SuperMarioWonderRecomp (BelmanteGu, MIT; runtime/src/nvn/nvn_device.cpp kDeviceInfo)
    static const uint32_t v55[] = {
        0x37, 0xf, 0xe, 0x10000, 0x100, 0x8, 0x10, 0x4, 0x10, 0x20,
        0x10, 0x4, 0x4, 0x4, 0x10, 0x20, 0x20, 0x100, 0x100, 0x4,
        0x8, 0x200, 0x100, 0x2, 0x1000, 0x1000, 0x20000, 0x10, 0x600, 0x400,
        0x40, 0x600, 0xffff, 0xffff, 0xffff, 0x8, 0x100000, 0x1000, 0x10, 0x1000,
        0x1, 0x1, 0x1, 0x40000, 0xf, 0x0, 0x1, 0x1, 0x10, 0x5,
        0x1, 0x8, 0x8, 0x4, 0x20, 0x800, 0x0, 0x80, 0x0, 0x1,
        0x4, 0x0, 0x0, 0x0, 0x0, 0x0, 0x1, 0x1, 0x1, 0x1,
        0x5, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x10, 0x400, 0x20,
        0x1000, 0x10000, 0x10000, 0x100, 0x4000, 0x40000, 0x1000, 0x1, 0x4, 0x2,
        0x0, 0x1000, 0x4000, 0x1000, 0x80, 0x20, 0xffff, 0x1, 0x0,
    };
    if (api_major() == 55) return which < sizeof v55 / sizeof *v55 ? v55[which] : 0;
    return which >= GFXHOST_DEVINFO_X1_FIRST && which < GFXHOST_DEVINFO_X1_END ? nvn_devinfo_x1[which] : 0;
}

uint32_t gfxhost__game_present_interval;   // the present interval the game last asked for (entry/names.c reads it; defined here so the B2 testing archive, which has no stage-A names, links)

NVN(nvnDeviceBuilderSetDefaults) { G(uint32_t, A(0), 0) = 0; }
NVN(nvnDeviceBuilderSetFlags) { G(uint32_t, A(0), 0) = (uint32_t)A(1); }
NVN(nvnDeviceBuilderGetFlags) { RET(G(uint32_t, A(0), 0)); }
NVN(nvnDeviceInitialize) {
    static bool once;
    if (!once) {
        once = true;
        rq_hang_watch_start();  // (before anything of the renderer can hang: rqueue.c)
        backend_init();
        extern void shader_prep_boot(const char *romfs);
        shader_prep_boot(gfxhost__romfs_dir());  // (NXGLUE_DEBUG_TEST=shader_prep=1, tests: what the start screen's setup does)
    }
    LOG("[nvn] device initialized\n");
    LOG("[nvn] API version %u.%u: %s\n", api_major(), api_minor(), g_api_src);
    flags_census("device", G(uint32_t, A(1), 0), 0, 0, "", c->lr);
    { extern int nvn_tex_compare_mode(void); (void)nvn_tex_compare_mode(); }  // (logs the mode once)
    RET(1);
}
NVN(nvnDeviceFinalize) { (void)c; }
NVN(nvnDeviceSetDebugLabel) { (void)c; }
NVN(nvnDeviceGetInteger) { *(int32_t *)AP(2) = (int32_t)device_integer((uint32_t)A(1)); }
NVN(nvnDeviceGetCurrentTimestampInNanoseconds) {
    RET(gfxhost__core_guest_now_ns());  // (the guest clock: the host's unless a front end set one)
}
NVN(nvnDeviceGetTimestampInNanoseconds) {  // counter.timestamp: Switch GPU ticks (614.4 MHz, as the counters are written)
    RET((uint64_t)((unsigned __int128)G(uint64_t, A(1), 8) * 625 / 384));
}
NVN(nvnDeviceSetIntermediateShaderCache) { (void)c; }
NVN(nvnDeviceGetTextureHandle) { RET((A(1) & 0xFFFFF) | ((A(2) & 0xFFF) << 20)); }  // a32: pww
NVN(nvnDeviceGetTexelFetchHandle) { RET(A(1) & 0xFFFFF); }  // a32: pw
NVN(nvnDeviceGetImageHandle) { RET(A(1) & 0xFFFFF); }  // a32: pw
NVN(nvnDeviceGetSeparateTextureHandle) { RET(A(1) & 0xFFFFF); }  // a32: pw
NVN(nvnDeviceGetSeparateSamplerHandle) { RET((A(1) & 0xFFF) << 20); }  // a32: pw
NVN(nvnDeviceInstallDebugCallback) { (void)c; }
// (NVN 20 entry points one game resolves: debug checkpoints and the global debug callback have nothing behind them
// here, as the device's own debug callback)
NVN(nvnInstallGlobalDebugCallback) { RET(1); }
NVN(nvnDeviceSetAutomaticCheckpointsByDebugGroup) { (void)c; }
NVN(nvnDeviceSetAutomaticCheckpointsEnable) { (void)c; }
NVN(nvnDeviceSetAutomaticCheckpointsMask) { (void)c; }
NVN(nvnDeviceSetAutomaticCheckpointsSamplingInterval) { (void)c; }
NVN(nvnDeviceGenerateDebugDomainId) { RET(1); }
static uint32_t window_origin, depth_mode;
GFXHOST_ON_RESET(nvn_device_reset) { window_origin = depth_mode = 0; }  // (the next boot sets its own)
NVN(nvnDeviceSetWindowOriginMode) { window_origin = (uint32_t)A(1); LOG("[nvn] window origin mode %u\n", window_origin); }
uint32_t nvn_window_origin(void) { return window_origin; }
uint32_t nvn_depth_mode(void) { return depth_mode; }
NVN(nvnDeviceGetWindowOriginMode) { RET(window_origin); }
NVN(nvnDeviceSetDepthMode) { depth_mode = (uint32_t)A(1); LOG("[nvn] depth mode %u\n", depth_mode); }
NVN(nvnDeviceGetDepthMode) { RET(depth_mode); }
NVN(nvnDeviceRegisterFastClearColor) { RET(1); }
NVN(nvnDeviceRegisterFastClearColori) { RET(1); }
NVN(nvnDeviceRegisterFastClearColorui) { RET(1); }
NVN(nvnDeviceRegisterFastClearDepth) { RET(1); }
NVN(nvnDeviceApplyDeferredFinalizes) { (void)c; }
NVN(nvnDeviceFinalizeCommandHandle) { (void)c; }
NVN(nvnDeviceIsExternalDebuggerAttached) { RET(0); }
NVN(nvnDeviceWalkDebugDatabase) { (void)c; }

// ================================================================== queue
// QueueBuilder layout: device@0 flags@8 cmd@0xC compute@0x10 control@0x14 mem@0x18 memsize@0x20
//                      flush@0x28 priority@0x2C
NVN(nvnQueueBuilderSetDevice) { G(uint64_t, A(0), 0) = A(1); }  // a32: pp
NVN(nvnQueueBuilderSetDefaults) {
    memset(AP(0), 0, 0x30);
    G(uint32_t, A(0), 0x0C) = 0x10000;
    G(uint32_t, A(0), 0x10) = 0x40000;
    G(uint32_t, A(0), 0x14) = 0x4000;
    G(uint32_t, A(0), 0x28) = 0x8000;
    G(uint32_t, A(0), 0x2C) = 1;
}
NVN(nvnQueueBuilderSetFlags) { G(uint32_t, A(0), 8) = (uint32_t)A(1); }
NVN(nvnQueueBuilderSetCommandMemorySize) { G(uint32_t, A(0), 0x0C) = (uint32_t)A(1); }
NVN(nvnQueueBuilderSetComputeMemorySize) { G(uint32_t, A(0), 0x10) = (uint32_t)A(1); }
NVN(nvnQueueBuilderSetControlMemorySize) { G(uint32_t, A(0), 0x14) = (uint32_t)A(1); }
NVN(nvnQueueBuilderSetQueueMemory) { G(uint64_t, A(0), 0x18) = A(1); G(uint64_t, A(0), 0x20) = A(2); }  // a32: ppw
NVN(nvnQueueBuilderSetCommandFlushThreshold) { G(uint32_t, A(0), 0x28) = (uint32_t)A(1); }
NVN(nvnQueueBuilderSetQueuePriority) { G(uint32_t, A(0), 0x2C) = (uint32_t)A(1); }
NVN(nvnQueueBuilderGetDevice) { RET(G(uint64_t, A(0), 0)); }
NVN(nvnQueueBuilderGetFlags) { RET(G(uint32_t, A(0), 8)); }
NVN(nvnQueueBuilderGetCommandMemorySize) { *(int32_t *)AP(1) = G(int32_t, A(0), 0x0C); RET(1); }
NVN(nvnQueueBuilderGetComputeMemorySize) { *(int32_t *)AP(1) = G(int32_t, A(0), 0x10); RET(1); }
NVN(nvnQueueBuilderGetControlMemorySize) { *(int32_t *)AP(1) = G(int32_t, A(0), 0x14); RET(1); }
NVN(nvnQueueBuilderGetCommandFlushThreshold) { *(int32_t *)AP(1) = G(int32_t, A(0), 0x28); RET(1); }
NVN(nvnQueueBuilderGetQueuePriority) { RET(G(uint32_t, A(0), 0x2C)); }
NVN(nvnQueueBuilderGetMemorySize) { RET(0x10000); }  // required queue memory
NVN(nvnQueueBuilderGetQueueMemorySize) { RET(G(uint64_t, A(0), 0x20)); }
NVN(nvnQueueBuilderGetMemory) { RET(G(uint64_t, A(0), 0x18)); }

NVN(nvnQueueInitialize) { flags_census("queue", G(uint32_t, A(1), 8), 0, 0, "", c->lr); RET(1); }
NVN(nvnQueueFinalize) { (void)c; }
NVN(nvnQueueSetDebugLabel) { (void)c; }
NVN(nvnQueueGetError) { RET(0); }
NVN(nvnQueueGetTotalCommandMemoryUsed) { RET(0); }
NVN(nvnQueueGetTotalControlMemoryUsed) { RET(0); }
NVN(nvnQueueGetTotalComputeMemoryUsed) { RET(0); }
NVN(nvnQueueResetMemoryUsageCounts) { (void)c; }

// (debug, measurement only) NXGLUE_DEBUG_TRACE=call_trace=<frame>[:<count>]: from the game's <frame>th QueuePresentTexture on,
// for <count> frames (default 4), log the queue calls in order (SubmitCommands, FenceSync, Flush, Finish, WaitSync,
// PresentTexture, SyncWait) with the caller lr, the render-queue item numbers, and each SyncWait split into
// translation (rq_wait_item) and GPU (renderer_wait_seq). Times in ms from a whole second.
static _Atomic uint64_t ct_frame;  // the game's presents so far
static int ct_on = -1;
static uint64_t ct_lo, ct_hi, ct_t0;
static bool ctr(void) {
    if (ct_on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TRACE:call_trace");
        char *p = NULL;
        ct_on = e != NULL;
        if (e) { ct_lo = strtoull(e, &p, 10); ct_hi = ct_lo + (p && *p == ':' ? strtoull(p + 1, NULL, 10) : 4); }
    }
    if (!ct_on) return false;
    uint64_t f = atomic_load(&ct_frame);
    return f >= ct_lo && f < ct_hi;
}
static double ctt(uint64_t n) { if (!ct_t0) ct_t0 = n / 1000000000ull * 1000000000ull; return (n - ct_t0) / 1e6; }
#define CTLOG(fmt, ...) LOG("[call] f%llu %.3f " fmt "\n", (unsigned long long)atomic_load(&ct_frame), ctt(gfxhost__now_ns()), __VA_ARGS__)
bool nvn_ct_on(void) { return ctr(); }  // (cmdbuf.c: the call trace)
double nvn_ct_t(void) { return ctt(gfxhost__now_ns()); }
unsigned long long nvn_ct_frame(void) { return (unsigned long long)atomic_load(&ct_frame); }
NVN(nvnQueueSubmitCommands) {
    int n = (int)A(1);
    const uint64_t *handles = AP(2);
    bool rq = rq_on();
    uint64_t t0 = gfxhost__now_ns();
    for (int i = 0; i < n; i++) {
        if (rq) rq_submit(handles[i]);  // the render thread translates it (rqueue.c)
        else backend_execute(handles[i]);
    }
    if (n > 0) renderer_fence_group();  // (overlap: the SyncWaits after this are a new wait group)
    g_submit_ns += gfxhost__now_ns() - t0;
    if (ctr()) CTLOG("SubmitCommands n=%d h0=%llx item=%llu lr=%llx", n, (unsigned long long)(n > 0 ? handles[0] : 0), (unsigned long long)(rq ? rq_fence_seq() : 0), (unsigned long long)c->lr);
}
__thread uint64_t g_submit_ns, g_gpu_wait_ns;
NVN(nvnQueueFlush) { if (ctr()) CTLOG("Flush lr=%llx", (unsigned long long)c->lr); }

// Guest waits of an owned core (stage A takes the paths below them, unchanged): both waits can
// be cancelled (gfxhost__core_cancel_waits), nvnSyncWait honours its timeout, and the time each took goes to the
// owner with the call's guest_ctx (gfxhost_blocked_ns). The GPU half waits in 2 ms slices so a cancel is seen.
uint64_t vk_completed_seq(void);
bool vk_seq_done(uint64_t seq);
int gfxhost__vk_seq_wait_for(uint64_t seq, uint64_t timeout_ns);
static bool owned_gpu_wait(uint64_t seq) {  // true: waited (it wasn't done); stopped: gfxhost__gw_stopped()
    if (!seq || vk_seq_done(seq)) return false;
    while (!gfxhost__vk_seq_wait_for(seq, 2000000))
        if (gfxhost__gw_stop()) break;
    return true;
}
static void owned_waited(void *guest_ctx, uint64_t t0) {
    if (gfxhost__core_on_guest_wait) gfxhost__core_on_guest_wait(guest_ctx, gfxhost__now_ns() - t0);
}
enum { GFXHOST_SYNC_ALREADY_SIGNALED, GFXHOST_SYNC_CONDITION_SATISFIED, GFXHOST_SYNC_TIMEOUT_EXPIRED };  // the nvnSyncWait result values the guest sees (0 / 1 / 2)
static uint32_t owned_sync_wait(void *guest_ctx, uint64_t seq, uint64_t timeout_ns) {
    uint64_t t0 = gfxhost__now_ns();
    uint32_t res = GFXHOST_SYNC_ALREADY_SIGNALED;
    gfxhost__gw_open(timeout_ns);
    if (seq && rq_on()) {
        if (!gfxhost__rq_item_done(seq)) res = GFXHOST_SYNC_CONDITION_SATISFIED;
        seq = rq_wait_item(seq);  // translated and submitted (or given up)
    }
    if (!gfxhost__gw_stopped()) {
        uint64_t issued = renderer_issued_seq();
        if (seq > issued) seq = issued;  // (not queued yet: everything queued so far, as renderer_wait_seq does)
        if (owned_gpu_wait(seq)) res = GFXHOST_SYNC_CONDITION_SATISFIED;
    }
    bool stopped = gfxhost__gw_stopped();
    gfxhost__gw_close();
    if (stopped) res = GFXHOST_SYNC_TIMEOUT_EXPIRED;
    else renderer_wait_seq(seq);  // (done: its bookkeeping, the GPU's writes made visible)
    owned_waited(guest_ctx, t0);
    return res;
}
static void owned_finish(void *guest_ctx) {
    uint64_t t0 = gfxhost__now_ns();
    gfxhost__gw_open(UINT64_MAX);
    if (rq_on()) rq_drain();
    if (!gfxhost__gw_stopped()) owned_gpu_wait(renderer_issued_seq());
    bool stopped = gfxhost__gw_stopped();
    gfxhost__gw_close();
    if (!stopped) renderer_sync();
    owned_waited(guest_ctx, t0);
}

NVN(nvnQueueFinish) {
    if (ctr()) CTLOG("Finish lr=%llx", (unsigned long long)c->lr);
    if (gfxhost__core_owned) { owned_finish(c->guest_ctx); return; }
    (void)c;
    if (rq_on()) rq_drain();
    uint64_t t0 = gfxhost__now_ns();
    rq_watch("QueueFinish: the GPU", 0);
    renderer_sync();
    rq_watch(NULL, 0);
    g_gpu_wait_ns += gfxhost__now_ns() - t0;
}

static NvnSync *sync_of(uint64_t guest) {
    NvnSync *s = HOST(NvnSync, guest);
    if (!s) { s = calloc(1, sizeof *s); SET_HOST(guest, s); }
    return s;
}
// A fence's seq: the render thread's item number when it's on (rqueue.c), else the backend's submission number.
NVN(nvnQueueFenceSync) {  // a32: www
    NvnSync *s = sync_of(A(1)); s->signaled = 1; s->seq = rq_on() ? rq_fence_seq() : renderer_fence_seq();
    if (ctr()) CTLOG("FenceSync sync=%llx item=%llu cond=%llx lr=%llx", (unsigned long long)A(1), (unsigned long long)s->seq,
                     (unsigned long long)A(2), (unsigned long long)c->lr);
}
void nvn_sync_set_seq(uint64_t guest, uint64_t seq) {
    // (the render thread: the list's number was set when it was queued; the game may have placed this sync again in
    // a later list since, and that number must stay)
    if (rq_current_item()) return;
    NvnSync *s = sync_of(guest);
    s->signaled = 1;
    s->seq = seq;
}
NVN(nvnQueueWaitSync) {  // a32: ww
    if (ctr()) CTLOG("WaitSync sync=%llx lr=%llx", (unsigned long long)A(1), (unsigned long long)c->lr); RET(1); }

// ================================================================== sync / event
NVN(nvnSyncInitialize) { SET_HOST(A(0), calloc(1, sizeof(NvnSync))); RET(1); }
NVN(nvnSyncFinalize) { free(HOST(NvnSync, A(0))); SET_HOST(A(0), 0); }
NVN(nvnSyncSetDebugLabel) { (void)c; }
NVN(nvnSyncWait) {  // a32: pD; result: GFXHOST_SYNC_ALREADY_SIGNALED
    if (gfxhost__core_owned) { RET(owned_sync_wait(c->guest_ctx, sync_of(A(0))->seq, AD(1))); return; }
    static int flush = -1;
    static uint64_t n;
    if (flush < 0) flush = gfxhost__env_on("NXGLUE_DEBUG_TEST:sync_flush", 0);
    if (gfxhost__env_on("NXGLUE_DEBUG_LOG:log_sync", 0) && n++ % 60 == 0) LOG("[nvn] SyncWait #%llu (lr %llx)\n", (unsigned long long)n, (unsigned long long)c->lr);
    static int whole = -1;  // NXGLUE_DEBUG_FEATURE=sync_all=1: old behaviour, wait for all submitted work
    if (whole < 0) whole = gfxhost__env_on("NXGLUE_DEBUG_FEATURE:sync_all", 0);
    uint64_t t0 = 0;
    if (flush) { if (rq_on()) rq_flush(); else { t0 = gfxhost__now_ns(); renderer_flush(); } }
    else if (whole) {
        uint64_t d0 = gfxhost__now_ns(), fq = sync_of(A(0))->seq, eq = rq_on() ? rq_fence_seq() : 0;
        if (rq_on()) rq_drain();
        t0 = gfxhost__now_ns(); rq_watch("SyncWait (all): the GPU", 0); renderer_sync();
        if (ctr()) CTLOG("SyncWait(all) sync=%llx item=%llu queued=%llu lr=%llx drain %.3f ms gpu %.3f ms", (unsigned long long)A(0),
                         (unsigned long long)fq, (unsigned long long)eq, (unsigned long long)c->lr, (t0 - d0) / 1e6, (gfxhost__now_ns() - t0) / 1e6);
    }
    else {  // only the submission that holds this fence
        uint64_t seq = sync_of(A(0))->seq, q = seq;
        static int stats = -1;  // (NXGLUE_DEBUG_LOG=log_pace: which fences the game waits on, and how long)
        if (stats < 0) stats = gfxhost__env_on("NXGLUE_DEBUG_LOG:log_pace", 0);
        uint64_t behind = 0, w0 = 0;
        bool cur = false, untranslated = false;
        bool ct = ctr();
        if (ct && !stats) stats = 1;  // (the call trace needs the fence's place)
        if (seq && rq_on()) {
            if (stats) { cur = rq_fence_info(seq, &behind, &untranslated); w0 = gfxhost__now_ns(); }
            seq = rq_wait_item(seq);  // translated and submitted; then its GPU work
        }
        t0 = gfxhost__now_ns();
        rq_watch("SyncWait: the GPU, submission", seq);
        uint64_t done_before = ct ? vk_completed_seq() : 0;  // (the CTLOG line only)
        renderer_wait_seq(seq);
        if (ct) CTLOG("SyncWait sync=%llx item=%llu %s behind=%llu untranslated=%d gpu_seq=%llu done_before=%llu lr=%llx rq %.3f ms gpu %.3f ms",
                      (unsigned long long)A(0), (unsigned long long)q, cur ? "this-frame" : "earlier-frame", (unsigned long long)behind,
                      (int)untranslated, (unsigned long long)seq, (unsigned long long)done_before, (unsigned long long)c->lr,
                      w0 ? (t0 - w0) / 1e6 : 0.0, (gfxhost__now_ns() - t0) / 1e6);
        static long tr_at = -1;  // (debug, rqueue.c NXGLUE_DEBUG_TRACE=rq_trace) the game thread's fence waits in those frames
        if (tr_at < 0) tr_at = gfxhost__getenv("NXGLUE_DEBUG_TRACE:rq_trace") ? atol(gfxhost__getenv("NXGLUE_DEBUG_TRACE:rq_trace")) : 0;
        if (tr_at && renderer_present_count() >= (uint64_t)tr_at && renderer_present_count() < (uint64_t)tr_at + 4)
        {
            extern uint64_t rq_trace_t0;
            LOG("[rq-trace] game frame %llu: fence wait item %llu (gpu %llu) from %.3f, translation %.3f ms, GPU %.3f ms\n",
                (unsigned long long)renderer_present_count(), (unsigned long long)q, (unsigned long long)seq,
                ((w0 ? w0 : t0) - rq_trace_t0) / 1e6, w0 ? (t0 - w0) / 1e6 : 0.0, (gfxhost__now_ns() - t0) / 1e6);
        }
        if (stats && q && rq_on()) {
            static struct { uint64_t n, untranslated, behind, rq_ns, gpu_ns, tr_ns, head_ns; } st[2];
            static uint64_t total;
            uint64_t t1 = gfxhost__now_ns(), tr, head;
            extern void rq_fence_times(uint64_t wait_start, uint64_t *translate_ns, uint64_t *head_ns);
            rq_fence_times(w0, &tr, &head);
            st[cur].n++, st[cur].untranslated += untranslated, st[cur].behind += behind;
            st[cur].rq_ns += t0 - w0, st[cur].gpu_ns += t1 - t0, st[cur].tr_ns += tr, st[cur].head_ns += head;
            if (++total % 600 == 0) {
                for (int k = 1; k >= 0; k--)
                    if (st[k].n)
                        LOG("[rq] fence waits (%s frame): %llu, not translated yet %llu, avg %.1f items queued after it, "
                            "avg wait for translation %.3f ms, for the GPU %.3f ms; its list: queued to translated %.3f ms, "
                            "translated %.3f ms before the wait\n", k ? "this" : "an earlier",
                            (unsigned long long)st[k].n, (unsigned long long)st[k].untranslated, (double)st[k].behind / st[k].n,
                            st[k].rq_ns / 1e6 / st[k].n, st[k].gpu_ns / 1e6 / st[k].n, st[k].tr_ns / 1e6 / st[k].n,
                            st[k].head_ns / 1e6 / st[k].n);
                memset(st, 0, sizeof st);
            }
        }
    }
    rq_watch(NULL, 0);
    if (t0) g_gpu_wait_ns += gfxhost__now_ns() - t0;
    RET(0);
}
NVN(nvnSyncCreateGLSync) { RET(0); }
NVN(nvnSyncInitializeFromFencedGLSync) { RET(0); }

// EventBuilder: pool@0 offset@8 ; Event: storage address (u32 value lives in guest memory)
NVN(nvnEventBuilderSetDefaults) { G(uint64_t, A(0), 0) = 0; G(uint64_t, A(0), 8) = 0; }
NVN(nvnEventBuilderSetStorage) { G(uint64_t, A(0), 0) = A(1); G(uint64_t, A(0), 8) = AD(2); }  // a32: ppD
NVN(nvnEventBuilderGetStorage) { RET(G(uint64_t, A(0), 0)); }
NVN(nvnEventBuilderGetMemoryPool) { RET(G(uint64_t, A(0), 0)); }
NVN(nvnEventBuilderGetMemoryOffset) { RET(G(uint64_t, A(0), 8)); }
static uint64_t event_addr(uint64_t ev) { return G(uint64_t, ev, 0); }
NVN(nvnEventInitialize) {
    uint64_t pool = G(uint64_t, A(1), 0), off = G(uint64_t, A(1), 8);
    G(uint64_t, A(0), 0) = HOST(NvnPool, pool)->storage + off;
    gfxhost__region_use(HOST(NvnPool, pool)->storage + off, RGN_USE_EVENT);
    G(uint64_t, A(0), 8) = pool;
    G(uint64_t, A(0), 16) = off;
    RET(1);
}
NVN(nvnEventFinalize) { (void)c; }
NVN(nvnEventGetValue) { renderer_events_done(); RET(*(uint32_t *)(uintptr_t)event_addr(A(0))); }  // a32: p
NVN(nvnEventSignal) {  // a32: pww (event, mode: 0 WRITE / 1 ADD, value)
    uint32_t *m = (uint32_t *)(uintptr_t)event_addr(A(0));
    *m = A(1) == 1 ? *m + (uint32_t)A(2) : (uint32_t)A(2);
}
NVN(nvnEventGetMemoryPool) { RET(G(uint64_t, A(0), 8)); }
NVN(nvnEventGetMemoryOffset) { RET(G(uint64_t, A(0), 16)); }

// ================================================================== memory pools
// Builder: device@0 flags@8 storage@0x10 size@0x18
NVN(nvnMemoryPoolBuilderSetDevice) { G(uint64_t, A(0), 0) = A(1); }  // a32: pp
NVN(nvnMemoryPoolBuilderSetDefaults) { memset(AP(0), 0, 0x20); G(uint32_t, A(0), 8) = 0x9; }
NVN(nvnMemoryPoolBuilderSetFlags) { G(uint32_t, A(0), 8) = (uint32_t)A(1); }
NVN(nvnMemoryPoolBuilderSetStorage) { G(uint64_t, A(0), 0x10) = A(1); G(uint64_t, A(0), 0x18) = A(2); }  // a32: ppw
NVN(nvnMemoryPoolBuilderGetDevice) { RET(G(uint64_t, A(0), 0)); }
NVN(nvnMemoryPoolBuilderGetFlags) { RET(G(uint32_t, A(0), 8)); }
NVN(nvnMemoryPoolBuilderGetMemory) { RET(G(uint64_t, A(0), 0x10)); }
NVN(nvnMemoryPoolBuilderGetSize) { RET(G(uint64_t, A(0), 0x18)); }

static NvnPool pools[256];
static int npools;
NVN(nvnMemoryPoolInitialize) {
    NvnPool *p = calloc(1, sizeof *p);
    p->storage = G(uint64_t, A(1), 0x10);
    p->size = G(uint64_t, A(1), 0x18);
    p->flags = G(uint32_t, A(1), 8);
    if (p->size > GFXHOST__MAX_POOL_REGION && !gfxhost__whole_heap()) {   // (CONTRACTS §1.14 r15: no pool that big is known)
        LOG("[regions] ERROR: memory pool %llx of %llu MB is over the %llu MB region limit: refused\n",
            (unsigned long long)p->storage, (unsigned long long)(p->size >> 20), (unsigned long long)(GFXHOST__MAX_POOL_REGION >> 20));
        free(p);
        RET(0);
    }
    SET_HOST(A(0), p);
    if ((p->flags & 0x200) && !p->storage) {  // VIRTUAL with no memory of its own: addresses come from MapVirtual
        p->virt = true;
        if (gfxhost__env_on("NXGLUE_DEBUG_LOG:log_binds", 0)) LOG("[pool] virtual %llu KB flags %#x\n", (unsigned long long)(p->size >> 10), p->flags);
        RET(1);
        return;
    }
    gfxhost__region_add(p->storage, p->size, p->flags);
    backend_pool_added(p->storage, p->size, p->flags);  // (GFXHOST_POOL_DMAHEAP: may move the pool onto a dma-buf)
    if (gfxhost__gml()) gfxhost__gml_pool(p->storage, p->size, p->flags);
    if (gfxhost__env_on("NXGLUE_DEBUG_LOG:log_binds", 0)) LOG("[pool] %llx + %llu KB flags %#x\n", (unsigned long long)p->storage, (unsigned long long)(p->size >> 10), p->flags);
    {
        char m[64];
        snprintf(m, sizeof m, "size %llu KB", (unsigned long long)(p->size >> 10));
        flags_census("pool", p->flags, 0, 0, m, c->lr);
    }
    if (npools < 256) pools[npools++] = *p;  // (debug: nvn_pool_flags_at)
    RET(1);
}
// (debug) the flags of the pool holding a guest address (-1: none): CPU_NO_ACCESS 1, CPU_UNCACHED 2, CPU_CACHED 4,
// GPU_NO_ACCESS 8, GPU_UNCACHED 0x10, GPU_CACHED 0x20, SHADER_CODE 0x40, COMPRESSIBLE 0x80, PHYSICAL 0x100, VIRTUAL 0x200
int nvn_pool_flags_at(uint64_t addr) {
    for (int i = npools - 1; i >= 0; i--)
        if (addr >= pools[i].storage && addr < pools[i].storage + pools[i].size) return (int)pools[i].flags;
    return -1;
}
// (the NvnPool is kept, not freed: textures and descriptor pools made from it hold its pointer, and a game may
// finalize a pool before the textures in it - one game - after which a freed pool read as storage 0. A few
// dozen bytes per pool.)
NVN(nvnMemoryPoolFinalize) {
    NvnPool *p = HOST(NvnPool, A(0));
    if (p && !p->virt) backend_pool_retired(p->storage, p->size);
    if (p && !p->virt) gfxhost__region_retire(p->storage, p->size);
    SET_HOST(A(0), 0);
}
NVN(nvnMemoryPoolSetDebugLabel) { (void)c; }
NVN(nvnMemoryPoolMap) { RET(HOST(NvnPool, A(0))->storage); }
NVN(nvnMemoryPoolGetBufferAddress) { RET(HOST(NvnPool, A(0))->storage); }  // GPU address == CPU address
NVN(nvnMemoryPoolGetSize) { RET(HOST(NvnPool, A(0))->size); }
NVN(nvnMemoryPoolGetFlags) { RET(HOST(NvnPool, A(0))->flags); }
NVN(nvnMemoryPoolFlushMappedRange) {  // a32: psw
    NvnPool *p = HOST(NvnPool, A(0));
    backend_pool_written(p->storage + AS(1), A(2));
}
NVN(nvnMemoryPoolInvalidateMappedRange) {  // a32: psw
    NvnPool *p = HOST(NvnPool, A(0));
    backend_pool_invalidate(p->storage + AS(1), A(2));
}
// (pool, count, const NVNmappingRequest*): {NVNmemoryPool *physicalPool; int64 physicalOffset, virtualOffset; uint64
// size; NVNstorageClass} = 0x28 bytes each. GPU addresses are CPU addresses here, so a virtual pool can only be modelled
// where its mappings put the physical memory at one constant distance: the virtual pool's storage is then the physical
// pool's storage + physicalOffset - virtualOffset of its first mapping (one game maps 128 MB once, an
// identity map). A later mapping at another distance is logged and not modelled; an unmap (no physical pool) keeps
// the storage. An ILP32 guest's physicalPool is 4 bytes and 4 of padding (one A32 port: garbage in the upper half).
NVN(nvnMemoryPoolMapVirtual) {
    NvnPool *v = HOST(NvnPool, A(0));
    uint32_t n = (uint32_t)A(1);
    for (uint32_t k = 0; v && k < n; k++) {
        const uint8_t *r = (const uint8_t *)AP(2) + 0x28ull * k;
        uint64_t phys = gfxhost__guest_ptr(r), poff = G(uint64_t, r, 8), voff = G(uint64_t, r, 0x10), size = G(uint64_t, r, 0x18);
        NvnPool *pp = phys ? HOST(NvnPool, phys) : NULL;
        if (!pp) continue;
        uint64_t storage = pp->storage + poff - voff;
        if (!v->storage) {
            v->storage = storage;
            LOG("[pool] virtual pool %llx (%llu MB): storage %llx from its first mapping (physical %llx +%llx -> +%llx, %llu KB)\n",
                (unsigned long long)A(0), (unsigned long long)(v->size >> 20), (unsigned long long)storage,
                (unsigned long long)pp->storage, (unsigned long long)poff, (unsigned long long)voff, (unsigned long long)(size >> 10));
        } else if (storage != v->storage) {
            static int logged;
            if (logged++ < 8)
                LOG("[pool] WARN: virtual pool %llx: mapping physical +%llx -> +%llx (%llu KB) at another distance: not modelled\n",
                    (unsigned long long)A(0), (unsigned long long)poff, (unsigned long long)voff, (unsigned long long)(size >> 10));
        }
    }
    RET(1);
}

// ================================================================== buffers
// Builder: device@0 pool@8 offset@0x10 size@0x18. Buffer: address@0 pool@8 offset@0x10 size@0x18 id@0x20
NVN(nvnBufferBuilderSetDevice) { G(uint64_t, A(0), 0) = A(1); }  // a32: pp
NVN(nvnBufferBuilderSetDefaults) { memset(AP(0) + 8, 0, 0x18); }
NVN(nvnBufferBuilderSetStorage) {  // a32: ppsw
    G(uint64_t, A(0), 8) = A(1); G(uint64_t, A(0), 0x10) = AS(2); G(uint64_t, A(0), 0x18) = A(3);
}
NVN(nvnBufferBuilderGetDevice) { RET(G(uint64_t, A(0), 0)); }
NVN(nvnBufferBuilderGetMemoryPool) { RET(G(uint64_t, A(0), 8)); }
NVN(nvnBufferBuilderGetMemoryOffset) { RET(G(uint64_t, A(0), 0x10)); }
NVN(nvnBufferBuilderGetSize) { RET(G(uint64_t, A(0), 0x18)); }
NVN(nvnBufferInitialize) {
    uint64_t pool = G(uint64_t, A(1), 8), off = G(uint64_t, A(1), 0x10);
    G(uint64_t, A(0), 0) = HOST(NvnPool, pool)->storage + off;
    G(uint64_t, A(0), 8) = pool;
    G(uint64_t, A(0), 0x10) = off;
    G(uint64_t, A(0), 0x18) = G(uint64_t, A(1), 0x18);
    G(uint64_t, A(0), 0x20) = next_debug_id++;
    RET(1);
}
NVN(nvnBufferFinalize) { (void)c; }
NVN(nvnBufferSetDebugLabel) { (void)c; }
NVN(nvnBufferMap) { RET(G(uint64_t, A(0), 0)); }
NVN(nvnBufferGetAddress) { RET(G(uint64_t, A(0), 0)); }
NVN(nvnBufferGetMemoryPool) { RET(G(uint64_t, A(0), 8)); }
NVN(nvnBufferGetMemoryOffset) { RET(G(uint64_t, A(0), 0x10)); }
NVN(nvnBufferGetSize) { RET(G(uint64_t, A(0), 0x18)); }
NVN(nvnBufferGetDebugID) { RET(G(uint64_t, A(0), 0x20)); }
NVN(nvnBufferFlushMappedRange) { backend_pool_written(G(uint64_t, A(0), 0) + AS(1), A(2)); }  // a32: psw
NVN(nvnBufferInvalidateMappedRange) { backend_pool_invalidate(G(uint64_t, A(0), 0) + AS(1), A(2)); }  // a32: psw

// ================================================================== textures
// TextureBuilder: device@0 flags@8 target@0xC width@0x10 height@0x14 depth@0x18 levels@0x1C
//   format@0x20 samples@0x24 swizzle@0x28 dsmode@0x2C stride@0x30 pool@0x38 offset@0x40
//   packaged@0x48 layout@0x50 glname@0x58
#define TB(T, off) G(T, A(0), off)
NVN(nvnTextureBuilderSetDevice) { TB(uint64_t, 0) = A(1); }  // a32: pp
NVN(nvnTextureBuilderSetDefaults) {
    memset(AP(0) + 8, 0, 0x58);
    TB(uint32_t, 0xC) = 1;  // 2D
    TB(uint32_t, 0x10) = TB(uint32_t, 0x14) = TB(uint32_t, 0x18) = 1;
    TB(uint32_t, 0x1C) = 1;
    TB(uint8_t, 0x28) = 2; TB(uint8_t, 0x29) = 3; TB(uint8_t, 0x2A) = 4; TB(uint8_t, 0x2B) = 5;
}
NVN(nvnTextureBuilderSetFlags) { TB(uint32_t, 8) = (uint32_t)A(1); }
NVN(nvnTextureBuilderSetTarget) { TB(uint32_t, 0xC) = (uint32_t)A(1); }
NVN(nvnTextureBuilderSetWidth) { TB(uint32_t, 0x10) = (uint32_t)A(1); }
NVN(nvnTextureBuilderSetHeight) { TB(uint32_t, 0x14) = (uint32_t)A(1); }
NVN(nvnTextureBuilderSetDepth) { TB(uint32_t, 0x18) = (uint32_t)A(1); }
NVN(nvnTextureBuilderSetSize1D) { TB(uint32_t, 0x10) = (uint32_t)A(1); TB(uint32_t, 0x14) = 1; TB(uint32_t, 0x18) = 1; }
NVN(nvnTextureBuilderSetSize2D) { TB(uint32_t, 0x10) = (uint32_t)A(1); TB(uint32_t, 0x14) = (uint32_t)A(2); TB(uint32_t, 0x18) = 1; }
NVN(nvnTextureBuilderSetSize3D) {
    TB(uint32_t, 0x10) = (uint32_t)A(1); TB(uint32_t, 0x14) = (uint32_t)A(2); TB(uint32_t, 0x18) = (uint32_t)A(3);
}
NVN(nvnTextureBuilderSetLevels) { TB(uint32_t, 0x1C) = (uint32_t)A(1); }
NVN(nvnTextureBuilderSetFormat) { TB(uint32_t, 0x20) = (uint32_t)A(1); }
NVN(nvnTextureBuilderSetSamples) { TB(uint32_t, 0x24) = (uint32_t)A(1); }
NVN(nvnTextureBuilderSetSwizzle) {
    TB(uint8_t, 0x28) = (uint8_t)A(1); TB(uint8_t, 0x29) = (uint8_t)A(2);
    TB(uint8_t, 0x2A) = (uint8_t)A(3); TB(uint8_t, 0x2B) = (uint8_t)A(4);
}
NVN(nvnTextureBuilderSetDepthStencilMode) { TB(uint32_t, 0x2C) = (uint32_t)A(1); }
NVN(nvnTextureBuilderSetStride) { TB(uint64_t, 0x30) = AS(1); }  // a32: ps
NVN(nvnTextureBuilderSetStorage) { TB(uint64_t, 0x38) = A(1); TB(uint64_t, 0x40) = AS(2); }  // a32: pps
NVN(nvnTextureBuilderSetPackagedTextureData) { TB(uint64_t, 0x48) = A(1); }  // a32: pp
NVN(nvnTextureBuilderSetPackagedTextureLayout) { TB(uint64_t, 0x50) = A(1) ? *(uint64_t *)AP(1) : 0; }  // a32: pp
NVN(nvnTextureBuilderSetGLTextureName) { TB(uint32_t, 0x58) = (uint32_t)A(1); }
NVN(nvnTextureBuilderGetDevice) { RET(TB(uint64_t, 0)); }
NVN(nvnTextureBuilderGetFlags) { RET(TB(uint32_t, 8)); }
NVN(nvnTextureBuilderGetTarget) { RET(TB(uint32_t, 0xC)); }
NVN(nvnTextureBuilderGetWidth) { RET(TB(uint32_t, 0x10)); }
NVN(nvnTextureBuilderGetHeight) { RET(TB(uint32_t, 0x14)); }
NVN(nvnTextureBuilderGetDepth) { RET(TB(uint32_t, 0x18)); }
NVN(nvnTextureBuilderGetLevels) { RET(TB(uint32_t, 0x1C)); }
NVN(nvnTextureBuilderGetFormat) { RET(TB(uint32_t, 0x20)); }
NVN(nvnTextureBuilderGetSamples) { RET(TB(uint32_t, 0x24)); }
NVN(nvnTextureBuilderGetSwizzle) {
    for (int i = 0; i < 4; i++) *(uint32_t *)AP(1 + i) = TB(uint8_t, 0x28 + i);
}
NVN(nvnTextureBuilderGetDepthStencilMode) { RET(TB(uint32_t, 0x2C)); }
NVN(nvnTextureBuilderGetStride) { RET(TB(uint64_t, 0x30)); }
NVN(nvnTextureBuilderGetMemoryPool) { RET(TB(uint64_t, 0x38)); }
NVN(nvnTextureBuilderGetMemoryOffset) { RET(TB(uint64_t, 0x40)); }
NVN(nvnTextureBuilderGetPackagedTextureData) { RET(TB(uint64_t, 0x48)); }
NVN(nvnTextureBuilderGetPackagedTextureLayout) { RET(0); }
NVN(nvnTextureBuilderGetGLTextureName) { RET(TB(uint32_t, 0x58)); }
NVN(nvnTextureBuilderGetSparseTileLayout) { RET(0); }
// GFXHOST_ZCULL_STORAGE_SIZE=<bytes> (default 4096): what nvnTexture[Builder]GetZCullStorageSize answer. Saving and
// restoring ZCull data are no-ops here, but games do not cope with 0, which the hardware never reports: one asks its
// pool allocator for a save buffer of that size at each pass that wants a save, the allocator fails a 0-byte request
// and loses the 24 KB pool block it made for it, every frame (~1.1 GB/h of guest heap); another (an SDK
// number-line allocator) faults on the 0-byte request. With a size the game makes the buffer once and keeps it. The
// hardware's size depends on the texture; any size above 0 serves, nothing reads it. =0 gives the old answer.
static uint64_t zcull_storage_size(void) {
    const char *e = ENV("GFXHOST_ZCULL_STORAGE_SIZE");
    long v = e ? strtol(e, NULL, 0) : 4096;
    return v > 0 ? (uint64_t)v : 0;
}
NVN(nvnTextureBuilderGetZCullStorageSize) { RET(zcull_storage_size()); }
NVN(nvnTextureBuilderGetStorageClass) { RET(0); }
NVN(nvnTextureBuilderGetRawStorageClass) { RET(0); }

static bool target_is_array(uint32_t t) { return t == 3 || t == 4 || t == 6 || t == 8 || t == 9; }

static void builder_layout(uint64_t b, TexLayout *t) {
    uint32_t target = G(uint32_t, b, 0xC);
    t->fmt = nvn_format_info(G(uint32_t, b, 0x20));
    t->width = G(uint32_t, b, 0x10);
    t->height = target == 0 || target == 3 ? 1 : G(uint32_t, b, 0x14);
    if (target == 3) {  // 1D array: height is the layer count
        t->layers = G(uint32_t, b, 0x14);
    }
    t->depth = target == 2 ? G(uint32_t, b, 0x18) : 1;
    if (target_is_array(target) && target != 3) t->layers = G(uint32_t, b, 0x18);
    if (target == 8) t->layers = 6;
    if (!t->layers) t->layers = 1;
    t->levels = G(uint32_t, b, 0x1C) ? G(uint32_t, b, 0x1C) : 1;
    t->three_d = target == 2;
    tegra_layout_init(t);
    nvn_flags_layout(t, G(uint32_t, b, 8));
    // Packaged textures (BNTX) were swizzled offline with their own block height, which can differ
    // from the driver default: NVNpackagedTextureLayout's low word is log2(GOBs per block).
    uint64_t pl = G(uint64_t, b, 0x50);
    if (pl && (uint32_t)pl <= 5) t->block_height_log2 = (uint32_t)pl;
    if (pl && gfxhost__env_on("NXGLUE_DEBUG_LOG:log_packaged", 0)) {
        static int n;
        if (n++ < 4000) LOG("[nvn] packaged layout %016llx fmt %#x %ux%u lv %u -> default bh %u\n", pl, G(uint32_t, b, 0x20), t->width, t->height, t->levels, t->block_height_log2);
    }
}

static bool is_linear(uint64_t b) { return nvn_flags_linear(G(uint32_t, b, 8)) || G(uint32_t, b, 0xC) == 10; }
// (multisample storage keeps a block height that the flags or a packaged layout set)
static bool nvn_bh_fixed(uint64_t b) {
    return (G(uint32_t, b, 8) & (GFXHOST_TEXFLAG_BH2 | GFXHOST_TEXFLAG_NOPAD)) || G(uint64_t, b, 0x50);
}

static uint64_t builder_storage_size(uint64_t b) {
    if (G(uint32_t, b, 0xC) == 10) {  // buffer texture
        return (uint64_t)G(uint32_t, b, 0x10) * nvn_format_info(G(uint32_t, b, 0x20))->bpb;
    }
    if (is_linear(b)) return G(uint64_t, b, 0x30) * G(uint32_t, b, 0x14);
    TexLayout t = {0};
    builder_layout(b, &t);
    return nvn_tex_storage_size(&t, G(uint32_t, b, 0x24), nvn_bh_fixed(b));
}
NVN(nvnTextureBuilderGetStorageSize) { RET(builder_storage_size(A(0))); }  // a32: p
NVN(nvnTextureBuilderGetStorageAlignment) {  // a32: p
    RET(G(uint32_t, A(0), 0xC) == 10 ? 32 : nvn_flags_alignment(G(uint32_t, A(0), 8)));
}

static NvnTexture *tex_alloc(void);
static NvnTexture *texture_from_builder(uint64_t b) {
    NvnTexture *t = tex_alloc();
    t->target = G(uint32_t, b, 0xC);
    t->flags = G(uint32_t, b, 8);
    t->width = G(uint32_t, b, 0x10);
    t->height = G(uint32_t, b, 0x14);
    t->depth = G(uint32_t, b, 0x18);
    t->levels = G(uint32_t, b, 0x1C) ? G(uint32_t, b, 0x1C) : 1;
    t->format = G(uint32_t, b, 0x20);
    t->samples = G(uint32_t, b, 0x24);
    memcpy(t->swizzle, (void *)(uintptr_t)(b + 0x28), 4);
    t->ds_mode = G(uint32_t, b, 0x2C);
    stencil_mode_note(t->ds_mode, "texture builder");
    t->stride = G(uint64_t, b, 0x30);
    uint64_t pool = G(uint64_t, b, 0x38);
    t->pool = pool ? HOST(NvnPool, pool) : NULL;
    t->pool_obj = pool;
    t->pool_offset = G(uint64_t, b, 0x40);
    t->addr = t->pool ? t->pool->storage + t->pool_offset : 0;
    builder_layout(b, &t->layout);
    t->debug_id = next_debug_id++;
    return t;
}

// Texture lifetime. A texture object is a plain descriptor on the Switch, and games copy them by value: One game
// 1.4.0 initializes its render targets in a stack temporary, copies the object out, and finalizes the copy (2796
// initializations in 4 s: half finalized through a copy, never through the object they were made in). So the object
// a texture was made in doesn't own it, and nothing here can see every copy. The rule:
// - the texture is alive from its initialization to the first finalize of any object that holds it (the one it
//   was made in or any copy of it); then it ends in queue order (rq_destroy_texture), and the backend keeps its
//   image until the GPU work queued before is done - never longer because some copy still exists;
// - every object made or copied from the texture carries the texture's serial in its second word (the object is
//   opaque guest memory, 192 bytes, this library's to use). An object whose serial doesn't match the live texture
//   its first word names is stale: a second finalize through another copy is ignored, and NVN calls through it see
//   no texture (nvn_tex_of: NULL, logged) instead of a freed one or a newer texture at a recycled address.
// - the TEX_KEEP_IMAGES env switch is gone with the copy counting it worked around.
static pthread_mutex_t g_pool_lock = PTHREAD_MUTEX_INITIALIZER;  // (texture pool entries; moved up for the finalize path)
// Live textures: chained through the textures themselves (life_next), no node allocated per texture (R0, 11-25)
#define LIFE_BUCKETS 16384
static pthread_mutex_t life_mu = PTHREAD_MUTEX_INITIALIZER;
static NvnTexture *life_b[LIFE_BUCKETS];
static uint64_t life_count, stale_finalizes, stale_uses, life_created;  // (life_created: never reset, the HUD's)
GFXHOST_ON_RESET(tex_life_reset) {   // (reboot: the backend drops every texture; the bookkeeping goes with it)
    for (int i = 0; i < LIFE_BUCKETS; i++) {
        for (NvnTexture *l = life_b[i], *n; l; l = n) n = l->life_next, l->life_next = NULL, l->life_in = false;
        life_b[i] = NULL;
    }
    life_count = stale_finalizes = stale_uses = 0;
}
static size_t life_hash(uint64_t k) { return (size_t)((k >> 4) * 0x9E3779B97F4A7C15ull >> 50) % LIFE_BUCKETS; }
// (life_mu held) the link that holds t in the live chain (*p NULL: t is not live). Compares pointers only, so t may be
// a stale (freed) one: it is never read through.
static NvnTexture **life_find(NvnTexture *t) {
    NvnTexture **p = &life_b[life_hash((uintptr_t)t)];
    while (*p && *p != t) p = &(*p)->life_next;
    return p;
}

// NvnTexture objects come from a free list (R0: none allocated per texture after warm-up). They are freed late
// (grave_reap), so the list mostly holds what the last few frames ended. Address sanitizer builds calloc and free each
// one, as before (a reused object would hide a use after free).
#define TEX_FREELIST_MAX 4096
static pthread_mutex_t tex_fl_mu = PTHREAD_MUTEX_INITIALIZER;
static NvnTexture *tex_fl[TEX_FREELIST_MAX];
static int n_tex_fl;
static bool tex_freelist_on(void) {
#if defined(__SANITIZE_ADDRESS__)
    return false;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
    return false;
#else
    return true;
#endif
#else
    return true;
#endif
}
static NvnTexture *tex_alloc(void) {
    NvnTexture *t = NULL;
    if (tex_freelist_on()) {
        pthread_mutex_lock(&tex_fl_mu);
        if (n_tex_fl) t = tex_fl[--n_tex_fl];
        pthread_mutex_unlock(&tex_fl_mu);
    }
    if (t) { memset(t, 0, sizeof *t); return t; }
    return calloc(1, sizeof *t);
}
static void tex_free(NvnTexture *t) {
    if (tex_freelist_on()) {
        pthread_mutex_lock(&tex_fl_mu);
        bool kept_it = n_tex_fl < TEX_FREELIST_MAX;
        if (kept_it) tex_fl[n_tex_fl++] = t;
        pthread_mutex_unlock(&tex_fl_mu);
        if (kept_it) return;
    }
    free(t);
}
#define TEX_SERIAL(obj) G(uint64_t, obj, 8)
// What the console's nvnTextureCompare compares: the texture's state (its descriptor), not the object. Kept in the
// guest object (0x10), so that a byte copy of it (agl::driver::NVNtexture_ keeps one) compares as on the console.
#define TEX_STATE(obj) G(uint64_t, obj, 0x10)
#define TEX_ADDR(obj) G(uint64_t, obj, 0x18)
#define TEX_POOL(obj) G(uint64_t, obj, 0x20)
static uint64_t tex_state_hash(const NvnTexture *t) {
    uint64_t f[] = {t->target, t->format, t->flags, t->width, t->height, t->depth, t->levels, t->samples, t->ds_mode,
                    (uint64_t)t->swizzle[0] | (uint64_t)t->swizzle[1] << 8 | (uint64_t)t->swizzle[2] << 16 |
                        (uint64_t)t->swizzle[3] << 24,
                    t->stride, t->addr, (uint64_t)(uintptr_t)t->pool, t->pool_offset};
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < sizeof f / sizeof *f; i++) h = (h ^ f[i]) * 0x100000001b3ull;
    return h | 1;  // (0: no state, an object never initialized here)
}
// (life_mu held) the live texture the guest object names, or NULL (none, ended, or a stale object)
static NvnTexture **life_of_obj(uint64_t obj) {
    NvnTexture *t = HOST(NvnTexture, obj);
    if (!t) return NULL;
    NvnTexture **lp = life_find(t);
    return *lp && (*lp)->debug_id == TEX_SERIAL(obj) ? lp : NULL;
}
// (memtrace.c) textures alive; finalizes through stale objects; NVN uses of stale objects
void gfxhost__tex_life_stats(uint64_t *live, uint64_t *copies, uint64_t *zombies, uint64_t *zombie_bytes) {
    pthread_mutex_lock(&life_mu);
    *live = life_count, *copies = stale_finalizes, *zombies = stale_uses, *zombie_bytes = 0;
    pthread_mutex_unlock(&life_mu);
}
uint64_t gfxhost__tex_life_created(void) {  // (vulkan/hud.c) textures made so far
    pthread_mutex_lock(&life_mu);
    uint64_t n = life_created;
    pthread_mutex_unlock(&life_mu);
    return n;
}
void nvn_texture_destroy(NvnTexture *t);
// Ends wait for the next present (NXGLUE_DEBUG_FEATURE=tex_end_at_present, default 1; 0: at once as before). A command buffer names
// its textures by host object at record time (render targets, ClearTexture, copies), and on the console a texture object
// is only a descriptor: a game may record a ClearTexture of a per-frame target, finalize the object, and submit the
// command buffer later in the frame (one port's game-select screen). Ended at the finalize, the texture was
// freed before that list ran and a later allocation reused the memory (x86: an image of garbage size, a RADV segfault;
// Turnip: free() of a garbage VMA allocation). Held to the present, every list recorded in the frame has been queued
// before the end. More than TEX_END_MAX pending (a long load without presents) end at once.
#define TEX_END_MAX 8192
static pthread_mutex_t end_mu = PTHREAD_MUTEX_INITIALIZER;
static NvnTexture **end_q;
static int end_n, end_cap;
static bool tex_end_at_present(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:tex_end_at_present"); on = e ? atoi(e) != 0 : 1; }
    return on;
}
static void tex_end_now(NvnTexture *t) {
    if (rq_on()) rq_destroy_texture(t);  // after the queued lists that refer to it
    else nvn_texture_destroy(t);
}
// (game thread: backend_present, after the frame is queued) the ends held since the last present
void nvn_tex_ends_flush(void) {
    pthread_mutex_lock(&end_mu);
    NvnTexture **q = end_q;
    int n = end_n;
    end_q = NULL, end_n = end_cap = 0;
    pthread_mutex_unlock(&end_mu);
    for (int i = 0; i < n; i++) tex_end_now(q[i]);
    free(q);
}
GFXHOST_ON_RESET(tex_end_reset) { nvn_tex_ends_flush(); }
static void tex_end(NvnTexture *t) {
    if (!tex_end_at_present()) { tex_end_now(t); return; }
    pthread_mutex_lock(&end_mu);
    if (end_n == end_cap) { end_cap = end_cap ? end_cap * 2 : 256; end_q = realloc(end_q, end_cap * sizeof *end_q); }
    end_q[end_n++] = t;
    bool full = end_n >= TEX_END_MAX;
    pthread_mutex_unlock(&end_mu);
    if (full) nvn_tex_ends_flush();
}
// The host texture of the guest texture object obj (made in it or copied from it), NULL if it has ended
// (nvn_tex_of) an object whose texture has ended: on the console it is a descriptor of memory, so the live texture
// with the same state (memory, format, size: nvnTextureCompare's equal) stands in. NXGLUE_DEBUG_TUNE=tex_compare=0: none.
static NvnTexture *tex_by_state(uint64_t obj);
// NXGLUE_DEBUG_TUNE=tex_compare: 0 object identity, 1 texture state (all textures), 2 texture state for 1D textures only (the
// default: One game's fresnel LUTs keep their slots; 1 still blacks out its scene, see the commit df80858; revisit
// with the texture-lifetime rework, where a slot or a byte copy names memory). Read once, logged once.
int nvn_tex_compare_mode(void);
static int tex_compare_mode(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:tex_compare");
        mode = e ? atoi(e) : 2;
        if (mode < 0 || mode > 2) mode = 2;
        LOG("[nvn] texture compare: mode %d (%s)%s\n", mode,
            mode == 0 ? "object identity" : mode == 1 ? "texture state" : "texture state for 1D textures, identity otherwise",
            e ? "" : ", the default");
    }
    return mode;
}
NvnTexture *nvn_tex_of(uint64_t obj) {
    if (!HOST(NvnTexture, obj)) return NULL;
    pthread_mutex_lock(&life_mu);
    NvnTexture **lp = life_of_obj(obj);
    NvnTexture *t = lp ? *lp : NULL;
    pthread_mutex_unlock(&life_mu);
    if (!t) t = tex_by_state(obj);
    pthread_mutex_lock(&life_mu);
    if (!t && stale_uses++ < 8)
        LOG("[nvn] texture object %llx names a texture that has ended (%p): no texture\n", (unsigned long long)obj,
            (void *)HOST(NvnTexture, obj));
    pthread_mutex_unlock(&life_mu);
    return t;
}
static void kept_end_overlapping(NvnTexture *t);
static void mem_add(NvnTexture *t);
NVN(nvnTextureInitialize) {  // a32: pp
    NvnTexture *t = texture_from_builder(A(1));
    gfxhost__region_use(t->addr, RGN_USE_TEXTURE);
    kept_end_overlapping(t);
    mem_add(t);
    pthread_mutex_lock(&life_mu);
    NvnTexture **lp = &life_b[life_hash((uintptr_t)t)];
    t->life_obj = A(0);
    t->life_next = *lp, *lp = t, t->life_in = true;
    life_count++, life_created++;
    pthread_mutex_unlock(&life_mu);
    {   // NXGLUE_DEBUG_LOG=log_tex_init=<n>: the first n texture initializations (object, size, format, storage, caller)
        static long n = -1;
        static _Atomic long done;
        if (n < 0) n = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_tex_init") ? atol(gfxhost__getenv("NXGLUE_DEBUG_LOG:log_tex_init")) : 0;
        if (done < n) {
            done++;
            LOG("[tex-init] obj %llx -> %p %ux%u fmt %#x target %u at %llx lr %llx\n", (unsigned long long)A(0), (void *)t,
                t->width, t->height, t->format, t->target, (unsigned long long)t->addr, (unsigned long long)c->lr);
        }
    }
    {
        char m[160];
        snprintf(m, sizeof m, "%ux%ux%u lv %u s %u stride %llu ds %u", t->width, t->height, t->depth, t->levels, t->samples,
                 (unsigned long long)t->stride, t->ds_mode);
        flags_census("texture", t->flags, t->format, t->target, m, c->lr);
    }
    if (t->flags & 2)
        LOG("[nvn] video texture %p: %ux%u fmt %#x flags %#x target %u addr %llx stride %llu\n", t, t->width, t->height,
            t->format, t->flags, t->target, t->addr, t->stride);
    SET_HOST(A(0), t);
    TEX_SERIAL(A(0)) = t->debug_id;
    TEX_STATE(A(0)) = tex_state_hash(t);
    TEX_ADDR(A(0)) = t->addr, TEX_POOL(A(0)) = (uint64_t)(uintptr_t)t->pool;
    RET(1);
}
static void pool_entries_forget(NvnTexture *t);
// The end of a texture: its texture pool slots emptied (pool_entries_forget), the backend's copy, the host object.
// With the render thread, it runs there in queue order (rq_destroy_texture): lists queued before still sample it
// through its slots, as they did when they were translated at submit; lists queued after it see the slots empty, as
// without the render thread. (The NvnTexture stays allocated until then, so no other texture can take its address
// while a slot still names it.)
static void mem_del(NvnTexture *t);
//
// The object itself is freed NXGLUE_DEBUG_TUNE=tex_free_delay presented frames later (default 8; 0: at once, as before). Games
// finalize a texture before they submit command buffers recorded with it: One game (level 1-3, 2026-11-11) makes
// a 480x270 render target of its post-processing chain every frame, records a pass into it, finalizes the object and
// then submits. That list names the texture after its end here, and the backend made it a new image each time
// through the freed object (one ~240 KB image a frame kept for good: +2 GB in ~2 minutes, the playtest's
// GFXHOST_MEM_GROWTH_STOP_MB stop). Now the object stays valid, marked ended, until the delay is over; an image a late
// list made for it goes with it then (backend_texture_reaped). What such late lists draw is unchanged: into an image
// of their own, which nothing samples.
extern uint64_t vk_frame_counter(void);
static NvnTexture **grave;
static int ngrave, cap_grave;
static pthread_mutex_t grave_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t grave_late_images;
static int tex_free_delay(void) {
    static int d = -1;
    if (d < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:tex_free_delay"); d = e ? atoi(e) : 8; if (d < 0) d = 0; }
    return d;
}
static void grave_reap(bool all) {
    uint64_t now = vk_frame_counter();
    int d = tex_free_delay();
    NvnTexture *go[64];
    for (;;) {
        int n = 0;
        pthread_mutex_lock(&grave_mu);
        for (int i = 0; i < ngrave && n < 64;)
            if (all || now - grave[i]->ended_frame > (uint64_t)d) { go[n++] = grave[i]; grave[i] = grave[--ngrave]; }
            else i++;
        pthread_mutex_unlock(&grave_mu);
        for (int i = 0; i < n; i++) {
            if (go[i]->backend && (grave_late_images++ < 4 || !(grave_late_images & 4095)))
                LOG("[nvn] texture %ux%u fmt %#x used after its end (a list recorded before the finalize, submitted after): "
                    "its late image is freed with it (%llu so far)\n", go[i]->width, go[i]->height, go[i]->format,
                    (unsigned long long)grave_late_images);
            backend_texture_reaped(go[i]);
            tex_free(go[i]);
        }
        if (n < 64) break;
    }
}
GFXHOST_ON_RESET(grave_reset) { grave_reap(true); }
// NXGLUE_DEBUG_TEST=tex_end_check=1 (debug): an ended texture is marked and kept (leaked) instead of freed, so that a list that
// still names it (recorded before the finalize, submitted after) is caught where it uses it (vk_tex: logged) instead of
// reading freed memory.
bool nvn_tex_end_check(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:tex_end_check"); on = e && atoi(e) != 0; }
    return on;
}
void nvn_texture_destroy(NvnTexture *t) {
    mem_del(t);
    pool_entries_forget(t);
    backend_texture_destroyed(t);
    if (nvn_tex_end_check()) { memcpy(t->label + sizeof t->label - 8, "#ENDED#", 8); return; }
    if (!tex_free_delay()) { tex_free(t); return; }
    t->ended = true;
    t->ended_frame = vk_frame_counter();
    pthread_mutex_lock(&grave_mu);
    if (ngrave == cap_grave) { cap_grave = cap_grave ? cap_grave * 2 : 256; grave = realloc(grave, cap_grave * sizeof *grave); }
    grave[ngrave++] = t;
    pthread_mutex_unlock(&grave_mu);
    grave_reap(false);
}
// A texture finalized while texture pool slots still name it: on the console the slot's descriptor stays valid (it
// names memory, not the object), and games sample such slots on purpose - one game initializes its 64x1 ramp
// textures, registers them, finalizes the objects at once and samples the slots for the rest of the run. So such a
// texture is kept until its last slot names something else (register_texture) or a texture is initialized over its
// memory (kept_end_overlapping: render targets made again every frame at the same pool offsets end the previous
// generation, which bounds them; keeping them unbounded brought the 11-09 stage-load burst back). The slots of a
// texture ended that way are taken by the new one when sampled (nvn_slot_revive). NXGLUE_DEBUG_FEATURE=tex_slot_keep=0: every
// texture ends at its first finalize, as before.
#define SLOT_KEEP_MAX 8192
static uint64_t slot_kept;   // (g_pool_lock) textures kept for their slots now
static bool slot_keep_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:tex_slot_keep"); on = e ? atoi(e) != 0 : 1; }
    return on;
}
static bool in_window(uint64_t a) { return gfxhost__in_guest(a); }
// (g_pool_lock) the kept textures, so that a texture initialized over a kept one's memory ends it: on the console the
// old slots would now read the new contents; here they sample nothing until registered again (render targets are
// made again every frame at the same pool offsets, so this bounds them to one generation)
static NvnTexture *kept[SLOT_KEEP_MAX];
static int n_kept;
// (g_pool_lock) slot_zombie is true exactly while the texture is in kept[]: whoever takes it out (kept_remove,
// kept_end_overlapping) ends it, once. A slot overwritten after that must not end it again: an ended texture stays
// allocated, with its slots, until the render thread runs its destroy.
// (g_pool_lock) kept[i] out (swap-remove; the moved one's kept_ix follows)
static void kept_take(int i) {
    kept[i]->kept_ix = 0, kept[i]->slot_zombie = false;
    kept[i] = kept[--n_kept];
    if (i < n_kept) kept[i]->kept_ix = i + 1;
    slot_kept--;
}
static bool kept_remove(NvnTexture *t) {   // (R0: by its index, not a scan of kept[])
    int i = t->kept_ix - 1;
    if (i < 0 || i >= n_kept || kept[i] != t) return false;
    kept_take(i);
    return true;
}
static bool tex_overlap(const NvnTexture *a, uint64_t a_size, const NvnTexture *b) {
    if (!(in_window(a->addr) && in_window(b->addr)) && a->pool != b->pool) return false;
    uint64_t bs = tegra_total_size(&b->layout);
    return a->addr < b->addr + bs && b->addr < a->addr + a_size;
}
static void kept_end_overlapping(NvnTexture *t) {
    if (!n_kept) return;
    uint64_t size = tegra_total_size(&t->layout);
    NvnTexture *end[64];
    int n = 0;
    pthread_mutex_lock(&g_pool_lock);
    for (int i = 0; i < n_kept && n < 64;)
        if (tex_overlap(t, size, kept[i])) { end[n++] = kept[i]; kept_take(i); }
        else i++;
    pthread_mutex_unlock(&g_pool_lock);
    for (int i = 0; i < n; i++) tex_end(end[i]);
}
static long dead_slot_log_n(void) {   // NXGLUE_DEBUG_LOG=log_dead_slots=<n>: how many slot-finalize / dead-slot lines (default 8)
    static long n = -1;
    if (n < 0) n = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_dead_slots") ? atol(gfxhost__getenv("NXGLUE_DEBUG_LOG:log_dead_slots")) : 8;
    return n;
}
extern uint64_t vk_frame_counter(void);
NVN(nvnTextureFinalize) {  // a32: p
    NvnTexture *end = NULL;
    uint64_t init_obj = 0;
    {
        static long n = -1;
        static _Atomic long done;
        if (n < 0) n = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_tex_init") ? atol(gfxhost__getenv("NXGLUE_DEBUG_LOG:log_tex_init")) : 0;
        if (done < n) { done++; LOG("[tex-fin] obj %llx -> %p lr %llx\n", (unsigned long long)A(0), (void *)HOST(NvnTexture, A(0)), (unsigned long long)c->lr); }
    }
    if (HOST(NvnTexture, A(0))) {
        pthread_mutex_lock(&life_mu);
        NvnTexture **lp = life_of_obj(A(0));
        if (lp) {
            end = *lp;
            init_obj = end->life_obj;
            *lp = end->life_next;
            end->life_next = NULL, end->life_in = false;
            life_count--;
        } else stale_finalizes++;
        pthread_mutex_unlock(&life_mu);
    }
    if (end) {
        pthread_mutex_lock(&g_pool_lock);
        uint32_t refs = end->pool_refs;
        bool keep = refs && slot_keep_on() && slot_kept < SLOT_KEEP_MAX;
        if (keep) end->slot_zombie = true, slot_kept++, kept[n_kept++] = end, end->kept_ix = n_kept;
        pthread_mutex_unlock(&g_pool_lock);
        static _Atomic long nlog;
        if (refs && nlog < dead_slot_log_n()) {
            nlog++;
            LOG("[slot-fin] frame %llu: texture %p %ux%u fmt %#x finalized in %d slot(s) through obj %llx (initialized in %llx%s), lr %llx%s\n",
                (unsigned long long)vk_frame_counter(), (void *)end, end->width, end->height, end->format, (int)refs,
                (unsigned long long)A(0), (unsigned long long)init_obj, init_obj == A(0) ? ", the same" : ", A COPY",
                (unsigned long long)c->lr, keep ? ": kept until its slots are overwritten" : "");
        }
        if (keep) end = NULL;
    }
    if (end) tex_end(end);
    SET_HOST(A(0), 0);
    TEX_SERIAL(A(0)) = 0;
    TEX_STATE(A(0)) = 0;
    TEX_ADDR(A(0)) = 0, TEX_POOL(A(0)) = 0;
}

NVN(nvnTextureSetDebugLabel) {  // a32: pp
    NvnTexture *t = HOST(NvnTexture, A(0));
    if (t && A(1)) strncpy(t->label, (const char *)AP(1), sizeof t->label - 1);
}
#define TEX HOST(NvnTexture, A(0))
NVN(nvnTextureGetFlags) { RET(TEX->flags); }
NVN(nvnTextureGetTarget) { RET(TEX->target); }
NVN(nvnTextureGetWidth) { RET(TEX->width); }
NVN(nvnTextureGetHeight) { RET(TEX->height); }
NVN(nvnTextureGetDepth) { RET(TEX->depth); }
NVN(nvnTextureGetLevels) { RET(TEX->levels); }
NVN(nvnTextureGetFormat) { RET(TEX->format); }
NVN(nvnTextureGetSamples) { RET(TEX->samples); }
NVN(nvnTextureGetSwizzle) { for (int i = 0; i < 4; i++) *(uint32_t *)AP(1 + i) = TEX->swizzle[i]; }
NVN(nvnTextureGetDepthStencilMode) { RET(TEX->ds_mode); }
NVN(nvnTextureGetStride) { RET(TEX->stride); }
NVN(nvnTextureGetTextureAddress) { RET(TEX->addr); }
// The guest pool object the texture was made in. One game lays textures over a render target's storage by
// asking the target for it: SetStorage(builder, GetMemoryPool(target), GetMemoryOffset(target) + n) - one object per
// dynamic-resolution step (501 for each screen target) and targets that share another target's memory. With 0 here
// they had a pool offset and no pool: no address, so none of the texture rules that go by storage saw them.
NVN(nvnTextureGetMemoryPool) { RET(TEX->pool_obj); }
NVN(nvnTextureGetMemoryOffset) { RET(TEX->pool_offset); }
NVN(nvnTextureGetStorageSize) {
    NvnTexture *t = TEX;
    RET(t->target == 10 ? (uint64_t)t->width * t->layout.fmt->bpb
        : nvn_flags_linear(t->flags) ? t->stride * t->height : nvn_tex_storage_size(&t->layout, t->samples, (t->flags & (GFXHOST_TEXFLAG_BH2 | GFXHOST_TEXFLAG_NOPAD)) != 0));
}
NVN(nvnTextureGetDebugID) { RET(TEX->debug_id); }
NVN(nvnTextureGetViewOffset) { RET(0); }
NVN(nvnTextureGetStorageClass) { RET(0); }
NVN(nvnTextureGetRawStorageClass) { RET(0); }
NVN(nvnTextureGetSparseTileLayout) { RET(0); }
NVN(nvnTextureGetZCullStorageSize) { RET(zcull_storage_size()); }
// NXGLUE_DEBUG_TUNE=tex_compare (tex_compare_mode; default 2). One game: agl re-registers a texture into a new pool
// slot unless it compares equal to its kept byte copy, so identity alone moved the fresnel LUTs to new slots each time
// they were updated, while display lists recorded at load kept binding the old slots (which the game then handed to
// its per-frame render targets).
// Equal by state, two host textures: on the console the game now keeps its pool slot, which names memory, so the
// slots that name the older texture take the newer one (as a registration of the newer one there would).
extern NvnDescPool *g_texture_pools[64];
static void slot_ref_add(NvnTexture *t, NvnTexEntry *e);
static void slot_ref_del(NvnTexture *t, NvnTexEntry *e);
static void tex_compare_retarget(uint64_t a, uint64_t b) {
    uint64_t newer = TEX_SERIAL(a) >= TEX_SERIAL(b) ? a : b, older = newer == a ? b : a;
    NvnTexture *to = nvn_tex_of(newer), *from = HOST(NvnTexture, older);
    uint64_t from_id = TEX_SERIAL(older);
    if (!to || to == from) return;
    NvnTexture *gone = NULL;
    int n = 0;
    pthread_mutex_lock(&g_pool_lock);
    for (int p = 0; p < 64; p++) {
        NvnDescPool *d = g_texture_pools[p];
        if (!d) continue;
        NvnTexEntry *ents = (NvnTexEntry *)d->entries;
        for (int i = 0; i < d->count; i++)
            if (from && ents[i].tex == from && from->debug_id == from_id) {  // (an entry holds a live texture: safe to read)
                slot_ref_del(from, &ents[i]);
                ents[i].tex = to, to->pool_refs++, slot_ref_add(to, &ents[i]), n++;
                if (from->pool_refs && !--from->pool_refs && from->slot_zombie && kept_remove(from)) gone = from;
            }
    }
    pthread_mutex_unlock(&g_pool_lock);
    if (gone) tex_end(gone);   // (only while still kept: one already ended waits for the render thread)
    static _Atomic long nlog;
    if (n && nlog++ < 4)
        LOG("[nvn] texture compare equal by state: %d pool slot(s) of %p now name %p (%ux%u fmt %#x)\n", n, (void *)from,
            (void *)to, to->width, to->height, to->format);
}
NVN(nvnTextureCompare) {  // a32: pp
    static int by_state = -1;
    if (by_state < 0) by_state = tex_compare_mode();
    if (A(0) == A(1)) { RET(1); return; }
    bool eq = by_state && A(0) && A(1) && TEX_STATE(A(0)) && TEX_STATE(A(0)) == TEX_STATE(A(1));
    if (eq && by_state == 2) { NvnTexture *t0 = nvn_tex_of(A(0)); eq = t0 && t0->target == 0; }  // (=2, test: 1D only)
    if (eq) tex_compare_retarget(A(0), A(1));
    RET(eq);
}
NVN(nvnTextureFlushTexels) { (void)c; }
NVN(nvnTextureInvalidateTexels) { (void)c; }

// Texture views: the guest object's 16-byte packing (nvn.h, nvn_view_load); nothing is written past byte 15
#define TV(T, off) G(T, A(0), off)
NVN(nvnTextureViewSetDefaults) { memset(AP(0), 0, NVN_TEXVIEW_GUEST_SIZE); }
NVN(nvnTextureViewSetLevels) { TV(uint8_t, 0) |= 1; TV(uint8_t, 3) = (uint8_t)A(1); TV(uint8_t, 4) = (uint8_t)A(2); }
NVN(nvnTextureViewSetLayers) { TV(uint8_t, 0) |= 2; TV(uint16_t, 6) = (uint16_t)A(1); TV(uint16_t, 8) = (uint16_t)A(2); }
NVN(nvnTextureViewSetFormat) { TV(uint8_t, 0) |= 4; TV(uint32_t, 12) = (uint32_t)A(1); }
NVN(nvnTextureViewSetSwizzle) {  // a32: pwwww
    TV(uint8_t, 0) |= 8;
    TV(uint16_t, 10) = (uint16_t)((A(1) & 0xF) | (A(2) & 0xF) << 4 | (A(3) & 0xF) << 8 | (A(4) & 0xF) << 12);
}
NVN(nvnTextureViewSetDepthStencilMode) { TV(uint8_t, 0) |= 16; TV(uint8_t, 1) = (uint8_t)A(1); stencil_mode_note((uint8_t)A(1), "texture view"); }
NVN(nvnTextureViewSetTarget) { TV(uint8_t, 0) |= 32; TV(uint8_t, 2) = (uint8_t)A(1); }
NVN(nvnTextureViewGetLevels) { *(int32_t *)AP(1) = TV(uint8_t, 3); *(int32_t *)AP(2) = TV(uint8_t, 4); RET(TV(uint8_t, 0) & 1); }
NVN(nvnTextureViewGetLayers) { *(int32_t *)AP(1) = TV(uint16_t, 6); *(int32_t *)AP(2) = TV(uint16_t, 8); RET(!!(TV(uint8_t, 0) & 2)); }
NVN(nvnTextureViewGetFormat) { *(uint32_t *)AP(1) = TV(uint32_t, 12); RET(!!(TV(uint8_t, 0) & 4)); }
NVN(nvnTextureViewGetSwizzle) {
    uint16_t s = TV(uint16_t, 10);
    for (int i = 0; i < 4; i++) *(uint32_t *)AP(1 + i) = (s >> (4 * i)) & 0xF;
    RET(!!(TV(uint8_t, 0) & 8));
}
NVN(nvnTextureViewGetDepthStencilMode) { *(uint32_t *)AP(1) = TV(uint8_t, 1); RET(!!(TV(uint8_t, 0) & 16)); }
NVN(nvnTextureViewGetTarget) { *(uint32_t *)AP(1) = TV(uint8_t, 2); RET(!!(TV(uint8_t, 0) & 32)); }
NVN(nvnTextureViewCompare) { RET(memcmp(AP(0), AP(1), NVN_TEXVIEW_GUEST_SIZE) == 0); }

// One level slice's texels from tightly packed linear data: the whole slice swizzled in place, or (a part of it) the
// slice read back to linear, the rectangle copied in, and the slice swizzled again.
static void write_texels_slice(NvnTexture *t, uint8_t *dst, const LevelLayout *l, uint32_t d, uint32_t x0, uint32_t y0,
                               uint32_t z0, uint32_t w, uint32_t h, uint32_t n, const uint8_t *src) {
    uint32_t bpb = t->layout.fmt->bpb;
    if (x0 == 0 && y0 == 0 && z0 == 0 && w == l->wb && h == l->hb && n == d) {
        tegra_swizzle(src, dst, l->wb, l->hb, d, bpb, l->block_height_log2, l->block_depth_log2);
        return;
    }
    uint64_t row = (uint64_t)l->wb * bpb;
    uint8_t *tmp = malloc(row * l->hb * d);
    if (!tmp) return;
    tegra_deswizzle(dst, tmp, l->wb, l->hb, d, bpb, l->block_height_log2, l->block_depth_log2);
    for (uint32_t z = 0; z < n; z++)
        for (uint32_t y = 0; y < h; y++)
            memcpy(tmp + ((uint64_t)(z0 + z) * l->hb + y0 + y) * row + (uint64_t)x0 * bpb,
                   src + ((uint64_t)z * h + y) * w * bpb, (size_t)w * bpb);
    tegra_swizzle(tmp, dst, l->wb, l->hb, d, bpb, l->block_height_log2, l->block_depth_log2);
    free(tmp);
}

NVN(nvnTextureWriteTexels) {
    // (texture, view, region, data) -- linear data into block-linear storage. The view picks the level and the first
    // layer; region = xoffset, yoffset, zoffset, width, height, depth (z: the 3D slice, or the layer of an array).
    NvnTexture *t = HOST(NvnTexture, A(0));
    const int32_t *r = AP(2);
    if (!t || !r || r[3] <= 0 || r[4] <= 0) return;
    uint32_t level = 0, layer = 0;
    if (A(1)) {
        NvnTextureView vv, *v = &vv;
        nvn_view_load(v, AP(1));
        if (v->setmask & 1) level = v->base_level;
        if (v->setmask & 2) layer = v->min_layer;
    }
    const FormatInfo *f = t->layout.fmt;
    LevelLayout l = tegra_level(&t->layout, level);
    if (level == 0 && layer == 0 && r[0] == 0 && r[1] == 0 && (uint32_t)r[3] == t->width && (uint32_t)r[4] == t->height &&
        nvn_flags_linear(t->flags) && t->stride) {  // (pitch storage: the rows as they are, `stride` apart)
        { extern void vk_tex3d_log(const NvnTexture *, const char *, const void *, uint64_t); vk_tex3d_log(t, "WriteTexels", AP(3), (uint64_t)l.wb * l.hb * f->bpb); }
        uint64_t row = (uint64_t)l.wb * f->bpb;
        for (uint32_t y = 0; y < l.hb; y++)
            memcpy((uint8_t *)(uintptr_t)t->addr + (uint64_t)y * t->stride, (const uint8_t *)AP(3) + y * row, row);
        backend_pool_written(t->addr, t->stride * l.hb);
        return;
    }
    uint32_t bw = f->bw ? f->bw : 1, bh = f->bh ? f->bh : 1, n = r[5] > 0 ? (uint32_t)r[5] : 1;
    uint32_t x0 = (uint32_t)r[0] / bw, y0 = (uint32_t)r[1] / bh, w = ((uint32_t)r[3] + bw - 1) / bw,
             h = ((uint32_t)r[4] + bh - 1) / bh, z0 = r[2] > 0 ? (uint32_t)r[2] : 0;
    if (x0 >= l.wb || y0 >= l.hb) return;
    if (w > l.wb - x0) w = l.wb - x0;
    if (h > l.hb - y0) h = l.hb - y0;
    { extern void vk_tex3d_log(const NvnTexture *, const char *, const void *, uint64_t); vk_tex3d_log(t, "WriteTexels", AP(3), (uint64_t)w * h * n * f->bpb); }
    uint8_t *tex = (uint8_t *)(uintptr_t)t->addr;
    const uint8_t *src = AP(3);
    uint64_t lsize = tegra_layer_size(&t->layout);
    if (t->layout.depth > 1) {  // 3D: one slice with depth
        uint32_t d = l.d ? l.d : 1;
        if (z0 >= d) return;
        if (n > d - z0) n = d - z0;
        write_texels_slice(t, tex + layer * lsize + l.offset, &l, d, x0, y0, z0, w, h, n, src);
    } else {  // 2D (array): one layer per z
        uint32_t layers = t->layout.layers ? t->layout.layers : 1;
        for (uint32_t i = 0; i < n && layer + z0 + i < layers; i++)
            write_texels_slice(t, tex + (layer + z0 + i) * lsize + l.offset, &l, 1, x0, y0, 0, w, h, 1,
                               src + (uint64_t)i * w * h * f->bpb);
    }
    backend_pool_written(t->addr, tegra_total_size(&t->layout));
}
NVN(nvnTextureWriteTexelsStrided) { LOG("[nvn] WriteTexelsStrided not implemented\n"); (void)c; }
NVN(nvnTextureReadTexels) { LOG("[nvn] ReadTexels not implemented\n"); (void)c; }
NVN(nvnTextureReadTexelsStrided) { (void)c; }

// ================================================================== samplers
// SamplerBuilder: device@0 then a packed NvnSamplerBState at 8 (48 bytes in all: an ILP32 guest's builder is 64)
typedef struct {
    uint8_t min_filter, mag_filter, wrap[3], compare_mode, compare_func, reduction;
    float lod_min, lod_max, lod_bias, max_aniso;
    float border[4];
} NvnSamplerBState;
_Static_assert(8 + sizeof(NvnSamplerBState) <= 64, "sampler builder state fits an ILP32 guest's builder");
#define SD ((NvnSamplerBState *)(AP(0) + 8))
static NvnSamplerDesc sampler_desc_of_builder(const void *builder) {
    const NvnSamplerBState *b = (const NvnSamplerBState *)((const uint8_t *)builder + 8);
    NvnSamplerDesc d;
    memset(&d, 0, sizeof d);
    d.min_filter = b->min_filter; d.mag_filter = b->mag_filter;
    for (int i = 0; i < 3; i++) d.wrap[i] = b->wrap[i];
    d.compare_mode = b->compare_mode; d.compare_func = b->compare_func; d.reduction = b->reduction;
    d.lod_min = b->lod_min; d.lod_max = b->lod_max; d.lod_bias = b->lod_bias; d.max_aniso = b->max_aniso;
    memcpy(d.border, b->border, sizeof d.border);
    return d;
}
NVN(nvnSamplerBuilderSetDevice) { G(uint64_t, A(0), 0) = A(1); }  // a32: pp
NVN(nvnSamplerBuilderSetDefaults) {
    NvnSamplerBState *d = SD;
    memset(d, 0, sizeof *d);
    d->min_filter = 0; d->mag_filter = 0;
    d->wrap[0] = d->wrap[1] = d->wrap[2] = 1;  // REPEAT
    d->lod_min = 0; d->lod_max = 1000.0f; d->max_aniso = 1.0f;
    d->compare_func = 4;
}
NVN(nvnSamplerBuilderSetMinMagFilter) { SD->min_filter = (uint32_t)A(1); SD->mag_filter = (uint32_t)A(2); }
NVN(nvnSamplerBuilderSetWrapMode) { SD->wrap[0] = (uint32_t)A(1); SD->wrap[1] = (uint32_t)A(2); SD->wrap[2] = (uint32_t)A(3); }
NVN(nvnSamplerBuilderSetLodClamp) { SD->lod_min = AF(0); SD->lod_max = AF(1); }
NVN(nvnSamplerBuilderSetLodBias) { SD->lod_bias = AF(0); }
NVN(nvnSamplerBuilderSetCompare) { SD->compare_mode = (uint32_t)A(1); SD->compare_func = (uint32_t)A(2); }
NVN(nvnSamplerBuilderSetBorderColor) { memcpy(SD->border, AP(1), 16); }
NVN(nvnSamplerBuilderSetBorderColori) { memcpy(SD->border, AP(1), 16); }
NVN(nvnSamplerBuilderSetBorderColorui) { memcpy(SD->border, AP(1), 16); }
NVN(nvnSamplerBuilderSetMaxAnisotropy) { SD->max_aniso = AF(0); }
NVN(nvnSamplerBuilderSetReductionFilter) { SD->reduction = (uint32_t)A(1); }
NVN(nvnSamplerBuilderSetLodSnap) { (void)c; }
NVN(nvnSamplerBuilderGetDevice) { RET(G(uint64_t, A(0), 0)); }
NVN(nvnSamplerBuilderGetMinMagFilter) { *(uint32_t *)AP(1) = SD->min_filter; *(uint32_t *)AP(2) = SD->mag_filter; }
NVN(nvnSamplerBuilderGetWrapMode) { for (int i = 0; i < 3; i++) *(uint32_t *)AP(1 + i) = SD->wrap[i]; }
NVN(nvnSamplerBuilderGetLodClamp) { *(float *)AP(1) = SD->lod_min; *(float *)AP(2) = SD->lod_max; }
NVN(nvnSamplerBuilderGetLodBias) { RETF(SD->lod_bias); }
NVN(nvnSamplerBuilderGetCompare) { *(uint32_t *)AP(1) = SD->compare_mode; *(uint32_t *)AP(2) = SD->compare_func; }
NVN(nvnSamplerBuilderGetBorderColor) { memcpy(AP(1), SD->border, 16); }
NVN(nvnSamplerBuilderGetBorderColori) { memcpy(AP(1), SD->border, 16); }
NVN(nvnSamplerBuilderGetBorderColorui) { memcpy(AP(1), SD->border, 16); }
NVN(nvnSamplerBuilderGetMaxAnisotropy) { RETF(SD->max_aniso); }
NVN(nvnSamplerBuilderGetReductionFilter) { RET(SD->reduction); }
NVN(nvnSamplerBuilderGetLodSnap) { RETF(0); }

// Sampler objects (96 bytes of guest memory) keep their state inline, at 8 (word 0: SAMPLER_LIVE while initialized), not
// behind a host pointer. On the Switch a sampler object is its descriptor, and games copy it by value: One game
// keeps samplers in a cache whose slots it compares (nvnSamplerCompare, without its lock) and re-registers, with copies
// that outlive the object they came from. A host pointer in the object left those copies naming a freed NvnSamplerDesc:
// compare read freed memory (Windows: an access violation in memcmp, 3 of 3 runs on a UHD 630 mini PC with NXGLUE_DEBUG_LOG=prof and
// window shots), RegisterSampler copied a freed state into the pool. Inline state is copied with the object.
// [sampler-inline begin]
#define SAMPLER_LIVE 0x31504d53u  // ("SMP1")
_Static_assert(sizeof(NvnSamplerBState) == 40, "no padding: nvnSamplerCompare memcmps it");
_Static_assert(8 + sizeof(NvnSamplerBState) <= 64, "packed sampler state must fit after word 0 (ILP32: 64 bytes)");
NVN(nvnSamplerInitialize) {
    // (an A32 port, r2: the packed builder state, 48 bytes, not a whole NvnSamplerDesc: 8 + 72 would not fit an ILP32
    // guest's sampler object if it is the builder's 64 bytes; RegisterSampler expands it like a builder)
    memcpy(&G(NvnSamplerBState, A(0), 8), AP(1) + 8, sizeof(NvnSamplerBState));
    G(uint64_t, A(0), 0) = SAMPLER_LIVE;
    RET(1);
}
NVN(nvnSamplerFinalize) { G(uint64_t, A(0), 0) = 0; }
// (by the state, without the backend handle: that is the pool entry's, never the object's)
NVN(nvnSamplerCompare) { RET(memcmp(&G(NvnSamplerBState, A(0), 8), &G(NvnSamplerBState, A(1), 8), sizeof(NvnSamplerBState)) == 0); }
// [sampler-inline end]
NVN(nvnSamplerSetDebugLabel) { (void)c; }
#define SMP (&G(NvnSamplerBState, A(0), 8))
NVN(nvnSamplerGetMinMagFilter) { *(uint32_t *)AP(1) = SMP->min_filter; *(uint32_t *)AP(2) = SMP->mag_filter; }
NVN(nvnSamplerGetWrapMode) { for (int i = 0; i < 3; i++) *(uint32_t *)AP(1 + i) = SMP->wrap[i]; }
NVN(nvnSamplerGetLodClamp) { *(float *)AP(1) = SMP->lod_min; *(float *)AP(2) = SMP->lod_max; }
NVN(nvnSamplerGetLodBias) { RETF(SMP->lod_bias); }
NVN(nvnSamplerGetCompare) { *(uint32_t *)AP(1) = SMP->compare_mode; *(uint32_t *)AP(2) = SMP->compare_func; }
NVN(nvnSamplerGetBorderColor) { memcpy(AP(1), SMP->border, 16); }
NVN(nvnSamplerGetBorderColori) { memcpy(AP(1), SMP->border, 16); }
NVN(nvnSamplerGetBorderColorui) { memcpy(AP(1), SMP->border, 16); }
NVN(nvnSamplerGetMaxAnisotropy) { RETF(SMP->max_aniso); }
NVN(nvnSamplerGetReductionFilter) { RET(SMP->reduction); }
NVN(nvnSamplerGetDebugID) { RET(A(0)); }  // a32: p

// ================================================================== descriptor pools
NvnDescPool *g_texture_pools[64], *g_sampler_pools[64];
// (g_pool_lock) The texture pools of g_texture_pools by where their entries are, sorted: which pool (and slot) a
// texture's slot_ref entry is in, by a binary search. An entry in none (a pool past the 64th, a frame copy) is one the
// registry walk never emptied either.
static struct { uintptr_t lo, hi; NvnDescPool *d; } tp_by_ents[64];
static int n_tp_by_ents;
static void tp_by_ents_add(NvnDescPool *d) {
    uintptr_t lo = (uintptr_t)d->entries, hi = lo + (size_t)d->count * sizeof(NvnTexEntry);
    int at = n_tp_by_ents;
    while (at && tp_by_ents[at - 1].lo > lo) { tp_by_ents[at] = tp_by_ents[at - 1]; at--; }
    tp_by_ents[at].lo = lo, tp_by_ents[at].hi = hi, tp_by_ents[at].d = d;
    n_tp_by_ents++;
}
static NvnDescPool *tp_of_entry(const NvnTexEntry *e, int *slot) {
    uintptr_t a = (uintptr_t)e;
    int lo = 0, hi = n_tp_by_ents - 1, k = -1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (tp_by_ents[m].lo <= a) k = m, lo = m + 1; else hi = m - 1;
    }
    if (k < 0 || a >= tp_by_ents[k].hi) return NULL;
    *slot = (int)((a - tp_by_ents[k].lo) / sizeof(NvnTexEntry));
    return tp_by_ents[k].d;
}
// (g_pool_lock) slot_ref bookkeeping: every place that makes an entry name a texture, or stop naming it, calls these.
static void slot_ref_add(NvnTexture *t, NvnTexEntry *e) {
    if (!t || t->slot_ref_ovf) return;
    if (t->nslot_ref < (int)(sizeof t->slot_ref / sizeof t->slot_ref[0])) t->slot_ref[t->nslot_ref++] = e;
    else t->slot_ref_ovf = true;
}
static void slot_ref_del(NvnTexture *t, NvnTexEntry *e) {
    if (!t) return;
    for (int i = 0; i < t->nslot_ref; i++)
        if (t->slot_ref[i] == e) { t->slot_ref[i] = t->slot_ref[--t->nslot_ref]; return; }
}
// NXGLUE_DEBUG_TEST=texref_check=1 (debug, tests): after a finalize emptied a texture's slots through slot_ref, the old walk of
// every pool slot looks for one still naming it: FATAL if there is one.
static int texref_check(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:texref_check"); on = e && atoi(e) != 0; }
    return on;
}
bool nvn_texref_check(void) { return texref_check(); }  // (pool.c: the same cross-check of its slot-list lookups)
// (pool.c vk_pool_tex_rows_dirty) the texture pool entries that name t, from its slot list (at most max, copied under
// g_pool_lock): their count, or -1 when the list overflowed (slot_ref_ovf) or holds more than max - the caller walks
// the pools as before then.
int nvn_tex_slot_entries(const NvnTexture *t, NvnTexEntry **out, int max) {
    pthread_mutex_lock(&g_pool_lock);
    int n = t->slot_ref_ovf || t->nslot_ref > max ? -1 : t->nslot_ref;
    for (int i = 0; i < n; i++) out[i] = t->slot_ref[i];
    pthread_mutex_unlock(&g_pool_lock);
    return n;
}
// Texture pool registrations (the game's threads) and the emptying of a finalized texture's slots (the render thread
// when it's on: nvn_texture_destroy) both change entries and pool_refs: this lock keeps them from crossing. (Reads by
// the translation take no lock: the game doesn't change a slot that queued work still uses before its fence, as on
// the Switch, and the emptying runs on the translating thread itself.)
GFXHOST_ON_RESET(desc_pools_reset) {
    memset(g_texture_pools, 0, sizeof g_texture_pools); memset(g_sampler_pools, 0, sizeof g_sampler_pools);
    n_tp_by_ents = 0;
}

static NvnDescPool *desc_pool_init(uint64_t guest, uint64_t pool, uint64_t off, int count, size_t entry, NvnDescPool **reg) {
    if (pool && HOST(NvnPool, pool)) gfxhost__region_use(HOST(NvnPool, pool)->storage + off, RGN_USE_DESCRIPTOR);
    NvnDescPool *d = calloc(1, sizeof *d);
    d->addr = HOST(NvnPool, pool)->storage + off;
    d->count = count;
    d->entries = calloc(count, entry);
    SET_HOST(guest, d);
    G(uint64_t, guest, 8) = pool;
    G(uint64_t, guest, 16) = off;
    G(uint32_t, guest, 24) = (uint32_t)count;
    pthread_mutex_lock(&g_pool_lock);  // (pool_entries_forget walks the registry)
    for (int i = 0; i < 64; i++) if (!reg[i]) { reg[i] = d; if (reg == g_texture_pools) tp_by_ents_add(d); break; }
    pthread_mutex_unlock(&g_pool_lock);
    return d;
}

NVN(nvnTexturePoolInitialize) {  // a32: ppsw
    desc_pool_init(A(0), A(1), AS(2), (int)A(3), sizeof(NvnTexEntry), g_texture_pools);
    RET(1);
}
NVN(nvnTexturePoolFinalize) { (void)c; }
NVN(nvnTexturePoolSetDebugLabel) { (void)c; }
NVN(nvnTexturePoolGetMemoryPool) { RET(G(uint64_t, A(0), 8)); }
NVN(nvnTexturePoolGetMemoryOffset) { RET(G(uint64_t, A(0), 16)); }
NVN(nvnTexturePoolGetSize) { RET(G(uint32_t, A(0), 24)); }
static void register_texture(GfxhostArgs *c) {
    NvnDescPool *d = HOST(NvnDescPool, A(0));
    int id = (int)A(1);
    if (id < 0 || id >= d->count) return;
    NvnTexEntry *e = &((NvnTexEntry *)d->entries)[id];
    {   // NXGLUE_DEBUG_LOG=log_tic=<id>: every registration into that texture pool slot (debugging)
        static long tic = -2;  // (NXGLUE_DEBUG_LOG=log_tic=1d: every registration of a 1D texture, any slot)
        static int all1d, all;  // (=all: every registration)
        if (tic == -2) { const char *v = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_tic"); tic = v ? atol(v) : -1; all1d = v && !strcmp(v, "1d"); all = v && !strcmp(v, "all"); }
        NvnTexture *t = (tic == id || all1d || all) && A(2) ? nvn_tex_of(A(2)) : NULL;
        if (tic == id || all || (all1d && t && t->target == 0)) {
            extern uint64_t vk_frame_counter(void);
            char bt[160] = "";  // (NXGLUE_DEBUG_LOG=log_tic_bt=1: the guest x29 frame chain, return addresses, for tools/sym.py)
            static int wbt = -1;
            if (wbt < 0) wbt = gfxhost__env_on("NXGLUE_DEBUG_LOG:log_tic_bt", 0);
            if (wbt) {
                uint64_t fp = c->fp; int n = 0;
                const uint64_t align = gfxhost__guest_ilp32 ? 3 : 7;  // (frame record {fp, lr}, 4-byte for ILP32)
                for (int k = 0; k < 8 && fp && gfxhost__in_guest(fp) && gfxhost__in_guest(fp + 15) && !(fp & align); k++) {
                    const void *rec = (const void *)(uintptr_t)fp;
                    n += snprintf(bt + n, sizeof bt - n, " %llx", (unsigned long long)gfxhost__guest_ptr_at(rec, 1));
                    fp = gfxhost__guest_ptr_at(rec, 0);
                }
            }
            LOG("[tic] pool %p frame %llu: slot %d <- %p %ux%u fmt %#x target %u obj %llx view %d (was %p, dead fmt %#x) lr %llx%s%s\n",
                (void *)d, (unsigned long long)vk_frame_counter(), id, (void *)t, t ? t->width : 0, t ? t->height : 0, t ? t->format : 0,
                t ? t->target : 0, (unsigned long long)A(2), A(3) != 0, (void *)e->tex, e->dead_format ? e->dead_format - 1 : 0,
                (unsigned long long)c->lr, wbt ? " bt" : "", bt);
        }
    }
    NvnTexture *reg = A(2) ? nvn_tex_of(A(2)) : NULL;  // (before g_pool_lock: nvn_tex_of may take it)
    pthread_mutex_lock(&g_pool_lock);
    NvnTexture *gone = NULL;   // (a kept texture whose last slot now names something else; not one already ended)
    slot_ref_del(e->tex, e);
    if (e->tex && e->tex->pool_refs && !--e->tex->pool_refs && e->tex->slot_zombie && e->tex != reg && kept_remove(e->tex))
        gone = e->tex;
    e->tex = reg;
    if (e->tex) e->tex->pool_refs++;
    slot_ref_add(e->tex, e);
    e->dead_format = 0;
    e->has_view = A(3) != 0;
    if (e->has_view) nvn_view_load(&e->view, AP(3));
    if (e->has_view) nvn_texture_note_view(e->tex, &e->view);
    backend_pool_entry(d, id, false);  // (pool lookups: vulkan/pool.c)
    pthread_mutex_unlock(&g_pool_lock);
    if (gone) tex_end(gone);
}

// A finalized texture can stay registered: the game frees a room's textures on a level / room change and leaves
// their pool slots as they are until it registers something else there, and a draw can still name such a slot.
// Entries held its NvnTexture pointer, so the next texture allocated at the same address (another format) got the
// old entry's view: a BC4 / BC5 / BC1 texture viewed as RGBA8 or the reverse, a Metal assertion that stopped the
// game (about 1 in 6 long dungeon runs). Those entries are emptied (sampled as nothing, like an unregistered slot).
static void slot_forget(NvnDescPool *d, int i, NvnTexture *t) {   // (g_pool_lock)
    NvnTexEntry *e = &((NvnTexEntry *)d->entries)[i];
    e->tex = NULL;   // (the view stays: a revival needs the same format, nvn_slot_revive)
    e->dead_format = t->format + 1;
    e->dead_pool = t->pool, e->dead_addr = t->addr, e->dead_w = t->width, e->dead_h = t->height;
    backend_pool_entry(d, i, false);
    t->pool_refs--;
}
static int slots_scan_forget(NvnTexture *t, bool forget) {   // (g_pool_lock) the old walk: every slot of every pool
    int n = 0;
    for (int p = 0; p < 64 && t->pool_refs; p++) {
        NvnDescPool *d = g_texture_pools[p];
        if (!d) continue;
        NvnTexEntry *ents = (NvnTexEntry *)d->entries;
        for (int i = 0; i < d->count && t->pool_refs; i++)
            if (ents[i].tex == t) { if (forget) slot_forget(d, i, t); n++; }
    }
    return n;
}
static void pool_entries_forget(NvnTexture *t) {
    pthread_mutex_lock(&g_pool_lock);
    if (!t->pool_refs) { t->nslot_ref = 0; pthread_mutex_unlock(&g_pool_lock); return; }
    int n = 0;
    if (t->slot_ref_ovf) n = slots_scan_forget(t, true);
    else {   // (only the entries that name it; one in no registered pool stays, as the walk left it)
        for (int k = 0; k < t->nslot_ref && t->pool_refs; k++) {
            NvnTexEntry *e = t->slot_ref[k];
            int i;
            NvnDescPool *d = e->tex == t ? tp_of_entry(e, &i) : NULL;
            if (d) slot_forget(d, i, t), n++;
        }
        if (texref_check() && t->pool_refs && slots_scan_forget(t, false))
            FATAL("[nvn] NXGLUE_DEBUG_TEST=texref_check: texture %p %ux%u fmt %#x still in %d texture pool slot(s) its slot list missed\n",
                  (void *)t, t->width, t->height, t->format, slots_scan_forget(t, false));
    }
    t->nslot_ref = 0;
    pthread_mutex_unlock(&g_pool_lock);
    static int nlog;
    if (n && nlog++ < 8)
        LOG("[nvn] texture %ux%u fmt %#x finalized while in %d texture pool slot(s): emptied%s\n", t->width, t->height,
            t->format, n, nlog == 8 ? " (further ones not logged)" : "");
}
// Live textures by the memory they use (g_pool_lock): a texture pool slot names memory on the console, not an object.
// A slot whose texture ended is sampled again (nvn_slot_revive): the live texture made since in the same memory with
// the same format and size takes the slot back - one game makes its render targets again every frame in the same
// pool memory and finalizes the old objects before the command buffers that sample them are submitted. (With
// textures.c's image heirs the new texture holds the old one's contents until it is drawn into.)
#define MEM_BUCKETS 4096
// (R0: chained through the textures, mem_next / mem_pprev: no node allocated, unlinked in O(1))
static NvnTexture *mem_b[MEM_BUCKETS];
static uint64_t slot_revives;
static size_t mem_hash(const NvnPool *p, uint64_t a) { return (size_t)(((uintptr_t)p ^ (a >> 8)) * 0x9E3779B97F4A7C15ull >> 52) % MEM_BUCKETS; }
static void mem_add(NvnTexture *t) {
    pthread_mutex_lock(&g_pool_lock);
    NvnTexture **b = &mem_b[mem_hash(t->pool, t->addr)];
    t->mem_next = *b, t->mem_pprev = b;
    if (*b) (*b)->mem_pprev = &t->mem_next;
    *b = t;
    pthread_mutex_unlock(&g_pool_lock);
}
static void mem_del(NvnTexture *t) {
    pthread_mutex_lock(&g_pool_lock);
    if (t->mem_pprev) {
        *t->mem_pprev = t->mem_next;
        if (t->mem_next) t->mem_next->mem_pprev = t->mem_pprev;
        t->mem_next = NULL, t->mem_pprev = NULL;
    }
    pthread_mutex_unlock(&g_pool_lock);
}
// Two live texture objects over the same memory with the same shape (pool, address, format, target, size, levels,
// samples, stride and layout size) are one texture on the console: what is drawn through one is sampled through the
// other. One game (11-12) renders its 64x36 sky colour target through one object and samples it
// through another made over the same memory; with an image per object the sampled one was never written (black sky)
// and, elsewhere, sampled objects read uninitialised images (per-run noise). The backend then gives such a texture the
// live twin's image (textures.c tex_backend); NXGLUE_DEBUG_FEATURE=tex_twins=0: off.
NvnTexture *nvn_tex_live_twin(const NvnTexture *t) {
    if (!t->addr) return NULL;
    uint64_t size = tegra_total_size(&t->layout);
    NvnTexture *got = NULL;
    pthread_mutex_lock(&g_pool_lock);
    for (NvnTexture *o = mem_b[mem_hash(t->pool, t->addr)]; o; o = o->mem_next) {
        if (o == t || o->ended || !o->backend || o->pool != t->pool || o->addr != t->addr) continue;
        if (o->format != t->format || o->target != t->target || o->width != t->width || o->height != t->height ||
            o->depth != t->depth || o->levels != t->levels || o->samples != t->samples || o->stride != t->stride ||
            tegra_total_size(&o->layout) != size)
            continue;
        if (!got || o->debug_id > got->debug_id) got = o;
    }
    pthread_mutex_unlock(&g_pool_lock);
    return got;
}
// The other live texture objects over t's memory with t's format, target (2D), depth, levels, samples and row stride
// but another size: fn(o, u) for each, under the pool lock (fn takes no lock). One game (11-30) makes each render
// target once per dynamic-resolution step, every object over the same memory, from its full size down; it draws the
// scene through a step object, reads it back through the same step object, and its composite passes write the
// full-size one. With an image per object the steps were separate textures and the scene went dark at every size
// below full. textures.c tex_backend gives them one image, each object's contents its top-left part
// (NXGLUE_DEBUG_FEATURE=tex_size_alias=0: off).
void nvn_tex_size_aliases(const NvnTexture *t, void (*fn)(NvnTexture *o, void *u), void *u) {
    if (!t->addr || t->target != 1 || !t->width || !t->height) return;
    pthread_mutex_lock(&g_pool_lock);
    for (NvnTexture *o = mem_b[mem_hash(t->pool, t->addr)]; o; o = o->mem_next) {
        if (o == t || o->ended || o->pool != t->pool || o->addr != t->addr) continue;
        if (o->format != t->format || o->target != t->target || o->depth != t->depth || o->levels != t->levels ||
            o->samples != t->samples || o->stride != t->stride || (o->width == t->width && o->height == t->height))
            continue;
        fn(o, u);
    }
    pthread_mutex_unlock(&g_pool_lock);
}
// (diagnostic, NXGLUE_DEBUG_LOG=log_size_alias=<n>) other live objects over t's memory with another shape: logged when t gets
// an image of its own
void nvn_tex_log_overlaps(const NvnTexture *t) {
    static long left = -1;
    if (left < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_size_alias"); left = e ? atol(e) : 0; }
    if (left <= 0 || !t->addr) return;
    pthread_mutex_lock(&g_pool_lock);
    int nolive = 0, shown = 0;
    for (NvnTexture *o = mem_b[mem_hash(t->pool, t->addr)]; o && left > 0; o = o->mem_next) {
        if (o == t || o->ended || o->pool != t->pool || o->addr != t->addr) continue;
        if (!o->backend) { nolive++; continue; }
        if (shown++ >= 4) continue;
        left--;
        LOG("[sizealias] new %p id %llu %ux%u fmt %#x tg %u lv %u fl %#x st %llu sz %llu bh %u | live %p id %llu %ux%u fmt %#x tg %u lv %u fl %#x st %llu sz %llu bh %u img %p at %#llx\n",
            (void *)t, (unsigned long long)t->debug_id, t->width, t->height, t->format, t->target, t->levels, t->flags,
            (unsigned long long)t->stride, (unsigned long long)tegra_total_size(&t->layout), t->layout.block_height_log2,
            (void *)o, (unsigned long long)o->debug_id, o->width, o->height, o->format, o->target, o->levels, o->flags,
            (unsigned long long)o->stride, (unsigned long long)tegra_total_size(&o->layout), o->layout.block_height_log2,
            o->backend, (unsigned long long)t->addr);
    }
    if (nolive && left > 0) { left--; LOG("[sizealias] new %p id %llu %ux%u: %d more objects there without an image, %d with\n", (void *)t, (unsigned long long)t->debug_id, t->width, t->height, nolive, shown); }
    pthread_mutex_unlock(&g_pool_lock);
}
static NvnTexture *tex_by_state(uint64_t obj) {
    static int on = -1;
    if (on < 0) on = tex_compare_mode() != 0;
    uint64_t st = TEX_STATE(obj), addr = TEX_ADDR(obj);
    NvnPool *pool = (NvnPool *)(uintptr_t)TEX_POOL(obj);
    if (!on || !st) return NULL;
    NvnTexture *got = NULL;
    pthread_mutex_lock(&life_mu);   // (live or kept for its slots: one ended waits in the index for the render thread)
    pthread_mutex_lock(&g_pool_lock);
    for (NvnTexture *m = mem_b[mem_hash(pool, addr)]; m; m = m->mem_next)
        if (m->pool == pool && m->addr == addr && tex_state_hash(m) == st &&
            (!got || m->debug_id > got->debug_id) && (m->slot_zombie || *life_find(m)))
            got = m;
    pthread_mutex_unlock(&g_pool_lock);
    pthread_mutex_unlock(&life_mu);
    static _Atomic long nlog;
    if (got && nlog++ < 4) LOG("[nvn] texture object %llx: its texture ended, the live one with the same state stands in (%p %ux%u)\n",
                               (unsigned long long)obj, (void *)got, got->width, got->height);
    return got;
}
GFXHOST_ON_RESET(mem_idx_reset) {
    for (int i = 0; i < MEM_BUCKETS; i++) {
        for (NvnTexture *m = mem_b[i], *n; m; m = n) n = m->mem_next, m->mem_next = NULL, m->mem_pprev = NULL;
        mem_b[i] = NULL;
    }
}
bool nvn_slot_revive(NvnTexEntry *e) {
    static int on = -1;
    if (on < 0) { const char *v = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:tex_slot_revive"); on = v ? atoi(v) != 0 : 1; }
    if (!on || !e->dead_format) return false;
    NvnTexture *got = NULL;
    pthread_mutex_lock(&g_pool_lock);
    if (!e->tex && e->dead_format) {
        for (NvnTexture *t = mem_b[mem_hash(e->dead_pool, e->dead_addr)]; t && !got; t = t->mem_next) {
            if (t->pool == e->dead_pool && t->addr == e->dead_addr && t->format + 1 == e->dead_format && t->width == e->dead_w &&
                t->height == e->dead_h)
                got = t;
        }
        if (got) e->tex = got, got->pool_refs++, slot_ref_add(got, e), e->dead_format = 0, slot_revives++;
    }
    pthread_mutex_unlock(&g_pool_lock);
    if (got && (slot_revives <= 4 || !(slot_revives & 4095)))
        LOG("[nvn] texture pool slot of an ended %ux%u texture (fmt %#x) sampled: the texture made since in its memory takes it (%llu so far)\n",
            got->width, got->height, got->format, (unsigned long long)slot_revives);
    return got != NULL;
}
void nvn_dead_slot_sampled(const NvnTexEntry *e, uint32_t slot) {
    static long nlog;
    if (nlog < dead_slot_log_n()) {
        nlog++;
        LOG("[nvn] frame %llu: draw samples texture pool slot %u, whose texture (fmt %#x) was finalized: nothing bound%s\n",
            (unsigned long long)vk_frame_counter(), slot, e->dead_format - 1, nlog == dead_slot_log_n() ? " (further ones not logged)" : "");
    }
}
NVN(nvnTexturePoolRegisterTexture) { register_texture(c); } // a32: pwpp
// Images (the textures shaders load / store as images: SULD / SUST, the Vulkan backend's storage images). The
// texture's NVN flags, once per format / target / flags class: whether games set NVN_TEXTURE_FLAGS_IMAGE (0x4, the
// flag textures.c create_image gives STORAGE usage by) on the textures they register as images.
NVN(nvnTexturePoolRegisterImage) {  // a32: pwpp
    register_texture(c);
    NvnTexture *t = HOST(NvnTexture, A(2));
    if (!t) return;
    static uint32_t seen[64][3];
    static int nseen;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    int i = 0;
    while (i < nseen && !(seen[i][0] == t->format && seen[i][1] == t->target && seen[i][2] == t->flags)) i++;
    bool fresh = i == nseen && nseen < 64;
    if (fresh) { seen[i][0] = t->format; seen[i][1] = t->target; seen[i][2] = t->flags; nseen++; }
    pthread_mutex_unlock(&lock);
    if (fresh)
        LOG("[nvn] image registered: fmt %#x target %u %ux%ux%u, flags %#x (IMAGE 0x4 %s)%s\n", t->format, t->target, t->width,
            t->height, t->depth, t->flags, t->flags & 4 ? "set" : "NOT set", nseen == 64 ? " (further classes not logged)" : "");
}

NVN(nvnSamplerPoolInitialize) {  // a32: ppsw
    desc_pool_init(A(0), A(1), AS(2), (int)A(3), sizeof(NvnSamplerDesc), g_sampler_pools);
    RET(1);
}
NVN(nvnSamplerPoolFinalize) { (void)c; }
NVN(nvnSamplerPoolSetDebugLabel) { (void)c; }
NVN(nvnSamplerPoolGetMemoryPool) { RET(G(uint64_t, A(0), 8)); }
NVN(nvnSamplerPoolGetMemoryOffset) { RET(G(uint64_t, A(0), 16)); }
NVN(nvnSamplerPoolGetSize) { RET(G(uint32_t, A(0), 24)); }
NVN(nvnSamplerPoolRegisterSampler) {
    NvnDescPool *d = HOST(NvnDescPool, A(0));
    int id = (int)A(1);
    if (id >= 0 && id < d->count) ((NvnSamplerDesc *)d->entries)[id] = sampler_desc_of_builder(AP(2)), backend_pool_entry(d, id, true);  // (inline state = the builder layout)
}
NVN(nvnSamplerPoolRegisterSamplerBuilder) {
    NvnDescPool *d = HOST(NvnDescPool, A(0));
    int id = (int)A(1);
    if (id >= 0 && id < d->count) ((NvnSamplerDesc *)d->entries)[id] = sampler_desc_of_builder(AP(2)), backend_pool_entry(d, id, true);
}

NvnDescPool *nvn_find_pool(NvnDescPool **reg, uint64_t guest_pool) {
    return guest_pool ? HOST(NvnDescPool, guest_pool) : NULL;
}

// ================================================================== programs
NVN(nvnProgramInitialize) { SET_HOST(A(0), calloc(1, sizeof(NvnProgram))); RET(1); }
NVN(nvnProgramFinalize) {
    NvnProgram *p = HOST(NvnProgram, A(0));
    if (p) free(p->xfb);
    free(p);
    SET_HOST(A(0), 0);
}
NVN(nvnProgramSetDebugLabel) { (void)c; }
NVN(nvnProgramSetSampleShading) { (void)c; }
NVN(nvnProgramSetSubroutineLinkage) { RET(1); }
// (NVN 20) the program's subtile size: 0, "none" (no tiled-cache subtiles here); logged once with the call's
// arguments, since the entry point's signature is not known here (UNVERIFIED: a getter that returns the size)
NVN(nvnProgramGetSubtileSize) {  // a32: pww
    static int said;
    if (!said++) LOG("[nvn] nvnProgramGetSubtileSize(%#llx, %#llx, %#llx): 0 (logged once)\n", (unsigned long long)A(0),
                     (unsigned long long)A(1), (unsigned long long)A(2));
    RET(0);
}
static void set_shaders(GfxhostArgs *c, int stride) {
    NvnProgram *p = HOST(NvnProgram, A(0));
    int n = (int)A(1);
    const uint8_t *data = AP(2);  // NVNshaderData[n] = {u64 data (GPU addr), const void* control}; ILP32: the
                                  // pointer is 4 bytes with 4 of padding, so the strides are the same
    memset(p->stages, 0, sizeof p->stages);
    p->stage_mask = 0;
    p->backend = NULL;
    p->has_xfb = false;
    for (int i = 0; i < n; i++) {
        uint64_t code = *(uint64_t *)(data + i * stride);
        gfxhost__region_use(code, RGN_USE_SHADER);
        const uint8_t *control = (const uint8_t *)(uintptr_t)gfxhost__guest_ptr(data + i * stride + 8);
        // stage from the Maxwell shader program header (after the 0x30-byte NVN header)
        uint32_t sph0 = *(uint32_t *)(uintptr_t)(code + 0x30);
        uint32_t stage;
        switch ((sph0 >> 10) & 0xF) {
        case 1: stage = 0; break;  // vertex
        case 5: stage = 1; break;  // fragment
        case 4: stage = 2; break;  // geometry
        case 2: stage = 3; break;  // tess control
        case 3: stage = 4; break;  // tess eval
        default: stage = 5; break; // compute (no SPH)
        }
        if (*(uint32_t *)(uintptr_t)code != 0x12345678) stage = 5;
        p->stages[stage].stage = stage;
        p->stages[stage].code_addr = code;
        p->stages[stage].control = control;
        p->stages[stage].const_offset = *(const uint32_t *)(control + 0x700);
        p->stages[stage].const_size = *(const uint32_t *)(control + 0x6FC);
        p->stage_mask |= 1u << stage;
        gfxhost__shader_dump_stage(&p->stages[stage]);
        if (stage == 0) {  // (transform feedback: the layout is the program's, kept with it)
            MaxwellXfb x;
            if (nvn_xfb_decode(control, &x)) {
                if (!p->xfb) p->xfb = malloc(sizeof *p->xfb);
                if (p->xfb) {
                    *p->xfb = x;
                    p->has_xfb = true;
                    static int nlog;
                    if (nlog++ < 16) LOG("[nvn] program vs %llx: transform feedback, buffer 0 stride %u, %u words\n",
                                         (unsigned long long)code, x.stride[0], x.count[0]);
                }
            }
        }
    }
    RET(1);
}

NVN(nvnProgramSetShaders) { set_shaders(c, 16); }  // a32: pwp    // NVNshaderData {data, control}
NVN(nvnProgramSetShadersExt) { set_shaders(c, 24); }  // a32: pwp // NVNshaderDataExt {data, control, debug hash}

// ================================================================== window
// WindowBuilder: device@0 native@8 num@0x10 textures@0x18 interval@0x20 active@0x24
NVN(nvnWindowBuilderSetDevice) { G(uint64_t, A(0), 0) = A(1); }  // a32: pp
NVN(nvnWindowBuilderSetDefaults) { memset(AP(0) + 8, 0, 0x20); G(uint32_t, A(0), 0x20) = 1; }
NVN(nvnWindowBuilderSetNativeWindow) { G(uint64_t, A(0), 8) = A(1); }  // a32: pp
NVN(nvnWindowBuilderSetTextures) { G(uint32_t, A(0), 0x10) = (uint32_t)A(1); G(uint64_t, A(0), 0x18) = A(2); }  // a32: pwp
NVN(nvnWindowBuilderSetPresentInterval) { G(uint32_t, A(0), 0x20) = (uint32_t)A(1); }
NVN(nvnWindowBuilderSetNumActiveTextures) { G(uint32_t, A(0), 0x24) = (uint32_t)A(1); }
NVN(nvnWindowBuilderGetDevice) { RET(G(uint64_t, A(0), 0)); }
NVN(nvnWindowBuilderGetNativeWindow) { RET(G(uint64_t, A(0), 8)); }
NVN(nvnWindowBuilderGetNumTextures) { RET(G(uint32_t, A(0), 0x10)); }
NVN(nvnWindowBuilderGetTexture) {
    int i = (int)A(1);
    RET(i < (int)G(uint32_t, A(0), 0x10) ? ((uint64_t *)(uintptr_t)G(uint64_t, A(0), 0x18))[i] : 0);
}
NVN(nvnWindowBuilderGetPresentInterval) { RET(G(uint32_t, A(0), 0x20)); }
NVN(nvnWindowBuilderGetNumActiveTextures) { RET(G(uint32_t, A(0), 0x24)); }

NVN(nvnWindowInitialize) {
    NvnWindow *w = calloc(1, sizeof *w);
    w->num = (int)G(uint32_t, A(1), 0x10);
    if (w->num > 8) w->num = 8;
    const void *textures = (const void *)(uintptr_t)G(uint64_t, A(1), 0x18);
    for (int i = 0; i < w->num; i++) w->textures[i] = gfxhost__guest_ptr_at(textures, (uint32_t)i);
    w->interval = (int)G(uint32_t, A(1), 0x20);
    __atomic_store_n(&gfxhost__game_present_interval, (uint32_t)w->interval, __ATOMIC_RELAXED);
    w->active = G(uint32_t, A(1), 0x24) ? (int)G(uint32_t, A(1), 0x24) : w->num;
    SET_HOST(A(0), w);
    LOG("[nvn] window with %d textures\n", w->num);
    RET(1);
}
NVN(nvnWindowFinalize) { (void)c; }
NVN(nvnWindowSetDebugLabel) { (void)c; }
#define WIN HOST(NvnWindow, A(0))
NVN(nvnWindowGetNativeWindow) { RET(0); }
NVN(nvnWindowGetNumTextures) { RET(WIN->num); }
NVN(nvnWindowGetNumActiveTextures) { RET(WIN->active); }
NVN(nvnWindowSetNumActiveTextures) { WIN->active = (int)A(1); }
NVN(nvnWindowGetPresentInterval) { RET(WIN->interval); }
NVN(nvnWindowSetPresentInterval) {  // (the game's 60 / 30 fps mode: 1 / 2; NXGLUE_DEBUG_LOG=log_interval=1 logs each change)
    static int log = -1;
    if (log < 0) log = gfxhost__env_on("NXGLUE_DEBUG_LOG:log_interval", 0);
    if (log && WIN->interval != (int)A(1)) LOG("[nvn] present interval %d -> %d\n", WIN->interval, (int)A(1));
    WIN->interval = (int)A(1);
    __atomic_store_n(&gfxhost__game_present_interval, (uint32_t)A(1), __ATOMIC_RELAXED);
}
NVN(nvnWindowSetCrop) {
    int *cr = WIN->crop;
    if (cr[0] != (int)A(1) || cr[1] != (int)A(2) || cr[2] != (int)A(3) || cr[3] != (int)A(4)) {
        static int nlog;
        if (nlog++ < 16) LOG("[nvn] window crop %d,%d %dx%d\n", (int)A(1), (int)A(2), (int)A(3), (int)A(4));
    }
    cr[0] = (int)A(1); cr[1] = (int)A(2); cr[2] = (int)A(3); cr[3] = (int)A(4);
}
NVN(nvnWindowGetCrop) { memcpy(AP(1), WIN->crop, 16); }
NVN(nvnWindowAcquireTexture) {  // a32: ppp
    NvnWindow *w = WIN;
    if (A(1)) sync_of(A(1))->signaled = 1;
    *(int32_t *)AP(2) = w->next;
    w->next = (w->next + 1) % (w->active ? w->active : 1);
    RET(0);  // (the window acquire result: success)
}
NVN(nvnQueueAcquireTexture) {
    NvnWindow *w = HOST(NvnWindow, A(1));
    *(int32_t *)AP(2) = w->next;
    w->next = (w->next + 1) % (w->active ? w->active : 1);
    RET(0);
}
NVN(nvnQueuePresentTexture) {
    if (ctr()) CTLOG("PresentTexture lr=%llx", (unsigned long long)c->lr);
    atomic_fetch_add(&ct_frame, 1);
    NvnWindow *w = HOST(NvnWindow, A(1));
    int i = (int)A(2);
    if (i >= 0 && i < w->num) backend_present(HOST(NvnTexture, w->textures[i]));
    nvn_tex_ends_flush();  // (the textures finalized in this frame end now, after every list recorded in it)
}

// ================================================================== small state objects
// BlendState (8): target, srcC, dstC, srcA, dstA, eqC, eqA, advanced
NVN(nvnBlendStateSetDefaults) {
    uint8_t *b = AP(0);
    b[0] = 0; b[1] = 2; b[2] = 1; b[3] = 2; b[4] = 1; b[5] = 1; b[6] = 1; b[7] = 0;
}
NVN(nvnBlendStateSetBlendTarget) { G(uint8_t, A(0), 0) = (uint8_t)A(1); }
NVN(nvnBlendStateSetBlendFunc) {
    uint8_t *b = AP(0);
    b[1] = (uint8_t)A(1); b[2] = (uint8_t)A(2); b[3] = (uint8_t)A(3); b[4] = (uint8_t)A(4);
}
NVN(nvnBlendStateSetBlendEquation) { G(uint8_t, A(0), 5) = (uint8_t)A(1); G(uint8_t, A(0), 6) = (uint8_t)A(2); }
NVN(nvnBlendStateSetAdvancedMode) { G(uint8_t, A(0), 7) = (uint8_t)A(1); }
NVN(nvnBlendStateSetAdvancedOverlap) { (void)c; }
NVN(nvnBlendStateSetAdvancedPremultipliedSrc) { (void)c; }
NVN(nvnBlendStateSetAdvancedNormalizedDst) { (void)c; }
NVN(nvnBlendStateGetBlendTarget) { RET(G(uint8_t, A(0), 0)); }
NVN(nvnBlendStateGetBlendFunc) {
    uint8_t *b = AP(0);
    for (int i = 0; i < 4; i++) *(uint32_t *)AP(1 + i) = b[1 + i];
}
NVN(nvnBlendStateGetBlendEquation) { *(uint32_t *)AP(1) = G(uint8_t, A(0), 5); *(uint32_t *)AP(2) = G(uint8_t, A(0), 6); }
NVN(nvnBlendStateGetAdvancedMode) { RET(G(uint8_t, A(0), 7)); }
NVN(nvnBlendStateGetAdvancedOverlap) { RET(0); }
NVN(nvnBlendStateGetAdvancedPremultipliedSrc) { RET(1); }
NVN(nvnBlendStateGetAdvancedNormalizedDst) { RET(1); }

// ChannelMaskState (4): 4 bits per target
NVN(nvnChannelMaskStateSetDefaults) { G(uint32_t, A(0), 0) = 0xFFFFFFFF; }
NVN(nvnChannelMaskStateSetChannelMask) {  // a32: pwwwww
    int t = (int)A(1);
    uint32_t m = (A(2) ? 1 : 0) | (A(3) ? 2 : 0) | (A(4) ? 4 : 0) | (A(5) ? 8 : 0);
    G(uint32_t, A(0), 0) = (G(uint32_t, A(0), 0) & ~(0xFu << (t * 4))) | (m << (t * 4));
}
NVN(nvnChannelMaskStateGetChannelMask) {
    uint32_t m = G(uint32_t, A(0), 0) >> ((int)A(1) * 4);
    for (int i = 0; i < 4; i++) *(uint8_t *)AP(2 + i) = (m >> i) & 1;
}

// ColorState (4): blend enable mask, logic op, alpha test
NVN(nvnColorStateSetDefaults) { G(uint8_t, A(0), 0) = 0; G(uint8_t, A(0), 1) = 3; G(uint8_t, A(0), 2) = 8; }
NVN(nvnColorStateSetBlendEnable) {  // a32: pww
    uint8_t m = G(uint8_t, A(0), 0), bit = (uint8_t)(1u << A(1));
    G(uint8_t, A(0), 0) = A(2) ? (m | bit) : (m & ~bit);
}
NVN(nvnColorStateSetLogicOp) { G(uint8_t, A(0), 1) = (uint8_t)A(1); }
NVN(nvnColorStateSetAlphaTest) { G(uint8_t, A(0), 2) = (uint8_t)A(1); }
NVN(nvnColorStateGetBlendEnable) { RET((G(uint8_t, A(0), 0) >> A(1)) & 1); }  // a32: pw
NVN(nvnColorStateGetLogicOp) { RET(G(uint8_t, A(0), 1)); }
NVN(nvnColorStateGetAlphaTest) { RET(G(uint8_t, A(0), 2)); }

// DepthStencilState (8): [0]=depthTest [1]=depthWrite [2]=depthFunc [3]=stencilTest
//   [4]=front func|back func<<4 [5..7]=ops (front fail,zfail,zpass / back) in 4-bit fields
NVN(nvnDepthStencilStateSetDefaults) {
    uint8_t *d = AP(0);
    d[0] = 0; d[1] = 1; d[2] = 2; d[3] = 0; d[4] = 0x88;
    d[5] = 0x11; d[6] = 0x11; d[7] = 0x11;
}
NVN(nvnDepthStencilStateSetDepthTestEnable) { G(uint8_t, A(0), 0) = (uint8_t)A(1); }
NVN(nvnDepthStencilStateSetDepthWriteEnable) { G(uint8_t, A(0), 1) = (uint8_t)A(1); }
NVN(nvnDepthStencilStateSetDepthFunc) { G(uint8_t, A(0), 2) = (uint8_t)A(1); }
NVN(nvnDepthStencilStateSetStencilTestEnable) { G(uint8_t, A(0), 3) = (uint8_t)A(1); }
NVN(nvnDepthStencilStateSetStencilFunc) {  // a32: pww
    uint8_t *d = AP(0);
    int face = (int)A(1);  // 1 front, 2 back, 3 both
    if (face & 1) d[4] = (d[4] & 0xF0) | (A(2) & 0xF);
    if (face & 2) d[4] = (d[4] & 0x0F) | (uint8_t)((A(2) & 0xF) << 4);
}
NVN(nvnDepthStencilStateSetStencilOp) {  // a32: pwwww
    uint8_t *d = AP(0);
    int face = (int)A(1);
    uint32_t ops = (uint32_t)((A(2) & 0xF) | (A(3) & 0xF) << 4 | (A(4) & 0xF) << 8);
    uint32_t packed = d[5] | d[6] << 8 | d[7] << 16;
    if (face & 1) packed = (packed & ~0xFFFu) | ops;
    if (face & 2) packed = (packed & 0xFFF) | ops << 12;
    d[5] = (uint8_t)packed; d[6] = (uint8_t)(packed >> 8); d[7] = (uint8_t)(packed >> 16);
}
NVN(nvnDepthStencilStateGetDepthTestEnable) { RET(G(uint8_t, A(0), 0)); }
NVN(nvnDepthStencilStateGetDepthWriteEnable) { RET(G(uint8_t, A(0), 1)); }
NVN(nvnDepthStencilStateGetDepthFunc) { RET(G(uint8_t, A(0), 2)); }
NVN(nvnDepthStencilStateGetStencilTestEnable) { RET(G(uint8_t, A(0), 3)); }
NVN(nvnDepthStencilStateGetStencilFunc) { RET((A(1) & 2) ? G(uint8_t, A(0), 4) >> 4 : G(uint8_t, A(0), 4) & 0xF); }  // a32: pw
NVN(nvnDepthStencilStateGetStencilOp) {  // a32: pwppp
    uint8_t *d = AP(0);
    uint32_t packed = d[5] | d[6] << 8 | d[7] << 16;
    if (A(1) & 2) packed >>= 12;
    for (int i = 0; i < 3; i++) *(uint32_t *)AP(2 + i) = (packed >> (4 * i)) & 0xF;
}

// MultisampleState (0x18): enable@0 samples@4 raster@8 a2c@0xC a2cdither@0xD cov2color@0xE output@0xF
NVN(nvnMultisampleStateSetDefaults) { memset(AP(0), 0, 0x18); G(uint8_t, A(0), 0) = 1; G(uint8_t, A(0), 0xD) = 1; }
NVN(nvnMultisampleStateSetMultisampleEnable) { G(uint8_t, A(0), 0) = (uint8_t)A(1); }
NVN(nvnMultisampleStateSetSamples) { G(uint32_t, A(0), 4) = (uint32_t)A(1); }
NVN(nvnMultisampleStateSetRasterSamples) { G(uint32_t, A(0), 8) = (uint32_t)A(1); }
NVN(nvnMultisampleStateSetAlphaToCoverageEnable) { G(uint8_t, A(0), 0xC) = (uint8_t)A(1); }
NVN(nvnMultisampleStateSetAlphaToCoverageDither) { G(uint8_t, A(0), 0xD) = (uint8_t)A(1); }
NVN(nvnMultisampleStateSetCoverageToColorEnable) { G(uint8_t, A(0), 0xE) = (uint8_t)A(1); }
NVN(nvnMultisampleStateSetCoverageToColorOutput) { G(uint8_t, A(0), 0xF) = (uint8_t)A(1); }
NVN(nvnMultisampleStateSetCoverageModulationMode) { G(uint8_t, A(0), 0x10) = (uint8_t)A(1); }
NVN(nvnMultisampleStateSetSampleLocations) { (void)c; }
NVN(nvnMultisampleStateSetSampleLocationsEnable) { (void)c; }
NVN(nvnMultisampleStateSetSampleLocationsGridEnable) { (void)c; }
NVN(nvnMultisampleStateGetMultisampleEnable) { RET(G(uint8_t, A(0), 0)); }
NVN(nvnMultisampleStateGetSamples) { RET(G(uint32_t, A(0), 4)); }
NVN(nvnMultisampleStateGetRasterSamples) { RET(G(uint32_t, A(0), 8)); }
NVN(nvnMultisampleStateGetAlphaToCoverageEnable) { RET(G(uint8_t, A(0), 0xC)); }
NVN(nvnMultisampleStateGetAlphaToCoverageDither) { RET(G(uint8_t, A(0), 0xD)); }
NVN(nvnMultisampleStateGetCoverageToColorEnable) { RET(G(uint8_t, A(0), 0xE)); }
NVN(nvnMultisampleStateGetCoverageToColorOutput) { RET(G(uint8_t, A(0), 0xF)); }
NVN(nvnMultisampleStateGetCoverageModulationMode) { RET(G(uint8_t, A(0), 0x10)); }
NVN(nvnMultisampleStateGetSampleLocationsEnable) { RET(0); }
NVN(nvnMultisampleStateGetSampleLocationsGrid) { (void)c; }
NVN(nvnMultisampleStateGetSampleLocationsGridEnable) { RET(0); }

// PolygonState (4): cull, front face, polygon mode, offset enables
NVN(nvnPolygonStateSetDefaults) { uint8_t *p = AP(0); p[0] = 0; p[1] = 1; p[2] = 2; p[3] = 0; }
NVN(nvnPolygonStateSetCullFace) { G(uint8_t, A(0), 0) = (uint8_t)A(1); }
NVN(nvnPolygonStateSetFrontFace) { G(uint8_t, A(0), 1) = (uint8_t)A(1); }
NVN(nvnPolygonStateSetPolygonMode) { G(uint8_t, A(0), 2) = (uint8_t)A(1); }
NVN(nvnPolygonStateSetPolygonOffsetEnables) { G(uint8_t, A(0), 3) = (uint8_t)A(1); }
NVN(nvnPolygonStateGetCullFace) { RET(G(uint8_t, A(0), 0)); }
NVN(nvnPolygonStateGetFrontFace) { RET(G(uint8_t, A(0), 1)); }
NVN(nvnPolygonStateGetPolygonMode) { RET(G(uint8_t, A(0), 2)); }
NVN(nvnPolygonStateGetPolygonOffsetEnables) { RET(G(uint8_t, A(0), 3)); }

// VertexAttribState (4): format bits 0-7, stream bits 8-12, relative offset bits 13-31
NVN(nvnVertexAttribStateSetDefaults) { G(uint32_t, A(0), 0) = 0; }
NVN(nvnVertexAttribStateSetFormat) {  // a32: pww
    uint32_t v = G(uint32_t, A(0), 0);
    G(uint32_t, A(0), 0) = (v & 0x1F00) | (uint32_t)(A(1) & 0xFF) | (uint32_t)(A(2) << 13);
}
NVN(nvnVertexAttribStateSetStreamIndex) {  // a32: pw
    G(uint32_t, A(0), 0) = (G(uint32_t, A(0), 0) & ~0x1F00u) | (uint32_t)((A(1) & 0x1F) << 8);
}
NVN(nvnVertexAttribStateGetFormat) {
    uint32_t v = G(uint32_t, A(0), 0);
    *(uint32_t *)AP(1) = v & 0xFF;
    *(int64_t *)AP(2) = v >> 13;
}
NVN(nvnVertexAttribStateGetStreamIndex) { RET((G(uint32_t, A(0), 0) >> 8) & 0x1F); }

// VertexStreamState (8): stride u32, divisor u32
NVN(nvnVertexStreamStateSetDefaults) { G(uint64_t, A(0), 0) = 0; }
NVN(nvnVertexStreamStateSetStride) { G(uint32_t, A(0), 0) = (uint32_t)A(1); }
NVN(nvnVertexStreamStateSetDivisor) { G(uint32_t, A(0), 4) = (uint32_t)A(1); }
NVN(nvnVertexStreamStateGetStride) { RET(G(uint32_t, A(0), 0)); }
NVN(nvnVertexStreamStateGetDivisor) { RET(G(uint32_t, A(0), 4)); }

int nvn_tex_compare_mode(void) { return tex_compare_mode(); }
