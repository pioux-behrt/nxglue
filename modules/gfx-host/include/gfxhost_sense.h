// gfx-host: sense aid (CONTRACTS §1.43, r79 PROPOSED, HOST_ABI 35: new calls only). A port that can find hidden
// things in its game (collectibles, puzzle spots: Korok seeds, moons, gems, stars) hands the library a target list and
// the game camera once a frame; the library shows them by the player's Sense aid setting (Accessibility page, row
// sense_aid, NXGLUE_SENSE): off (default: nothing drawn, nothing made on the GPU), chime (a warm-cold compass at the
// top centre of the game's viewport: one glow that sits at the nearest target's bearing, colder blue far, warm
// amber, hot white-gold near, pulsing faster as it warms; the port is told when to play a chime), markers (the
// compass plus a glow over each target in view, sized and faded by distance, and a small pip on the viewport's edge
// for each target out of view), view (level 3, the full sense view post-pass: not built yet; until then = markers).
// The look is the library's own (round glows drawn at run time; no game art); colour, strength and range are
// profile values (NXGLUE_DEBUG_TEST=sense_color, NXGLUE_DEBUG_TUNE=sense_alpha, NXGLUE_DEBUG_TUNE=sense_range). Drawn in the UI layer over the game
// image, under the port's HUD layers (gfxhost_hud.h), the debug HUD, the notices and the menu. Includable next to
// gfxhost.h or gfxhost_next.h. Built into the core (libgfxhost.a / libgfxhost.so.0); the B2 library does not have it.
//
// Every call: any thread, any time (inst may be NULL: the sense aid is the process's). The calls copy what they are
// given and return without waiting for the render thread. Results: 0 (GFXHOST_OK), GFXHOST_E_INVALID (0x100: NULL
// where a value is needed, a wrong size, a non-finite number).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#if defined(__GNUC__) && !defined(_WIN32)
#  define GFXHOST_SO_EXPORT __attribute__((visibility("default")))
#else
#  define GFXHOST_SO_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct GfxhostInstance;

#define GFXHOST_SENSE_OFF     0u
#define GFXHOST_SENSE_CHIME   1u
#define GFXHOST_SENSE_MARKERS 2u
#define GFXHOST_SENSE_VIEW    3u

#define GFXHOST_SENSE_TARGETS 64u      // targets a frame (more are cut: the nearest are kept)

// One thing to sense, in the game's world units
typedef struct GfxhostSenseTarget {
    uint32_t size;                   // sizeof(GfxhostSenseTarget): every element's (the array's stride)
    uint32_t kind;                   // the port's own number (0 = plain); not drawn yet, kept for later looks
    float pos[3];                    // world position (x, y, z)
    float radius;                    // world size of the thing (0: a point); the marker is at least this big on screen
} GfxhostSenseTarget;

// The game camera of the frame the targets belong to
typedef struct GfxhostSenseView {
    uint32_t size;                   // sizeof(GfxhostSenseView)
    uint32_t flags;                  // GFXHOST_SENSE_VIEW_*
    float view_proj[16];             // world -> clip, column-major (clip = view_proj * (x, y, z, 1)); NDC x right, y up
                                     // (y down with GFXHOST_SENSE_VIEW_Y_DOWN), visible when w > 0 and |x|, |y| <= w
    float eye[3];                    // the camera position, world units
    float fwd[3];                    // the camera's forward direction (any length > 0)
    float up[3];                     // the world's up direction (any length > 0): the compass turns about it
} GfxhostSenseView;
#define GFXHOST_SENSE_VIEW_Y_DOWN 1u // NDC y points down (Vulkan-style clip space)

#define GFXHOST_SENSE_CUE_CHIME 1u   // *cue: the nearest target came one warmth step closer: play a chime now

// The player's level now (GFXHOST_SENSE_*). A port may skip its scan of the game's objects while it is OFF.
GFXHOST_SO_EXPORT uint32_t gfxhost_sense_level(struct GfxhostInstance *inst);
// This frame's targets (n 0: none; t may be NULL then) seen from *view. The last call's list is drawn until the next
// call; a list older than half a second is not drawn (a port that stops calling hides it). cue (may be NULL) gets
// GFXHOST_SENSE_CUE_* bits (0 at level OFF). Targets beyond the range are left out.
GFXHOST_SO_EXPORT uint32_t gfxhost_sense_frame(struct GfxhostInstance *inst, const GfxhostSenseView *view,
                                               const GfxhostSenseTarget *t, uint32_t n, uint32_t *cue);

#ifdef __cplusplus
}
#endif
