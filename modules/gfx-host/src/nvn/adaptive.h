// gfx-host: Adaptive performance, the arbiter between the two levers (CONTRACTS §1.33).
// Internal: no public call, no ABI.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ADAPTIVE_OFF 0
#define ADAPTIVE_RESOLUTION 1   // Favor resolution: the frame rate goes down to its comfort floor first
#define ADAPTIVE_FRAMERATE 2    // Favor frame rate (default): the render scale goes down to its floor first

#define ADAPTIVE_LEVER_SCALE 1u
#define ADAPTIVE_LEVER_FPS 2u

#define ADAPTIVE_SETTLE_S 1.0     // after any move, no lever is judged (pipelines, clocks, history)
#define ADAPTIVE_HANDOVER_S 1.5   // the first lever at its floor this long, still over budget, before the second moves
#define ADAPTIVE_RES_FALLBACK_S 4.0  // Favor resolution: GPU over this long with no rung move, the scale may go down
#define ADAPTIVE_CROSS_S 5.0      // no raise of one lever within this of a move of the other
#define ADAPTIVE_PUMP_REV 4       // more direction reversals than this in ADAPTIVE_PUMP_S: frozen for ADAPTIVE_PUMP_S
#define ADAPTIVE_PUMP_S 300.0
#define ADAPTIVE_RUNG_UP_FIT 0.8  // a rung raise: the predicted G + W under this share of the faster period
#define ADAPTIVE_COMFORT_HZ 30.0  // the frame-rate lever's comfort floor (or native, when that is lower)

int adaptive_mode(void);                 // the row in effect (ADAPTIVE_*): the setting, or a test override
uint32_t adaptive_levers(void);          // GFXHOST_ADAPTIVE_LEVERS (port default; library default: fps)
bool adaptive_scale_lever(void);         // the scale lever may move: a Favor mode, lever enabled, no game scaler
bool adaptive_fps_lever(void);           // the frame-rate lever may move: a Favor mode, render skip off
// (HOST_ABI 46) an outside renderer that does not render at the hint size (no GFXHOST_VK_EXTERNAL_F_SCALES): the
// scale lever is held (its frames would not follow it); the frame-rate lever is unchanged
void adaptive_ext_hold(bool held);
bool adaptive_game_scaler(void);         // the game's own dynamic resolution is on (the scale lever is off then)

// The scale side (render thread, output_scale.c): one call per decision window (0.5 s)
void adaptive_scale_publish(double now, bool have_gpu, bool over, double gw_ms, double factor, bool at_floor,
                            double pred_floor_gw_ms);
bool adaptive_scale_may_down(double now);
bool adaptive_scale_may_up(double now);
// The frame-rate side (game thread, fps_target.c): every frame while auto runs a ladder
void adaptive_fps_publish(bool can_lower_to_comfort);
bool adaptive_fps_may_down(double now, double rate, double next_rate);
bool adaptive_fps_may_up(double now, double up_rate);

// A lever moved (either thread): settle, the pump guard, the log
void adaptive_note_move(uint32_t lever, double now, double from, double to, const char *why);
void adaptive_note_spent(double now);         // the lowest rung and frames still late: one note a session
double adaptive_last_move(uint32_t lever);   // s (-1e9: never)
double adaptive_period_ms(void);             // the paced period the scale budgets against (60 Hz when not paced)
void adaptive_rate_publish(double rate_hz);  // fps_target: the rate presents are paced at (0: not paced)

void adaptive_label(int32_t choice, const char *base, char *out, size_t n);   // the menu row's value text
void adaptive_hud_text(char *out, size_t n);                                  // the full HUD's line ("" when Off)

void adaptive_test_mode(int mode);       // tests: override the row (-1: back to the setting)
void adaptive_test_levers(uint32_t levers);   // tests: override the levers (0: back to the setting)
void adaptive_test_reset(void);
