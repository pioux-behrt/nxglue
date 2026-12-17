// gfx-host: gfxhost_create / gfxhost_destroy / gfxhost_reset for B2 (CONTRACTS §1.2, §1.12): the whole config is checked
// first (all or nothing: nothing allocated, no file written on error), then copied, then a headless Vulkan
// instance and device are made (src/device/vk_setup.c, the code LASRecomp's SDL path uses), then the cache folders.
// No library thread is started (B2).
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "api.h"
#include "gfxhost_util.h"   // (the core settings table: gfxhost_util_setting_find)
#define XXH_INLINE_ALL
#include "xxhash.h"

pthread_mutex_t gfxhost__inst_lock = PTHREAD_MUTEX_INITIALIZER;
GfxhostInstance *gfxhost__live;
static uint64_t g_serial;   // the last instance serial handed out (under gfxhost__inst_lock)
#ifdef GFXHOST_TESTING
// white-box seam (tests/b2lib t_lib_wrap): the next create's serial is next (or 1 if next is 0)
void gfxhost__test_next_serial(uint64_t next) {
    pthread_mutex_lock(&gfxhost__inst_lock);
    g_serial = next - 1;
    pthread_mutex_unlock(&gfxhost__inst_lock);
}
#endif

#define CALL "gfxhost_create"

void gfxhost__log(GfxhostInstance *inst, uint32_t level, const char *fmt, ...) {
    if (!inst || !inst->host.log) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    inst->host.log(inst->host.host_ctx, level, buf);
}

// ---- host allocations during create, counted for GFXHOST_FAULT_ALLOC (faults.c)
static void *xalloc(GfxhostFaults *fs, size_t n) { return gfxhost__calloc(fs, 1, n); }
static char *xstrndup(GfxhostFaults *fs, const char *s, size_t n) {
    char *p = xalloc(fs, n + 1);
    if (p) memcpy(p, s, n);
    return p;
}

// ---- config checks
static int known_role(uint32_t r) { return r >= GFXHOST_ROLE_RENDER && r <= GFXHOST_ROLE_ENCODE; }

static const GfxhostPlugin *plugin_at(const GfxhostConfig *c, uint32_t i) {   // plugins, then effect modules' plugins
    return i < c->plugin_count ? c->plugins[i] : c->effects[i - c->plugin_count]->plugin;
}
static uint32_t plugin_total(const GfxhostConfig *c) { return c->plugin_count + c->effect_count; }

static GfxhostResult check_c1(const GfxhostConfig *c, const struct GfxhostTestConfig *t) {
    if (c->size < sizeof(GfxhostConfig)) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "config size %u, want %zu", c->size, sizeof(GfxhostConfig));
    if (!c->host) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "host is NULL");
    if (c->host->size < sizeof(GfxhostHost)) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "host size %u too small", c->host->size);
    if (c->host->platform && c->host->platform->size < sizeof(GfxhostPlatform))
        return gfxhost__fail(GFXHOST_E_INVALID, CALL, "host->platform size %u, want at least %zu", c->host->platform->size,
                           sizeof(GfxhostPlatform));
    if (!c->cache_root) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "cache_root is NULL (required)");
    if (c->plugin_count && !c->plugins) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin_count %u with plugins NULL", c->plugin_count);
    if (c->effect_count && !c->effects) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "effect_count %u with effects NULL", c->effect_count);
    if (c->setting_count && !c->settings) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "setting_count %u with settings NULL", c->setting_count);
    if (c->thread_count && !c->threads) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "thread_count %u with threads NULL", c->thread_count);
    if (c->region_count && !c->regions) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "region_count %u with regions NULL", c->region_count);
    if (c->format_count && !c->formats) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "format_count %u with formats NULL", c->format_count);
    if (c->vk) {   // the Vulkan handshake (gfxhost_vulkan.h), optional
        const GfxhostVkConfig *v = c->vk;
        if (v->size < sizeof *v) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "vk size %u, want %zu", v->size, sizeof *v);
        if (v->instance_extension_count && !v->instance_extensions)
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "vk->instance_extension_count with vk->instance_extensions NULL");
        for (uint32_t i = 0; i < v->instance_extension_count; i++)
            if (!v->instance_extensions[i]) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "vk->instance_extensions[%u] is NULL", i);
        if (v->surface && !v->instance)   // (a surface lives on an instance: it can't be on the library's, not made yet)
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "vk->surface without the vk->instance it was made on");
    }
    if (c->game_id_len > GFXHOST_MAX_GAME_ID)
        return gfxhost__fail(GFXHOST_E_INVALID, CALL, "game_id_len %u > %u", c->game_id_len, GFXHOST_MAX_GAME_ID);
    for (uint32_t i = 0; i < c->effect_count; i++) {
        const GfxhostEffectModule *m = c->effects[i];
        if (!m || m->size < sizeof *m) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "effect module %u: NULL or size too small", i);
        if (!m->name || !m->plugin) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "effect module %u: name or plugin NULL", i);
    }
    for (uint32_t i = 0; i < plugin_total(c); i++) {
        const GfxhostPlugin *p = i < c->plugin_count ? c->plugins[i] : c->effects[i - c->plugin_count]->plugin;
        if (!p || p->size < sizeof *p) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %u: NULL or size too small", i + 1);
        const char *nm = p->name ? p->name : "(unnamed)";
        if (!p->name) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %u: name is NULL", i + 1);
        if (p->rule_count && !p->rules) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: rule_count with rules NULL", nm);
        if (p->target_rule_count && !p->target_rules) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: target_rules NULL", nm);
        if (p->texture_rule_count && !p->texture_rules) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: texture_rules NULL", nm);
        if (p->snippet_count && !p->snippets) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: snippets NULL", nm);
        if (p->pass_count && !p->passes) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: passes NULL", nm);
        if (p->need_count && !p->needs) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: needs NULL", nm);
        if (p->variants_len && !p->variants) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: variants NULL", nm);
        for (uint32_t k = 0; k < p->rule_count; k++)
            if (p->rules[k].size != sizeof(GfxhostShaderRule) || (p->rules[k].replace_len && !p->rules[k].replace))
                return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: rule %u size %u or replace NULL", nm, k, p->rules[k].size);
        for (uint32_t k = 0; k < p->target_rule_count; k++)
            if (p->target_rules[k].size != sizeof(GfxhostTargetRule)) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: target rule %u size", nm, k);
        for (uint32_t k = 0; k < p->texture_rule_count; k++)
            if (p->texture_rules[k].size != sizeof(GfxhostTextureRule)) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: texture rule %u size", nm, k);
        for (uint32_t k = 0; k < p->snippet_count; k++)
            if (p->snippets[k].size != sizeof(GfxhostSnippet) || (p->snippets[k].len && !p->snippets[k].glsl))
                return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: snippet %u size or glsl NULL", nm, k);
        for (uint32_t k = 0; k < p->pass_count; k++)
            if (p->passes[k].size != sizeof(GfxhostPassDesc)) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: pass %u size", nm, k);
        for (uint32_t k = 0; k < p->need_count; k++)
            if (p->needs[k].size != sizeof(GfxhostModuleReq) || !p->needs[k].module)
                return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: module requirement %u size or name", nm, k);
    }
    for (uint32_t i = 0; i < c->setting_count; i++) {
        const GfxhostSetting *s = &c->settings[i];
        if (s->size != sizeof *s) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "setting %u: size %u, want %zu", i, s->size, sizeof *s);
        if (!s->key || !s->value) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "setting %u: key or value NULL", i);
    }
    for (uint32_t i = 0; i < c->region_count; i++)
        if (c->regions[i].size != sizeof(GfxhostGuestRegion))
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "region %u: size %u, want %zu", i, c->regions[i].size, sizeof(GfxhostGuestRegion));
    for (uint32_t i = 0; i < c->thread_count; i++)
        if (c->threads[i].size != sizeof(GfxhostThreadPlacement))
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "placement %u: size %u", i, c->threads[i].size);
    for (uint32_t i = 0; i < c->format_count; i++)
        if (c->formats[i].size != sizeof(GfxhostFormatOverride)) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "format %u: size", i);
#ifdef GFXHOST_TESTING
    if (t) {
        if (t->size < sizeof *t) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "testing size %u too small", t->size);
        if (t->fault_count && !t->faults) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "fault_count with faults NULL");
        uint32_t nf = t->fault_count < GFXHOST_MAX_FAULTS + 1 ? t->fault_count : GFXHOST_MAX_FAULTS + 1;
        for (uint32_t i = 0; i < nf; i++)
            if (t->faults[i].size != sizeof(GfxhostFault)) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "fault %u: size", i);
    }
#else
    (void)t;
#endif
    return GFXHOST_OK;
}

static GfxhostResult check_abi(const GfxhostConfig *c) {
    if (!NXGLUE_ABI_OK(c->host_abi))   // the one library version (nxglue_abi.h, S2L F2): new fields go by size
        return gfxhost__fail(GFXHOST_E_ABI, CALL, "host_abi %u, this library is NXGLUE_ABI %u (rebuild the port against it)",
                             c->host_abi, (unsigned)NXGLUE_ABI);
    for (uint32_t i = 0; i < plugin_total(c); i++) {
        const GfxhostPlugin *p = plugin_at(c, i);
        if (p->abi != GFXHOST_PLUGIN_ABI)
            return gfxhost__fail(GFXHOST_E_ABI, CALL, "plugin %s: abi %u, this library is %u", p->name, p->abi, GFXHOST_PLUGIN_ABI);
    }
    return GFXHOST_OK;
}

static GfxhostResult check_unsupported(const GfxhostConfig *c) {
    if (c->flags & GFXHOST_CFG_RESERVED_DEVICE_RECREATE)
        return gfxhost__fail(GFXHOST_E_UNSUPPORTED, CALL, "GFXHOST_CFG_RESERVED_DEVICE_RECREATE is reserved");
    if (c->device_recreate_reserved)
        return gfxhost__fail(GFXHOST_E_UNSUPPORTED, CALL, "device_recreate_reserved must be 0");
    uint32_t api = c->nvn_api ? c->nvn_api : GFXHOST__NVN_API_DEFAULT;
    if (api > GFXHOST__NVN_API_DEFAULT)
        return gfxhost__fail(GFXHOST_E_UNSUPPORTED, CALL, "nvn_api %u.%u is newer than this library's %u.%u", api >> 16,
                           api & 0xFFFFu, GFXHOST__NVN_API_DEFAULT >> 16, GFXHOST__NVN_API_DEFAULT & 0xFFFFu);
#ifndef GFXHOST_TESTING
    if (c->testing) return gfxhost__fail(GFXHOST_E_UNSUPPORTED, CALL, "testing config given to a release build");
#endif
    for (uint32_t i = 0; i < plugin_total(c); i++) {
        const GfxhostPlugin *p = plugin_at(c, i);
        if (p->variants_len && p->variants_format != GFXHOST_VARIANTS_FMT_V1)
            return gfxhost__fail(GFXHOST_E_UNSUPPORTED, CALL, "plugin %s: variants_format %u", p->name, p->variants_format);
    }
    return GFXHOST_OK;
}

// all snippets and replacements of the config, every plugin and effect module (GFXHOST_MAX_GLSL_BYTES)
static uint64_t config_glsl_bytes(const GfxhostConfig *c) {
    uint64_t b = 0;
    for (uint32_t i = 0; i < plugin_total(c); i++) {
        const GfxhostPlugin *p = plugin_at(c, i);
        for (uint32_t k = 0; k < p->snippet_count; k++) b += p->snippets[k].len;
        b += gfxhost__rules_glsl_bytes(p->rules, p->rule_count);
    }
    return b;
}

static GfxhostResult check_limits(const GfxhostConfig *c, const struct GfxhostTestConfig *t) {
    size_t rl = strlen(c->cache_root);
    if (rl > GFXHOST_MAX_CACHE_ROOT_BYTES)
        return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "cache_root is %zu bytes (limit %u)", rl, GFXHOST_MAX_CACHE_ROOT_BYTES);
    if (c->usage_manifest && strlen(c->usage_manifest) >= GFXHOST_CACHE_PATH_MAX)
        return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "usage_manifest is %zu bytes (limit %u)", strlen(c->usage_manifest),
                           GFXHOST_CACHE_PATH_MAX - 1);
    if (plugin_total(c) > GFXHOST_MAX_PLUGINS)
        return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "%u plugins and effect modules (limit %u)", plugin_total(c), GFXHOST_MAX_PLUGINS);
    if (c->region_count > GFXHOST_MAX_REGIONS)
        return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "%u regions (limit %u)", c->region_count, GFXHOST_MAX_REGIONS);
    if (c->setting_count > GFXHOST_MAX_SETTINGS)
        return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "%u settings (limit %u)", c->setting_count, GFXHOST_MAX_SETTINGS);
    for (uint32_t i = 0; i < c->setting_count; i++) {
        if (strlen(c->settings[i].key) > GFXHOST_MAX_SETTING_KEY)
            return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "setting %u: key longer than %u bytes", i, GFXHOST_MAX_SETTING_KEY);
        if (strlen(c->settings[i].value) > GFXHOST_MAX_SETTING_VALUE)
            return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "setting %s: value longer than %u bytes", c->settings[i].key,
                               GFXHOST_MAX_SETTING_VALUE);
    }
    if (c->thread_count > GFXHOST_MAX_THREAD_PLACEMENTS)
        return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "%u placements (limit %u)", c->thread_count, GFXHOST_MAX_THREAD_PLACEMENTS);
#ifdef GFXHOST_TESTING
    if (t && t->fault_count > GFXHOST_MAX_FAULTS)
        return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "%u faults (limit %u)", t->fault_count, GFXHOST_MAX_FAULTS);
#else
    (void)t;
#endif
    uint64_t rules = 0;
    for (uint32_t i = 0; i < plugin_total(c); i++) {
        const GfxhostPlugin *p = plugin_at(c, i);
        if (p->target_rule_count > GFXHOST_MAX_TARGET_RULES)
            return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "plugin %s: %u target rules (limit %u)", p->name, p->target_rule_count, GFXHOST_MAX_TARGET_RULES);
        if (p->texture_rule_count > GFXHOST_MAX_TEXTURE_RULES)
            return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "plugin %s: %u texture rules (limit %u)", p->name, p->texture_rule_count, GFXHOST_MAX_TEXTURE_RULES);
        if (p->snippet_count > GFXHOST_MAX_SNIPPETS)
            return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "plugin %s: %u snippets (limit %u)", p->name, p->snippet_count, GFXHOST_MAX_SNIPPETS);
        if (p->pass_count > GFXHOST_MAX_PASSES)
            return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "plugin %s: %u passes (limit %u)", p->name, p->pass_count, GFXHOST_MAX_PASSES);
        if (p->variants_len > GFXHOST_MAX_VARIANT_TEXT)
            return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "plugin %s: variant text %llu bytes (limit %u)", p->name,
                               (unsigned long long)p->variants_len, GFXHOST_MAX_VARIANT_TEXT);
        for (uint32_t k = 0; k < p->snippet_count; k++)
            if (p->snippets[k].len > GFXHOST_MAX_SNIPPET_BYTES)
                return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "plugin %s: snippet %u is %u bytes (limit %u)", p->name, k,
                                   p->snippets[k].len, GFXHOST_MAX_SNIPPET_BYTES);
        for (uint32_t k = 0; k < p->rule_count; k++)
            if (p->rules[k].note && strnlen(p->rules[k].note, GFXHOST_MAX_RULE_NOTE_BYTES + 1) > GFXHOST_MAX_RULE_NOTE_BYTES)
                return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "plugin %s: rule %u: note over %u bytes (GFXHOST_MAX_RULE_NOTE_BYTES)",
                                   p->name, k, GFXHOST_MAX_RULE_NOTE_BYTES);
        for (uint32_t k = 0; k < p->rule_count; k++)
            if (p->rules[k].replace && p->rules[k].replace_len > GFXHOST_MAX_SNIPPET_BYTES)
                return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "plugin %s: rule %u replacement is %u bytes (limit %u)", p->name,
                                   k, p->rules[k].replace_len, GFXHOST_MAX_SNIPPET_BYTES);
        rules += p->rule_count;
    }
    if (rules > GFXHOST_MAX_RULES)
        return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "%llu shader rules (limit %u)", (unsigned long long)rules, GFXHOST_MAX_RULES);
    uint64_t glsl = config_glsl_bytes(c);
    if (glsl > GFXHOST_MAX_GLSL_BYTES)
        return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "%llu bytes of snippet and replacement GLSL (GFXHOST_MAX_GLSL_BYTES %u)",
                           (unsigned long long)glsl, GFXHOST_MAX_GLSL_BYTES);
    return GFXHOST_OK;
}

static int plugin_hooks_ok(const GfxhostPlugin *p) {
    const uint64_t w = p->interest;
    if (!!(w & GFXHOST_WANT_DRAW) != !!p->on_draw) return 0;
    if (!!(w & GFXHOST_WANT_TARGET) != !!p->on_target_create) return 0;
    if (!!(w & GFXHOST_WANT_SHADER) != !!p->on_shader) return 0;
    if (!!(w & GFXHOST_WANT_TEXTURE) != !!p->on_texture) return 0;
    if (p->on_texture_data && !(w & GFXHOST_WANT_TEXTURE)) return 0;
    return 1;
}

static GfxhostResult check_content(const GfxhostConfig *c, const struct GfxhostTestConfig *t) {
    for (uint32_t i = 0; i < c->setting_count; i++) {
        const char *k = c->settings[i].key;
        if (!(strncmp(k, "GFXHOST_", 8) == 0 && k[8]) && !(strncmp(k, "NXGLUE_", 7) == 0 && k[7]))
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "setting \"%s\": keys are GFXHOST_* or NXGLUE_* names (the port maps its own)", k);
        for (uint32_t j = 0; j < i; j++)
            if (strcmp(c->settings[j].key, k) == 0)
                return gfxhost__fail(GFXHOST_E_INVALID, CALL, "setting %s is given twice", k);
        uint32_t o = c->settings[i].origin;   // (r12)
        if (o != GFXHOST_SETTING_ORIGIN_USER && o != GFXHOST_SETTING_ORIGIN_PORT)
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "setting %s: unknown origin %u", k, o);
        const GfxhostSettingInfo *si = gfxhost_util_setting_find(k);
        if (o == GFXHOST_SETTING_ORIGIN_PORT && si && !(si->flags & GFXHOST_SETTING_INFO_PORT))   // (r15, CONTRACTS §1.14: e.g. NXGLUE_DEBUG_TEST=whole_heap)
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "setting %s: user only, a port default may not set it", k);
        if (o == GFXHOST_SETTING_ORIGIN_USER && si && (si->flags & GFXHOST_SETTING_INFO_PORT_ONLY))   // (a game fact, CONTRACTS §1.14)
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "setting %s: a port value only, its origin is GFXHOST_SETTING_ORIGIN_PORT", k);
        if (o == GFXHOST_SETTING_ORIGIN_PORT && gfxhost__is_knob(k))
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "setting %s: a port default for a library knob (knobs are device policy)", k);
    }
    for (uint32_t i = 0; i < c->region_count; i++) {   // the reservation kind (CONTRACTS §1.2 r10)
        const GfxhostGuestRegion *g = &c->regions[i];
        if (g->reserve_kind == GFXHOST_RESERVE_PORT) {
            if (g->os_reserved[0] || g->os_reserved[1])
                return gfxhost__fail(GFXHOST_E_INVALID, CALL, "region %u: os_reserved must be 0 for GFXHOST_RESERVE_PORT", g->id);
        } else if (g->reserve_kind == GFXHOST_RESERVE_LIBRARY) {
            if (g->os_reserved[0] != gfxhost__reserve_tag() || g->os_reserved[1] < g->reserved_len)
                return gfxhost__fail(GFXHOST_E_INVALID, CALL, "region %u: GFXHOST_RESERVE_LIBRARY, but not made by gfxhost_guest_reserve", g->id);
        } else {
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "region %u: unknown reserve_kind %u", g->id, g->reserve_kind);
        }
    }
    {   // (H10, CONTRACTS §1.2) each region: a length, aligned to 2 MB and the host page, no overlap with another
        const uint64_t mb2 = 2ull << 20;
        long hpl = sysconf(_SC_PAGESIZE);
        const uint64_t hp = hpl > 0 ? (uint64_t)hpl : 4096u;
        for (uint32_t i = 0; i < c->region_count; i++) {
            const GfxhostGuestRegion *g = &c->regions[i];
            uint64_t hb = (uint64_t)(uintptr_t)g->host_base;
            if (!g->reserved_len || g->reserved_len % hp)
                return gfxhost__fail(GFXHOST_E_INVALID, CALL, "region %u: reserved_len %#llx (nonzero, a multiple of the host "
                                     "page %#llx)", g->id, (unsigned long long)g->reserved_len, (unsigned long long)hp);
            if (!hb || hb % mb2 || hb % hp)
                return gfxhost__fail(GFXHOST_E_INVALID, CALL, "region %u: host_base %p not aligned to 2 MB and the host page",
                                     g->id, g->host_base);
            if (g->page < 4096 || (g->page & (g->page - 1)) || g->guest_base % g->page || g->reserved_len % g->page)
                return gfxhost__fail(GFXHOST_E_INVALID, CALL, "region %u: page %u (a power of two from 4096; guest_base and "
                                     "reserved_len multiples of it)", g->id, g->page);
            if (g->guest_base + g->reserved_len < g->guest_base || hb + g->reserved_len < hb)
                return gfxhost__fail(GFXHOST_E_INVALID, CALL, "region %u: the range wraps", g->id);
            for (uint32_t k = 0; k < i; k++) {
                const GfxhostGuestRegion *o = &c->regions[k];
                uint64_t ob = (uint64_t)(uintptr_t)o->host_base;
                if (g->id == o->id)
                    return gfxhost__fail(GFXHOST_E_INVALID, CALL, "regions %u and %u: the same id %u", k, i, g->id);
                if (g->guest_base < o->guest_base + o->reserved_len && o->guest_base < g->guest_base + g->reserved_len)
                    return gfxhost__fail(GFXHOST_E_INVALID, CALL, "regions %u and %u: guest ranges overlap", o->id, g->id);
                if (hb < ob + o->reserved_len && ob < hb + g->reserved_len)
                    return gfxhost__fail(GFXHOST_E_INVALID, CALL, "regions %u and %u: host ranges overlap", o->id, g->id);
            }
        }
    }
    for (uint32_t i = 0; i < c->thread_count; i++) {
        uint32_t r = c->threads[i].role;
        if (!known_role(r)) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "placement %u: unknown role %u", i, r);
        for (uint32_t j = 0; j < i; j++)
            if (c->threads[j].role == r) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "placement %u: role %u placed twice", i, r);
        if (c->threads[i].cpu_kind > GFXHOST_CPU_EFFICIENT)
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "placement %u: unknown cpu_kind %u", i, c->threads[i].cpu_kind);
        if (c->threads[i].prio_class > GFXHOST_PRIO_CLASS_LATENCY)
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "placement %u: unknown prio_class %u", i, c->threads[i].prio_class);
    }
#ifdef GFXHOST_TESTING
    if (t) {
        if (t->force_device_class > GFXHOST_DEVCLASS_QCOM)
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "force_device_class %u unknown", t->force_device_class);
        if (t->force_perf_tier > GFXHOST_TIER_HIGH)
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "force_perf_tier %u unknown", t->force_perf_tier);
    }
#else
    (void)t;
#endif
    for (uint32_t i = 0; i < plugin_total(c); i++) {
        const GfxhostPlugin *p = plugin_at(c, i);
        if (!plugin_hooks_ok(p))
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: interest bits and hooks disagree (PLUGINS ABI rule 5)", p->name);
        for (uint32_t k = 0; k < p->snippet_count; k++) {
            const GfxhostSnippet *s = &p->snippets[k];
            if (s->kind < GFXHOST_SNIP_VS_PROLOGUE || s->kind > GFXHOST_SNIP_PATCH)
                return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: snippet %u has unknown kind %u", p->name, k, s->kind);
            const char *v = gfxhost__glsl_abi_violation(s->glsl, s->len);
            if (v) return gfxhost__fail(GFXHOST_E_GLSL_ABI, CALL, "plugin %s: snippet %u uses %s (GFXHOST_GLSL_ABI %u)", p->name, k, v, GFXHOST_GLSL_ABI);
        }
        if (p->rule_count) {
            char owner[96];
            snprintf(owner, sizeof owner, "plugin %s", p->name);
            GfxhostResult r = gfxhost__rules_check(CALL, owner, p->rules, p->rule_count, p->hash_version, UINT32_MAX, UINT64_MAX);
            if (r) return r;
        }
        if (p->variants_len) {
            uint64_t bad = gfxhost__variants_bad_line(p->variants, p->variants_len);
            if (bad) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "plugin %s: variant text line %llu is malformed", p->name, (unsigned long long)bad);
        }
    }
    // exclusive edits: one owner per bit across plugins and effect modules
    for (uint32_t i = 0; i < plugin_total(c); i++)
        for (uint32_t j = 0; j < i; j++) {
            uint64_t both = plugin_at(c, i)->exclusive & plugin_at(c, j)->exclusive & 0x3Full;
            if (both)
                return gfxhost__fail(GFXHOST_E_CONFLICT, CALL, "plugins %s and %s both claim exclusive edit bits 0x%llx",
                                   plugin_at(c, j)->name, plugin_at(c, i)->name, (unsigned long long)both);
        }
    for (uint32_t i = 0; i < plugin_total(c); i++) {
        const GfxhostPlugin *p = plugin_at(c, i);
        for (uint32_t k = 0; k < p->need_count; k++) {
            const GfxhostModuleReq *q = &p->needs[k];
            const GfxhostEffectModule *m = NULL;
            for (uint32_t e = 0; e < c->effect_count && !m; e++)
                if (strcmp(c->effects[e]->name, q->module) == 0) m = c->effects[e];
            if (!m) return gfxhost__fail(GFXHOST_E_MODULE_VERSION, CALL, "plugin %s needs effect module %s, which isn't in the config", p->name, q->module);
            if (m->api < q->min_api)
                return gfxhost__fail(GFXHOST_E_MODULE_VERSION, CALL, "plugin %s needs %s API %u, the module has %u", p->name,
                                   q->module, q->min_api, m->api);
        }
    }
    return GFXHOST_OK;
}

// ---- cache folders (CONTRACTS §1.2 r6, §2.5): mkdir -p, mode 0700; on error the folders made here are removed,
// newest first. The list grows with the path (every component may be new), and its room is made before each
// mkdir, so a folder is never made without a place to record it.
typedef struct Made {
    char **path;
    uint32_t n, cap;
    GfxhostFaults *fs;
} Made;
static void made_free(Made *m) {
    for (uint32_t i = 0; i < m->n; i++) gfxhost__free(m->path[i]);
    gfxhost__free(m->path);
    m->path = NULL, m->n = m->cap = 0;
}
static void made_undo(Made *m) {
    for (uint32_t i = m->n; i > 0; i--) rmdir(m->path[i - 1]);
    made_free(m);
}
static GfxhostResult mkdir_p(const char *path, Made *m) {
    char p[GFXHOST_CACHE_PATH_MAX];
    snprintf(p, sizeof p, "%s", path);
    size_t n = strlen(p);
    for (size_t i = 1; i <= n; i++) {
        if (p[i] != '/' && p[i] != 0) continue;
        if (p[i - 1] == '/') continue;
        char save = p[i];
        p[i] = 0;
        if (m->n == m->cap) {
            uint32_t cap = m->cap ? m->cap * 2 : 16;
            char **g = gfxhost__realloc(m->fs, m->path, cap * sizeof *g);
            if (!g) return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "the cache folder list (%u entries)", cap);
            m->path = g, m->cap = cap;
        }
        char *rec = xstrndup(m->fs, p, i);
        if (!rec) return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "the cache folder list (%s)", p);
        int made = mkdir(p, 0700) == 0, e = errno;
        if (made) {
            chmod(p, 0700);   // (a umask can only clear bits; this keeps exactly 0700)
            m->path[m->n++] = rec;
        } else {
            gfxhost__free(rec);
            if (e != EEXIST) return gfxhost__fail(GFXHOST_E_IO, CALL, "mkdir %s: %s", p, strerror(e));
        }
        p[i] = save;
    }
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))
        return gfxhost__fail(GFXHOST_E_IO, CALL, "mkdir %s: %s", path, strerror(ENOTDIR));
    return GFXHOST_OK;
}

// the plain form for later folders (the per-game folder at the freeze): nothing to undo, errno on failure
int gfxhost__mkdir_p(const char *path) {
    char p[GFXHOST_CACHE_PATH_MAX];
    int n = snprintf(p, sizeof p, "%s", path);
    if (n < 0 || (size_t)n >= sizeof p) return errno = ENAMETOOLONG, -1;
    for (int i = 1; i <= n; i++) {
        if (p[i] != '/' && p[i] != 0) continue;
        if (p[i - 1] == '/') continue;
        char save = p[i];
        p[i] = 0;
        if (mkdir(p, 0700) == 0) chmod(p, 0700);
        else if (errno != EEXIST) return -1;
        p[i] = save;
    }
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) return errno = ENOTDIR, -1;
    return 0;
}

static void hex(char *out, const uint8_t *b, uint32_t n) {
    static const char d[] = "0123456789abcdef";
    for (uint32_t i = 0; i < n; i++) out[2 * i] = d[b[i] >> 4], out[2 * i + 1] = d[b[i] & 15];
    out[2 * n] = 0;
}

// Every path create builds must fit its buffer (GFXHOST_CACHE_PATH_MAX with the NUL); one that doesn't is E_LIMIT,
// never cut short. An absolute cache_root within GFXHOST_MAX_CACHE_ROOT_BYTES always fits (§6); a relative one is
// joined to the working folder first, and that can be longer. The check is against the longest names the run may
// use (a 32-byte config id: games/id-<64 hex>, pipelines-id-<64 hex>.bin), so a fallback id frozen later fits too.
static GfxhostResult path_too_long(const GfxhostConfig *c, const char *what, size_t need) {
    return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "cache_root \"%.64s%s\" (%s): the %s path needs %zu bytes, more than "
                       "GFXHOST_CACHE_PATH_MAX (%u)", c->cache_root, strlen(c->cache_root) > 64 ? "..." : "",
                       c->cache_root[0] == '/' ? "absolute" : "joined to the working folder", what, need,
                       GFXHOST_CACHE_PATH_MAX);
}
#define PATH(buf, what, ...) do { int n_ = snprintf(buf, sizeof buf, __VA_ARGS__); \
    if (n_ < 0 || (size_t)n_ >= sizeof buf) return path_too_long(c, what, n_ < 0 ? sizeof buf : (size_t)n_ + 1); } while (0)

static GfxhostResult make_cache_folders(GfxhostInstance *inst, const GfxhostConfig *c, Made *made) {
    char root[GFXHOST_CACHE_PATH_MAX];
    // GFXHOST_CACHE_PRIVATE=<dir>: that folder is the root instead
    const char *priv = gfxhost__setting_lookup(inst, "GFXHOST_CACHE_PRIVATE", NULL);
    const char *given = priv && priv[0] ? priv : c->cache_root;
    if (given[0] == '/') PATH(root, "cache root", "%s", given);
    else {
        char cwd[GFXHOST_CACHE_PATH_MAX];
        if (!getcwd(cwd, sizeof cwd)) {
            if (errno == ERANGE) return path_too_long(c, "working folder", sizeof cwd + 1);
            return gfxhost__fail(GFXHOST_E_IO, CALL, "getcwd: %s", strerror(errno));
        }
        PATH(root, "cache root", "%s/%s", cwd, given);
    }
    size_t rl = strlen(root);
    while (rl > 1 && root[rl - 1] == '/') root[--rl] = 0;
    char uuid[2 * VK_UUID_SIZE + 1], driver[GFXHOST_CACHE_PATH_MAX], longest[GFXHOST_CACHE_PATH_MAX];
    hex(uuid, inst->vk.props->pipelineCacheUUID, VK_UUID_SIZE);
    PATH(driver, "driver folder", "%s/v%u/driver/%s-%016llx", root, GFXHOST_CACHE_FORMAT, uuid,
         (unsigned long long)gfxhost__driver_env_hash());
    char idmax[2 * GFXHOST_MAX_GAME_ID + 1];
    memset(idmax, 'f', sizeof idmax - 1);
    idmax[sizeof idmax - 1] = 0;
    PATH(longest, "per-game folder", "%s/v%u/games/id-%s", root, GFXHOST_CACHE_FORMAT, idmax);
    PATH(longest, "pipeline cache", "%s/pipelines-id-%s.bin", driver, idmax);
    // the names, all checked before the first folder is made
    GfxhostCacheState *cs = &inst->cache;
    if (c->game_id_len) {
        char idhex[2 * GFXHOST_MAX_GAME_ID + 1];
        hex(idhex, c->game_id, c->game_id_len);
        PATH(cs->id_name, "id name", "id-%s", idhex);
        PATH(cs->game_dir, "per-game folder", "%s/v%u/games/%s", root, GFXHOST_CACHE_FORMAT, cs->id_name);
        PATH(cs->pipeline_file, "pipeline cache", "%s/pipelines-%s.bin", driver, cs->id_name);
    } else {
        PATH(cs->pipeline_file, "pipeline cache", "%s/pipelines-_noid.bin", driver);
    }
    PATH(inst->root, "cache root", "%s", root);
    PATH(inst->driver_dir, "driver folder", "%s", driver);
    GfxhostResult r;
    if ((r = mkdir_p(root, made)) || (r = mkdir_p(driver, made))) return r;
    if (c->game_id_len) {
        if ((r = mkdir_p(cs->game_dir, made))) return r;
        cs->id_state = GFXHOST_ID_CONFIG;   // prewarm starts once the instance is made (gfxhost_create)
        cs->prewarm_state = (c->flags & GFXHOST_CFG_NO_PREWARM) ? GFXHOST_PREWARM_OFF : GFXHOST_PREWARM_WAITING;
    } else {
        cs->id_state = GFXHOST_ID_OPEN;
        cs->prewarm_state = (c->flags & GFXHOST_CFG_NO_PREWARM) ? GFXHOST_PREWARM_OFF : GFXHOST_PREWARM_WAITING;
    }
    return GFXHOST_OK;
}
#undef PATH

// ---- Vulkan (headless)
static void vk_log(void *ctx, const char *text) {
    GfxhostInstance *inst = ctx;
    char line[2048];
    snprintf(line, sizeof line, "%s", text);
    size_t n = strlen(line);
    while (n && line[n - 1] == '\n') line[--n] = 0;
    gfxhost__log(inst, GFXHOST_LOG_DEBUG, "%s", line);
}

// Apple: MoltenVK is a portability driver, listed only on an instance with VK_KHR_portability_enumeration and
// VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR (gfxhost__vk_create_instance sets the flag when it is enabled)
static const char *const g_lib_exts[] = {
    VK_KHR_SURFACE_EXTENSION_NAME,
#ifdef __APPLE__
    VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME,
#endif
};

uint32_t gfxhost_vk_instance_extensions(const char **out, uint32_t max) {
    uint32_t n = (uint32_t)(sizeof g_lib_exts / sizeof g_lib_exts[0]);
    for (uint32_t i = 0; out && i < n && i < max; i++) out[i] = g_lib_exts[i];
    return n;
}

// vk_setup.c releases what it allocates with free(): counted for GFXHOST_FAULT_ALLOC, not as live (gfxhost_test_live)
static void *vk_calloc(void *ctx, size_t n, size_t size) { return gfxhost__calloc_untracked(ctx, n, size); }

static void drop_vki(GfxhostInstance *inst, VkInstance *vki) {   // (the port's instance stays the port's)
    if (!inst->vki_port && *vki) vkDestroyInstance(*vki, NULL);
    *vki = VK_NULL_HANDLE;
}

// The device on the port's instance with a surface (D23): the best device if a queue of it can present there, else
// the first that can (a hybrid laptop's other GPU); none: E_NO_PRESENT. pick_device itself is the core's too, so it
// stays as it is
// (r48) the test settings that make the device look older (src/device/device.h GfxhostVkForce): NXGLUE_DEBUG_TEST=force_vk12
// (1 / 12: used at 1.2, 11: at 1.1), NXGLUE_DEBUG_TEST=spirv_max, NXGLUE_DEBUG_FACT=vk_hide; NXGLUE_DEBUG_FEATURE=spirv_above_api (the device-fact rule)
static const GfxhostVkForce *force_vk(GfxhostInstance *inst) {
    const char *v = gfxhost__setting_lookup(inst, "NXGLUE_DEBUG_TEST:force_vk12", NULL);
    const char *sm = gfxhost__setting_lookup(inst, "NXGLUE_DEBUG_TEST:spirv_max", NULL);
    const char *ab = gfxhost__setting_lookup(inst, "NXGLUE_DEBUG_FEATURE:spirv_above_api", NULL);
    int n = v ? atoi(v) : 0;
    GfxhostVkForce *f = &inst->vk.force;
    f->api_max = n == 11 ? VK_API_VERSION_1_1 : n ? VK_API_VERSION_1_2 : 0;
    f->spirv_max = sm ? (uint32_t)atoi(sm) : 0;
    f->hide = gfxhost__setting_lookup(inst, "NXGLUE_DEBUG_FACT:vk_hide", NULL);
    f->spirv_above_api = ab ? atoi(ab) : 0;
    return f;
}

static int pick_presenting(GfxhostInstance *inst, VkInstance vki, VkSurfaceKHR sf, GfxhostFaults *fs, GfxhostVkPick *pk) {
    const char *sel = gfxhost__setting_lookup(inst, "NXGLUE_GPU", NULL);
    int pr = gfxhost__vk_pick_device(vki, sf, -1, sel, force_vk(inst), vk_log, inst, vk_calloc, fs, pk);
    if (pr != GFXHOST__VK_PICK_NO_QUEUE) return pr;
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(vki, &n, NULL);
    for (uint32_t i = 0; i < n; i++) {
        pr = gfxhost__vk_pick_device(vki, sf, (int)i, NULL, force_vk(inst), vk_log, inst, vk_calloc, fs, pk);
        if (pr == GFXHOST__VK_PICK_OK || pr == GFXHOST__VK_PICK_NO_MEMORY) return pr;
    }
    return GFXHOST__VK_PICK_NO_QUEUE;
}

static GfxhostResult vk_up(GfxhostInstance *inst, const GfxhostConfig *c, GfxhostFaults *fs, VkInstance *vki) {
    const VkSurfaceKHR sf = c->vk ? c->vk->surface : VK_NULL_HANDLE;
    VkResult r;
    GfxhostVkPick pk;
    int pr;
    if (c->vk && c->vk->instance) {   // the port's instance (D23): used as given, its extensions are the port's choice
        *vki = c->vk->instance;
        inst->vki_port = 1;
        pr = sf ? pick_presenting(inst, *vki, sf, fs, &pk)
                : gfxhost__vk_pick_device(*vki, VK_NULL_HANDLE, -1, gfxhost__setting_lookup(inst, "NXGLUE_GPU", NULL),
                                          force_vk(inst), vk_log, inst, vk_calloc, fs, &pk);
        goto picked;
    }
    // every extension the port asked for (none is dropped: one the loader lacks fails vkCreateInstance), plus the
    // library's own where the loader has them
    const uint32_t n_lib = (uint32_t)(sizeof g_lib_exts / sizeof g_lib_exts[0]);
    const uint32_t n_port = c->vk ? c->vk->instance_extension_count : 0;
    const char **ext = gfxhost__calloc(fs, (size_t)n_port + n_lib, sizeof *ext);
    if (!ext) return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "the instance extension list (Vulkan setup)");
    uint32_t n = 0;
    for (uint32_t i = 0; i < n_port; i++) ext[n++] = c->vk->instance_extensions[i];
    uint32_t have_n = 0;
    VkExtensionProperties *have = NULL;
    if (vkEnumerateInstanceExtensionProperties(NULL, &have_n, NULL) < 0) have_n = 0;
    if (have_n) {
        have = gfxhost__calloc(fs, have_n, sizeof *have);
        if (!have) {
            gfxhost__free(ext);
            return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "the loader's extension list (Vulkan setup)");
        }
        if (vkEnumerateInstanceExtensionProperties(NULL, &have_n, have) < 0) have_n = 0;
    }
    for (uint32_t i = 0; i < n_lib; i++) {
        int dup = 0, avail = 0;
        for (uint32_t k = 0; k < n; k++) dup |= strcmp(ext[k], g_lib_exts[i]) == 0;
        for (uint32_t k = 0; k < have_n; k++) avail |= strcmp(have[k].extensionName, g_lib_exts[i]) == 0;
        if (!dup && avail) ext[n++] = g_lib_exts[i];
    }
    gfxhost__free(have);
    r = gfxhost__vk_create_instance("gfx-host", ext, n, NULL, 0, vki);
    gfxhost__free(ext);
    if (r == VK_ERROR_OUT_OF_HOST_MEMORY) return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "vkCreateInstance: out of host memory (Vulkan setup)");
    if (r != VK_SUCCESS) {
        char m[400];
        gfxhost__vk_instance_message((int)r, m, sizeof m);
        return gfxhost__fail(GFXHOST_E_DEVICE, CALL, "%s", m);
    }
    pr = gfxhost__vk_pick_device(*vki, VK_NULL_HANDLE, -1, gfxhost__setting_lookup(inst, "NXGLUE_GPU", NULL),
                                 force_vk(inst), vk_log, inst, vk_calloc, fs, &pk);
picked:
    if (pr != GFXHOST__VK_PICK_OK) {
        drop_vki(inst, vki);
        if (pr == GFXHOST__VK_PICK_NO_MEMORY) return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "out of memory picking a device (Vulkan setup)");
        if (sf && pr == GFXHOST__VK_PICK_NO_QUEUE)
            return gfxhost__fail(GFXHOST_E_NO_PRESENT, CALL, "no usable Vulkan device with a graphics and compute queue "
                                 "can present to vk->surface");
        char m[1400];   // (the one message text: what is missing by name, per device with its driver)
        gfxhost__vk_pick_message(pr, &pk, m, sizeof m);
        return gfxhost__fail(GFXHOST_E_DEVICE, CALL, "%s", m);
    }
    inst->vk_props = pk.props;
    inst->ts_bits = pk.ts_bits;
    gfxhost__dev_info(pk.phys, gfxhost__setting_lookup(inst, "NXGLUE_DEBUG_FACT:quirks", NULL), &inst->dev);
    {   // (the applied driver quirk rows, quirks.tsv: one line)
        char ql[1600];
        gfxhost__quirk_line(&inst->dev.quirks, inst->dev.driver_id, ql, sizeof ql);
        gfxhost__log(inst, GFXHOST_LOG_INFO, "driver quirks (%s): %s", inst->dev.driver_name[0] ? inst->dev.driver_name : "?", ql);
    }
    if (gfxhost__dev_features(pk.phys, pk.ts_bits, vk_calloc, fs, &inst->feat)) {
        drop_vki(inst, vki);
        return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "out of memory reading the device features (Vulkan setup)");
    }
    if (!inst->device_class) inst->device_class = inst->dev.devclass;   // (for the policy rows read before the device)
    inst->vk.sparse = gfxhost__gmem_want_sparse(inst) != 0;   // (D50: GFXHOST_GUEST_LAYOUT=sparse asks for sparse buffers)
    inst->vk.phys = pk.phys;
    inst->vk.qfam = pk.qfam;
    inst->vk.props = &inst->vk_props;
    inst->vk.info = &inst->dev;
    inst->vk.log = vk_log;
    inst->vk.log_ctx = inst;
    inst->vk.alloc = vk_calloc;
    inst->vk.alloc_ctx = fs;
    inst->vk.swapchain = true;   // (D17: a headless device too, so vk_surface_set can attach a surface later, §2.6)
    inst->vk.f16_easu = gfxhost__easu_fp16_want(gfxhost__setting_lookup(inst, "NXGLUE_DEBUG_FEATURE:easu_fp16", NULL), &inst->dev);
    inst->vk.display_timing = true;   // (D24: the swapchain's refresh, where the device has VK_GOOGLE_display_timing)
    force_vk(inst);   // (r48: the settings the pick took)
    r = gfxhost__vk_create_device(&inst->vk);
    inst->vk.alloc = NULL, inst->vk.alloc_ctx = NULL;
    if (r != VK_SUCCESS) {
        drop_vki(inst, vki);
        if (r == VK_ERROR_OUT_OF_HOST_MEMORY) return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "vkCreateDevice: out of host memory (Vulkan setup)");
        return gfxhost__fail(GFXHOST_E_DEVICE, CALL, "vkCreateDevice on %s: %d", inst->dev.name, r);
    }
    if (!sf) return GFXHOST_OK;
    // §2.6: create with vk->surface starts ATTACHED. The swapchain is made now when the surface has a size, else at
    // the first present, at the presented texture's size (D23); a surface the device can't use is E_NO_PRESENT
    GfxhostResult sr = !inst->vk.swapchain ? gfxhost__fail(GFXHOST_E_NO_PRESENT, CALL, "the device picked has no VK_KHR_swapchain")
                                           : gfxhost__sc_attach(inst, sf, 0, 0, CALL);
    if (sr) {
        vkDestroyDevice(inst->vk.dev, NULL);
        inst->vk.dev = VK_NULL_HANDLE;
        drop_vki(inst, vki);
        return sr;
    }
    return GFXHOST_OK;
}

static void vk_down(GfxhostInstance *inst) {
    gfxhost__present_fini(inst);   // (create's vk->surface may have a swapchain already; twice is harmless)
    gfxhost__pcache_close(inst);
    if (inst->vk.dev) {
        vkDeviceWaitIdle(inst->vk.dev);
        gfxhost__gmem_gpu_fini(inst);   // (D44: the chunks' buffers and memory)
        vkDestroyDevice(inst->vk.dev, NULL);
        inst->vk.dev = VK_NULL_HANDLE;
    }
    drop_vki(inst, &inst->vki);
}

// GFXHOST_DESTROY_FAST (process exit, no GPU teardown): the device and instance are left to the process's
// exit, unwaited; everything on the host side is still freed by free_instance.
static void vk_abandon(GfxhostInstance *inst) {
    gfxhost__log(inst, GFXHOST_LOG_DEBUG, "gfxhost_destroy: GFXHOST_DESTROY_FAST: the Vulkan device is left to process exit");
    inst->vk.dev = VK_NULL_HANDLE;
    inst->vki = VK_NULL_HANDLE;
    inst->pcache = VK_NULL_HANDLE;
}

// The merge-saves (CONTRACTS §1.2 destroy Post): the pipeline cache merged into its file under
// its lock, the seen list's waiting records before it (D37), against the deadline (0: none): a save the limit stops is
// dropped and logged, giving E_TIMEOUT; a failed one is E_IO. GFXHOST_KILL_IN_DESTROY comes first (the threads are
// stopped by then).
static GfxhostResult saves(GfxhostInstance *inst, uint64_t deadline_ns) {
    gfxhost__kill_point(inst, GFXHOST__KILL_IN_DESTROY);
    int sr = gfxhost__seen_flush(inst, deadline_ns);   // (D37) the seen list's waiting records first: small
    GfxhostResult r = gfxhost__pcache_save(inst, deadline_ns, "gfxhost_destroy");
    if (r == GFXHOST_OK && sr == -2)
        r = gfxhost__fail(GFXHOST_E_TIMEOUT, "gfxhost_destroy", "the seen list's records were dropped at the time limit");
    else if (r == GFXHOST_OK && sr == -1)
        r = gfxhost__fail(GFXHOST_E_IO, "gfxhost_destroy", "the seen list couldn't be written (logged)");
    // then this run's writes into the size index, and a prune when it passes the cap (D33); the deadline stops
    // the prune between files, and a prune cut short drops nothing that matters (the next run prunes again)
    if (!deadline_ns || gfxhost__now_ns(NULL) < deadline_ns) gfxhost__cache_account(inst, deadline_ns);
    return r;
}

static void free_instance(GfxhostInstance *inst) {
    if (!inst) return;
    for (uint32_t i = 0; i < inst->setting_count; i++) {
        gfxhost__free(inst->settings[i].key);
        gfxhost__free(inst->settings[i].value);
    }
    gfxhost__free(inst->settings);
    for (uint32_t i = 0; i < inst->plug_count; i++) {
        gfxhost__free(inst->plugs[i].name);
        gfxhost__free(inst->plugs[i].variants);
        gfxhost__free(inst->plugs[i].snip_kind);
        gfxhost__free(inst->plugs[i].snip_hash);
        pthread_mutex_destroy(&inst->plugs[i].shader_mu);
    }
    gfxhost__free(inst->plugs);
    for (uint32_t i = 0; i < inst->rule_count; i++) gfxhost__free(inst->rules[i].replace), gfxhost__free(inst->rules[i].note);
    gfxhost__free(inst->seen);
    gfxhost__seen_fini(inst);
    gfxhost__gmem_fini(inst);
    gfxhost__free(inst->rules);
    gfxhost__free(inst->usage_path);
#ifdef GFXHOST_TESTING
    free(inst->pct);   // (the test codec: the white-box test allocated it, D32)
#endif
    gfxhost__threads_join(inst);               // (no-op unless threads were started)
    gfxhost__free(inst->thr);
    pthread_cond_destroy(&inst->thr_cv);
    gfxhost__io_fini(inst);   // (joined by threads_join above)
    pthread_mutex_destroy(&inst->gclock.writer);
    gfxhost__sched_fini(inst, &inst->sched);   // (jobs point into the shader table: drop them first)
    gfxhost__shaders_free(inst);
    gfxhost__free(inst->rule_ix);
    pthread_mutex_destroy(&inst->submit_mu);
    pthread_mutex_destroy(&inst->gw_mu);
    pthread_mutex_destroy(&inst->tk_mu);
    pthread_mutex_destroy(&inst->pt_mu);
    gfxhost__vsync_fini(inst);
    pthread_mutex_destroy(&inst->lock);
    gfxhost__free(inst);
}

static uint32_t hooks_of(const GfxhostPlugin *p) {
    uint32_t h = 0;
    if (p->on_draw) h |= 1u << GFXHOST_HOOK_ON_DRAW;
    if (p->on_texture) h |= 1u << GFXHOST_HOOK_ON_TEXTURE;
    if (p->on_target_create) h |= 1u << GFXHOST_HOOK_ON_TARGET;
    if (p->on_shader) h |= 1u << GFXHOST_HOOK_ON_SHADER;
    if (p->on_texture_data) h |= 1u << GFXHOST_HOOK_ON_TEXTURE_DATA;
    for (uint32_t k = 0; k < p->pass_count; k++) {
        if (p->passes[k].enabled) h |= 1u << GFXHOST_HOOK_PASS_ENABLED;
        if (p->passes[k].record) h |= 1u << GFXHOST_HOOK_PASS_RECORD;
    }
    return h;
}

// the copy (every config array, N4.5); all allocations here are counted (GFXHOST_FAULT_ALLOC)
static GfxhostInstance *copy_config(const GfxhostConfig *c, const struct GfxhostTestConfig *t, GfxhostFaults *a) {
    GfxhostInstance *inst = xalloc(a, sizeof *inst);
    if (!inst) return NULL;
    pthread_mutex_init(&inst->lock, NULL);
    pthread_mutex_init(&inst->submit_mu, NULL);
    pthread_mutex_init(&inst->gw_mu, NULL);
    pthread_mutex_init(&inst->tk_mu, NULL);
    pthread_mutex_init(&inst->pt_mu, NULL);
    gfxhost__vsync_init(inst);
    atomic_init(&inst->dev_state, GFXHOST_DEVICE_OK);
    pthread_cond_init(&inst->thr_cv, NULL);
    gfxhost__io_init(inst);
    atomic_init(&inst->io_last_pc_ns, gfxhost__now_ns(NULL));
    pthread_mutex_init(&inst->gclock.writer, NULL);
    memcpy(&inst->host, c->host, sizeof inst->host);
    if (c->host->platform) {   // (its size was checked: C1)
        inst->platform = *c->host->platform;
        inst->has_platform = 1;
        inst->host.platform = &inst->platform;
    } else inst->host.platform = NULL;
    inst->flags = c->flags;
    inst->frames_in_flight = c->frames_in_flight;
    gfxhost__out_init(&inst->out);
    inst->nvn_api = c->nvn_api ? c->nvn_api : GFXHOST__NVN_API_DEFAULT;
#ifdef GFXHOST_TESTING
    if (t) {
        inst->test_flags = t->flags;
        for (uint32_t i = 0; i < t->fault_count; i++) inst->faults[i] = t->faults[i];
    }
#else
    (void)t;
#endif
    if (c->setting_count) {
        inst->settings = xalloc(a, c->setting_count * sizeof *inst->settings);
        if (!inst->settings) goto fail;
        for (uint32_t i = 0; i < c->setting_count; i++) {
            inst->setting_count = i + 1;
            inst->settings[i].key = xstrndup(a, c->settings[i].key, strlen(c->settings[i].key));
            if (!inst->settings[i].key) goto fail;
            inst->settings[i].value = xstrndup(a, c->settings[i].value, strlen(c->settings[i].value));
            if (!inst->settings[i].value) goto fail;
            inst->settings[i].origin = c->settings[i].origin;
        }
    }
    if (c->usage_manifest) {
        inst->usage_path = xstrndup(a, c->usage_manifest, strlen(c->usage_manifest));
        if (!inst->usage_path) goto fail;
    }
    for (uint32_t i = 0; i < c->thread_count; i++) inst->placements[i] = c->threads[i];
    for (uint32_t i = 0; i < c->region_count; i++) inst->regions[i] = c->regions[i];
    inst->region_count = c->region_count;
    if (gfxhost__gmem_init(inst)) goto fail;   // (H10: page states and chunk tables; nothing is mapped yet)
    inst->placement_count = c->thread_count;
    uint32_t np = plugin_total(c), nrules = 0;
    for (uint32_t i = 0; i < np; i++) nrules += plugin_at(c, i)->rule_count;
    if (np) {
        inst->plugs = xalloc(a, np * sizeof *inst->plugs);
        if (!inst->plugs) goto fail;
    }
    inst->glsl_bytes = config_glsl_bytes(c);   // (checked against GFXHOST_MAX_GLSL_BYTES in check_limits)
    inst->rule_cap = nrules ? nrules : 16;
    inst->rules = xalloc(a, inst->rule_cap * sizeof *inst->rules);
    if (!inst->rules) goto fail;
    for (uint32_t i = 0; i < np; i++) {
        const GfxhostPlugin *p = plugin_at(c, i);
        GfxhostPlug *g = &inst->plugs[i];
        pthread_mutex_init(&g->shader_mu, NULL);
        inst->plug_count = i + 1;
        g->flags = p->flags, g->ctx = p->plugin_ctx, g->on_shader = p->on_shader;
        g->name = xstrndup(a, p->name, strlen(p->name));
        if (!g->name) goto fail;
        g->hooks = hooks_of(p);
        if (p->variants_len) {
            g->variants = xstrndup(a, p->variants, (size_t)p->variants_len);
            if (!g->variants) goto fail;
            g->variants_len = g->variants_given = p->variants_len;
        }
        if (p->snippet_count) {   // (X1, D36) what the edit hash names a snippet by
            g->snip_kind = xalloc(a, p->snippet_count * sizeof *g->snip_kind);
            g->snip_hash = xalloc(a, p->snippet_count * sizeof *g->snip_hash);
            if (!g->snip_kind || !g->snip_hash) goto fail;
            g->snip_count = p->snippet_count;
            for (uint32_t k = 0; k < p->snippet_count; k++) {
                const GfxhostSnippet *sn = &p->snippets[k];
                g->snip_kind[k] = sn->kind;
                g->snip_hash[k] = XXH3_64bits_withSeed(sn->glsl ? sn->glsl : "", sn->len, sn->kind) | 1;
            }
        }
        g->first_rule = inst->rule_count + 1;
        g->rule_count = p->rule_count;
        for (uint32_t k = 0; k < p->rule_count; k++) {
            const GfxhostShaderRule *s = &p->rules[k];
            GfxhostRule *r = &inst->rules[inst->rule_count];
            memset(r, 0, sizeof *r);
            r->plugin_id = i + 1;
            r->stage = s->stage, r->quirks = s->quirks, r->variant = s->variant, r->hash = s->hash;
            r->enabled = s->enabled != 0;
            r->kind = gfxhost__rule_kind(s);
            r->generation = r->applied_generation = 1;
            if (s->replace) {
                uint32_t l = s->replace_len;
                r->replace = xstrndup(a, s->replace, l);
                if (!r->replace) goto fail;
                r->replace_len = l;
            }
            if (s->note) {
                r->note = xstrndup(a, s->note, strlen(s->note));
                if (!r->note) {
                    gfxhost__free(r->replace);
                    goto fail;
                }
            }
            inst->rule_count++;
        }
    }
    if (gfxhost__sched_init(&inst->sched, np + 1)) goto fail;
    return inst;
fail:
    free_instance(inst);
    return NULL;
}

static void log_varying_compact(GfxhostInstance *inst);   // (below: the row's create line)

GfxhostResult gfxhost_create(const GfxhostConfig *cfg, GfxhostInstance **out) {
    GFXHOST__LANE("gfxhost_create", GFXHOST__ON_P);
    if (out) *out = NULL;
    if (!cfg || !out) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "%s is NULL", cfg ? "out" : "cfg");
    const struct GfxhostTestConfig *t = NULL;
    if (cfg->size >= sizeof(GfxhostConfig)) t = cfg->testing;
#ifndef GFXHOST_TESTING
    t = NULL;
#endif
    GfxhostResult r;
    if ((r = check_c1(cfg, t)) || (r = check_abi(cfg)) || (r = check_unsupported(cfg)) || (r = check_limits(cfg, t)) ||
        (r = check_content(cfg, t)))
        return r;
    pthread_mutex_lock(&gfxhost__inst_lock);
    if (gfxhost__live) {
        pthread_mutex_unlock(&gfxhost__inst_lock);
        return gfxhost__fail(GFXHOST_E_BUSY, CALL, "an instance already exists (one at a time)");
    }
    // the fault counts live here until create has an instance to keep them in (it copies the table)
    GfxhostFaults fs = {0};
#ifdef GFXHOST_TESTING
    if (t) fs.table = t->faults, fs.count = t->fault_count;
#endif
    GfxhostInstance *inst = copy_config(cfg, t, &fs);
    if (!inst) {
        pthread_mutex_unlock(&gfxhost__inst_lock);
        return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "host allocation %llu failed (config copy)",
                           (unsigned long long)fs.reached[GFXHOST__FAULT_ALLOC]);
    }
#ifdef GFXHOST_TESTING
    if (t && t->force_device_class) inst->device_class = t->force_device_class;   // (vk_up reads policy rows: D50)
#endif
    if ((r = vk_up(inst, cfg, &fs, &inst->vki))) {
        free_instance(inst);
        pthread_mutex_unlock(&gfxhost__inst_lock);
        return r;
    }
    inst->device_class = inst->dev.devclass;
    inst->perf_tier = inst->dev.perf_tier;
#ifdef GFXHOST_TESTING
    if (t && t->force_device_class) inst->device_class = t->force_device_class;
    if (t && t->force_perf_tier) inst->perf_tier = t->force_perf_tier;
#endif
    gfxhost__gmem_layout_init(inst);   // (D50: the GPU regions' layout; the chunk table unless sparse is asked for and works)
    Made made = {.fs = &fs};
    if ((r = make_cache_folders(inst, cfg, &made))) {
        made_undo(&made);
        vk_down(inst);
        free_instance(inst);
        pthread_mutex_unlock(&gfxhost__inst_lock);
        return r;
    }
    gfxhost__guest_clock_init(inst);
    gfxhost__pcache_open(inst);   // (fault-free: a file that can't be read starts the cache empty)
    inst->fs = fs;
#ifdef GFXHOST_TESTING
    inst->fs.table = inst->faults;
#else
    inst->fs.table = NULL, inst->fs.count = 0;
#endif
    // create's last allocations, so a failure is E_NO_MEMORY with the folders undone like any other (C4, C5): a
    // config id's seen list, the worker threads' table (none with SYNC_WORKERS), a config id's prewarm job
    int config = inst->cache.id_state == GFXHOST_ID_CONFIG;
    GfxhostJob *pw = NULL;
    if (config && gfxhost__seen_load(inst)) r = gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "the seen list (cache)");
    else r = gfxhost__threads_plan(inst);
    if (!r && config && inst->cache.prewarm_state == GFXHOST_PREWARM_WAITING) {
        pthread_mutex_lock(&inst->lock);
        pw = gfxhost__prewarm_job(inst);
        pthread_mutex_unlock(&inst->lock);
        if (!pw) r = gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "the prewarm job (scheduler)");
    }
    // then the threads (CONTRACTS §1.2 Post: started when create returns, each with its placement applied)
    if (r || (r = gfxhost__threads_start(inst))) {
        gfxhost__free(pw);
        made_undo(&made);
        vk_down(inst);
        free_instance(inst);
        pthread_mutex_unlock(&gfxhost__inst_lock);
        return r;
    }
    // nothing fails from here: GFXHOST_CACHE_RESET's clear (§2.5: at create for a config id, before anything is
    // loaded), then prewarm WAITING -> RUNNING with the seen list as its work
    if (config) {
        gfxhost__cache_reset_if_set(inst);
        pthread_mutex_lock(&inst->lock);
        pw = pw ? gfxhost__prewarm_start(inst, pw) : NULL;
        inst->cache.prewarm_total = inst->seen_count;
        pthread_mutex_unlock(&inst->lock);
        if (pw) gfxhost__sched_push(inst, &inst->sched, pw);
    }
    made_free(&made);
    if (++g_serial == 0) ++g_serial;   // 0 means "no instance" to the per-thread state (setters.c, queries.c)
    inst->serial = g_serial;
    gfxhost__live = inst;
    pthread_mutex_unlock(&gfxhost__inst_lock);
    log_varying_compact(inst);   // (before the banner, which stays create's last line)
    if (gfxhost__whole_heap_on(inst))
        gfxhost__log(inst, GFXHOST_LOG_WARN, "NXGLUE_DEBUG_TEST=whole_heap=1: whole guest heap as one region: debug only, unsupported, not for bug reports");
    // CONTRACTS §2.5 r12: the banner names the content id, or says the run waits for a fallback id
    gfxhost__log(inst, GFXHOST_LOG_INFO, "gfx-host %s: %s (%s %s), %s%s, cache %s", gfxhost_version_string(), inst->dev.name, inst->dev.driver_name,
               inst->dev.driver_info, inst->cache.id_name[0] ? "game " : "no content id (fallback id at the freeze)",
               inst->cache.id_name, inst->cache.pipeline_file);
    *out = inst;
    return gfxhost__ok(GFXHOST_OK);
}

// the varying renumbering's row, on or off with the reason, once per instance
static void log_varying_compact(GfxhostInstance *inst) {
    uint32_t src = 0;
    const char *v = gfxhost__setting_lookup(inst, "NXGLUE_DEBUG_FEATURE:varying_compact", &src);
    int on = v && atoi(v) != 0;
    const char *head = "varyings renumbered per last pre-rasterization stage + fragment pair (NXGLUE_DEBUG_FEATURE=varying_compact)";
    if (src == GFXHOST_SETTING_FROM_SNAPSHOT)
        gfxhost__log(inst, GFXHOST_LOG_INFO, "%s: %s (the setting)", head, on ? "on" : "off");
    else if (on)
        gfxhost__log(inst, GFXHOST_LOG_INFO, "%s: on, a Mesa driver (%s; PanVK before Mesa 26.1 misreads fragment "
                     "inputs at Location 16 and up, harmless elsewhere)", head, inst->dev.driver_name);
    else if (!inst->feat.mesa)
        gfxhost__log(inst, GFXHOST_LOG_INFO, "%s: off, not a Mesa driver (%s)", head, inst->dev.driver_name);
    else
        gfxhost__log(inst, GFXHOST_LOG_INFO, "%s: off, the device class sets none (%s)", head, inst->dev.driver_name);
}

GfxhostResult gfxhost_destroy(GfxhostInstance *inst, uint32_t flags, uint32_t time_limit_ms) {
    GFXHOST__LANE("gfxhost_destroy", GFXHOST__ON_P);
    pthread_mutex_lock(&gfxhost__inst_lock);
    if (!gfxhost__is_live(inst)) {
        pthread_mutex_unlock(&gfxhost__inst_lock);
        return gfxhost__fail(GFXHOST_E_INVALID, "gfxhost_destroy", "inst is NULL or not a live instance");
    }
    // FAST: the saves stop at time_limit_ms from here (0: no limit), on the OS's monotonic clock (not a port's
    // virtual one: the limit is the port's real exit budget, D32); unknown flag bits are ignored (§0)
    uint64_t deadline = (flags & GFXHOST_DESTROY_FAST) && time_limit_ms
                      ? gfxhost__now_ns(NULL) + (uint64_t)time_limit_ms * 1000000u : 0;
#ifdef GFXHOST_TESTING
    // the C0 bridge's core first: its threads stopped and joined (D15), and the frame loop it runs on the RENDER
    // thread returned (D19), so no frame and no present_record runs after this
    gfxhost__bridge_stop(inst);
#endif
    gfxhost__threads_join(inst);   // queued jobs dropped, never run; running ones end; no worker callback after this
    if (!(flags & GFXHOST_DESTROY_FAST)) gfxhost__present_fini(inst);   // (no frame runs now; FAST: left, as the device)
    gfxhost__tickets_cancel(inst);   // (outstanding tickets cancelled, then freed: C5)
    gfxhost__tickets_fini(inst, (flags & GFXHOST_DESTROY_FAST) != 0);
    GfxhostResult sv = (flags & GFXHOST_DESTROY_NO_SAVE) ? GFXHOST_OK : saves(inst, deadline);
    gfxhost__events_close_all(inst);
    // the usage manifest (r12): written whatever the flags (it is not a cache save); a failure is E_IO, and the
    // instance is destroyed all the same
    GfxhostResult u = gfxhost__usage_write(inst);
#ifdef GFXHOST_TESTING
    gfxhost__bridge_release(inst);   // (an instance the C0 bridge's core runs on: its device stays with the core)
#endif
    if (flags & GFXHOST_DESTROY_FAST) vk_abandon(inst);
    else vk_down(inst);
    gfxhost__live = NULL;
    pthread_mutex_unlock(&gfxhost__inst_lock);
    free_instance(inst);
    GfxhostResult r = u ? u : sv;   // (each set last_error when it failed)
    return r ? r : gfxhost__ok(GFXHOST_OK);
}

void gfxhost_reset(GfxhostInstance *inst) {
    GFXHOST__LANE_VOID("gfxhost_reset", GFXHOST__ON_P);
    if (!gfxhost__is_live(inst)) return;
    pthread_mutex_lock(&inst->lock);
    inst->guest_frame = 0;   // B2: only the guest frame count restarts (CONTRACTS §1.12)
    pthread_mutex_unlock(&inst->lock);
    gfxhost__tickets_cancel(inst);   // (every WAITING ticket CANCELLED, EV_TICKET: §1.2, C5)
}

// Every library wait a guest thread is blocked in returns now as if timed out (C4, D28): the core's guest waits
// (nvnSyncWait as a timed-out result, nvnQueueFinish), and the pacer's waits for a refresh or
// an interval, which a guest thread runs under MANUAL_RENDER. Later waits block as usual. Survives loss.
void gfxhost_cancel_waits(GfxhostInstance *inst) {
    GFXHOST__LANE_VOID("gfxhost_cancel_waits", GFXHOST__ON_P);
    if (!gfxhost__is_live(inst)) return;
    atomic_fetch_add(&inst->cancel_gen, 1);
    pthread_mutex_lock(&inst->vs_mu);
    pthread_cond_broadcast(&inst->vs_cv);
    pthread_mutex_unlock(&inst->vs_mu);
#ifdef GFXHOST_TESTING
    if (inst->core_attached) gfxhost__bridge_cancel_waits();
#endif
}

// ---- settings lookup: snapshot -> device policy -> default (CONTRACTS §1.2). The device-policy knobs
// are the table in src/device/policy.c; these are the library's other knobs (no device-policy row).
typedef struct Knob {
    const char *key, *def;
} Knob;
static const Knob g_knobs[] = {
    { "GFXHOST_CACHE_RESET", "0" },
    { "GFXHOST_CACHE_PRIVATE", "" },   // (D32) a folder used instead of cache_root: this port's own cache
    { "GFXHOST_CACHE_MAX_MB", "2048" },   // (D33) the size cap of the cache root (GFXHOST_CACHE_CAP_DEFAULT_MB)
    { "GFXHOST_VK_PRESENT", "mailbox" },   // (D24) the swapchain's present mode: mailbox | fifo | immediate
    { "GFXHOST_GUEST_TRACKING", "auto" },  // (D43) guest write tracking: auto | uffd | mprotect
    { "GFXHOST_GUEST_MEMORY", "auto" },    // (D44) GPU regions' backing: auto | udmabuf | placed | import | shadow
};

_Static_assert(GFXHOST_MAX_POOL_REGION_BYTES == (2ull << 30), "the core's GFXHOST__MAX_POOL_REGION (src/nvn/regions.h) has the same value");
int gfxhost__whole_heap_on(GfxhostInstance *inst) {
    const char *v = gfxhost__setting_lookup(inst, "NXGLUE_DEBUG_TEST:whole_heap", NULL);
    return v && atoi(v) != 0;
}

int gfxhost__is_knob(const char *key) {
    if (gfxhost__dev_knob_find(key)) return 1;
    for (size_t i = 0; i < sizeof g_knobs / sizeof g_knobs[0]; i++)
        if (strcmp(g_knobs[i].key, key) == 0) return 1;
    return 0;
}

GfxhostResult gfxhost_setting_get(GfxhostInstance *inst, const char *key, char *buf, uint32_t n, uint32_t *source) {
    GFXHOST__LANE("gfxhost_setting_get", GFXHOST__ON_PR);
    static const char *call = "gfxhost_setting_get";
    if (!gfxhost__is_live(inst) || !key || !buf)
        return gfxhost__fail(GFXHOST_E_INVALID, call, "%s", !gfxhost__is_live(inst) ? "inst is NULL or not live"
                                                            : !key ? "key is NULL" : "buf is NULL");
    uint32_t src = 0;
    const char *v = gfxhost__setting_lookup(inst, key, &src);
    if (!v) {
        if (n) buf[0] = 0;
        return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "%s is neither a knob of this library nor in the snapshot", key);
    }
    size_t l = strlen(v);
    if (n < l + 1) {
        if (n) buf[0] = 0;
        return gfxhost__fail(GFXHOST_E_LIMIT, call, "%s: the value needs %zu bytes, buf has %u", key, l + 1, n);
    }
    memcpy(buf, v, l + 1);
    if (source) *source = src;
    return gfxhost__ok(GFXHOST_OK);
}

uint32_t gfxhost__knob_total(void) { return gfxhost__dev_knob_count() + (uint32_t)(sizeof g_knobs / sizeof g_knobs[0]); }
const char *gfxhost__knob_key(uint32_t i) {
    uint32_t d = gfxhost__dev_knob_count();
    return i < d ? gfxhost__dev_knob_at(i)->key : g_knobs[i - d].key;
}

const char *gfxhost__setting_lookup(GfxhostInstance *inst, const char *key, uint32_t *source) {
    const char *v = NULL;
    uint32_t src = 0;
    for (uint32_t i = 0; i < inst->setting_count && !v; i++)
        if (strcmp(inst->settings[i].key, key) == 0)
            v = inst->settings[i].value,
            src = inst->settings[i].origin == GFXHOST_SETTING_ORIGIN_PORT ? GFXHOST_SETTING_FROM_PORT : GFXHOST_SETTING_FROM_SNAPSHOT;
    const GfxhostDevKnob *dk = v ? NULL : gfxhost__dev_knob_find(key);
    if (dk) {
        const char *pol = gfxhost__dev_policy(dk, inst->device_class, &inst->feat);
        if (pol) v = pol, src = GFXHOST_SETTING_FROM_POLICY;
        else v = dk->def, src = GFXHOST_SETTING_FROM_DEFAULT;
    }
    for (size_t i = 0; i < sizeof g_knobs / sizeof g_knobs[0] && !v; i++)
        if (strcmp(g_knobs[i].key, key) == 0) v = g_knobs[i].def, src = GFXHOST_SETTING_FROM_DEFAULT;
    if (source) *source = src;
    return v;
}
