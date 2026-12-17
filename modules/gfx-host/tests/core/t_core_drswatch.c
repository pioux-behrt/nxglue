// SPDX-License-Identifier: MIT
// the scene size watch's step (drs_watch.h): first size, hold, moved vs other target, gaps, flicker; the lever registry (gfxhost_drs.h)
#include <stdio.h>
#include <string.h>
#include "drs_watch.h"
#include "host.h"
#include "gfxhost_drs.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static int run(GfxhostDrsWatch *d, uint32_t w, uint32_t h, uint64_t *f, uint32_t frames, char *last, int *nlines) {
    int got = 0;
    for (uint32_t i = 0; i < frames; i++) {
        char l[192];
        int r = gfxhost__drs_step(d, w, h, (*f)++, l, sizeof l);
        if (r) got = r, (*nlines)++, strcpy(last, l);
    }
    return got;
}

// ---- the lever registry (include/gfxhost_drs.h, CONTRACTS §1.46), through a test settings table
static const char *t_fast, *t_dyn;
static const char *t_setting(void *hc, const char *k) {
    (void)hc;
    return !strcmp(k, "GFXHOST_FAST_GPU_TIME") ? t_fast : !strcmp(k, "NXGLUE_GAME_DYNAMIC_RESOLUTION") ? t_dyn : NULL;
}
static int applied, applied_off;
static void t_apply(void *ctx, bool off) { (void)ctx; applied++, applied_off = off; }
static void levers(void) {
    gfxhost__host.setting = t_setting;
    char l[256];
    const char *why = NULL;
    // nothing registered, nothing set: on, nothing holds it
    gfxhost__drs_reset_for_test();
    gfxhost__drs_start_line(l, sizeof l);
    CHECK(!strcmp(l, "[drs] game DRS: on, lever none (game_dynamic_resolution=0 but no port hook and no lever setting: nothing holds it)\n"), "none: %s", l);
    CHECK(gfxhost__drs_fast_gpu_div(&why) == 1, "none: real time");
    // the deprecated fallback: FAST_GPU_TIME without a lever
    gfxhost__drs_reset_for_test(), t_fast = "256";
    gfxhost__drs_start_line(l, sizeof l);
    CHECK(!strcmp(l, "[drs] game DRS: off, lever gpu_timer (deprecated: no port hook; GFXHOST_FAST_GPU_TIME=256)\n"), "fallback: %s", l);
    CHECK(gfxhost__drs_fast_gpu_div(&why) == 256 && strstr(why, "DEPRECATED"), "fallback div: %s", why);
    // arguments
    GfxhostGameDrsLever bad = {sizeof bad, 0, "x", NULL, NULL};
    CHECK(gfxhost_game_drs_lever(NULL) == GFXHOST_E_INVALID, "NULL");
    CHECK(gfxhost_game_drs_lever(&bad) == GFXHOST_E_INVALID, "apply NULL without GPU_TIMER");
    bad.apply = t_apply, bad.size = 8;
    CHECK(gfxhost_game_drs_lever(&bad) == GFXHOST_E_INVALID, "size");
    bad.size = sizeof bad, bad.name = "";
    CHECK(gfxhost_game_drs_lever(&bad) == GFXHOST_E_INVALID, "empty name");
    bad.name = "x", bad.flags = 4;
    CHECK(gfxhost_game_drs_lever(&bad) == GFXHOST_E_INVALID, "unknown flag");
    CHECK(gfxhost__drs_lever(NULL) == GFXHOST__DRS_LEVER_NONE, "nothing registered after bad calls");
    // a hook registered before the instance: applied at the settle, once; the counters tell the truth
    gfxhost__drs_reset_for_test();   // (the fallback div above settled it)
    GfxhostGameDrsLever hook = {sizeof hook, 0, "test_hold", t_apply, NULL};
    CHECK(gfxhost_game_drs_lever(&hook) == GFXHOST_OK && applied == 0, "registered, not applied yet");
    CHECK(gfxhost_game_drs_lever(&hook) == GFXHOST_E_BUSY, "second: busy");
    gfxhost__drs_settle(), gfxhost__drs_settle();
    CHECK(applied == 1 && applied_off == 1, "applied once, off: %d %d", applied, applied_off);
    CHECK(gfxhost__drs_fast_gpu_div(&why) == 1, "hook: real time although FAST_GPU_TIME=256");
    gfxhost__drs_start_line(l, sizeof l);
    CHECK(!strcmp(l, "[drs] game DRS: off, lever port_hook (test_hold)\n"), "hook: %s", l);
    // the cached setting: a change after the settle waits for the next start
    t_dyn = "1";
    CHECK(gfxhost_game_drs_off(), "cached off");
    // a GPU_TIMER lever, game DRS on, registered after the settle (no apply here): real time
    gfxhost__drs_reset_for_test(), t_dyn = "1", t_fast = NULL, applied = 0;
    gfxhost__drs_settle();
    GfxhostGameDrsLever gt = {sizeof gt, GFXHOST_GAME_DRS_LEVER_GPU_TIMER, "test_timer", NULL, NULL};
    CHECK(gfxhost_game_drs_lever(&gt) == GFXHOST_OK && gfxhost__drs_lever(NULL) == GFXHOST__DRS_LEVER_GPU_TIMER, "gpu timer lever");
    CHECK(!gfxhost_game_drs_off() && gfxhost__drs_fast_gpu_div(&why) == 1, "on: real time");
    gfxhost__drs_start_line(l, sizeof l);
    CHECK(!strcmp(l, "[drs] game DRS: on, lever port_hook (test_timer: gpu_timer 256, released: game_dynamic_resolution=1)\n"), "timer on: %s", l);
    // ... and off: the setting's factor, else 256
    gfxhost__drs_reset_for_test(), t_dyn = NULL;
    CHECK(gfxhost_game_drs_lever(&gt) == GFXHOST_OK && gfxhost__drs_fast_gpu_div(&why) == 256, "timer off: 256");
    gfxhost__drs_reset_for_test(), t_fast = "64";
    CHECK(gfxhost_game_drs_lever(&gt) == GFXHOST_OK && gfxhost__drs_fast_gpu_div(&why) == 64, "timer off: the setting's factor");
    gfxhost__drs_start_line(l, sizeof l);
    CHECK(!strcmp(l, "[drs] game DRS: off, lever port_hook (test_timer: gpu_timer 64)\n"), "timer off: %s", l);
    // a GPU_FROZEN lever: no division; the counters frozen with game DRS off only; never with GPU_TIMER
    gfxhost__drs_reset_for_test(), t_dyn = NULL, t_fast = NULL;
    GfxhostGameDrsLever gz = {sizeof gz, GFXHOST_GAME_DRS_LEVER_GPU_FROZEN, "test_frozen", NULL, NULL};
    CHECK(gfxhost_game_drs_lever(&gz) == GFXHOST_OK && gfxhost__drs_lever(NULL) == GFXHOST__DRS_LEVER_GPU_FROZEN, "frozen lever");
    CHECK(gfxhost__drs_fast_gpu_div(&why) == 1 && gfxhost__drs_counter_frozen(), "frozen off: no division, frozen");
    gfxhost__drs_start_line(l, sizeof l);
    CHECK(!strcmp(l, "[drs] game DRS: off, lever port_hook (test_frozen: gpu_frozen)\n"), "frozen off: %s", l);
    gfxhost__drs_reset_for_test(), t_dyn = "1";
    CHECK(gfxhost_game_drs_lever(&gz) == GFXHOST_OK && !gfxhost__drs_counter_frozen(), "frozen on: real time");
    gfxhost__drs_reset_for_test(), t_dyn = NULL;
    GfxhostGameDrsLever both = {sizeof both, GFXHOST_GAME_DRS_LEVER_GPU_FROZEN | GFXHOST_GAME_DRS_LEVER_GPU_TIMER, "both", NULL, NULL};
    CHECK(gfxhost_game_drs_lever(&both) == GFXHOST_E_INVALID, "both counter flags");
    // a hook registered after the settle with game DRS on: applied at once with off = false
    gfxhost__drs_reset_for_test(), t_dyn = "1", t_fast = NULL, applied = 0;
    gfxhost__drs_settle();
    CHECK(gfxhost_game_drs_lever(&hook) == GFXHOST_OK && applied == 1 && applied_off == 0, "late hook, on: %d %d", applied, applied_off);
    gfxhost__drs_reset_for_test(), t_dyn = NULL;
}

int main(void) {
    GfxhostDrsWatch d = {.game_drs_off = true, .lever = "gpu_timer"};
    uint64_t f = 100;
    char l[192] = "";
    int n = 0;
    // 29 frames: not yet; the 30th: the first size, dated at its first frame
    CHECK(run(&d, 1920, 1080, &f, GFXHOST__DRS_HOLD - 1, l, &n) == 0 && n == 0, "first size before the hold");
    CHECK(run(&d, 1920, 1080, &f, 1, l, &n) == GFXHOST_DRS_FIRST, "first size");
    CHECK(!strcmp(l, "[drs] scene size 1920x1080 at frame 100 (game DRS off, lever gpu_timer)\n"), "first line: %s", l);
    // a scene-less frame (0x0, small) changes nothing
    CHECK(run(&d, 0, 0, &f, 50, l, &n) == 0 && run(&d, 128, 72, &f, 50, l, &n) == 0 && n == 1, "gaps");
    // a short excursion (10 frames) is a cut, not a change
    CHECK(run(&d, 960, 540, &f, 10, l, &n) == 0 && run(&d, 1920, 1080, &f, 5, l, &n) == 0 && n == 1, "short excursion");
    // the excursion's count restarts after a frame back at the size in effect
    CHECK(run(&d, 960, 540, &f, GFXHOST__DRS_HOLD - 1, l, &n) == 0 && n == 1, "restart after return");
    // Wonder's shrink: same shape -> moved
    uint64_t at = f;
    CHECK(run(&d, 1408, 792, &f, GFXHOST__DRS_HOLD, l, &n) == GFXHOST_DRS_CHANGE, "moved change");
    char want[192];
    snprintf(want, sizeof want, "[drs] scene size change 1920x1080 -> 1408x792 at frame %llu (game DRS off, lever gpu_timer): moved\n",
             (unsigned long long)at);
    CHECK(!strcmp(l, want), "moved line: %s", l);
    CHECK(d.changes == 1 && d.moves == 1, "counts %u %u", d.changes, d.moves);
    // another shape: other target, not a move
    CHECK(run(&d, 1024, 1024, &f, GFXHOST__DRS_HOLD, l, &n) == GFXHOST_DRS_CHANGE && strstr(l, ": other target\n"), "other: %s", l);
    CHECK(d.changes == 2 && d.moves == 1, "counts %u %u", d.changes, d.moves);
    // flicker between two new sizes never settles
    for (int i = 0; i < 40; i++) run(&d, i & 1 ? 1600 : 1664, i & 1 ? 900 : 936, &f, 5, l, &n);
    CHECK(d.changes == 2, "flicker counted %u", d.changes);
    // game DRS on, no lever
    GfxhostDrsWatch e = {.lever = "none"};
    run(&e, 1280, 720, &f, GFXHOST__DRS_HOLD, l, &n);
    run(&e, 1152, 648, &f, GFXHOST__DRS_HOLD, l, &n);
    CHECK(strstr(l, "(game DRS on, lever none): moved") != NULL, "on line: %s", l);
    CHECK(gfxhost__drs_same_shape(1920, 1080, 1728, 972) && gfxhost__drs_same_shape(1920, 1080, 1696, 954) &&
          !gfxhost__drs_same_shape(1920, 1080, 1440, 1080), "shapes");
    // the first size a smaller view of a larger image of the same shape (an arm64 board run, drsdet-g01): moved before the first size
    GfxhostDrsWatch g = {.game_drs_off = true, .lever = "gpu_timer"};
    uint64_t g0 = f;
    CHECK(run(&g, 1408, 792, &f, GFXHOST__DRS_HOLD, l, &n) == GFXHOST_DRS_FIRST, "first (view)");
    CHECK(gfxhost__drs_first_image(&g, 1408, 792, l, 192) == GFXHOST_DRS_NONE && g.changes == 0, "own image: none");
    CHECK(gfxhost__drs_first_image(&g, 2048, 2048, l, 192) == GFXHOST_DRS_NONE && g.changes == 0, "other shape: none");
    CHECK(gfxhost__drs_first_image(&g, 1920, 1080, l, 192) == GFXHOST_DRS_CHANGE && g.changes == 1 && g.moves == 1, "image: moved");
    snprintf(want, sizeof want, "[drs] scene size change 1920x1080 -> 1408x792 at frame %llu (game DRS off, lever gpu_timer; before the "
             "first size: its image's size): moved\n", (unsigned long long)g0);
    CHECK(!strcmp(l, want), "image line: %s", l);
    GfxhostDrsWatch z = {0};
    CHECK(gfxhost__drs_first_image(&z, 1920, 1080, l, 192) == GFXHOST_DRS_NONE, "no first size: none");
    levers();
    if (fails) { printf("t_core_drswatch: %d FAIL\n", fails); return 1; }
    printf("PASS t_core_drswatch\n");
    return 0;
}
