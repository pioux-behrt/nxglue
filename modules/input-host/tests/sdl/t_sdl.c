// tests/sdl/t_sdl.c: T2 (design 9.1): the real SDL3 back end with no hardware: SDL's dummy video driver and virtual
// joysticks made by the test. Proves hotplug, identity and family, buttons / axes / sensors / keys reaching the
// player state, and the rumble and player-indicator call path back to the device.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "sdl/inputhost_sdl.h"
#include "inputhost_backend.h"
#include "switch_layout.h"

static InputhostInstance *ih;
static InputhostSdl *be;
static char logbuf[16384];
static int rumble_fail, rumbles, last_lo, last_hi, led = -99, consumed;

static void h_log(void *ctx, int level, const char *msg) {
    (void)ctx, (void)level;
    if (strlen(logbuf) + strlen(msg) < sizeof logbuf) strcat(logbuf, msg);
}
static const InputhostHost k_host = {sizeof(InputhostHost), NXGLUE_ABI, NULL, h_log, NULL, NULL, NULL, NULL};

static bool SDLCALL v_rumble(void *u, Uint16 lo, Uint16 hi) { (void)u; rumbles++, last_lo = lo, last_hi = hi; return !rumble_fail; }
static void SDLCALL v_index(void *u, int index) { (void)u; led = index; }

static void pump(void) {
    SDL_Event e;
    SDL_PumpEvents();
    while (SDL_PollEvent(&e)) consumed += inputhost_sdl_event(be, &e);
}
static void sdl_hints(void) {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    // Hide real pads plugged into the test box (a PS4 pad on the build host made device_count 2 and took the rumble):
    // an allow-list holding only an unused VID/PID makes the Linux and HIDAPI drivers ignore every physical gamepad.
    // The virtual driver does not consult the list, so the pads this test attaches still appear.
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, "0xffff/0xfffe");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
}
static void open_all(uint32_t flags) {
    sdl_hints();
    CHECKF(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD), "SDL_Init: %s", SDL_GetError());
    logbuf[0] = 0, rumble_fail = 0, rumbles = 0, led = -99, consumed = 0;
    InputhostConfig c = {sizeof c, NXGLUE_ABI, &k_host, &inputhost_switch_layout, 1, "T_", 0, flags,
                         INPUTHOST_BTN_RTRIGGER, INPUTHOST_BTN_RSTICK};
    CHECK_EQ(inputhost_create(&c, &ih), INPUTHOST_OK);
    inputhost_setting_set(ih, "stick_deadzone", "0", INPUTHOST_ORIGIN_PORT);
    CHECK_EQ(inputhost_sdl_attach(ih, &be), INPUTHOST_OK);
}
static void close_all(void) {
    inputhost_sdl_detach(be);
    inputhost_destroy(ih);
    SDL_Quit();
}
static SDL_JoystickID vpad(Uint16 vendor, Uint16 product, const char *name, int sensors) {
    static const SDL_VirtualJoystickSensorDesc sd[2] = {{SDL_SENSOR_GYRO, 200.0f}, {SDL_SENSOR_ACCEL, 200.0f}};
    SDL_VirtualJoystickDesc d;
    SDL_INIT_INTERFACE(&d);
    d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    d.naxes = SDL_GAMEPAD_AXIS_COUNT, d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    d.vendor_id = vendor, d.product_id = product, d.name = name;
    d.Rumble = v_rumble, d.SetPlayerIndex = v_index;
    if (sensors) d.nsensors = 2, d.sensors = sd;
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
    CHECKF(id != 0, "SDL_AttachVirtualJoystick: %s", SDL_GetError());
    pump();
    return id;
}
static SDL_JoystickID vpad_touch(const char *name, int ntouchpads) {
    static const SDL_VirtualJoystickTouchpadDesc td[2] = {{2, {0, 0, 0}}, {2, {0, 0, 0}}};
    SDL_VirtualJoystickDesc d;
    SDL_INIT_INTERFACE(&d);
    d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    d.naxes = SDL_GAMEPAD_AXIS_COUNT, d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    d.vendor_id = 0x054c, d.product_id = 0x0ce6, d.name = name;
    d.ntouchpads = (Uint16)ntouchpads, d.touchpads = td;
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
    CHECKF(id != 0, "SDL_AttachVirtualJoystick: %s", SDL_GetError());
    pump();
    return id;
}
static InputhostPlayerState st(void) {
    InputhostPlayerState s = {sizeof s};
    CHECK_EQ(inputhost_player_state(ih, 0, &s), INPUTHOST_OK);
    return s;
}
static InputhostPlayerInfo info(void) {
    InputhostPlayerInfo p = {sizeof p};
    CHECK_EQ(inputhost_player_info(ih, 0, &p), INPUTHOST_OK);
    return p;
}

static void t_hotplug_buttons_axes(void) {
    open_all(0);
    CHECK_EQ(info().device_count, 0);   // keyboard only
    SDL_JoystickID a = vpad(0x045e, 0x02ea, "Virtual X", 0);
    InputhostPlayerInfo pi = info();
    CHECK_EQ(pi.device_count, 1);
    CHECK(!strcmp(pi.name, "Virtual X"));
    CHECK_EQ(pi.family, INPUTHOST_FAMILY_XBOX);
    CHECK(pi.caps & INPUTHOST_CAP_RUMBLE);
    SDL_Joystick *j = SDL_GetJoystickFromID(a);
    CHECK(j != NULL);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_EAST, true);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 32767);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTY, 32767);   // (down in SDL: y up is negative for the player)
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767);
    pump();
    InputhostPlayerState s = st();
    CHECK(s.buttons & INPUTHOST_BTN_EAST);
    CHECK(s.buttons & INPUTHOST_BTN_RTRIGGER);
    CHECK(s.lx > 20000 && s.ly < -20000);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_EAST, false);
    pump();
    CHECK(!(st().buttons & INPUTHOST_BTN_EAST));
    // a second pad drives the same player (policy single), and stays when the first one leaves (never stuck)
    SDL_JoystickID b = vpad(0x054c, 0x0ce6, "Virtual P", 0);
    CHECK_EQ(info().device_count, 2);
    SDL_Joystick *jb = SDL_GetJoystickFromID(b);
    SDL_SetJoystickVirtualButton(jb, SDL_GAMEPAD_BUTTON_SOUTH, true);
    pump();
    CHECK(st().buttons & INPUTHOST_BTN_SOUTH);
    CHECK_EQ(info().family, INPUTHOST_FAMILY_PLAYSTATION);   // (the last used pad owns the prompts)
    SDL_DetachVirtualJoystick(a);
    pump();
    CHECK_EQ(info().device_count, 1);
    CHECK(st().buttons & INPUTHOST_BTN_SOUTH);
    CHECK(!(st().buttons & INPUTHOST_BTN_RTRIGGER));   // (the removed pad's held controls are gone)
    SDL_DetachVirtualJoystick(b);
    pump();
    CHECK_EQ(info().device_count, 0);
    CHECK_EQ(st().connected, 1);   // (the keyboard still drives player 1)
    close_all();
}
static void t_present_at_start_once(void) {
    sdl_hints();
    CHECK(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD));
    SDL_VirtualJoystickDesc d;
    SDL_INIT_INTERFACE(&d);
    d.type = SDL_JOYSTICK_TYPE_GAMEPAD, d.naxes = SDL_GAMEPAD_AXIS_COUNT, d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT, d.name = "Early";
    CHECK(SDL_AttachVirtualJoystick(&d) != 0);
    InputhostConfig c = {sizeof c, NXGLUE_ABI, &k_host, NULL, 1, NULL, 0, 0, 0, 0};
    CHECK_EQ(inputhost_create(&c, &ih), INPUTHOST_OK);
    CHECK_EQ(inputhost_sdl_attach(ih, &be), INPUTHOST_OK);
    CHECK_EQ(info().device_count, 1);   // enumerated at attach
    pump();                             // its ADDED event comes too: not a second device
    CHECK_EQ(info().device_count, 1);
    close_all();
}
static void t_rumble_and_indicator_reach_the_device(void) {
    open_all(0);
    vpad(0x045e, 0x02ea, "Virtual X", 0);
    CHECK_EQ(led, 0);   // rule 19: the pad's indicator follows the slot
    InputhostRumble r = {sizeof r, 0.5f, 0.25f, 160, 320};
    CHECK_EQ(inputhost_rumble(ih, 0, 0, &r), INPUTHOST_OK);
    CHECK(rumbles >= 1 && last_lo > 0 && last_hi > 0);
    int n = rumbles;
    inputhost_rumble_stop_all(ih);
    CHECK(rumbles > n && last_lo == 0 && last_hi == 0);
    close_all();
}
static void t_rumble_failure_logged_once(void) {
    open_all(0);
    vpad(0x045e, 0x02ea, "Virtual X", 0);
    rumble_fail = 1;
    InputhostRumble r = {sizeof r, 0.5f, 0.25f, 160, 320};
    CHECK_EQ(inputhost_rumble(ih, 0, 0, &r), INPUTHOST_OK);
    inputhost_rumble_stop_all(ih);
    CHECK(rumbles >= 2);
    const char *a = strstr(logbuf, "SDL_RumbleGamepad");
    CHECKF(a != NULL, "no failure line: %s", logbuf);
    CHECKF(a && !strstr(a + 1, "SDL_RumbleGamepad"), "logged more than once: %s", logbuf);
    CHECK(strstr(logbuf, "Virtual X") != NULL);
    close_all();
}
static void t_keys_and_text(void) {
    open_all(0);
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN, e.key.scancode = SDL_SCANCODE_K, e.key.down = true;   // K = A in the Switch layout
    SDL_PushEvent(&e);
    pump();
    CHECK(st().buttons & INPUTHOST_BTN_EAST);
    e.type = SDL_EVENT_KEY_UP, e.key.down = false;
    SDL_PushEvent(&e);
    pump();
    CHECK(!(st().buttons & INPUTHOST_BTN_EAST));
    SDL_zero(e);
    e.type = SDL_EVENT_TEXT_INPUT, e.text.text = "hi";
    SDL_PushEvent(&e);
    pump();
    char t[16];
    CHECK_EQ(inputhost_text_next(ih, t, sizeof t), INPUTHOST_OK);
    CHECK(!strcmp(t, "hi"));
    close_all();
}
static void t_capture_consumes_the_event(void) {
    open_all(0);
    SDL_JoystickID a = vpad(0x045e, 0x02ea, "Virtual X", 0);
    CHECK_EQ(inputhost_capture_begin(ih, 0, INPUTHOST_DEV_PAD, 0, 5000), INPUTHOST_OK);
    consumed = 0;
    SDL_SetJoystickVirtualButton(SDL_GetJoystickFromID(a), SDL_GAMEPAD_BUTTON_NORTH, true);
    pump();
    CHECK(consumed >= 1);
    int host = -1;
    CHECK_EQ(inputhost_bind_get(ih, 0, INPUTHOST_DEV_PAD, 0, &host), INPUTHOST_OK);
    CHECK_EQ(host, INPUTHOST_PADH_NORTH);
    close_all();
}
static void t_sensors_in_the_motion_frame(void) {
    open_all(INPUTHOST_CFG_POINTER);
    SDL_JoystickID a = vpad(0x054c, 0x0ce6, "Virtual P", 1);
    InputhostPlayerInfo pi = info();
    if (!(pi.caps & INPUTHOST_CAP_GYRO)) { close_all(); TH_SKIP("this SDL gives a virtual pad no sensors"); }
    SDL_Joystick *j = SDL_GetJoystickFromID(a);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_NORTH, true);   // (used: it owns the slot)
    pump();
    float g[3] = {6.2831853f, 0, -3.1415927f}, acc[3] = {0, SDL_STANDARD_GRAVITY, 0};   // 1 turn/s about x, -0.5 about z
    CHECK(SDL_SendJoystickVirtualSensorData(j, SDL_SENSOR_GYRO, SDL_GetTicksNS(), g, 3));
    CHECK(SDL_SendJoystickVirtualSensorData(j, SDL_SENSOR_ACCEL, SDL_GetTicksNS(), acc, 3));
    pump();
    SDL_Delay(12);
    InputhostMotionSample s[4];
    int n = 0;
    CHECK_EQ(inputhost_motion_read(ih, 0, 0, 0, s, 4, &n), INPUTHOST_OK);
    CHECK(n >= 1);
    CHECKF(s[0].gyro[0] > 0.99f && s[0].gyro[0] < 1.01f && s[0].gyro[1] > 0.49f && s[0].gyro[1] < 0.51f && s[0].gyro[2] == 0,
           "gyro %f %f %f flags %x", (double)s[0].gyro[0], (double)s[0].gyro[1], (double)s[0].gyro[2], s[0].flags);
    CHECKF(s[0].accel[2] > 0.99f && s[0].accel[2] < 1.01f, "accel z %f", (double)s[0].accel[2]);   // flat: 1 G on z up
    close_all();
}
static float yaw_after(SDL_Joystick *j, int touchpad, float x0, float x1) {
    InputhostMotionSample s[8];
    int n = 0;
    SDL_Delay(6);
    CHECK_EQ(inputhost_motion_read(ih, 0, 0, 0, s, 1, &n), INPUTHOST_OK);
    float a0 = n ? s[0].angle[2] : 0;
    SDL_SetJoystickVirtualTouchpad(j, touchpad, 0, true, x0, 0.5f, 1.0f);
    pump();
    SDL_SetJoystickVirtualTouchpad(j, touchpad, 0, true, x1, 0.5f, 1.0f);
    pump();
    SDL_SetJoystickVirtualTouchpad(j, touchpad, 0, false, x1, 0.5f, 0.0f);
    pump();
    SDL_Delay(6);
    CHECK_EQ(inputhost_motion_read(ih, 0, 0, 0, s, 1, &n), INPUTHOST_OK);
    CHECK(n == 1);
    return s[0].angle[2] - a0;
}
static void t_touchpad_events_reach_the_pointer(void) {
    open_all(INPUTHOST_CFG_POINTER);
    SDL_JoystickID a = vpad_touch("Virtual T", 1);
    InputhostPlayerInfo pi = info();
    if (!(pi.caps & INPUTHOST_CAP_TOUCHPAD)) { close_all(); TH_SKIP("this SDL gives a virtual pad no touchpad"); }
    SDL_Joystick *j = SDL_GetJoystickFromID(a);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_NORTH, true);   // (used: it owns the slot)
    pump();
    InputhostPointer p = {sizeof p};
    CHECK_EQ(inputhost_pointer_state(ih, 0, &p), INPUTHOST_OK);
    CHECK_EQ(p.source, 3);   // (auto: the touchpad)
    float d = yaw_after(j, 0, 0.3f, 0.5f);   // drag right 0.2 of the pad: yaw right 0.03 turns
    CHECKF(d < -0.0299f && d > -0.0301f, "yaw %f", (double)d);
    // the pad click presses the port's pointer press
    inputhost_setting_set(ih, "pointer_touchpad_click", "zr", INPUTHOST_ORIGIN_PORT);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_TOUCHPAD, true);
    pump();
    CHECK(st().buttons & INPUTHOST_BTN_RTRIGGER);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_TOUCHPAD, false);
    pump();
    SDL_DetachVirtualJoystick(a);
    pump();
    // two touchpads (as SDL's Steam Deck driver reports): the right one (index 1) by default
    SDL_JoystickID b = vpad_touch("Virtual D", 2);
    SDL_Joystick *jb = SDL_GetJoystickFromID(b);
    SDL_SetJoystickVirtualButton(jb, SDL_GAMEPAD_BUTTON_NORTH, true);
    pump();
    d = yaw_after(jb, 0, 0.3f, 0.5f);
    CHECKF(d == 0, "left pad moved the pointer: %f", (double)d);
    d = yaw_after(jb, 1, 0.3f, 0.5f);
    CHECKF(d < -0.0299f && d > -0.0301f, "yaw %f", (double)d);
    close_all();
}

// The window's mouse and touch screen reach the touch surface (CONTRACTS 1.9): no window = density 1; SDL's events made
// from the other kind are skipped; right button and plain moves do nothing
static int touch_n(int32_t *x, int32_t *y, uint32_t *src) {
    InputhostTouchPoint p = {sizeof p};
    int n = 0;
    CHECK_EQ(inputhost_touch_state(ih, &p, 1, &n), INPUTHOST_OK);
    if (n) *x = p.px, *y = p.py, *src = p.source;
    return n;
}
static void t_mouse_and_fingers_reach_the_touch_surface(void) {
    open_all(INPUTHOST_CFG_TOUCH);
    CHECK_EQ(inputhost_touch_surface(ih, 320, 240), INPUTHOST_OK);
    InputhostTouchPlace pl = {sizeof pl, 1, 0, 0, 640, 480, 0, 0};
    CHECK_EQ(inputhost_touch_place(ih, &pl), INPUTHOST_OK);
    int32_t x = -1, y = -1;
    uint32_t src = 0;
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_MOTION, e.motion.x = 100, e.motion.y = 100;   // (no button: nothing)
    inputhost_sdl_event(be, &e);
    CHECK_EQ(touch_n(&x, &y, &src), 0);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN, e.button.button = SDL_BUTTON_RIGHT, e.button.down = true, e.button.x = 100, e.button.y = 100;
    inputhost_sdl_event(be, &e);
    CHECK_EQ(touch_n(&x, &y, &src), 0);
    e.button.button = SDL_BUTTON_LEFT, e.button.which = SDL_TOUCH_MOUSEID;   // (made from a touch: skipped)
    inputhost_sdl_event(be, &e);
    CHECK_EQ(touch_n(&x, &y, &src), 0);
    e.button.which = 1;
    inputhost_sdl_event(be, &e);
    CHECK_EQ(touch_n(&x, &y, &src), 1);
    CHECK(x == 50 && y == 50 && src == INPUTHOST_TOUCH_SRC_MOUSE);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_MOTION, e.motion.state = SDL_BUTTON_LMASK, e.motion.which = 1, e.motion.x = 300, e.motion.y = 20;
    inputhost_sdl_event(be, &e);
    CHECK_EQ(touch_n(&x, &y, &src), 1);
    CHECK(x == 150 && y == 10);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP, e.button.button = SDL_BUTTON_LEFT, e.button.which = 1;
    inputhost_sdl_event(be, &e);
    CHECK_EQ(touch_n(&x, &y, &src), 0);
    SDL_zero(e);   // (a finger with no window: the window size is unknown, skipped)
    e.type = SDL_EVENT_FINGER_DOWN, e.tfinger.touchID = 5, e.tfinger.fingerID = 1, e.tfinger.x = 0.5f, e.tfinger.y = 0.5f;
    inputhost_sdl_event(be, &e);
    CHECK_EQ(touch_n(&x, &y, &src), 0);
    close_all();
}
static const th_case cases[] = {
    TH_CASE(t_hotplug_buttons_axes, "design 9.1 T2, CONTRACTS 3 #14-#18"),
    TH_CASE(t_present_at_start_once, "design 9.1 T2 hotplug order"),
    TH_CASE(t_rumble_and_indicator_reach_the_device, "CONTRACTS 3 #8 #19"),
    TH_CASE(t_rumble_failure_logged_once, "back-end log seam (v0.2.1 diagnostic)"),
    TH_CASE(t_keys_and_text, "design 3.2 key codes"),
    TH_CASE(t_capture_consumes_the_event, "CONTRACTS 2.2 consumed"),
    TH_CASE(t_sensors_in_the_motion_frame, "CONTRACTS 2.3"),
    TH_CASE(t_touchpad_events_reach_the_pointer, "proposal touchpad pointer"),
    TH_CASE(t_mouse_and_fingers_reach_the_touch_surface, "CONTRACTS 1.9"),
};
TH_MAIN(cases)
