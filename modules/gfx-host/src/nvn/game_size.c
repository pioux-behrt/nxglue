// SPDX-License-Identifier: MIT
// The game render size (CONTRACTS §1.29, HOST_ABI step): the port's ladder of game sizes (profile values), the split
// state output_scale() publishes each frame, the two public calls gfxhost_game_size_pick / _gen, and the scalable
// target counters textures.c feeds (the texture-limit and memory-budget inputs). Pure C, no Vulkan.
//
// Threads: pick / gen from any thread (the guest thread at the game's size writers); the frame path (output_scale)
// and the menu read and write the state under gs_mu, held only for copies. The counters are relaxed atomics.
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfxhost_menu.h"   // (GFXHOST_SO_EXPORT: the two public calls stay in libgfxhost.so.0)
#include "game_size.h"
#include "res_model.h"
#include "temporal.h"
#include "host.h"

static pthread_once_t gs_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t gs_mu = PTHREAD_MUTEX_INITIALIZER;
static ResSize gs_ladder[RES_LADDER_MAX];
static int gs_n, gs_console = -1;
static double gs_console_lines = 1080, gs_ui_lines = 1080, gs_g_max, gs_scene_mb_1080;
static bool gs_ui_follow, gs_drop_follow = true, gs_budget_on;
static int gs_apply = GS_APPLY_LIVE;
static bool gs_split;                 // NF3: the UI images have a scale of their own (gs_split_on)
static double gs_scene_lines;         // GFXHOST_SCENE_LINES (0: the game size's own lines)
// state (gs_mu)
static int gs_g = -1;                 // the game size in effect (ladder entry), -1: none picked yet
static int gs_locked = -1;            // restart class: the entry fixed at the first pick
static int32_t gs_locked_choice = -1; // ... and the choice it came from
static double gs_win;                 // the last window's lines (0: no frame yet)
static double gs_shape = 1.0;         // the last frame's shape (wide windows)
static bool gs_have;                  // a frame was split
static ResOut gs_last;
static int32_t gs_last_choice;
static _Atomic uint32_t gs_gen = 1;
static _Atomic uint64_t gs_scal_bytes;
static _Atomic int64_t gs_scal_unit;   // the same targets' bytes at allocation scale 1 (each by its own scale: scale-log-bytes)
static _Atomic uint32_t gs_scal_w, gs_scal_h;
static _Atomic int gs_picks, gs_drops;
static uint64_t gs_scal_logged;      // (gs_mu) the scalable bytes last logged: a new line at each 5% growth

static double env_num(const char *v, double def) { return v && *v ? atof(v) : def; }
static bool gs_split_on(const char *l);

static void gs_init(void) {
    const char *l = gfxhost__getenv("GFXHOST_GAME_SIZES");
    gs_n = res_parse_ladder(l, gs_ladder, RES_LADDER_MAX, &gs_console);
    if (l && *l && !gs_n) LOG("[scale] GFXHOST_GAME_SIZES=%s is not an ascending WxH list (one * at most): no game sizes\n", l);
    if (gs_n && gs_console < 0) {   // (no `*`: the console entry is the one nearest 1080 lines)
        gs_console = res_ladder_nearest(gs_ladder, gs_n, -1, 1080);
        LOG("[scale] GFXHOST_GAME_SIZES has no '*': %ux%u taken as the console size\n", gs_ladder[gs_console].w, gs_ladder[gs_console].h);
    }
    gs_console_lines = env_num(gfxhost__getenv("GFXHOST_CONSOLE_LINES"), gs_n ? gs_ladder[gs_console].h : 1080);
    if (gs_n) gs_console_lines = gs_ladder[gs_console].h;
    const char *ui = gfxhost__getenv("GFXHOST_UI_LINES");
    gs_ui_follow = ui && !strcmp(ui, "follow");
    gs_ui_lines = gs_ui_follow ? 1080 : env_num(ui, 1080);
    if (gs_ui_lines < 100) gs_ui_lines = 1080;
    gs_g_max = env_num(gfxhost__getenv("NXGLUE_DEBUG_TEST:game_size_max_safe"), 0);
    if (gs_g_max > 0 && gs_g_max < 16) gs_g_max = 0;
    const char *ms = gfxhost__getenv("NXGLUE_DEBUG_TEST:game_size_max_safe");
    if (ms && strchr(ms, 'x')) gs_g_max = atof(strchr(ms, 'x') + 1);   // (WxH: its height)
    const char *ap = gfxhost__getenv("GFXHOST_GAME_SIZE_APPLY");
    gs_apply = !ap || !*ap || !strcmp(ap, "live") ? GS_APPLY_LIVE : !strcmp(ap, "load") ? GS_APPLY_LOAD : !strcmp(ap, "restart") ? GS_APPLY_RESTART : GS_APPLY_LIVE;
    gs_scene_mb_1080 = env_num(gfxhost__getenv("GFXHOST_SCENE_MB_1080"), 0);
    const char *bu = gfxhost__getenv("NXGLUE_DEBUG_TEST:res_budget");
    gs_budget_on = bu && atoi(bu) != 0;
    gs_scene_lines = env_num(gfxhost__getenv("GFXHOST_SCENE_LINES"), 0);
    if (gs_scene_lines < 100 || gs_scene_lines > 16384) gs_scene_lines = 0;
    gs_split = gs_split_on(gfxhost__getenv("GFXHOST_UI_TARGETS"));
    if (gs_split)
        LOG("[scale] split: the scene at the Resolution's lines of the game area (Console = min(console, window)), the UI "
            "images at the window's (NF3)%s\n", gs_scene_lines > 0 ? "; scene lines from GFXHOST_SCENE_LINES" : "");
    if (gs_n) {
        char t[400];
        int k = 0;
        for (int i = 0; i < gs_n && k < (int)sizeof t - 24; i++)
            k += snprintf(t + k, sizeof t - k, "%s%ux%u%s", i ? "," : "", gs_ladder[i].w, gs_ladder[i].h, i == gs_console ? "*" : "");
        LOG("[scale] game sizes %s; UI %s lines, apply %s\n", t, gs_ui_follow ? "follow" : ui && *ui ? ui : "1080",
            gs_apply == GS_APPLY_RESTART ? "restart" : gs_apply == GS_APPLY_LOAD ? "load" : "live");
    } else if (gs_console_lines != 1080) LOG("[scale] console size %.0f lines (no game sizes)\n", gs_console_lines);
}
static void gs_ready(void) { pthread_once(&gs_once, gs_init); }

// NF3 of research/no-fixed-frames-20261202.md: the split model (res_model.h ResIn.split) is on when the port's UI images
// have a scale of their own at the game's console size: GFXHOST_UI_TARGETS=auto, a list whose first size is qualified
// (@fmt, -rt: the group stays on at that game size), or a list whose first size is not the console entry (textures.c
// renderer_ui_group_on turns an unqualified list off while the game size is its first size: the scene then has the UI's
// size, so one scale serves both, the model of §1.29 as before). Read once from the profile value, like textures.c does.
static bool gs_split_on(const char *l) {
    if (!l) return false;
    while (*l == ' ') l++;
    if (!strncmp(l, "auto", 4) && (!l[4] || l[4] == ' ' || l[4] == ',')) return true;
    char *q;
    unsigned long w = strtoul(l, &q, 10);
    if (q == l || (*q != 'x' && *q != 'X')) return false;
    unsigned long h = strtoul(q + 1, &q, 10);
    if (w < 32 || h < 16) return false;
    for (; *q && *q != ',' && *q != ' '; q++)
        if (*q == '@' || !strncmp(q, "-rt", 3)) return true;   // (qualified: on at every game size)
    if (!gs_n) return true;   // (no ladder: the game size is the game's own, the group is on: gfxhost__gs_game_wh false)
    return gs_ladder[gs_console].w != w || gs_ladder[gs_console].h != h;
}

// the budget's memory: discrete 60% of the device-local heap, integrated 35% of system RAM (placeholders, §3.6)
static double gs_budget_lines(double g_h) {
    if (!gs_budget_on) return 0;
    double budget = gfxhost__gpu_discrete && gfxhost__gpu_device_local_bytes ? 0.60 * (double)gfxhost__gpu_device_local_bytes
                                                                          : 0.35 * (double)gfxhost__sys_mem_bytes();
    if (budget <= 0) return 0;
    double per1080 = 0;   // bytes of the scalable targets at E = 1080
    uint64_t now = g_h > 0 ? gfxhost__gs_scalable_bytes_1080(g_h) : 0;   // (no frame yet: GFXHOST_SCENE_MB_1080, below)
    if (now > 0) per1080 = (double)now;
    else if (gs_scene_mb_1080 > 0) per1080 = gs_scene_mb_1080 * 1048576.0;
    if (per1080 <= 0) return 0;
    return 1080.0 * sqrt(budget / per1080);
}

static double gs_s_cap(double shape) {
    // (the largest scalable target seen, and the game size in effect: a 3832-wide scene caps lower than 1920)
    double w = fmax(fmax(1920.0, (double)gs_scal_w), gs_last.g_w), h = fmax(fmax(1080.0, (double)gs_scal_h), gs_last.g_h);
    return fmin(16384.0 / (w * shape), 16384.0 / h);
}

static void gs_in(ResIn *in, int32_t choice, double win, double shape, int fixed_g) {
    *in = (ResIn){.win_lines = win, .choice = choice, .ui_lines = gs_ui_lines, .ladder = gs_n ? gs_ladder : NULL, .n = gs_n,
                  .console = gs_console, .console_lines = gs_console_lines, .g_max_lines = gs_g_max,
                  .s_cap = gs_s_cap(shape), .e_budget = gs_budget_lines(gs_have ? gs_last.g_h : 0),
                  .integrated = !gfxhost__gpu_discrete, .fixed_g = fixed_g, .ratio = gfxhost__temporal_ratio(),
                  .split = gs_split, .scene_lines = gs_scene_lines,
                  .detail_follow = gs_split && gs_n && gfxhost__sv_game_detail_follow()};
}

bool gfxhost__gs_split(void) { gs_ready(); return gs_split; }

// (gs_mu held) the split for `choice` at `win`, with a pending restart-class change kept out: the game size stays the
// locked one and s keeps the locked choice's split until the restart (§3.8)
static void gs_split_locked(int32_t choice, double win, double shape, ResOut *o, bool *pending) {
    ResIn in;
    gs_in(&in, choice, win, shape, -1);
    res_split(&in, o);
    *pending = false;
    if (gs_locked >= 0 && o->g >= 0 && o->g != gs_locked) {
        *pending = true;
        gs_in(&in, gs_locked_choice, win, shape, gs_locked);
        res_split(&in, o);
    }
}

void gfxhost__gs_frame(int32_t choice, double win_lines, double shape, ResOut *o) {
    gs_ready();
    pthread_mutex_lock(&gs_mu);
    bool pending;
    gs_split_locked(choice, win_lines, shape, o, &pending);
    gs_win = win_lines, gs_shape = shape, gs_have = true;
    gs_last = *o, gs_last_choice = choice;
    if (o->g >= 0 && o->g != gs_g) {
        if (gs_g >= 0) LOG("[scale] game size %ux%u -> %ux%u (resolution %d, window %.0f lines)\n", gs_ladder[gs_g].w, gs_ladder[gs_g].h,
                           gs_ladder[o->g].w, gs_ladder[o->g].h, (int)choice, win_lines);
        gs_g = o->g;
        gs_gen++;
    }
    // the scalable targets' bytes, for a port's GFXHOST_SCENE_MB_1080 (the budget's estimate before the first frame)
    uint64_t sb = gs_scal_bytes;
    if (sb >= (1u << 20) && sb > gs_scal_logged + gs_scal_logged / 20 && o->e > 0) {
        gs_scal_logged = sb;
        double mb = (double)sb / 1048576.0, mb1080 = (double)gfxhost__gs_scalable_bytes_1080(o->g_h) / 1048576.0;
        LOG("[scale] scalable targets %.1f MB at E %.0f = %.1f MB at 1080 lines (largest %ux%u)\n", mb, o->e, mb1080,
            (unsigned)gs_scal_w, (unsigned)gs_scal_h);
    }
    pthread_mutex_unlock(&gs_mu);
}

bool gfxhost__gs_eval(int32_t choice, ResOut *o, bool *pending, char *split, int n) {
    gs_ready();
    pthread_mutex_lock(&gs_mu);
    bool have = gs_have;
    bool p = false;
    if (have) gs_split_locked(choice, gs_win, gs_shape, o, &p);
    if (have && split) {
        ResIn in;
        gs_in(&in, choice, gs_win, gs_shape, -1);
        res_split_line(&in, o, p, split, n);
    }
    pthread_mutex_unlock(&gs_mu);
    if (pending) *pending = p;
    return have;
}

// the game size in effect (the locked entry, else the current one, else the stored choice's at 1080 lines as the
// first pick would take it; nothing is changed). false: no ladder (the game's own size)
bool gfxhost__gs_game_wh(uint32_t *w, uint32_t *h) {
    gs_ready();
    if (!gs_n) return false;
    pthread_mutex_lock(&gs_mu);
    int g = gs_locked >= 0 ? gs_locked : gs_g;
    if (g < 0) {
        ResIn in;
        ResOut o;
        gs_in(&in, gfxhost__option(GFXHOST_OPT_RES_MODE), 1080, 1.0, -1);
        res_split(&in, &o);
        g = o.g;
    }
    bool ok = g >= 0 && g < gs_n;
    if (ok) *w = gs_ladder[g].w, *h = gs_ladder[g].h;
    pthread_mutex_unlock(&gs_mu);
    return ok;
}

int gfxhost__gs_ladder(void) { gs_ready(); return gs_n; }
double gfxhost__gs_console_lines(void) { gs_ready(); return gs_console_lines; }
bool gfxhost__gs_restart_class(void) { gs_ready(); return gs_apply == GS_APPLY_RESTART; }

void gfxhost__gs_note_target(uint32_t w, uint32_t h, int64_t bytes, int64_t unit) {
    if (bytes) atomic_fetch_add_explicit(&gs_scal_bytes, (uint64_t)bytes, memory_order_relaxed);
    if (unit) atomic_fetch_add_explicit(&gs_scal_unit, unit, memory_order_relaxed);
    uint32_t cw = atomic_load_explicit(&gs_scal_w, memory_order_relaxed);
    while (w > cw && !atomic_compare_exchange_weak_explicit(&gs_scal_w, &cw, w, memory_order_relaxed, memory_order_relaxed)) {}
    uint32_t ch = atomic_load_explicit(&gs_scal_h, memory_order_relaxed);
    while (h > ch && !atomic_compare_exchange_weak_explicit(&gs_scal_h, &ch, h, memory_order_relaxed, memory_order_relaxed)) {}
}
uint64_t gfxhost__gs_scalable_bytes(void) { return gs_scal_bytes; }
// at E = 1080 with the game size g_h (E = g x s): each target's bytes at scale 1 times (1080 / g_h)^2. A target made at
// another scale than the frame's (before the first frame, or before a scale change reallocates it) counts at its own
// allocation scale, so the projection does not take a 1x target for one at the frame's E (11-29: 4x high at E540).
uint64_t gfxhost__gs_scalable_bytes_1080(double g_h) {
    int64_t u = atomic_load_explicit(&gs_scal_unit, memory_order_relaxed);
    if (u <= 0) return 0;
    if (g_h <= 0) g_h = gs_console_lines > 0 ? gs_console_lines : 1080;
    double k = 1080.0 / g_h;
    return (uint64_t)llround((double)u * k * k);
}

// ---- the public calls (include/gfxhost_next.h)
GFXHOST_SO_EXPORT uint32_t gfxhost_game_size_pick(uint32_t req_w, uint32_t req_h, uint32_t *w, uint32_t *h) {
    gs_ready();
    if (!w || !h) return 0;
    *w = req_w, *h = req_h;
    if (!gs_n) return 0;   // (no ladder: the game's own size)
    pthread_mutex_lock(&gs_mu);
    if (!gs_have) {   // (before the first frame: the stored choice at the last known window, 1080 lines until one)
        ResIn in;
        int32_t c = gfxhost__option(GFXHOST_OPT_RES_MODE);
        gs_in(&in, c, 1080, 1.0, -1);
        res_split(&in, &gs_last);
        gs_last_choice = c;
        gs_g = gs_last.g;
    }
    if (gs_apply == GS_APPLY_RESTART && gs_locked < 0) gs_locked = gs_g, gs_locked_choice = gs_last_choice;
    int g = gs_locked >= 0 ? gs_locked : gs_g;
    ResOut o = gs_last;
    o.g = g, o.g_w = gs_ladder[g].w, o.g_h = gs_ladder[g].h;
    const ResSize *con = &gs_ladder[gs_console];
    gs_drop_follow = !gfxhost__sv_scene_drop_off();   // ([video] scene_drop, live)
    bool drop = req_w != con->w || req_h != con->h;
    res_drop(&o, con, req_w, req_h, drop && gs_drop_follow, w, h);
    pthread_mutex_unlock(&gs_mu);
    int np = atomic_fetch_add(&gs_picks, 1);
    if (drop) {
        int nd = atomic_fetch_add(&gs_drops, 1);
        if (nd < 16 || !(nd & (nd + 1)))
            LOG("[scale] game asks %ux%u (console %ux%u): %ux%u (heavy scene, %s)\n", req_w, req_h, con->w, con->h, *w, *h,
                gs_drop_follow ? "follow" : "off");
    } else if (np < 16 || !(np & (np + 1))) LOG("[scale] game asks %ux%u: %ux%u\n", req_w, req_h, *w, *h);
    return 1;
}

GFXHOST_SO_EXPORT uint32_t gfxhost_game_size_gen(void) { return gs_gen; }

void gfxhost__gs_test_reset(void) {
    pthread_mutex_lock(&gs_mu);
    gs_g = gs_locked = -1, gs_locked_choice = -1, gs_win = 0, gs_have = false;
    gs_scal_bytes = 0, gs_scal_unit = 0, gs_scal_w = gs_scal_h = 0, gs_scal_logged = 0;
    pthread_mutex_unlock(&gs_mu);
    gs_init();
    gs_gen++;
}

double gfxhost__gs_s_ui(void) {
    pthread_mutex_lock(&gs_mu);
    double v = gs_have ? gs_last.s_ui : 0;
    pthread_mutex_unlock(&gs_mu);
    return v;
}
void gfxhost__gs_scalable_max(uint32_t *w, uint32_t *h) { *w = gs_scal_w, *h = gs_scal_h; }

// ---- the menu's Resolution row (menu.c; fps_target's pattern: one ENUM item, choices offered by the device and window)
int rt_game_dynres(void);   // (output_scale.c)
bool gfxhost__res_offered(int32_t v, int32_t cur) {
    if (v == cur || v == RES_AUTO) return true;
    if (v == RES_DYNAMIC) return !rt_game_dynres();   // (the game's own DRS opted in: one controller only, §3.4)
    ResOut a, b;
    if (!gfxhost__gs_eval(v, &a, NULL, NULL, 0)) return true;   // (no frame yet: everything)
    if (v == RES_MATCH || v == RES_CONSOLE) {   // Console and Match display give the same picture: one row
        gfxhost__gs_eval(v == RES_MATCH ? RES_CONSOLE : RES_MATCH, &b, NULL, NULL, 0);
        if (fabs(a.e - b.e) < 1.0 && fabs(a.g_h - b.g_h) < 0.5) return v == RES_CONSOLE ? cur != RES_MATCH : false;
        return true;
    }
    int fl = res_fixed_lines(v);
    if (fl > 0 && a.clamped == RES_CLAMP_LIMIT && a.e < fl * 0.99) return false;   // (past the texture limit)
    if (fl > 0 && a.clamped == RES_CLAMP_MEMORY && !gfxhost__gpu_discrete) return false;   // (over the budget: hidden on integrated GPUs)
    return true;
}
void gfxhost__res_label(int32_t v, const char *base, char *out, int n) {
    if (v == RES_AUTO) { snprintf(out, n, "%s (%s)", base, gfxhost__gpu_discrete ? "Match display" : "Console"); return; }   // (what Auto resolves to)
    ResOut r;
    bool have = gfxhost__gs_eval(v, &r, NULL, NULL, 0);
    res_label(v, base, have ? &r : NULL, out, n);
    if (have && r.clamped == RES_CLAMP_MEMORY && gfxhost__gpu_discrete && res_fixed_lines(v) > 0) {   // (greyed on discrete GPUs)
        double gb = (double)gfxhost__gs_scalable_bytes() * pow(res_fixed_lines(v) / fmax(gs_last.e, 1), 2) / 1073741824.0;
        if (gb > 0.05) { size_t k = strlen(out); snprintf(out + k, n - k, ", needs ~%.1f GB", gb); }
    }
}
// the cursor line under the Resolution row; false: none (no frame yet)
bool gfxhost__res_cursor_line(int32_t v, char *out, int n) {
    ResOut r;
    bool pending;
    char line[96];
    if (!gfxhost__gs_eval(v, &r, &pending, line, sizeof line)) return false;
    snprintf(out, n, "%s", line);
    return true;
}
