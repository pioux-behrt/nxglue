// src/sdl/inputhost_sdl.c: the SDL3 back end (see include/sdl/inputhost_sdl.h). Event thread only, except the
// device ops, which the core calls under its device lock from any thread (rule 9: SDL_CloseGamepad therefore never
// runs during an SDL_RumbleGamepad on the same pad).
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdl/inputhost_sdl.h"
#include "inputhost_backend.h"

// The core's host pad codes and raw axes are SDL's numbers (inputhost.h says so; this is where it is checked)
_Static_assert(INPUTHOST_PADH_SOUTH == SDL_GAMEPAD_BUTTON_SOUTH && INPUTHOST_PADH_EAST == SDL_GAMEPAD_BUTTON_EAST &&
               INPUTHOST_PADH_WEST == SDL_GAMEPAD_BUTTON_WEST && INPUTHOST_PADH_NORTH == SDL_GAMEPAD_BUTTON_NORTH &&
               INPUTHOST_PADH_BACK == SDL_GAMEPAD_BUTTON_BACK && INPUTHOST_PADH_GUIDE == SDL_GAMEPAD_BUTTON_GUIDE &&
               INPUTHOST_PADH_START == SDL_GAMEPAD_BUTTON_START && INPUTHOST_PADH_LSTICK == SDL_GAMEPAD_BUTTON_LEFT_STICK &&
               INPUTHOST_PADH_RSTICK == SDL_GAMEPAD_BUTTON_RIGHT_STICK &&
               INPUTHOST_PADH_LSHOULDER == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER &&
               INPUTHOST_PADH_RSHOULDER == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER &&
               INPUTHOST_PADH_DPAD_UP == SDL_GAMEPAD_BUTTON_DPAD_UP && INPUTHOST_PADH_DPAD_DOWN == SDL_GAMEPAD_BUTTON_DPAD_DOWN &&
               INPUTHOST_PADH_DPAD_LEFT == SDL_GAMEPAD_BUTTON_DPAD_LEFT &&
               INPUTHOST_PADH_DPAD_RIGHT == SDL_GAMEPAD_BUTTON_DPAD_RIGHT && INPUTHOST_PADH_MISC1 == SDL_GAMEPAD_BUTTON_MISC1 &&
               INPUTHOST_PADH_RPADDLE1 == SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1 &&
               INPUTHOST_PADH_LPADDLE1 == SDL_GAMEPAD_BUTTON_LEFT_PADDLE1 &&
               INPUTHOST_PADH_RPADDLE2 == SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2 &&
               INPUTHOST_PADH_LPADDLE2 == SDL_GAMEPAD_BUTTON_LEFT_PADDLE2 && INPUTHOST_PADH_TOUCHPAD == SDL_GAMEPAD_BUTTON_TOUCHPAD &&
               INPUTHOST_PADH_MISC2 == SDL_GAMEPAD_BUTTON_MISC2 && INPUTHOST_PADH_MISC6 == SDL_GAMEPAD_BUTTON_MISC6 &&
               SDL_GAMEPAD_BUTTON_COUNT == INPUTHOST_PADH_LTRIGGER, "host pad codes are SDL gamepad buttons");
_Static_assert(INPUTHOST_AXIS_LX == SDL_GAMEPAD_AXIS_LEFTX && INPUTHOST_AXIS_LY == SDL_GAMEPAD_AXIS_LEFTY &&
               INPUTHOST_AXIS_RX == SDL_GAMEPAD_AXIS_RIGHTX && INPUTHOST_AXIS_RY == SDL_GAMEPAD_AXIS_RIGHTY &&
               INPUTHOST_AXIS_LT == SDL_GAMEPAD_AXIS_LEFT_TRIGGER && INPUTHOST_AXIS_RT == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER &&
               INPUTHOST_AXIS_COUNT == SDL_GAMEPAD_AXIS_COUNT, "raw axes are SDL gamepad axes");
_Static_assert(INPUTHOST_KEY_COUNT <= SDL_SCANCODE_COUNT && SDL_SCANCODE_A == 4 && SDL_SCANCODE_RGUI == 231,
               "key codes are USB usages = SDL scancodes");

#define MAX_PADS 16
typedef struct SdlPad {
    SDL_Gamepad *pad;
    SDL_JoystickID jid;
    uint32_t id;   // the core's device id
    InputhostInstance *ih;
    int rumble_failed;   // the first failed motor command was logged
    char name[48];
} SdlPad;
struct InputhostSdl {
    InputhostInstance *ih;
    SdlPad pads[MAX_PADS];
    int own_subsystem;
};

// ---- device ops (the core's device lock is held)
static int op_rumble(void *dev, uint16_t low, uint16_t high, uint32_t ms) {
    SdlPad *p = dev;
    if (SDL_RumbleGamepad(p->pad, low, high, ms)) return 0;
    if (!p->rumble_failed) {   // once per device (port commit 9142363: "SDL_RumbleGamepad failed (logged once)")
        p->rumble_failed = 1;
        inputhost_be_log(p->ih, 1, "[inputhost] pad \"%s\": SDL_RumbleGamepad(%u, %u, %u ms) failed: %s (logged once)", p->name,
                         (unsigned)low, (unsigned)high, (unsigned)ms, SDL_GetError());
    }
    return -1;
}
static int op_player_index(void *dev, int index) { return SDL_SetGamepadPlayerIndex(((SdlPad *)dev)->pad, index) ? 0 : -1; }
static void op_close(void *dev) {
    SdlPad *p = dev;
    if (p->pad) SDL_CloseGamepad(p->pad);
    p->pad = NULL, p->jid = 0, p->id = 0, p->rumble_failed = 0;
}
static const InputhostDeviceOps k_ops = {sizeof(InputhostDeviceOps), op_rumble, op_player_index, op_close};

static SdlPad *by_jid(InputhostSdl *s, SDL_JoystickID jid) {
    for (int i = 0; i < MAX_PADS; i++) if (s->pads[i].pad && s->pads[i].jid == jid) return &s->pads[i];
    return NULL;
}

static uint32_t family_of(SDL_GamepadType t) {
    switch (t) {
    case SDL_GAMEPAD_TYPE_XBOX360: case SDL_GAMEPAD_TYPE_XBOXONE: return INPUTHOST_FAMILY_XBOX;
    case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: return INPUTHOST_FAMILY_PLAYSTATION;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        return INPUTHOST_FAMILY_NINTENDO;
    default: return INPUTHOST_FAMILY_GENERIC;
    }
}

static void pad_add(InputhostSdl *s, SDL_JoystickID jid) {
    if (by_jid(s, jid)) return;   // (present at start: enumerated and announced)
    SdlPad *p = NULL;
    for (int i = 0; i < MAX_PADS && !p; i++) if (!s->pads[i].pad) p = &s->pads[i];
    if (!p) return;
    SDL_Gamepad *g = SDL_OpenGamepad(jid);
    if (!g) return;
    InputhostDeviceInfo d = {sizeof d};
    d.dev_class = INPUTHOST_DEV_PAD;
    d.family = family_of(SDL_GetGamepadType(g));
    d.vendor = SDL_GetGamepadVendor(g), d.product = SDL_GetGamepadProduct(g);
    SDL_PropertiesID props = SDL_GetGamepadProperties(g);
    if (SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false)) d.caps |= INPUTHOST_CAP_RUMBLE;
    if (SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_TRIGGER_RUMBLE_BOOLEAN, false)) d.caps |= INPUTHOST_CAP_TRIGGER_RUMBLE;
    if (SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false)) d.caps |= INPUTHOST_CAP_LED;
    if (SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_PLAYER_LED_BOOLEAN, false)) d.caps |= INPUTHOST_CAP_PLAYER_INDICATOR;
    if (SDL_GamepadHasAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER)) d.caps |= INPUTHOST_CAP_ANALOG_TRIGGERS;
    {   // no hat and exactly two axes: a cheap pad whose D-pad is its left stick axes (a device fact for the core's axis_dpad)
        SDL_Joystick *j = SDL_GetGamepadJoystick(g);
        if (j && SDL_GetNumJoystickHats(j) == 0 && SDL_GetNumJoystickAxes(j) == 2) d.caps |= INPUTHOST_CAP_AXIS_DPAD;
    }
    if (SDL_GetNumGamepadTouchpads(g) > 0) d.caps |= INPUTHOST_CAP_TOUCHPAD;
    if (SDL_GamepadHasSensor(g, SDL_SENSOR_GYRO) && SDL_SetGamepadSensorEnabled(g, SDL_SENSOR_GYRO, true)) d.caps |= INPUTHOST_CAP_GYRO;
    if (SDL_GamepadHasSensor(g, SDL_SENSOR_ACCEL) && SDL_SetGamepadSensorEnabled(g, SDL_SENSOR_ACCEL, true)) d.caps |= INPUTHOST_CAP_ACCEL;
    const char *name = SDL_GetGamepadName(g), *serial = SDL_GetGamepadSerial(g), *path = SDL_GetGamepadPath(g);
    char guid[40];
    SDL_GUIDToString(SDL_GetGamepadGUIDForID(jid), guid, sizeof guid);
    snprintf(d.name, sizeof d.name, "%s", name ? name : "Gamepad");
    snprintf(d.model, sizeof d.model, "%s", guid);
    snprintf(d.identity, sizeof d.identity, "%.39s/%.55s", guid, serial && serial[0] ? serial : path ? path : "");
    p->pad = g, p->jid = jid, p->ih = s->ih, p->rumble_failed = 0;
    snprintf(p->name, sizeof p->name, "%.47s", d.name);
    if (inputhost_be_add(s->ih, &d, &k_ops, p, &p->id) != INPUTHOST_OK) {
        SDL_CloseGamepad(g);
        p->pad = NULL, p->jid = 0, p->id = 0;
    }
}


int inputhost_sdl_event(InputhostSdl *s, const SDL_Event *e) {
    if (!s || !e) return 0;
    SdlPad *p;
    switch (e->type) {
    case SDL_EVENT_GAMEPAD_ADDED: pad_add(s, e->gdevice.which); return 0;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if ((p = by_jid(s, e->gdevice.which))) inputhost_be_remove(s->ih, p->id);   // (the core calls op_close)
        return 0;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (!(p = by_jid(s, e->gbutton.which))) return 0;
        inputhost_be_button(s->ih, p->id, e->gbutton.button, e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, 0);
        return inputhost_be_consumed(s->ih);
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (!(p = by_jid(s, e->gaxis.which))) return 0;
        inputhost_be_axis(s->ih, p->id, e->gaxis.axis, e->gaxis.value, 0);
        return inputhost_be_consumed(s->ih);
    case SDL_EVENT_GAMEPAD_SENSOR_UPDATE: {
        if (!(p = by_jid(s, e->gsensor.which))) return 0;
        int gyro = e->gsensor.sensor == SDL_SENSOR_GYRO;
        if (!gyro && e->gsensor.sensor != SDL_SENSOR_ACCEL) return 0;
        // SDL's pad frame (x right, y up, z toward the user; rad/s, m/s^2) to the library's (x right, y away, z up; turns/s, G)
        float k = gyro ? (float)(1 / (2.0 * 3.14159265358979323846)) : 1 / SDL_STANDARD_GRAVITY;
        const float *v = e->gsensor.data;
        float m[3] = {v[0] * k, -v[2] * k, v[1] * k};
        inputhost_be_sensor(s->ih, p->id, gyro ? INPUTHOST_SENSOR_GYRO : INPUTHOST_SENSOR_ACCEL, m, 0);
        return 0;
    }
    case SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN: case SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION: case SDL_EVENT_GAMEPAD_TOUCHPAD_UP:
        // x, y 0..1 from the top left; with two pads (Steam Deck, Steam Controller) 0 is the left one, 1 the right
        if (!(p = by_jid(s, e->gtouchpad.which))) return 0;
        inputhost_be_touchpad(s->ih, p->id, e->gtouchpad.touchpad, SDL_GetNumGamepadTouchpads(p->pad), e->gtouchpad.finger,
                              e->type != SDL_EVENT_GAMEPAD_TOUCHPAD_UP, e->gtouchpad.x, e->gtouchpad.y, 0);
        return 0;
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP:
        if ((int)e->key.scancode <= 0 || (int)e->key.scancode >= INPUTHOST_KEY_COUNT) return 0;
        inputhost_be_key(s->ih, 0, (int)e->key.scancode, e->type == SDL_EVENT_KEY_DOWN, e->key.repeat, 0);
        return inputhost_be_consumed(s->ih);
    case SDL_EVENT_TEXT_INPUT:
        if (e->text.text) inputhost_be_text(s->ih, 0, e->text.text);
        return 0;
    // the window's mouse and touch screens -> the guest touch surface (CONTRACTS 1.9), in window pixels. Not consumed:
    // a renderer's own menu may read them too (input-host ignores them while the game's input is masked). The events
    // SDL makes from the other kind (mouse from touch, touch from mouse) are skipped, so one press is one press.
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (e->button.button != SDL_BUTTON_LEFT || e->button.which == SDL_TOUCH_MOUSEID) return 0;
        SDL_Window *w = SDL_GetWindowFromID(e->button.windowID);
        float k = w ? SDL_GetWindowPixelDensity(w) : 1.0f;
        inputhost_be_touch(s->ih, 0, 0, e->button.down ? INPUTHOST_TOUCH_DOWN : INPUTHOST_TOUCH_UP, e->button.x * k, e->button.y * k, 1.0f, 0);
        return 0;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!(e->motion.state & SDL_BUTTON_LMASK) || e->motion.which == SDL_TOUCH_MOUSEID) return 0;
        SDL_Window *w = SDL_GetWindowFromID(e->motion.windowID);
        float k = w ? SDL_GetWindowPixelDensity(w) : 1.0f;
        inputhost_be_touch(s->ih, 0, 0, INPUTHOST_TOUCH_MOVE, e->motion.x * k, e->motion.y * k, 1.0f, 0);
        return 0;
    }
    case SDL_EVENT_FINGER_DOWN: case SDL_EVENT_FINGER_MOTION: case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_CANCELED: {
        if (e->tfinger.touchID == SDL_MOUSE_TOUCHID) return 0;
        SDL_Window *w = SDL_GetWindowFromID(e->tfinger.windowID);
        int pw = 0, phh = 0;
        if (!w || !SDL_GetWindowSizeInPixels(w, &pw, &phh) || pw <= 0 || phh <= 0) return 0;   // (x, y are 0..1 of the window)
        int ph = e->type == SDL_EVENT_FINGER_DOWN ? INPUTHOST_TOUCH_DOWN : e->type == SDL_EVENT_FINGER_MOTION ? INPUTHOST_TOUCH_MOVE
                 : e->type == SDL_EVENT_FINGER_UP ? INPUTHOST_TOUCH_UP : INPUTHOST_TOUCH_CANCEL;
        uint32_t tid = (uint32_t)e->tfinger.touchID ? (uint32_t)e->tfinger.touchID : 1u;   // (the touch screen: nonzero; 0 is the mouse)
        inputhost_be_touch(s->ih, tid, (int32_t)(e->tfinger.fingerID & 0x7fffffff), ph,
                           e->tfinger.x * (float)pw, e->tfinger.y * (float)phh, e->tfinger.pressure > 0 ? e->tfinger.pressure : 1.0f, 0);
        return 0;
    }
    default: return 0;
    }
}

InputhostErr inputhost_sdl_attach(InputhostInstance *ih, InputhostSdl **out) {
    if (out) *out = NULL;
    if (!ih || !out) return INPUTHOST_E_INVALID;
    InputhostSdl *s = calloc(1, sizeof *s);
    if (!s) return INPUTHOST_E_LIMIT;
    s->ih = ih;
    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) { free(s); return INPUTHOST_E_NO_DEVICE; }
        s->own_subsystem = 1;
    }
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n; i++) pad_add(s, ids[i]);
    SDL_free(ids);
    *out = s;
    return INPUTHOST_OK;
}

void inputhost_sdl_detach(InputhostSdl *s) {
    if (!s) return;
    for (int i = 0; i < MAX_PADS; i++) if (s->pads[i].pad) inputhost_be_remove(s->ih, s->pads[i].id);
    if (s->own_subsystem) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    free(s);
}

SDL_Gamepad *inputhost_sdl_gamepad(InputhostSdl *s, uint32_t device_id) {
    for (int i = 0; s && device_id && i < MAX_PADS; i++) if (s->pads[i].pad && s->pads[i].id == device_id) return s->pads[i].pad;
    return NULL;
}
