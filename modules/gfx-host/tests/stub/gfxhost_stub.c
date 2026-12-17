// tests/stub/gfxhost_stub.c: a library that implements nothing, so the contract tests compile, link and run red
// before B2 / B3 exist. Every public function of include/gfxhost_next.h, gfxhost_vulkan.h, gfxhost_testing.h and
// gfxhost_util.h is here:
// GfxhostResult calls return GFXHOST_E_UNSUPPORTED; the others return the failure value CONTRACTS §0 lists for them
// (0, NULL, VK_NULL_HANDLE, "GFXHOST_UNKNOWN"), or do nothing (void). No output parameter is written.
// Built with GFXHOST_TESTING for the test library and without it for the release-build test (t_release).
// SPDX-License-Identifier: MIT
#include "gfxhost_next.h"
#include "gfxhost_vulkan.h"
#include "gfxhost_util.h"
#ifdef GFXHOST_TESTING
#  include "gfxhost_testing.h"
#endif

#define UNUSED(x) (void)(x)

uint32_t gfxhost_version(void) { return 0; }
const char *gfxhost_version_string(void) { return "0.2.0+stub"; }
uint32_t gfxhost_last_error(GfxhostInstance *inst, char *buf, uint32_t n) {
    UNUSED(inst);
    if (buf && n) buf[0] = 0;
    return 0;
}
const char *gfxhost_result_name(GfxhostResult r) { UNUSED(r); return "GFXHOST_UNKNOWN"; }

GfxhostResult gfxhost_guest_commit(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len, uint32_t prot) {
    UNUSED(inst); UNUSED(id); UNUSED(off); UNUSED(len); UNUSED(prot);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_guest_decommit(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len) {
    UNUSED(inst); UNUSED(id); UNUSED(off); UNUSED(len);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_guest_protect(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len, uint32_t prot) {
    UNUSED(inst); UNUSED(id); UNUSED(off); UNUSED(len); UNUSED(prot);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_guest_alias(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len, uint64_t alias_guest_addr) {
    UNUSED(inst); UNUSED(id); UNUSED(off); UNUSED(len); UNUSED(alias_guest_addr);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_guest_zero(GfxhostInstance *inst, uint32_t id) { UNUSED(inst); UNUSED(id); return GFXHOST_E_UNSUPPORTED; }
GfxhostResult gfxhost_guest_reserve(GfxhostGuestRegion *r, uint32_t flags) { UNUSED(r); UNUSED(flags); return GFXHOST_E_UNSUPPORTED; }
GfxhostResult gfxhost_guest_release(GfxhostGuestRegion *r) { UNUSED(r); return GFXHOST_E_UNSUPPORTED; }
uint32_t gfxhost_handle_fault(GfxhostInstance *inst, void *addr, uint32_t is_write, uint32_t kind) {
    UNUSED(inst); UNUSED(addr); UNUSED(is_write); UNUSED(kind);
    return 0;
}
void gfxhost_os_write_begin(GfxhostInstance *inst, void *p, uint64_t n) { UNUSED(inst); UNUSED(p); UNUSED(n); }
void gfxhost_os_write_end(GfxhostInstance *inst) { UNUSED(inst); }

uint32_t gfxhost_threads(GfxhostInstance *inst, GfxhostThreadInfo *out, uint32_t max) {
    UNUSED(inst); UNUSED(out); UNUSED(max);
    return 0;
}

GfxhostResult gfxhost_supply_texture(GfxhostSupplier *s, GfxhostTicket t, const GfxhostTexEdit *e) {
    UNUSED(s); UNUSED(t); UNUSED(e);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_supply_ticket_state(GfxhostSupplier *s, GfxhostTicket t, uint32_t *state, uint64_t *user) {
    UNUSED(s); UNUSED(t); UNUSED(state); UNUSED(user);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_supply_readback_take(GfxhostSupplier *s, GfxhostTicket t, void *dst, uint64_t cap,
                                       GfxhostReadbackInfo *info) {
    UNUSED(s); UNUSED(t); UNUSED(dst); UNUSED(cap); UNUSED(info);
    return GFXHOST_E_UNSUPPORTED;
}

uint32_t gfxhost_vk_instance_extensions(const char **out, uint32_t max) { UNUSED(out); UNUSED(max); return 0; }
GfxhostResult gfxhost_create(const GfxhostConfig *cfg, GfxhostInstance **out) {
    UNUSED(cfg); UNUSED(out);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_setting_get(GfxhostInstance *inst, const char *key, char *buf, uint32_t n, uint32_t *source) {
    UNUSED(inst); UNUSED(key); UNUSED(source);
    if (buf && n) buf[0] = 0;
    return GFXHOST_E_UNSUPPORTED;
}
uint32_t gfxhost_plugin_rule_id(GfxhostInstance *inst, uint32_t plugin_id, uint32_t rule_index) {
    UNUSED(inst); UNUSED(plugin_id); UNUSED(rule_index);
    return 0;
}
GfxhostResult gfxhost_destroy(GfxhostInstance *inst, uint32_t flags, uint32_t time_limit_ms) {
    UNUSED(inst); UNUSED(flags); UNUSED(time_limit_ms);
    return GFXHOST_E_UNSUPPORTED;
}
void gfxhost_reset(GfxhostInstance *inst) { UNUSED(inst); }
void gfxhost_cancel_waits(GfxhostInstance *inst) { UNUSED(inst); }

VkInstance gfxhost_vk_instance(GfxhostInstance *inst) { UNUSED(inst); return VK_NULL_HANDLE; }
GfxhostResult gfxhost_vk_surface_set(GfxhostInstance *inst, VkSurfaceKHR surface, uint32_t w, uint32_t h) {
    UNUSED(inst); UNUSED(surface); UNUSED(w); UNUSED(h);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_vk_handles(GfxhostInstance *inst, GfxhostVkHandles *out) {
    UNUSED(inst); UNUSED(out);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_vk_present_target(GfxhostInstance *inst, const GfxhostPresentTarget *t, GfxhostVkPresentTarget *out) {
    UNUSED(inst); UNUSED(t); UNUSED(out);
    return GFXHOST_E_UNSUPPORTED;
}

// B2 implements prep_add(n = 0, GFXHOST_PREP_LAST) only (the freeze step, CONTRACTS §1.12); the stub fails it too.
GfxhostResult gfxhost_prep_add(GfxhostInstance *inst, const GfxhostShaderBlob *blobs, uint32_t n, uint32_t flags) {
    UNUSED(inst); UNUSED(blobs); UNUSED(n); UNUSED(flags);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_add_variants(GfxhostInstance *inst, uint32_t plugin_id, const char *text, uint64_t len,
                               uint32_t format_version) {
    UNUSED(inst); UNUSED(plugin_id); UNUSED(text); UNUSED(len); UNUSED(format_version);
    return GFXHOST_E_UNSUPPORTED;
}
// Limits the real library enforces here: GFXHOST_MAX_RULES, GFXHOST_MAX_SNIPPET_BYTES, GFXHOST_MAX_GLSL_BYTES (total).
GfxhostResult gfxhost_add_shader_rules(GfxhostInstance *inst, uint32_t plugin_id, const GfxhostShaderRule *rules, uint32_t n,
                                   uint32_t hash_version, uint32_t *first_id_out) {
    UNUSED(inst); UNUSED(plugin_id); UNUSED(rules); UNUSED(n); UNUSED(hash_version); UNUSED(first_id_out);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_rule_state(GfxhostInstance *inst, uint32_t rule_id, GfxhostRuleState *out) {
    UNUSED(inst); UNUSED(rule_id); UNUSED(out);
    return GFXHOST_E_UNSUPPORTED;
}

GfxhostResult gfxhost_present_set(GfxhostInstance *inst, const GfxhostPresentState *s) {
    UNUSED(inst); UNUSED(s);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_present_set_at(GfxhostInstance *inst, uint64_t nvn_cmdbuf, const GfxhostPresentState *s) {
    UNUSED(inst); UNUSED(nvn_cmdbuf); UNUSED(s);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_scene_set(GfxhostInstance *inst, uint64_t nvn_cmdbuf, const GfxhostScene *s) {
    UNUSED(inst); UNUSED(nvn_cmdbuf); UNUSED(s);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_rule_enable(GfxhostInstance *inst, uint32_t rule_id, uint32_t on) {
    UNUSED(inst); UNUSED(rule_id); UNUSED(on);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_rule_enable_at(GfxhostInstance *inst, uint64_t nvn_cmdbuf, uint32_t rule_id, uint32_t on) {
    UNUSED(inst); UNUSED(nvn_cmdbuf); UNUSED(rule_id); UNUSED(on);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_cmd_marker(GfxhostInstance *inst, uint64_t nvn_cmdbuf, uint32_t plugin_id, uint64_t value) {
    UNUSED(inst); UNUSED(nvn_cmdbuf); UNUSED(plugin_id); UNUSED(value);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_signal(GfxhostInstance *inst, uint64_t nvn_cmdbuf, uint32_t sig, uint32_t arg) {
    UNUSED(inst); UNUSED(nvn_cmdbuf); UNUSED(sig); UNUSED(arg);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_pacing_set(GfxhostInstance *inst, const GfxhostPacing *p) {
    UNUSED(inst); UNUSED(p);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_set_render_scale(GfxhostInstance *inst, const GfxhostRenderScale *s) {
    UNUSED(inst); UNUSED(s);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_set_guest_clock(GfxhostInstance *inst, uint32_t num, uint32_t den, int64_t offset_ns) {
    UNUSED(inst); UNUSED(num); UNUSED(den); UNUSED(offset_ns);
    return GFXHOST_E_UNSUPPORTED;
}
uint64_t gfxhost_blocked_ns(GfxhostInstance *inst, void *guest_ctx) { UNUSED(inst); UNUSED(guest_ctx); return 0; }
uint64_t gfxhost_last_setter_seq(GfxhostInstance *inst) { UNUSED(inst); return 0; }

GfxhostResult gfxhost_ticket_state(GfxhostInstance *inst, GfxhostTicket t, uint32_t *state, uint64_t *user) {
    UNUSED(inst); UNUSED(t); UNUSED(state); UNUSED(user);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_readback_request(GfxhostInstance *inst, const GfxhostReadbackDesc *d, uint64_t user, GfxhostTicket *out) {
    UNUSED(inst); UNUSED(d); UNUSED(user); UNUSED(out);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_readback_take(GfxhostInstance *inst, GfxhostTicket t, void *dst, uint64_t cap, GfxhostReadbackInfo *info) {
    UNUSED(inst); UNUSED(t); UNUSED(dst); UNUSED(cap); UNUSED(info);
    return GFXHOST_E_UNSUPPORTED;
}

GfxhostResult gfxhost_events_open(GfxhostInstance *inst, uint64_t mask, uint32_t depth, uint32_t stats_level,
                              GfxhostEventQueue **out) {
    UNUSED(inst); UNUSED(mask); UNUSED(depth); UNUSED(stats_level); UNUSED(out);
    return GFXHOST_E_UNSUPPORTED;
}
uint32_t gfxhost_events_poll(GfxhostEventQueue *q, GfxhostEvent *out, uint32_t max) { UNUSED(q); UNUSED(out); UNUSED(max); return 0; }
void gfxhost_events_close(GfxhostEventQueue *q) { UNUSED(q); }
uint32_t gfxhost_device_state(GfxhostInstance *inst) { UNUSED(inst); return 0; }

GfxhostResult gfxhost_stats(GfxhostInstance *inst, uint64_t serial, GfxhostFrameRecord *out) {
    UNUSED(inst); UNUSED(serial); UNUSED(out);
    return GFXHOST_E_UNSUPPORTED;
}
uint32_t gfxhost_stats_passes(GfxhostInstance *inst, uint64_t serial, GfxhostPassRecord *out, uint32_t max) {
    UNUSED(inst); UNUSED(serial); UNUSED(out); UNUSED(max);
    return 0;
}
uint32_t gfxhost_hook_stats(GfxhostInstance *inst, GfxhostHookStats *out, uint32_t max) {
    UNUSED(inst); UNUSED(out); UNUSED(max);
    return 0;
}
uint32_t gfxhost_queue_stats(GfxhostInstance *inst, GfxhostQueueStats *out, uint32_t max) {
    UNUSED(inst); UNUSED(out); UNUSED(max);
    return 0;
}
GfxhostResult gfxhost_cache_state(GfxhostInstance *inst, GfxhostCacheState *out) {
    UNUSED(inst); UNUSED(out);
    return GFXHOST_E_UNSUPPORTED;
}
uint32_t gfxhost_run_jobs(GfxhostInstance *inst, uint32_t max_jobs) { UNUSED(inst); UNUSED(max_jobs); return 0; }
GfxhostResult gfxhost_caps(GfxhostInstance *inst, GfxhostCaps *out) { UNUSED(inst); UNUSED(out); return GFXHOST_E_UNSUPPORTED; }

GfxhostResult gfxhost_pack_open(GfxhostInstance *inst, const void *mem, uint64_t len, uint32_t flags, GfxhostPack **out) {
    UNUSED(inst); UNUSED(mem); UNUSED(len); UNUSED(flags); UNUSED(out);
    return GFXHOST_E_UNSUPPORTED;
}
void gfxhost_pack_close(GfxhostInstance *inst, GfxhostPack *p) { UNUSED(inst); UNUSED(p); }

GfxhostProc gfxhost_proc(GfxhostInstance *inst, const char *nvn_name) { UNUSED(inst); UNUSED(nvn_name); return NULL; }
uint32_t gfxhost_proc_count(GfxhostInstance *inst) { UNUSED(inst); return 0; }
const char *gfxhost_proc_name(GfxhostInstance *inst, uint32_t i) { UNUSED(inst); UNUSED(i); return NULL; }

#ifdef GFXHOST_TESTING
GfxhostResult gfxhost_test_fault_counts(GfxhostInstance *inst, uint32_t point, uint64_t *reached, uint64_t *fired) {
    UNUSED(inst); UNUSED(point); UNUSED(reached); UNUSED(fired);
    return GFXHOST_E_UNSUPPORTED;
}
uint32_t gfxhost_test_run_frames(GfxhostInstance *inst, uint32_t n) { UNUSED(inst); UNUSED(n); return 0; }
GfxhostResult gfxhost_test_mark_sampled(GfxhostInstance *inst, uint64_t key, uint32_t key_version) {
    UNUSED(inst); UNUSED(key); UNUSED(key_version);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_test_live(GfxhostTestLive *out) { UNUSED(out); return GFXHOST_E_UNSUPPORTED; }
#endif

// libgfxhost_util.a (port side, include/gfxhost_util.h)
GfxhostResult gfxhost_util_rules_load(const GfxhostUtilFiles *files, const char *path, GfxhostUtilRules *out) {
    UNUSED(files); UNUSED(path); UNUSED(out);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_util_rules_parse(const GfxhostUtilFiles *files, const char *base_dir, const char *text, uint64_t len,
                                   GfxhostUtilRules *out) {
    UNUSED(files); UNUSED(base_dir); UNUSED(text); UNUSED(len); UNUSED(out);
    return GFXHOST_E_UNSUPPORTED;
}
void gfxhost_util_rules_free(GfxhostUtilRules *r) { UNUSED(r); }
GfxhostResult gfxhost_util_settings_from_env(const GfxhostUtilAlias *aliases, uint32_t alias_count, GfxhostSetting **out,
                                         uint32_t *count_out) {
    UNUSED(aliases); UNUSED(alias_count); UNUSED(out); UNUSED(count_out);
    return GFXHOST_E_UNSUPPORTED;
}
void gfxhost_util_settings_free(GfxhostSetting *s, uint32_t count) { UNUSED(s); UNUSED(count); }
GfxhostResult gfxhost_util_settings_merge(const GfxhostSetting *user, uint32_t user_count, const GfxhostSetting *port_defaults,
                                      uint32_t port_count, GfxhostSetting **out, uint32_t *count_out) {
    UNUSED(user); UNUSED(user_count); UNUSED(port_defaults); UNUSED(port_count); UNUSED(out); UNUSED(count_out);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_util_cache_clear(const char *root, uint32_t flags) {
    UNUSED(root); UNUSED(flags);
    return GFXHOST_E_UNSUPPORTED;
}
GfxhostResult gfxhost_util_default_cache_root(char *buf, uint32_t n) {
    if (buf && n) buf[0] = 0;
    return GFXHOST_E_UNSUPPORTED;
}
