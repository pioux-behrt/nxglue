// gfx-host: ray-tracing hooks, T1 infrastructure (CONTRACTS section 1.41, HOST_ABI 34, a minor step: new calls only;
// design research/rt-hooks-design-20261201.md). Off by default; with it off nothing is captured or allocated and the
// device is the one of before (the ray-query extensions are asked for only when the setting is on for the run).
// What P1 provides: the capability level (extensions plus a one-time speed probe, cached per device and driver), the
// capture of the scene's opaque triangle draws (a vertex-shader variant that stores each vertex's final clip position),
// one bottom-level structure per mesh refitted each frame, a top-level structure rebuilt each frame, statistics, and a
// debug view (NXGLUE_DEBUG_TEST=rt_view: hit distance / the check of traced depth against the game's depth). The effects (AO, sun
// shadows: P2) and the port scene descriptor's use come later; their calls exist now so ports can bind them once.
// Settings: NXGLUE_RT (off | on | force: force skips the speed gate), NXGLUE_DEBUG_TEST=rt_view, NXGLUE_DEBUG_TEST=rt_mem, NXGLUE_DEBUG_LOG=rt_log.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "gfxhost_menu.h"
#ifndef GFXHOST_E_INVALID
#define GFXHOST_E_INVALID         0x100u  // (gfxhost_next.h)
#endif

#ifdef __cplusplus
extern "C" {
#endif

// capability levels (GfxhostRtCaps.level)
#define GFXHOST_RT_NONE      0u   // no ray queries on this device (or no Vulkan backend): rows hidden, every rt action a plain draw
#define GFXHOST_RT_SLOW      1u   // listed, but the speed probe measured too few rays a second (traversal without RT
                                  // hardware): rows hidden; NXGLUE_RT=force still runs it
#define GFXHOST_RT_OK        2u   // listed and fast enough
#define GFXHOST_RT_UNTESTED  3u   // listed, not probed yet on this device and driver: the row is offered; the first run
                                  // with it on probes (about 3 frames) and caches the result
// tiers (GfxhostRtCaps.tiers, GfxhostRtParams.tiers)
#define GFXHOST_RT_TIER_STRUCT 1u   // capture + acceleration structures (P1)
#define GFXHOST_RT_TIER_AO     2u   // T1a ambient occlusion (P2)
#define GFXHOST_RT_TIER_SHADOW 4u   // T1b sun shadows (P2)

typedef struct GfxhostRtCaps {
    uint32_t size;          // sizeof(GfxhostRtCaps)
    uint32_t level;         // GFXHOST_RT_NONE .. _UNTESTED
    uint32_t tiers;         // the tiers this build and device allow (GFXHOST_RT_TIER_*)
    uint32_t active;        // 1: ray tracing runs this session (the setting on, the device made with ray queries)
    float mrays;            // the probe's figure, million rays a second (0: not probed)
    uint32_t mem_mb;        // the memory budget the structures may use (NXGLUE_DEBUG_TEST=rt_mem, else 256)
} GfxhostRtCaps;

typedef struct GfxhostRtParams {
    uint32_t size;          // sizeof(GfxhostRtParams)
    uint32_t enabled;       // 0 off (default), 1 on: applies on restart (the device's extensions)
    uint32_t tiers;         // GFXHOST_RT_TIER_* wanted (P1: STRUCT only)
    uint32_t view;          // debug view: 0 none, 1 hit distance, 2 check classes (live)
} GfxhostRtParams;

typedef struct GfxhostRtStats {
    uint32_t size;          // sizeof(GfxhostRtStats)
    uint32_t frames;        // frames with structures built
    uint32_t meshes;        // meshes in the last frame's top-level structure
    uint32_t triangles, vertices;   // ... their triangles and captured vertices
    uint32_t draws_captured, draws_left_out;   // the last frame's scene draws
    uint32_t built, refitted, waiting;          // bottom-level structures: built from nothing, refitted, over the budget
    uint32_t table;         // meshes kept (seen in the last 240 frames)
    uint64_t as_bytes;      // bottom-level structures' bytes in use
    float check_exact, check_close, check_off, check_miss;   // the last check's pixel shares (0..1) of non-sky pixels
} GfxhostRtStats;

// The level, tiers and budget. Returns 0, or GFXHOST_E_INVALID (NULL out or a size below the first fields).
GFXHOST_SO_EXPORT uint32_t gfxhost_rt_caps(struct GfxhostInstance *inst, GfxhostRtCaps *out);
// The port's scene descriptor table (text, one line each; '#' comments): `unit <metres per unit>`, `camera <stage>
// <slot> <view offset> <projection offset> <row|col>`, `gbuffer ...`, `light ...` (research/rt-hooks-design 2.2).
// P1 keeps the lines and checks their form; P2 uses unit and camera. Returns the lines taken.
GFXHOST_SO_EXPORT uint32_t gfxhost_rt_set_scene(struct GfxhostInstance *inst, const char *text);
// The player's settings (the port's saved values; NXGLUE_RT / NXGLUE_DEBUG_TEST=rt_view in the environment win). enabled
// applies at the next start; view live. Returns 0 or GFXHOST_E_INVALID.
GFXHOST_SO_EXPORT uint32_t gfxhost_rt_set(struct GfxhostInstance *inst, const GfxhostRtParams *p);
GFXHOST_SO_EXPORT uint32_t gfxhost_rt_get(struct GfxhostInstance *inst, GfxhostRtParams *out);
// The Ray tracing block's rows (at most cap): 0 when the level is NONE or SLOW (hidden: not emitted). P1: one TOGGLE
// "Ray tracing" (restart; get / set the library's, apply NULL: a port that persists sets its own and saves
// gfxhost_rt_get().enabled). The rows' strings live for the process.
GFXHOST_SO_EXPORT uint32_t gfxhost_rt_rows(struct GfxhostInstance *inst, GfxhostMenuRow *rows, uint32_t cap);
// The last frame's figures. Returns 0 or GFXHOST_E_INVALID.
GFXHOST_SO_EXPORT uint32_t gfxhost_rt_stats(struct GfxhostInstance *inst, GfxhostRtStats *out);

#ifdef __cplusplus
}
#endif
