// gfx-host: the typed setters and markers (CONTRACTS §1.6). B2: results, validation and the setter counter. B3 C2b
// (D20): a plain setter writes its values into inst->out under the lock that takes its number, so each recorded
// present copies exactly the setters numbered up to its setter_seq_applied; the frame uses that copy when it runs. B3
// (D27): the marker forms record into the guest's command buffers through the core, replayed when they execute.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stddef.h>

#include "api.h"

// the calling thread's last setter number, for the instance it came from
static _Thread_local uint64_t t_seq, t_seq_serial;

typedef void (*GfxhostApply)(GfxhostOut *o, const void *v);
static GfxhostResult setter_apply(GfxhostInstance *inst, GfxhostApply apply, const void *v) {
    pthread_mutex_lock(&inst->lock);   // (the lock that orders recorded presents: frames.c)
    if (apply) apply(&inst->out, v);
    uint64_t n = atomic_fetch_add(&inst->setter_seq, 1) + 1;
    pthread_mutex_unlock(&inst->lock);
    t_seq = n;
    t_seq_serial = inst->serial;
    return gfxhost__ok(GFXHOST_OK);
}
GfxhostResult gfxhost__setter_done(GfxhostInstance *inst);   // (rules.c: rule_enable, which keeps its own state)
GfxhostResult gfxhost__setter_done(GfxhostInstance *inst) { return setter_apply(inst, NULL, NULL); }

static void apply_present(GfxhostOut *o, const void *v) {
    const GfxhostPresentState *s = v;
    if (s->set & GFXHOST_PRESENT_CROP) memcpy(o->crop, s->crop, sizeof o->crop);
    if (s->set & GFXHOST_PRESENT_BARS) o->bars_rgba = s->bars_rgba;
    if (s->set & GFXHOST_PRESENT_ROTATION) o->rotation = s->rotation;
    if (s->set & GFXHOST_PRESENT_FILTER) o->filter = s->filter;
}
static void apply_pacing(GfxhostOut *o, const void *v) {
    memcpy(&o->pacing, v, sizeof o->pacing);   // (the version-1 fields; a larger caller struct's tail is ignored)
    o->pacing.size = (uint32_t)sizeof o->pacing;
}
static void apply_scale(GfxhostOut *o, const void *v) {
    memcpy(&o->scale, v, sizeof o->scale);
    o->scale.size = (uint32_t)sizeof o->scale;
}

uint64_t gfxhost_last_setter_seq(GfxhostInstance *inst) {
    GFXHOST__LANE_OR("gfxhost_last_setter_seq", GFXHOST__ON_PR, 0);
    if (!gfxhost__is_live(inst)) return (void)gfxhost__fail(GFXHOST_E_INVALID, "gfxhost_last_setter_seq", "inst is NULL"), 0;
    // (survives loss: a pure read)
    gfxhost__clear_error();
    return t_seq_serial == inst->serial ? t_seq : 0;
}

static GfxhostResult check_present(const char *call, const GfxhostPresentState *s) {
    if (s->set & GFXHOST_PRESENT_FLIP && s->flip)
        return gfxhost__fail(GFXHOST_E_UNSUPPORTED, call, "flip 0x%x: GFXHOST_FLIP_* is reserved in 1.0", s->flip);
    if (s->set & GFXHOST_PRESENT_ROTATION && s->rotation > GFXHOST_ROTATE_270)
        return gfxhost__fail(GFXHOST_E_INVALID, call, "unknown rotation %u", s->rotation);
    if (s->set & GFXHOST_PRESENT_FILTER && s->filter != GFXHOST_FILTER_LINEAR && s->filter != GFXHOST_FILTER_NEAREST)
        return gfxhost__fail(GFXHOST_E_INVALID, call, "unknown filter %u", s->filter);
    return GFXHOST_OK;
}

GfxhostResult gfxhost_present_set(GfxhostInstance *inst, const GfxhostPresentState *s) {
    GFXHOST__LANE("gfxhost_present_set", GFXHOST__ON_PR);
    static const char *call = "gfxhost_present_set";
    if (!gfxhost__is_live(inst) || !s) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", inst ? "s" : "inst");
    if (s->size < sizeof *s) return gfxhost__fail(GFXHOST_E_INVALID, call, "s->size %u too small", s->size);
    GFXHOST__ALIVE(call);
    GfxhostResult r = check_present(call, s);
    if (r) return r;
    gfxhost__use(inst, GFXHOST__U_PRESENT_SET);
    return setter_apply(inst, apply_present, s);
}

// ---- markers (D27): a marker form finds the guest's command buffer (an address the core knows, or the one the calling
// thread records: GFXHOST_CMDBUF_CURRENT), and puts an GfxhostMk into its stream; the executor hands it back
// (gfxhost__marker_exec) each time the list runs, so a resubmitted buffer replays it
GfxhostResult gfxhost__mk_cb(GfxhostInstance *inst, const char *call, uint64_t *cb) {
    if (*cb == GFXHOST_CMDBUF_CURRENT) {
        uint64_t g = gfxhost__mk_current(inst);
        if (!g) return gfxhost__fail(GFXHOST_E_NOT_RECORDING, call, "this thread is not recording a command buffer");
        *cb = g;
        return GFXHOST_OK;
    }
    int recording = 0;
    if (!gfxhost__mk_find(inst, *cb, &recording))
        return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "no NVN command buffer at 0x%llx", (unsigned long long)*cb);
    if (!recording)
        return gfxhost__fail(GFXHOST_E_NOT_RECORDING, call, "the command buffer at 0x%llx is not recording",
                             (unsigned long long)*cb);
    return GFXHOST_OK;
}
GfxhostResult gfxhost__mk_put(GfxhostInstance *inst, const char *call, uint64_t cb, const GfxhostMk *m, uint32_t len) {
    int r = gfxhost__mk_record(inst, cb, m, len);
    if (r == -2) return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "no room for a marker in the command buffer at 0x%llx",
                                      (unsigned long long)cb);
    if (r) return gfxhost__fail(GFXHOST_E_NOT_RECORDING, call, "the command buffer at 0x%llx is not recording",
                                (unsigned long long)cb);
    return gfxhost__ok(GFXHOST_OK);
}
#define MK_LEN(field) ((uint32_t)(offsetof(GfxhostMk, u) + sizeof(((GfxhostMk *)0)->u.field)))

GfxhostResult gfxhost_present_set_at(GfxhostInstance *inst, uint64_t nvn_cmdbuf, const GfxhostPresentState *s) {
    GFXHOST__LANE("gfxhost_present_set_at", GFXHOST__ON_P);
    static const char *call = "gfxhost_present_set_at";
    if (!gfxhost__is_live(inst) || !s) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", inst ? "s" : "inst");
    if (s->size < sizeof *s) return gfxhost__fail(GFXHOST_E_INVALID, call, "s->size %u too small", s->size);
    GFXHOST__ALIVE(call);
    GfxhostResult r = gfxhost__mk_cb(inst, call, &nvn_cmdbuf);
    if (!r) r = check_present(call, s);
    if (r) return r;
    GfxhostMk m = { .kind = GFXHOST__MK_PRESENT };
    memcpy(&m.u.ps, s, sizeof m.u.ps);   // (the version-1 fields)
    m.u.ps.size = (uint32_t)sizeof m.u.ps;
    gfxhost__use(inst, GFXHOST__U_PRESENT_SET);
    return gfxhost__mk_put(inst, call, nvn_cmdbuf, &m, MK_LEN(ps));
}

GfxhostResult gfxhost_scene_set(GfxhostInstance *inst, uint64_t nvn_cmdbuf, const GfxhostScene *s) {
    GFXHOST__LANE("gfxhost_scene_set", GFXHOST__ON_P);
    static const char *call = "gfxhost_scene_set";
    if (!gfxhost__is_live(inst) || !s) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", inst ? "s" : "inst");
    if (s->size < sizeof *s) return gfxhost__fail(GFXHOST_E_INVALID, call, "s->size %u too small", s->size);
    GFXHOST__ALIVE(call);
    GfxhostResult r = gfxhost__mk_cb(inst, call, &nvn_cmdbuf);
    if (r) return r;
    GfxhostMk m = { .kind = GFXHOST__MK_SCENE };   // (replayed and counted; what a scene does is M1b's)
    memcpy(&m.u.scene, s, sizeof m.u.scene);
    m.u.scene.size = (uint32_t)sizeof m.u.scene;
    return gfxhost__mk_put(inst, call, nvn_cmdbuf, &m, MK_LEN(scene));
}

// §1.6: more than GFXHOST_MAX_MARKERS_PER_DRAW since the plugin's last draw is E_LIMIT. Counted per (command buffer,
// plugin) from that buffer's draw count: a draw recorded into it starts the count again (under lock)
static int mk_count_full(GfxhostInstance *inst, uint64_t cb, uint32_t plugin, uint64_t draws) {
    uint32_t i, free_ix = UINT32_MAX;
    for (i = 0; i < GFXHOST__MK_COUNTS; i++) {
        if (inst->mk_count[i].cb == cb && inst->mk_count[i].plugin == plugin) break;
        if (!inst->mk_count[i].cb && free_ix == UINT32_MAX) free_ix = i;
    }
    if (i == GFXHOST__MK_COUNTS) {   // (a new pair: a free entry, else the oldest made goes)
        i = free_ix != UINT32_MAX ? free_ix : inst->mk_count_next++ % GFXHOST__MK_COUNTS;
        inst->mk_count[i].cb = cb, inst->mk_count[i].plugin = plugin, inst->mk_count[i].draws = draws;
        inst->mk_count[i].n = 0;
    }
    if (inst->mk_count[i].draws != draws) inst->mk_count[i].draws = draws, inst->mk_count[i].n = 0;
    if (inst->mk_count[i].n >= GFXHOST_MAX_MARKERS_PER_DRAW) return 1;
    inst->mk_count[i].n++;
    return 0;
}

GfxhostResult gfxhost_cmd_marker(GfxhostInstance *inst, uint64_t nvn_cmdbuf, uint32_t plugin_id, uint64_t value) {
    GFXHOST__LANE("gfxhost_cmd_marker", GFXHOST__ON_P);
    static const char *call = "gfxhost_cmd_marker";
    if (!gfxhost__is_live(inst)) return gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL");
    GFXHOST__ALIVE(call);
    if (plugin_id == 0 || plugin_id > inst->plug_count) return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "no plugin %u", plugin_id);
    GfxhostResult r = gfxhost__mk_cb(inst, call, &nvn_cmdbuf);
    if (r) return r;
    uint64_t draws = gfxhost__mk_draws(inst, nvn_cmdbuf);
    pthread_mutex_lock(&inst->lock);
    int full = mk_count_full(inst, nvn_cmdbuf, plugin_id, draws);
    pthread_mutex_unlock(&inst->lock);
    if (full) return gfxhost__fail(GFXHOST_E_LIMIT, call, "plugin %u: more than %u markers since its last draw", plugin_id,
                                   GFXHOST_MAX_MARKERS_PER_DRAW);
    GfxhostMk m = { .kind = GFXHOST__MK_CMD, .a = plugin_id, .b = value };   // (GfxhostDraw.markers: M1b)
    r = gfxhost__mk_put(inst, call, nvn_cmdbuf, &m, (uint32_t)offsetof(GfxhostMk, u));
    if (r) {   // (not recorded: not counted)
        pthread_mutex_lock(&inst->lock);
        for (uint32_t i = 0; i < GFXHOST__MK_COUNTS; i++)
            if (inst->mk_count[i].cb == nvn_cmdbuf && inst->mk_count[i].plugin == plugin_id && inst->mk_count[i].n)
                inst->mk_count[i].n--;
        pthread_mutex_unlock(&inst->lock);
    }
    return r;
}

GfxhostResult gfxhost_signal(GfxhostInstance *inst, uint64_t nvn_cmdbuf, uint32_t sig, uint32_t arg) {
    GFXHOST__LANE("gfxhost_signal", GFXHOST__ON_P);
    static const char *call = "gfxhost_signal";
    if (!gfxhost__is_live(inst)) return gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL");
    GFXHOST__ALIVE(call);
    GfxhostResult r = gfxhost__mk_cb(inst, call, &nvn_cmdbuf);
    if (r) return r;
    // an unknown sig is ignored (OK, §0: gfxhost_signal accepts unknown selectors): nothing recorded. 1.0 defines no
    // signal yet, so every sig is unknown; a defined one would be recorded as GFXHOST__MK_SIGNAL {a = sig, b = arg}
    (void)sig, (void)arg;
    return gfxhost__ok(GFXHOST_OK);
}

// the executor reached a marker (the core's executing thread, during the frame it belongs to: fr_pend's head)
void gfxhost__marker_exec(GfxhostInstance *inst, const void *p, uint32_t len) {
    GfxhostMk m;
    if (len < offsetof(GfxhostMk, u) || len > sizeof m) return;
    memset(&m, 0, sizeof m);
    memcpy(&m, p, len);
    pthread_mutex_lock(&inst->lock);
    if (m.kind < GFXHOST__MK_KINDS) inst->mk_exec[m.kind]++;
    if (m.kind == GFXHOST__MK_PRESENT && len >= MK_LEN(ps)) {
        // from here on in stream order: this frame and those recorded after it, and the state later presents copy
        apply_present(&inst->out, &m.u.ps);
        for (uint32_t i = 0; i < inst->fr_pend_n; i++)
            apply_present(&inst->fr_pend[(inst->fr_pend_head + i) % GFXHOST__FRAMES_PENDING].out, &m.u.ps);
    } else if (m.kind == GFXHOST__MK_RULE && m.a && m.a <= inst->rule_count) {
        GfxhostRule *r = &inst->rules[m.a - 1];
        if (r->generation == m.b && r->applied_generation != m.b) {   // (a later enable supersedes this one)
            r->applied_generation = m.b;
            r->applied_serial = inst->fr_pend_n ? inst->fr_pend[inst->fr_pend_head].serial : inst->present_serial + 1;
        }
    }
    pthread_mutex_unlock(&inst->lock);
}

GfxhostResult gfxhost_pacing_set(GfxhostInstance *inst, const GfxhostPacing *p) {
    GFXHOST__LANE("gfxhost_pacing_set", GFXHOST__ON_PR);
    static const char *call = "gfxhost_pacing_set";
    if (!gfxhost__is_live(inst) || !p) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", inst ? "p" : "inst");
    if (p->size < sizeof *p) return gfxhost__fail(GFXHOST_E_INVALID, call, "p->size %u too small", p->size);
    GFXHOST__ALIVE(call);
    if (p->policy == GFXHOST_PACE_SKIP)
        return gfxhost__fail(GFXHOST_E_UNSUPPORTED, call, "GFXHOST_PACE_SKIP is reserved in 1.0");
    if (p->policy < GFXHOST_PACE_TRUTHFUL || p->policy > GFXHOST_PACE_FIXED)
        return gfxhost__fail(GFXHOST_E_UNSUPPORTED, call, "unknown pacing policy %u", p->policy);
    if (p->policy == GFXHOST_PACE_FIXED && !p->display_ticks && !p->target_interval_ns)
        return gfxhost__fail(GFXHOST_E_INVALID, call, "GFXHOST_PACE_FIXED with display_ticks and target_interval_ns both 0");
    if (p->display_ticks > GFXHOST_MAX_DISPLAY_TICKS)
        return gfxhost__fail(GFXHOST_E_LIMIT, call, "display_ticks %u (limit %u)", p->display_ticks, GFXHOST_MAX_DISPLAY_TICKS);
    gfxhost__use(inst, GFXHOST__U_PACE_TRUTHFUL + (p->policy - GFXHOST_PACE_TRUTHFUL));
    if (p->policy == GFXHOST_PACE_FIXED && p->display_ticks) gfxhost__use(inst, GFXHOST__U_PACE_TICKS);
    return setter_apply(inst, apply_pacing, p);
}

GfxhostResult gfxhost_set_render_scale(GfxhostInstance *inst, const GfxhostRenderScale *s) {
    GFXHOST__LANE("gfxhost_set_render_scale", GFXHOST__ON_PR);
    static const char *call = "gfxhost_set_render_scale";
    if (!gfxhost__is_live(inst) || !s) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", inst ? "s" : "inst");
    if (s->size < sizeof *s) return gfxhost__fail(GFXHOST_E_INVALID, call, "s->size %u too small", s->size);
    GFXHOST__ALIVE(call);
    switch (s->mode) {
    case GFXHOST_SCALE_MATCH: break;
    case GFXHOST_SCALE_FIXED:
        if (!s->width || !s->height) return gfxhost__fail(GFXHOST_E_INVALID, call, "FIXED with a zero size %ux%u", s->width, s->height);
        break;
    case GFXHOST_SCALE_FACTOR:
        if (!isfinite(s->factor) || !(s->factor > 0.0f))
            return gfxhost__fail(GFXHOST_E_INVALID, call, "FACTOR %g: must be finite and above 0", (double)s->factor);
        break;
    default: return gfxhost__fail(GFXHOST_E_INVALID, call, "unknown mode %u", s->mode);
    }
    gfxhost__use(inst, s->mode == GFXHOST_SCALE_MATCH ? GFXHOST__U_SCALE_MATCH
                       : s->mode == GFXHOST_SCALE_FIXED ? GFXHOST__U_SCALE_FIXED : GFXHOST__U_SCALE_FACTOR);
    return setter_apply(inst, apply_scale, s);
}

// gfxhost_set_guest_clock: clock.c

// The guest waits' time per guest context (C4, D28): the core reports each wait with the GfxhostArgs.guest_ctx of the
// call that waited. The first GFXHOST__GW_CTX_MAX contexts are kept; later ones are not counted (logged once).
void gfxhost__guest_blocked_add(GfxhostInstance *inst, void *guest_ctx, uint64_t ns) {
    if (!guest_ctx) return;
    pthread_mutex_lock(&inst->gw_mu);
    uint32_t i = 0;
    while (i < inst->gw_n && inst->gw_blocked[i].ctx != guest_ctx) i++;
    if (i == inst->gw_n && i < GFXHOST__GW_CTX_MAX) inst->gw_blocked[inst->gw_n++].ctx = guest_ctx;
    int full = i == GFXHOST__GW_CTX_MAX && !inst->gw_full_logged;
    if (i < GFXHOST__GW_CTX_MAX) inst->gw_blocked[i].ns += ns;
    if (full) inst->gw_full_logged = 1;
    pthread_mutex_unlock(&inst->gw_mu);
    if (full)
        gfxhost__log(inst, GFXHOST_LOG_WARN, "gfxhost_blocked_ns: more than %u guest contexts waited; the later ones "
                     "are not counted", GFXHOST__GW_CTX_MAX);
}

uint64_t gfxhost_blocked_ns(GfxhostInstance *inst, void *guest_ctx) {
    GFXHOST__LANE_OR("gfxhost_blocked_ns", GFXHOST__ON_P, 0);
    if (!gfxhost__is_live(inst)) return (void)gfxhost__fail(GFXHOST_E_INVALID, "gfxhost_blocked_ns", "inst is NULL"), 0;
    // (survives loss: a pure read)
    gfxhost__clear_error();
    uint64_t ns = 0;
    pthread_mutex_lock(&inst->gw_mu);
    for (uint32_t i = 0; i < inst->gw_n; i++)
        if (guest_ctx && inst->gw_blocked[i].ctx == guest_ctx) ns = inst->gw_blocked[i].ns;
    pthread_mutex_unlock(&inst->gw_mu);
    return ns;
}
