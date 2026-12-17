// The render-scale model (res_model.c, CONTRACTS §1.29): the split E = g x s for made-up windows, ladders and
// choices (the research test matrix's T1-T5, T9-T10, T13-T15, T18-T20 expectations), the ladder's nearest rule, the
// drop, the labels, the ladder parse and the v0.2.x migration table. No GPU.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "res_model.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define NEAR(a, b) (fabs((a) - (b)) < 0.51)

static const ResSize ladder_a[] = {{832, 468}, {1024, 576}, {1152, 648}, {1600, 900}, {1920, 1080}, {2240, 1260}, {2560, 1440}, {3832, 2156}};
static const ResSize ladder_b[] = {{960, 540}, {1280, 720}, {1920, 1080}};
static const ResSize ladder_c[] = {{640, 360}, {1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
#define L(x) (RES_LINES_BASE + (x))

static ResOut split(const ResSize *l, int n, int con, double win, int32_t choice, bool igpu) {
    ResIn in = {.win_lines = win, .choice = choice, .ui_lines = 1080, .ladder = l, .n = n, .console = con, .console_lines = 1080,
                .integrated = igpu, .fixed_g = -1};
    ResOut o;
    res_split(&in, &o);
    return o;
}

int main(void) {
    ResOut o;
    // T1: ladder_a, 1280x720, Console: g 1600x900, s 0.667, E 600 (= v0.2.x match)
    o = split(ladder_a, 8, 3, 720, RES_CONSOLE, true);
    CHECK(o.g == 3 && NEAR(o.e, 600) && fabs(o.s - 720 / 1080.0) < 1e-9);
    // T2: ladder_a, 1080 window, Match: g 1920x1080, s 1, E 1080
    o = split(ladder_a, 8, 3, 1080, RES_MATCH, true);
    CHECK(o.g == 4 && NEAR(o.e, 1080) && fabs(o.s - 1) < 1e-9);
    // T3: ladder_a, 4K window, Match: g 1920x1080, s 2, E 2160 (the UI crisp from s, no 4K game branch)
    o = split(ladder_a, 8, 3, 2160, RES_MATCH, false);
    CHECK(o.g == 4 && NEAR(o.e, 2160) && fabs(o.s - 2) < 1e-9);
    // T4: ladder_a, 1080 window, 2160p: g 3832x2156, s 1, E 2156
    o = split(ladder_a, 8, 3, 1080, L(2160), false);
    CHECK(o.g == 7 && NEAR(o.e, 2156) && fabs(o.s - 1) < 1e-9);
    o = split(ladder_a, 8, 3, 1080, 2, false);   // (the v0.2.x 2x value from a port option: the same)
    CHECK(o.g == 7 && NEAR(o.e, 2156));
    // T5: ladder_a, 1080 window, 50%: g 1024x576 (nearest 540 on a log scale), s 1, E 576
    o = split(ladder_a, 8, 3, 1080, RES_Q50, true);
    CHECK(o.g == 1 && NEAR(o.e, 576) && fabs(o.s - 1) < 1e-9);
    // below the ladder: 25% of 1080 = 270 lines -> g 832x468, s = 270 / 468
    o = split(ladder_a, 8, 3, 1080, RES_Q25, true);
    CHECK(o.g == 0 && NEAR(o.e, 270));
    // above the ladder: 4320p at 1080 -> g top, s 4320 / 2156
    o = split(ladder_a, 8, 3, 1080, L(4320), false);
    CHECK(o.g == 7 && NEAR(o.e, 4320));
    // T8: ladder_b (console 1080), 1080 window, Console / 540p: 1080 / 540 lines
    o = split(ladder_b, 3, 2, 1080, RES_CONSOLE, true);
    CHECK(o.g == 2 && NEAR(o.e, 1080));
    o = split(ladder_b, 3, 2, 1080, L(540), true);
    CHECK(o.g == 0 && NEAR(o.e, 540) && fabs(o.s - 1) < 1e-9);
    // T9: ladder_b, 4K Match: g 1080, s 2 (no 2160 game size)
    o = split(ladder_b, 3, 2, 2160, RES_MATCH, false);
    CHECK(o.g == 2 && NEAR(o.e, 2160) && fabs(o.s - 2) < 1e-9);
    // T10 (with 1440 in the ladder): ladder_c 1440p at 1080: g 2560x1440, s 1
    o = split(ladder_c, 5, 2, 1080, L(1440), false);
    CHECK(o.g == 3 && NEAR(o.e, 1440) && fabs(o.s - 1) < 1e-9);
    // T15: ladder_c 4K Match: g 1080, s 2 (no growth of the game size)
    o = split(ladder_c, 5, 2, 2160, RES_MATCH, false);
    CHECK(o.g == 2 && fabs(o.s - 2) < 1e-9);
    // a tie on the log scale goes to the lower entry: sqrt(720 * 1080) = 881.8 lines between 720 and 1080
    CHECK(res_ladder_nearest(ladder_c, 5, -1, sqrt(720.0 * 1080.0)) == 1);
    CHECK(res_ladder_nearest(ladder_c, 5, 2, 3000) == 2);   // (capped at entry 2: GAME_SIZE_MAX_SAFE)
    // GAME_SIZE_MAX_SAFE 1080: 2160p at 1080 -> g 1080, s 2
    {
        ResIn in = {.win_lines = 1080, .choice = L(2160), .ui_lines = 1080, .ladder = ladder_c, .n = 5, .console = 2, .g_max_lines = 1080, .fixed_g = -1};
        res_split(&in, &o);
        CHECK(o.g == 2 && NEAR(o.e, 2160) && fabs(o.s - 2) < 1e-9);
    }
    // no ladder, console 1080: Console == Match (merged), 1080p = s 1, 2x = s 2 (as v0.2.x)
    o = split(NULL, 0, -1, 1440, RES_CONSOLE, true);
    CHECK(o.g == -1 && NEAR(o.e, 1440) && fabs(o.s - 1440 / 1080.0) < 1e-9);
    ResOut m = split(NULL, 0, -1, 1440, RES_MATCH, true);
    CHECK(NEAR(m.e, o.e));
    o = split(NULL, 0, -1, 1440, 2, true);
    CHECK(NEAR(o.e, 2160) && fabs(o.s - 2) < 1e-9);
    o = split(NULL, 0, -1, 1440, 1, true);   // (1x on an integrated GPU: 1080 lines now, the 720 rule is gone)
    CHECK(NEAR(o.e, 1080));
    // T16-like: no ladder, console 900 (GFXHOST_CONSOLE_LINES): Console = 900 x s_ui, Match = window
    {
        ResIn in = {.win_lines = 720, .choice = RES_CONSOLE, .ui_lines = 1080, .console = -1, .console_lines = 900, .fixed_g = -1};
        res_split(&in, &o);
        CHECK(NEAR(o.e, 600));
        in.choice = RES_MATCH;
        res_split(&in, &o);
        CHECK(NEAR(o.e, 720) && fabs(o.s - 0.8) < 1e-9);
    }
    // Dynamic's base: Console on integrated GPUs, Match display on discrete ones
    o = split(ladder_a, 8, 3, 1080, RES_DYNAMIC, true);
    CHECK(o.g == 3 && NEAR(o.e, 900));
    o = split(ladder_a, 8, 3, 1080, RES_DYNAMIC, false);
    CHECK(o.g == 4 && NEAR(o.e, 1080));
    // Auto: the same device default (Console on integrated GPUs, Match display on discrete ones)
    o = split(ladder_a, 8, 3, 1080, RES_AUTO, true);
    CHECK(o.g == 3 && NEAR(o.e, 900));
    o = split(ladder_a, 8, 3, 1080, RES_AUTO, false);
    CHECK(o.g == 4 && NEAR(o.e, 1080));
    // T18: memory budget 1080 lines, 2160p asked: g 1080, label "2160p -> 1080p (memory)"
    {
        ResIn in = {.win_lines = 1080, .choice = L(2160), .ui_lines = 1080, .ladder = ladder_c, .n = 5, .console = 2, .e_budget = 1080, .fixed_g = -1};
        res_split(&in, &o);
        char t[64];
        res_label(L(2160), "2160p", &o, t, sizeof t);
        CHECK(o.clamped == RES_CLAMP_MEMORY && NEAR(o.e, 1080) && !strcmp(t, "2160p -> 1080p (memory)"));
    }
    // T20: the texture limit: s at most 16384 / the largest target (3832 wide at x5 would be 19160)
    {
        ResIn in = {.win_lines = 1080, .choice = L(4999), .ui_lines = 1080, .ladder = ladder_a, .n = 8, .console = 3, .s_cap = 16384.0 / (3832 * 3.0),   // (as if 3 times as wide)
                   
                    .fixed_g = -1};
        res_split(&in, &o);
        CHECK(o.clamped == RES_CLAMP_LIMIT && o.g == 7 && o.g_w * o.s <= 16384.0 + 1e-6);
    }
    // a restart-class change pending: the game size stays (fixed_g), s from the locked split
    {
        ResIn in = {.win_lines = 1080, .choice = RES_CONSOLE, .ui_lines = 1080, .ladder = ladder_b, .n = 3, .console = 2, .fixed_g = 2};
        res_split(&in, &o);
        CHECK(o.g == 2 && NEAR(o.e, 1080));
    }
    // T7 / T12 / T13: drops. Console 1600x900, the game asks 1536x864 (a lighter map): follow = 0.96 x g
    {
        ResOut g = split(ladder_a, 8, 3, 1080, RES_MATCH, false);   // (g 1920x1080)
        uint32_t w, h;
        res_drop(&g, &ladder_a[3], 1536, 864, true, &w, &h);
        CHECK(w == 1844 && h == 1036);
        res_drop(&g, &ladder_a[3], 1536, 864, false, &w, &h);
        CHECK(w == 1920 && h == 1080);
        // ladder_c: 540p on a stage forcing 1024x576 (console 1920x1080): smaller than the choice, never larger
        ResOut c = split(ladder_c, 5, 2, 1080, L(540), true);
        res_drop(&c, &ladder_c[2], 1024, 576, true, &w, &h);
        // (540 lines between the 360 and 720 entries: g 1280x720 by the log rule, s 1 keeps the UI at the window; the
        // stage's 576 / 1080 share of it: 384 lines, under the choice's own 720)
        CHECK(c.g == 1 && h == 384 && NEAR(h * c.s, 384));
    }
    // labels
    {
        char t[64];
        o = split(ladder_a, 8, 3, 720, RES_CONSOLE, true);
        res_label(RES_CONSOLE, "Console", &o, t, sizeof t);
        CHECK(!strcmp(t, "Console (600p)"));
        o = split(ladder_a, 8, 3, 1440, RES_MATCH, false);
        res_label(RES_MATCH, "Match display", &o, t, sizeof t);
        CHECK(!strcmp(t, "Match display (1440p)"));
        res_label(RES_MATCH, "Match display", NULL, t, sizeof t);
        CHECK(!strcmp(t, "Match display"));
        o = split(ladder_a, 8, 3, 1080, L(2160), false);
        res_label(L(2160), "2160p", &o, t, sizeof t);
        CHECK(!strcmp(t, "2160p"));   // (2156 effective: within 1%, the plain name)
        ResIn in = {.ui_lines = 1080};
        res_split_line(&in, &o, false, t, sizeof t);
        CHECK(!strcmp(t, "game 3832x2156, host x1.00, UI 1080p"));
        o = split(NULL, 0, -1, 1440, RES_CONSOLE, true);
        res_split_line(&in, &o, true, t, sizeof t);
        CHECK(!strcmp(t, "game 1080p, host x1.33, UI 1440p, pending restart"));
    }
    // the ladder parse
    {
        ResSize l[RES_LADDER_MAX];
        int con;
        CHECK(res_parse_ladder("832x468,1024x576,1152x648,1600x900*,1920x1080,2240x1260,2560x1440,3832x2156", l, RES_LADDER_MAX, &con) == 8 &&
              con == 3 && l[7].w == 3832 && l[7].h == 2156);
        CHECK(res_parse_ladder("960x540, 1280x720, 1920x1080*", l, RES_LADDER_MAX, &con) == 3 && con == 2);
        CHECK(res_parse_ladder("1920x1080*,1280x720", l, RES_LADDER_MAX, &con) == 0);   // (not ascending)
        CHECK(res_parse_ladder("1280x720*,1920x1080*", l, RES_LADDER_MAX, &con) == 0);  // (two consoles)
        CHECK(res_parse_ladder("1280x", l, RES_LADDER_MAX, &con) == 0 && res_parse_ladder("", l, RES_LADDER_MAX, &con) == 0);
        CHECK(res_parse_ladder("1280x720,1920x1080", l, RES_LADDER_MAX, &con) == 2 && con == -1);
    }
    // T19: the v0.2.x migration
    {
        bool merged;
        CHECK(res_migrate(RES_MATCH, 0, 1080, true, &merged) == RES_AUTO && !merged);    // (the old default: Auto)
        CHECK(res_migrate(RES_MATCH, 0, 900, false, &merged) == RES_AUTO && !merged);
        CHECK(res_migrate(RES_MATCH, 900, 900, false, &merged) == RES_AUTO && !merged);  // (port size at its default after all)
        // Auto resolves to the device default
        CHECK(res_resolve(RES_AUTO, true) == RES_CONSOLE && res_resolve(RES_AUTO, false) == RES_MATCH);
        CHECK(res_resolve(RES_Q75, true) == RES_Q75 && res_resolve(RES_MATCH, true) == RES_MATCH);
        CHECK(res_migrate(1, 0, 1080, false, &merged) == L(1080) && !merged);
        CHECK(res_migrate(1, 0, 1080, true, &merged) == L(720));                   // (1x on an integrated GPU was 720 lines)
        CHECK(res_migrate(2, 0, 1080, false, &merged) == L(2160));
        CHECK(res_migrate(4, 0, 1080, false, &merged) == L(4320));
        CHECK(res_migrate(2, 0, 900, false, &merged) == L(2160));                  // (1800 lines: nearest 2160 on a log scale)
        CHECK(res_migrate(RES_MATCH, 1080, 900, false, &merged) == RES_MATCH && merged);   // (ladder_a high + match: the window)
        CHECK(res_migrate(RES_MATCH, 468, 900, false, &merged) == RES_Q50 && merged);      // (ladder_a potato: 43% of the window)
        CHECK(res_migrate(RES_MATCH, 1260, 900, false, &merged) == L(1440) && merged);     // (ladder_a ultra: supersampled)
        CHECK(res_migrate(2, 1080, 900, false, &merged) == L(2160) && merged);             // (high + 2x: 2160 lines)
        CHECK(res_migrate(RES_Q75, 1080, 900, false, &merged) == RES_Q75 && merged);
        CHECK(res_migrate(RES_DYNAMIC, 0, 1080, false, &merged) == RES_DYNAMIC && !merged);
    }
    {   // the temporal upscaler's render ratio (§1.38): window lines / ratio by the host scale, the game size kept
        ResIn in = {.win_lines = 1080, .choice = RES_CONSOLE, .ui_lines = 1080, .console = -1, .console_lines = 900, .fixed_g = -1, .ratio = 1.5};
        ResOut o;
        res_split(&in, &o);
        CHECK(o.g == -1 && NEAR(o.g_h, 900) && fabs(o.s - 0.8) < 1e-9 && NEAR(o.e, 720) && !o.clamped);   // (Quality: 1280x720)
        in.choice = RES_MATCH, in.console_lines = 1080, in.ratio = 1.7;
        res_split(&in, &o);
        CHECK(NEAR(o.e, 635) && fabs(o.s - 1 / 1.7) < 1e-9);   // (Balanced: ~1129x635)
        in.ratio = 2.0, in.choice = L(2160);   // (the choice's E does not count: the window's lines do)
        res_split(&in, &o);
        CHECK(NEAR(o.e, 540) && fabs(o.s - 0.5) < 1e-9 && NEAR(o.target, 540));
        in.ratio = 3.0, in.win_lines = 2160;
        res_split(&in, &o);
        CHECK(NEAR(o.e, 720) && fabs(o.s - 2 / 3.0) < 1e-9);   // (Ultra at a 4K window: 720 lines)
        in.ratio = 1.5, in.win_lines = 1080, in.e_budget = 600;
        res_split(&in, &o);
        CHECK(NEAR(o.e, 600) && o.clamped == RES_CLAMP_MEMORY);   // (the memory budget still caps it)
        ResIn l = {.win_lines = 1080, .choice = RES_CONSOLE, .ui_lines = 1080, .ladder = ladder_a, .n = 8, .console = 3, .fixed_g = -1, .ratio = 1.5};
        res_split(&l, &o);
        CHECK(o.g == 3 && NEAR(o.g_h, 900) && NEAR(o.e, 720) && fabs(o.s - 0.8) < 1e-9);   // (a ladder: the game size stays 1600x900)
        l.ratio = 0;
        res_split(&l, &o);
        CHECK(o.g == 3 && NEAR(o.e, 900) && fabs(o.s - 1) < 1e-9);   // (no ratio: as before)
    }
    {   // NF3 (research/no-fixed-frames-20261202.md §3): the scene scale freed from the UI scale while the UI images have a
        // scale of their own (ResIn.split): E = the choice's lines of the game area, exact; Console = min(console, window);
        // g = the console entry (the ladder a detail lever only); s = E / the scene's lines at g
        ResIn in = {.win_lines = 720, .choice = RES_CONSOLE, .ui_lines = 1080, .ladder = ladder_a, .n = 8, .console = 3, .fixed_g = -1, .split = true};
        ResOut o;
        // a 1600x900-console ladder at a 720p window, Console: 1600x900 -> 1280x720 (was 1067x600: E=600)
        res_split(&in, &o);
        CHECK(o.split && o.g == 3 && NEAR(o.e, 720) && fabs(o.s - 0.8) < 1e-9 && NEAR(o.g_w * o.s, 1280));
        in.split = false;
        res_split(&in, &o);
        CHECK(!o.split && o.g == 3 && NEAR(o.e, 600));   // (split off: §1.29 as before)
        in.split = true;
        // Auto on an integrated GPU = Console: the same 720 lines; on a 1280x800 window the 16:9 box is 720 lines too
        in.choice = RES_AUTO, in.integrated = true;
        res_split(&in, &o);
        CHECK(o.g == 3 && NEAR(o.e, 720));
        // Console on a 1080 window: the console's own 900 lines (min), s 1; on a 1440 window still 900 (not 1200)
        in.choice = RES_CONSOLE, in.win_lines = 1080;
        res_split(&in, &o);
        CHECK(o.g == 3 && NEAR(o.e, 900) && fabs(o.s - 1) < 1e-9);
        in.win_lines = 1440;
        res_split(&in, &o);
        CHECK(NEAR(o.e, 900));
        // Match display at 1440: the console entry, s 1.6 (no snap to the 1440 entry)
        in.choice = RES_MATCH;
        res_split(&in, &o);
        CHECK(o.g == 3 && NEAR(o.e, 1440) && fabs(o.s - 1.6) < 1e-9);
        // a ladder 960x540 .. 1920x1080*, 75% at a 1080 window = 810 lines exact (was the 900 entry: 83%)
        static const ResSize ladder_f[] = {{960, 540}, {1280, 720}, {1600, 900}, {1920, 1080}};
        ResIn f = {.win_lines = 1080, .choice = RES_Q75, .ui_lines = 1080, .ladder = ladder_f, .n = 4, .console = 3, .fixed_g = -1, .split = true};
        res_split(&f, &o);
        CHECK(o.g == 3 && NEAR(o.e, 810) && fabs(o.s - 0.75) < 1e-9);
        char t[96];
        res_label(RES_Q75, "75% of display", &o, t, sizeof t);
        CHECK(!strcmp(t, "75% of display (810p)"));   // (the label in lines of the game area)
        res_split_line(&f, &o, false, t, sizeof t);
        CHECK(!strcmp(t, "game 1920x1080, scene 810p, UI 1080p"));
        f.split = false;
        res_split(&f, &o);
        CHECK(o.g == 2 && NEAR(o.e, 900));   // (split off: the ladder snap, as before)
        f.split = true;
        // 50% at 720: 360 lines on the console entry (s 1/3), never below by a ladder floor
        f.win_lines = 720, f.choice = RES_Q50;
        res_split(&f, &o);
        CHECK(o.g == 3 && NEAR(o.e, 360) && fabs(o.s - 1 / 3.0) < 1e-9);
        // the detail lever (game_detail follow): the entry nearest E, the lines still exact
        f.detail_follow = true, f.win_lines = 1080, f.choice = RES_Q75;
        res_split(&f, &o);
        CHECK(o.g == 2 && NEAR(o.e, 810) && fabs(o.s - 0.9) < 1e-9);
        f.choice = RES_Q50;
        res_split(&f, &o);
        CHECK(o.g == 0 && NEAR(o.e, 540) && fabs(o.s - 1) < 1e-9);
        f.choice = L(2160);   // (above the top: the top entry, s 2)
        res_split(&f, &o);
        CHECK(o.g == 3 && NEAR(o.e, 2160) && fabs(o.s - 2) < 1e-9);
        f.detail_follow = false;
        // a restart-class lock (fixed_g): the locked entry, the lines still exact
        f.fixed_g = 2, f.choice = RES_Q75;
        res_split(&f, &o);
        CHECK(o.g == 2 && NEAR(o.e, 810));
        f.fixed_g = -1;
        // a one-entry 1920x1080* ladder with a 1536x864 scene (GFXHOST_SCENE_LINES 864):
        // Match at 720 = 720 scene lines (s 720 / 864; was 576), Console at 1080 = 864 (s 1), at 720 = 720
        static const ResSize ladder_t[] = {{1920, 1080}};
        ResIn c = {.win_lines = 720, .choice = RES_MATCH, .ui_lines = 1080, .ladder = ladder_t, .n = 1, .console = 0, .fixed_g = -1, .split = true, .scene_lines = 864};
        res_split(&c, &o);
        CHECK(o.g == 0 && NEAR(o.ref_h, 864) && NEAR(o.e, 720) && NEAR(1536 * o.s, 1280));
        c.choice = RES_CONSOLE, c.win_lines = 1080;
        res_split(&c, &o);
        CHECK(NEAR(o.e, 864) && fabs(o.s - 1) < 1e-9);
        c.win_lines = 720;
        res_split(&c, &o);
        CHECK(NEAR(o.e, 720));
        c.split = false;   // (scene lines are read only with the split on)
        res_split(&c, &o);
        CHECK(NEAR(o.ref_h, 1080) && NEAR(o.e, 720) && fabs(o.s - 720 / 1080.0) < 1e-9);
        // no ladder (console 1080, scene 810), 75% at 720: 540 scene lines
        ResIn b = {.win_lines = 720, .choice = RES_Q75, .ui_lines = 1080, .console = -1, .console_lines = 1080, .fixed_g = -1, .split = true, .scene_lines = 810};
        res_split(&b, &o);
        CHECK(o.g == -1 && NEAR(o.e, 540) && fabs(o.s - 540 / 810.0) < 1e-9);
        // no ladder, console 900, at a 720 window Console: 720 (was 600)
        ResIn e = {.win_lines = 720, .choice = RES_CONSOLE, .ui_lines = 1080, .console = -1, .console_lines = 900, .fixed_g = -1, .split = true};
        res_split(&e, &o);
        CHECK(NEAR(o.e, 720) && fabs(o.s - 0.8) < 1e-9);
        // the temporal render ratio and the clamps keep working on the split's reference lines
        c.split = true, c.choice = RES_MATCH, c.win_lines = 1080, c.ratio = 1.5;
        res_split(&c, &o);
        CHECK(NEAR(o.e, 720) && fabs(o.s - 720 / 864.0) < 1e-9);
        c.ratio = 0, c.e_budget = 600;
        res_split(&c, &o);
        CHECK(NEAR(o.e, 600) && o.clamped == RES_CLAMP_MEMORY);
        c.e_budget = 0, c.s_cap = 1.0, c.choice = L(2160);
        res_split(&c, &o);
        CHECK(o.clamped == RES_CLAMP_LIMIT && fabs(o.s - 1) < 1e-9 && NEAR(o.e, 864));
    }
    if (!fails) printf("PASS: render-scale model - %d checks: split E = g x s (T1-T5, T8-T10, T15, T16, T18, T20), ladder nearest, drops, labels, parse, migration, temporal render ratio, NF3 split scene scale\n", checks);
    return fails != 0;
}
