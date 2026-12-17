// src/core/touch.c: the guest touch surface (CONTRACTS 1.9, r11; proposal input-host/20261214-screen-touch).
//
// The port declares the surface's size (inputhost_touch_surface: its console's touch screen pixels, a port value) and,
// each frame, where the renderer drew it in the window (inputhost_touch_place: the drawn rectangle and its quarter
// turns, as the renderer's screen rectangles report them). One point at a time reaches the game:
//   - the mouse's left button and a touch screen's fingers (inputhost_be_touch, window pixels): a press inside
//     the drawn rectangle starts the point, a press outside it (the other screen, letterbox bars) does nothing; while
//     held, a move past an edge stays on the edge pixel. While the surface is not drawn (visible 0) every press maps
//     through the last rectangle, clamped, flagged INPUTHOST_TOUCHF_HIDDEN (so the game still gets touch);
//   - a pad's touchpad (touch_stylus = touchpad): the whole pad is the whole surface, a finger down is a press;
//   - the virtual stylus (touch_stylus = right_stick, left_stick or gyro): the stick (or the pad's gyro) moves a cursor
//     at touch_stylus_speed, touch_stylus_button presses at the cursor; the stick and the button do not reach the game.
// The first source to press owns the point until it releases; the others wait. Nothing starts while the game's input
// is masked (the menu's gate, a focus other than the game), and a held point is released then.
// Insets (CONTRACTS 1.10, r12; proposal input-host/20261215-screen-insets-touch): inputhost_touch_insets adds up to 32
// more drawn places, each a crop of the surface; a press on one (tested before the whole place, last drawn first)
// maps through it and, while held, follows the pointer at its scale, clamped to the surface (not the crop). Tap rows
// (inputhost_touch_taps) press a surface point while a port action is pressed; a real touch takes the point from a
// tap. Stylus mode INSETS keeps the cursor on the insets (window space) while the whole place is not shown.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <string.h>

#include "internal.h"

#define STALE_NS 100000000ull
#define GYRO_SPAN 4.0f   // gyro: surface widths per turn at touch_stylus_speed 1 (a quarter turn crosses it)
#define EDGE 0.99999f    // the last pixel's inside (1.0 would be one past it)

static const char *const k_mode_word[] = {"off", "right stick", "left stick", "gyro", "touchpad"};
static const char *const k_src_word[] = {"?", "mouse", "touch screen", "pad touchpad", "stylus", "tap"};

void ih__touch_init(InputhostInstance *ih) {
    memset(&ih->tc, 0, sizeof ih->tc);
    ih->tc.cx = ih->tc.cy = 0.5f, ih->tc.logged = -1;
}

static int game_masked(const InputhostInstance *ih) {
    return ((ih->flags & INPUTHOST_CFG_UI_GATE) && ih->ui_mask) || ih->focus != INPUTHOST_FOCUS_GAME;
}
static float clamp01(float v) { return !(v > 0) ? 0 : v > EDGE ? EDGE : v; }

int ih__stylus_mode(InputhostInstance *ih) {
    int m = ih->tc.w ? ih->set[S_TOUCH_STYLUS].i : 0;
    if (m < 0 || m > 4) m = 0;
    if (!m && ih->tc.w && ih->tc.ins.stylus_on) m = 1;   // (the port's state turns it on: the right stick; row unchanged)
    if (m != ih->tc.logged) {
        if (ih->tc.logged >= 0 || m) ih__log(ih, 2, "[inputhost] touch stylus: %s\n", k_mode_word[m]);
        ih->tc.logged = m;
    }
    return m;
}
int ih__stylus_host_bit(const InputhostInstance *ih) { return ih->set[S_TOUCH_STYLUS_BUTTON].i - 1; }   // (choice 0 = none)

// A window point to the surface (0..1, the image's own orientation): 1 when it is inside the drawn rectangle.
// Rotation as the renderer's: the image turned rot quarter turns clockwise into the rectangle.
// A point of the drawn rectangle (px, py, 0..1 of it) to the image (u, v) and back, by rot (affine: any values)
static void rot_fwd(uint32_t rot, float px, float py, float *u, float *v) {
    switch (rot) {
    case 1: *u = py, *v = 1 - px; break;
    case 2: *u = 1 - px, *v = 1 - py; break;
    case 3: *u = 1 - py, *v = px; break;
    default: *u = px, *v = py; break;
    }
}
static void rot_back(uint32_t rot, float u, float v, float *px, float *py) {
    switch (rot) {
    case 1: *px = 1 - v, *py = u; break;
    case 2: *px = 1 - u, *py = 1 - v; break;
    case 3: *px = v, *py = 1 - u; break;
    default: *px = u, *py = v; break;
    }
}
static int to_surface(const InputhostTouchPlace *p, float wx, float wy, float *u, float *v) {
    float px = (wx - p->x) / p->w, py = (wy - p->y) / p->h;
    int in = px >= 0 && px < 1 && py >= 0 && py < 1;
    rot_fwd(p->rot, clamp01(px), clamp01(py), u, v);
    *u = clamp01(*u), *v = clamp01(*v);
    return in;
}
static void to_window(const InputhostTouchPlace *p, float u, float v, float *wx, float *wy) {
    float px, py;
    rot_back(p->rot, u, v, &px, &py);
    *wx = p->x + px * p->w, *wy = p->y + py * p->h;
}

// ---- insets
// A window point through an inset to the surface (0..1, clamped to the surface): 1 when it is inside the inset. Inside,
// the point stays on the crop's pixels; outside (a held drag) it goes on at the inset's scale.
static int inset_map(const InputhostTouchInset *s, uint32_t w, uint32_t h, float wx, float wy, float *U, float *V) {
    float px = (wx - s->x) / s->w, py = (wy - s->y) / s->h, u, v;
    int in = px >= 0 && px < 1 && py >= 0 && py < 1;
    rot_fwd(s->rot, px, py, &u, &v);
    if (in) u = clamp01(u), v = clamp01(v);
    *U = clamp01((s->sx + u * s->sw) / (float)w), *V = clamp01((s->sy + v * s->sh) / (float)h);
    return in;
}
static int inset_touchable(const struct IhTouch *tc, int i) {
    return i >= 0 && (uint32_t)i < tc->ins.n && !(tc->ins.inset[i].flags & INPUTHOST_INSETF_NOTOUCH);
}
static int insets_touchable(const struct IhTouch *tc) {
    for (uint32_t i = 0; i < tc->ins.n; i++) if (inset_touchable(tc, (int)i)) return 1;
    return 0;
}
// The inset a window point is on (the last drawn first), -1 none
static int inset_hit(const struct IhTouch *tc, float wx, float wy) {
    for (int i = (int)tc->ins.n - 1; i >= 0; i--) {
        const InputhostTouchInset *s = &tc->ins.inset[i];
        if (inset_touchable(tc, i) && wx >= s->x && wx < s->x + s->w && wy >= s->y && wy < s->y + s->h) return i;
    }
    return -1;
}
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// Stylus mode INSETS: is the cursor on the insets now (a stick or gyro stylus, the whole place not shown, an inset
// that takes touch)? On entry the cursor goes to the inset showing its surface point (else the first one's centre);
// while confined, the surface point (cx, cy) follows the window cursor (si, srx, sry).
static int stylus_conf(InputhostInstance *ih, int m) {
    struct IhTouch *tc = &ih->tc;
    int conf = tc->ins.stylus == INPUTHOST_STYLUS_INSETS && m >= 1 && m <= 3 && !(tc->place.size && tc->place.visible) &&
               insets_touchable(tc);
    if (conf && (!tc->sconf || !inset_touchable(tc, tc->si))) {
        int pick = -1;
        for (int i = (int)tc->ins.n - 1; i >= 0 && pick < 0; i--) {
            const InputhostTouchInset *s = &tc->ins.inset[i];
            float u = (tc->cx * (float)tc->w - s->sx) / s->sw, v = (tc->cy * (float)tc->h - s->sy) / s->sh;
            if (inset_touchable(tc, i) && u >= 0 && u < 1 && v >= 0 && v < 1) pick = i, rot_back(s->rot, u, v, &tc->srx, &tc->sry);
        }
        for (int i = 0; pick < 0 && (uint32_t)i < tc->ins.n; i++)
            if (inset_touchable(tc, i)) pick = i, tc->srx = tc->sry = 0.5f;
        tc->si = pick;
        ih__log(ih, 3, "[inputhost] touch stylus on inset %d\n", pick);
    }
    tc->sconf = conf;
    if (conf) {
        const InputhostTouchInset *s = &tc->ins.inset[tc->si];
        tc->srx = clamp01(tc->srx), tc->sry = clamp01(tc->sry);
        inset_map(s, tc->w, tc->h, s->x + tc->srx * s->w, s->y + tc->sry * s->h, &tc->cx, &tc->cy);
    }
    return conf;
}
// The next inset from the cursor (window cx, cy) in the direction (dx, dy): its centre ahead of the cursor, the
// nearest by distance to its rectangle plus the centre's distance off the line. -1 none.
static int stylus_hop(const struct IhTouch *tc, float cx, float cy, float dx, float dy) {
    float dl = sqrtf(dx * dx + dy * dy), best_s = 0;
    int best = -1;
    if (!(dl > 0)) return -1;
    dx /= dl, dy /= dl;
    for (int j = 0; (uint32_t)j < tc->ins.n; j++) {
        if (j == tc->si || !inset_touchable(tc, j)) continue;
        const InputhostTouchInset *s = &tc->ins.inset[j];
        float mx = s->x + s->w / 2 - cx, my = s->y + s->h / 2 - cy;
        if (mx * dx + my * dy <= 0) continue;
        float qx = clampf(cx, s->x, s->x + s->w) - cx, qy = clampf(cy, s->y, s->y + s->h) - cy;
        float sc = sqrtf(qx * qx + qy * qy) + fabsf(mx * dy - my * dx);
        if (best < 0 || sc < best_s) best = j, best_s = sc;
    }
    return best;
}

static void release(InputhostInstance *ih, const char *why) {
    if (!ih->tc.down) return;
    ih__log(ih, 3, "[inputhost] touch up (%s, %s)\n", k_src_word[ih->tc.src], why);
    ih->tc.down = 0;
}

// One source's press state at (u, v): starts the point when free (start_ok), moves or releases it when its owner
// (source, device, finger) calls. A real source's start takes the point from a tap. 1: this call started the point.
static int press(InputhostInstance *ih, uint32_t src, uint32_t dev, uint32_t id, int down, float u, float v, int start_ok,
                 uint32_t flags, float pressure, uint64_t t) {
    struct IhTouch *tc = &ih->tc;
    int owns = tc->down && tc->src == src && tc->dev == dev && tc->id == id;
    if (tc->down && !owns) {   // (another source has the point; a real touch wins over a tap)
        if (!(down && start_ok && tc->src == INPUTHOST_TOUCH_SRC_TAP && src != INPUTHOST_TOUCH_SRC_TAP && tc->w &&
              !game_masked(ih))) return 0;
        release(ih, "a real touch");
        tc->tap_on = 0;
    }
    if (!down) { if (owns) tc->t_ns = t, release(ih, "released"); return 0; }
    int started = 0;
    if (!owns) {
        if (!start_ok || !tc->w || game_masked(ih)) return 0;
        tc->down = 1, tc->src = src, tc->dev = dev, tc->id = id, tc->t_down_ns = t, tc->seq++, started = 1;
        ih__log(ih, 3, "[inputhost] touch down (%s%s) at %.3f %.3f\n", k_src_word[src],
                flags & INPUTHOST_TOUCHF_INSET ? ", inset" : "", (double)u, (double)v);
    } else if (tc->fx != u || tc->fy != v || tc->flags != flags || tc->pressure != pressure) tc->seq++;
    tc->fx = u, tc->fy = v, tc->flags = flags, tc->pressure = pressure, tc->t_ns = t;
    return started;
}

API InputhostErr inputhost_be_touch(InputhostInstance *ih, uint32_t id, int32_t finger, int phase, float x, float y,
                                    float pressure, uint64_t t) {
    if (!ih || phase < INPUTHOST_TOUCH_DOWN || phase > INPUTHOST_TOUCH_CANCEL || finger < -1 ||
        (finger == -1 && phase != INPUTHOST_TOUCH_CANCEL) || !isfinite(x) || !isfinite(y)) return INPUTHOST_E_INVALID;
    uint32_t src = id ? INPUTHOST_TOUCH_SRC_SCREEN : INPUTHOST_TOUCH_SRC_MOUSE;
    float pr = !(pressure > 0) ? 0 : pressure > 1 ? 1 : pressure;
    ih__lock(&ih->st_mu);
    if (!t) t = ih__now(ih);
    struct IhTouch *tc = &ih->tc;
    if (phase == INPUTHOST_TOUCH_UP || phase == INPUTHOST_TOUCH_CANCEL) {
        if (finger == -1 && tc->down && tc->src == src && tc->dev == id) tc->t_ns = t, release(ih, "cancelled");
        else if (finger >= 0) press(ih, src, id, (uint32_t)finger, 0, 0, 0, 0, 0, 0, t);
    } else if (!ih->user_blocked && tc->w && (tc->place.size || tc->ins.n || (tc->down && (tc->flags & INPUTHOST_TOUCHF_INSET)))) {
        const InputhostTouchPlace *p = &tc->place;
        int owns = tc->down && tc->src == src && tc->dev == id && tc->id == (uint32_t)finger, k = -1;
        float u, v;
        if (owns && (tc->flags & INPUTHOST_TOUCHF_INSET)) {   // (held from an inset: its scale, past the crop)
            inset_map(&tc->held, tc->w, tc->h, x, y, &u, &v);
            press(ih, src, id, (uint32_t)finger, 1, u, v, 0, INPUTHOST_TOUCHF_INSET, pr, t);
        } else if (!owns && phase == INPUTHOST_TOUCH_DOWN && (k = inset_hit(tc, x, y)) >= 0) {
            const InputhostTouchInset s = tc->ins.inset[k];
            inset_map(&s, tc->w, tc->h, x, y, &u, &v);
            if (press(ih, src, id, (uint32_t)finger, 1, u, v, 1, INPUTHOST_TOUCHF_INSET, pr, t)) tc->held = s;
        } else if (p->size) {   // (the whole place; hidden, it takes every press only while no inset takes touch)
            int in = to_surface(p, x, y, &u, &v);
            press(ih, src, id, (uint32_t)finger, 1, u, v,
                  phase == INPUTHOST_TOUCH_DOWN && (in || (!p->visible && !insets_touchable(tc))),
                  p->visible ? 0 : INPUTHOST_TOUCHF_HIDDEN, pr, t);
        }
    }
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

// touch_stylus = touchpad: finger 0 of the owning pad's touchpad (pointer_touchpad picks one of two) is the surface.
// 1: taken (the pointer does not see it).
int ih__touchpad_touch(InputhostInstance *ih, uint32_t dev, int touchpad, int ntouchpads, int finger, int down, float x, float y,
                       uint64_t t) {
    if (ih__stylus_mode(ih) != 4 || dev != ih->owner) return 0;
    int want = ntouchpads >= 2 && ih->set[S_POINTER_TOUCHPAD].i == 0 ? 1 : 0;   // right left (two pads: 0 left, 1 right)
    if (touchpad != want || finger != 0) return 1;
    const InputhostTouchPlace *p = &ih->tc.place;
    press(ih, INPUTHOST_TOUCH_SRC_TOUCHPAD, dev, 0, down, clamp01(x), clamp01(y), 1, p->size && !p->visible ? INPUTHOST_TOUCHF_HIDDEN : 0, 1, t);
    return 1;
}

// After player 0's state: the stylus presses while its button is held (tc.sbtn), at the cursor; a source whose mode
// went away lets go
// Tap rows, after the port actions' state: a row starts on its action's press (when the point is free), a TAP row lets
// go after 2 presented frames, a HOLD row on the action's release
static void taps_sync(InputhostInstance *ih, uint64_t t) {
    struct IhTouch *tc = &ih->tc;
    uint32_t held = ih->act_held, edge = held & ~tc->tap_prev;
    tc->tap_prev = held;
    if (tc->tap_on) {
        const InputhostTouchTap *r = &tc->taps.tap[tc->tap_on - 1];
        if (!(tc->down && tc->src == INPUTHOST_TOUCH_SRC_TAP && tc->id == (uint32_t)(tc->tap_on - 1))) tc->tap_on = 0;
        else if (r->mode == INPUTHOST_TAP_HOLD ? !(held >> r->action & 1) : tc->tap_left <= 0) {
            press(ih, INPUTHOST_TOUCH_SRC_TAP, 0, (uint32_t)(tc->tap_on - 1), 0, 0, 0, 0, 0, 0, t);
            tc->tap_on = 0;
        }
    }
    if (tc->tap_on || !edge || !tc->w) return;
    for (uint32_t i = 0; i < tc->taps.n; i++) {
        const InputhostTouchTap *r = &tc->taps.tap[i];
        if (!r->active || !(edge >> r->action & 1)) continue;
        float u = ((float)(r->x < 0 ? 0 : r->x >= (int32_t)tc->w ? (int32_t)tc->w - 1 : r->x) + 0.5f) / (float)tc->w;
        float v = ((float)(r->y < 0 ? 0 : r->y >= (int32_t)tc->h ? (int32_t)tc->h - 1 : r->y) + 0.5f) / (float)tc->h;
        if (press(ih, INPUTHOST_TOUCH_SRC_TAP, 0, i, 1, u, v, 1, 0, 1, t)) tc->tap_on = (int)i + 1, tc->tap_left = 2;
        break;   // (one row per press: the first active row of the action)
    }
}

void ih__stylus_sync(InputhostInstance *ih) {
    struct IhTouch *tc = &ih->tc;
    int m = ih__stylus_mode(ih);
    uint64_t t = ih->last_t_ns ? ih->last_t_ns : ih__now(ih);
    if (tc->down && tc->src == INPUTHOST_TOUCH_SRC_TOUCHPAD && m != 4) release(ih, "stylus mode changed");
    if (tc->down && game_masked(ih)) release(ih, "game input masked");
    int on = m >= 1 && m <= 3 && tc->sbtn, conf = stylus_conf(ih, m);
    const InputhostTouchPlace *p = &tc->place;
    press(ih, INPUTHOST_TOUCH_SRC_STYLUS, 0, 0, on, tc->cx, tc->cy, 1,
          conf ? INPUTHOST_TOUCHF_INSET : p->size && !p->visible ? INPUTHOST_TOUCHF_HIDDEN : 0, 1, t);
    taps_sync(ih, t);
}

// Once a frame: the stick or the gyro moves the cursor by the time since the last frame (at most 0.1 s)
void ih__stylus_step(InputhostInstance *ih) {
    struct IhTouch *tc = &ih->tc;
    uint64_t now = ih__now(ih), last = tc->step_ns;
    int m = ih__stylus_mode(ih);
    tc->step_ns = now;
    if (tc->tap_on && tc->tap_left > 0) tc->tap_left--;   // (a TAP row's frames; the release follows in the recompute)
    if (m < 1 || m > 3 || !last || now <= last || game_masked(ih)) return;
    float dt = (float)((now - last) / 1e9), sp = (float)ih->set[S_TOUCH_STYLUS_SPEED].f, aspect = (float)tc->w / (float)tc->h;
    if (dt > 0.1f) dt = 0.1f;
    float ex = 0, ey = 0;   // this frame's move: surface widths across, the same pixels down
    if (m <= 2) {   // stick right = right, stick up = up (the player state's y is up); the pointer's response curve
        int32_t x = m == 1 ? ih->ptr_ax[2] : ih->ptr_ax[0], y = m == 1 ? ih->ptr_ax[3] : ih->ptr_ax[1];
        float fx = x / 32767.0f, fy = y / 32767.0f, mag = sqrtf(fx * fx + fy * fy);
        if (mag > 1) fx /= mag, fy /= mag, mag = 1;
        if (mag < 0.08f) return;
        float k = powf(mag, 0.6f);
        ex = fx * k * sp * dt, ey = -fy * k * sp * dt;
    } else {        // the pad's newest gyro reading: yaw left (+z) = left, pitch up (+x) = up
        const Motion *mo = &ih->mo;
        if (!mo->gn || mo->read_dev != ih->owner) return;
        const MotionReading *r = &mo->gq[mo->gh];
        if (r->t + STALE_NS < now) return;
        ex = -r->v[2] * GYRO_SPAN * sp * dt, ey = -r->v[0] * GYRO_SPAN * sp * dt;
    }
    if (stylus_conf(ih, m)) {   // on the insets: window space, the inset's width per second; at an edge, the next inset
        const InputhostTouchInset *s = &tc->ins.inset[tc->si];
        float wx = s->x + tc->srx * s->w, wy = s->y + tc->sry * s->h, dx = ex * s->w, dy = ey * s->w;
        float rx = tc->srx + dx / s->w, ry = tc->sry + dy / s->h;
        int pressing = tc->down && tc->src == INPUTHOST_TOUCH_SRC_STYLUS, j;
        if ((rx < 0 || rx > EDGE || ry < 0 || ry > EDGE) && !pressing && (j = stylus_hop(tc, wx, wy, dx, dy)) >= 0) {
            const InputhostTouchInset *n = &tc->ins.inset[j];   // (enters at its nearest point to the cursor)
            tc->si = j, rx = (clampf(wx, n->x, n->x + n->w) - n->x) / n->w, ry = (clampf(wy, n->y, n->y + n->h) - n->y) / n->h;
            ih__log(ih, 3, "[inputhost] touch stylus hops to inset %d\n", j);
        }
        tc->srx = clamp01(rx), tc->sry = clamp01(ry);
        stylus_conf(ih, m);
    } else tc->cx = clamp01(tc->cx + ex), tc->cy = clamp01(tc->cy + ey * aspect);
    if (tc->down && tc->src == INPUTHOST_TOUCH_SRC_STYLUS) tc->fx = tc->cx, tc->fy = tc->cy, tc->t_ns = now, tc->seq++;
}

API InputhostErr inputhost_touch_surface(InputhostInstance *ih, uint32_t w, uint32_t h) {
    if (!ih || (!w) != (!h) || w > 65535 || h > 65535) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    if (w != ih->tc.w || h != ih->tc.h) ih__log(ih, 2, "[inputhost] touch surface %ux%u\n", w, h);
    ih->tc.w = w, ih->tc.h = h;
    if (!w) release(ih, "no surface");
    ih__stylus_mode(ih);
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_touch_place(InputhostInstance *ih, const InputhostTouchPlace *p) {
    if (!ih) return INPUTHOST_E_INVALID;
    if (p && (p->size < sizeof *p || !(p->w > 0) || !(p->h > 0) || !isfinite(p->x) || !isfinite(p->y) || !isfinite(p->w) ||
              !isfinite(p->h) || p->rot > 3 || p->reserved)) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    struct IhTouch *tc = &ih->tc;
    int whole = tc->down && !(tc->flags & INPUTHOST_TOUCHF_INSET) && tc->src != INPUTHOST_TOUCH_SRC_TAP;   // (through it)
    if (p) tc->place = *p, tc->place.size = sizeof *p;
    else {
        memset(&tc->place, 0, sizeof tc->place);
        if (whole) release(ih, "no place");
    }
    if (whole && p) {
        uint32_t f = p->visible ? ih->tc.flags & ~INPUTHOST_TOUCHF_HIDDEN : ih->tc.flags | INPUTHOST_TOUCHF_HIDDEN;
        if (f != ih->tc.flags) ih->tc.flags = f, ih->tc.seq++;
    }
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

static int32_t px(float f, uint32_t n) {
    int32_t v = (int32_t)floorf(f * (float)n);
    return v < 0 ? 0 : v >= (int32_t)n ? (int32_t)n - 1 : v;
}

API InputhostErr inputhost_touch_state(InputhostInstance *ih, InputhostTouchPoint *out, int cap, int *count) {
    if (count) *count = 0;
    if (!ih || !count || cap < 0 || (cap && !out)) return INPUTHOST_E_INVALID;
    for (int i = 0; i < cap; i++) if (out[i].size < sizeof(InputhostTouchPoint)) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    const struct IhTouch *tc = &ih->tc;
    if (tc->down && tc->w && cap > 0) {
        InputhostTouchPoint o = {sizeof o};
        o.id = 0, o.x = tc->fx, o.y = tc->fy, o.pressure = tc->pressure, o.flags = tc->flags, o.t_down_ns = tc->t_down_ns;
        o.seq = tc->seq, o.source = tc->src, o.px = px(tc->fx, tc->w), o.py = px(tc->fy, tc->h);
        out[0] = o;
        *count = 1;
    }
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_touch_cursor(InputhostInstance *ih, InputhostTouchCursor *out) {
    if (!ih || !out || out->size < sizeof *out) return INPUTHOST_E_INVALID;
    InputhostTouchCursor o = {sizeof o};
    ih__lock(&ih->st_mu);
    const struct IhTouch *tc = &ih->tc;
    int m = ih__stylus_mode(ih);
    if (m >= 1 && m <= 3) {
        int conf = stylus_conf(ih, m);
        o.active = 1, o.down = tc->down && tc->src == INPUTHOST_TOUCH_SRC_STYLUS;
        o.x = px(tc->cx, tc->w), o.y = px(tc->cy, tc->h);
        if (conf) {
            const InputhostTouchInset *s = &tc->ins.inset[tc->si];
            o.wx = s->x + tc->srx * s->w, o.wy = s->y + tc->sry * s->h;
        } else if (tc->place.size) to_window(&tc->place, tc->cx, tc->cy, &o.wx, &o.wy);
    }
    ih__unlock(&ih->st_mu);
    *out = o;
    ih__flush(ih);
    return INPUTHOST_OK;
}

static int inset_ok(const InputhostTouchInset *s) {
    return s->w > 0 && s->h > 0 && s->sw > 0 && s->sh > 0 && isfinite(s->x) && isfinite(s->y) && isfinite(s->w) &&
           isfinite(s->h) && isfinite(s->sx) && isfinite(s->sy) && isfinite(s->sw) && isfinite(s->sh) && s->rot <= 3 &&
           !(s->flags & ~(uint32_t)INPUTHOST_INSETF_NOTOUCH);
}

API InputhostErr inputhost_touch_insets(InputhostInstance *ih, const InputhostTouchInsets *in) {
    if (!ih) return INPUTHOST_E_INVALID;
    if (in) {
        if (in->size < sizeof *in || in->n > INPUTHOST_TOUCH_MAX_INSETS || in->stylus > INPUTHOST_STYLUS_INSETS ||
            in->stylus_on > 1) return INPUTHOST_E_INVALID;
        for (uint32_t i = 0; i < in->n; i++) if (!inset_ok(&in->inset[i])) return INPUTHOST_E_INVALID;
    }
    ih__lock(&ih->st_mu);
    struct IhTouch *tc = &ih->tc;
    uint32_t was_n = tc->ins.n, was_on = tc->ins.stylus_on;
    memset(&tc->ins, 0, sizeof tc->ins);
    if (in && in->n) {
        tc->ins.size = sizeof tc->ins, tc->ins.n = in->n, tc->ins.stylus = in->stylus, tc->ins.stylus_on = in->stylus_on;
        memcpy(tc->ins.inset, in->inset, in->n * sizeof in->inset[0]);
    }
    if (was_n != tc->ins.n || was_on != tc->ins.stylus_on)
        ih__log(ih, 3, "[inputhost] touch insets %u%s\n", tc->ins.n, tc->ins.stylus_on ? " (stylus on)" : "");
    ih__stylus_mode(ih);
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_touch_taps(InputhostInstance *ih, const InputhostTouchTaps *in) {
    if (!ih) return INPUTHOST_E_INVALID;
    if (in) {
        if (in->size < sizeof *in || in->n > INPUTHOST_TOUCH_MAX_TAPS) return INPUTHOST_E_INVALID;
        for (uint32_t i = 0; i < in->n; i++) {
            const InputhostTouchTap *r = &in->tap[i];
            if (r->action >= INPUTHOST_MAX_ACTIONS || r->mode > INPUTHOST_TAP_HOLD || r->x < 0 || r->x > 65535 || r->y < 0 ||
                r->y > 65535 || r->active > 1 || r->reserved) return INPUTHOST_E_INVALID;
        }
    }
    ih__lock(&ih->st_mu);
    struct IhTouch *tc = &ih->tc;
    uint32_t n = in ? in->n : 0;
    if (tc->tap_on) {   // (the pressing row lets go when it goes, turns inactive or changes)
        int k = tc->tap_on - 1;
        const InputhostTouchTap *o = &tc->taps.tap[k];
        if ((uint32_t)k >= n || !in->tap[k].active || in->tap[k].action != o->action || in->tap[k].mode != o->mode ||
            in->tap[k].x != o->x || in->tap[k].y != o->y) {
            if (tc->down && tc->src == INPUTHOST_TOUCH_SRC_TAP) release(ih, "tap row changed");
            tc->tap_on = 0;
        }
    }
    memset(&tc->taps, 0, sizeof tc->taps);
    tc->taps.size = sizeof tc->taps, tc->taps.n = n;
    if (n) memcpy(tc->taps.tap, in->tap, n * sizeof in->tap[0]);
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}
