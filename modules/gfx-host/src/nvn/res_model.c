// SPDX-License-Identifier: MIT
// The render-scale model's pure part (res_model.h, CONTRACTS §1.29).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "res_model.h"

int res_ladder_nearest(const ResSize *l, int n, int top, double lines) {
    if (n <= 0) return -1;
    if (top < 0 || top >= n) top = n - 1;
    if (lines <= l[0].h) return 0;
    if (lines >= l[top].h) return top;
    int best = 0;
    double bd = 1e9, ll = log(lines);
    for (int i = 0; i <= top; i++) {
        double d = fabs(log((double)l[i].h) - ll);
        if (d < bd - 1e-9) bd = d, best = i;   // (ascending: a tie keeps the lower one)
    }
    return best;
}

// split (NF3): Console = min(the console scene lines, the window's lines): the game's docked picture, never more lines
// than the game area has (a 720p / 800p host draws 720 lines of a 900-line game, not 900 x 720 / 1080 = 600)
static double base_target(const ResIn *in, int32_t c, double win, double s_ui, double console_lines) {
    if (c == RES_DYNAMIC || c == RES_AUTO) c = in->integrated ? RES_CONSOLE : RES_MATCH;
    switch (c) {
    case RES_CONSOLE: return in->split ? fmin(console_lines, win) : console_lines * s_ui;
    case RES_MATCH: return win;
    case RES_Q75: return win * 0.75;
    case RES_Q50: return win * 0.5;
    case RES_Q25: return win * 0.25;
    default: break;
    }
    int fl = res_fixed_lines(c);
    return fl > 0 ? fl : win;   // (not a value: Match display)
}

void res_split(const ResIn *in, ResOut *o) {
    memset(o, 0, sizeof *o);
    double ui = in->ui_lines > 0 ? in->ui_lines : 1080;
    double win = in->win_lines > 0 ? in->win_lines : ui;
    double s_ui = win / ui;
    bool ladder = in->ladder && in->n > 0;
    double con = ladder && in->console >= 0 ? in->ladder[in->console].h : in->console_lines > 0 ? in->console_lines : 1080;
    // (split) the scene's lines per game-size line: a scene below its frame (864 of 1080) reaches E at 100% too
    double k = in->split && in->scene_lines > 0 ? in->scene_lines / con : 1;
    o->s_ui = s_ui;
    o->split = in->split;
    double e = base_target(in, in->choice, in->split ? win : in->win_lines, s_ui, con * k);
    o->target = e;
    if (in->e_budget > 0 && e > in->e_budget) e = in->e_budget, o->clamped = RES_CLAMP_MEMORY;
    if (e < 1) e = 1;
    if (!ladder) {
        o->g = -1, o->g_h = con, o->g_w = round(con * 16 / 9);
        o->ref_h = con * k;
        o->s = e / o->ref_h;
    } else {
        int top = in->n - 1;
        if (in->g_max_lines > 0) while (top > 0 && in->ladder[top].h > in->g_max_lines + 0.5) top--;
        int g;
        if (in->fixed_g >= 0 && in->fixed_g < in->n) g = in->fixed_g;
        else if (in->split) {
            // (NF3) the console entry; the ladder is a detail lever only: follow = the entry nearest E (by its scene lines)
            int c = in->console >= 0 && in->console < in->n ? in->console : res_ladder_nearest(in->ladder, in->n, top, 1080);
            g = in->detail_follow ? res_ladder_nearest(in->ladder, in->n, top, e / k) : c > top ? top : c;
        } else g = res_ladder_nearest(in->ladder, in->n, top, e / s_ui);
        o->g = g, o->g_w = in->ladder[g].w, o->g_h = in->ladder[g].h;
        double gh = in->ladder[g].h;
        o->ref_h = gh * k;
        if (in->split) o->s = e / o->ref_h;   // (exact: the UI images keep the window's size by their own scale)
        // in the ladder's range the UI stays at the window (s = s_ui); above it the scene supersamples with the UI,
        // below it the host scale takes the rest of the cut
        // (1% either way stays s_ui: 2160p on a 2156-line top entry is that entry, not a 0.2% supersample)
        else if (g == top && e / s_ui > gh * 1.01) o->s = e / gh;
        else if (g == 0 && e / s_ui < gh / 1.01) o->s = e / gh;
        else o->s = s_ui;
    }
    if (in->ratio > 1) {
        // (§1.38 render ratio) the upscaler's input: window lines / ratio, by the host scale alone (the game size stays the
        // choice's); the memory budget still caps it
        double t = win / in->ratio;
        o->target = t;
        o->clamped = RES_CLAMP_NONE;
        if (in->e_budget > 0 && t > in->e_budget) t = in->e_budget, o->clamped = RES_CLAMP_MEMORY;
        o->s = t / o->ref_h;
    }
    if (in->s_cap > 0 && o->s > in->s_cap) {
        o->s = in->s_cap;
        if (!o->clamped) o->clamped = RES_CLAMP_LIMIT;
    }
    o->e = o->ref_h * o->s;
}

void res_drop(const ResOut *o, const ResSize *console, uint32_t req_w, uint32_t req_h, bool follow, uint32_t *w, uint32_t *h) {
    double gw = o->g_w, gh = o->g_h;
    if (follow && console && console->w && console->h) {
        gw = gw * req_w / console->w;
        gh = gh * req_h / console->h;
    }
    uint32_t a = (uint32_t)lround(gw / 2) * 2, b = (uint32_t)lround(gh / 2) * 2;
    *w = a < 2 ? 2 : a;
    *h = b < 2 ? 2 : b;
}

void res_label(int32_t v, const char *base, const ResOut *o, char *out, int n) {
    if (!o || v == RES_DYNAMIC) { snprintf(out, n, "%s", base); return; }
    int e = (int)lround(o->e), fl = res_fixed_lines(v);
    const char *why = o->clamped == RES_CLAMP_MEMORY ? "memory" : "limit";
    if (fl > 0) {
        // (a fixed choice shows its own name; the effective lines only when a clamp moved them)
        if (o->clamped && e < fl * 0.99) snprintf(out, n, "%dp -> %dp (%s)", fl, e, why);
        else snprintf(out, n, "%dp", fl);
        return;
    }
    if (o->clamped && e < o->target * 0.99) snprintf(out, n, "%s (%dp -> %dp, %s)", base, (int)lround(o->target), e, why);
    else snprintf(out, n, "%s (%dp)", base, e);
}

void res_split_line(const ResIn *in, const ResOut *o, bool pending, char *out, int n) {
    double ui = in->ui_lines > 0 ? in->ui_lines : 1080;
    char g[40];
    if (o->g >= 0) snprintf(g, sizeof g, "game %.0fx%.0f", o->g_w, o->g_h);
    else snprintf(g, sizeof g, "game %.0fp", o->g_h);
    if (o->split) {   // (NF3: the scene at E, the UI images at the window's lines)
        double win = in->win_lines > 0 ? in->win_lines : ui;
        snprintf(out, n, "%s, scene %.0fp, UI %.0fp%s", g, o->e, win, pending ? ", pending restart" : "");
        return;
    }
    snprintf(out, n, "%s, host x%.2f, UI %.0fp%s", g, o->s, ui * o->s, pending ? ", pending restart" : "");
}

int res_parse_ladder(const char *s, ResSize *out, int cap, int *console) {
    *console = -1;
    if (!s || !*s) return 0;
    int n = 0;
    const char *p = s;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        char *e;
        long w = strtol(p, &e, 10);
        if (e == p || (*e != 'x' && *e != 'X')) return 0;
        p = e + 1;
        long h = strtol(p, &e, 10);
        if (e == p || w < 16 || h < 16 || w > 16384 || h > 16384) return 0;
        p = e;
        if (*p == '*') { if (*console >= 0) return 0; *console = n; p++; }
        if (*p && *p != ',' && *p != ' ') return 0;
        if (n >= cap) return 0;
        if (n > 0 && h <= (long)out[n - 1].h) return 0;   // (ascending heights only)
        out[n].w = (uint32_t)w, out[n].h = (uint32_t)h;
        n++;
    }
    return n;
}

static const int fixed_choices[] = {540, 720, 1080, 1440, 2160, 3240, 4320};
static int32_t nearest_fixed(double lines) {
    int best = fixed_choices[0];
    double bd = 1e9;
    for (size_t i = 0; i < sizeof fixed_choices / sizeof *fixed_choices; i++) {
        double d = fabs(log(fixed_choices[i] / lines));
        if (d < bd - 1e-9) bd = d, best = fixed_choices[i];
    }
    return RES_LINES_BASE + best;
}

int32_t res_migrate(int32_t old, double g_old, double console, bool integrated, bool *merged) {
    *merged = false;
    if (console <= 0) console = 1080;
    double g = g_old > 0 ? g_old : console;
    if (g_old > 0 && fabs(g_old - console) < 0.5) g_old = 0, g = console;   // (the port's default after all)
    if (old == RES_MATCH) {
        // v0.2.x match = the game's size x window / 1080: Console when the game size was the console's (the default,
        // so Auto: Console on integrated GPUs, Match display on discrete ones)
        if (g_old <= 0) return RES_AUTO;
        *merged = true;
        double r = g / 1080.0;
        if (r > 1.005) return nearest_fixed(g);   // (supersampled: read at a 1080-line window)
        static const int32_t pct[] = {RES_MATCH, RES_Q75, RES_Q50, RES_Q25};
        static const double share[] = {1.0, 0.75, 0.5, 0.25};
        int best = 0;
        double bd = 1e9;
        for (int i = 0; i < 4; i++) {
            double d = fabs(log(share[i] / r));
            if (d < bd - 1e-9) bd = d, best = i;
        }
        return pct[best];
    }
    if (old >= 1 && old <= 8) {
        // v0.2.x Nx = the game's size x N (1x on an integrated GPU: x 2/3, 720 lines for a 1080 game)
        double s = old == 1 && integrated ? 720 / 1080.0 : old;
        *merged = g_old > 0;
        return nearest_fixed(g * s);
    }
    if (g_old > 0) *merged = true;   // (a percentage or Dynamic stays; the port size is dropped)
    return old;
}
