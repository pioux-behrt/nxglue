// SPDX-License-Identifier: MIT
// The scene / UI split's classifier: split_rule.h (research/scene-ui-split-20261129.md §3.3). Pure, fixed arrays only.
#include "split_rule.h"
#include <string.h>

static const char *const why_names[SPLIT_WHY_N] = {"scalable", "NXGLUE_DEBUG_FEATURE:scale", "not 2D", "multisampled", "small",
                                                   "shape", "no render-target flag", "own scale group"};
const char *split_why_name(int why) { return why >= 0 && why < SPLIT_WHY_N ? why_names[why] : "?"; }
const char *split_none_name(int w) {
    switch (w) {
    case SPLIT_NONE_NO_PRESENT: return "no present";
    case SPLIT_NONE_OVERFLOW: return "table full";
    case SPLIT_NONE_NO_DRAWS: return "no draws";
    case SPLIT_NONE_NO_SCENE: return "no scene";
    default: return "-";
    }
}

static uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0x100000001B3ull;
}

// x is a pure copy of one target of its own guest size: every pass into it is a copy from that target, or draws that
// are all composite draws sampling only it. That target, else -1.
static int pure_src(const SplitIn *in, int x) {
    int s = -1;
    bool any = false;
    for (int i = 0; i < in->np; i++) {
        const SplitPass *p = &in->p[i];
        if (p->tgt != x) continue;
        any = true;
        if (!p->copy && (p->ztest || p->mixed || p->ui || !p->comp)) return -1;
        if (p->src >= in->nt) return -1;   // (SPLIT_NO, SPLIT_MANY)
        if (s < 0) s = p->src;
        else if (s != p->src) return -1;
    }
    if (!any || s < 0 || s == x) return -1;
    const SplitTarget *a = &in->t[s], *b = &in->t[x];
    if (a->depth || a->w != b->w || a->h != b->h) return -1;
    return s;
}

void split_rule(const SplitIn *in, SplitOut *o) {
    memset(o, 0, sizeof *o);
    o->ui_base = o->scene_depth = o->marker_pass = -1;
#define NONE(w) do { o->why_none = (w); o->key = mix(0x4E4Fu, (uint64_t)(w)); return; } while (0)
    if (in->overflow) NONE(SPLIT_NONE_OVERFLOW);
    if (in->presented < 0 || in->presented >= in->nt) NONE(SPLIT_NONE_NO_PRESENT);
    uint64_t draws = 0, scene_like = 0;
    for (int i = 0; i < in->np; i++) draws += in->p[i].draws, scene_like += in->p[i].ztest + in->p[i].comp;
    if (!draws) NONE(SPLIT_NONE_NO_DRAWS);
    if (!scene_like) NONE(SPLIT_NONE_NO_SCENE);
#undef NONE

    // 1-3: the final chain, from the presented target back through pure copies; its last member is the UI base
    int u = in->presented;
    o->chain[o->nchain++] = u;
    while (o->nchain < SPLIT_MAX_CHAIN) {
        int s = pure_src(in, u);
        if (s < 0) break;
        bool seen = false;
        for (int k = 0; k < o->nchain; k++) seen |= o->chain[k] == s;
        if (seen) break;
        o->chain[o->nchain++] = u = s;
    }
    o->ui_base = u;

    // the scene depth: of the depth targets in use before U's first composite draw, the one with the most
    // depth-tested draws (a tie: the larger). A depth target first used after U took its composite (Grezzo's and
    // Intelligent Systems' depth-tested UI on a UI-size depth) is never the scene's.
    int fc = in->np;
    for (int i = 0; i < in->np; i++)
        if (in->p[i].tgt == u && !in->p[i].copy && in->p[i].comp) { fc = i; break; }
    uint32_t ztot[SPLIT_MAX_TARGETS] = {0};
    bool cand[SPLIT_MAX_TARGETS] = {0};
    for (int i = 0; i < in->np; i++) {
        const SplitPass *p = &in->p[i];
        if (p->copy || p->depth >= in->nt || p->depth >= SPLIT_MAX_TARGETS || !p->ztest) continue;
        ztot[p->depth] += p->ztest;
        if (i < fc || (i == fc && p->z_before_comp)) cand[p->depth] = true;
    }
    int sd = -1;
    for (int d = 0; d < in->nt && d < SPLIT_MAX_TARGETS; d++) {
        if (!cand[d]) continue;
        if (sd < 0 || ztot[d] > ztot[sd] ||
            (ztot[d] == ztot[sd] && (uint64_t)in->t[d].w * in->t[d].h > (uint64_t)in->t[sd].w * in->t[sd].h)) sd = d;
    }
    o->scene_depth = sd;
    o->scene_depth_draws = sd >= 0 ? ztot[sd] : 0;

    // 3: U's draws by class; 5: the shape and (B) the marker
    int m = -1;
    for (int i = 0; i < in->np; i++) {
        const SplitPass *p = &in->p[i];
        if (p->tgt != u || p->copy) continue;
        bool zs = sd >= 0 && p->depth == sd;
        uint32_t sc = p->mixed + (zs ? p->ztest : 0);
        o->u_comp += p->comp;
        o->u_scene += sc;
        o->u_ui += p->ui + (zs ? 0 : p->ztest);
        if (sc + p->comp) m = i;
    }
    o->shape = o->u_scene ? SPLIT_SHAPE_B : SPLIT_SHAPE_A;
    if (o->shape == SPLIT_SHAPE_B) {
        o->marker_pass = m;
        const SplitPass *p = &in->p[m];
        bool zs = p->depth == sd;
        uint32_t tail = zs ? p->tail_z : p->tail_nz;
        bool leaves = false;
        if (tail) o->marker_fs = zs ? p->tail_z_fs : p->tail_nz_fs;
        else
            for (int i = m + 1; i < in->np; i++)
                if (in->p[i].tgt == u && !in->p[i].copy && in->p[i].draws) {
                    o->marker_fs = in->p[i].first_fs;
                    leaves = in->p[i].depth != sd;
                    break;
                }
        o->marker = mix(mix(0x5350u, o->marker_fs), leaves);
    }

    // 4: classes. The chain: UI. Every other scalable colour target drawn or copied into this frame: scene. The size
    // shortcut: with a scene depth shorter than the UI lines, a scene-class target of UI lines is UI class at once.
    for (int i = 0; i < in->np; i++) {
        int x = in->p[i].tgt;
        if (x >= in->nt || x >= SPLIT_MAX_TARGETS || in->t[x].depth || o->cls[x]) continue;
        bool ch = false;
        for (int k = 0; k < o->nchain; k++) ch |= o->chain[k] == x;
        if (ch) o->cls[x] = SPLIT_CLASS_UI;
        else if (in->t[x].why == SPLIT_WHY_SCALABLE) o->cls[x] = SPLIT_CLASS_SCENE;
    }
    for (int k = 0; k < o->nchain; k++) if (o->chain[k] < SPLIT_MAX_TARGETS && !in->t[o->chain[k]].depth) o->cls[o->chain[k]] = SPLIT_CLASS_UI;
    uint32_t hs = sd >= 0 ? in->t[sd].h : 0;
    for (int x = 0; x < in->nt && x < SPLIT_MAX_TARGETS; x++) {
        if (in->ui_lines && hs && hs < in->ui_lines && o->cls[x] == SPLIT_CLASS_SCENE && in->t[x].h == in->ui_lines)
            o->cls[x] = SPLIT_CLASS_UI, o->by_size[x] = 1;
        o->n_scene += o->cls[x] == SPLIT_CLASS_SCENE;
        o->n_ui += o->cls[x] == SPLIT_CLASS_UI;
    }

    // the answer's identity: the chain and the scene depth by guest size and format, not by object id. A game that
    // presents from two or three swap images (or double-buffers its chain) alternates ids every frame with the same
    // answer; keyed by id, an answer never held for more than one frame.
    uint64_t k = mix(0x53504C54u, (uint64_t)o->shape);
    for (int i = 0; i < o->nchain; i++) {
        const SplitTarget *t = &in->t[o->chain[i]];
        k = mix(mix(k, (uint64_t)t->w << 32 | t->h), t->fmt);
    }
    if (sd >= 0) k = mix(mix(k, (uint64_t)in->t[sd].w << 32 | in->t[sd].h), in->t[sd].fmt);
    else k = mix(k, 0);
    o->key = mix(k, o->marker);
}
