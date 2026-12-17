// gfx-host: the B2 state queries and the calls whose work is B3 (guest
// regions, surface, tickets, packs, the NVN entry points). CONTRACTS §1.3 .. §1.9, §1.12.
// SPDX-License-Identifier: MIT
#include <stdio.h>

#include "api.h"

#define LIVE_OR(call, fail) \
    do { if (!gfxhost__is_live(inst)) return (void)gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL or not live"), fail; } while (0)
#define LIVE(call) \
    do { if (!gfxhost__is_live(inst)) return gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL or not live"); } while (0)

// ---- guest memory: gmem.c (H10)

// ---- threads: none in B2 (CONTRACTS §1.12)
uint32_t gfxhost_threads(GfxhostInstance *inst, GfxhostThreadInfo *out, uint32_t max) {
    GFXHOST__LANE_OR("gfxhost_threads", GFXHOST__ON_PR, 0);
    LIVE_OR("gfxhost_threads", 0);
    if (!out && max) return (void)gfxhost__fail(GFXHOST_E_INVALID, "gfxhost_threads", "out is NULL with max %u", max), 0;
    uint32_t n = gfxhost__threads_list(inst, out, max);
    gfxhost__clear_error();
    return n;
}

// ---- surface, readbacks, tickets (B3)
// gfxhost_vk_surface_set: surface.c (C3, D22)

// The Vulkan view of a present target (gfxhost_vulkan.h). Complete now: it only reads the target, so it needs no
// present; in B2 no present_record runs, so the tests hand it targets they built.
GfxhostResult gfxhost_vk_present_target(GfxhostInstance *inst, const GfxhostPresentTarget *t, GfxhostVkPresentTarget *out) {
    GFXHOST__LANE("gfxhost_vk_present_target", GFXHOST__ON_PR);
    static const char *call = "gfxhost_vk_present_target";
    LIVE(call);
    if (!t || !out) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", t ? "out" : "t");
    if (out->size < sizeof *out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out->size %u too small", out->size);
    if (t->size < sizeof *t) return gfxhost__fail(GFXHOST_E_INVALID, call, "t->size %u too small", t->size);
    if (t->backend != GFXHOST_BACKEND_VULKAN)
        return gfxhost__fail(GFXHOST_E_INVALID, call, "t->backend %u is not GFXHOST_BACKEND_VULKAN", t->backend);
    if (!t->native || t->native->backend != GFXHOST_BACKEND_VULKAN)
        return gfxhost__fail(GFXHOST_E_INVALID, call, "t->native is %s", t->native ? "not a Vulkan target" : "NULL");
    GFXHOST__ALIVE(call);   // (after C1: it only reads the target, but it is not marked "survives loss")
    const struct GfxhostPresentNative *n = t->native;
    memset(out, 0, sizeof *out);
    out->size = (uint32_t)sizeof *out;
    out->format = n->format;
    out->cb = n->cb;
    out->image = n->image;
    out->view = n->view;
    return gfxhost__ok(GFXHOST_OK);
}

// gfxhost_readback_request, gfxhost_ticket_state, gfxhost_readback_take: tickets.c (C5, D29)

// no supplier exists in a B2 instance (plugins are never called), so every supplier handle is invalid
GfxhostResult gfxhost_supply_texture(GfxhostSupplier *s, GfxhostTicket t, const GfxhostTexEdit *e) {
    GFXHOST__LANE("gfxhost_supply_texture", GFXHOST__ON_P);
    (void)s, (void)t, (void)e;
    return gfxhost__fail(GFXHOST_E_INVALID, "gfxhost_supply_texture", "s is not a supplier of a live instance");
}
GfxhostResult gfxhost_supply_ticket_state(GfxhostSupplier *s, GfxhostTicket t, uint32_t *state, uint64_t *user) {
    GFXHOST__LANE("gfxhost_supply_ticket_state", GFXHOST__ON_P);
    (void)s, (void)t, (void)state, (void)user;
    return gfxhost__fail(GFXHOST_E_INVALID, "gfxhost_supply_ticket_state", "s is not a supplier of a live instance");
}
GfxhostResult gfxhost_supply_readback_take(GfxhostSupplier *s, GfxhostTicket t, void *dst, uint64_t cap, GfxhostReadbackInfo *info) {
    GFXHOST__LANE("gfxhost_supply_readback_take", GFXHOST__ON_P);
    (void)s, (void)t, (void)dst, (void)cap, (void)info;
    return gfxhost__fail(GFXHOST_E_INVALID, "gfxhost_supply_readback_take", "s is not a supplier of a live instance");
}

// ---- stats: no frame ever finishes in B2
GfxhostResult gfxhost_stats(GfxhostInstance *inst, uint64_t serial, GfxhostFrameRecord *out) {
    GFXHOST__LANE("gfxhost_stats", GFXHOST__ON_PR);
    static const char *call = "gfxhost_stats";
    LIVE(call);
    if (!out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out is NULL");
    if (out->size < sizeof *out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out->size %u too small", out->size);
    return gfxhost__frame_stats(inst, serial, out, call);   // (survives loss: a pure read)
}
uint32_t gfxhost_stats_passes(GfxhostInstance *inst, uint64_t serial, GfxhostPassRecord *out, uint32_t max) {
    GFXHOST__LANE_OR("gfxhost_stats_passes", GFXHOST__ON_PR, 0);
    (void)out, (void)max;
    LIVE_OR("gfxhost_stats_passes", 0);
    // (survives loss: a pure read of finished frames)
    return (void)gfxhost__fail(GFXHOST_E_NOT_FOUND, "gfxhost_stats_passes", "no frame %llu: no frame has finished",
                             (unsigned long long)serial), 0;
}

static uint32_t hook_budget(uint32_t hook) {
    switch (hook) {
    case GFXHOST_HOOK_ON_DRAW: return GFXHOST_BUDGET_ON_DRAW_NS;
    case GFXHOST_HOOK_ON_TEXTURE: return GFXHOST_BUDGET_ON_TEXTURE_NS;
    case GFXHOST_HOOK_ON_TARGET: return GFXHOST_BUDGET_ON_TARGET_NS;
    case GFXHOST_HOOK_PASS_ENABLED: return GFXHOST_BUDGET_PASS_ENABLED_NS;
    case GFXHOST_HOOK_PASS_RECORD: return GFXHOST_BUDGET_PASS_RECORD_NS;
    default: return 0;   // worker lane (on_shader, on_texture_data): no budget
    }
}
uint32_t gfxhost_hook_stats(GfxhostInstance *inst, GfxhostHookStats *out, uint32_t max) {
    GFXHOST__LANE_OR("gfxhost_hook_stats", GFXHOST__ON_PR, 0);
    LIVE_OR("gfxhost_hook_stats", 0);
    if (!out && max) return (void)gfxhost__fail(GFXHOST_E_INVALID, "gfxhost_hook_stats", "out is NULL with max %u", max), 0;
    uint32_t n = 0;
    for (uint32_t p = 0; p < inst->plug_count; p++)
        for (uint32_t h = GFXHOST_HOOK_ON_DRAW; h <= GFXHOST_HOOK_PASS_RECORD; h++) {
            if (!(inst->plugs[p].hooks & (1u << h))) continue;
            if (n < max) {
                memset(&out[n], 0, sizeof out[n]);
                out[n].size = (uint32_t)sizeof out[n];
                out[n].plugin_id = p + 1;
                out[n].hook = h;
                out[n].budget_ns = hook_budget(h);
                pthread_mutex_lock(&inst->lock);
                const GfxhostHookCount *c = &inst->plugs[p].hk[h];
                out[n].calls = c->calls, out[n].total_ns = c->total_ns, out[n].max_ns = c->max_ns;
                out[n].overruns = c->overruns, out[n].budget_errors = c->budget_errors;
                pthread_mutex_unlock(&inst->lock);
            }
            n++;
        }
    gfxhost__clear_error();
    return n;
}

uint32_t gfxhost_queue_stats(GfxhostInstance *inst, GfxhostQueueStats *out, uint32_t max) {
    GFXHOST__LANE_OR("gfxhost_queue_stats", GFXHOST__ON_PR, 0);
    LIVE_OR("gfxhost_queue_stats", 0);
    if (!out && max) return (void)gfxhost__fail(GFXHOST_E_INVALID, "gfxhost_queue_stats", "out is NULL with max %u", max), 0;
    GfxhostSched *s = &inst->sched;
    pthread_mutex_lock(&s->lock);
    for (uint32_t c = 0; c < 3 && c < max; c++) {
        memset(&out[c], 0, sizeof out[c]);
        out[c].size = (uint32_t)sizeof out[c];
        out[c].job_class = GFXHOST_JOB_CRITICAL + c;
        out[c].depth = (uint32_t)s->depth[c];
        out[c].running = (uint32_t)s->running[c];
        out[c].started = s->started[c];
        out[c].coalesced = s->coalesced[c];
        out[c].dropped_stale = s->dropped_stale[c];
        out[c].aged_up = s->aged_up[c];
        out[c].wait_total_ns = s->wait_total[c];
        out[c].wait_max_ns = s->wait_max[c];
    }
    pthread_mutex_unlock(&s->lock);
    gfxhost__clear_error();
    return 3;
}

GfxhostResult gfxhost_cache_state(GfxhostInstance *inst, GfxhostCacheState *out) {
    GFXHOST__LANE("gfxhost_cache_state", GFXHOST__ON_PR);
    static const char *call = "gfxhost_cache_state";
    LIVE(call);
    if (!out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out is NULL");
    if (out->size < sizeof *out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out->size %u too small", out->size);
    pthread_mutex_lock(&inst->lock);
    *out = inst->cache;
    pthread_mutex_unlock(&inst->lock);
    out->size = (uint32_t)sizeof *out;
    out->reserved0 = out->reserved1 = 0;
    return gfxhost__ok(GFXHOST_OK);
}

uint32_t gfxhost_run_jobs(GfxhostInstance *inst, uint32_t max_jobs) {
    GFXHOST__LANE_OR("gfxhost_run_jobs", GFXHOST__ON_P, 0);
    LIVE_OR("gfxhost_run_jobs", 0);
    GFXHOST__ALIVE_OR("gfxhost_run_jobs", 0);
    if (!(inst->flags & GFXHOST_CFG_SYNC_WORKERS))
        return (void)gfxhost__fail(GFXHOST_E_UNSUPPORTED, "gfxhost_run_jobs", "the instance was created without GFXHOST_CFG_SYNC_WORKERS"), 0;
    uint32_t n = gfxhost__sched_run(inst, &inst->sched, max_jobs);
    gfxhost__clear_error();
    return n;
}

// ---- caps and Vulkan handles
GfxhostResult gfxhost_caps(GfxhostInstance *inst, GfxhostCaps *out) {
    GFXHOST__LANE("gfxhost_caps", GFXHOST__ON_P);
    static const char *call = "gfxhost_caps";
    LIVE(call);
    if (!out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out is NULL");
    if (out->size < sizeof *out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out->size %u too small", out->size);
    VkPhysicalDeviceFeatures f;
    vkGetPhysicalDeviceFeatures(inst->vk.phys, &f);
    memset(out, 0, sizeof *out);
    out->size = (uint32_t)sizeof *out;
    out->device_class = inst->device_class;
    out->perf_tier = inst->perf_tier;
    out->driver_id = inst->dev.driver_id;
    out->vendor_id = inst->dev.vendor;
    out->device_id = inst->dev.device;
    out->flags = (f.textureCompressionBC ? GFXHOST_CAP_BC : 0) | (f.textureCompressionASTC_LDR ? GFXHOST_CAP_ASTC : 0) |
                 (inst->vk.map_placed ? GFXHOST_CAP_PLACED_MAPS : 0) | (inst->vk.host_import ? GFXHOST_CAP_HOST_IMPORT : 0) |
                 (inst->ts_bits ? GFXHOST_CAP_TIMESTAMPS : 0);
    snprintf(out->device_name, sizeof out->device_name, "%s", inst->dev.name);
    snprintf(out->driver_info, sizeof out->driver_info, "%s", inst->dev.driver_info);
    snprintf(out->driver_name, sizeof out->driver_name, "%s", inst->dev.driver_name);
    return gfxhost__ok(GFXHOST_OK);
}

GfxhostResult gfxhost_vk_handles(GfxhostInstance *inst, GfxhostVkHandles *out) {
    GFXHOST__LANE("gfxhost_vk_handles", GFXHOST__ON_PR);
    static const char *call = "gfxhost_vk_handles";
    LIVE(call);
    if (!out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out is NULL");
    // (r24) the version-1 struct ends at present_format: a port built before HOST_ABI 8 passes that size and gets
    // those fields; a newer one gets the path too. Never written past out->size.
    const uint32_t v1 = (uint32_t)(offsetof(GfxhostVkHandles, present_format) + sizeof out->present_format);
    if (out->size < v1) return gfxhost__fail(GFXHOST_E_INVALID, call, "out->size %u too small", out->size);
    GfxhostVkHandles h;
    memset(&h, 0, sizeof h);
    h.size = out->size < sizeof h ? out->size : (uint32_t)sizeof h;
    h.api_version = inst->vk_props.apiVersion;
    h.instance = inst->vki;
    h.phys = inst->vk.phys;
    h.device = inst->vk.dev;
    h.queue = inst->vk.queue;
    h.queue_family = inst->vk.qfam;
    // (attached with a swapchain: its format, else none yet; read without pt_mu, which present_record runs under)
    h.present_format = (VkFormat)__atomic_load_n(&inst->sc_format, __ATOMIC_RELAXED);
    h.effective_api_version = inst->vk.api_eff ? inst->vk.api_eff : VK_API_VERSION_1_3;
    h.vk_flags = (inst->vk.khr13 ? GFXHOST_VK_KHR_ENTRY_POINTS : 0u) | (inst->vk.khr12 ? GFXHOST_VK_KHR12_ENTRY_POINTS : 0u);
    // (r48) the SPIR-V target and the optional features
    h.spirv_version = gfxhost__spirv_word(inst->vk.spirv ? inst->vk.spirv : 16);
    h.vk_features = (inst->vk.terminate ? GFXHOST_VK_FEAT_TERMINATE : 0u) | (inst->vk.demote ? GFXHOST_VK_FEAT_DEMOTE : 0u) |
                    (inst->vk.maint4 ? GFXHOST_VK_FEAT_MAINTENANCE4 : 0u);
    memcpy(out, &h, h.size);
    return gfxhost__ok(GFXHOST_OK);
}

VkInstance gfxhost_vk_instance(GfxhostInstance *inst) {
    GFXHOST__LANE_OR("gfxhost_vk_instance", GFXHOST__ON_PR, VK_NULL_HANDLE);
    LIVE_OR("gfxhost_vk_instance", VK_NULL_HANDLE);
    gfxhost__clear_error();
    return inst->vki;
}

uint32_t gfxhost_device_state(GfxhostInstance *inst) {
    GFXHOST__LANE_OR("gfxhost_device_state", GFXHOST__ON_PR, 0);
    LIVE_OR("gfxhost_device_state", 0);
    gfxhost__clear_error();
    return gfxhost__is_lost(inst) ? GFXHOST_DEVICE_LOST : GFXHOST_DEVICE_OK;   // survives loss
}

// ---- prep_add: prep.c

// ---- packs are B3
GfxhostResult gfxhost_pack_open(GfxhostInstance *inst, const void *mem, uint64_t len, uint32_t flags, GfxhostPack **out) {
    GFXHOST__LANE("gfxhost_pack_open", GFXHOST__ON_P);
    static const char *call = "gfxhost_pack_open";
    (void)len, (void)flags;
    LIVE(call);
    if (!mem || !out) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", mem ? "out" : "mem");
    *out = NULL;
    GFXHOST__ALIVE(call);
    return gfxhost__fail(GFXHOST_E_UNSUPPORTED, call, "packs are not in a B2 build (CONTRACTS §1.12)");
}
void gfxhost_pack_close(GfxhostInstance *inst, GfxhostPack *p) {
    GFXHOST__LANE_VOID("gfxhost_pack_close", GFXHOST__ON_P);
    if (!gfxhost__is_live(inst)) return;
    gfxhost__log(inst, GFXHOST_LOG_WARN, "gfxhost_pack_close: %s\n", p ? "not a pack of this instance" : "p is NULL");
}

// ---- NVN entry points. A release B2 library has none: the stage-A core (src/nvn/) still links LASRecomp until M1b.
// A testing build answers from the core through the C0 bridge (bridge.c): the table is the
// core's generated one, and the first lookup that finds an entry point attaches the core to this instance's device.
// The three survive loss (r14): after loss gfxhost_proc hands out the entry point's no-op
// (CONTRACTS 1.9), never NULL for a known name, and never attaches the core to a lost device.
GfxhostProc gfxhost_proc(GfxhostInstance *inst, const char *nvn_name) {
    GFXHOST__LANE_OR("gfxhost_proc", GFXHOST__ON_P, NULL);
    LIVE_OR("gfxhost_proc", NULL);
#ifdef GFXHOST_TESTING
    if (nvn_name && gfxhost__is_lost(inst)) {
        GfxhostProc q = gfxhost__bridge_lookup_lost(inst, nvn_name);
        if (q) return (void)gfxhost__ok(GFXHOST_OK), q;
        return (void)gfxhost__fail(GFXHOST_E_NOT_FOUND, "gfxhost_proc", "no entry point %s", nvn_name), NULL;
    }
    GfxhostProc p = nvn_name ? gfxhost__bridge_lookup(nvn_name) : NULL;
    if (p) return gfxhost__bridge_need(inst, "gfxhost_proc") ? NULL : ((void)gfxhost__ok(GFXHOST_OK), p);
    return (void)gfxhost__fail(GFXHOST_E_NOT_FOUND, "gfxhost_proc", "no entry point %s", nvn_name ? nvn_name : "(null)"), NULL;
#else
    return (void)gfxhost__fail(GFXHOST_E_NOT_FOUND, "gfxhost_proc", "no entry point %s (the NVN core is M1b)",
                             nvn_name ? nvn_name : "(null)"), NULL;
#endif
}
uint32_t gfxhost_proc_count(GfxhostInstance *inst) {
    GFXHOST__LANE_OR("gfxhost_proc_count", GFXHOST__ON_P, 0);
    LIVE_OR("gfxhost_proc_count", 0);
#ifdef GFXHOST_TESTING
    return (void)gfxhost__ok(GFXHOST_OK), gfxhost__bridge_count();
#else
    return (void)gfxhost__fail(GFXHOST_E_UNSUPPORTED, "gfxhost_proc_count", "the NVN core is M1b"), 0;
#endif
}
const char *gfxhost_proc_name(GfxhostInstance *inst, uint32_t i) {
    GFXHOST__LANE_OR("gfxhost_proc_name", GFXHOST__ON_P, NULL);
    LIVE_OR("gfxhost_proc_name", NULL);
#ifdef GFXHOST_TESTING
    const char *n = gfxhost__bridge_name(i);
    if (n) return (void)gfxhost__ok(GFXHOST_OK), n;
    return (void)gfxhost__fail(GFXHOST_E_NOT_FOUND, "gfxhost_proc_name", "no entry point %u (%u in all)", i, gfxhost__bridge_count()), NULL;
#else
    return (void)gfxhost__fail(GFXHOST_E_NOT_FOUND, "gfxhost_proc_name", "no entry point %u (the NVN core is M1b)", i), NULL;
#endif
}

#ifdef GFXHOST_TESTING
GfxhostResult gfxhost_test_fault_counts(GfxhostInstance *inst, uint32_t point, uint64_t *reached, uint64_t *fired) {
    GFXHOST__LANE("gfxhost_test_fault_counts", GFXHOST__ON_P);
    static const char *call = "gfxhost_test_fault_counts";
    LIVE(call);
    if (!reached || !fired) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", reached ? "fired" : "reached");
    if (point == 0 || point >= GFXHOST__FAULT_POINTS) return gfxhost__fail(GFXHOST_E_INVALID, call, "unknown fault point %u", point);
    *reached = inst->fs.reached[point];
    *fired = inst->fs.fired[point];
    return gfxhost__ok(GFXHOST_OK);
}
uint32_t gfxhost_test_run_frames(GfxhostInstance *inst, uint32_t n) {
    GFXHOST__LANE_OR("gfxhost_test_run_frames", GFXHOST__ON_P, 0);
    (void)n;
    LIVE_OR("gfxhost_test_run_frames", 0);
    if (!(inst->test_flags & GFXHOST_TEST_MANUAL_RENDER))
        return (void)gfxhost__fail(GFXHOST_E_UNSUPPORTED, "gfxhost_test_run_frames", "the instance was created without GFXHOST_TEST_MANUAL_RENDER"), 0;
    gfxhost__clear_error();
#ifdef GFXHOST_TESTING
    return gfxhost__bridge_run_frames(inst, n);   // (frames come from the C0 bridge's core until M1b, D16)
#else
    return 0;
#endif
}
GfxhostResult gfxhost_test_mark_sampled(GfxhostInstance *inst, uint64_t key, uint32_t key_version) {
    GFXHOST__LANE("gfxhost_test_mark_sampled", GFXHOST__ON_P);
    (void)key_version;
    LIVE("gfxhost_test_mark_sampled");
    return gfxhost__fail(GFXHOST_E_NOT_FOUND, "gfxhost_test_mark_sampled", "no live texture has key 0x%llx", (unsigned long long)key);
}
#endif
