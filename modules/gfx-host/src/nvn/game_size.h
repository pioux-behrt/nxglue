// SPDX-License-Identifier: MIT
// The game render size state (game_size.c, CONTRACTS §1.29): the core's side of gfxhost_game_size_pick / _gen.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "res_model.h"

enum { GS_APPLY_LIVE = 0, GS_APPLY_LOAD = 1, GS_APPLY_RESTART = 2 };
// output_scale(): the split for this frame (publishes the game size; bumps the generation when it changes)
void gfxhost__gs_frame(int32_t choice, double win_lines, double shape, ResOut *o);
// the menu: the split a choice would give at the last window (false: no frame yet); *pending: a restart-class game
// size change waits; split: the cursor line (NULL: none)
bool gfxhost__gs_eval(int32_t choice, ResOut *o, bool *pending, char *split, int n);
int gfxhost__gs_ladder(void);              // the ladder's entries (0: none)
bool gfxhost__gs_game_wh(uint32_t *w, uint32_t *h);   // the game size in effect (false: no ladder); textures.c's UI group
double gfxhost__gs_console_lines(void);
bool gfxhost__gs_restart_class(void);
// textures.c: a scalable target of guest size w x h was made (bytes > 0) or freed (bytes < 0); unit = its bytes at
// allocation scale 1 (bytes / (ax x ay)), the input of the "at 1080 lines" projection and the memory budget
void gfxhost__gs_note_target(uint32_t w, uint32_t h, int64_t bytes, int64_t unit);
uint64_t gfxhost__gs_scalable_bytes_1080(double g_h);   // the scalable targets' bytes at E = 1080 for game size g_h lines (0: none)
uint64_t gfxhost__gs_scalable_bytes(void);
void gfxhost__gs_test_reset(void);
// public (include/gfxhost_next.h)
uint32_t gfxhost_game_size_pick(uint32_t req_w, uint32_t req_h, uint32_t *w, uint32_t *h);
uint32_t gfxhost_game_size_gen(void);
double gfxhost__gs_s_ui(void);   // the last frame's UI scale s_ui (window lines / UI lines; 0: no frame yet); exec_split.c's log
void gfxhost__gs_scalable_max(uint32_t *w, uint32_t *h);   // the largest scalable target's guest size seen (0: none)
int gfxhost__sv_scene_drop_off(void);   // (settings_video.c: [video] scene_drop off)
int gfxhost__sv_game_detail_follow(void);   // (settings_video.c: [video] game_detail follow; NF3)
bool gfxhost__gs_split(void);   // the NF3 split model is on (the UI images have a scale of their own; game_detail offered)
bool gfxhost__res_offered(int32_t v, int32_t cur);                 // menu: the choice is offered (cur: the stored value)
void gfxhost__res_label(int32_t v, const char *base, char *out, int n);   // menu: "Console (900p)", "2160p -> 1080p (memory)"
bool gfxhost__res_cursor_line(int32_t v, char *out, int n);        // menu: "game 1920x1080, host x1.33, UI 1440p"
