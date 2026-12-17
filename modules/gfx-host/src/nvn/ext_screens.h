// gfx-host: an outside renderer's screens, the parts with no GPU (include/gfxhost_vk_external.h, CONTRACTS §1.40
// Screens, HOST_ABI 45): the port's offer, the rows and the peek as the present's area, the rects drawn last (for
// gfxhost_vk_external_map_point / _screen_rects) and the hotkeys. ext_screens.c; the GPU side is vulkan/ext_present.c.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "screen_layout.h"

// (ext_present.c: gfxhost_vk_external_layouts; mask 0 = all) the port's layouts; then the rows show. dflt < 0: none.
void gfxhost__ext_screens_offer(uint32_t mask, int32_t dflt, uint32_t flags, float sub_scale, float opacity);
bool gfxhost__ext_screens_on(void);   // offered (gfxhost_vk_external_layouts or a frame of screens): the layout applies
// (render thread, a present) the area for n screens in a w x h window: the rows, a peek
void gfxhost__ext_screens_area(float w, float h, uint32_t n, ScreenArea *a);
// (render thread) the rects drawn this present (touch: the touch screen's index, UINT32_MAX none; layout: resolved)
void gfxhost__ext_screens_publish(const ScreenRect *r, const ScreenIn *in, uint32_t n, uint32_t touch, uint32_t layout, uint32_t swap,
                                  uint32_t rot);
// (any thread) gfxhost_vk_external_map_point / _screen_rects / _layout's work, after the enable check: GFXHOST_* results
uint32_t gfxhost__ext_screens_map(float wx, float wy, uint32_t *screen, uint32_t *inside, uint32_t *hidden, float *x, float *y);
uint32_t gfxhost__ext_screens_rects(float *xywh, uint32_t *rot, uint32_t *visible, uint32_t cap, uint32_t *n);
uint32_t gfxhost__ext_screens_cur(void);   // the layout drawn last (or the rows' before a frame) | SWAP | quarter turns << 16
// (menu.c gfxhost_menu_pad, under the menu's lock, every call) the hotkeys: tap R3 toggles the sub screens, hold R3
// peeks, tap L3 cycles; L3 + R3 together is the menu's. Returns the buttons the game does not get (L3 | R3 while on).
uint32_t gfxhost__ext_screens_keys(uint32_t buttons, uint64_t t_ns, bool menu_open);
// (any thread, gfxhost_vk_external_screen_actions after its checks) the port's actions: GFXHOST_SCREEN_ACT_* pressed / held;
// nothing while the menu is open (gfxhost__ext_screens_keys records it) or before the offer
void gfxhost__ext_screens_actions(uint32_t pressed, uint32_t held);
void gfxhost__ext_screens_test_reset(void);   // (tests)

// ---- (HOST_ABI 47) HUD widgets (the layout SCREEN_SINGLE_HUD): the port's table, copied (any thread)
#define EXT_HUD_FADE   0x1u   // GFXHOST_HUD_FADE_STATIC
#define EXT_HUD_HIDDEN 0x2u   // GFXHOST_HUD_HIDDEN: hidden until gfxhost_vk_external_hud_visible shows it
#define EXT_HUD_NO_TOUCH 0x4u // (HOST_ABI 51) GFXHOST_HUD_NO_TOUCH: map_point and hud_rects skip it
typedef struct {
    HudIn in;                 // place and crop (in.flags: SCREEN_HUD_IN_WINDOW, _INTEGER, _PREFER_BARS)
    char name[24];
    uint32_t flags;           // EXT_HUD_*
    float opacity, fade_opacity;
    uint32_t fade_after, fade_frames;
    uint32_t pub;             // (HOST_ABI 51) the widget's GFXHOST_HUD_* flags as the port gave them (hud_rects)
} ExtHud;
void gfxhost__ext_hud_set(const ExtHud *w, uint32_t n);   // n 0: no table (the fallback); drops the sets
uint32_t gfxhost__ext_hud_visible(const char *name, bool on);   // GFXHOST_OK; GFXHOST_E_INVALID (no such widget)
// (render thread, a present) the widgets to draw for a frame of n screens (touch: the touch screen, UINT32_MAX none):
// the table's shown ones (each with its table index in slot[]), or the fallback (slot 0); *gen changes with each new
// table. Returns how many (<= SCREEN_HUD_MAX).
uint32_t gfxhost__ext_hud_get(ExtHud *out, uint32_t *slot, const ScreenIn *in, uint32_t n, uint32_t touch, uint64_t *gen);
bool gfxhost__ext_hud_table(void);   // a table is set (R3 then toggles HUD <-> the two-screen layout)
uint32_t gfxhost__ext_hud_count(void);   // (HOST_ABI 51) the table's widgets (0: none)
// (render thread) where the widgets went this present (map_point checks them first): w / slot as _hud_get's
void gfxhost__ext_hud_publish(const ScreenRect *r, const float *crop, const ExtHud *w, const uint32_t *slot, uint32_t n);

// ---- (HOST_ABI 51) HUD widget sets (gfxhost_vk_external_hud_sets / _hud_set): copied, any thread
#define EXT_HUD_KEEP 0xFFFFFFFFu   // ExtHudSet.layout: the player's
typedef struct {
    char name[24];
    uint32_t layout;          // SCREEN_* | 0x100 (swap), or EXT_HUD_KEEP
    uint32_t mask;            // bit i: table widget i shown
    uint32_t hold;            // frames drawn before a later pick takes effect
} ExtHudSet;
#define EXT_HUD_TALL 0x1u     // gfxhost__ext_hud_sets flags: GFXHOST_HUD_SETS_TALL_HUD
// The list (n 0: none; no set in effect after it), the safe margin (area heights) and EXT_HUD_TALL
void gfxhost__ext_hud_sets(const ExtHudSet *s, uint32_t n, float safe, uint32_t flags);
// Puts the set named name (NULL: none) in effect, at once or after the set in effect has held its frames.
// GFXHOST_OK; GFXHOST_E_INVALID (no such set)
uint32_t gfxhost__ext_hud_pick(const char *name);
// (any thread, gfxhost_vk_external_hud_rects after its checks) the last frame's widgets (out may be NULL with cap 0).
// GFXHOST_OK / GFXHOST_E_LIMIT
struct GfxhostHudRect;
uint32_t gfxhost__ext_hud_rects(struct GfxhostHudRect *out, uint32_t cap, uint32_t *n);

// (settings_video.c) the rows
void gfxhost__sv_screens(int32_t v[3]);
void gfxhost__sv_screens_hud(int32_t v[2]);   // (HOST_ABI 51) screen_hud_scale (percent), screen_hud_expand (0 / 1)
void gfxhost__sv_screens_offer(int32_t dflt);
int32_t gfxhost__sv_screens_set(int32_t layout);
int32_t gfxhost__sv_screens_swap_flip(int32_t *now);
// (settings_video.c) the Widescreen row of a 3DS renderer (CONTRACTS §1.48 Widescreen): its offer with the port's
// default, and its value (1 on)
void gfxhost__sv_widescreen_offer(int32_t dflt);
int gfxhost__sv_widescreen(void);
