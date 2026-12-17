// src/core/menu.c: the standard menu rows (CONTRACTS 1.7, r3). One table for every port: section, order, label,
// unit, the menu's integer step and scale, and choice labels. Types, ranges, defaults, audiences and help come from
// the settings table (settings.c), so the rows and src/settings/settings.tsv (its key, page and label columns,
// tools/settings_dump.c) cannot drift apart.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"

static const char *const k_curve_l[] = {"Linear", "Boost", "Strong", "Custom"};
static const char *const k_psrc_l[] = {"Auto", "Gyro", "Stick", "Off", "Touchpad", "Gyro + stick"};
static const char *const k_pstick_l[] = {"Right", "Left", "None"};
static const char *const k_ptpad_l[] = {"Right", "Left"};
static const char *const k_mtilt_l[] = {"None", "Left", "Right"};
static const char *const k_stylus_l[] = {"Off", "Right stick", "Left stick", "Gyro", "Touchpad"};

typedef struct MenuDef {
    int set;                   // S_*
    uint32_t section;
    const char *label, *unit;
    int32_t step, scale;       // the integer form (FLOAT: value * scale)
    const char *const *clabels;
} MenuDef;
#define M(s, sec, lab, unit, step, scale, cl) {s, INPUTHOST_MENU_##sec, lab, unit, step, scale, cl}
// The order inside a section is the order here.
static const MenuDef k_menu[] = {
    M(S_STICK_DEADZONE, PAD, "Stick deadzone", "%", 1, 1, NULL),
    M(S_PLAYER_LEDS, PAD, "Player lights", NULL, 1, 1, NULL),
    M(S_VIBRATION, VIBRATION, "Vibration", NULL, 1, 1, NULL),
    M(S_VIBRATION_STRENGTH, VIBRATION, "Vibration strength", "%", 10, 1, NULL),
    M(S_VIBRATION_CURVE, VIBRATION, "Vibration curve", NULL, 1, 1, k_curve_l),
    M(S_POINTER_SOURCE, POINTER, "Pointer source", NULL, 1, 1, k_psrc_l),
    M(S_POINTER_STICK, POINTER, "Pointer stick", NULL, 1, 1, k_pstick_l),
    M(S_POINTER_MODIFIER, POINTER, "Pointer modifier", NULL, 1, 1, NULL),
    M(S_POINTER_RECENTER, POINTER, "Pointer recenter button", NULL, 1, 1, NULL),
    M(S_POINTER_SPEED, POINTER, "Pointer speed", NULL, 5, 100, NULL),
    M(S_POINTER_ACCEL, POINTER, "Pointer roll-on", NULL, 10, 100, NULL),
    M(S_POINTER_TOUCHPAD, POINTER, "Pointer touchpad", NULL, 1, 1, k_ptpad_l),
    M(S_POINTER_TOUCHPAD_CLICK, POINTER, "Touchpad click", NULL, 1, 1, NULL),
    M(S_POINTER_HIDE, POINTER, "Pointer hide", " s", 5, 10, NULL),
    // the gesture rows (shown per motion_gestures, the game's list; appended: the positions above stay)
    M(S_MOTION_BUTTONS, POINTER, "Motion on buttons", NULL, 1, 1, NULL),
    M(S_MOTION_SHAKE, POINTER, "Shake button", NULL, 1, 1, NULL),
    M(S_MOTION_FLICK_UP, POINTER, "Flick up button", NULL, 1, 1, NULL),
    M(S_MOTION_FLICK_DOWN, POINTER, "Flick down button", NULL, 1, 1, NULL),
    M(S_MOTION_FLICK_FORWARD, POINTER, "Flick forward button", NULL, 1, 1, NULL),
    M(S_MOTION_TILT, POINTER, "Tilt stick", NULL, 1, 1, k_mtilt_l),
    M(S_MOTION_STRENGTH, POINTER, "Gesture strength", NULL, 25, 100, NULL),
    // the touch-screen stylus rows (shown when the game reads the touch screen; appended: the positions above stay)
    M(S_TOUCH_STYLUS, POINTER, "Touch stylus", NULL, 1, 1, k_stylus_l),
    M(S_TOUCH_STYLUS_SPEED, POINTER, "Stylus speed", NULL, 10, 100, NULL),
    M(S_TOUCH_STYLUS_BUTTON, POINTER, "Stylus button", NULL, 1, 1, NULL),
    M(S_VIBRATION_CURVE_EXP, ADVANCED, "Custom curve exponent", NULL, 5, 100, NULL),
    M(S_VIBRATION_CURVE_MIX, ADVANCED, "Custom curve mix", "%", 5, 1, NULL),
    M(S_VIBRATION_FLOOR, ADVANCED, "Vibration floor", NULL, 5, 1000, NULL),
    M(S_TRIGGER_THRESHOLD, ADVANCED, "Trigger threshold", NULL, 500, 1, NULL),
};
#define N_MENU ((int)(sizeof k_menu / sizeof k_menu[0]))
_Static_assert(N_MENU <= INPUTHOST_MENU_MAX_ROWS, "INPUTHOST_MENU_MAX_ROWS");

static int buttons(const InputhostLayout *L) {
    int n = 0;
    for (uint32_t c = 0; c < L->count; c++) n += L->controls[c].kind == INPUTHOST_CTL_BUTTON;
    return n;
}
static int control_index(const InputhostLayout *L, const char *ini) {
    for (uint32_t c = 0; c < L->count; c++)
        if (L->controls[c].kind == INPUTHOST_CTL_BUTTON && !strcmp(L->controls[c].ini, ini)) return (int)c;
    return -1;
}

static void fill(const InputhostLayout *L, int m, int pos, InputhostMenuRow *r) {
    const MenuDef *d = &k_menu[m];
    const InputhostSettingInfo *s = ih__setting_row(d->set);
    InputhostMenuRow o = {sizeof o};
    o.section = d->section, o.order = d->section * 100u + (uint32_t)pos, o.setting = d->set;
    o.name = s->name, o.label = d->label, o.help = s->desc, o.unit = d->unit;
    o.type = s->type, o.audience = s->audience, o.live = s->live;
    o.step = d->step, o.scale = d->scale;
    switch (s->type) {
    case INPUTHOST_SET_BOOL: o.min = 0, o.max = 1, o.def = s->def[0] == '1'; break;
    case INPUTHOST_SET_INT: o.min = (int32_t)s->min, o.max = (int32_t)s->max, o.def = (int32_t)strtol(s->def, NULL, 10); break;
    case INPUTHOST_SET_FLOAT:
        o.min = (int32_t)lround(s->min * d->scale), o.max = (int32_t)lround(s->max * d->scale);
        o.def = (int32_t)lround(strtod(s->def, NULL) * d->scale);
        break;
    case INPUTHOST_SET_CHOICE:
        o.choice_count = s->choice_count, o.min = 0, o.max = (int32_t)s->choice_count - 1;
        for (uint32_t k = 0; k < s->choice_count; k++) if (!strcmp(s->choices[k], s->def)) o.def = (int32_t)k;
        break;
    case INPUTHOST_SET_CONTROL:
        o.choice_count = 1u + (uint32_t)buttons(L), o.min = -1, o.max = (int32_t)L->count - 1;
        o.def = control_index(L, s->def);
        break;
    default: break;
    }
    uint32_t keep = r->size < sizeof o ? r->size : (uint32_t)sizeof o;
    memcpy(r, &o, keep);
    r->size = keep;
}

// motion_gestures (the game's list) -> bit per gesture row: S_MOTION_SHAKE .. S_MOTION_TILT; motion_buttons and
// motion_strength are shown with any of them
static uint32_t gesture_rows(const char *list) {
    static const char *const names[] = {"shake", "flick_up", "flick_down", "flick_forward", "tilt"};
    uint32_t r = 0;
    for (int i = 0; i < 5; i++) {
        size_t n = strlen(names[i]);
        for (const char *p = list; p && (p = strstr(p, names[i])); p += n)
            if ((p == list || p[-1] == ',' || p[-1] == ' ') && (p[n] == 0 || p[n] == ',' || p[n] == ' ')) r |= 1u << i;
    }
    return r;
}
static int gesture_shown(int set, uint32_t g) {
    if (set < S_MOTION_BUTTONS || set > S_MOTION_STRENGTH) return -1;   // (not a gesture row)
    if (set == S_MOTION_BUTTONS || set == S_MOTION_STRENGTH) return g != 0;
    return (g >> (set - S_MOTION_SHAKE) & 1) != 0;
}

// the stylus rows: shown only when the game reads the touch screen (-1: not a stylus row)
static int stylus_shown(int set, int touch) { return set >= S_TOUCH_STYLUS && set <= S_TOUCH_STYLUS_BUTTON ? touch != 0 : -1; }

static InputhostErr rows(const InputhostLayout *L, int section, int pointer, int touch, uint32_t gest, InputhostMenuRow *out, int cap,
                         int *count) {
    if (!count || cap < 0 || (cap && !out) || section < INPUTHOST_MENU_ALL || section >= INPUTHOST_MENU_SECTIONS)
        return INPUTHOST_E_INVALID;
    for (int i = 0; i < cap; i++) if (out[i].size < offsetof(InputhostMenuRow, choice_count) + sizeof(uint32_t)) return INPUTHOST_E_INVALID;
    int n = 0, pos[INPUTHOST_MENU_SECTIONS] = {0};
    for (int m = 0; m < N_MENU; m++) {
        uint32_t sec = k_menu[m].section;
        int p = ++pos[sec];
        int gs = gesture_shown(k_menu[m].set, gest), ts = stylus_shown(k_menu[m].set, touch);
        if (ts == 0) continue;
        if ((section != INPUTHOST_MENU_ALL && (uint32_t)section != sec) || (gs < 0 && sec == INPUTHOST_MENU_POINTER && !pointer) || gs == 0)
            continue;
        if (n < cap) fill(L, m, p, &out[n]);
        n++;
    }
    *count = n;
    return n > cap ? INPUTHOST_E_LIMIT : INPUTHOST_OK;
}

static const char *const k_why[] = {"neither motion nor touch", "motion", "touch", "motion and touch"};
static const char *const k_pr[] = {"auto", "on", "off"};

API InputhostErr inputhost_menu_rows(InputhostInstance *ih, int section, InputhostMenuRow *out, int cap, int *count) {
    if (!ih) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    int pr = ih->set[S_POINTER_ROWS].i, first = !ih->menu_logged;
    uint32_t gest = gesture_rows(ih__str(ih, S_MOTION_GESTURES));
    uint32_t f = ih->game_uses_known ? ih->game_uses : ih->flags;
    ih->menu_logged = 1;
    ih__unlock(&ih->st_mu);
    uint32_t uses = (f & INPUTHOST_CFG_POINTER ? 1u : 0u) | (f & INPUTHOST_CFG_TOUCH ? 2u : 0u);
    int pointer = pr == PROWS_ON || (pr == PROWS_AUTO && uses);
    InputhostErr r = rows(ih->layout, section, pointer, pointer && (uses & 2u), gest, out, cap, count);
    if (first) {   // (one line per instance: why the pointer rows are or are not there)
        ih__log(ih, 2, "[inputhost] menu rows: pointer rows %s (game uses %s, pointer_rows %s)\n", pointer ? "shown" : "hidden",
                k_why[uses], k_pr[pr >= 0 && pr <= 2 ? pr : 0]);
        ih__flush(ih);
    }
    return r;
}

// The game's pointer-type inputs, known only after the loader bound its imports (the instance is made before that):
// from this call on the pointer gate reads these bits instead of the config flags. The menu's list state asks
// inputhost_menu_rows each time a page is drawn, so a menu built earlier follows. The config flags keep their
// meaning for the player state (CONTRACTS 1.7 r3).
API InputhostErr inputhost_menu_game_uses(InputhostInstance *ih, uint32_t uses) {
    if (!ih || (uses & ~(uint32_t)(INPUTHOST_CFG_POINTER | INPUTHOST_CFG_TOUCH))) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    ih->game_uses = uses, ih->game_uses_known = 1, ih->menu_logged = 0;   // (the next list logs the gate again)
    ih__unlock(&ih->st_mu);
    uint32_t u = (uses & INPUTHOST_CFG_POINTER ? 1u : 0u) | (uses & INPUTHOST_CFG_TOUCH ? 2u : 0u);
    ih__log(ih, 2, "[inputhost] menu rows: the game uses %s (port, after load)\n", k_why[u]);
    ih__flush(ih);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_menu_rows_all(const InputhostLayout *layout, int section, InputhostMenuRow *out, int cap,
                                         int *count) {
    return rows(layout ? layout : &ih__position_layout, section, 1, 1, 0x1Fu, out, cap, count);   // (every row)
}

API InputhostErr inputhost_menu_choice(const InputhostLayout *layout, const InputhostMenuRow *row, int k, int32_t *value,
                                       const char **label, const char **text) {
    const InputhostLayout *L = layout ? layout : &ih__position_layout;
    if (!row || row->size < offsetof(InputhostMenuRow, choice_count) + sizeof(uint32_t) || k < 0 ||
        (uint32_t)k >= row->choice_count) return INPUTHOST_E_INVALID;
    const InputhostSettingInfo *s = ih__setting_row(row->setting);
    if (!s) return INPUTHOST_E_INVALID;
    int32_t v = -1;
    const char *lab = NULL, *txt = NULL;
    if (s->type == INPUTHOST_SET_CHOICE) {
        const char *const *cl = NULL;
        for (int m = 0; m < N_MENU; m++) if (k_menu[m].set == row->setting) cl = k_menu[m].clabels;
        v = k, txt = s->choices[k], lab = cl ? cl[k] : txt;
    } else if (s->type == INPUTHOST_SET_CONTROL) {
        if (k == 0) lab = "None", txt = "none";
        else {
            int seen = 0;
            for (uint32_t c = 0; c < L->count && !txt; c++)
                if (L->controls[c].kind == INPUTHOST_CTL_BUTTON && ++seen == k) v = (int32_t)c, lab = L->controls[c].label, txt = L->controls[c].ini;
            if (!txt) return INPUTHOST_E_INVALID;
        }
    } else return INPUTHOST_E_INVALID;
    if (value) *value = v;
    if (label) *label = lab;
    if (text) *text = txt;
    return INPUTHOST_OK;
}
