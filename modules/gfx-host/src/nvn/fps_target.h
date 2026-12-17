// gfx-host: the frame-rate pacer (fps_target, CONTRACTS §1.22; gfxhost_entry.h gfxhost_frame_rate_declare)
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "gfxhost_entry.h"

// the [video] list's fps_target values (src/settings/settings.tsv)
#define GFXHOST_FPS_AUTO 0
#define GFXHOST_FPS_NATIVE 1
#define GFXHOST_FPS_UNLOCKED 2
#define GFXHOST_FPS_60 60
#define GFXHOST_FPS_120 120
// (any other value >= 3 is a fixed rate in fps: 30, 40, 45, 60 and 120 are the choices; where the library does not
// pace, they cap the presents: settings_video.c gfxhost__fps_cap_wait)

#define GFXHOST_FR_RUNGS 16
#define GFXHOST_FR_FLOOR_HZ 20.0      // auto's lowest rung below native (a time-based or catch-up port)
#define GFXHOST_FR_VRR_MARGIN_HZ 3.0  // with VRR: the top rung is the refresh less this (stays inside the range)

void gfxhost__fr_declare(const GfxhostFrameRate *d);
bool gfxhost__fr_active(void);      // the port declared GFXHOST_FR_LIBRARY_PACES: the library paces, the row shows
bool gfxhost__fr_locked(void);      // the port's class allows native only (the fixed rates cap the presents instead)
bool gfxhost__fr_merged(void);      // active and not locked: the pacer paces by this row (no present cap)
// a fixed-rate choice is offered only up to the display's refresh (auto / native / unlocked always; every choice
// before the first present or while the refresh is not known): the menu skips the others. Not merged: native and
// unlocked are not offered (no pacer: auto is no cap)
bool gfxhost__fr_offered(int32_t choice);
void gfxhost__fr_reset(void);       // tests: undeclared, nothing learned
bool gfxhost__catchup_allowed(void); // gfxhost_catchup_allowed (gfxhost_entry.h): extra catch-up ticks allowed now

// auto's ladder, highest first: the display's even divisors (refresh / k) from the class's ceiling down to its floor,
// native inserted where it falls between two; with VRR, steps of about 0.8x from refresh - 3 Hz. Returns the count.
int gfxhost__fr_ladder(double refresh_hz, bool vrr, double native_hz, bool above, bool below, uint32_t fps_max,
                       double *out, int cap);
// the same with the panel's VRR range (0: not known): the top rung is min(refresh, max) - 3 Hz, and a range without
// low-frame-rate compensation (max < 2 x min) has no VRR rung under min
int gfxhost__fr_ladder_range(double refresh_hz, bool vrr, double vrr_min, double vrr_max, double native_hz, bool above,
                             bool below, uint32_t fps_max, double *out, int cap);
// VRR detection's result (device.c fr_pace, vrr.c): the range the next ladder uses, and one line the menu shows under
// the Frame rate row ("VRR on: DP-2 48-144 Hz (drm)"); gfxhost__fr_vrr_text is false before the first probe
void gfxhost__fr_vrr_range(double min_hz, double max_hz);
void gfxhost__fr_vrr_publish(const char *line);
bool gfxhost__fr_vrr_text(char *out, size_t n);

// The game thread, once per present (device.c present_hooks; refresh_hz < 1: not known, paced as 60): returns the time the present should wait until
// (0: no wait); then gfxhost__fr_waited with the time the wait ended.
uint64_t gfxhost__fr_frame(uint64_t now, double refresh_hz, bool vrr, uint32_t game_interval, int32_t setting);
void gfxhost__fr_waited(uint64_t now);

// the menu's value text for a choice: "Auto (72 of 144 Hz)", "Native (30)" (base: the static label)
void gfxhost__fr_label(int32_t choice, const char *base, char *out, size_t n);
int gfxhost__fr_rungs(void);        // auto's ladder length (1: the rate cannot move)
double gfxhost__fr_refresh_now(void);  // the display's refresh rate (Hz; 0: not known yet)
double gfxhost__fr_rate_now(void);  // the rate presents are paced at now (Hz; 0: unpaced, or before the first frame)
