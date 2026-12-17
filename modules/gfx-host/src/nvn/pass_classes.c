// The standard post-effect classes (include/gfxhost_passes.h GFXHOST_PASS_CLASS_*, CONTRACTS r84 §1.26): the fixed key a
// port's rule names in its sixth column, and the menu text the library shows for the class (strings/en.tsv carries
// each text for translation; this file is in strings/SOURCES). The menu's order is gfxhost__pass_class_order (r88: the
// enum only appends, so game_upscale is listed next to game_aa there).
// SPDX-License-Identifier: MIT
#include <string.h>

#include "gfxhost_passes.h"
#include "pass_rules.h"

const PassClass gfxhost__pass_classes[GFXHOST_PASS_CLASS_COUNT] = {
    [GFXHOST_PASS_CLASS_BLOOM] = {"bloom", "Bloom", 0},
    [GFXHOST_PASS_CLASS_DOF] = {"dof", "Depth of field", 0},
    [GFXHOST_PASS_CLASS_MOTION_BLUR] = {"motion_blur", "Motion blur", 0},
    [GFXHOST_PASS_CLASS_VIGNETTE] = {"vignette", "Vignette", 0},
    [GFXHOST_PASS_CLASS_FILM_GRAIN] = {"film_grain", "Film grain", 0},
    [GFXHOST_PASS_CLASS_CHROMATIC_ABERRATION] = {"chromatic_aberration", "Colour fringing", 0},
    [GFXHOST_PASS_CLASS_LENS_FLARE] = {"lens_flare", "Lens flare", 0},
    [GFXHOST_PASS_CLASS_LENS_DIRT] = {"lens_dirt", "Lens dirt", 0},
    [GFXHOST_PASS_CLASS_SSAO] = {"ssao", "Ambient occlusion", 0},
    [GFXHOST_PASS_CLASS_GOD_RAYS] = {"god_rays", "Light shafts", 0},
    [GFXHOST_PASS_CLASS_SCREEN_REFLECTIONS] = {"screen_reflections", "Screen reflections", 0},
    [GFXHOST_PASS_CLASS_HEAT_HAZE] = {"heat_haze", "Heat haze", 0},
    [GFXHOST_PASS_CLASS_GAME_SHARPEN] = {"game_sharpen", "Game sharpening", 0},
    [GFXHOST_PASS_CLASS_GAME_AA] = {"game_aa", "Game anti-aliasing", 0},
    [GFXHOST_PASS_CLASS_SCREEN_FLASH] = {"screen_flash", "Screen flashes", 0},
    [GFXHOST_PASS_CLASS_COLOR_GRADING] = {"color_grading", "Colour grading", PCF_KEEP},
    [GFXHOST_PASS_CLASS_OTHER] = {"other", "Other effects", 0},
    [GFXHOST_PASS_CLASS_GAME_UPSCALE] = {"game_upscale", "Game upscaling", 0},
    [GFXHOST_PASS_CLASS_PARTICLES] = {"particles", "Particles", 0},
    [GFXHOST_PASS_CLASS_WEATHER] = {"weather", "Weather effects", 0},
};
const int gfxhost__pass_class_order[GFXHOST_PASS_CLASS_COUNT] = {
    GFXHOST_PASS_CLASS_BLOOM, GFXHOST_PASS_CLASS_DOF, GFXHOST_PASS_CLASS_MOTION_BLUR, GFXHOST_PASS_CLASS_VIGNETTE,
    GFXHOST_PASS_CLASS_FILM_GRAIN, GFXHOST_PASS_CLASS_CHROMATIC_ABERRATION, GFXHOST_PASS_CLASS_LENS_FLARE,
    GFXHOST_PASS_CLASS_LENS_DIRT, GFXHOST_PASS_CLASS_SSAO, GFXHOST_PASS_CLASS_GOD_RAYS, GFXHOST_PASS_CLASS_SCREEN_REFLECTIONS,
    GFXHOST_PASS_CLASS_HEAT_HAZE, GFXHOST_PASS_CLASS_PARTICLES, GFXHOST_PASS_CLASS_WEATHER, GFXHOST_PASS_CLASS_GAME_SHARPEN,
    GFXHOST_PASS_CLASS_GAME_AA, GFXHOST_PASS_CLASS_GAME_UPSCALE,
    GFXHOST_PASS_CLASS_SCREEN_FLASH, GFXHOST_PASS_CLASS_COLOR_GRADING, GFXHOST_PASS_CLASS_OTHER,
};
// r88: a class row's choices (CHOICE rows only: a class with a native rule) by what the port's rules make possible
const char *const gfxhost__pass_cls_names_ogn[3] = {"Off", "Game", "Native"};
const char *const gfxhost__pass_cls_names_gn[2] = {"Game", "Native"};
const char *const gfxhost__pass_cls_names_on[2] = {"Off", "Native"};
const char *const gfxhost__pass_fx_names[3] = {"Game", "Custom", "Off"};
const char gfxhost__pass_fx_label[] = "Effects";

int gfxhost__pass_class_find(const char *key) {
    for (int i = 0; key && i < GFXHOST_PASS_CLASS_COUNT; i++)
        if (!strcmp(gfxhost__pass_classes[i].key, key)) return i;
    return -1;
}
