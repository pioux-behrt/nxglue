// Draw history (drawhist.h): draw keys, the content store, two frames, the match rate, the cut heuristic.
// No Vulkan here: the executor passes plain draw identities and guest pointers, so tests/core/t_core_drawhist.c drives
// it with made-up draws. Single-threaded: the thread that executes the frame's commands (as the fg record).
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "fg.h"
#include "drawhist.h"

// ---- settings
static int g_level = -1;           // NXGLUE_DEBUG_TRACE=drawhist (-1: not read yet)
static uint32_t g_keymask = GFXHOST_DH_KEY_DEFAULT;
static double g_cut = 0.5, g_jump = 0.5;
static uint32_t g_logn = 60;
static const char *g_vs_path;
static bool g_need;   // (gfxhost__dh_need) the generated motion vectors are on without NXGLUE_DEBUG_FEATURE=temporal_mv: the temporal upscaler

static void read_settings(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TRACE:drawhist");
    g_level = e && *e ? atoi(e) : 0;
    if (g_level < 0) g_level = 0;
    const char *mv = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:temporal_mv");   // (the generated motion vectors read the history)
    if (!g_level && ((mv && *mv && atoi(mv)) || g_need)) g_level = 1;
    e = gfxhost__getenv("NXGLUE_DEBUG_TRACE:drawhist_key");
    g_keymask = e && *e ? (uint32_t)strtoul(e, NULL, 0) : GFXHOST_DH_KEY_DEFAULT;
    e = gfxhost__getenv("NXGLUE_DEBUG_TRACE:drawhist_cut");
    g_cut = e && *e ? atof(e) / 100.0 : 0.5;
    e = gfxhost__getenv("NXGLUE_DEBUG_TRACE:drawhist_jump");
    g_jump = e && *e ? atof(e) : 0.5;
    e = gfxhost__getenv("NXGLUE_DEBUG_LOG:drawhist_log");
    g_logn = e && *e ? (uint32_t)atoi(e) : 60;
    g_vs_path = gfxhost__getenv("NXGLUE_DEBUG_TRACE:drawhist_vs");
}

// ---- hashing (8 bytes a step; the content store's key and the draw key)
static inline uint64_t fmix(uint64_t h) { h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ull; h ^= h >> 33; return h; }
static inline uint64_t mix2(uint64_t h, uint64_t v) { return (h ^ fmix(v + 0x9e3779b97f4a7c15ull)) * 0x100000001b3ull + 0x632be59bd9b4e019ull; }
static uint64_t hash_bytes(const void *p, size_t n) {
    const uint8_t *b = p; uint64_t h = 0x84222325cbf29ce4ull ^ (n * 0x9e3779b97f4a7c15ull), a = 0, c = 0;
    size_t i = 0;
    for (; i + 16 <= n; i += 16) { uint64_t x, y; memcpy(&x, b + i, 8); memcpy(&y, b + i + 8, 8); a = (a ^ x) * 0x9e3779b97f4a7c15ull; c = (c ^ y) * 0xc2b2ae3d27d4eb4full; a ^= a >> 31; c ^= c >> 29; }
    for (; i + 8 <= n; i += 8) { uint64_t x; memcpy(&x, b + i, 8); a = (a ^ x) * 0x9e3779b97f4a7c15ull; a ^= a >> 31; }
    if (i < n) { uint64_t x = 0; memcpy(&x, b + i, n - i); c = (c ^ x) * 0xc2b2ae3d27d4eb4full; }
    h = fmix(h ^ a) ^ fmix(c + h);
    return h ? h : 1;
}

// ---- one frame
typedef struct { uint64_t h; uint32_t off, len, uses, slot; } Cont;   // a stored block
typedef struct { uint32_t slot, c; } Ref;
typedef struct { uint64_t key; uint32_t ref0, nref; } Drw;
typedef struct { uint64_t k; uint32_t n; } Ord;
typedef struct {
    uint8_t *arena; size_t an, acap;
    Cont *cont; uint32_t cn, ccap; uint32_t *cidx; uint32_t cicap;    // cidx: open addressing, index + 1 (0 empty)
    Ref *refs; uint32_t rn, rcap;
    Drw *drw; uint32_t dn, dcap; uint32_t *didx; uint32_t dicap;
    Ord *ord; uint32_t on, ocap;                                        // ordinals per base key (open addressing)
    int32_t top[18];      // per slot: the most shared block (index into cont; -1 none)
    int32_t top_all;      // over all slots
    GfxhostDhStats s;
} Frame;
static Frame g_f[2];
static int g_cur;
static GfxhostDhStats g_last;
static const Drw *g_last_prev;   // gfxhost__dh_prev: the match of the draw given last (in the previous frame)

static void *grow(void *p, uint32_t *cap, uint32_t need, size_t esz) {
    if (need <= *cap) return p;
    uint32_t c = *cap ? *cap : 256;
    while (c < need) c *= 2;
    void *q = realloc(p, (size_t)c * esz);
    if (!q) abort();
    *cap = c;
    return q;
}
static void idx_rebuild(uint32_t **tab, uint32_t *cap, uint32_t n, uint64_t (*keyof)(const Frame *, uint32_t), const Frame *f) {
    uint32_t c = *cap ? *cap : 1024;
    while (c < 2 * (n + 1)) c *= 2;
    if (c != *cap) { free(*tab); *tab = calloc(c, sizeof **tab); if (!*tab) abort(); *cap = c; }
    else memset(*tab, 0, (size_t)c * sizeof **tab);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t j = (uint32_t)keyof(f, i) & (c - 1);
        while ((*tab)[j]) j = (j + 1) & (c - 1);
        (*tab)[j] = i + 1;
    }
}
static uint64_t cont_key(const Frame *f, uint32_t i) { return f->cont[i].h; }
static uint64_t drw_key(const Frame *f, uint32_t i) { return f->drw[i].key; }
static int64_t idx_find(const uint32_t *tab, uint32_t cap, uint64_t k, uint64_t (*keyof)(const Frame *, uint32_t), const Frame *f) {
    if (!cap) return -1;
    for (uint32_t j = (uint32_t)k & (cap - 1);; j = (j + 1) & (cap - 1)) {
        if (!tab[j]) return -1;
        if (keyof(f, tab[j] - 1) == k) return tab[j] - 1;
    }
}
static void idx_put(uint32_t **tab, uint32_t *cap, uint32_t n_after, uint32_t i, uint64_t k, uint64_t (*keyof)(const Frame *, uint32_t), const Frame *f) {
    if (2 * n_after > *cap) { idx_rebuild(tab, cap, n_after, keyof, f); return; }   // (i is already in the dense array)
    uint32_t j = (uint32_t)k & (*cap - 1);
    while ((*tab)[j]) j = (j + 1) & (*cap - 1);
    (*tab)[j] = i + 1;
}
static uint32_t ord_next(Frame *f, uint64_t k) {   // this frame's count of draws with base key k so far, then + 1
    if (2 * (f->on + 1) > f->ocap) {
        uint32_t oc = f->ocap; Ord *old = f->ord;
        uint32_t c = oc ? oc * 2 : 1024;
        f->ord = calloc(c, sizeof *f->ord); if (!f->ord) abort();
        f->ocap = c;
        for (uint32_t i = 0; i < oc; i++) if (old[i].k) {
            uint32_t j = (uint32_t)old[i].k & (c - 1);
            while (f->ord[j].k) j = (j + 1) & (c - 1);
            f->ord[j] = old[i];
        }
        free(old);
    }
    uint32_t j = (uint32_t)k & (f->ocap - 1);
    while (f->ord[j].k && f->ord[j].k != k) j = (j + 1) & (f->ocap - 1);
    if (!f->ord[j].k) { f->ord[j].k = k; f->on++; }
    return f->ord[j].n++;
}
static void frame_clear(Frame *f) {
    f->an = 0; f->cn = 0; f->rn = 0; f->dn = 0; f->on = 0;
    if (f->cidx) memset(f->cidx, 0, (size_t)f->cicap * sizeof *f->cidx);
    if (f->didx) memset(f->didx, 0, (size_t)f->dicap * sizeof *f->didx);
    if (f->ord) memset(f->ord, 0, (size_t)f->ocap * sizeof *f->ord);
    for (int k = 0; k < 18; k++) f->top[k] = -1;
    f->top_all = -1;
    memset(&f->s, 0, sizeof f->s);
    f->s.jump = -1;
}
static uint64_t frame_mem(const Frame *f) {
    return f->acap + (uint64_t)f->ccap * sizeof(Cont) + (uint64_t)f->cicap * 4 + (uint64_t)f->rcap * sizeof(Ref) +
           (uint64_t)f->dcap * sizeof(Drw) + (uint64_t)f->dicap * 4 + (uint64_t)f->ocap * sizeof(Ord);
}
static uint32_t store(Frame *f, uint32_t slot, const void *data, uint32_t len) {   // the block's index in cont
    uint64_t h = hash_bytes(data, len) ^ ((uint64_t)len << 40);
    if (!h) h = 1;
    int64_t i = idx_find(f->cidx, f->cicap, h, cont_key, f);
    if (i >= 0 && f->cont[i].len == len) { f->cont[i].uses++; return (uint32_t)i; }
    if (f->an + len > f->acap) {
        size_t c = f->acap ? f->acap : 1u << 16;
        while (c < f->an + len) c *= 2;
        uint8_t *q = realloc(f->arena, c); if (!q) abort();
        f->arena = q; f->acap = c;
    }
    memcpy(f->arena + f->an, data, len);
    f->cont = grow(f->cont, &f->ccap, f->cn + 1, sizeof *f->cont);
    f->cont[f->cn] = (Cont){h, (uint32_t)f->an, len, 1, slot};
    f->an += len;
    f->cn++;
    idx_put(&f->cidx, &f->cicap, f->cn, f->cn - 1, h, cont_key, f);
    f->s.unique_blocks++;
    f->s.store_bytes += len;
    return f->cn - 1;
}

// ---- the per-program table (level 2)
typedef struct { uint64_t h; uint64_t draws, scene, matched, same; } VsRow;
static VsRow *g_vs; static uint32_t g_vscap, g_vsn;
static VsRow *vs_row(uint64_t h) {
    if (!h) h = 1;
    if (2 * (g_vsn + 1) > g_vscap) {
        uint32_t oc = g_vscap; VsRow *old = g_vs;
        uint32_t c = oc ? oc * 2 : 1024;
        g_vs = calloc(c, sizeof *g_vs); if (!g_vs) abort();
        g_vscap = c;
        for (uint32_t i = 0; i < oc; i++) if (old[i].h) {
            uint32_t j = (uint32_t)old[i].h & (c - 1);
            while (g_vs[j].h) j = (j + 1) & (c - 1);
            g_vs[j] = old[i];
        }
        free(old);
    }
    uint32_t j = (uint32_t)h & (g_vscap - 1);
    while (g_vs[j].h && g_vs[j].h != h) j = (j + 1) & (g_vscap - 1);
    if (!g_vs[j].h) { g_vs[j].h = h; g_vsn++; }
    return &g_vs[j];
}
static void vs_write(void) {
    if (!g_vs_path || !*g_vs_path) return;
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s.tmp", g_vs_path);
    FILE *o = fopen(tmp, "w");
    if (!o) return;
    fprintf(o, "rt_hash\tdraws\tscene\tmatched\tsame\n");
    for (uint32_t i = 0; i < g_vscap; i++) if (g_vs[i].h)
        fprintf(o, "%016llx\t%llu\t%llu\t%llu\t%llu\n", (unsigned long long)g_vs[i].h, (unsigned long long)g_vs[i].draws,
                (unsigned long long)g_vs[i].scene, (unsigned long long)g_vs[i].matched, (unsigned long long)g_vs[i].same);
    fclose(o);
    rename(tmp, g_vs_path);
}

// ---- the window's totals (the log line)
static struct { uint32_t frames, cuts; uint64_t draws, scene, matched, scene_matched, same, store, cpu_ns, mem_max; float jump_max; } g_win;
static struct { uint64_t frames, cuts, draws, matched, scene, scene_matched, cpu_ns; } g_run;

bool gfxhost__dh_enabled(void) {
    if (__builtin_expect(g_level < 0, 0)) gfxhost__dh_reset();
    return g_level > 0;
}
void gfxhost__dh_need(void) {
    g_need = true;
    if (g_level < 0) gfxhost__dh_reset();
    if (!g_level) g_level = 1;
}
int gfxhost__dh_level(void) { return gfxhost__dh_enabled() ? g_level : 0; }
void gfxhost__dh_reset(void) {
    read_settings();
    for (int i = 0; i < 2; i++) frame_clear(&g_f[i]);
    g_cur = 0;
    g_last_prev = NULL;
    memset(&g_last, 0, sizeof g_last);
    g_last.jump = -1;
    memset(&g_win, 0, sizeof g_win);
    memset(&g_run, 0, sizeof g_run);
    if (g_vs) memset(g_vs, 0, (size_t)g_vscap * sizeof *g_vs);
    g_vsn = 0;
}

int gfxhost__dh_draw(const GfxhostDhDraw *d, const GfxhostDhBlock *b, int nb) {
    if (!gfxhost__dh_enabled()) return GFXHOST_DH_NEW;
    uint64_t t0 = gfxhost__now_ns();
    Frame *f = &g_f[g_cur], *p = &g_f[!g_cur];
    uint64_t k = 0x6a09e667f3bcc908ull;
    if (g_keymask & GFXHOST_DH_KEY_ARGS) for (int i = 0; i < 6; i++) k = mix2(k, d->args[i] | (uint64_t)i << 32);
    if (g_keymask & GFXHOST_DH_KEY_INDEX) k = mix2(k, d->index);
    if (g_keymask & GFXHOST_DH_KEY_PROG) k = mix2(k, d->vs);
    if (g_keymask & GFXHOST_DH_KEY_VBUF) k = mix2(mix2(k, d->vbuf), d->vbuf_size);
    if (g_keymask & GFXHOST_DH_KEY_TARGET) k = mix2(k, d->target);
    k = mix2(k, ord_next(f, k ? k : 1));   // the ordinal among draws with this base key
    if (!k) k = 1;
    // this frame's entry (a key repeats only if the hash collides: the second is then not matched)
    f->drw = grow(f->drw, &f->dcap, f->dn + 1, sizeof *f->drw);
    f->refs = grow(f->refs, &f->rcap, f->rn + (uint32_t)nb, sizeof *f->refs);
    Drw *e = &f->drw[f->dn];
    e->key = k; e->ref0 = f->rn; e->nref = 0;
    for (int i = 0; i < nb; i++) {
        if (!b[i].data || !b[i].len) continue;
        f->refs[f->rn++] = (Ref){b[i].slot, store(f, b[i].slot, b[i].data, b[i].len)};
        e->nref++;
        f->s.blocks++;
    }
    f->dn++;
    idx_put(&f->didx, &f->dicap, f->dn, f->dn - 1, k, drw_key, f);
    f->s.draws++;
    if (d->scene) f->s.scene_draws++;
    int res = GFXHOST_DH_NEW;
    int64_t pi = idx_find(p->didx, p->dicap, k, drw_key, p);
    g_last_prev = pi >= 0 ? &p->drw[pi] : NULL;
    if (pi >= 0) {
        const Drw *q = &p->drw[pi];
        res = GFXHOST_DH_SAME;
        if (q->nref != e->nref) res = GFXHOST_DH_MOVED;
        else for (uint32_t i = 0; i < e->nref; i++) {
            const Ref *a = &f->refs[e->ref0 + i], *c = &p->refs[q->ref0 + i];
            if (a->slot != c->slot || f->cont[a->c].h != p->cont[c->c].h) { res = GFXHOST_DH_MOVED; break; }
        }
        f->s.matched++;
        if (d->scene) f->s.scene_matched++;
        if (res == GFXHOST_DH_SAME) f->s.same++;
    }
    if (g_level >= 2) {
        VsRow *r = vs_row(d->vs_hash);
        r->draws++; r->scene += d->scene; r->matched += res != GFXHOST_DH_NEW; r->same += res == GFXHOST_DH_SAME;
    }
    f->s.cpu_ns += gfxhost__now_ns() - t0;
    return res;
}

const void *gfxhost__dh_prev(uint32_t slot, uint32_t *len) {
    const Frame *p = &g_f[!g_cur];
    if (!g_last_prev) return NULL;
    for (uint32_t i = 0; i < g_last_prev->nref; i++) {
        const Ref *r = &p->refs[g_last_prev->ref0 + i];
        if (r->slot == slot) { if (len) *len = p->cont[r->c].len; return p->arena + p->cont[r->c].off; }
    }
    return NULL;
}
const void *gfxhost__dh_prev_shared(uint32_t slot, uint32_t len) {
    const Frame *p = &g_f[!g_cur];
    if (slot >= 18 || p->top[slot] < 0) return NULL;
    const Cont *c = &p->cont[p->top[slot]];
    return c->len == len ? p->arena + c->off : NULL;
}
// The draw last given, unmatched: its block in slot is shared (another draw of this frame binds the same bytes:
// the camera, a pass block) -> last frame's most shared block of that slot and length, if that one was shared too
// (bound to >= 8 draws). NULL: the draw's own block (an object's), kept as this frame's (camera-only motion).
const void *gfxhost__dh_prev_camera(uint32_t slot, uint32_t *len) {
    const Frame *f = &g_f[g_cur], *p = &g_f[!g_cur];
    if (!f->dn || slot >= 18 || p->top[slot] < 0) return NULL;
    const Drw *e = &f->drw[f->dn - 1];
    for (uint32_t i = 0; i < e->nref; i++) {
        const Ref *r = &f->refs[e->ref0 + i];
        if (r->slot != slot) continue;
        const Cont *c = &f->cont[r->c], *q = &p->cont[p->top[slot]];
        if (c->uses < 2 || q->len != c->len || q->uses < 8) return NULL;
        if (len) *len = q->len;
        return p->arena + q->off;
    }
    return NULL;
}
const GfxhostDhStats *gfxhost__dh_last(void) { return &g_last; }

static void find_tops(Frame *f) {
    uint32_t best[18] = {0}, ball = 0;
    for (uint32_t i = 0; i < f->cn; i++) {
        const Cont *c = &f->cont[i];
        if (c->slot < 18 && c->uses > best[c->slot]) best[c->slot] = c->uses, f->top[c->slot] = (int32_t)i;
        if (c->uses > ball) ball = c->uses, f->top_all = (int32_t)i;
    }
    if (ball < 8) f->top_all = -1;   // (shared means bound to several draws: the camera, a pass block)
}
static float rel_change(const uint8_t *a, const uint8_t *b, uint32_t len) {   // sum |a - b| / sum |b| over the finite floats
    double num = 0, den = 0;
    for (uint32_t i = 0; i + 4 <= len; i += 4) {
        float x, y; memcpy(&x, a + i, 4); memcpy(&y, b + i, 4);
        if (!isfinite(x) || !isfinite(y) || fabsf(x) > 1e30f || fabsf(y) > 1e30f) continue;
        num += fabs((double)x - y); den += fabs((double)y);
    }
    return den > 1e-9 ? (float)(num / den) : (num > 1e-9 ? 1e9f : 0.f);
}

void gfxhost__dh_frame_end(uint64_t frame) {
    if (!gfxhost__dh_enabled()) return;
    uint64_t t0 = gfxhost__now_ns();
    Frame *f = &g_f[g_cur], *p = &g_f[!g_cur];
    f->s.frame = frame;
    f->s.prev_draws = p->s.draws;
    find_tops(f);
    if (f->top_all >= 0) {   // the jump of the most shared block against last frame's block of that slot and length
        const Cont *c = &f->cont[f->top_all];
        int32_t q = c->slot < 18 ? p->top[c->slot] : -1;
        if (q >= 0 && p->cont[q].len == c->len)
            f->s.jump = p->cont[q].h == c->h ? 0.f : rel_change(f->arena + c->off, p->arena + p->cont[q].off, c->len);
    }
    // the unmatched share counts scene draws only (colour with a depth target: the velocity-pass candidates); a 2D
    // screen of draws from transient buffers (a 2D title screen: 58 draws, 4 scene, 30 new keys a frame) is no cut
    uint32_t n = f->s.scene_draws, m = f->s.scene_matched;
    bool cut = false;
    if (p->s.scene_draws >= 16 && n >= 16 && (double)(n - m) > g_cut * n) cut = true;
    if (f->s.jump > g_jump) cut = true;
    f->s.cut = cut;
    if (cut) gfxhost__fg_cut();
    f->s.mem_bytes = frame_mem(f) + frame_mem(p);
    f->s.cpu_ns += gfxhost__now_ns() - t0;
    g_last = f->s;
    // the log: a cut at once, the window's averages every g_logn frames
    g_win.frames++; g_win.cuts += cut; g_win.draws += f->s.draws; g_win.scene += f->s.scene_draws; g_win.matched += f->s.matched;
    g_win.scene_matched += f->s.scene_matched; g_win.same += f->s.same; g_win.store += f->s.store_bytes; g_win.cpu_ns += f->s.cpu_ns;
    if (f->s.mem_bytes > g_win.mem_max) g_win.mem_max = f->s.mem_bytes;
    if (f->s.jump > g_win.jump_max) g_win.jump_max = f->s.jump;
    g_run.frames++; g_run.cuts += cut; g_run.draws += f->s.draws; g_run.matched += f->s.matched; g_run.scene += f->s.scene_draws;
    g_run.scene_matched += f->s.scene_matched; g_run.cpu_ns += f->s.cpu_ns;
    if (cut && p->s.draws)
        LOG("[drawhist] cut at frame %llu: draws %u (scene %u), matched %u (scene %u), shared block jump %.3f\n", (unsigned long long)frame,
            f->s.draws, f->s.scene_draws, f->s.matched, f->s.scene_matched, f->s.jump);
    if (g_logn && g_win.frames >= g_logn) {
        double fr = g_win.frames;
        LOG("[drawhist] frames %u to %llu: draws/frame %.0f (scene %.0f), matched %.1f%% (scene %.1f%%), same content %.1f%%, cuts %u, "
            "jump max %.3f; blocks kept %.0f KB/frame, memory %.1f MB; cpu %.3f ms/frame | run: %llu frames, matched %.1f%% (scene %.1f%%), "
            "cuts %llu, cpu %.3f ms/frame\n",
            g_win.frames, (unsigned long long)frame, g_win.draws / fr, g_win.scene / fr, g_win.draws ? 100.0 * g_win.matched / g_win.draws : 0.0,
            g_win.scene ? 100.0 * g_win.scene_matched / g_win.scene : 0.0, g_win.draws ? 100.0 * g_win.same / g_win.draws : 0.0, g_win.cuts,
            g_win.jump_max, g_win.store / fr / 1024.0, g_win.mem_max / 1048576.0, g_win.cpu_ns / fr / 1e6, (unsigned long long)g_run.frames,
            g_run.draws ? 100.0 * g_run.matched / g_run.draws : 0.0, g_run.scene ? 100.0 * g_run.scene_matched / g_run.scene : 0.0,
            (unsigned long long)g_run.cuts, g_run.frames ? g_run.cpu_ns / (double)g_run.frames / 1e6 : 0.0);
        memset(&g_win, 0, sizeof g_win);
        if (g_level >= 2 && (g_run.frames / g_logn) % 10 == 0) vs_write();
    }
    g_cur = !g_cur;
    frame_clear(&g_f[g_cur]);   // (the frame before last: its blocks go)
    g_last_prev = NULL;
}
