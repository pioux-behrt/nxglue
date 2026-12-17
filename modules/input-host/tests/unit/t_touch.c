// tests/unit/t_touch.c: the guest touch surface (CONTRACTS 1.9, r11; proposal input-host/20261214-screen-touch): the
// mouse and a touch screen through a fake drawn rectangle (inside, outside, edges, rotation, letterbox, hidden), one
// finger, the game-input mask, the virtual stylus (stick, gyro, touchpad), its menu rows, the CTR layout and the
// screen-swap action row; insets, tap rows and the stylus on insets (CONTRACTS 1.10). T0: the fake back end on a virtual clock.
// SPDX-License-Identifier: MIT
#include "tu.h"
#include "ctr_layout.h"
#include <math.h>
#include <stdlib.h>

#define SW 320u
#define SH 240u

static int mouse_held;
static void surface(void) { mouse_held = 0; CHECK_EQ(inputhost_touch_surface(tu.ih, SW, SH), INPUTHOST_OK); }
static void place(float x, float y, float w, float h, uint32_t rot, uint32_t visible) {
    InputhostTouchPlace p = {sizeof p, visible, x, y, w, h, rot, 0};
    CHECK_EQ(inputhost_touch_place(tu.ih, &p), INPUTHOST_OK);
}
// the point now: 1 when one is down (x, y, source, flags out)
static int pt(int32_t *x, int32_t *y, uint32_t *src, uint32_t *flags) {
    InputhostTouchPoint p[2] = {{sizeof p[0]}, {sizeof p[1]}};
    int n = -1;
    CHECK_EQ(inputhost_touch_state(tu.ih, p, 2, &n), INPUTHOST_OK);
    CHECK(n == 0 || n == 1);
    if (n) {
        if (x) *x = p[0].px;
        if (y) *y = p[0].py;
        if (src) *src = p[0].source;
        if (flags) *flags = p[0].flags;
        CHECK(p[0].px >= 0 && p[0].px < (int32_t)SW && p[0].py >= 0 && p[0].py < (int32_t)SH);
        CHECK(p[0].x >= 0 && p[0].x < 1 && p[0].y >= 0 && p[0].y < 1 && p[0].pressure == 1.0f && p[0].seq > 0);
    }
    return n;
}
// the mouse as a back end sends it: the first down is DOWN, then MOVE while held, UP on release
static void mouse(int down, float wx, float wy) {
    int ph = !down ? INPUTHOST_TOUCH_UP : mouse_held ? INPUTHOST_TOUCH_MOVE : INPUTHOST_TOUCH_DOWN;
    mouse_held = down;
    CHECK_EQ(inputhost_fake_touch(tu.fk, 0, 0, ph, wx, wy), 0);
}
static void at(int32_t ex, int32_t ey) {
    int32_t x = -1, y = -1;
    CHECK_EQ(pt(&x, &y, NULL, NULL), 1);
    CHECKF(x == ex && y == ey, "touch at %d %d, expected %d %d", x, y, ex, ey);
}

static void t_touch_args(void) {
    (void)tu_rumble;
    tu_open(1);
    int n = -1;
    CHECK_EQ(inputhost_touch_state(tu.ih, NULL, 0, &n), INPUTHOST_OK);   // (built: no longer E_NOT_SUPPORTED)
    CHECK_EQ(n, 0);
    CHECK_EQ(inputhost_touch_state(NULL, NULL, 0, &n), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    InputhostTouchPoint small = {4};
    CHECK_EQ(inputhost_touch_state(tu.ih, &small, 1, &n), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_touch_surface(tu.ih, 320, 0), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_touch_surface(tu.ih, 70000, 240), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    InputhostTouchPlace bad[] = {{4, 1, 0, 0, 10, 10, 0, 0}, {sizeof bad[0], 1, 0, 0, 0, 10, 0, 0},
                                 {sizeof bad[0], 1, 0, 0, 10, 10, 4, 0}, {sizeof bad[0], 1, 0, 0, 10, 10, 0, 1}};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK_EQ(inputhost_touch_place(tu.ih, &bad[i]), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_be_touch(tu.ih, 0, 0, 5, 1, 1, 1, 0), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_be_touch(tu.ih, 0, -1, INPUTHOST_TOUCH_DOWN, 1, 1, 1, 0), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_be_touch(tu.ih, 0, 0, INPUTHOST_TOUCH_DOWN, NAN, 1, 1, 0), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    InputhostTouchCursor c = {sizeof c};
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECK_EQ(c.active, 0);
    // no surface, or no place: a press does nothing
    mouse(1, 10, 10);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 10, 10);
    surface();
    mouse(1, 10, 10);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 10, 10);
    tu_close();
}

// A 2x drawn surface at (100, 50): inside maps to pixels, the far edge is the last pixel, a press outside does nothing,
// a drag past an edge stays on it
static void t_touch_mouse_inside_outside_edges(void) {
    tu_open(1);
    surface();
    place(100, 50, 640, 480, 0, 1);
    mouse(1, 100, 50);
    at(0, 0);
    uint32_t src = 0, fl = 9;
    CHECK_EQ(pt(NULL, NULL, &src, &fl), 1);
    CHECK_EQ(src, INPUTHOST_TOUCH_SRC_MOUSE);
    CHECK_EQ(fl, 0);
    mouse(1, 739.9f, 529.9f);
    at(319, 239);
    mouse(1, 421, 291);   // (2x: window 421 -> 160.5)
    at(160, 120);
    mouse(1, 2000, -5);   // (dragged out: the edge)
    at(319, 0);
    mouse(0, 2000, -5);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(1, 90, 60);     // (outside: nothing)
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(1, 200, 100);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);   // (a press that began outside stays nothing when it moves inside)
    mouse(0, 200, 100);
    mouse(1, 740, 300);   // (x = x + w is outside: the rectangle is half-open)
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 740, 300);
    tu_close();
}

// The image turned rot quarter turns clockwise: each corner of the drawn rectangle is the surface corner it shows
static void t_touch_rotation(void) {
    tu_open(1);
    surface();
    // rot 1: the drawn rectangle is 240 wide, 320 high (1x); the image's top-left is at the rectangle's top-right
    place(0, 0, 240, 320, 1, 1);
    mouse(1, 239.5f, 0.5f); at(0, 0);
    mouse(1, 239.5f, 319.5f); at(319, 0);
    mouse(1, 0.5f, 0.5f); at(0, 239);
    mouse(1, 0.5f, 319.5f); at(319, 239);
    mouse(0, 0, 0);
    place(0, 0, 320, 240, 2, 1);
    mouse(1, 319.5f, 239.5f); at(0, 0);
    mouse(1, 0.5f, 0.5f); at(319, 239);
    mouse(0, 0, 0);
    place(10, 20, 240, 320, 3, 1);
    mouse(1, 10.5f, 339.5f); at(0, 0);
    mouse(1, 10.5f, 20.5f); at(319, 0);
    mouse(1, 249.5f, 339.5f); at(0, 239);
    mouse(0, 0, 0);
    tu_close();
}

// Letterbox: a 4:3 surface centred in a 16:9 window; the bars are outside. Hidden: every point maps, clamped, flagged.
static void t_touch_letterbox_and_hidden(void) {
    tu_open(1);
    surface();
    place(240, 0, 1440, 1080, 0, 1);
    mouse(1, 100, 540);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 100, 540);
    mouse(1, 1800, 540);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 1800, 540);
    mouse(1, 960, 540);
    at(160, 120);
    mouse(0, 960, 540);
    place(240, 0, 1440, 1080, 0, 0);   // (not drawn: the last rectangle maps, clamped)
    mouse(1, 100, 540);
    uint32_t fl = 0;
    CHECK_EQ(pt(NULL, NULL, NULL, &fl), 1);
    CHECK_EQ(fl, INPUTHOST_TOUCHF_HIDDEN);
    at(0, 120);
    place(240, 0, 1440, 1080, 0, 1);   // (drawn again while held: the flag follows)
    CHECK_EQ(pt(NULL, NULL, NULL, &fl), 1);
    CHECK_EQ(fl, 0);
    CHECK_EQ(inputhost_touch_place(tu.ih, NULL), INPUTHOST_OK);   // (nowhere: released)
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 100, 540);
    tu_close();
}

// One finger: the first press owns the point; others wait until it is released
static void t_touch_one_finger(void) {
    tu_open(1);
    surface();
    place(0, 0, 320, 240, 0, 1);
    CHECK_EQ(inputhost_fake_touch(tu.fk, 7, 3, INPUTHOST_TOUCH_DOWN, 10.5f, 20.5f), 0);
    uint32_t src = 0;
    CHECK_EQ(pt(NULL, NULL, &src, NULL), 1);
    CHECK_EQ(src, INPUTHOST_TOUCH_SRC_SCREEN);
    mouse(1, 100, 100);   // (the mouse waits)
    at(10, 20);
    CHECK_EQ(inputhost_fake_touch(tu.fk, 7, 4, INPUTHOST_TOUCH_DOWN, 200, 200), 0);   // (another finger waits)
    at(10, 20);
    CHECK_EQ(inputhost_fake_touch(tu.fk, 7, 4, INPUTHOST_TOUCH_UP, 200, 200), 0);   // (its release changes nothing)
    at(10, 20);
    CHECK_EQ(inputhost_fake_touch(tu.fk, 7, 3, INPUTHOST_TOUCH_MOVE, 30.5f, 40.5f), 0);
    at(30, 40);
    CHECK_EQ(inputhost_fake_touch(tu.fk, 7, 3, INPUTHOST_TOUCH_UP, 30.5f, 40.5f), 0);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 100, 100);   // (the waiting mouse lets go; its next press takes the point)
    mouse(1, 100.5f, 100.5f);
    at(100, 100);
    CHECK_EQ(inputhost_touch_surface(tu.ih, 0, 0), INPUTHOST_OK);   // (no surface: released)
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 0, 0);
    tu_close();
}

// The game's input masked (focus away from the game): no new press, a held one is released
static void t_touch_masked(void) {
    tu_open(1);
    surface();
    place(0, 0, 320, 240, 0, 1);
    mouse(1, 5, 5);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 1);
    CHECK_EQ(inputhost_focus_set(tu.ih, INPUTHOST_FOCUS_UI), INPUTHOST_OK);
    tu_frame(1);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 5, 5);
    mouse(1, 5, 5);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 5, 5);
    CHECK_EQ(inputhost_focus_set(tu.ih, INPUTHOST_FOCUS_GAME), INPUTHOST_OK);
    mouse(1, 5, 5);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 1);
    mouse(0, 5, 5);
    tu_close();
}

// Off by default: the right stick and its press are the game's, no cursor
static void t_stylus_off_by_default(void) {
    tu_open(1);
    surface();
    place(0, 0, 320, 240, 0, 1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 32767);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_RSTICK, 1);
    tu_frame(3);
    InputhostPlayerState s = tu_st();
    CHECK(s.rx > 30000);
    CHECK(s.buttons & INPUTHOST_BTN_RSTICK);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    InputhostTouchCursor c = {sizeof c};
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECK_EQ(c.active, 0);
    tu_close();
}

// right_stick: the stick moves the cursor (full tilt crosses the width in 1 s at speed 1), the stick press touches at
// the cursor; neither reaches the game. The cursor stays inside.
static void t_stylus_stick_moves_and_presses(void) {
    tu_open(1);
    surface();
    place(100, 50, 640, 480, 0, 1);
    CHECK_EQ(inputhost_setting_set(tu.ih, "touch_stylus", "right_stick", INPUTHOST_ORIGIN_MENU), INPUTHOST_OK);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    InputhostTouchCursor c = {sizeof c};
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECK_EQ(c.active, 1);
    CHECK_EQ(c.x, 160);   // (starts at the centre)
    CHECK_EQ(c.y, 120);
    CHECK(c.wx > 419 && c.wx < 421 && c.wy > 289 && c.wy < 291);
    tu_frame(1);   // (the first frame starts the clock)
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 32767);
    tu_frame(15);   // (0.25 s)
    InputhostPlayerState s = tu_st();
    CHECK_EQ(s.rx, 0);   // (the stylus's stick)
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECKF(c.x >= 236 && c.x <= 242, "cursor x %d after 0.25 s at full tilt (expected 240)", c.x);
    CHECK_EQ(c.y, 120);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_RSTICK, 1);
    s = tu_st();
    CHECK(!(s.buttons & INPUTHOST_BTN_RSTICK));   // (the stylus button is not the game's)
    uint32_t src = 0;
    int32_t x = 0, y = 0;
    CHECK_EQ(pt(&x, &y, &src, NULL), 1);
    CHECK_EQ(src, INPUTHOST_TOUCH_SRC_STYLUS);
    CHECK_EQ(x, c.x);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 0);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RY, 32767);   // (raw y down: the cursor goes down while pressed: a drag)
    tu_frame(30);
    CHECK_EQ(pt(&x, &y, NULL, NULL), 1);
    CHECK_EQ(y, 239);   // (0.5 s x 320 px/s from 120: clamped to the last row)
    mouse(1, 101, 51);  // (the mouse waits while the stylus holds the point)
    CHECK_EQ(pt(&x, &y, &src, NULL), 1);
    CHECK_EQ(src, INPUTHOST_TOUCH_SRC_STYLUS);
    mouse(0, 101, 51);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_RSTICK, 0);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    CHECK(tu_logged("[inputhost] touch stylus: right stick"));
    tu_close();
}

// gyro: yaw left moves the cursor left (a quarter turn crosses the width at speed 1); left_stick leaves the right
// stick to the game
static void t_stylus_gyro_and_left_stick(void) {
    tu_open(1);
    surface();
    place(0, 0, 320, 240, 0, 1);
    CHECK_EQ(inputhost_setting_set(tu.ih, "touch_stylus", "gyro", INPUTHOST_ORIGIN_MENU), INPUTHOST_OK);
    InputhostFakePad p = {sizeof p, INPUTHOST_FAMILY_PLAYSTATION, INPUTHOST_CAP_GYRO | INPUTHOST_CAP_RUMBLE, 0, 0x054c, 0x0ce6, "Gyro pad", "g1", NULL};
    CHECK(inputhost_fake_pad_add(tu.fk, 1, &p));
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_SOUTH, 1);   // (use the pad: it owns the slot)
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_SOUTH, 0);
    tu_frame(1);
    const float yaw[3] = {0, 0, 0.25f};   // (turns/s about z: left)
    for (int i = 0; i < 30; i++) { inputhost_fake_sensor(tu.fk, 1, INPUTHOST_SENSOR_GYRO, yaw); tu_frame(1); }   // (0.5 s: 1/8 turn = half the width)
    InputhostTouchCursor c = {sizeof c};
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECKF(c.x <= 3, "cursor x %d after 1/8 turn left from the centre (expected 0)", c.x);
    CHECK_EQ(c.y, 120);
    CHECK_EQ(inputhost_setting_set(tu.ih, "touch_stylus", "left_stick", INPUTHOST_ORIGIN_MENU), INPUTHOST_OK);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 32767);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 32767);
    tu_frame(2);
    InputhostPlayerState s = tu_st();
    CHECK(s.rx > 30000);
    CHECK_EQ(s.lx, 0);
    CHECK(tu_logged("[inputhost] touch stylus: gyro"));
    tu_close();
}

// touchpad: the pad's touchpad is the surface (absolute); a finger down is a press; the pointer does not see it
static void t_stylus_touchpad(void) {
    tu_open(1);
    surface();
    CHECK_EQ(inputhost_setting_set(tu.ih, "touch_stylus", "touchpad", INPUTHOST_ORIGIN_MENU), INPUTHOST_OK);
    InputhostFakePad p = {sizeof p, INPUTHOST_FAMILY_PLAYSTATION, INPUTHOST_CAP_TOUCHPAD, 0, 0x054c, 0x0ce6, "Pad", "t1", NULL};
    CHECK(inputhost_fake_pad_add(tu.fk, 1, &p));
    CHECK_EQ(inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 1, 0.25f, 0.5f), 0);
    uint32_t src = 0;
    CHECK_EQ(pt(NULL, NULL, &src, NULL), 1);
    CHECK_EQ(src, INPUTHOST_TOUCH_SRC_TOUCHPAD);
    at(80, 120);
    CHECK_EQ(inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 1, 1.0f, 1.0f), 0);
    at(319, 239);
    CHECK_EQ(inputhost_fake_touchpad(tu.fk, 1, 0, 1, 1, 1, 0.0f, 0.0f), 0);   // (finger 1: not the surface's)
    at(319, 239);
    CHECK_EQ(inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 0, 1.0f, 1.0f), 0);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    InputhostTouchCursor c = {sizeof c};
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECK_EQ(c.active, 0);   // (no cursor: the finger is where it touches)
    tu_close();
}

// Menu rows: the stylus rows are listed when the game reads the touch screen, not for a motion-only game
static int has_row(const char *name) {
    InputhostMenuRow r[INPUTHOST_MENU_MAX_ROWS];
    for (int i = 0; i < INPUTHOST_MENU_MAX_ROWS; i++) r[i].size = sizeof r[i];
    int n = 0;
    CHECK_EQ(inputhost_menu_rows(tu.ih, INPUTHOST_MENU_ALL, r, INPUTHOST_MENU_MAX_ROWS, &n), INPUTHOST_OK);
    for (int i = 0; i < n; i++) if (!strcmp(r[i].name, name)) return 1;
    return 0;
}
static void t_stylus_menu_rows(void) {
    tu_open_cfg(1, INPUTHOST_CFG_TOUCH, 1, NULL);
    CHECK(has_row("touch_stylus") && has_row("touch_stylus_speed") && has_row("touch_stylus_button"));
    tu_close();
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, NULL);
    CHECK(has_row("pointer_source"));
    CHECK(!has_row("touch_stylus"));
    CHECK_EQ(inputhost_menu_game_uses(tu.ih, INPUTHOST_CFG_TOUCH), INPUTHOST_OK);
    CHECK(has_row("touch_stylus"));
    tu_close();
    InputhostMenuRow all[INPUTHOST_MENU_MAX_ROWS];
    for (int i = 0; i < INPUTHOST_MENU_MAX_ROWS; i++) all[i].size = sizeof all[i];
    int n = 0, found = 0;
    CHECK_EQ(inputhost_menu_rows_all(NULL, INPUTHOST_MENU_POINTER, all, INPUTHOST_MENU_MAX_ROWS, &n), INPUTHOST_OK);
    for (int i = 0; i < n; i++)
        if (!strcmp(all[i].name, "touch_stylus_button")) {
            found = 1;
            CHECK_EQ(all[i].choice_count, 1 + INPUTHOST_PADH_COUNT);
            const char *text = NULL;
            CHECK_EQ(inputhost_menu_choice(NULL, &all[i], all[i].def, NULL, NULL, &text), INPUTHOST_OK);
            CHECK_STR(text, "rstick");
        }
    CHECK(found);
}

// The CTR layout: positions, the console's names, defaults
static void t_ctr_layout(void) {
    memset(&tu, 0, sizeof tu);
    tu.now = 1000000000ull;
    tu.host = (InputhostHost){sizeof tu.host, NXGLUE_ABI, NULL, tu_log, tu_now, tu_notify, NULL, tu_dirty};
    InputhostConfig c = {sizeof c, NXGLUE_ABI, &tu.host, &inputhost_ctr_layout, 1, NULL, 0, INPUTHOST_CFG_TOUCH};
    CHECK_EQ(inputhost_create(&c, &tu.ih), INPUTHOST_OK);
    tu.fk = inputhost_fake_create(tu.ih, NULL);
    int a = inputhost_control_from_name(tu.ih, "a"), sel = inputhost_control_from_name(tu.ih, "select");
    int zr = inputhost_control_from_name(tu.ih, "zr");
    CHECK(a >= 0 && sel >= 0 && zr >= 0);
    CHECK_EQ(inputhost_control_from_name(tu.ih, "plus"), (uint64_t)(int64_t)-1);
    int h = -2;
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, a, &h), INPUTHOST_OK);
    CHECK_EQ(h, INPUTHOST_PADH_EAST);
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, sel, &h), INPUTHOST_OK);
    CHECK_EQ(h, INPUTHOST_PADH_BACK);
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, zr, &h), INPUTHOST_OK);
    CHECK_EQ(h, INPUTHOST_PADH_RTRIGGER);
    tu_pad(1, INPUTHOST_FAMILY_NINTENDO, "n1");
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 1);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_BACK, 1);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_RSTICK, 1);   // (no control on this console)
    InputhostPlayerState s = tu_st();
    CHECK_EQ(s.buttons, INPUTHOST_BTN_EAST | INPUTHOST_BTN_BACK);
    tu_close();
}

// The swap action row after the three screen rows: unbound, bindable, its own bit
static void t_screen_swap_action(void) {
    tu_open(1);
    enum { G = 3 };
    const InputhostActionDesc T[] = {INPUTHOST_SCREEN_ACTIONS(G), INPUTHOST_SCREEN_SWAP_ACTION(G)};
    CHECK_EQ(inputhost_actions_declare(tu.ih, T, INPUTHOST_SCREEN_ACTIONS_N + 1), INPUTHOST_OK);
    InputhostActionInfo ai = {sizeof ai};
    CHECK_EQ(inputhost_action_info(tu.ih, 0, 3, &ai), INPUTHOST_OK);
    CHECK_STR(ai.id, "screen_swap");
    CHECK_EQ(ai.pad, (uint64_t)(int64_t)-1);
    CHECK(ai.flags & INPUTHOST_ACT_WITHHOLD);
    CHECK_EQ(inputhost_action_group_enable(tu.ih, G, 1), INPUTHOST_OK);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    CHECK_EQ(inputhost_bind_set(tu.ih, 0, INPUTHOST_DEV_PAD, ai.control, INPUTHOST_PADH_MISC1), INPUTHOST_OK);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_MISC1, 1);
    uint32_t pressed = 0, held = 0;
    CHECK_EQ(inputhost_action_poll(tu.ih, 0, &pressed, &held), INPUTHOST_OK);
    CHECK_EQ(pressed, 1u << 3);
    tu_close();
}


// ---- insets, tap rows, stylus INSETS (CONTRACTS 1.10, r12; proposal input-host/20261215-screen-insets-touch)
static InputhostTouchInsets g_ins;
static void ins_clear(uint32_t stylus, uint32_t on) {
    memset(&g_ins, 0, sizeof g_ins);
    g_ins.size = sizeof g_ins, g_ins.stylus = stylus, g_ins.stylus_on = on;
}
static void ins_add(float x, float y, float w, float h, float sx, float sy, float sw, float sh, uint32_t rot, uint32_t flags) {
    InputhostTouchInset s = {x, y, w, h, sx, sy, sw, sh, rot, flags};
    g_ins.inset[g_ins.n++] = s;
}
static void ins_send(void) { CHECK_EQ(inputhost_touch_insets(tu.ih, &g_ins), INPUTHOST_OK); }
static uint32_t pt_flags(void) {
    uint32_t fl = 99;
    CHECK_EQ(pt(NULL, NULL, NULL, &fl), 1);
    return fl;
}

static void t_insets_args(void) {
    tu_open(1);
    surface();
    CHECK_EQ(inputhost_touch_insets(NULL, NULL), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_touch_insets(tu.ih, NULL), INPUTHOST_OK);
    InputhostTouchInsets *b = calloc(1, sizeof *b);
    CHECK(b);
    const InputhostTouchInset good = {0, 0, 10, 10, 0, 0, 10, 10, 0, 0};
    b->size = sizeof *b, b->n = 1, b->inset[0] = good;
    CHECK_EQ(inputhost_touch_insets(tu.ih, b), INPUTHOST_OK);
    b->size = 8;
    CHECK_EQ(inputhost_touch_insets(tu.ih, b), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    b->size = sizeof *b, b->n = INPUTHOST_TOUCH_MAX_INSETS + 1;
    CHECK_EQ(inputhost_touch_insets(tu.ih, b), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    b->n = 1, b->stylus = 2;
    CHECK_EQ(inputhost_touch_insets(tu.ih, b), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    b->stylus = 0, b->stylus_on = 2;
    CHECK_EQ(inputhost_touch_insets(tu.ih, b), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    b->stylus_on = 0;
    for (int k = 0; k < 6; k++) {
        InputhostTouchInset s = good;
        if (k == 0) s.w = 0;
        if (k == 1) s.sh = -1;
        if (k == 2) s.rot = 4;
        if (k == 3) s.flags = 2;
        if (k == 4) s.x = NAN;
        if (k == 5) s.sx = INFINITY;
        b->inset[0] = s;
        CHECK_EQ(inputhost_touch_insets(tu.ih, b), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    }
    free(b);
    InputhostTouchTaps t = {sizeof t, 1, {{0, INPUTHOST_TAP_TAP, 10, 10, 1, 0}}};
    CHECK_EQ(inputhost_touch_taps(NULL, &t), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_touch_taps(tu.ih, &t), INPUTHOST_OK);
    CHECK_EQ(inputhost_touch_taps(tu.ih, NULL), INPUTHOST_OK);
    for (int k = 0; k < 8; k++) {
        InputhostTouchTaps x = t;
        if (k == 0) x.size = 4;
        if (k == 1) x.n = INPUTHOST_TOUCH_MAX_TAPS + 1;
        if (k == 2) x.tap[0].action = INPUTHOST_MAX_ACTIONS;
        if (k == 3) x.tap[0].mode = 2;
        if (k == 4) x.tap[0].x = -1;
        if (k == 5) x.tap[0].y = 70000;
        if (k == 6) x.tap[0].active = 2;
        if (k == 7) x.tap[0].reserved = 1;
        CHECK_EQ(inputhost_touch_taps(tu.ih, &x), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    }
    tu_close();
}

// A press inside an inset maps through its crop; overlapping insets: the last drawn wins; a display-only inset is
// passed by; with the whole place hidden, a press on no inset does nothing
static void t_insets_inside_outside_order(void) {
    tu_open(1);
    surface();
    place(0, 300, 320, 240, 0, 0);
    ins_clear(INPUTHOST_STYLUS_WHOLE, 0);
    ins_add(10, 10, 100, 50, 0, 0, 200, 100, 0, 0);        // A: 2 surface pixels per window pixel
    ins_add(60, 20, 40, 40, 200, 100, 40, 40, 0, 0);       // B over A
    ins_add(0, 0, 30, 30, 280, 200, 40, 40, 0, INPUTHOST_INSETF_NOTOUCH);   // C over both, display only
    ins_send();
    mouse(1, 20, 15);
    at(20, 10);
    CHECK_EQ(pt_flags(), INPUTHOST_TOUCHF_INSET);
    mouse(0, 20, 15);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(1, 70, 30);
    at(210, 110);
    mouse(0, 70, 30);
    mouse(1, 500, 500);   // (no inset; the hidden whole place does not take it while an inset takes touch)
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 500, 500);
    mouse(1, 5, 5);       // (only C: display only)
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 5, 5);
    ins_clear(INPUTHOST_STYLUS_WHOLE, 0);
    ins_send();           // (no insets: the hidden whole place takes every press again)
    mouse(1, 500, 500);
    CHECK_EQ(pt_flags(), INPUTHOST_TOUCHF_HIDDEN);
    mouse(0, 500, 500);
    tu_close();
}

// A drag that starts on an inset follows the pointer at the inset's scale past the crop, clamped to the surface; the
// held point keeps its inset when the insets change or the whole place goes
static void t_insets_drag_leaves_crop(void) {
    tu_open(1);
    surface();
    ins_clear(INPUTHOST_STYLUS_WHOLE, 0);
    ins_add(10, 10, 100, 50, 0, 0, 200, 100, 0, 0);
    ins_send();           // (no whole place at all: insets alone take touch)
    mouse(1, 20, 15);
    at(20, 10);
    mouse(1, 200, 15);
    at(319, 10);
    mouse(1, -100, 15);
    at(0, 10);
    mouse(1, 60, 40);
    at(100, 60);
    mouse(1, 60, 200);
    at(100, 239);
    ins_clear(INPUTHOST_STYLUS_WHOLE, 0);
    ins_send();
    CHECK_EQ(inputhost_touch_place(tu.ih, NULL), INPUTHOST_OK);
    mouse(1, 35, 15);
    at(50, 10);
    mouse(0, 35, 15);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(1, 35, 15);     // (nothing drawn now)
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 35, 15);
    tu_close();
}

// rot 1: the crop's image turned a quarter clockwise into the inset (its top-left at the inset's top-right)
static void t_insets_rotation(void) {
    tu_open(1);
    surface();
    ins_clear(INPUTHOST_STYLUS_WHOLE, 0);
    ins_add(0, 0, 40, 80, 100, 50, 80, 40, 1, 0);
    ins_send();
    mouse(1, 30, 10);
    at(110, 60);
    mouse(0, 30, 10);
    mouse(1, 39.9f, 0);
    at(100, 50);
    mouse(0, 39.9f, 0);
    mouse(1, 0, 79.9f);   // (the crop's last pixel, not one past it)
    at(179, 89);
    mouse(0, 0, 79.9f);
    tu_close();
}

// Insets beside a shown whole place: each maps its own way; an inset over the place wins; outside both nothing
static void t_insets_with_whole_place(void) {
    tu_open(1);
    surface();
    place(400, 0, 320, 240, 0, 1);
    ins_clear(INPUTHOST_STYLUS_WHOLE, 0);
    ins_add(0, 0, 64, 64, 0, 0, 64, 64, 0, 0);
    ins_add(400, 0, 32, 32, 288, 208, 32, 32, 0, 0);
    ins_send();
    mouse(1, 410, 40);
    at(10, 40);
    CHECK_EQ(pt_flags(), 0);
    mouse(0, 410, 40);
    mouse(1, 10, 20);
    at(10, 20);
    CHECK_EQ(pt_flags(), INPUTHOST_TOUCHF_INSET);
    mouse(0, 10, 20);
    mouse(1, 405, 5);
    at(293, 213);
    mouse(0, 405, 5);
    mouse(1, 300, 300);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    mouse(0, 300, 300);
    tu_close();
}

// The whole place hidden, insets shown: a point on an inset is not HIDDEN and keeps its flag when the place changes;
// display-only insets leave the hidden place's catch-all as it was
static void t_insets_hidden_place(void) {
    tu_open(1);
    surface();
    place(0, 300, 320, 240, 0, 0);
    ins_clear(INPUTHOST_STYLUS_WHOLE, 0);
    ins_add(0, 0, 50, 50, 0, 0, 50, 50, 0, INPUTHOST_INSETF_NOTOUCH);
    ins_send();
    mouse(1, 500, 100);
    CHECK_EQ(pt_flags(), INPUTHOST_TOUCHF_HIDDEN);
    mouse(0, 500, 100);
    g_ins.inset[0].flags = 0;
    ins_send();
    mouse(1, 10, 10);
    at(10, 10);
    CHECK_EQ(pt_flags(), INPUTHOST_TOUCHF_INSET);
    place(0, 300, 320, 240, 0, 1);
    CHECK_EQ(pt_flags(), INPUTHOST_TOUCHF_INSET);
    place(0, 300, 320, 240, 0, 0);
    CHECK_EQ(pt_flags(), INPUTHOST_TOUCHF_INSET);
    mouse(0, 10, 10);
    tu_close();
}

// Tap rows: a TAP row touches its point for 2 presented frames, a HOLD row while held; inactive rows and groups that are
// off do nothing; a real touch takes the point from a tap, and a tap does not start while a real touch holds it
static void t_touch_taps(void) {
    tu_open(1);
    surface();
    place(0, 0, 320, 240, 0, 1);
    const InputhostActionDesc A[] = {
        {sizeof(InputhostActionDesc), "tap_map", "Map", INPUTHOST_PADH_NORTH, 0, INPUTHOST_ACT_WITHHOLD, 1},
        {sizeof(InputhostActionDesc), "tap_item", "Item", INPUTHOST_PADH_WEST, 0, INPUTHOST_ACT_WITHHOLD, 1}};
    CHECK_EQ(inputhost_actions_declare(tu.ih, A, 2), INPUTHOST_OK);
    CHECK_EQ(inputhost_action_group_enable(tu.ih, 1, 1), INPUTHOST_OK);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    InputhostTouchTaps T = {sizeof T, 3, {{0, INPUTHOST_TAP_TAP, 500, 10, 1, 0}, {1, INPUTHOST_TAP_HOLD, 5, 230, 1, 0},
                                          {0, INPUTHOST_TAP_HOLD, 1, 1, 1, 0}}};
    CHECK_EQ(inputhost_touch_taps(tu.ih, &T), INPUTHOST_OK);
    tu_frame(1);
    uint32_t src = 0;
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 1);
    CHECK_EQ(pt(NULL, NULL, &src, NULL), 1);
    CHECK_EQ(src, INPUTHOST_TOUCH_SRC_TAP);
    at(319, 10);          // (the first active row of the action; x clamped to the surface)
    tu_frame(1);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 1);
    tu_frame(1);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);   // (2 frames)
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 0);
    tu_frame(1);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_WEST, 1);
    at(5, 230);
    tu_frame(10);
    at(5, 230);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_WEST, 0);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    T.tap[1].active = 0;
    CHECK_EQ(inputhost_touch_taps(tu.ih, &T), INPUTHOST_OK);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_WEST, 1);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_WEST, 0);
    T.tap[1].active = 1;
    CHECK_EQ(inputhost_touch_taps(tu.ih, &T), INPUTHOST_OK);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_WEST, 1);   // (a real touch wins)
    at(5, 230);
    mouse(1, 100, 100);
    CHECK_EQ(pt(NULL, NULL, &src, NULL), 1);
    CHECK_EQ(src, INPUTHOST_TOUCH_SRC_MOUSE);
    at(100, 100);
    mouse(0, 100, 100);
    tu_frame(2);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);   // (the row is done until the next press)
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_WEST, 0);
    mouse(1, 50, 50);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 1);
    CHECK_EQ(pt(NULL, NULL, &src, NULL), 1);
    CHECK_EQ(src, INPUTHOST_TOUCH_SRC_MOUSE);
    mouse(0, 50, 50);
    tu_frame(1);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 0);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_WEST, 1);   // (a row going away lets go)
    at(5, 230);
    T.n = 1;
    CHECK_EQ(inputhost_touch_taps(tu.ih, &T), INPUTHOST_OK);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_WEST, 0);
    CHECK_EQ(inputhost_action_group_enable(tu.ih, 1, 0), INPUTHOST_OK);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 1);
    CHECK_EQ(pt(NULL, NULL, NULL, NULL), 0);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 0);
    tu_close();
}

// Stylus INSETS: with the whole place hidden the cursor moves in window space over the insets only, hops to the next
// inset in the stick's direction at an edge (not while pressing), presses through the inset's crop; the whole place
// shown again (a peek) gives the whole surface back from the same surface point
static void t_stylus_insets_hop(void) {
    tu_open(1);
    surface();
    place(0, 300, 320, 240, 0, 0);
    CHECK_EQ(inputhost_setting_set(tu.ih, "touch_stylus", "right_stick", INPUTHOST_ORIGIN_MENU), INPUTHOST_OK);
    ins_clear(INPUTHOST_STYLUS_INSETS, 0);
    ins_add(0, 0, 100, 100, 0, 0, 100, 100, 0, 0);
    ins_add(300, 0, 100, 100, 200, 140, 100, 100, 0, 0);
    ins_send();
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    InputhostTouchCursor c = {sizeof c};
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECK_EQ(c.active, 1);
    CHECKF(c.wx == 50 && c.wy == 50 && c.x == 50 && c.y == 50, "cursor %g %g (%d %d), expected inset 0's centre", (double)c.wx,
           (double)c.wy, c.x, c.y);
    tu_frame(1);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 32767);
    tu_frame(15);         // (0.25 s: a quarter of the inset's width)
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECKF(c.wx >= 73 && c.wx <= 77 && c.wy == 50, "cursor wx %g after 0.25 s (expected 75)", (double)c.wx);
    tu_frame(30);         // (past the right edge: on to inset 1)
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECKF(c.wx >= 300 && c.wx < 400 && c.x >= 200 && c.x < 300 && c.y >= 140 && c.y < 240, "cursor %g (%d %d) not on inset 1",
           (double)c.wx, c.x, c.y);
    CHECK(tu_logged("[inputhost] touch stylus hops to inset 1"));
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 0);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_RSTICK, 1);
    uint32_t src = 0, fl = 0;
    int32_t x = 0, y = 0;
    CHECK_EQ(pt(&x, &y, &src, &fl), 1);
    CHECK_EQ(src, INPUTHOST_TOUCH_SRC_STYLUS);
    CHECK_EQ(fl, INPUTHOST_TOUCHF_INSET);
    CHECK(x == c.x && y == c.y);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, -32767);
    tu_frame(60);         // (pressing: no hop, the drag stays on the inset)
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECKF(c.wx >= 300 && c.x == 200, "cursor %g (%d) left inset 1 while pressing", (double)c.wx, c.x);
    CHECK_EQ(pt(&x, NULL, NULL, NULL), 1);
    CHECK_EQ(x, 200);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_RSTICK, 0);
    tu_frame(2);          // (released: back to inset 0)
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECKF(c.wx < 100 && c.x < 100, "cursor %g (%d) not back on inset 0", (double)c.wx, c.x);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 0);
    tu_frame(1);
    int32_t sx = c.x, sy = c.y;
    place(0, 300, 320, 240, 0, 1);   // (peek: the whole surface, from the same point)
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECK(c.x == sx && c.y == sy && c.wy >= 300);
    tu_close();
}

// stylus_on: a state turns the stylus on (the right stick) while the player's touch_stylus stays off; off again, the
// stick is the game's
static void t_stylus_on_per_state(void) {
    tu_open(1);
    surface();
    place(0, 0, 320, 240, 0, 0);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    ins_clear(INPUTHOST_STYLUS_INSETS, 1);
    ins_add(0, 0, 100, 100, 0, 0, 100, 100, 0, 0);
    ins_send();
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 32767);
    tu_frame(2);
    InputhostPlayerState s = tu_st();
    CHECK_EQ(s.rx, 0);
    InputhostTouchCursor c = {sizeof c};
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECK_EQ(c.active, 1);
    InputhostSetting st = {sizeof st};
    CHECK_EQ(inputhost_setting_get(tu.ih, "touch_stylus", &st), INPUTHOST_OK);
    CHECK_EQ(st.i, 0);    // (the player's row is unchanged)
    g_ins.stylus_on = 0;
    ins_send();
    tu_frame(2);
    s = tu_st();
    CHECK(s.rx > 30000);
    CHECK_EQ(inputhost_touch_cursor(tu.ih, &c), INPUTHOST_OK);
    CHECK_EQ(c.active, 0);
    tu_close();
}

static const th_case cases[] = {
    TH_CASE(t_touch_args, "CONTRACTS 1.9"),
    TH_CASE(t_touch_mouse_inside_outside_edges, "CONTRACTS 1.9"),
    TH_CASE(t_touch_rotation, "CONTRACTS 1.9"),
    TH_CASE(t_touch_letterbox_and_hidden, "CONTRACTS 1.9"),
    TH_CASE(t_touch_one_finger, "CONTRACTS 1.9"),
    TH_CASE(t_touch_masked, "CONTRACTS 1.9"),
    TH_CASE(t_stylus_off_by_default, "CONTRACTS 1.9"),
    TH_CASE(t_stylus_stick_moves_and_presses, "CONTRACTS 1.9"),
    TH_CASE(t_stylus_gyro_and_left_stick, "CONTRACTS 1.9"),
    TH_CASE(t_stylus_touchpad, "CONTRACTS 1.9"),
    TH_CASE(t_stylus_menu_rows, "CONTRACTS 1.7, 1.9"),
    TH_CASE(t_ctr_layout, "design 3.4"),
    TH_CASE(t_screen_swap_action, "CONTRACTS 1.8"),
    TH_CASE(t_insets_args, "CONTRACTS 1.10"),
    TH_CASE(t_insets_inside_outside_order, "CONTRACTS 1.10"),
    TH_CASE(t_insets_drag_leaves_crop, "CONTRACTS 1.10"),
    TH_CASE(t_insets_rotation, "CONTRACTS 1.10"),
    TH_CASE(t_insets_with_whole_place, "CONTRACTS 1.10"),
    TH_CASE(t_insets_hidden_place, "CONTRACTS 1.10"),
    TH_CASE(t_touch_taps, "CONTRACTS 1.10"),
    TH_CASE(t_stylus_insets_hop, "CONTRACTS 1.10"),
    TH_CASE(t_stylus_on_per_state, "CONTRACTS 1.10"),
};
TH_MAIN(cases)
