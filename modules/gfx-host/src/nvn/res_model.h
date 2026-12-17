// SPDX-License-Identifier: MIT
// The render-scale model (CONTRACTS §1.29, research render-scale-model-20261118): one Resolution choice names the
// effective scene height E in lines; the library splits it into the game size g (an entry of the port's ladder,
// GFXHOST_GAME_SIZES) and the host scale s (every scalable target), E = g x s. Pure: no Vulkan, no globals; the
// state (ladder, window, device facts) lives in game_size.c, the frame path in output_scale.c. tests/core/t_core_resmodel.c.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// The resolution values (GFXHOST_OPT_RES_MODE; gfxhost_entry.h GFXHOST_RES_*): 0 Match display, 1..8 the legacy
// N x 1080 lines, 9 Dynamic, 10 / 12 / 11 75% / 50% / 25% of the display, 13 Console, 14 Auto (the device default: a
// stored value only, read back resolved, res_resolve), LINES_BASE + n: n lines.
#define RES_MATCH 0
#define RES_DYNAMIC 9
#define RES_Q75 10
#define RES_Q25 11
#define RES_Q50 12
#define RES_CONSOLE 13
#define RES_AUTO 14
#define RES_LINES_BASE 0x1000
#define RES_LINES_MAX 4999
// Auto -> the device default: Console on integrated GPUs (and before the device is known), Match display on discrete
static inline int32_t res_resolve(int32_t v, bool integrated) { return v == RES_AUTO ? (integrated ? RES_CONSOLE : RES_MATCH) : v; }
static inline bool res_is_lines(int32_t v) { return v > RES_LINES_BASE && v <= RES_LINES_BASE + RES_LINES_MAX; }
// a value's fixed lines (n lines, or legacy N x 1080), else 0
static inline int res_fixed_lines(int32_t v) {
    if (res_is_lines(v)) return v - RES_LINES_BASE;
    if (v >= 1 && v <= 8) return v * 1080;
    return 0;
}

#define RES_LADDER_MAX 16
typedef struct { uint32_t w, h; } ResSize;

typedef struct {
    double win_lines;            // the window's lines (the 16:9 box's height; the window's height when reshaped)
    int32_t choice;              // a resolution value (Auto and Dynamic's base: taken from `integrated`)
    double ui_lines;             // the game's UI / display-buffer lines (GFXHOST_UI_LINES; 1080)
    const ResSize *ladder;       // the port's game sizes, ascending by height (NULL / n 0: no ladder)
    int n;
    int console;                 // the ladder's console entry (its `*`), or -1
    double console_lines;        // no ladder: the game's docked scene lines (GFXHOST_CONSOLE_LINES; 1080)
    double g_max_lines;          // the largest game size allowed (NXGLUE_DEBUG_TEST=game_size_max_safe; 0: the ladder's top)
    double s_cap;                // the most s may be (the 16384 texture limit for the largest target; 0: none)
    double e_budget;             // the most lines the memory budget allows (0: none)
    bool integrated;             // Auto / Dynamic's base: Console on integrated GPUs (and unknown), Match display on discrete
    int fixed_g;                 // >= 0: the game size is this ladder entry (a restart-class change is pending)
    double ratio;                // > 1: the temporal upscaler's render ratio (CONTRACTS §1.38): the host scale is set so the
                                 // scene has window lines / ratio, on the game size the choice picks (0: none, the choice's E)
    // NF3 of research/no-fixed-frames-20261202.md (the scene scale freed from the UI scale). `split`: the port's UI images
    // have a scale of their own (GFXHOST_UI_TARGETS: auto or a size list), so the scene's host scale need not keep the UI
    // at the window. Then E = the choice's lines of the game area, exact (Console = min(the console scene lines, the
    // window lines), Match display = the window, 75 / 50 / 25% = window x p, <N>p = N), g = the console entry
    // (detail_follow: the ladder entry nearest E, the game's own cheaper / richer path: a detail lever, never a snap of E),
    // s = E / the scene's lines at g.
    bool split;
    bool detail_follow;          // (split, ladder) [video] game_detail follow: g = the ladder entry nearest E
    double scene_lines;          // (split) the game's 3D scene lines at its console size when below its frame (864 for a
                                 // 1536x864 scene in 1920x1080; GFXHOST_SCENE_LINES); 0: the game size's own lines
} ResIn;

enum { RES_CLAMP_NONE = 0, RES_CLAMP_MEMORY = 1, RES_CLAMP_LIMIT = 2 };
typedef struct {
    double target;               // E asked for (lines, after the base of Dynamic; before the clamps)
    double e;                    // E in effect: g x s
    double s;                    // the host scale on the game's sizes (1 = the game's own size)
    double s_ui;                 // window lines / UI lines
    int g;                       // the ladder entry, -1: no ladder (the game's own sizes)
    double g_w, g_h;             // the game size in effect (no ladder: console_lines high, 16:9 wide)
    double ref_h;                // the scene lines s applies to: g_h, or (split with scene_lines) the scene's lines at g;
                                 // E = ref_h x s
    bool split;                  // the NF3 split model was used (ResIn.split)
    int clamped;                 // RES_CLAMP_*
} ResOut;

// Nearest ladder entry by height on a log scale (ties to the lower one), at most entry `top`
int res_ladder_nearest(const ResSize *l, int n, int top, double lines);
// The split (§3.3 steps 1-5, without the drop: that is res_drop)
void res_split(const ResIn *in, ResOut *o);
// A game request that differs from the console size (a forced stage, a lighter map): follow = the same share of g,
// off = g. *w / *h: the size to store (even, at least 2)
void res_drop(const ResOut *o, const ResSize *console, uint32_t req_w, uint32_t req_h, bool follow, uint32_t *w, uint32_t *h);
// The menu text of a value: "Console (900p)", "Match display (1440p)", "75% of display (810p)", "1080p",
// "2160p -> 1080p (memory)", "Dynamic"; base = the choice's own label. o NULL: no window yet (the plain label)
void res_label(int32_t v, const char *base, const ResOut *o, char *out, int n);
// The cursor line: "game 1920x1080, host x1.33, UI 1440p" (no ladder: "game size fixed, host x1.33, UI 1440p"); split
// (NF3): "game 1600x900, scene 720p, UI 720p" (the scene at E, the UI images at the window's lines)
void res_split_line(const ResIn *in, const ResOut *o, bool pending, char *out, int n);
// Parse a ladder "832x468,1024x576,1600x900*,..." (ascending heights, `*` marks the console entry): the count (0: none
// or malformed), *console the `*` entry or -1
int res_parse_ladder(const char *s, ResSize *out, int cap, int *console);
// The one-time migration of a v0.2.x value (CONTRACTS §1.29): old = the legacy value (0 match, 1..8 Nx), g_old = the
// port's old game-size lines when it was not at its default (0: default), console = the console lines, integrated.
// Returns the new value (RES_AUTO: the device default). *merged: a port game size was folded in.
int32_t res_migrate(int32_t old, double g_old, double console, bool integrated, bool *merged);
