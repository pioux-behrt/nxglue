// The debug HUD's pure part: see hud_text.h.
// SPDX-License-Identifier: MIT
#include "hud_text.h"
#include "ui_font.h"
#include "bench_unlock.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>


// The HUD level (HUD_OFF / FPS / FRAMETIME / FULL; -1: NXGLUE_HUD not read yet): read by the present path (vulkan/hud.c, device.c),
// set there at the first present and by the menu's HUD row (menu.c). Here, not in vulkan/hud.c, so the core tests link it.
int gfxhost__hud_mode = -1;
int gfxhost__hud_size = -1;  // HUD_SMALL..LARGE; -1: NXGLUE_HUD_SIZE not read yet (vulkan/hud.c reads it; the menu's row sets it)

int gfxhost__hud_parse(const char *s) {
    if (!s || !*s || !strcmp(s, "off") || !strcmp(s, "0")) return HUD_OFF;
    if (!strcmp(s, "fps") || !strcmp(s, "1")) return HUD_FPS;
    if (!strcmp(s, "frametime") || !strcmp(s, "2")) return HUD_FRAMETIME;
    if (!strcmp(s, "full") || !strcmp(s, "3") || !strcmp(s, "on")) return HUD_FULL;
    return -1;
}

int gfxhost__hud_corner = -1;  // HUD_CORNER_*; -1: NXGLUE_HUD_CORNER not read yet (vulkan/hud.c reads it; the menu's row sets it)
int gfxhost__hud_corner_parse(const char *s) {
    if (!s || !*s || !strcmp(s, "top-left") || !strcmp(s, "0")) return HUD_CORNER_TL;
    if (!strcmp(s, "top-right") || !strcmp(s, "1")) return HUD_CORNER_TR;
    if (!strcmp(s, "bottom-left") || !strcmp(s, "2")) return HUD_CORNER_BL;
    if (!strcmp(s, "bottom-right") || !strcmp(s, "3")) return HUD_CORNER_BR;
    return -1;
}

int gfxhost__hud_size_parse(const char *s) {
    if (!s || !*s || !strcmp(s, "small") || !strcmp(s, "0")) return HUD_SMALL;
    if (!strcmp(s, "medium") || !strcmp(s, "1")) return HUD_MEDIUM;
    if (!strcmp(s, "large") || !strcmp(s, "2")) return HUD_LARGE;
    return -1;
}


static int cmp_d(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}
static double pct99(double *a, int n) {  // nearest rank: the value at ceil(0.99 n); sorts a
    if (n <= 0) return -1;
    qsort(a, (size_t)n, sizeof *a, cmp_d);
    int k = (int)ceil(0.99 * n) - 1;
    return a[k < 0 ? 0 : k >= n ? n - 1 : k];
}

void gfxhost__hud_frame(Hud *h, double now, int64_t game_ns, int64_t render_ns) {
    if (h->prev_present > 0) {
        double gap = (now - h->prev_present) * 1000.0;
        if (gap > h->gap_max_ms) h->gap_max_ms = gap;
        HudFrame *f = &h->f[h->nf++ % HUD_FRAMES];
        f->t = now, f->ms = gap;
        f->game_ms = game_ns >= 0 && h->prev_game_ns >= 0 && game_ns >= h->prev_game_ns ? (double)(game_ns - h->prev_game_ns) / 1e6 : -1;
        f->gpu_ms = -1;
        f->render_ms = render_ns >= 0 && h->prev_render_ns >= 0 && render_ns >= h->prev_render_ns ? (double)(render_ns - h->prev_render_ns) / 1e6 : -1;
    }
    h->prev_present = now;
    h->prev_game_ns = game_ns, h->prev_render_ns = render_ns;
}

void gfxhost__hud_frame_gpu(Hud *h, double gpu_ms) {
    if (h->nf) h->f[(h->nf - 1) % HUD_FRAMES].gpu_ms = gpu_ms;
}

void gfxhost__hud_reading(Hud *h, HudSample s) {
    s.max_gap_ms = h->gap_max_ms;
    h->gap_max_ms = 0;
    if (h->n == HUD_KEEP) {
        memmove(h->s, h->s + 1, (HUD_KEEP - 1) * sizeof h->s[0]);
        h->n--;
    }
    h->s[h->n++] = s;
}

static HudStat stat_of(const Hud *h, double t0, int which) {  // which: 0 frame, 1 game, 2 render; over the frames after t0
    double v[HUD_FRAMES];
    int n = 0;
    double sum = 0, mx = -1;
    uint64_t cnt = h->nf < HUD_FRAMES ? h->nf : HUD_FRAMES;
    for (uint64_t i = 0; i < cnt; i++) {
        const HudFrame *f = &h->f[(h->nf - 1 - i) % HUD_FRAMES];
        if (f->t <= t0) break;
        double x = which == 0 ? f->ms : which == 1 ? f->game_ms : f->render_ms;
        if (x < 0) continue;
        v[n++] = x, sum += x;
        if (x > mx) mx = x;
    }
    HudStat s = {-1, -1, -1};
    if (n) s.avg = sum / n, s.max = mx, s.p99 = pct99(v, n);
    return s;
}

HudView gfxhost__hud_view(const Hud *h) {
    HudView v = {0};
    v.gpu_ms = v.wait_ms = v.p99_ms = v.fps_low = -1;
    v.game = v.render = (HudStat){-1, -1, -1};
    if (h->n < 2) return v;
    const HudSample *a = &h->s[0], *b = &h->s[h->n - 1];
    double dt = b->t - a->t;
    uint64_t df = b->frames - a->frames;
    if (dt <= 0) return v;
    v.ok = true;
    v.span_s = dt;
    v.fps = df / dt;
    v.avg_ms = df ? dt * 1000.0 / (double)df : 0;
    for (int i = 1; i < h->n; i++) if (h->s[i].max_gap_ms > v.max_ms) v.max_ms = h->s[i].max_gap_ms;
    HudStat fs = stat_of(h, a->t, 0);
    if (fs.p99 > 0) v.p99_ms = fs.p99, v.fps_low = 1000.0 / fs.p99;
    v.game = stat_of(h, a->t, 1), v.render = stat_of(h, a->t, 2);
    if (df) {
        double f = (double)df;
        if (a->gpu_ns >= 0 && b->gpu_ns >= a->gpu_ns) v.gpu_ms = (double)(b->gpu_ns - a->gpu_ns) / 1e6 / f;
        if (a->wait_ns >= 0 && b->wait_ns >= a->wait_ns) v.wait_ms = (double)(b->wait_ns - a->wait_ns) / 1e6 / f;
        v.draws_f = (double)(b->c.draws - a->c.draws) / f;
        v.passes_f = (double)(b->c.passes - a->c.passes) / f;
        v.flushes_f = (double)(b->c.flushes - a->c.flushes) / f;
    }
    v.upload_mbs = (double)(b->c.upload_bytes - a->c.upload_bytes) / 1048576.0 / dt;
    v.fbcopy_s = (double)(b->c.fbcopy - a->c.fbcopy) / dt;
    v.compile_s = (double)(b->c.compiles - a->c.compiles) / dt;
    v.tex_created_s = (double)(b->tex_created - a->tex_created) / dt;
    v.tex_reused_s = (double)(b->tex_reused - a->tex_reused) / dt;
    v.rss_mb = b->rss_mb, v.heap_mb = b->heap_mb, v.tex_live = b->tex_live;
    v.pipes = (double)b->c.pipes;
    v.pipe_hit_pct = b->c.pipes ? 100.0 * (double)b->c.pipe_hits / (double)b->c.pipes : -1;
    // bound: the GPU's busy time against the frame time; else the busiest of the two CPU threads (the tag is blank when
    // neither is near the frame time: the frame rate is capped by vsync or pacing)
    double cpu = v.game.avg > v.render.avg ? v.game.avg : v.render.avg;
    if (v.gpu_ms >= 0 && v.gpu_ms >= 0.85 * v.avg_ms) v.bound = HUD_BOUND_GPU;
    else if (v.gpu_ms < 0 && v.wait_ms >= 0 && v.wait_ms >= 0.5 * v.avg_ms) v.bound = HUD_BOUND_GPU;
    else if (cpu >= 0.85 * v.avg_ms) v.bound = HUD_BOUND_CPU;
    return v;
}

// ---- the lines
// A value field: 7 characters, right-aligned, `dec` decimals; 7 spaces for a blank (< 0 or not finite); "    ***" for one that does not fit
static char *fld(char *d, double x, int dec) {
    char t[64];
    if (!(x >= 0) || x > 1e12) memset(d, ' ', 7);
    else {
        snprintf(t, sizeof t, "%.*f", dec, x);
        if (strlen(t) > 7) memcpy(d, "    ***", 7);
        else memset(d, ' ', 7 - strlen(t)), memcpy(d + 7 - strlen(t), t, strlen(t));
    }
    return d + 7;
}
#define HUD_LABEL_W 13  // the longest label with its bound suffix: "render ms (B)"; fixed, so the box never changes width
static int row3(char *dst, const char *label, HudStat s, int dec, bool bound) {  // label (13, " (B)" when this row is the limiter) + avg, p99, max
    char lb[24];
    snprintf(lb, sizeof lb, bound ? "%s (B)" : "%s", label);
    char *p = dst + snprintf(dst, HUD_LABEL_W + 1, "%-*s", HUD_LABEL_W, lb);
    p = fld(p, s.avg, dec), p = fld(p, s.p99, dec), p = fld(p, s.max, dec);
    *p = 0;
    return (int)(p - dst);
}
static char *cell(char *d, const char *label, double x, int dec, bool last) {  // label 11, value 7, gap 2 (not after the last)
    d += snprintf(d, 12, "%-11s", label);
    d = fld(d, x, dec);
    if (!last) *d++ = ' ', *d++ = ' ';
    *d = 0;
    return d;
}
static void kv(char *dst, const char *l1, double v1, int d1, const char *l2, double v2, int d2, const char *l3, double v3, int d3) {
    char *p = cell(dst, l1, v1, d1, false);
    p = cell(p, l2, v2, d2, !l3);
    if (l3) cell(p, l3, v3, d3, true);
}

int gfxhost__hud_lines(const HudView *v, const HudInfo *info, int level, char L[HUD_LINES][HUD_LINE_MAX]) {
    int n = 0;
    if (level <= HUD_FPS) {
        if (!v->ok) snprintf(L[n++], HUD_LINE_MAX, "-- fps");
        else snprintf(L[n++], HUD_LINE_MAX, gfxhost__bench_unlock() ? "%.1f fps BENCH UNLOCK" : "%.1f fps", v->fps);
        return n;
    }
    if (!v->ok) { snprintf(L[n++], HUD_LINE_MAX, "-- fps"); return n; }
    snprintf(L[n++], HUD_LINE_MAX, "%-*s%7s%7s%7s", HUD_LABEL_W, gfxhost__bench_unlock() ? "BENCH UNLOCK" : "", "avg", "p99", "max");
    row3(L[n++], "fps (1%lo)", (HudStat){v->fps, v->fps_low, -1}, 1, false);
    row3(L[n++], "frame ms", (HudStat){v->avg_ms, v->p99_ms, v->max_ms}, 1, false);
    // the limiter row carries " (B)" in its label: GPU ms for GPU-bound; for CPU-bound the busier of game ms / render ms
    bool cpu_b = v->bound == HUD_BOUND_CPU, game_b = cpu_b && v->game.avg >= v->render.avg;
    row3(L[n++], "game ms", v->game, 1, game_b);
    row3(L[n++], "render ms", v->render, 1, cpu_b && !game_b);
    row3(L[n++], "GPU ms", (HudStat){v->gpu_ms, -1, -1}, 1, v->bound == HUD_BOUND_GPU);
    if (level < HUD_FULL) return n;
    kv(L[n++], "draws/f", v->draws_f, 0, "passes/f", v->passes_f, 0, "flushes/f", v->flushes_f, 0);
    kv(L[n++], "upload MB/s", v->upload_mbs, 1, "fbcopy/s", v->fbcopy_s, 0, "compiles/s", v->compile_s, 0);
    kv(L[n++], "tex live", (double)v->tex_live, 0, "tex new/s", v->tex_created_s, 0, "reused/s", v->tex_reused_s, 0);
    kv(L[n++], "pipelines", v->pipes, 0, "cache hits", v->pipe_hit_pct >= 0 ? v->pipes * v->pipe_hit_pct / 100 : -1, 0,
       "hit %", v->pipe_hit_pct, 0);
    if (info) {
        kv(L[n++], "RAM MB", v->rss_mb, 0, "GPU heap MB", v->heap_mb, 0, "CPU GHz", info->cpu_ghz, 1);
        kv(L[n++], "GPU MHz", info->gpu_mhz, 0, "temp C", info->temp_c, 0, NULL, 0, 0);
        int k2 = snprintf(L[n], HUD_LINE_MAX, "res ");
        if (info->render_w > 0) k2 += snprintf(L[n] + k2, HUD_LINE_MAX - (size_t)k2, "%dx%d -> %dx%d", info->render_w, info->render_h, info->out_w, info->out_h);
        else k2 += snprintf(L[n] + k2, HUD_LINE_MAX - (size_t)k2, "-");
        if (info->drs >= 0) k2 += snprintf(L[n] + k2, HUD_LINE_MAX - (size_t)k2, "  DRS %s", info->drs ? "on" : "off");
        if (info->scaler >= 0) snprintf(L[n] + k2, HUD_LINE_MAX - (size_t)k2, "  scaler %s", info->scaler ? "on" : "off");
        n++;
        if (info->driver[0]) snprintf(L[n++], HUD_LINE_MAX - 1, "%s", info->driver);
    } else {
        kv(L[n++], "RAM MB", v->rss_mb, 0, "GPU heap MB", v->heap_mb, 0, NULL, 0, 0);
    }
    return n;
}

int gfxhost__hud_scale(uint32_t height) {
    int s = (int)(height / 360);
    return s < 1 ? 1 : s;
}
// The overlay's font ladder: each rung is a pixel font drawn at whole pixel multiples. `cap` is the rung's
// capital height in pixels at its scale. The base rung for an output `height` is the one whose cap is nearest height / 150
// (ties to the smaller): up to 720p Tiny5 1x, 1080p m5x7 1x, 1440p Pixel Operator 16 1x, 4K m5x7 2x. The thresholds sit
// between the rungs (900, 1200 and 1725 pixels high; the 5th rung, PO16 2x, cap 18, is never a base: 2700 pixels would be its
// own). The overlay size steps up the ladder (medium +1, large +2): at 4K medium is PO16 2x (toasts stay one rung
// above the HUD) and large PO16 3x; beyond the top rung PO16 goes up one integer scale a step.
static const struct { int face, k, cap; } hud_ladder[HUD_LADDER_N] = {
    {UI_FACE_OVERLAY, 1, 5}, {UI_FACE_OVL_M5X7, 1, 7}, {UI_FACE_OVL_PO16, 1, 9}, {UI_FACE_OVL_M5X7, 2, 14}, {UI_FACE_OVL_PO16, 2, 18}};
int gfxhost__hud_rung_base(uint32_t height) {
    int best = 0;
    long bd = -1;
    for (int i = 0; i < HUD_LADDER_N; i++) {
        long d = (long)hud_ladder[i].cap * 150 - (long)height;
        if (d < 0) d = -d;
        if (bd < 0 || d < bd) bd = d, best = i;   // (strictly nearer only: a tie keeps the smaller rung)
    }
    return best;
}
HudRung gfxhost__hud_rung_at(int step) {
    HudRung r;
    if (step < 0) step = 0;
    if (step < HUD_LADDER_N) {
        r.face = hud_ladder[step].face, r.s2 = 2 * hud_ladder[step].k;
    } else {   // (beyond the top: its font at the next integer scales)
        r.face = hud_ladder[HUD_LADDER_N - 1].face, r.s2 = 2 * (hud_ladder[HUD_LADDER_N - 1].k + step - (HUD_LADDER_N - 1));
    }
    return r;
}
HudRung gfxhost__hud_rung(uint32_t height, int size) {
    return gfxhost__hud_rung_at(gfxhost__hud_rung_base(height) + (size == HUD_LARGE ? 2 : size == HUD_MEDIUM ? 1 : 0));
}

// ---- the frame-time graph (hud_text.h)
bool gfxhost__hud_graph_place(int ncols, int face, int s2, HudGraphPlace *g) {
    if (s2 < 2) s2 = 2;
    int cols = ncols - 1 - HUD_GRAPH_COL;  // (the last column is the box's blank margin)
    if (cols < 8) return false;
    g->bar_w = (s2 + 1) / 2;
    int cw = gfxhost__ui_cw(face, s2), rh = gfxhost__ui_rh(face, s2);   // (the overlay face's cell and row)
    g->x = HUD_GRAPH_COL * cw;
    g->n = cols * cw / g->bar_w;
    if (g->n > HUD_GRAPH_MAX) g->n = HUD_GRAPH_MAX;
    g->w = g->n * g->bar_w;
    g->y = rh, g->h = 6 * rh - HUD_GRAPH_PAD * g->bar_w;   // (rows 1..6, less the padding: a pad is `bar_w` = one whole text pixel)
    return true;
}

int gfxhost__hud_graph_y(double ms, int h, double top) {
    if (!(ms > 0)) return h;
    if (ms >= top) return 0;
    return h - (int)lround(ms / top * h);
}

uint8_t gfxhost__hud_graph_byte(double ms, double avg_ms, double top) {
    if (!(ms >= 0)) return 0;
    int l = (int)lround(ms / top * 127.0);
    l = l < 1 ? 1 : l > 127 ? 127 : l;
    return (uint8_t)(l | (avg_ms > 0 && ms > HUD_GRAPH_SPIKE * avg_ms ? 0x80 : 0));
}

int gfxhost__hud_graph_bytes(const Hud *h, int n, double avg_ms, double top, uint8_t *out[HUD_S_N]) {
    if (n > HUD_GRAPH_MAX) n = HUD_GRAPH_MAX;
    uint64_t have = h->nf < HUD_FRAMES ? h->nf : HUD_FRAMES;
    int k = (uint64_t)n < have ? n : (int)have;
    for (int i = 0; i < k; i++) {  // i = 0 the oldest of the k
        const HudFrame *f = &h->f[(h->nf - (uint64_t)k + (uint64_t)i) % HUD_FRAMES];
        out[HUD_S_FRAME][i] = gfxhost__hud_graph_byte(f->ms, avg_ms, top);
        out[HUD_S_GAME][i] = gfxhost__hud_graph_byte(f->game_ms, 0, top);
        out[HUD_S_RENDER][i] = gfxhost__hud_graph_byte(f->render_ms, 0, top);
        out[HUD_S_GPU][i] = gfxhost__hud_graph_byte(f->gpu_ms, 0, top);
    }
    return k;
}

double gfxhost__hud_graph_step(double p99) {
    static const double st[] = {20, 25, 33.3, 50, 100, 200};
    for (int i = 0; i < 5; i++)
        if (p99 <= st[i] + 1e-9) return st[i];
    return st[5];
}

double gfxhost__hud_graph_p99(const Hud *h, int n) {
    double a[HUD_GRAPH_MAX];
    if (n > HUD_GRAPH_MAX) n = HUD_GRAPH_MAX;
    uint64_t have = h->nf < HUD_FRAMES ? h->nf : HUD_FRAMES;
    int k = (uint64_t)n < have ? n : (int)have;
    if (k <= 0) return -1;
    for (int i = 0; i < k; i++) a[i] = h->f[(h->nf - 1 - (uint64_t)i) % HUD_FRAMES].ms;
    return pct99(a, k);
}

int gfxhost__hud_graph_secs(const Hud *h, int k, uint8_t *out, int max) {
    int c = 0;
    for (int i = 1; i < k && c < max; i++) {
        const HudFrame *a = &h->f[(h->nf - (uint64_t)k + (uint64_t)i - 1) % HUD_FRAMES], *b = &h->f[(h->nf - (uint64_t)k + (uint64_t)i) % HUD_FRAMES];
        if (floor(b->t) > floor(a->t)) out[c++] = (uint8_t)i;
    }
    return c;
}

// ---- overlay v3 (hud_text.h). The geometry follows art/ui-style/scripts/overlay_v3.py line by line (names kept: t, cw, p, r,
// m, gy, G, xs, ovh, gapx, cut_need); t_core_hud checks the sizes table and the fit check against it.
double gfxhost__hud_budget_ms(double avg_ms) {
    static const double b[3] = {1000.0 / 60, 1000.0 / 30, 1000.0 / 20};
    int i = 0;
    while (i < 2 && avg_ms > 1.25 * b[i]) i++;
    return b[i];
}

void gfxhost__hud_ov_mem(double used, double total, char *out, int cap) {
    if (!(used >= 0)) { snprintf(out, (size_t)cap, "-"); return; }
    int k = snprintf(out, (size_t)cap, "%.0fM", used);
    if (total > 0 && k > 0 && k < cap) {
        if (total >= 1024) snprintf(out + k, (size_t)(cap - k), "/%.0fG", total / 1024.0);
        else snprintf(out + k, (size_t)(cap - k), "/%.0fM", total);
    }
}

static bool versionish(const char *w, int n) {   // "26.0.3", "v1.r38p1", "1.3.250": a digit in the first two letters and a dot
    bool dig = false, dot = false;
    for (int i = 0; i < n; i++) {
        if (w[i] >= '0' && w[i] <= '9' && i < 2) dig = true;
        if (w[i] == '.') dot = true;
    }
    return dig && dot;
}
void gfxhost__hud_ov_driver(const char *name, const char *info, const char *device, char *out, int cap) {
    (void)name, (void)info;   // (the version lives there; the device carries the driver's own short name where it has one)
    char src[96];
    const char *d = device ? device : "";
    const char *lp = strrchr(d, '('), *rp = lp ? strchr(lp, ')') : NULL;
    if (lp && rp && rp - lp > 4 && strncmp(lp, "(TM)", 4) && strncmp(lp, "(R)", 3))
        snprintf(src, sizeof src, "%.*s", (int)(rp - lp - 1), lp + 1);   // "AMD Radeon Graphics (RADV RENOIR)" -> "RADV RENOIR"
    else snprintf(src, sizeof src, "%s", d);
    int o = 0;
    if (cap > 0) out[0] = 0;
    for (const char *p = src; *p && cap > 0;) {
        while (*p == ' ') p++;
        const char *w = p;
        while (*p && *p != ' ') p++;
        int n = (int)(p - w);
        if (!n) break;
        if ((n == 4 && !strncmp(w, "(TM)", 4)) || (n == 3 && !strncmp(w, "(R)", 3)) || (n == 4 && !strncmp(w, "Mesa", 4)) || versionish(w, n)) continue;
        if (o + (o ? 1 : 0) + n >= cap) break;
        o += snprintf(out + o, (size_t)(cap - o), "%s%.*s", o ? " " : "", n, w);
    }
}

static int rnd_(double x) { return (int)floor(x + 0.5); }
typedef struct { const char *s; uint8_t col; } OvSeg;
typedef struct { int left; OvSeg seg[3]; int nseg; } OvCutIn;
typedef struct {
    HudOvList *L;
    int face, s2, t, cw, p, r, m;
    int pad, th, gap;
    int panel;                      // the panel the texts go to (its index in L->it), -1 none
    struct { int x, y, w, panel, it; } rec[64];
    int nrec;
} Ov;
static int tw_(const Ov *o, const char *s) { return gfxhost__ui_text_w(o->face, o->s2, s); }
static int cutw(const Ov *o, const OvCutIn *c) {
    int w = 0;
    for (int i = 0; i < c->nseg; i++) w += tw_(o, c->seg[i].s);
    return w + 2 * o->pad + 2 * o->t;
}
static int cut_need(const Ov *o, const OvCutIn *c, int n) {
    int s = 0;
    for (int i = 0; i < n; i++) s += cutw(o, &c[i]);
    return s + o->gap * (n > 1 ? n - 1 : 0) + 2 * (o->r + o->cw);
}
static void issue(Ov *o, const char *fmt, const char *a, const char *b) {
    if (!o->L->issues++) snprintf(o->L->issue, sizeof o->L->issue, fmt, a ? a : "", b ? b : "");
}
static HudOvItem *item(Ov *o, int kind, int col, int x, int y, int w, int h) {
    HudOvList *L = o->L;
    if (L->n >= HUD_OV_ITEMS) { issue(o, "too many items", NULL, NULL); return NULL; }
    HudOvItem *it = &L->it[L->n++];
    memset(it, 0, sizeof *it);
    it->kind = (uint8_t)kind, it->col = (uint8_t)col, it->x = (int16_t)x, it->y = (int16_t)y, it->w = (int16_t)w, it->h = (int16_t)h;
    return it;
}
static void put(Ov *o, int x, int y, const char *s, int col) {   // text, its left at x, its row's top at y
    if (!s || !*s) return;
    int w = tw_(o, s);
    HudOvItem *it = item(o, HUD_OV_TEXT_I, col, x, y, w, o->p);
    if (!it) return;
    snprintf(it->s, sizeof it->s, "%s", s);
    if (o->nrec < 64) o->rec[o->nrec].x = x, o->rec[o->nrec].y = y, o->rec[o->nrec].w = w, o->rec[o->nrec].panel = o->panel, o->rec[o->nrec].it = (int)(it - o->L->it), o->nrec++;
}
static void putr(Ov *o, int xr, int y, const char *s, int col) { put(o, xr - tw_(o, s), y, s, col); }
// The fit check for the texts since the last call (the mock's check()): inside the panel's frame (x0 + t .. x1 - t), no
// two touching on one row
static void check(Ov *o, const char *name) {
    for (int i = 0; i < o->nrec; i++) {
        const HudOvItem *P = &o->L->it[o->rec[i].panel];
        int x0 = P->x + o->m, x1 = P->x + P->w - o->m;   // (the plate is the frame grown by m)
        if (o->rec[i].x < x0 + o->t || o->rec[i].x + o->rec[i].w > x1 - o->t) {
            char d[96];
            snprintf(d, sizeof d, "%s: x %d..%d, frame %d..%d", o->L->it[o->rec[i].it].s, o->rec[i].x, o->rec[i].x + o->rec[i].w, x0, x1);
            issue(o, "%s: a text leaves the frame (%s)", name, d);
        }
        for (int j = 0; j < i; j++)
            if (o->rec[j].y == o->rec[i].y && o->rec[j].x < o->rec[i].x + o->rec[i].w && o->rec[i].x < o->rec[j].x + o->rec[j].w)
                issue(o, "%s: two texts overlap (%s)", name, o->L->it[o->rec[i].it].s);
    }
    o->nrec = 0;
}
// A panel: the plate (the frame grown by m, radius r + m), the ring (t thick, radius r) with its cut-ins at top and bottom
static void panel(Ov *o, int x0, int y0, int x1, int y1, int col, const OvCutIn *top, int ntop, const OvCutIn *bot, int nbot) {
    HudOvItem *pl = item(o, HUD_OV_PLATE, col, x0 - o->m, y0 - o->m, x1 - x0 + 2 * o->m, y1 - y0 + 2 * o->m);
    if (!pl) return;
    pl->a = (int16_t)(o->r + o->m);
    o->panel = (int)(pl - o->L->it);
    HudOvItem *rg = item(o, HUD_OV_RING, col, x0, y0, x1 - x0, y1 - y0);
    if (!rg) return;
    rg->a = (int16_t)o->r, rg->b = (int16_t)o->t;
    int c0 = o->L->ncut;
    for (int pass = 0; pass < 2; pass++) {
        const OvCutIn *items = pass ? bot : top;
        int n = pass ? nbot : ntop, yb = pass ? y1 - o->t : y0;
        int cl = x0 + o->r + o->cw, cr = x1 - o->r - o->cw;
        for (int i = 0; i < n; i++) {
            int w = cutw(o, &items[i]), xa;
            if (items[i].left) xa = cl, cl += w + o->gap;
            else xa = cr - w, cr -= w + o->gap;
            if (o->L->ncut < 16) o->L->cut[o->L->ncut++] = (HudOvCut){(int16_t)(xa - x0), (int16_t)(xa - x0 + w), (int16_t)!pass};
            int ya = rnd_(yb + o->t / 2.0 - o->th / 2.0);
            item(o, HUD_OV_TICK, col, xa, ya, o->t, o->th), item(o, HUD_OV_TICK, col, xa + w - o->t, ya, o->t, o->th);
            int xx = xa + o->t + o->pad, yy = rnd_(yb + o->t / 2.0 - o->p / 2.0);
            for (int s = 0; s < items[i].nseg; s++) {
                put(o, xx, yy, items[i].seg[s].s, items[i].seg[s].col);
                xx += tw_(o, items[i].seg[s].s);
            }
        }
    }
    rg->c = (int16_t)(c0 | (o->L->ncut - c0) << 8);   // (its cuts: cut[c & 255] .. + (c >> 8))
    o->nrec = 0;   // (the cut-in texts sit on the border: checked by cut_need, not by check())
}
static void meter(Ov *o, int x, int y, double frac, int pitch, int col) {
    HudOvItem *it = item(o, HUD_OV_METER, col, x, y, 10 * pitch - o->t, o->p);
    if (!it) return;
    int k = frac > 0 ? rnd_(frac * 10) : 0;
    if (frac > 0 && k < 1) k = 1;
    if (k > 10) k = 10;
    it->a = (int16_t)pitch, it->b = (int16_t)k;
}
static int box_h(const Ov *o, double rows, int gy) { return o->t + (int)ceil(rows * o->p) + 2 * (o->p / 2 + gy); }

static const char *const W_VAL = "999.9", *const W_PCT = "100%", *const W_RSS = "4096M/16G", *const W_TEX = "tex 99999",
                         *const W_UP = "up 99.9M/s", *const W_TEMP = "100 C", *const W_RES = "2160p", *const W_DRV = "Turnip Adreno 750";
static const char *const FT_L[4] = {"frame ms", "game ms", "render ms", "GPU ms"};

static void fmt1(char *d, int cap, double x) { if (x >= 0 && x < 1e5) snprintf(d, (size_t)cap, "%.1f", x); else snprintf(d, (size_t)cap, "-"); }

int gfxhost__hud_ov_layout(int mode, int face, int s2, const HudOvIn *in, HudOvList *L) {
    memset(L, 0, sizeof *L);
    Ov O = {.L = L, .face = face, .s2 = s2, .panel = -1}, *o = &O;
    int k = gfxhost__ui_pixel(face) ? gfxhost__ui_s2(face, s2) / 2 : (s2 + 1) / 2;
    if (k < 1) k = 1;
    o->t = k, o->cw = gfxhost__ui_cw(face, s2) + k, o->p = gfxhost__ui_rh(face, s2);
    int t = o->t, cw = o->cw, p = o->p;
    o->r = 4 * t, o->m = (p + 1) / 2 + t;
    o->pad = rnd_(cw * 0.5) + t, o->th = rnd_(p * 0.78), o->gap = rnd_(cw * 1.5);
    L->t = t, L->cw = cw, L->p = p;
    int m = o->m, g = t, ovh = 2 * (t + cw), x = m, y0 = m;
    // the strings
    const HudView *v = in ? in->v : NULL;
    char res[16], fps[16], low[16], cells[4][3][16], span[16], drv[40], temp[16], ghz[16], mhz[16], cpu[8], gpu[8], rss[24], vram[24], tex[16], up[16], budl[3][8];
    snprintf(res, sizeof res, "%dp", in ? in->out_h : 2160);
    double budget = in && in->budget_ms > 0 ? in->budget_ms : 1000.0 / 60;
    if (in) {
        fmt1(fps, sizeof fps, v && v->ok ? v->fps : -1), fmt1(low, sizeof low, v && v->ok ? v->fps_low : -1);
        HudStat st[4] = {{-1, -1, -1}, {-1, -1, -1}, {-1, -1, -1}, {-1, -1, -1}};
        if (v && v->ok) st[0] = (HudStat){v->avg_ms, v->p99_ms, v->max_ms}, st[1] = v->game, st[2] = v->render, st[3] = (HudStat){v->gpu_ms, -1, -1};
        for (int i = 0; i < 4; i++) {
            fmt1(cells[i][0], 16, st[i].avg), fmt1(cells[i][1], 16, st[i].p99), fmt1(cells[i][2], 16, st[i].max);
            if (i == 3) cells[i][1][0] = cells[i][2][0] = 0;   // (GPU ms: an average only)
        }
        if (in->span_s > 0) snprintf(span, sizeof span, "%.1f s", in->span_s); else snprintf(span, sizeof span, "- s");
        snprintf(drv, sizeof drv, "%s", in->driver ? in->driver : "");
        if (in->temp_c > 0) snprintf(temp, sizeof temp, "%.0f C", in->temp_c); else snprintf(temp, sizeof temp, "- C");
        if (in->cpu_ghz > 0) snprintf(ghz, sizeof ghz, "%.1f", in->cpu_ghz); else snprintf(ghz, sizeof ghz, "-");
        if (in->gpu_mhz > 0) snprintf(mhz, sizeof mhz, "%.0f", in->gpu_mhz); else snprintf(mhz, sizeof mhz, "-");
        if (in->cpu_pct >= 0) snprintf(cpu, sizeof cpu, "%.0f%%", in->cpu_pct > 100 ? 100 : in->cpu_pct); else snprintf(cpu, sizeof cpu, "-");
        if (in->gpu_pct >= 0) snprintf(gpu, sizeof gpu, "%.0f%%", in->gpu_pct > 100 ? 100 : in->gpu_pct); else snprintf(gpu, sizeof gpu, "-");
        gfxhost__hud_ov_mem(in->rss_mb, in->ram_mb, rss, sizeof rss), gfxhost__hud_ov_mem(v ? v->heap_mb : -1, in->vram_total_mb, vram, sizeof vram);
        if (in->tex_live >= 0) snprintf(tex, sizeof tex, "%.0f", in->tex_live); else snprintf(tex, sizeof tex, "-");
        if (in->upload_mbs >= 0) snprintf(up, sizeof up, "%.1f", in->upload_mbs); else snprintf(up, sizeof up, "-");
    } else {   // (the worst cases)
        snprintf(fps, sizeof fps, "%s", W_VAL), snprintf(low, sizeof low, "%s", W_VAL);
        for (int i = 0; i < 4; i++) for (int j = 0; j < 3; j++) snprintf(cells[i][j], 16, "%s", W_VAL);
        snprintf(span, sizeof span, "9.9 s"), snprintf(drv, sizeof drv, "%s", W_DRV), snprintf(temp, sizeof temp, "%s", W_TEMP);
        snprintf(ghz, sizeof ghz, "5.9"), snprintf(mhz, sizeof mhz, "2000"), snprintf(cpu, sizeof cpu, "%s", W_PCT), snprintf(gpu, sizeof gpu, "%s", W_PCT);
        snprintf(rss, sizeof rss, "%s", W_RSS), snprintf(vram, sizeof vram, "%s", W_RSS), snprintf(tex, sizeof tex, "99999"), snprintf(up, sizeof up, "99.9");
    }
    snprintf(budl[0], 8, "%.0f", 2 * budget), snprintf(budl[1], 8, "%.0f", budget), snprintf(budl[2], 8, "0");
    int bound = v && v->ok ? v->bound : HUD_BOUND_NONE;
    bool game_b = bound == HUD_BOUND_CPU && v->game.avg >= v->render.avg;
    int lab_col[4] = {HUD_OC_DIM, bound == HUD_BOUND_CPU && game_b ? HUD_OC_TXT : HUD_OC_DIM,
                      bound == HUD_BOUND_CPU && !game_b ? HUD_OC_TXT : HUD_OC_DIM, bound == HUD_BOUND_GPU ? HUD_OC_TXT : HUD_OC_DIM};
    // the table (table_geo): label column, three number columns sized for 999.9, gaps of 1.5 cells
    int rows_sel[4], nrows = mode == HUD_OV_FULL ? 4 : 2;
    if (mode == HUD_OV_FULL) for (int i = 0; i < 4; i++) rows_sel[i] = i;
    else rows_sel[0] = 0, rows_sel[1] = 3;
    int lab = 0, col = 0, G = rnd_(1.5 * cw);
    for (int i = 0; i < nrows; i++) if (tw_(o, FT_L[rows_sel[i]]) > lab) lab = tw_(o, FT_L[rows_sel[i]]);
    const char *colw[4] = {W_VAL, "avg", "p99", "max"};
    for (int i = 0; i < 4; i++) if (tw_(o, colw[i]) > col) col = tw_(o, colw[i]);
    int xs[3];
    for (int j = 0; j < 3; j++) xs[j] = lab + G + col + j * (col + G);
    int Tw = xs[2];
    const char *lowl = "1% low";
    if (xs[0] + cw + tw_(o, lowl) + cw + tw_(o, W_VAL) > Tw) issue(o, "frame: the fps row does not fit the table%s%s", "", "");
    L->table_w = Tw;
    const char *ld_l[2] = {"CPU", "GPU"}, *ld_s[2] = {"GHz", "MHz"}, *mm_l[2] = {"RSS", "VRAM"};
    int ld_lab = 0, ld_sub = 0, mm_lab = 0, pct = tw_(o, W_PCT), mm_num = tw_(o, W_RSS), ld_num = 0;
    for (int i = 0; i < 2; i++) {
        if (tw_(o, ld_l[i]) > ld_lab) ld_lab = tw_(o, ld_l[i]);
        if (tw_(o, ld_s[i]) > ld_sub) ld_sub = tw_(o, ld_s[i]);
        if (tw_(o, mm_l[i]) > mm_lab) mm_lab = tw_(o, mm_l[i]);
    }
    if (tw_(o, "5.9") > ld_num) ld_num = tw_(o, "5.9");
    if (tw_(o, "2000") > ld_num) ld_num = tw_(o, "2000");
    double fr_[2] = {in && in->cpu_pct >= 0 ? in->cpu_pct / 100 : 0, in && in->gpu_pct >= 0 ? in->gpu_pct / 100 : 0};
    double fm_[2] = {in && in->rss_mb >= 0 && in->ram_mb > 0 ? in->rss_mb / in->ram_mb : 0,
                     in && v && v->heap_mb >= 0 && in->vram_total_mb > 0 ? v->heap_mb / in->vram_total_mb : 0};
    if (!in) fr_[0] = 0.38, fr_[1] = 0.31, fm_[0] = 0.2, fm_[1] = 505 / 4096.0;
    const char *ld_v[2] = {ghz, mhz}, *ld_p[2] = {cpu, gpu}, *mm_v[2] = {rss, vram};
    if (mode == HUD_OV_FULL) {
        int gy = 2 > rnd_(p * 0.4) ? 2 : rnd_(p * 0.4), gapx = 2 * m + t;
        int axis = 0;
        const char *ax[4] = {"33", "17", "67", "0"};
        for (int i = 0; i < 4; i++) if (tw_(o, ax[i]) > axis) axis = tw_(o, ax[i]);
        int fr_fix = Tw + 2 * cw + cw + axis;
        OvCutIn fr_top_w[2] = {{1, {{"frame", HUD_OC_TXT}}, 1}, {0, {{W_RES, HUD_OC_DIM}}, 1}};
        OvCutIn fr_bot_w[2] = {{1, {{W_DRV, HUD_OC_DIM}}, 1}, {0, {{"9.9 s", HUD_OC_DIM}}, 1}};
        int fr_cut = cut_need(o, fr_top_w, 2), c2 = cut_need(o, fr_bot_w, 2);
        if (c2 > fr_cut) fr_cut = c2;
        int Wmin = ovh + (int)ceil(fr_fix / 0.6);
        if (fr_cut > Wmin) Wmin = fr_cut;
        int Wmax = ovh + (int)(fr_fix * 100.0 / (100 - HUD_OV_GRAPH_PCT));   // (graph = inner - fr_fix)
        int ld_fix = ovh + ld_lab + cw + cw + pct + cw + ld_sub + cw + ld_num;
        OvCutIn ld_top_w[1] = {{1, {{"load", HUD_OC_TXT}}, 1}}, ld_bot_w[1] = {{0, {{W_TEMP, HUD_OC_DIM}}, 1}};
        int ld_cut = cut_need(o, ld_top_w, 1);
        if (cut_need(o, ld_bot_w, 1) > ld_cut) ld_cut = cut_need(o, ld_bot_w, 1);
        int mm_fix = ovh + mm_lab + cw + cw + mm_num;
        OvCutIn mm_top_w[1] = {{1, {{"mem", HUD_OC_TXT}}, 1}}, mm_bot_w[2] = {{1, {{W_TEX, HUD_OC_DIM}}, 1}, {0, {{W_UP, HUD_OC_DIM}}, 1}};
        int mm_cut = cut_need(o, mm_top_w, 1);
        if (cut_need(o, mm_bot_w, 2) > mm_cut) mm_cut = cut_need(o, mm_bot_w, 2);
        int bW = -1, bd = 0, sl = 0, sm = 0, ld_w = 0, mm_w = 0;
        for (int a = HUD_OV_PITCH_MIN; a < 30; a++)
            for (int b = HUD_OV_PITCH_MIN; b < 30; b++) {
                int lw = ld_fix + 10 * a * t - g, mw = mm_fix + 10 * b * t - g, W = lw + gapx + mw, d = abs(a - b);
                if (lw < ld_cut || mw < mm_cut || W < Wmin) continue;
                if (bW < 0 || W < bW || (W == bW && d < bd)) bW = W, bd = d, sl = a, sm = b, ld_w = lw, mm_w = mw;
            }
        int Wf = bW;
        if (Wf > Wmax) issue(o, "frame: the graph is over the share of the inner width%s%s", "", "");
        // ---- frame
        int hh6 = t + 6 * p + 2 * (p / 2 + gy), x1 = x + Wf, y1 = y0 + hh6;
        int cx = x + t + cw, cy = rnd_(y0 + t / 2.0 + p / 2.0 + gy), xr = x + Wf - t - cw;
        // the driver: as much of it as fits its cut-in
        int drv_room = Wf - 2 * (o->r + cw) - o->gap - cutw(o, &(OvCutIn){0, {{span, 0}}, 1}) - 2 * o->pad - 2 * t;
        for (int n = (int)strlen(drv); n > 0 && tw_(o, drv) > drv_room; n--) drv[n - 1] = 0;
        OvCutIn top[2] = {{1, {{"frame", HUD_OC_TXT}}, 1}, {0, {{res, HUD_OC_DIM}}, 1}};
        OvCutIn bot[2] = {{1, {{drv, HUD_OC_DIM}}, drv[0] ? 1 : 0}, {0, {{span, HUD_OC_DIM}}, 1}};
        panel(o, x, y0, x1, y1, HUD_OC_FRAME, top, 2, drv[0] ? bot : bot + 1, drv[0] ? 2 : 1);
        put(o, cx, cy, "fps", HUD_OC_DIM), putr(o, cx + xs[0], cy, fps, HUD_OC_TXT), putr(o, cx + xs[2], cy, low, HUD_OC_TXT);
        putr(o, cx + xs[2] - tw_(o, W_VAL) - cw, cy, lowl, HUD_OC_DIM);
        for (int j = 0; j < 3; j++) putr(o, cx + xs[j], cy + p, colw[j + 1], HUD_OC_DIM);
        for (int i = 0; i < 4; i++) {
            put(o, cx, cy + (2 + i) * p, FT_L[i], lab_col[i]);
            for (int j = 0; j < 3; j++) putr(o, cx + xs[j], cy + (2 + i) * p, cells[i][j], HUD_OC_TXT);
        }
        int bw = 2 * t, gr = xr - axis - cw, gx0 = cx + Tw + 2 * cw, gw = gr - gx0;
        gw -= gw % bw;
        int gx = gr - gw, gh = 6 * p - t;
        HudOvItem *G_ = item(o, HUD_OV_GRAPH, HUD_OC_FRAME, gx, cy + t / 2, gw, gh);
        if (G_) G_->a = (int16_t)bw, G_->b = (int16_t)t;
        for (int i = 0; i < 3; i++) {   // the axis: 2 x budget, budget, 0 (as the mock: rows spread over the graph's height)
            double f = i == 0 ? 1.0 : i == 1 ? 0.5 : 0.0;
            putr(o, xr, rnd_(cy + (6 * p - p) * (1 - f)), budl[i], HUD_OC_DIM);
        }
        if (gx < cx + Tw + cw) issue(o, "frame: the table runs into the graph%s%s", "", "");
        check(o, "frame");
        L->graph_w = gw, L->frame_w = Wf;
        // ---- load
        int ly0 = y1 + gapx, hh = box_h(o, 2, gy);
        cx = x + t + cw, cy = rnd_(ly0 + t / 2.0 + p / 2.0 + gy), xr = x + ld_w - t - cw;
        OvCutIn lt[1] = {{1, {{"load", HUD_OC_TXT}}, 1}}, lb[1] = {{0, {{temp, HUD_OC_DIM}}, 1}};
        panel(o, x, ly0, x + ld_w, ly0 + hh, HUD_OC_LOAD, lt, 1, lb, 1);
        int Ml = 10 * sl * t - g, mx = cx + ld_lab + cw, pr = mx + Ml + cw + pct, sx = pr + cw;
        for (int i = 0; i < 2; i++) {
            int yy = cy + i * p;
            put(o, cx, yy, ld_l[i], HUD_OC_DIM), meter(o, mx, yy, fr_[i], sl * t, HUD_OC_LOAD), putr(o, pr, yy, ld_p[i], HUD_OC_TXT);
            put(o, sx, yy, ld_s[i], HUD_OC_DIM), putr(o, xr, yy, ld_v[i], HUD_OC_TXT);
        }
        if (sx + ld_sub + cw + ld_num != xr) issue(o, "load: the row does not fill the panel%s%s", "", "");
        check(o, "load");
        // ---- mem
        int x2 = x1 - mm_w;
        cx = x2 + t + cw, xr = x1 - t - cw;
        OvCutIn mt[1] = {{1, {{"mem", HUD_OC_TXT}}, 1}};
        OvCutIn mb[2] = {{1, {{"tex ", HUD_OC_DIM}, {tex, HUD_OC_TXT}}, 2}, {0, {{"up ", HUD_OC_DIM}, {up, HUD_OC_TXT}, {"M/s", HUD_OC_DIM}}, 3}};
        panel(o, x2, ly0, x1, ly0 + hh, HUD_OC_MEM, mt, 1, mb, 2);
        int Mm = 10 * sm * t - g;
        mx = cx + mm_lab + cw;
        for (int i = 0; i < 2; i++) {
            int yy = cy + i * p;
            put(o, cx, yy, mm_l[i], HUD_OC_DIM), meter(o, mx, yy, fm_[i], sm * t, HUD_OC_MEM), putr(o, xr, yy, mm_v[i], HUD_OC_TXT);
        }
        if (mx + Mm + cw + mm_num != xr) issue(o, "mem: the row does not fill the panel%s%s", "", "");
        if (x2 - (x + ld_w) != gapx) issue(o, "lower row: the gap is wrong%s%s", "", "");
        check(o, "mem");
        L->w = Wf + 2 * m, L->h = ly0 + hh - y0 + 2 * m;
        L->load_w = ld_w, L->mem_w = mm_w, L->gap = gapx, L->meter_load = Ml, L->meter_mem = Mm, L->pitch_load = sl * t, L->pitch_mem = sm * t;
        return L->issues;
    }
    // ---- compact: one column, the table sets the width; the graph and the meters fill it
    int gy = 2 > rnd_(p * 0.35) ? 2 : rnd_(p * 0.35);
    int need = Tw, c;
    if ((c = xs[0] + cw + tw_(o, lowl) + cw + tw_(o, W_VAL)) > need) need = c;
    OvCutIn w1[2] = {{1, {{"frame", HUD_OC_TXT}}, 1}, {0, {{W_RES, HUD_OC_DIM}}, 1}}, w2[1] = {{0, {{"67 ms 9.9 s", HUD_OC_DIM}}, 1}};
    OvCutIn w3[2] = {{1, {{"load", HUD_OC_TXT}}, 1}, {0, {{"5.9 GHz 100 C", HUD_OC_DIM}}, 1}}, w4[1] = {{1, {{"mem", HUD_OC_TXT}}, 1}};
    if ((c = cut_need(o, w1, 2) - ovh) > need) need = c;
    if ((c = cut_need(o, w2, 1) - ovh) > need) need = c;
    if ((c = cut_need(o, w3, 2) - ovh) > need) need = c;
    if ((c = cut_need(o, w4, 1) - ovh) > need) need = c;
    int fl = ld_lab + 2 * cw + pct, fm = mm_lab + 2 * cw + mm_num, Wc = -1, rl = 0, rm = 0, bk = 0;
    int w0 = (need + 2 * t - 1) / (2 * t) * (2 * t);   // (even widths in t: the mock's, which starts at `need`; an odd start there finds none at t > 1)
    for (int w = w0; w <= w0 + 10 * t; w += 2 * t) {   // (meters of 10 equal segments fill in 10t steps: the least left over)
        int a = (w - fl + g) % (10 * t), b = (w - fm + g) % (10 * t), kk = a > b ? a : b;
        if (Wc < 0 || kk < bk) Wc = w, rl = a, rm = b, bk = kk;
    }
    int W = Wc + ovh;
    // frame (7.5 rows: fps, the header, two rows, the graph)
    int fh = box_h(o, 7.5, gy), cx = x + t + cw, cy = rnd_(y0 + t / 2.0 + p / 2.0 + gy), xr = x + W - t - cw;
    char fb[24];
    snprintf(fb, sizeof fb, "%s ms %s", budl[0], span);
    OvCutIn top[2] = {{1, {{"frame", HUD_OC_TXT}}, 1}, {0, {{res, HUD_OC_DIM}}, 1}}, bot[1] = {{0, {{fb, HUD_OC_DIM}}, 1}};
    panel(o, x, y0, x + W, y0 + fh, HUD_OC_FRAME, top, 2, bot, 1);
    int xs2[3];
    for (int j = 0; j < 3; j++) xs2[j] = xs[j] + (Wc - Tw);
    put(o, cx, cy, "fps", HUD_OC_DIM), putr(o, cx + xs2[0], cy, fps, HUD_OC_TXT), putr(o, cx + xs2[2], cy, low, HUD_OC_TXT);
    putr(o, cx + xs2[2] - tw_(o, W_VAL) - cw, cy, lowl, HUD_OC_DIM);
    for (int j = 0; j < 3; j++) putr(o, cx + xs2[j], cy + p, colw[j + 1], HUD_OC_DIM);
    for (int i = 0; i < 2; i++) {
        int r = rows_sel[i];
        put(o, cx, cy + (2 + i) * p, FT_L[r], lab_col[r]);
        for (int j = 0; j < 3; j++) putr(o, cx + xs2[j], cy + (2 + i) * p, cells[r][j], HUD_OC_TXT);
    }
    int bw = 2 * t, gwc = Wc - Wc % bw;
    HudOvItem *G_ = item(o, HUD_OV_GRAPH, HUD_OC_FRAME, cx + (Wc - gwc), rnd_(cy + 4.5 * p), gwc, 3 * p);
    if (G_) G_->a = (int16_t)bw, G_->b = (int16_t)t;
    check(o, "c-frame");
    L->graph_w = gwc, L->frame_w = W;
    // load
    int ly = y0 + fh + 2 * m + t, hh = box_h(o, 2, gy);
    cy = rnd_(ly + t / 2.0 + p / 2.0 + gy);
    char lr[32];
    snprintf(lr, sizeof lr, "%s GHz %s", ghz, temp);
    OvCutIn lt[2] = {{1, {{"load", HUD_OC_TXT}}, 1}, {0, {{lr, HUD_OC_DIM}}, 1}};
    panel(o, x, ly, x + W, ly + hh, HUD_OC_LOAD, lt, 2, NULL, 0);
    int sl = (Wc - fl + g - rl) / 10, Ml = 10 * sl - g, mx = cx + ld_lab + cw + rl / 2;
    for (int i = 0; i < 2; i++) {
        put(o, cx, cy + i * p, ld_l[i], HUD_OC_DIM), meter(o, mx, cy + i * p, fr_[i], sl, HUD_OC_LOAD), putr(o, xr, cy + i * p, ld_p[i], HUD_OC_TXT);
    }
    if (mx + Ml + cw > xr - pct) issue(o, "c-load: the meter runs into the number%s%s", "", "");
    check(o, "c-load");
    // mem
    int my = ly + hh + 2 * m + t;
    cy = rnd_(my + t / 2.0 + p / 2.0 + gy);
    OvCutIn mt[1] = {{1, {{"mem", HUD_OC_TXT}}, 1}};
    panel(o, x, my, x + W, my + hh, HUD_OC_MEM, mt, 1, NULL, 0);
    int sm = (Wc - fm + g - rm) / 10, Mm = 10 * sm - g;
    mx = cx + mm_lab + cw + rm / 2;
    for (int i = 0; i < 2; i++) {
        put(o, cx, cy + i * p, mm_l[i], HUD_OC_DIM), meter(o, mx, cy + i * p, fm_[i], sm, HUD_OC_MEM), putr(o, xr, cy + i * p, mm_v[i], HUD_OC_TXT);
    }
    if (mx + Mm + cw > xr - mm_num) issue(o, "c-mem: the meter runs into the number%s%s", "", "");
    check(o, "c-mem");
    L->w = W + 2 * m, L->h = my + hh - y0 + 2 * m;
    L->meter_load = Ml, L->meter_mem = Mm, L->pitch_load = sl, L->pitch_mem = sm, L->left_load = rl, L->left_mem = rm;
    return L->issues;
}
