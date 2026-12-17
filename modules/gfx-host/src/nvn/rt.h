// gfx-host: ray tracing, the core side (rt.c: settings, the scene table, the public calls of gfxhost_rt.h); the Vulkan
// side is vulkan/exec_rt.c. research/rt-hooks-design-20261201.md.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "../../include/gfxhost_rt.h"

// NXGLUE_RT: 0 off, 1 on, 2 force (skip the speed gate); the port's gfxhost_rt_set value unless the environment sets it
int gfxhost__rt_mode(void);
// NXGLUE_DEBUG_TEST=rt_view: off (0) none, distance (1) hit distance, check (2) check classes (live)
int gfxhost__rt_view(void);
// NXGLUE_DEBUG_TEST=rt_mem: the budget in MB (64 .. 4096; default 256)
uint32_t gfxhost__rt_mem_mb(void);
// the Vulkan side's facts (exec_rt.c): level, probe figure, active; and its last frame's statistics
void gfxhost__rt_set_caps(uint32_t level, float mrays, bool active);
void gfxhost__rt_set_stats(const GfxhostRtStats *s);
// the menu row is offered: level OK or UNTESTED
bool gfxhost__rt_offered(void);
// the speed gate: million rays a second at or above which the level is OK (rt.c; probe in exec_rt.c)
#define GFXHOST_RT_PROBE_OK_MRAYS 400.0f
// parse one probe cache line "<vendor> <device> <driver> <mrays>" (tests/core): true and *mrays when it matches the ids
bool gfxhost__rt_probe_line(const char *line, uint32_t vendor, uint32_t device, uint32_t driver, float *mrays);
// the scene table's lines (gfxhost_rt_set_scene): a line's form is checked; returns 1 taken, 0 not
int gfxhost__rt_scene_line(const char *line);
