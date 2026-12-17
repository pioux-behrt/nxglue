// gfx-host: named post-pass rules (CONTRACTS r53 section 1.26, HOST_ABI 21, a minor step: new calls only). A port ships a small
// hand-written rule table (label, menu text, match, action, default): the library finds each rule's fragment shaders
// in the player's own game files (by the game's shader-program name in its shader archives: *.bfsha, AGL *.szs) or at their first draw (by
// a structural signature), caches the resolved hashes in the player's local cache/ folder, and drops a matched pass or
// passes its input on (copy) while the player has that effect off. The menu rows are the library's (one toggle per
// label, live); the port adds them to one of its pages and saves the state string. Stage-A core (libgfxhost.a).
// Rules file format and resolution: src/nvn/pass_rules.c. Settings: GFXHOST_PASS_RULES (file), NXGLUE_DEBUG_TUNE=pass_effects
// (the player's choices, "label=on|off,..."). The hash-line file NXGLUE_DEBUG_TEST=pass_skip_file still works and wins.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "gfxhost_menu.h"

#ifdef __cplusplus
extern "C" {
#endif

// The port's rule table (the rules file format of src/nvn/pass_rules.c, hand-written in the port's code), before the
// first draw; a GFXHOST_PASS_RULES file (a player's or developer's local additions, e.g. hash: lines) is read after it.
// Returns the number of rules taken (0: none understood).
GFXHOST_SO_EXPORT uint32_t gfxhost_pass_set_rules(struct GfxhostInstance *inst, const char *text);

// ---- standard effect classes (CONTRACTS r84 §1.26, HOST_ABI 40, a minor step: new calls and constants only).
// A rule's optional sixth column names its class ("bloom", or "bloom,info" for an effect that carries gameplay
// information: a low-health vignette, a damage flash, a DOF that marks the target). Rules with a class get no row of
// their own: the library shows one "Effects" CHOICE row (Game: each effect as the game draws it, the default /
// Custom: the class rows decide / Off: every classified effect off, except "info" rules and the keep class colour
// grading, which follow their class row) and then one live TOGGLE row per class the port's rules name, in the order
// below. Changing a class row while the master is Game or Off switches it to Custom (seeded from what is drawn).
// Saved in the gfxhost_pass_effects() string as "fx=custom|off" and "fx_<class>=on|off" (labels "fx" and "fx_*" are
// reserved). A rule without a class keeps its own label row, as before r84; a library before r84 reads only the first
// five columns, so a classified table still works there (one row per label).
#define GFXHOST_PASS_FX_GAME   0
#define GFXHOST_PASS_FX_CUSTOM 1
#define GFXHOST_PASS_FX_OFF    2
enum {                                       // class indices (bits of gfxhost_pass_class_mask); the key in brackets
    GFXHOST_PASS_CLASS_BLOOM = 0,            // [bloom]
    GFXHOST_PASS_CLASS_DOF,                  // [dof] depth of field, tilt-shift
    GFXHOST_PASS_CLASS_MOTION_BLUR,          // [motion_blur] camera / object motion blur, radial speed blur
    GFXHOST_PASS_CLASS_VIGNETTE,             // [vignette]
    GFXHOST_PASS_CLASS_FILM_GRAIN,           // [film_grain] grain, noise, scanlines
    GFXHOST_PASS_CLASS_CHROMATIC_ABERRATION, // [chromatic_aberration] colour fringing
    GFXHOST_PASS_CLASS_LENS_FLARE,           // [lens_flare]
    GFXHOST_PASS_CLASS_LENS_DIRT,            // [lens_dirt] dirt / rain drops on the lens
    GFXHOST_PASS_CLASS_SSAO,                 // [ssao] screen-space ambient occlusion
    GFXHOST_PASS_CLASS_GOD_RAYS,             // [god_rays] light shafts
    GFXHOST_PASS_CLASS_SCREEN_REFLECTIONS,   // [screen_reflections] SSR
    GFXHOST_PASS_CLASS_HEAT_HAZE,            // [heat_haze] screen distortion
    GFXHOST_PASS_CLASS_GAME_SHARPEN,         // [game_sharpen] the game's own sharpen filter
    GFXHOST_PASS_CLASS_GAME_AA,              // [game_aa] the game's own anti-aliasing (action up: the library's instead)
    GFXHOST_PASS_CLASS_SCREEN_FLASH,         // [screen_flash] full-screen white / colour flashes (photosensitivity)
    GFXHOST_PASS_CLASS_COLOR_GRADING,        // [color_grading] LUT / tone grading: kept by Off (Custom changes it)
    GFXHOST_PASS_CLASS_OTHER,                // [other]
    GFXHOST_PASS_CLASS_GAME_UPSCALE,         // [game_upscale] (r88) the game's own upscale draw (native: the library's, action up / upin)
    GFXHOST_PASS_CLASS_PARTICLES,            // [particles] (r90) particle draws: sparks, dust motes, embers, smoke sprites (a scene
                                             // draw class: action drop; match vfx:<glob>, the game's effect archives)
    GFXHOST_PASS_CLASS_WEATHER,              // [weather] (r90) snow, rain, ambient drifting motes (scene draws, as particles)
    GFXHOST_PASS_CLASS_COUNT
};
// r88 (HOST_ABI 41, a minor step: constants only): a Native value. A rule's class column may also say ",native"
// ("game_upscale,native", "ssao,native"; actions up, up:noaa, upin, upin:noaa and ao only): the rule is the library's own
// replacement (our upscaler in place of the game's upscale draw, our ambient occlusion) and acts while its class is
// Native. The class row is then a CHOICE of the values the port's rules make possible, in this order: Off (a rule removes
// the game's pass, or the game has none: a class whose native rules are all ao), Game (the game draws the pass: any
// rule but ao matches it), Native. While the class is Native its other (removing) rules act too: the game's pass is
// replaced, not doubled. A class without a native rule keeps its r84 TOGGLE row (Off / On = Game). Master Off turns a
// class Off only where Off is offered; a class that cannot be removed keeps its value. Saved as fx_<class>=native (on =
// Game, off = Off). The 5th column of a native rule gives the class default: on = Game, off = Native (the port's choice;
// the default stays Game unless the port says so). A library before r88 skips a ",native" line (no Native offered).
// The values (row CHOICE indices map to these through the row's own list):
#define GFXHOST_PASS_CLASS_VALUE_OFF    0
#define GFXHOST_PASS_CLASS_VALUE_GAME   1
#define GFXHOST_PASS_CLASS_VALUE_NATIVE 2
// r90 (HOST_ABI 43, a minor step: constants only): the draw classes particles and weather. Unlike the post classes
// these match scene draws (the game's particle effect system), usually with the match vfx:<glob> (every fragment shader
// of the game's VFXB effect archives, src/nvn/pass_rules.c) and the action drop: the particles are not drawn. A library
// before r90 skips such lines (an unknown class or match), so the table stays loadable there.
// The "Effects" master: mode < 0 reads it, GFXHOST_PASS_FX_GAME..OFF sets it (live, as the row). Returns the mode
// after the call (GFXHOST_PASS_FX_GAME and no change when no rule has a class).
GFXHOST_SO_EXPORT int32_t gfxhost_pass_fx(struct GfxhostInstance *inst, int32_t mode);
// The classes the port's rules name: bit (1u << GFXHOST_PASS_CLASS_*) for each (0: none, and no master row).
GFXHOST_SO_EXPORT uint32_t gfxhost_pass_class_mask(struct GfxhostInstance *inst);
// r84: with classified rules, first the "Effects" CHOICE row and one TOGGLE per class present (above; r88: a CHOICE
// for a class with a native rule; the classes in the menu order of src/nvn/pass_classes.c), then the
// rows of the rules without a class, as follows.
// The player's choices as a NXGLUE_DEBUG_TUNE=pass_effects value: "label=off,..." for the rules whose state differs from the
// rule's default ("" when none). Valid until the next call.
GFXHOST_SO_EXPORT const char *gfxhost_pass_effects(struct GfxhostInstance *inst);

#ifdef __cplusplus
}
#endif
