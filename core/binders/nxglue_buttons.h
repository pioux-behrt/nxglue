// nxglue binder for button prompts (header only, compiled in the port's own file: libnxglue.a never includes a module
// header, CONTRACTS 1). It joins two modules that never include each other: it reads input-host's facts about the
// player's device and bindings and hands them to sys-host (syshost_pl_buttons, SYSHOST_ABI 7), which picks the
// button-prompt drawings of its type-5 font from them (sys-host CONTRACTS 4.11). Includes syshost.h and inputhost.h.
//   nxglue_buttons_facts(ih, layout, out)   fills a SyshostButtonFacts for player 1 (the game's text is shared, so
//                                           prompts follow player 1); layout = the InputhostLayout the port gave
//                                           inputhost_create (its control indices are the binding calls' "control")
//   nxglue_buttons_push(hos, ih, layout)    the facts -> syshost_pl_buttons. Call it once both instances exist and
//                                           before the game asks for its fonts, then on INPUTHOST_EV_FAMILY_CHANGED,
//                                           INPUTHOST_EV_CAPTURE_DONE and INPUTHOST_EV_DEVICE_ADDED / _REMOVED
//                                           (a font engine that cached its glyphs shows the change after a restart).
// Device rule: a pad when one drives player 1 or a pad family is set (input-host's pad_type), else the keyboard. A
// built-in pad names no letter layout yet (no device fact in input-host): sys-host shows positions for it.
// No version of its own: NXGLUE_ABI. SPDX-License-Identifier: MIT
#pragma once
#include <string.h>
#include "syshost.h"
#include "inputhost.h"

// input-host's pad host code (INPUTHOST_PADH_*) -> sys-host's host position (SYSHOST_BTN_POS_*), -1 none
static inline int nxglue_buttons__pos(int padh) {
    switch (padh) {
    case INPUTHOST_PADH_SOUTH: return SYSHOST_BTN_POS_SOUTH;
    case INPUTHOST_PADH_EAST: return SYSHOST_BTN_POS_EAST;
    case INPUTHOST_PADH_WEST: return SYSHOST_BTN_POS_WEST;
    case INPUTHOST_PADH_NORTH: return SYSHOST_BTN_POS_NORTH;
    case INPUTHOST_PADH_BACK: return SYSHOST_BTN_POS_BACK;
    case INPUTHOST_PADH_GUIDE: return SYSHOST_BTN_POS_GUIDE;
    case INPUTHOST_PADH_START: return SYSHOST_BTN_POS_START;
    case INPUTHOST_PADH_LSTICK: return SYSHOST_BTN_POS_L3;
    case INPUTHOST_PADH_RSTICK: return SYSHOST_BTN_POS_R3;
    case INPUTHOST_PADH_LSHOULDER: return SYSHOST_BTN_POS_L1;
    case INPUTHOST_PADH_RSHOULDER: return SYSHOST_BTN_POS_R1;
    case INPUTHOST_PADH_DPAD_UP: return SYSHOST_BTN_POS_UP;
    case INPUTHOST_PADH_DPAD_DOWN: return SYSHOST_BTN_POS_DOWN;
    case INPUTHOST_PADH_DPAD_LEFT: return SYSHOST_BTN_POS_LEFT;
    case INPUTHOST_PADH_DPAD_RIGHT: return SYSHOST_BTN_POS_RIGHT;
    case INPUTHOST_PADH_LPADDLE1: return SYSHOST_BTN_POS_SL;
    case INPUTHOST_PADH_RPADDLE1: return SYSHOST_BTN_POS_SR;
    case INPUTHOST_PADH_LTRIGGER: return SYSHOST_BTN_POS_L2;
    case INPUTHOST_PADH_RTRIGGER: return SYSHOST_BTN_POS_R2;
    default: return SYSHOST_BTN_POS_NONE;
    }
}
// a layout control's button bit (the console button at that position) -> the console control (SYSHOST_BTN_*), -1 none
static inline int nxglue_buttons__ctl(uint32_t bit) {
    switch (bit) {
    case INPUTHOST_BTN_EAST: return SYSHOST_BTN_A;
    case INPUTHOST_BTN_SOUTH: return SYSHOST_BTN_B;
    case INPUTHOST_BTN_NORTH: return SYSHOST_BTN_X;
    case INPUTHOST_BTN_WEST: return SYSHOST_BTN_Y;
    case INPUTHOST_BTN_LSHOULDER: return SYSHOST_BTN_L;
    case INPUTHOST_BTN_RSHOULDER: return SYSHOST_BTN_R;
    case INPUTHOST_BTN_LTRIGGER: return SYSHOST_BTN_ZL;
    case INPUTHOST_BTN_RTRIGGER: return SYSHOST_BTN_ZR;
    case INPUTHOST_BTN_START: return SYSHOST_BTN_PLUS;
    case INPUTHOST_BTN_BACK: return SYSHOST_BTN_MINUS;
    case INPUTHOST_BTN_GUIDE: return SYSHOST_BTN_HOME;
    case INPUTHOST_BTN_DPAD_UP: return SYSHOST_BTN_UP;
    case INPUTHOST_BTN_DPAD_DOWN: return SYSHOST_BTN_DOWN;
    case INPUTHOST_BTN_DPAD_LEFT: return SYSHOST_BTN_LEFT;
    case INPUTHOST_BTN_DPAD_RIGHT: return SYSHOST_BTN_RIGHT;
    case INPUTHOST_BTN_LSTICK: return SYSHOST_BTN_LSTICK;
    case INPUTHOST_BTN_RSTICK: return SYSHOST_BTN_RSTICK;
    default: return -1;
    }
}
static inline uint32_t nxglue_buttons__family(uint32_t f) {
    switch (f) {
    case INPUTHOST_FAMILY_XBOX: return SYSHOST_BTN_FAM_XBOX;
    case INPUTHOST_FAMILY_PLAYSTATION: return SYSHOST_BTN_FAM_PLAYSTATION;
    case INPUTHOST_FAMILY_NINTENDO: return SYSHOST_BTN_FAM_NINTENDO;
    case INPUTHOST_FAMILY_HANDHELD_BUILTIN: return SYSHOST_BTN_FAM_BUILTIN;
    case INPUTHOST_FAMILY_STEAM: return SYSHOST_BTN_FAM_STEAM;
    default: return SYSHOST_BTN_FAM_GENERIC;
    }
}
// 1 = filled; 0 = no instance or no layout (out is then the no-facts form: device NONE, nothing bound)
static inline int nxglue_buttons_facts(InputhostInstance *ih, const InputhostLayout *layout, SyshostButtonFacts *out) {
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    for (int i = 0; i < SYSHOST_BTN_CONTROLS; i++) out->pad[i] = SYSHOST_BTN_POS_NONE;
    if (!ih || !layout || !layout->controls) return 0;
    InputhostPlayerInfo pi;
    memset(&pi, 0, sizeof pi);
    pi.size = sizeof pi;
    if (inputhost_player_info(ih, 0, &pi) != INPUTHOST_OK) return 0;
    out->family = nxglue_buttons__family(pi.family);
    out->device = pi.device_id != 0 || out->family != SYSHOST_BTN_FAM_GENERIC ? SYSHOST_BTN_DEV_PAD : SYSHOST_BTN_DEV_KEYBOARD;
    if (pi.builtin && out->family == SYSHOST_BTN_FAM_GENERIC) out->family = SYSHOST_BTN_FAM_BUILTIN;
    out->letters = SYSHOST_BTN_FAM_GENERIC;
    // a control the layout does not have (HOME on most): the console's own position, not "unbound"
    static const int8_t console_pos[SYSHOST_BTN_HOME + 1] = {
        SYSHOST_BTN_POS_EAST, SYSHOST_BTN_POS_SOUTH, SYSHOST_BTN_POS_NORTH, SYSHOST_BTN_POS_WEST, SYSHOST_BTN_POS_L1,
        SYSHOST_BTN_POS_R1, SYSHOST_BTN_POS_L2, SYSHOST_BTN_POS_R2, SYSHOST_BTN_POS_SL, SYSHOST_BTN_POS_SR,
        SYSHOST_BTN_POS_UP, SYSHOST_BTN_POS_DOWN, SYSHOST_BTN_POS_LEFT, SYSHOST_BTN_POS_RIGHT, SYSHOST_BTN_POS_START,
        SYSHOST_BTN_POS_BACK, SYSHOST_BTN_POS_GUIDE};
    for (int i = 0; i <= SYSHOST_BTN_HOME; i++) out->pad[i] = console_pos[i];
    for (uint32_t c = 0; c < layout->count && c < INPUTHOST_MAX_CONTROLS; c++) {
        const InputhostControl *k = &layout->controls[c];
        int ctl = k->kind == INPUTHOST_CTL_BUTTON ? nxglue_buttons__ctl(k->bit) : -1;
        if (ctl < 0) continue;
        int code = -1;
        out->pad[ctl] = SYSHOST_BTN_POS_NONE;   // (the layout has it: its binding, or none)
        if (inputhost_bind_get(ih, 0, INPUTHOST_DEV_PAD, (int)c, &code) == INPUTHOST_OK) out->pad[ctl] = (int16_t)nxglue_buttons__pos(code);
        code = 0;
        if (inputhost_bind_get(ih, 0, INPUTHOST_DEV_KEYBOARD, (int)c, &code) == INPUTHOST_OK && code > 0 && code < 0x7FFF)
            out->key[ctl] = (int16_t)code;
    }
    return 1;
}
// the facts -> sys-host; returns syshost_pl_buttons' result (SYSHOST_E_INVALID without hos)
static inline int nxglue_buttons_push(SyshostInstance *hos, InputhostInstance *ih, const InputhostLayout *layout) {
    if (!hos) return SYSHOST_E_INVALID;
    SyshostButtonFacts f;
    if (!nxglue_buttons_facts(ih, layout, &f)) return SYSHOST_OK;   // nothing known: keep sys-host's default picture
    return syshost_pl_buttons(hos, &f);
}
