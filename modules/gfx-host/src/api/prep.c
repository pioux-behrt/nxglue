// gfx-host: gfxhost_prep_add with code (CONTRACTS §1.5). Every blob that passes
// the checks is copied (the hashed part: const_offset + const_size bytes) into the instance's shader table, keyed
// by its GFXHOST_HASH_V1, and queued as a BACKGROUND translate job. The job calls each interested plugin's
// on_shader on the worker lane with the hash and stage (before anything is decoded), then translates (xlat.c, X1):
// READY with its SPIR-V entry in the shared store, or FAILED (logged, counted) when the code can't be decoded,
// translated or compiled. While the id is OPEN the table is
// the fallback id's set; GFXHOST_PREP_LAST freezes it (FROZEN with code, OFF without), which opens the per-game
// folder games/fb-<32 hex> and starts prewarm.
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>

#include "api.h"
#define XXH_INLINE_ALL
#include "xxhash.h"

#define CALL "gfxhost_prep_add"

// ---- GFXHOST_HASH_V1 (CONTRACTS §5.2): FNV-1a 64 over the first const_offset + const_size bytes
uint64_t gfxhost__hash_v1(const void *p, uint64_t n) {
    const uint8_t *b = p;
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

// ---- the shader table: open addressing on the hash (power-of-two capacity, at most half full), under inst->lock
static uint32_t slot_of(uint64_t h, uint32_t cap) { return (uint32_t)((h * 0x9E3779B97F4A7C15ull) >> 32) & (cap - 1); }

GfxhostShader *gfxhost__shader_find(GfxhostInstance *inst, uint64_t hash) {
    if (!inst->shader_cap) return NULL;
    for (uint32_t i = slot_of(hash, inst->shader_cap);; i = (i + 1) & (inst->shader_cap - 1)) {
        GfxhostShader *s = inst->shaders[i];
        if (!s) return NULL;
        if (s->hash == hash) return s;
    }
}
static void table_put(GfxhostInstance *inst, GfxhostShader *s) {
    uint32_t i = slot_of(s->hash, inst->shader_cap);
    while (inst->shaders[i]) i = (i + 1) & (inst->shader_cap - 1);
    inst->shaders[i] = s;
    inst->shader_count++;
}
static int table_room(GfxhostInstance *inst, uint32_t more) {   // grows so that count + more stays <= cap / 2
    uint64_t need = (uint64_t)inst->shader_count + more;
    if (need * 2 <= inst->shader_cap) return 0;
    uint32_t cap = inst->shader_cap ? inst->shader_cap : 64;
    while ((uint64_t)cap < need * 2) cap *= 2;
    GfxhostShader **t = gfxhost__calloc(&inst->fs, cap, sizeof *t);
    if (!t) return -1;
    GfxhostShader **old = inst->shaders;
    uint32_t oc = inst->shader_cap;
    inst->shaders = t, inst->shader_cap = cap, inst->shader_count = 0;
    for (uint32_t i = 0; i < oc; i++)
        if (old[i]) table_put(inst, old[i]);
    gfxhost__free(old);
    return 0;
}

void gfxhost__shaders_free(GfxhostInstance *inst) {
    for (uint32_t i = 0; i < inst->shader_cap; i++)
        if (inst->shaders[i]) gfxhost__free(inst->shaders[i]->code), gfxhost__free(inst->shaders[i]);
    gfxhost__free(inst->shaders);
    inst->shaders = NULL, inst->shader_cap = inst->shader_count = 0;
}

// ---- the stage of a stage-0 blob: the Shader Program Header's ShaderType (word 0 bits 10..13, 1 vertex .. 5 pixel:
// the GFXHOST_STAGE_VS .. FS values; NVIDIA's open-gpu-doc). The blob is what the GPU's program address holds in
// NVN's layout (D36): the 0x30-byte NVN header, then the SPH at 0x30, then the code at 0x80, so the header is only
// read when const_offset leaves room for both. Reading the stage is not decoding (§1.5: on_shader runs first).
static uint32_t header_stage(const uint8_t *code, uint64_t const_offset) {
    if (const_offset < 0x80) return 0;
    const uint8_t *h = code + 0x30;
    uint32_t w0 = (uint32_t)h[0] | (uint32_t)h[1] << 8 | (uint32_t)h[2] << 16 | (uint32_t)h[3] << 24;
    uint32_t t = (w0 >> 10) & 0xFu;
    return t >= GFXHOST_STAGE_VS && t <= GFXHOST_STAGE_FS ? t : 0;
}

// ---- rules by hash: an index over inst->rules, rebuilt when the rule count changed (under inst->lock)
static int rule_index(GfxhostInstance *inst) {
    if (inst->rule_ix_n == inst->rule_count && inst->rule_ix) return 0;
    uint32_t cap = 64;
    while (cap < inst->rule_count * 2u) cap *= 2;
    uint32_t *ix = gfxhost__calloc(&inst->fs, cap, sizeof *ix);
    if (!ix) return -1;
    for (uint32_t id = 1; id <= inst->rule_count; id++) {
        uint32_t i = slot_of(inst->rules[id - 1].hash, cap);
        while (ix[i]) i = (i + 1) & (cap - 1);
        ix[i] = id;
    }
    gfxhost__free(inst->rule_ix);
    inst->rule_ix = ix, inst->rule_ix_cap = cap, inst->rule_ix_n = inst->rule_count;
    return 0;
}
// the rules matching (stage, hash), in id order, into out (at most max); returns the number found
static uint32_t rules_matching(GfxhostInstance *inst, uint32_t stage, uint64_t hash, uint32_t *out, uint32_t max) {
    uint32_t n = 0;
    if (rule_index(inst) || !inst->rule_ix_cap) return 0;
    for (uint32_t i = slot_of(hash, inst->rule_ix_cap); inst->rule_ix[i]; i = (i + 1) & (inst->rule_ix_cap - 1)) {
        const GfxhostRule *r = &inst->rules[inst->rule_ix[i] - 1];
        if (r->hash != hash || (r->stage != GFXHOST_STAGE_ANY && r->stage != stage)) continue;
        uint32_t id = inst->rule_ix[i], k = n < max ? n : max;
        if (n < max) n++;
        while (k > 0 && out[k - 1] > id) { if (k < max) out[k] = out[k - 1]; k--; }   // keep id order
        if (k < max) out[k] = id;
    }
    return n;
}

// ---- the worker lane's services (CONTRACTS §1.10): callable only from W
static GfxhostResult svc_astc(GfxhostWorkerCtx *c, const void *src, uint64_t len, uint32_t w, uint32_t h, uint32_t block,
                            void *dst, uint64_t cap) {
    (void)c, (void)src, (void)len, (void)w, (void)h, (void)block, (void)dst, (void)cap;
    if (gfxhost__lane != GFXHOST__LANE_W) return gfxhost__wrong_lane("astc_decode");
    return gfxhost__fail(GFXHOST_E_UNSUPPORTED, "astc_decode", "the texture decoders come with the NVN core");
}
static GfxhostResult svc_bc(GfxhostWorkerCtx *c, const void *src, uint64_t len, uint32_t w, uint32_t h, uint32_t bc,
                          void *dst, uint64_t cap) {
    (void)c, (void)src, (void)len, (void)w, (void)h, (void)bc, (void)dst, (void)cap;
    if (gfxhost__lane != GFXHOST__LANE_W) return gfxhost__wrong_lane("bc_decode");
    return gfxhost__fail(GFXHOST_E_UNSUPPORTED, "bc_decode", "the texture decoders come with the NVN core");
}
static void svc_log(GfxhostWorkerCtx *c, uint32_t level, const char *msg) {
    if (gfxhost__lane != GFXHOST__LANE_W || !c || !msg) return;
    GfxhostInstance *inst = gfxhost__live;   // (a worker-lane call runs inside a live instance's job)
    if (!inst || c->plugin_id == 0 || c->plugin_id > inst->plug_count) return;
    gfxhost__log(inst, level > GFXHOST_LOG_DEBUG ? GFXHOST_LOG_DEBUG : level, "[%s] %s", inst->plugs[c->plugin_id - 1].name, msg);
}
static const GfxhostWorkerServices g_wsvc = { .size = sizeof g_wsvc, .astc_decode = svc_astc, .bc_decode = svc_bc, .log = svc_log };

// hook statistics (gfxhost_hook_stats): one record per (plugin, hook), under inst->lock
static void hook_count(GfxhostInstance *inst, uint32_t plugin, uint32_t hook, uint64_t ns, uint32_t budget_error) {
    pthread_mutex_lock(&inst->lock);
    GfxhostHookCount *h = &inst->plugs[plugin - 1].hk[hook];
    h->calls++;
    h->total_ns += ns;
    if (ns > h->max_ns) h->max_ns = ns;
    h->budget_errors += budget_error;
    pthread_mutex_unlock(&inst->lock);
}

// ---- one build of a shader for a variant: every interested plugin's on_shader (lane W), then the translation and
// its SPIR-V entry (xlat.c), under the enabled translation rules that match it (D39: their variant bits, NO_OPT,
// PRECISE and replacements in the key; a replacement whose interface doesn't match is REPLACE_MISMATCH and left out).
// variant: OWN_VARIANT for the shader's own build (the rules' variant bits), else a seen variant. 0 built (xo
// filled), -1 FAILED (xo->error), with *stage_out the stage it resolved and *variant_out the variant built.
#define OWN_VARIANT UINT64_MAX
static int build(GfxhostInstance *inst, GfxhostShader *s, uint64_t variant, uint32_t worker_index, GfxhostXlatOut *xo,
                 uint32_t *stage_out, uint64_t *variant_out) {
    uint32_t stage = s->stage ? s->stage : header_stage(s->code, s->const_offset);
    *stage_out = stage;
    uint32_t match[16];
    char lines[4][GFXHOST_MAX_RULE_NOTE_BYTES + 160];
    uint32_t nl = 0;
    uint64_t edits[GFXHOST__XLAT_MAX_PARTS];   // the non-empty edits' hashes in plugin order, then the rules' (D36, D39)
    uint32_t nedit = 0;
    GfxhostXlatRep reps[16];
    uint32_t rep_rule[16], nrep = 0, xflags = 0;
    uint64_t rule_variant = 0;
    pthread_mutex_lock(&inst->lock);
    uint32_t nm = rules_matching(inst, stage, s->hash, match, 16);
    for (uint32_t k = 0; k < nm; k++) {   // (D39) the enabled translation rules, in id order
        const GfxhostRule *r = &inst->rules[match[k] - 1];
        if (!r->enabled || !(r->kind & GFXHOST_RULE_TRANSLATION)) continue;
        rule_variant |= r->variant;
        if (r->quirks & GFXHOST_Q_NO_OPT) xflags |= GFXHOST__XB_NO_OPT;
        if (r->quirks & GFXHOST_Q_PRECISE) xflags |= GFXHOST__XB_PRECISE;
        if (r->replace && r->replace_len) {
            GfxhostXlatRep *x = &reps[nrep];
            x->text_hash = XXH3_64bits(r->replace, r->replace_len) | 1;
            gfxhost__glsl_interface(r->replace, r->replace_len, &x->in, &x->out);
            rep_rule[nrep++] = match[k];
        }
    }

    for (uint32_t k = 0; k < nm && k < 4; k++) {   // the match lines carry the rule's note (CONTRACTS §1.11 r12)
        const GfxhostRule *r = &inst->rules[match[k] - 1];
        snprintf(lines[nl++], sizeof lines[0], "rule %u (plugin %s, %s %016llx) matched%s%s", match[k],
                 inst->plugs[r->plugin_id - 1].name, gfxhost__stage_name(r->stage), (unsigned long long)r->hash,
                 r->note ? ": " : "", r->note ? r->note : "");
    }
    pthread_mutex_unlock(&inst->lock);
    for (uint32_t k = 0; k < nl; k++) gfxhost__log(inst, GFXHOST_LOG_DEBUG, "%s", lines[k]);
    for (uint32_t p = 1; p <= inst->plug_count; p++) {
        GfxhostPlug *g = &inst->plugs[p - 1];
        if (!g->on_shader) continue;
        // this plugin's rule for the shader: its lowest-id enabled match; WANT_FILTERED: only its HOOK rules call it
        uint32_t rule_id = 0, hook = 0;
        pthread_mutex_lock(&inst->lock);
        for (uint32_t k = 0; k < nm; k++) {
            const GfxhostRule *r = &inst->rules[match[k] - 1];
            if (r->plugin_id != p || !r->enabled) continue;
            if (!rule_id) rule_id = match[k];
            if (r->quirks & GFXHOST_Q_HOOK) hook = 1;
        }
        pthread_mutex_unlock(&inst->lock);
        if ((g->flags & GFXHOST_PLUGIN_WANT_FILTERED) && !hook) continue;
        GfxhostWorkerCtx c = { .size = sizeof c, .plugin_id = p, .plugin_ctx = g->ctx, .svc = &g_wsvc,
                               .perf_tier = inst->perf_tier, .worker_index = worker_index, .supplier = NULL };
        GfxhostShaderInfo info = { .size = sizeof info, .stage = stage, .hash = s->hash, .hash_version = GFXHOST_HASH_V1,
                                   .rule_id = rule_id, .code = (const uint32_t *)s->code,
                                   .code_words = (uint32_t)(s->const_offset / 4) };
        GfxhostShaderEdit e;
        memset(&e, 0, sizeof e);
        e.size = (uint32_t)sizeof e;
        int serial = !(g->flags & GFXHOST_PLUGIN_CONCURRENT_OK);   // one call at a time per (plugin, callback)
        if (serial) pthread_mutex_lock(&g->shader_mu);
        uint64_t t0 = gfxhost__now_ns(inst);
        uint32_t was = gfxhost__lane_enter(GFXHOST__LANE_W);
        g->on_shader(&c, &info, &e);
        gfxhost__lane_leave(was);
        uint64_t ns = gfxhost__now_ns(inst) - t0;
        if (serial) pthread_mutex_unlock(&g->shader_mu);
        uint32_t bad = e.insert_count > GFXHOST_MAX_INSERTS;   // CONTRACTS §6: the edit is rejected for this shader
        uint64_t eh = 0;
        if (bad)
            gfxhost__log(inst, GFXHOST_LOG_WARN, "plugin %s: on_shader for %016llx: %u inserts (limit %u), edit ignored",
                       g->name, (unsigned long long)s->hash, e.insert_count, GFXHOST_MAX_INSERTS);
        else if (gfxhost__xlat_edit_hash(inst, p, &e, &eh)) {   // (D36) a snippet id it doesn't have, or of another kind
            bad = 1, eh = 0;
            gfxhost__log(inst, GFXHOST_LOG_WARN, "plugin %s: on_shader for %016llx: a snippet id that isn't one of its "
                       "snippets of that kind, edit ignored", g->name, (unsigned long long)s->hash);
        }
        if (eh) edits[nedit++] = eh;
        hook_count(inst, p, GFXHOST_HOOK_ON_SHADER, ns, bad);
    }
    // the translation (X1, D36): Maxwell -> GLSL -> SPIR-V, the entry in the shared store
    memset(xo, 0, sizeof *xo);
    if (variant == OWN_VARIANT) variant = rule_variant;
    *variant_out = variant;
    if (!stage) {
        snprintf(xo->error, sizeof xo->error, "stage 0 and no graphics stage in its header");
        return -1;
    }
    int r = gfxhost__xlat_build(inst, s, stage, variant, edits, nedit, reps, nrep, xflags, xo);
    for (uint32_t i = 0; r == 0 && i < nrep; i++) {   // (§2.4) the original kept for this shader, logged
        if (!(xo->mismatch & (1u << i))) continue;
        char line[GFXHOST_MAX_RULE_NOTE_BYTES + 200];
        pthread_mutex_lock(&inst->lock);
        GfxhostRule *rr = &inst->rules[rep_rule[i] - 1];
        rr->kind |= GFXHOST_RULE_REPLACE_MISMATCH;
        snprintf(line, sizeof line, "rule %u (plugin %s, %s %016llx): its replacement doesn't match the original's "
                 "interface (in %#x / out %#x, the original in %#x / out %#x): the original is kept%s%s", rep_rule[i],
                 inst->plugs[rr->plugin_id - 1].name, gfxhost__stage_name(rr->stage), (unsigned long long)rr->hash,
                 reps[i].in, reps[i].out, xo->attr_mask, xo->out_mask, rr->note ? ": " : "", rr->note ? rr->note : "");
        pthread_mutex_unlock(&inst->lock);
        gfxhost__log(inst, GFXHOST_LOG_WARN, "%s", line);
    }
    return r;
}

// the seen list's other variants of a shader just built (D38): one BACKGROUND job each, built after it
static void variant_run(GfxhostInstance *inst, GfxhostJob *j, uint32_t worker_index);
static void queue_variants(GfxhostInstance *inst, GfxhostShader *s) {
    uint64_t v[16];
    pthread_mutex_lock(&inst->lock);
    uint32_t n = gfxhost__seen_variants(inst, s->hash, v, 16);
    GfxhostJob *jobs[16];
    uint32_t nj = 0;
    for (uint32_t i = 0; i < n; i++) {
        GfxhostJob *j = gfxhost__job_new(inst, GFXHOST__JK_TRANSLATE, GFXHOST_JOB_BACKGROUND, 0);
        if (!j) break;   // (an allocation failure skips the rest: built at first use instead)
        j->key = s->hash ^ (v[i] * 0x9E3779B97F4A7C15ull);
        j->amount = s->const_offset / 8;
        j->run = variant_run;
        j->payload = s, j->arg = v[i];
        jobs[nj++] = j;
    }
    pthread_mutex_unlock(&inst->lock);
    for (uint32_t i = 0; i < nj; i++) gfxhost__sched_push(inst, &inst->sched, jobs[i]);
}
static void variant_run(GfxhostInstance *inst, GfxhostJob *j, uint32_t worker_index) {
    GfxhostShader *s = j->payload;
    GfxhostXlatOut xo;
    uint32_t stage;
    uint64_t built;
    int ok = build(inst, s, j->arg, worker_index, &xo, &stage, &built) == 0;
    pthread_mutex_lock(&inst->lock);
    if (ok && xo.cached) inst->spirv_cached++;
    else if (ok) inst->spirv_built++;
    pthread_mutex_unlock(&inst->lock);
    if (ok) {
        gfxhost__seen_note(inst, stage, s->hash, j->arg, xo.key);
        atomic_store(&inst->seen_dirty, 1);
    } else {
        gfxhost__log(inst, GFXHOST_LOG_DEBUG, "shader %016llx variant 0x%llx: FAILED: %s", (unsigned long long)s->hash,
                   (unsigned long long)j->arg, xo.error);
    }
}

// The shader's own build and its state: READY with its key (swapped in for the next draws) or FAILED. rule_gen:
// (D39) a re-translation's (generation << 32 | rule id), whose pending count it finishes, or 0.
static void own_build(GfxhostInstance *inst, GfxhostShader *s, uint32_t worker_index, uint64_t rule_gen) {
    GfxhostXlatOut xo;
    uint32_t stage;
    uint64_t built;
    int ok = build(inst, s, OWN_VARIANT, worker_index, &xo, &stage, &built) == 0;
    pthread_mutex_lock(&inst->lock);
    uint32_t was = s->state;
    s->state = ok ? GFXHOST__SH_READY : GFXHOST__SH_FAILED;
    s->rstage = stage;
    if (ok) {
        memcpy(s->key, xo.key, 16);
        s->attr_mask = xo.attr_mask, s->out_mask = xo.out_mask, s->features = xo.features;
        if (xo.cached) inst->spirv_cached++;
        else inst->spirv_built++;
    }
    if (was == GFXHOST__SH_QUEUED) {   // (counted once a shader)
        if (ok) inst->shaders_ready++;
        else inst->shaders_failed++;
    } else if (was != s->state) {
        if (ok) inst->shaders_ready++, inst->shaders_failed--;
        else inst->shaders_ready--, inst->shaders_failed++;
    }
    if (rule_gen) {
        GfxhostRule *r = &inst->rules[(uint32_t)rule_gen - 1];
        if (r->generation == rule_gen >> 32 && r->pending) r->pending--;
    }
    pthread_mutex_unlock(&inst->lock);
    if (ok) {   // (D37) a record for the seen list, appended by the next flush; (D38) its seen variants
        gfxhost__seen_note(inst, stage, s->hash, built, xo.key);
        atomic_store(&inst->seen_dirty, 1);
        if (!rule_gen) queue_variants(inst, s);
    }
    if (!stage)
        gfxhost__log(inst, GFXHOST_LOG_DEBUG, "shader %016llx: stage 0 and no graphics stage in its header: FAILED",
                   (unsigned long long)s->hash);
    else if (!ok)
        gfxhost__log(inst, GFXHOST_LOG_DEBUG, "shader %s %016llx: FAILED: %s", gfxhost__stage_name(stage),
                   (unsigned long long)s->hash, xo.error);
}

// ---- the translate job (BACKGROUND, kind GFXHOST__JK_TRANSLATE, key = the hash): the shader's own build
static void translate_run(GfxhostInstance *inst, GfxhostJob *j, uint32_t worker_index) {
    own_build(inst, j->payload, worker_index, 0);
}

// ---- re-translation (§2.4, D39): one VISIBLE job per (rule, matching built shader), never coalesced; a job whose
// rule was toggled again before it ran is stale and does nothing (its generation is checked when it starts: the
// rule table can move under the scheduler's lock, so stale() can't read it)
static void retranslate_run(GfxhostInstance *inst, GfxhostJob *j, uint32_t worker_index) {
    uint32_t id = (uint32_t)j->arg;
    pthread_mutex_lock(&inst->lock);
    int stale = inst->rules[id - 1].generation != j->arg >> 32;
    pthread_mutex_unlock(&inst->lock);
    if (!stale) own_build(inst, j->payload, worker_index, j->arg);
}
void gfxhost__retranslate(GfxhostInstance *inst, uint32_t rule_id) {
    pthread_mutex_lock(&inst->lock);
    GfxhostRule *r = &inst->rules[rule_id - 1];
    r->pending = 0;
    inst->rules_xlat_pending = 1;
    GfxhostShader *s = gfxhost__shader_find(inst, r->hash);
    GfxhostJob *j = NULL;
    // a shader still QUEUED builds under the rule's new state anyway; one not built yet has no stage to match
    if (s && s->state != GFXHOST__SH_QUEUED && (r->stage == GFXHOST_STAGE_ANY || r->stage == s->rstage) &&
        (j = gfxhost__job_new(inst, GFXHOST__JK_TRANSLATE, GFXHOST_JOB_VISIBLE, 0)) != NULL) {
        j->key = 0;
        j->amount = s->const_offset / 8;
        j->run = retranslate_run;
        j->payload = s, j->arg = r->generation << 32 | rule_id;
        r->pending = 1;
    }
    pthread_mutex_unlock(&inst->lock);
    if (j) gfxhost__sched_push(inst, &inst->sched, j);
}

static GfxhostJob *translate_job(GfxhostInstance *inst, GfxhostShader *s) {
    GfxhostJob *j = gfxhost__job_new(inst, GFXHOST__JK_TRANSLATE, GFXHOST_JOB_BACKGROUND, 0);
    if (!j) return NULL;
    j->key = s->hash;
    j->amount = s->const_offset / 8;   // Maxwell instructions are 8 bytes
    j->run = translate_run;
    j->payload = s;                    // owned by the table, not the job
    return j;
}

// ---- prewarm (CONTRACTS §2.5): WAITING -> RUNNING at the freeze (or at create with a config id) -> DONE, each
// change with EV_CACHE. Its work list is the per-game seen list (H6, D8). Each record's SPIR-V entry is read and
// verified (a damaged one removed; a good one marked used for pruning, D33), so the entries this game uses are warm
// and whole before its shaders come (D38). Nothing is built here: that needs the code, which only prep_add brings,
// and then the shader's own job builds it with every plugin's edit (F5.8) and its seen variants after it.
// Pipelines from the records are M1b (the draw-time state).
static void prewarm_run(GfxhostInstance *inst, GfxhostJob *j, uint32_t worker_index) {
    (void)j, (void)worker_index;
    pthread_mutex_lock(&inst->lock);
    int running = inst->cache.prewarm_state == GFXHOST_PREWARM_RUNNING;
    uint32_t n = running ? inst->seen_count : 0;
    uint8_t (*keys)[16] = n ? gfxhost__calloc(&inst->fs, n, 16) : NULL;
    for (uint32_t i = 0; keys && i < n; i++) memcpy(keys[i], inst->seen[i].key, 16);
    inst->cache.prewarm_total = n;
    pthread_mutex_unlock(&inst->lock);
    if (!running) return;
    uint32_t warm = 0;
    for (uint32_t i = 0; keys && i < n; i++) {
        void *spv = NULL;
        uint64_t len = 0;
        if (gfxhost__spirv_get(inst, keys[i], &spv, &len) == 0) warm++;
        gfxhost__free(spv);
        pthread_mutex_lock(&inst->lock);
        inst->cache.prewarm_done = i + 1;
        pthread_mutex_unlock(&inst->lock);
    }
    if (n && !keys) gfxhost__log(inst, GFXHOST_LOG_WARN, "prewarm: no memory for %u records: not read", n);
    gfxhost__free(keys);
    pthread_mutex_lock(&inst->lock);
    int changed = inst->cache.prewarm_state == GFXHOST_PREWARM_RUNNING;
    if (changed) {
        inst->cache.prewarm_done = inst->cache.prewarm_total;
        inst->cache.prewarm_state = GFXHOST_PREWARM_DONE;
    }
    pthread_mutex_unlock(&inst->lock);
    if (n) gfxhost__log(inst, GFXHOST_LOG_INFO, "prewarm: %u of the seen list's %u SPIR-V entries in the cache", warm, n);
    if (changed) gfxhost__event_post(inst, GFXHOST__EV_CACHE_KIND, 0, 0);
}

// The prewarm job, allocated before the call that starts prewarm commits anything (C4: an allocation failure fails
// the call); with inst->lock held.
GfxhostJob *gfxhost__prewarm_job(GfxhostInstance *inst) {
    GfxhostJob *j = gfxhost__job_new(inst, GFXHOST__JK_PREWARM, GFXHOST_JOB_BACKGROUND, 0);
    if (!j) return NULL;
    j->key = 1;
    j->run = prewarm_run;
    return j;
}
// Starts prewarm if it is WAITING, with the job from gfxhost__prewarm_job (with inst->lock held). Returns the job
// to push after the unlock, or NULL (prewarm OFF, GFXHOST_CFG_NO_PREWARM: the job is freed).
GfxhostJob *gfxhost__prewarm_start(GfxhostInstance *inst, GfxhostJob *j) {
    if (inst->cache.prewarm_state != GFXHOST_PREWARM_WAITING) {
        gfxhost__free(j);
        return NULL;
    }
    inst->cache.prewarm_state = GFXHOST_PREWARM_RUNNING;
    inst->cache.prewarm_done = 0;
    inst->cache.prewarm_total = 0;
    return j;
}

// ---- the freeze (CONTRACTS §2.5): with inst->lock held while the id is OPEN. by: 1 PREP_LAST, 2 the first present.
// scratch holds at least shader_count u64 and pw is the prewarm job (or NULL when prewarm is OFF), both allocated
// by the caller before it committed anything; the caller frees scratch. Returns the prewarm job to push after the
// unlock, or NULL. The id is XXH3-128 over the sorted distinct hashes (u64 little-endian), written as "fb-" and its
// canonical (big-endian) hex.
static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
GfxhostJob *gfxhost__id_freeze(GfxhostInstance *inst, uint32_t by, uint64_t serial, uint64_t *scratch, GfxhostJob *pw) {
    GfxhostCacheState *cs = &inst->cache;
    if (!inst->shader_count) {   // no code: the per-game layers stay off (OFF), prewarm OFF
        cs->id_state = GFXHOST_ID_OFF;
        cs->prewarm_state = GFXHOST_PREWARM_OFF;
        gfxhost__free(pw);
        return NULL;
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < inst->shader_cap; i++)
        if (inst->shaders[i]) scratch[n++] = inst->shaders[i]->hash;
    qsort(scratch, n, sizeof *scratch, cmp_u64);
    uint8_t *le = (uint8_t *)scratch;   // in place: each u64 as 8 bytes little-endian
    for (uint32_t i = 0; i < n; i++) {
        uint64_t v = scratch[i];
        for (int k = 0; k < 8; k++) le[8 * i + k] = (uint8_t)(v >> (8 * k));
    }
    XXH128_canonical_t c;
    XXH128_canonicalFromHash(&c, XXH3_128bits(le, (size_t)n * 8));
    static const char d[] = "0123456789abcdef";
    char hex[33];
    for (int i = 0; i < 16; i++) hex[2 * i] = d[c.digest[i] >> 4], hex[2 * i + 1] = d[c.digest[i] & 15];
    hex[32] = 0;
    cs->id_state = GFXHOST_ID_FROZEN;
    cs->id_frozen_by = by;
    cs->id_frozen_serial = serial;
    snprintf(cs->id_name, sizeof cs->id_name, "fb-%s", hex);
    char dir[GFXHOST_CACHE_PATH_MAX];
    snprintf(dir, sizeof dir, "%s/v%u/games/%s", inst->root, GFXHOST_CACHE_FORMAT, cs->id_name);   // fits: create checked
    if (gfxhost__mkdir_p(dir) == 0) {
        snprintf(cs->game_dir, sizeof cs->game_dir, "%s", dir);
    } else {   // §2.5: the game continues without per-game caching (flagged, counted, logged)
        int e = errno;
        cs->game_dir[0] = 0;
        cs->flags |= GFXHOST_CACHE_F_GAME_DIR_FAILED;
        cs->io_errors++;
        gfxhost__log(inst, GFXHOST_LOG_WARN, "fallback id %s: mkdir %s: %s: per-game caching is off for this run",
                   cs->id_name, dir, strerror(e));
    }
    snprintf(cs->pipeline_file, sizeof cs->pipeline_file, "%s/pipelines-%s.bin", inst->driver_dir, cs->id_name);
    gfxhost__log(inst, GFXHOST_LOG_INFO, "fallback id %s frozen by %s from %u shaders", cs->id_name,
               by == 1 ? "GFXHOST_PREP_LAST" : "the first present", inst->shader_count);
    return gfxhost__prewarm_start(inst, pw);
}

// After a freeze to FROZEN with a folder (without inst->lock, before the prewarm job is pushed): the seen list, then
// GFXHOST_CACHE_RESET (§2.5: "at the freeze for a fallback id, before anything is loaded"). The freeze has already
// happened, so a seen list that can't be read for lack of memory leaves prewarm with nothing (logged): prewarm is
// an optimisation, and the call's own result stays the freeze's.
void gfxhost__layers_after_freeze(GfxhostInstance *inst) {
    if (gfxhost__seen_load(inst))
        gfxhost__log(inst, GFXHOST_LOG_WARN, "fallback id %s: out of memory reading its seen list: no prewarm this run",
                   inst->cache.id_name);
    gfxhost__cache_reset_if_set(inst);
    pthread_mutex_lock(&inst->lock);
    inst->cache.prewarm_total = inst->seen_count;
    pthread_mutex_unlock(&inst->lock);
}

// ---- gfxhost_prep_add
static GfxhostResult check_blob(const GfxhostShaderBlob *b, uint32_t i) {
    if (b->const_offset == 0) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "blobs[%u]: const_offset 0 (no code)", i);
    if (b->stage != 0 && (b->stage < GFXHOST_STAGE_VS || b->stage > GFXHOST_STAGE_CS))
        return gfxhost__fail(GFXHOST_E_INVALID, CALL, "blobs[%u]: stage %u (0 or GFXHOST_STAGE_VS..CS)", i, b->stage);
    uint64_t end = b->const_offset + b->const_size;
    if (end < b->const_offset || end > GFXHOST_MAX_BLOB_BYTES)
        return gfxhost__fail(GFXHOST_E_INVALID, CALL, "blobs[%u]: const_offset + const_size is over GFXHOST_MAX_BLOB_BYTES (%u)", i,
                           GFXHOST_MAX_BLOB_BYTES);
    if (b->len < end)
        return gfxhost__fail(GFXHOST_E_INVALID, CALL, "blobs[%u]: len %llu < const_offset + const_size %llu", i,
                           (unsigned long long)b->len, (unsigned long long)end);
    return GFXHOST_OK;
}

GfxhostResult gfxhost_prep_add(GfxhostInstance *inst, const GfxhostShaderBlob *blobs, uint32_t n, uint32_t flags) {
    GFXHOST__LANE(CALL, GFXHOST__ON_P);
    if (!gfxhost__is_live(inst)) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "inst is NULL or not live");
    if (n && !blobs) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "blobs is NULL with n %u", n);
    for (uint32_t i = 0; i < n; i++)
        if (blobs[i].size != sizeof blobs[i])   // an array: every element is the header's struct (C1)
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "blobs[%u].size %u, want %zu", i, blobs[i].size, sizeof blobs[i]);
        else if (!blobs[i].code)
            return gfxhost__fail(GFXHOST_E_INVALID, CALL, "blobs[%u].code is NULL", i);
    GFXHOST__ALIVE(CALL);
    if (n > GFXHOST_MAX_PREP_BATCH)
        return gfxhost__fail(GFXHOST_E_LIMIT, CALL, "%u blobs (GFXHOST_MAX_PREP_BATCH %u)", n, GFXHOST_MAX_PREP_BATCH);
    for (uint32_t i = 0; i < n; i++) {
        GfxhostResult r = check_blob(&blobs[i], i);
        if (r) return r;
    }
    // the batch's arrays (counted by the fault seam, which is under inst->lock), then the hashes outside the lock
    // (the only per-byte work of the call), then the copies and jobs: nothing joins the table until every
    // allocation of the batch has worked (C4, C5)
    uint64_t one, *hash = &one;
    GfxhostShader **add = NULL;
    GfxhostJob **jobs = NULL;
    uint32_t setcap = 1, *set = NULL;   // the batch's new shaders by hash (index + 1 into add): duplicates in O(1)
    while (setcap < 2 * n) setcap *= 2;
    if (n) {
        pthread_mutex_lock(&inst->lock);
        if (n > 1) hash = gfxhost__calloc(&inst->fs, n, sizeof *hash);
        add = hash ? gfxhost__calloc(&inst->fs, n, sizeof *add) : NULL;
        jobs = add ? gfxhost__calloc(&inst->fs, n, sizeof *jobs) : NULL;
        set = jobs ? gfxhost__calloc(&inst->fs, setcap, sizeof *set) : NULL;
        pthread_mutex_unlock(&inst->lock);
        if (!set) {
            gfxhost__free(jobs), gfxhost__free(add);
            if (hash != &one) gfxhost__free(hash);
            return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "the batch of %u blobs", n);
        }
    }
    for (uint32_t i = 0; i < n; i++) hash[i] = gfxhost__hash_v1(blobs[i].code, blobs[i].const_offset + blobs[i].const_size);
    pthread_mutex_lock(&inst->lock);
    uint32_t na = 0;
    int oom = 0;
    for (uint32_t i = 0; i < n && !oom; i++) {
        if (gfxhost__shader_find(inst, hash[i])) continue;          // a duplicate of an earlier batch adds nothing
        uint32_t at = slot_of(hash[i], setcap);
        while (set[at] && add[set[at] - 1]->hash != hash[i]) at = (at + 1) & (setcap - 1);
        if (set[at]) continue;                                       // or of this batch
        uint64_t len = blobs[i].const_offset + blobs[i].const_size;
        GfxhostShader *s = gfxhost__calloc(&inst->fs, 1, sizeof *s);
        uint8_t *code = s ? gfxhost__calloc(&inst->fs, 1, (size_t)len) : NULL;
        if (!code) {
            gfxhost__free(s);
            oom = 1;
            break;
        }
        memcpy(code, blobs[i].code, (size_t)len);
        s->hash = hash[i], s->stage = blobs[i].stage, s->code = code, s->len = len, s->const_offset = blobs[i].const_offset;
        s->state = GFXHOST__SH_QUEUED;
        add[na] = s;
        jobs[na] = translate_job(inst, s);
        if (!jobs[na]) {
            gfxhost__free(code), gfxhost__free(s);
            oom = 1;
            break;
        }
        set[at] = ++na;
    }
    if (!oom && table_room(inst, na)) oom = 1;
    uint32_t was = inst->cache.id_state;
    int freeze = (flags & GFXHOST_PREP_LAST) && was == GFXHOST_ID_OPEN;
    uint64_t *scratch = NULL;
    GfxhostJob *pw = NULL;
    if (!oom && freeze && inst->shader_count + na) {   // the freeze's sort buffer and prewarm job (C4)
        scratch = gfxhost__calloc(&inst->fs, inst->shader_count + na, sizeof *scratch);
        if (!scratch) oom = 1;
        else if (inst->cache.prewarm_state == GFXHOST_PREWARM_WAITING && !(pw = gfxhost__prewarm_job(inst))) oom = 1;
    }
    if (oom) {
        gfxhost__free(scratch);
        for (uint32_t k = 0; k < na; k++) gfxhost__free(jobs[k]), gfxhost__free(add[k]->code), gfxhost__free(add[k]);
        pthread_mutex_unlock(&inst->lock);
        gfxhost__free(set), gfxhost__free(add), gfxhost__free(jobs);
        if (hash != &one) gfxhost__free(hash);
        return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "copying the batch of %u blobs", n);
    }
    for (uint32_t k = 0; k < na; k++) table_put(inst, add[k]);
    if (freeze) pw = gfxhost__id_freeze(inst, 1, 0, scratch, pw);
    int layers = freeze && inst->cache.id_state == GFXHOST_ID_FROZEN && inst->cache.game_dir[0];
    pthread_mutex_unlock(&inst->lock);
    gfxhost__free(scratch);
    if (layers) gfxhost__layers_after_freeze(inst);
    if (freeze) gfxhost__io_housekeep(inst);   // (D34) the id is known: the run's cache housekeeping
    // the jobs go to the scheduler in blob order (after the table holds their shaders)
    for (uint32_t k = 0; k < na; k++) gfxhost__sched_push(inst, &inst->sched, jobs[k]);
    if (pw) gfxhost__sched_push(inst, &inst->sched, pw);
    gfxhost__free(set), gfxhost__free(add), gfxhost__free(jobs);
    if (hash != &one) gfxhost__free(hash);
    if (freeze) gfxhost__event_post(inst, GFXHOST__EV_CACHE_KIND, 0, 0), gfxhost__use(inst, GFXHOST__U_PREP_FREEZE);
    // GFXHOST_FROZEN: the fallback id was frozen before this call and the batch brought new code (§1.5)
    return gfxhost__ok(was == GFXHOST_ID_FROZEN && na ? GFXHOST_FROZEN : GFXHOST_OK);
}
