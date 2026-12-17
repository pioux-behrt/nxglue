// The game render size kinds of the hook rows (nxglue_hookrows.h, CONTRACTS 16.1; ports-as-data S2): field_writer,
// scale_at_patch, level_table. gfx-host's Resolution pick and its generation come in through nxrt_game_size_bind (the
// binder, at install): core/rt does not link gfx-host. SPDX-License-Identifier: MIT
#include "kernel/internal.h"
#include "nxglue_hookrows.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static NxrtGameSizePick g_pick;
static NxrtGameSizeGen g_gen;
static const uint8_t *g_build;     // the running main's build id (8 bytes; NULL: `*` rows only)
static uint8_t g_build_copy[8];

// field_writer: one game size per port (every field_writer row writes the same scene size)
static struct {
    uint64_t obj;                                // patch form: the object the patch stores into (NULL: none yet)
    const NxrtHookRow *row;                      // ... and its row (live)
    uint32_t req_w, req_h, out_w, out_h;         // the last request and what was written (field units)
    uint32_t gen;                                // the pick's generation at the last pick
    uint64_t last_tick;
} g_fw;
// scale_at_patch: the fraction, once per boot (restart-class games: their sizes are built once)
static struct {
    _Atomic int32_t row;     // -2: not looked up; -1: none
    _Atomic int said;
    double f; float ff;      // set before said
} g_sp = {-2, 0, 1.0, 1.0f};
static _Atomic int32_t g_fw_patch_row = -2;

void nxrt_game_size_bind(NxrtGameSizePick pick, NxrtGameSizeGen gen) { g_pick = pick, g_gen = gen; }

static void pick(uint32_t rw, uint32_t rh, uint32_t *w, uint32_t *h) {
    *w = rw, *h = rh;
    if (!g_pick || !g_pick(rw, rh, w, h)) *w = rw, *h = rh;   // (unbound or no ladder: the request kept)
}
static uint32_t gen(void) { return g_gen ? g_gen() : 0; }

// the running build's first row of a kind (patch form for field_writer)
static int32_t first_row(uint32_t kind) {
    uint32_t n = 0;
    const NxrtHookRow *rows = nxrt_hookrows(&n);
    for (uint32_t i = 0; rows && i < n; i++)
        if (rows[i].kind == kind && (kind != NXRT_HOOKROW_FIELD_WRITER || rows[i].patch) && nxrt_hookrow_applies(&rows[i], g_build))
            return (int32_t)i;
    return -1;
}
static const NxrtHookRow *row_at(_Atomic int32_t *cache, uint32_t kind) {
    int32_t i = atomic_load_explicit(cache, memory_order_acquire);
    if (i == -2) atomic_store_explicit(cache, i = first_row(kind), memory_order_release);
    if (i < 0) return NULL;
    uint32_t n = 0;
    const NxrtHookRow *rows = nxrt_hookrows(&n);
    return rows && (uint32_t)i < n ? &rows[i] : NULL;
}

static uint64_t rd(uint64_t a, uint32_t t) {
    const void *s = nxrt_g2h(a);
    switch (t) {
    case NXRT_HOOKROW_T_U8:  { uint8_t x; memcpy(&x, s, 1); return x; }
    case NXRT_HOOKROW_T_U16: { uint16_t x; memcpy(&x, s, 2); return x; }
    case NXRT_HOOKROW_T_U32: { uint32_t x; memcpy(&x, s, 4); return x; }
    default: { uint64_t x; memcpy(&x, s, 8); return x; }
    }
}
static void wr(uint64_t a, uint32_t t, uint64_t v) {
    void *d = nxrt_g2h(a);
    switch (t) {
    case NXRT_HOOKROW_T_U8:  { uint8_t x = (uint8_t)v; memcpy(d, &x, 1); break; }
    case NXRT_HOOKROW_T_U16: { uint16_t x = (uint16_t)v; memcpy(d, &x, 2); break; }
    case NXRT_HOOKROW_T_U32: { uint32_t x = (uint32_t)v; __atomic_store_n((uint32_t *)d, x, __ATOMIC_RELAXED); break; }
    default: memcpy(d, &v, 8); break;
    }
}

// ---- field_writer
// the pick for a request in field units -> the size to write (field units, at least 1)
static void fw_pick(const NxrtHookRow *r, uint32_t rw, uint32_t rh, uint32_t *ow, uint32_t *oh) {
    uint32_t w, h, u = r->unit ? r->unit : 1;
    pick(rw * u, rh * u, &w, &h);
    *ow = (w + u / 2) / u, *oh = (h + u / 2) / u;
    if (!*ow) *ow = 1;
    if (!*oh) *oh = 1;
}
void nxrt_game_size_after(const NxrtHookRow *r, const uint64_t *regs, uint32_t nregs) {
    if (!r || r->kind != NXRT_HOOKROW_FIELD_WRITER || r->patch || !regs || r->from >= nregs) return;
    uint64_t p = regs[r->from];
    for (uint32_t k = 0; p && k < r->nchain; k++) p = rd(p + r->chain[k], NXRT_HOOKROW_T_U64);
    if (!p) return;
    uint32_t lim = 16384u / (r->unit ? r->unit : 1);
    uint32_t w = (uint32_t)rd(p + r->w_off, r->w_type), h = (uint32_t)rd(p + r->h_off, r->h_type);
    if (!w || !h || w > lim || h > lim) return;   // (not a size: left alone)
    // the body wrote nothing this call (a step that keeps the size): the fields still hold our output, the request stays
    if (g_fw.out_w && w == g_fw.out_w && h == g_fw.out_h) w = g_fw.req_w, h = g_fw.req_h;
    uint32_t ow, oh;
    fw_pick(r, w, h, &ow, &oh);
    if (ow != g_fw.out_w || oh != g_fw.out_h || w != g_fw.req_w || h != g_fw.req_h) {
        uint32_t u = r->unit ? r->unit : 1;
        LOG("[config] game size: %s %ux%u -> %ux%u\n", r->name, w * u, h * u, ow * u, oh * u);
    }
    g_fw.req_w = w, g_fw.req_h = h, g_fw.out_w = ow, g_fw.out_h = oh;
    wr(p + r->w_off, r->w_type, ow), wr(p + r->h_off, r->h_type, oh);
}
NXRT_GAMESIZE_EXPORT void nxrt_game_size_field(uint64_t obj, uint64_t *w, uint64_t *h) {
    const NxrtHookRow *r = row_at(&g_fw_patch_row, NXRT_HOOKROW_FIELD_WRITER);
    if (!r || !w || !h) return;   // (no row: the game's own request is stored)
    g_fw.gen = gen();
    uint32_t rw = (uint32_t)*w, rh = (uint32_t)*h, ow, oh;
    fw_pick(r, rw, rh, &ow, &oh);
    if (ow != g_fw.out_w || oh != g_fw.out_h || !g_fw.obj) {
        uint32_t u = r->unit ? r->unit : 1;
        LOG("[config] game size: %s: game %ux%u -> %ux%u\n", r->name, rw * u, rh * u, ow * u, oh * u);
    }
    g_fw.obj = obj, g_fw.row = r, g_fw.req_w = rw, g_fw.req_h = rh, g_fw.out_w = ow, g_fw.out_h = oh;
    *w = ow, *h = oh;
}
bool nxrt_game_size_live(void) {
    const NxrtHookRow *r = row_at(&g_fw_patch_row, NXRT_HOOKROW_FIELD_WRITER);
    return r && r->live;
}
void nxrt_game_size_tick(uint64_t frame) {
    const NxrtHookRow *r = g_fw.row;
    if (!r || !r->live || !g_fw.obj) return;
    if (frame >= g_fw.last_tick && frame < g_fw.last_tick + 30) return;   // (every 30 presented frames)
    g_fw.last_tick = frame;
    uint32_t g = gen();
    if (g == g_fw.gen) return;
    g_fw.gen = g;
    uint32_t ow, oh;
    fw_pick(r, g_fw.req_w, g_fw.req_h, &ow, &oh);
    if (ow == g_fw.out_w && oh == g_fw.out_h) return;
    uint32_t u = r->unit ? r->unit : 1;
    LOG("[config] game size: %s live: %ux%u -> %ux%u\n", r->name, g_fw.out_w * u, g_fw.out_h * u, ow * u, oh * u);
    g_fw.out_w = ow, g_fw.out_h = oh;
    wr(g_fw.obj + r->w_off, r->w_type, ow), wr(g_fw.obj + r->h_off, r->h_type, oh);
}

// ---- scale_at_patch
static const NxrtHookRow *sp_row(void) {
    const NxrtHookRow *r = row_at(&g_sp.row, NXRT_HOOKROW_SCALE_AT_PATCH);
    if (!r || atomic_load_explicit(&g_sp.said, memory_order_acquire)) return r;
    uint32_t w, h;
    pick(r->base_w, r->base_h, &w, &h);
    double f = (double)h / (double)r->base_h;
    float ff = (float)h / (float)r->base_h;
    if (f > 1.0) f = 1.0, ff = 1.0f;
    if (f < r->min_frac) f = r->min_frac, ff = (float)r->min_frac;
    g_sp.f = f, g_sp.ff = ff;
    if (!atomic_exchange_explicit(&g_sp.said, 1, memory_order_acq_rel)) {
        if (r->has_floor)
            LOG("[config] game size: %s: game %ux%u -> %ux%u (scale %.4f, floor %.4f)\n", r->name, r->base_w, r->base_h, w, h, f,
                (double)(ff < (float)r->floor_frac ? ff : (float)r->floor_frac));
        else LOG("[config] game size: %s: game %ux%u -> %ux%u (scale %.4f)\n", r->name, r->base_w, r->base_h, w, h, f);
    }
    return r;
}
NXRT_GAMESIZE_EXPORT uint32_t nxrt_game_size_scale(uint32_t v) {
    if (!sp_row()) return v;
    double f = g_sp.f;
    if (f >= 1.0 || (int32_t)v <= 0) return v;
    uint32_t s = (uint32_t)((double)v * f + 0.5);
    return s ? s : 1u;
}
NXRT_GAMESIZE_EXPORT uint32_t nxrt_game_size_cap_f32(uint32_t bits) {
    if (!sp_row()) return bits;
    float s, f = g_sp.ff;
    memcpy(&s, &bits, 4);
    float in = s;
    if (f < 1.0f && !(s <= f)) s = f;
    static float last = -1.0f;   // (one line per change)
    if (s != last) LOG("[config] game size: frame scale %.4f -> %.4f\n", (double)in, (double)s);
    last = s;
    memcpy(&bits, &s, 4);
    return bits;
}
NXRT_GAMESIZE_EXPORT uint32_t nxrt_game_size_floor_f32(void) {
    const NxrtHookRow *r = sp_row();
    float f = r ? g_sp.ff : 1.0f;
    if (r && r->has_floor && f > (float)r->floor_frac) f = (float)r->floor_frac;
    uint32_t bits;
    memcpy(&bits, &f, 4);
    return bits;
}

// ---- level_table
static int32_t lt_size(const NxrtHookRow *r, uint32_t level) { return r->size_a - r->size_b * (int32_t)level; }
uint32_t nxrt_game_size_table(const NxrtHookRow *r, uint64_t addr) {
    if (!r || r->kind != NXRT_HOOKROW_LEVEL_TABLE || !addr) return 0;
    int32_t t[NXRT_HOOKROW_LEVELS_MAX];
    memcpy(t, nxrt_g2h(addr), 4u * r->entries);
    for (uint32_t i = 0; i < r->entries; i++)
        if (t[i] != (r->holds_level ? r->was[i] : lt_size(r, i))) {
            LOG("[config] game size: %s: entry %u holds %d, expected %d: the game's own size kept\n", r->name, i, (int)t[i],
                (int)(r->holds_level ? r->was[i] : lt_size(r, i)));
            return 0;
        }
    uint32_t w, h;
    pick(r->base_w, r->base_h, &w, &h);
    int64_t v = r->axis_h ? h : w, base = r->axis_h ? r->base_h : r->base_w;
    // P: the first level at or below the pick
    int64_t top = v >= r->size_a ? 0 : (r->size_a - v + r->size_b - 1) / r->size_b;
    if (top > (int64_t)r->top_max) top = r->top_max;
    if (v >= base) {
        LOG("[config] game size: %s: game %ux%u -> %ux%u (level %d): table kept\n", r->name, r->base_w, r->base_h, w, h, (int)top);
        return 0;
    }
    char vals[NXRT_HOOKROW_LEVELS_MAX * 6 + 1] = "";
    size_t n = 0;
    for (uint32_t i = 0; i < r->entries; i++) {
        if (r->holds_level) {
            int64_t x = r->was[i] + top;
            t[i] = (int32_t)(x > (int64_t)r->top_max ? (int64_t)r->top_max : x);
            n += (size_t)snprintf(vals + n, sizeof vals - n, "%s%d", i ? " " : "", (int)t[i]);
        } else if (i >= r->write_lo && i <= r->write_hi && (int64_t)i < top) t[i] = lt_size(r, (uint32_t)top);
    }
    memcpy(nxrt_g2h(addr), t, 4u * r->entries);
    if (r->holds_level)
        LOG("[config] game size: %s: game %ux%u -> %ux%u (level %d: %d lines; levels %s)\n", r->name, r->base_w, r->base_h, w, h,
            (int)top, (int)lt_size(r, (uint32_t)top), vals);
    else
        LOG("[config] game size: %s: game %ux%u -> %ux%u (level %d: at most %d %s)\n", r->name, r->base_w, r->base_h, w, h,
            (int)top, (int)lt_size(r, (uint32_t)top), r->axis_h ? "lines" : "wide");
    return 1;
}
// the table's guest address (its module + offset or symbol, the words and the whole table inside the module)
static uint64_t lt_addr(const NxrtHookRow *r) {
    const char *mname = r->module ? r->module : "main";
    const NxrtModule *m = nxrt_module(mname);
    uint64_t a = 0;
    if (m) a = r->symbol ? nxrt_symbol(r->symbol) : m->base + r->offset;
    if (!m || !a || a < m->base || a + 4u * r->entries > m->base + m->bytes) {
        LOG("[config] game size: %s: the table is not in %s: the game's own size kept\n", r->name, mname);
        return 0;
    }
    for (uint32_t i = 0; i < r->nexpect; i++) {
        uint32_t x;
        memcpy(&x, nxrt_g2h(a + 4u * i), 4);
        if (x != r->expect[i]) {
            LOG("[config] game size: %s: word %u at %s+0x%llx is %08x, expected %08x: the game's own size kept\n", r->name, i,
                mname, (unsigned long long)(a - m->base), x, r->expect[i]);
            return 0;
        }
    }
    return a;
}

uint32_t nxrt_game_size_install(const uint8_t *build_id) {
    if (build_id) memcpy(g_build_copy, build_id, 8), g_build = g_build_copy;
    else g_build = NULL;
    memset(&g_fw, 0, sizeof g_fw);
    atomic_store(&g_fw_patch_row, -2);
    atomic_store(&g_sp.row, -2);
    atomic_store(&g_sp.said, 0);
    g_sp.f = 1.0, g_sp.ff = 1.0f;
    uint32_t n = 0, done = 0;
    const NxrtHookRow *rows = nxrt_hookrows(&n);
    for (uint32_t i = 0; rows && i < n; i++) {
        const NxrtHookRow *r = &rows[i];
        if (r->kind != NXRT_HOOKROW_LEVEL_TABLE || !nxrt_hookrow_applies(r, g_build)) continue;
        uint64_t a = lt_addr(r);
        if (a) done += nxrt_game_size_table(r, a);
    }
    return done;
}
