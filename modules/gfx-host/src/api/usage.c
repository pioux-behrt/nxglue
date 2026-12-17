// gfx-host: the usage manifest (CONTRACTS §3 r12 "Usage manifest"). Names and counts only: what the
// port and the game reached in the library, never game data (no hashes, ids, paths, values from guest memory).
// SPDX-License-Identifier: MIT
#include <errno.h>
#include <stdio.h>

#include "api.h"

static const char *const g_mech[GFXHOST__U_COUNT] = {
    [GFXHOST__U_PACE_TRUTHFUL] = "pacing.truthful",   [GFXHOST__U_PACE_HOLD] = "pacing.hold",
    [GFXHOST__U_PACE_FIXED] = "pacing.fixed",         [GFXHOST__U_PACE_TICKS] = "pacing.display_ticks",
    [GFXHOST__U_SCALE_MATCH] = "scale.match",         [GFXHOST__U_SCALE_FIXED] = "scale.fixed",
    [GFXHOST__U_SCALE_FACTOR] = "scale.factor",       [GFXHOST__U_PRESENT_SET] = "present.set",
    [GFXHOST__U_RULES_ADD] = "rules.add",             [GFXHOST__U_RULES_ENABLE] = "rules.enable",
    [GFXHOST__U_VARIANTS_ADD] = "variants.add",       [GFXHOST__U_EVENTS_OPEN] = "events.open",
    [GFXHOST__U_PREP_FREEZE] = "prep.freeze",
};
// the capture subsystem each mechanism belongs to (tools/capture/subsystems.tsv names), for impact listings
static const char *const g_mech_sub[GFXHOST__U_COUNT] = {
    [GFXHOST__U_PACE_TRUTHFUL] = "present", [GFXHOST__U_PACE_HOLD] = "present", [GFXHOST__U_PACE_FIXED] = "present",
    [GFXHOST__U_PACE_TICKS] = "present",    [GFXHOST__U_SCALE_MATCH] = "present", [GFXHOST__U_SCALE_FIXED] = "present",
    [GFXHOST__U_SCALE_FACTOR] = "present",  [GFXHOST__U_PRESENT_SET] = "present", [GFXHOST__U_RULES_ADD] = "shader",
    [GFXHOST__U_RULES_ENABLE] = "shader",   [GFXHOST__U_VARIANTS_ADD] = "shader", [GFXHOST__U_EVENTS_OPEN] = NULL,
    [GFXHOST__U_PREP_FREEZE] = "shader",
};
static const char *const g_quirk[] = { "GFXHOST_Q_SKIP", "GFXHOST_Q_HOOK", "GFXHOST_Q_NO_OPT", "GFXHOST_Q_ASYNC_ONLY",
                                       "GFXHOST_Q_BLOCKING", "GFXHOST_Q_PRECISE" };
_Static_assert(GFXHOST_Q_PRECISE == 1u << 5, "g_quirk follows the GFXHOST_Q_* bits");

void gfxhost__use(GfxhostInstance *inst, uint32_t m) {
    if (m < GFXHOST__U_COUNT) atomic_fetch_add_explicit(&inst->usage[m], 1, memory_order_relaxed);
}

static const char *class_name(uint32_t c) {
    switch (c) {
    case GFXHOST_DEVCLASS_DESKTOP: return "desktop";
    case GFXHOST_DEVCLASS_LIBMALI: return "libmali";
    case GFXHOST_DEVCLASS_PANVK: return "panvk";
    case GFXHOST_DEVCLASS_TURNIP: return "turnip";
    case GFXHOST_DEVCLASS_APPLE: return "apple";
    case GFXHOST_DEVCLASS_SOFTWARE: return "software";
    case GFXHOST_DEVCLASS_QCOM: return "qcom";
    default: return "unknown";
    }
}
static const char *source_name(uint32_t s) {
    switch (s) {
    case GFXHOST_SETTING_FROM_SNAPSHOT: return "snapshot";
    case GFXHOST_SETTING_FROM_PORT: return "port";
    case GFXHOST_SETTING_FROM_POLICY: return "policy";
    default: return "default";
    }
}
static const char *id_kind(uint32_t s) {
    return s == GFXHOST_ID_CONFIG ? "config" : s == GFXHOST_ID_FROZEN ? "fallback" : "none";
}
// one-line text fields from the driver: no tab or newline may break the format
static void put_field(FILE *f, const char *s) {
    for (; *s; s++) fputc(*s == '\t' || *s == '\n' || *s == '\r' ? ' ' : *s, f);
}

static void write_body(GfxhostInstance *inst, FILE *f) {
    uint64_t use[GFXHOST__U_COUNT];
    for (uint32_t i = 0; i < GFXHOST__U_COUNT; i++) use[i] = atomic_load_explicit(&inst->usage[i], memory_order_relaxed);
    fprintf(f, "# gfx-host usage manifest: names and counts only, no game data (CONTRACTS §3)\n");
    fprintf(f, "format\tGFXHOST_USAGE %u\n", GFXHOST_USAGE_FORMAT);
    fprintf(f, "library\t%s\n", gfxhost_version_string());
    fprintf(f, "host_abi\t%u\nplugin_abi\t%u\n", (unsigned)NXGLUE_ABI, GFXHOST_PLUGIN_ABI);
    fprintf(f, "device_class\t%s\n", class_name(inst->device_class));
    fprintf(f, "driver\t");
    put_field(f, inst->dev.driver_name);
    fprintf(f, "\ndriver_info\t");
    put_field(f, inst->dev.driver_info);
    fprintf(f, "\ncontent_id\t%s\n", id_kind(inst->cache.id_state));
    if (gfxhost__whole_heap_on(inst)) fprintf(f, "whole_heap\ton (debug only, unsupported)\n");   // (r15)
    // subsystems: "device" always (every run takes the device-policy rows), then those of the mechanisms hit
    const char *subs[24] = { "device" };
    uint32_t ns = 1;
    const uint32_t max_subs = (uint32_t)(sizeof subs / sizeof subs[0]);
    for (uint32_t i = 0; i < GFXHOST__U_COUNT; i++) {
        const char *s = use[i] ? g_mech_sub[i] : NULL;
        if (!s) continue;
        uint32_t k = 0;
        while (k < ns && strcmp(subs[k], s)) k++;
        if (k == ns && ns < max_subs) subs[ns++] = s;
    }
#ifdef GFXHOST_TESTING
    // B3 C1: the subsystems of the NVN entry points the guest called (the C0 bridge's core), in table order
    {
        uint64_t calls;
        const char *name, *s;
        for (uint32_t i = 0; gfxhost__bridge_usage(inst, i, &calls, &name, &s); i++) {
            if (!calls || !s) continue;
            uint32_t k = 0;
            while (k < ns && strcmp(subs[k], s)) k++;
            if (k == ns && ns < max_subs) subs[ns++] = s;
        }
    }
#endif
    uint32_t qrules[sizeof g_quirk / sizeof g_quirk[0]] = { 0 };
    uint32_t xf[GFXHOST__XF_COUNT] = { 0 }, nready = 0;   // (X1) translator features, by READY shaders
    pthread_mutex_lock(&inst->lock);
    for (uint32_t i = 0; inst->shaders && i < inst->shader_cap; i++) {
        const GfxhostShader *s = inst->shaders[i];
        if (!s || s->state != GFXHOST__SH_READY) continue;
        nready++;
        for (uint32_t b = 0; b < GFXHOST__XF_COUNT; b++)
            if (s->features & (1u << b)) xf[b]++;
    }
    uint32_t nrules = inst->rule_count;
    for (uint32_t r = 0; r < nrules; r++)
        for (uint32_t b = 0; b < sizeof g_quirk / sizeof g_quirk[0]; b++)
            if (inst->rules[r].quirks & (1u << b)) qrules[b]++;
    pthread_mutex_unlock(&inst->lock);
    uint64_t vren = 0, vkept = 0;   // the core's varying renumbering: pairs renumbered / kept
#ifdef GFXHOST_TESTING
    gfxhost__bridge_varying_counts(inst, &vren, &vkept);
#endif
    if ((nrules || nready || vren || vkept) && ns < max_subs) {   // (a translated shader: the translator's subsystem, too)
        uint32_t k = 0;
        while (k < ns && strcmp(subs[k], "shader")) k++;
        if (k == ns) subs[ns++] = "shader";
    }
    fprintf(f, "subsystems\t");
    for (uint32_t k = 0; k < ns; k++) fprintf(f, "%s%s", k ? "," : "", subs[k]);
    fprintf(f, "\nplugins\t%u\nrules\t%u\n", inst->plug_count, nrules);
    for (uint32_t i = 0; i < GFXHOST__U_COUNT; i++)
        if (use[i]) fprintf(f, "mech\t%s\t%llu\n", g_mech[i], (unsigned long long)use[i]);
    if (vren) fprintf(f, "mech\tvarying.renumbered\t%llu\n", (unsigned long long)vren);
    if (vkept) fprintf(f, "mech\tvarying.bailout\t%llu\n", (unsigned long long)vkept);
    if (inst->gm_layout == GFXHOST__GL_SPARSE) {   // (D52) the sparse layout's counts over every region
        uint64_t sb = 0, su = 0, sr = 0, sp = 0;
        for (uint32_t i = 0; i < inst->region_count; i++) {
            GfxhostGmemLayoutStats st;
            if (gfxhost__gmem_layout_stats(inst, inst->regions[i].id, &st) || st.layout != GFXHOST__GL_SPARSE) continue;
            sb += st.binds, su += st.unbinds, sr += st.unbound_refs, sp += st.bound_peak;
        }
        fprintf(f, "mech\tgmem.sparse.bind\t%llu\nmech\tgmem.sparse.unbind\t%llu\n", (unsigned long long)sb,
                (unsigned long long)su);
        if (sr) fprintf(f, "mech\tgmem.sparse.unbound_ref\t%llu\n", (unsigned long long)sr);
        fprintf(f, "mech\tgmem.sparse.bound_peak_mb\t%llu\n", (unsigned long long)((sp + (1u << 20) - 1) >> 20));
    }
    for (uint32_t b = 0; b < sizeof g_quirk / sizeof g_quirk[0]; b++)
        if (qrules[b]) fprintf(f, "quirk\t%s\t%u\n", g_quirk[b], qrules[b]);
    for (uint32_t i = 0; i < gfxhost__knob_total(); i++) {
        const char *key = gfxhost__knob_key(i);
        uint32_t src = 0;
        const char *v = gfxhost__setting_lookup(inst, key, &src);
        fprintf(f, "policy\t%s\t", key);
        put_field(f, v ? v : "");
        fprintf(f, "\t%s\n", source_name(src));
    }
    for (uint32_t i = 0; i < inst->setting_count; i++)
        fprintf(f, "setting\t%s\t%s\n", inst->settings[i].key,
                inst->settings[i].origin == GFXHOST_SETTING_ORIGIN_PORT ? "port" : "user");
    // nvn: the NVN entry points the guest called, with their counts, in the table's (name) order. A testing build
    // counts them through the C0 bridge; a release B2 library has no entry point.
#ifdef GFXHOST_TESTING
    {
        uint64_t calls;
        const char *name, *s;
        for (uint32_t i = 0; gfxhost__bridge_usage(inst, i, &calls, &name, &s); i++)
            if (calls) fprintf(f, "nvn\t%s\t%llu\n", name, (unsigned long long)calls);
    }
#endif
    // xlat (X1): each translator feature the READY shaders used, with the number of shaders, in the feature table's
    // order (names only: no hash, nothing read from the code)
    for (uint32_t b = 0; b < GFXHOST__XF_COUNT; b++)
        if (xf[b]) fprintf(f, "xlat\t%s\t%u\n", gfxhost__xlat_feature_name(b), xf[b]);
}

GfxhostResult gfxhost__usage_write(GfxhostInstance *inst) {
    static const char *call = "gfxhost_destroy";
    if (!inst->usage_path) return GFXHOST_OK;
    char tmp[GFXHOST_CACHE_PATH_MAX + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", inst->usage_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return gfxhost__fail(GFXHOST_E_IO, call, "usage manifest %s: %s", tmp, strerror(errno));
    write_body(inst, f);
    int bad = ferror(f);
    if (fclose(f) != 0) bad = 1;
    if (bad || rename(tmp, inst->usage_path) != 0) {
        int e = errno;
        remove(tmp);
        return gfxhost__fail(GFXHOST_E_IO, call, "usage manifest %s: %s", inst->usage_path, strerror(e ? e : EIO));
    }
    return GFXHOST_OK;
}
