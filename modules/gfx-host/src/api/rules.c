// gfx-host: shader rules with owners and ids, their state, and variant text (CONTRACTS §1.2, §1.5, §1.6, §2.4).
// Ids start at 1: config rules first, in plugin order, then added batches. Matching is B3.
// SPDX-License-Identifier: MIT
#include <stdio.h>

#include <stddef.h>

#include "api.h"

static int known_stage(uint32_t s) { return (s >= GFXHOST_STAGE_VS && s <= GFXHOST_STAGE_CS) || s == GFXHOST_STAGE_ANY; }

const char *gfxhost__stage_name(uint32_t s) {   // the rules-text token (CONTRACTS §1.11)
    switch (s) {
    case GFXHOST_STAGE_VS: return "vs";
    case GFXHOST_STAGE_TCS: return "tcs";
    case GFXHOST_STAGE_TES: return "tes";
    case GFXHOST_STAGE_GS: return "gs";
    case GFXHOST_STAGE_FS: return "fs";
    case GFXHOST_STAGE_CS: return "cs";
    case GFXHOST_STAGE_ANY: return "any";
    default: return "?";
    }
}

uint32_t gfxhost__rule_kind(const GfxhostShaderRule *r) {
    uint32_t k = 0;
    if (r->quirks & (GFXHOST_Q_SKIP | GFXHOST_Q_HOOK | GFXHOST_Q_ASYNC_ONLY | GFXHOST_Q_BLOCKING)) k |= GFXHOST_RULE_DRAW_TIME;
    if ((r->quirks & (GFXHOST_Q_HOOK | GFXHOST_Q_NO_OPT | GFXHOST_Q_PRECISE)) || r->replace || r->variant)
        k |= GFXHOST_RULE_TRANSLATION;
    return k;
}

// C1 (element size), E_LIMIT (count, replacement bytes), then content in array order (stage, hash version, hash 0,
// GLSL ABI). room: how many more rules the instance takes; glsl_room: how many more GLSL bytes (GFXHOST_MAX_GLSL_BYTES).
uint64_t gfxhost__rules_glsl_bytes(const GfxhostShaderRule *r, uint32_t n) {
    uint64_t b = 0;
    for (uint32_t i = 0; i < n; i++) b += r[i].replace ? r[i].replace_len : 0;
    return b;
}

GfxhostResult gfxhost__rules_check(const char *call, const char *owner, const GfxhostShaderRule *r, uint32_t n,
                               uint32_t hash_version, uint32_t room, uint64_t glsl_room) {
    for (uint32_t i = 0; i < n; i++)
        if (r[i].size != sizeof *r || (r[i].replace_len && !r[i].replace))
            return gfxhost__fail(GFXHOST_E_INVALID, call, "%s: rule %u: size %u (want %zu) or replace NULL", owner, i, r[i].size,
                               sizeof *r);
    if (n > room) return gfxhost__fail(GFXHOST_E_LIMIT, call, "%s: %u rules, room for %u (GFXHOST_MAX_RULES %u)", owner, n, room, GFXHOST_MAX_RULES);
    for (uint32_t i = 0; i < n; i++)
        if (r[i].note && strnlen(r[i].note, GFXHOST_MAX_RULE_NOTE_BYTES + 1) > GFXHOST_MAX_RULE_NOTE_BYTES)
            return gfxhost__fail(GFXHOST_E_LIMIT, call, "%s: rule %u: note over %u bytes (GFXHOST_MAX_RULE_NOTE_BYTES)", owner, i,
                               GFXHOST_MAX_RULE_NOTE_BYTES);
    for (uint32_t i = 0; i < n; i++)
        if (r[i].replace && r[i].replace_len > GFXHOST_MAX_SNIPPET_BYTES)
            return gfxhost__fail(GFXHOST_E_LIMIT, call, "%s: rule %u: replacement is %u bytes (limit %u)", owner, i,
                               r[i].replace_len, GFXHOST_MAX_SNIPPET_BYTES);
    uint64_t glsl = gfxhost__rules_glsl_bytes(r, n);
    if (glsl > glsl_room)
        return gfxhost__fail(GFXHOST_E_LIMIT, call, "%s: %llu bytes of replacement GLSL, room for %llu (GFXHOST_MAX_GLSL_BYTES %u)",
                           owner, (unsigned long long)glsl, (unsigned long long)glsl_room, GFXHOST_MAX_GLSL_BYTES);
    if (hash_version != GFXHOST_HASH_V1)
        return gfxhost__fail(GFXHOST_E_HASH_VERSION, call, "%s: hash version %u (this library knows %u)", owner, hash_version, GFXHOST_HASH_V1);
    for (uint32_t i = 0; i < n; i++) {
        if (!known_stage(r[i].stage)) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s: rule %u: unknown stage %u", owner, i, r[i].stage);
        if (!r[i].hash) return gfxhost__fail(GFXHOST_E_HASH_ZERO, call, "%s: rule %u: hash 0 (no code has it)", owner, i);
        if (r[i].replace) {
            const char *v = gfxhost__glsl_abi_violation(r[i].replace, r[i].replace_len);
            if (v) return gfxhost__fail(GFXHOST_E_GLSL_ABI, call, "%s: rule %u: replacement uses %s (GFXHOST_GLSL_ABI %u)", owner, i, v, GFXHOST_GLSL_ABI);
        }
    }
    return GFXHOST_OK;
}

uint32_t gfxhost_plugin_rule_id(GfxhostInstance *inst, uint32_t plugin_id, uint32_t rule_index) {
    GFXHOST__LANE_OR("gfxhost_plugin_rule_id", GFXHOST__ON_PR, 0);
    static const char *call = "gfxhost_plugin_rule_id";
    if (!gfxhost__is_live(inst)) return (void)gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL"), 0;
    // (survives loss: a pure read)
    if (plugin_id == 0 || plugin_id > inst->plug_count)
        return (void)gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "no plugin %u (ids start at 1)", plugin_id), 0;
    const GfxhostPlug *g = &inst->plugs[plugin_id - 1];
    if (rule_index >= g->rule_count)
        return (void)gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "plugin %u has %u config rules, no index %u", plugin_id,
                                 g->rule_count, rule_index), 0;
    gfxhost__clear_error();
    return g->first_rule + rule_index;
}

GfxhostResult gfxhost_add_shader_rules(GfxhostInstance *inst, uint32_t plugin_id, const GfxhostShaderRule *rules, uint32_t n,
                                   uint32_t hash_version, uint32_t *first_id_out) {
    GFXHOST__LANE("gfxhost_add_shader_rules", GFXHOST__ON_P);
    static const char *call = "gfxhost_add_shader_rules";
    if (!gfxhost__is_live(inst)) return gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL");
    if (n && !rules) return gfxhost__fail(GFXHOST_E_INVALID, call, "rules is NULL with n %u", n);
    for (uint32_t i = 0; i < n; i++) {   // C1 (element size; a replace_len with replace NULL) before E_NOT_FOUND
        if (rules[i].size != sizeof *rules) return gfxhost__fail(GFXHOST_E_INVALID, call, "rule %u: size %u", i, rules[i].size);
        if (rules[i].replace_len && !rules[i].replace)
            return gfxhost__fail(GFXHOST_E_INVALID, call, "rule %u: replace_len %u with replace NULL", i, rules[i].replace_len);
    }
    GFXHOST__ALIVE(call);
    if (plugin_id == 0 || plugin_id > inst->plug_count)
        return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "no plugin %u: rules belong to a plugin", plugin_id);
    pthread_mutex_lock(&inst->lock);
    if (n == 0) {
        pthread_mutex_unlock(&inst->lock);
        if (first_id_out) *first_id_out = 0;
        return gfxhost__ok(GFXHOST_OK);
    }
    char owner[96];
    snprintf(owner, sizeof owner, "plugin %s", inst->plugs[plugin_id - 1].name);
    GfxhostResult r = gfxhost__rules_check(call, owner, rules, n, hash_version, GFXHOST_MAX_RULES - inst->rule_count,
                                        GFXHOST_MAX_GLSL_BYTES - inst->glsl_bytes);
    if (r) {
        pthread_mutex_unlock(&inst->lock);
        return r;
    }
    // copy everything first (all or nothing): rep[i] the replacement, rep[n + i] the note
    char **rep = gfxhost__calloc(&inst->fs, 2 * (size_t)n, sizeof *rep);
    if (!rep) goto oom;
    for (uint32_t i = 0; i < n; i++) {
        if (rules[i].replace) {
            rep[i] = gfxhost__calloc(&inst->fs, 1, rules[i].replace_len + 1u);
            if (!rep[i]) goto oom_rep;
            memcpy(rep[i], rules[i].replace, rules[i].replace_len);
            rep[i][rules[i].replace_len] = 0;
        }
        if (rules[i].note) {
            size_t l = strlen(rules[i].note);
            rep[n + i] = gfxhost__calloc(&inst->fs, 1, l + 1);
            if (!rep[n + i]) goto oom_rep;
            memcpy(rep[n + i], rules[i].note, l);
        }
    }
    if (inst->rule_count + n > inst->rule_cap) {
        uint32_t cap = inst->rule_cap;
        while (cap < inst->rule_count + n) cap = cap * 2 > GFXHOST_MAX_RULES ? GFXHOST_MAX_RULES : cap * 2;
        GfxhostRule *nr = gfxhost__realloc(&inst->fs, inst->rules, (size_t)cap * sizeof *nr);
        if (!nr) goto oom_rep;
        inst->rules = nr;
        inst->rule_cap = cap;
    }
    uint32_t first = inst->rule_count + 1;
    for (uint32_t i = 0; i < n; i++) {
        GfxhostRule *d = &inst->rules[inst->rule_count++];
        memset(d, 0, sizeof *d);
        d->plugin_id = plugin_id;
        d->stage = rules[i].stage, d->quirks = rules[i].quirks, d->variant = rules[i].variant, d->hash = rules[i].hash;
        d->enabled = rules[i].enabled != 0;
        d->kind = gfxhost__rule_kind(&rules[i]);
        d->generation = d->applied_generation = 1;
        if (d->kind & GFXHOST_RULE_TRANSLATION) d->generation = 2;   // (§2.4, D39) added after create: PENDING
        d->replace = rep[i];
        d->replace_len = rules[i].replace ? rules[i].replace_len : 0;
        d->note = rep[n + i];
        inst->glsl_bytes += d->replace_len;
    }
    gfxhost__free(rep);
    pthread_mutex_unlock(&inst->lock);
    for (uint32_t i = 0; i < n; i++)   // (D39) its matching built shaders re-translated (a disabled rule: none)
        if (gfxhost__rule_kind(&rules[i]) & GFXHOST_RULE_TRANSLATION) {
            if (rules[i].enabled) {
                gfxhost__retranslate(inst, first + i);
            } else {   // (a rule that is off changes nothing: PENDING with pending 0 until the next present)
                pthread_mutex_lock(&inst->lock);
                inst->rules_xlat_pending = 1;
                pthread_mutex_unlock(&inst->lock);
            }
        }
    if (first_id_out) *first_id_out = first;
    gfxhost__use(inst, GFXHOST__U_RULES_ADD);
    return gfxhost__ok(GFXHOST_OK);
oom_rep:
    for (uint32_t i = 0; i < 2 * n; i++) gfxhost__free(rep[i]);
    gfxhost__free(rep);
oom:
    pthread_mutex_unlock(&inst->lock);
    return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "copying %u rules", n);
}

GfxhostResult gfxhost_rule_state(GfxhostInstance *inst, uint32_t rule_id, GfxhostRuleState *out) {
    GFXHOST__LANE("gfxhost_rule_state", GFXHOST__ON_PR);
    static const char *call = "gfxhost_rule_state";
    if (!gfxhost__is_live(inst) || !out) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", inst ? "out" : "inst");
    if (out->size < sizeof *out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out->size %u too small", out->size);
    pthread_mutex_lock(&inst->lock);
    if (rule_id == 0 || rule_id > inst->rule_count) {
        pthread_mutex_unlock(&inst->lock);
        return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "no rule %u", rule_id);
    }
    const GfxhostRule *r = &inst->rules[rule_id - 1];
    GfxhostRuleState s;
    memset(&s, 0, sizeof s);
    s.size = (uint32_t)sizeof s;
    s.kind = r->kind;
    s.enabled = r->enabled;
    s.pending = r->pending;   // (D39) its re-translations not finished
    s.generation = r->generation;
    s.applied_generation = r->applied_generation;
    s.applied_serial = r->applied_serial;
    pthread_mutex_unlock(&inst->lock);
    *out = s;
    return gfxhost__ok(GFXHOST_OK);
}

// setter sequence (setters.c)
GfxhostResult gfxhost__setter_done(GfxhostInstance *inst);

GfxhostResult gfxhost_rule_enable(GfxhostInstance *inst, uint32_t rule_id, uint32_t on) {
    GFXHOST__LANE("gfxhost_rule_enable", GFXHOST__ON_PR);
    static const char *call = "gfxhost_rule_enable";
    if (!gfxhost__is_live(inst)) return gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL");
    GFXHOST__ALIVE(call);
    pthread_mutex_lock(&inst->lock);
    if (rule_id == 0 || rule_id > inst->rule_count) {
        pthread_mutex_unlock(&inst->lock);
        return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "no rule %u", rule_id);
    }
    GfxhostRule *r = &inst->rules[rule_id - 1];
    uint32_t want = on != 0;
    int changed = r->enabled != want;
    if (changed) {
        r->enabled = want;
        r->generation++;
        // draw-time only: applies at the next recorded present (D27: gfxhost__rules_at_present); a translation rule
        // re-translates its matching shader (D39), then applies at the next recorded present
        if (!(r->kind & GFXHOST_RULE_TRANSLATION)) r->plain_pending = 1, inst->rules_plain_pending = 1;
    }
    int retrans = changed && (r->kind & GFXHOST_RULE_TRANSLATION);
    // the rule's log line carries its note (r12, CONTRACTS §1.11 "Notes"); formatted under the lock, logged after it
    char line[GFXHOST_MAX_RULE_NOTE_BYTES + 160];
    if (changed)
        snprintf(line, sizeof line, "rule %u (plugin %s, %s %016llx) %s%s%s", rule_id, inst->plugs[r->plugin_id - 1].name,
                 gfxhost__stage_name(r->stage), (unsigned long long)r->hash, want ? "on" : "off", r->note ? ": " : "",
                 r->note ? r->note : "");
    pthread_mutex_unlock(&inst->lock);
    if (retrans) gfxhost__retranslate(inst, rule_id);
    if (changed) gfxhost__log(inst, GFXHOST_LOG_DEBUG, "%s", line), gfxhost__use(inst, GFXHOST__U_RULES_ENABLE);
    return gfxhost__setter_done(inst);
}

GfxhostResult gfxhost_rule_enable_at(GfxhostInstance *inst, uint64_t nvn_cmdbuf, uint32_t rule_id, uint32_t on) {
    GFXHOST__LANE("gfxhost_rule_enable_at", GFXHOST__ON_P);
    static const char *call = "gfxhost_rule_enable_at";
    if (!gfxhost__is_live(inst)) return gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL");
    GFXHOST__ALIVE(call);
    pthread_mutex_lock(&inst->lock);
    int known = rule_id != 0 && rule_id <= inst->rule_count;
    uint32_t kind = known ? inst->rules[rule_id - 1].kind : 0;
    pthread_mutex_unlock(&inst->lock);
    if (!known) return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "no rule %u", rule_id);
    GfxhostResult res = gfxhost__mk_cb(inst, call, &nvn_cmdbuf);   // (§0 r5: the buffer before E_UNSUPPORTED)
    if (res) return res;
    if (kind & GFXHOST_RULE_TRANSLATION)
        return gfxhost__fail(GFXHOST_E_UNSUPPORTED, call, "rule %u has translation quirks: only gfxhost_rule_enable toggles it",
                             rule_id);
    // §2.4: PENDING, gen+1 now; APPLIED at the marker, in the present that carries it (D27). The marker goes in under
    // the lock, so the generation it carries is the one it made; without room, nothing changes
    pthread_mutex_lock(&inst->lock);
    GfxhostRule *r = &inst->rules[rule_id - 1];
    uint32_t want = on != 0;
    int changed = r->enabled != want;
    GfxhostMk m = { .kind = GFXHOST__MK_RULE, .a = rule_id, .b = r->generation + (changed ? 1 : 0) };
    res = gfxhost__mk_put(inst, call, nvn_cmdbuf, &m, (uint32_t)offsetof(GfxhostMk, u));
    if (!res && changed) r->enabled = want, r->generation++, r->plain_pending = 0;
    pthread_mutex_unlock(&inst->lock);
    if (res) return res;
    if (changed) gfxhost__use(inst, GFXHOST__U_RULES_ENABLE);
    return gfxhost__setter_done(inst);
}

// (frames.c, under lock) a recorded present: the plain enables of draw-time rules waiting for it are APPLIED there,
// and (D39, §2.4) every PENDING translation rule whose re-translations are done
void gfxhost__rules_at_present(GfxhostInstance *inst, uint64_t serial) {
    if (inst->rules_xlat_pending) {
        uint32_t left = 0;
        for (uint32_t i = 0; i < inst->rule_count; i++) {
            GfxhostRule *r = &inst->rules[i];
            if (!(r->kind & GFXHOST_RULE_TRANSLATION) || r->applied_generation == r->generation) continue;
            if (r->pending) { left = 1; continue; }
            r->applied_generation = r->generation, r->applied_serial = serial;
            r->xlat_unsent = 1, inst->rules_xlat_unsent = 1;
        }
        inst->rules_xlat_pending = left;
    }
    if (!inst->rules_plain_pending) return;
    for (uint32_t i = 0; i < inst->rule_count; i++)
        if (inst->rules[i].plain_pending) {
            GfxhostRule *r = &inst->rules[i];
            r->plain_pending = 0;
            r->applied_generation = r->generation, r->applied_serial = serial;
        }
    inst->rules_plain_pending = 0;
}

GfxhostResult gfxhost_add_variants(GfxhostInstance *inst, uint32_t plugin_id, const char *text, uint64_t len,
                               uint32_t format_version) {
    GFXHOST__LANE("gfxhost_add_variants", GFXHOST__ON_P);
    static const char *call = "gfxhost_add_variants";
    if (!gfxhost__is_live(inst)) return gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL");
    if (len && !text) return gfxhost__fail(GFXHOST_E_INVALID, call, "text is NULL with len %llu", (unsigned long long)len);
    GFXHOST__ALIVE(call);
    if (plugin_id == 0 || plugin_id > inst->plug_count) return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "no plugin %u", plugin_id);
    if (format_version != GFXHOST_VARIANTS_FMT_V1)
        return gfxhost__fail(GFXHOST_E_UNSUPPORTED, call, "variant format %u (this library reads %u)", format_version, GFXHOST_VARIANTS_FMT_V1);
    if (len > GFXHOST_MAX_VARIANT_TEXT)
        return gfxhost__fail(GFXHOST_E_LIMIT, call, "%llu bytes (limit %u)", (unsigned long long)len, GFXHOST_MAX_VARIANT_TEXT);
    uint64_t bad = gfxhost__variants_bad_line(text, len);
    if (bad) return gfxhost__fail(GFXHOST_E_INVALID, call, "line %llu is not a G / C record", (unsigned long long)bad);
    if (!len) return gfxhost__ok(GFXHOST_OK);
    pthread_mutex_lock(&inst->lock);
    GfxhostPlug *g = &inst->plugs[plugin_id - 1];
    // the limit is on the text the port gave, seed and added together, up to and including GFXHOST_MAX_VARIANT_TEXT
    // (§1.5 Pre: len <= the limit); the newline the library may put between two texts doesn't count
    if (g->variants_given + len > GFXHOST_MAX_VARIANT_TEXT) {
        pthread_mutex_unlock(&inst->lock);
        return gfxhost__fail(GFXHOST_E_LIMIT, call, "plugin %u's variant text would be %llu bytes (limit %u)", plugin_id,
                           (unsigned long long)(g->variants_given + len), GFXHOST_MAX_VARIANT_TEXT);
    }
    char *v = gfxhost__realloc(&inst->fs, g->variants, (size_t)(g->variants_len + len + 2));
    if (!v) {
        pthread_mutex_unlock(&inst->lock);
        return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "copying %llu bytes", (unsigned long long)len);
    }
    if (g->variants_len && v[g->variants_len - 1] != '\n') v[g->variants_len++] = '\n';
    memcpy(v + g->variants_len, text, (size_t)len);
    g->variants_len += len;
    g->variants_given += len;
    v[g->variants_len] = 0;
    g->variants = v;
    pthread_mutex_unlock(&inst->lock);
    gfxhost__use(inst, GFXHOST__U_VARIANTS_ADD);
    return gfxhost__ok(GFXHOST_OK);
}

// (frames.c, after a recorded present, without the lock; D39) EV_RETRANSLATED (a = rule id) for each translation rule
// applied there, and the re-translation log line with the rule's note (CONTRACTS §1.11)
void gfxhost__rules_after_present(GfxhostInstance *inst) {
    for (;;) {
        uint32_t ids[16], n = 0;
        char lines[16][GFXHOST_MAX_RULE_NOTE_BYTES + 160];
        pthread_mutex_lock(&inst->lock);
        if (!inst->rules_xlat_unsent) {
            pthread_mutex_unlock(&inst->lock);
            return;
        }
        for (uint32_t i = 0; i < inst->rule_count && n < 16; i++) {
            GfxhostRule *r = &inst->rules[i];
            if (!r->xlat_unsent) continue;
            r->xlat_unsent = 0;
            ids[n] = i + 1;
            snprintf(lines[n++], sizeof lines[0], "rule %u (plugin %s, %s %016llx) re-translated, applied at present %llu%s%s",
                     i + 1, inst->plugs[r->plugin_id - 1].name, gfxhost__stage_name(r->stage), (unsigned long long)r->hash,
                     (unsigned long long)r->applied_serial, r->note ? ": " : "", r->note ? r->note : "");
        }
        if (n < 16) inst->rules_xlat_unsent = 0;
        pthread_mutex_unlock(&inst->lock);
        for (uint32_t k = 0; k < n; k++) {
            gfxhost__log(inst, GFXHOST_LOG_INFO, "%s", lines[k]);
            gfxhost__event_post(inst, GFXHOST__EV_RETRANS_KIND, ids[k], 0);
        }
        if (!n) return;
    }
}
