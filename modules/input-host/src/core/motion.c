// src/core/motion.c: motion samples and the pointer's virtual sources (design 3.3 "virtual sources", CONTRACTS 3 #20).
//
// A player's motion is a fixed-rate sample history (default 200 per second, newest first on read) in the library's
// motion frame: x right, y away from the user, z up; angular velocity in turns per second about those axes,
// acceleration in G. Each sample is made from
//   - the readings of the player's pad (the device that owns the slot, when it has a gyro), which the back end
//     hands in with their times: a slot takes the newest reading older than itself, so a late read gets the
//     readings of that time, never one reading repeated; a source with no reading for 100 ms gives zero angular
//     velocity flagged INPUTHOST_MOTION_STALE; or
//   - a stick (pointer_source stick, or auto on a pad without a gyro, a keyboard, a script): pointer_stick, or the
//     right stick while pointer_modifier is held. The stick turns a virtual controller (yaw, pitch) at
//     pointer_speed x 0.30 turns per second at full tilt, with a response curve on the tilt and a roll-on ramp
//     (pointer_accel) that resets on release and on reversal; or
//   - the pad's touchpad (pointer_source touchpad, or auto on a pad that has one): finger 0 of one pad
//     (pointer_touchpad on a pad with two) turns the virtual controller by its motion, like a laptop trackpad:
//     pointer_speed x 0.15 turns per pad width; a touch that starts or ends moves nothing (no jump).
// On top of any of these, the gestures (motion_buttons, off by default; proposal input-host/20261202-virtual-motion):
// a control held makes a shake, a press makes one flick (up, down, forward), and a stick (motion_tilt)
// holds a tilt, so a game that reads gestures from a gyro gets them from a pad without one. A pad's own gyro still
// passes through; the gesture adds to it. With motion_buttons 0 (or no control set) nothing changes, to the bit.
// Angle and direction are integrated from the angular velocity; with no accelerometer the acceleration is gravity
// in the controller's frame (the virtual controller lies flat at rest). All arithmetic is the reference port's
// (float, in this order), so its recorded behaviour is reproduced to the bit.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"

#define TURN (2.0 * 3.14159265358979323846)
#define STALE_NS 100000000ull
#define TP_TURNS 0.15f      // turns per pad width at pointer_speed 1
#define TP_ASPECT 0.48f     // a single pad's height / width in its 0..1 units (the common 1920 x 920 pads)

typedef struct { float x, y, z; } F3;
static F3 add(F3 a, F3 b) { return (F3){a.x + b.x, a.y + b.y, a.z + b.z}; }
static F3 scale(F3 a, float s) { return (F3){a.x * s, a.y * s, a.z * s}; }
static float dot(F3 a, F3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static F3 cross(F3 a, F3 b) { return (F3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static F3 norm(F3 a) { float l = sqrtf(dot(a, a)); return l > 0 ? scale(a, 1 / l) : a; }

void ih__motion_init(InputhostInstance *ih, uint32_t rate_hz) {
    Motion *m = &ih->mo;
    memset(m, 0, sizeof *m);
    m->slot_ns = rate_hz ? 1000000000ull / rate_hz : 5000000ull;
    m->dir[0] = 1, m->dir[4] = 1, m->dir[8] = 1;
    m->mode_logged = -1;
}

// The device whose sensors are the player's: the slot's owner when it has a gyro and drives
static Dev *sensor_dev(InputhostInstance *ih) {
    for (int i = 0; i < IH_MAX_DEV; i++) {
        Dev *d = &ih->dev[i];
        if (d->used && !d->removed && !d->blocked && d->info.id == ih->owner && (d->info.caps & INPUTHOST_CAP_GYRO)) return d;
    }
    return NULL;
}

// The device whose touchpad is the player's: the slot's owner when it has one
static Dev *touchpad_dev(InputhostInstance *ih) {
    for (int i = 0; i < IH_MAX_DEV; i++) {
        Dev *d = &ih->dev[i];
        if (d->used && !d->removed && !d->blocked && d->info.id == ih->owner && (d->info.caps & INPUTHOST_CAP_TOUCHPAD)) return d;
    }
    return NULL;
}

// 0 none, 1 the pad's gyro, 2 a stick, 3 the pad's touchpad
int ih__pointer_source(InputhostInstance *ih) {
    int s = ih->set[S_POINTER_SOURCE].i;   // auto gyro stick off touchpad gyro_stick
    int gyro = sensor_dev(ih) != NULL, tp = touchpad_dev(ih) != NULL;
    int r = s == 5 ? (gyro ? 1 : 2) : s == 3 ? 0 : s == 2 ? 2 : s == 1 ? (gyro ? 1 : 0) : s == 4 ? (tp ? 3 : 0) : tp ? 3 : gyro ? 1 : 2;
    if (r != ih->mo.mode_logged) {
        ih->mo.mode_logged = r;
        ih__log(ih, 2, "[inputhost] pointer source: %s (setting %s)\n",
                r == 1 ? "pad gyro" : r == 2 ? "stick" : r == 3 ? "pad touchpad" : "none", ih->set[S_POINTER_SOURCE].text);
    }
    return r;
}

// pointer_source gyro_stick: pointer_stick turns the controller on top of the pad's gyro (or alone on a pad without one)
int ih__pointer_stick_adds(InputhostInstance *ih) { return ih->set[S_POINTER_SOURCE].i == 5; }

// Finger 0 of the chosen pad: motion while it is down adds to the next sample; down and up move nothing
void ih__motion_touchpad(InputhostInstance *ih, uint32_t dev, int touchpad, int ntouchpads, int finger, int down, float x, float y) {
    Motion *m = &ih->mo;
    int want = ntouchpads >= 2 && ih->set[S_POINTER_TOUCHPAD].i == 0 ? 1 : 0;   // right left (two pads: 0 left, 1 right)
    if (touchpad != want || finger != 0) return;
    if (dev != m->tp_dev || touchpad != m->tp_pad) m->tp_dev = dev, m->tp_pad = touchpad, m->tp_down = 0;   // (another pad's finger)
    if (!down) { m->tp_down = 0; return; }
    if (m->tp_down) m->tp_dx += x - m->tp_x, m->tp_dy += (y - m->tp_y) * (ntouchpads >= 2 ? 1.0f : TP_ASPECT);
    m->tp_down = 1, m->tp_x = x, m->tp_y = y;
}

static uint32_t ctl_bit(const InputhostInstance *ih, int c) {
    const InputhostControl *k = ih__ctl(ih, c);
    return k && k->kind == INPUTHOST_CTL_BUTTON ? k->bit : 0;
}
uint32_t ih__pointer_modifier_bit(const InputhostInstance *ih) { return ctl_bit(ih, ih->set[S_POINTER_MODIFIER].i); }
uint32_t ih__pointer_recenter_bit(const InputhostInstance *ih) { return ctl_bit(ih, ih->set[S_POINTER_RECENTER].i); }
uint32_t ih__pointer_click_bit(const InputhostInstance *ih) { return ctl_bit(ih, ih->set[S_POINTER_TOUCHPAD_CLICK].i); }

void ih__motion_reading(InputhostInstance *ih, uint32_t dev, int kind, const float v[3], uint64_t t) {
    Motion *m = &ih->mo;
    if (dev != m->read_dev) m->gn = 0, m->have_acc = 0, m->read_dev = dev;   // (another pad's readings are not this one's)
    if (kind == INPUTHOST_SENSOR_ACCEL) { memcpy(m->acc, v, sizeof m->acc); m->have_acc = 1; return; }
    m->gh = (m->gh + 1) % IH_MOTION_RQ;
    if (m->gn < IH_MOTION_RQ) m->gn++;
    m->gq[m->gh].t = t, m->gq[m->gh].used = 0;
    memcpy(m->gq[m->gh].v, v, sizeof m->gq[0].v);
}

// ---- gestures. The shapes are defaults to tune (no game's thresholds were traced; motion-census-20261128): a shake is
// 4 G x strength along x with a 3 turns/s yaw, at 5 Hz, while held (at least 0.15 s); a flick is a half-sine pulse of
// 3 turns/s x strength about one axis with a 3 G x strength push along its direction for 0.1 s, then a return three
// times slower and weaker (0.3 s) so the controller ends where it started; a tilt follows the stick to at most 30
// degrees pitch (stick up = nose up) and roll (stick right = roll right) at no more than 2 turns/s.
enum { G_SHAKE, G_UP, G_DOWN, G_FORWARD };
static const int k_gset[IH_GESTURES] = {S_MOTION_SHAKE, S_MOTION_FLICK_UP, S_MOTION_FLICK_DOWN, S_MOTION_FLICK_FORWARD};
static const char *const k_gname[IH_GESTURES] = {"shake", "flick up", "flick down", "flick forward"};
// per gesture: the rotation axis (x pitch up) and the push (G direction) of its out stroke
static const F3 k_gw[IH_GESTURES] = {{0, 0, 0}, {1, 0, 0}, {-1, 0, 0}, {-1, 0, 0}};
static const F3 k_ga[IH_GESTURES] = {{1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0, 1, 0}};
// Shake: a side-to-side shake with the wrist turning (accel on x + yaw on z, 5 Hz). In one tested game accel alone reads
// as a plain throw and the yaw makes its spin throw (12-03: >= 2 turns/s yaw -> spin throw, 0 -> plain throw).
#define G_SHAKE_G 4.0f
#define G_SHAKE_HZ 5.0f
#define G_SHAKE_W 3.0f
#define G_SHAKE_MIN_S 0.15f
#define G_FLICK_W 3.0f
#define G_FLICK_G 3.0f
#define G_FLICK_S 0.10f
#define G_RETURN_S 0.30f
#define G_TILT_MAX (30.0f / 360.0f)
#define G_TILT_RATE 2.0f

// Adds the gestures of the sample at t to w (turns/s) and a2 (G, added after gravity); 1 when one ran
static int gestures(InputhostInstance *ih, uint64_t t, F3 *w, F3 *a2) {
    Motion *m = &ih->mo;
    if (!ih->set[S_MOTION_BUTTONS].i) {
        if (m->g_held || m->tilt[0] != 0 || m->tilt[1] != 0) memset(m->g_t0, 0, sizeof m->g_t0), m->g_held = 0, m->tilt[0] = m->tilt[1] = 0;
        return 0;
    }
    float k = (float)ih->set[S_MOTION_STRENGTH].f, dt = (float)(m->slot_ns / 1e9);
    int ran = 0;
    for (int g = 0; g < IH_GESTURES; g++) {
        uint32_t bit = ctl_bit(ih, ih->set[k_gset[g]].i), b = 1u << g;
        int held = bit && (ih->ptr_btn & bit);
        if (held && !(m->g_held & b)) {   // a press starts the gesture (again)
            m->g_t0[g] = t ? t : 1;
            if (!(m->g_logged & b)) m->g_logged |= b, ih__log(ih, 2, "[inputhost] motion gesture: %s (%s)\n", k_gname[g], ih->set[k_gset[g]].text);
        }
        m->g_held = held ? m->g_held | b : m->g_held & ~b;
        if (!m->g_t0[g]) continue;
        float e = (float)((t - m->g_t0[g]) / 1e9);
        if (g == G_SHAKE) {
            if (!held && e >= G_SHAKE_MIN_S) { m->g_t0[g] = 0; continue; }
            *a2 = add(*a2, scale(k_ga[g], G_SHAKE_G * k * sinf((float)TURN * G_SHAKE_HZ * e)));
            *w = add(*w, scale((F3){0, 0, 1}, G_SHAKE_W * k * cosf((float)TURN * G_SHAKE_HZ * e)));
        } else if (e < G_FLICK_S) {
            float env = sinf((float)(TURN / 2) * e / G_FLICK_S);
            *w = add(*w, scale(k_gw[g], G_FLICK_W * k * env)), *a2 = add(*a2, scale(k_ga[g], G_FLICK_G * k * env));
        } else if (e < G_FLICK_S + G_RETURN_S) {   // (the same area back: 1/3 the speed for 3x the time)
            float env = sinf((float)(TURN / 2) * (e - G_FLICK_S) / G_RETURN_S);
            *w = add(*w, scale(k_gw[g], -G_FLICK_W / 3 * k * env)), *a2 = add(*a2, scale(k_ga[g], -G_FLICK_G / 3 * k * env));
        } else { m->g_t0[g] = 0; continue; }
        ran = 1;
    }
    int ts = ih->set[S_MOTION_TILT].i;   // none left right
    if (ts || m->tilt[0] != 0 || m->tilt[1] != 0) {
        float fx = 0, fy = 0;
        if (ts) {
            int32_t x = ts == 2 ? ih->ptr_ax[2] : ih->ptr_ax[0], y = ts == 2 ? ih->ptr_ax[3] : ih->ptr_ax[1];
            fx = x / 32767.0f, fy = y / 32767.0f;
            float mag = sqrtf(fx * fx + fy * fy);
            if (mag > 1) fx /= mag, fy /= mag;
            if (mag < 0.08f) fx = fy = 0;
        }
        float want[2] = {fy * G_TILT_MAX, fx * G_TILT_MAX}, wv[2];   // pitch (about x), roll (about y)
        for (int i = 0; i < 2; i++) {
            float d = want[i] - m->tilt[i], lim = G_TILT_RATE * dt;
            d = d > lim ? lim : d < -lim ? -lim : d;
            m->tilt[i] += d, wv[i] = d / dt;
        }
        if (wv[0] != 0 || wv[1] != 0) *w = add(*w, (F3){wv[0], wv[1], 0}), ran = 1;
    }
    return ran;
}

// "frame:x/y/z:frames,...": a constant angular velocity for those presented frames, on top of the source
static F3 gyro_test(InputhostInstance *ih) {
    const char *spec = ih__str(ih, S_GYRO_TEST);
    F3 g = {0, 0, 0};
    if (!spec[0]) return g;
    uint64_t f = ih->frame_no;
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", spec);
    char *save = NULL;
    for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        unsigned long start = 0, len = 10;
        float x = 0, y = 0, z = 0;
        if (sscanf(tok, "%lu:%f/%f/%f:%lu", &start, &x, &y, &z, &len) < 4) continue;
        if (f >= start && f < start + len) g.x += x, g.y += y, g.z += z;
    }
    return g;
}

// Turn the direction basis by w (turns/s, the controller's own axes) over dt seconds: Rodrigues per basis vector
static void rotate(F3 dir[3], F3 w, double dt) {
    F3 wl = add(add(scale(dir[0], w.x), scale(dir[1], w.y)), scale(dir[2], w.z));
    float th = (float)(sqrt(dot(wl, wl)) * TURN * dt);
    if (th < 1e-9f) return;
    F3 k = norm(wl);
    float cs = cosf(th), sn = sinf(th);
    for (int i = 0; i < 3; i++) {
        F3 v = dir[i];
        dir[i] = add(add(scale(v, cs), scale(cross(k, v), sn)), scale(k, dot(k, v) * (1 - cs)));
    }
    dir[0] = norm(dir[0]);   // (re-orthonormalise: float drift over a long session)
    dir[2] = norm(cross(dir[0], dir[1]));
    dir[1] = cross(dir[2], dir[0]);
}

static int hidden(InputhostInstance *ih) {
    double h = ih->set[S_POINTER_HIDE].f;
    if (h <= 0 || !ih->mo.active_ns) return 0;
    return ih__now(ih) - ih->mo.active_ns > (uint64_t)((float)h * 1e9);
}

static void sample(InputhostInstance *ih, uint64_t t) {
    Motion *m = &ih->mo;
    F3 w = {0, 0, 0}, a = {0, 0, 0};
    int src = ih__pointer_source(ih), have_acc = 0;
    uint32_t flags = INPUTHOST_MOTION_CONNECTED;
    if (src == 1) {
        Dev *d = sensor_dev(ih);
        MotionReading *r = NULL;
        if (d && d->info.id == m->read_dev)
            for (int i = 0; i < m->gn && !r; i++) {
                MotionReading *q = &m->gq[(m->gh - i + IH_MOTION_RQ) % IH_MOTION_RQ];
                if (q->t < t) r = q;
            }
        m->slots++;
        if (r && t - r->t <= STALE_NS) {
            w = (F3){r->v[0], r->v[1], r->v[2]};
            if (r->used) m->held++;
            r->used = 1;
        } else flags |= INPUTHOST_MOTION_STALE, m->stale++;
        if (d && d->info.id == m->read_dev && m->have_acc && (d->info.caps & INPUTHOST_CAP_ACCEL))
            a = (F3){m->acc[0], m->acc[1], m->acc[2]}, have_acc = 1;
    }
    if (src == 3 && m->tp_dev == ih->owner) {   // finger right = yaw right, finger up = pitch up
        float k = TP_TURNS * (float)ih->set[S_POINTER_SPEED].f / (float)(m->slot_ns / 1e9);
        w = (F3){-m->tp_dy * k, 0, -m->tp_dx * k};
        flags |= INPUTHOST_MOTION_VIRTUAL;
    }
    m->tp_dx = m->tp_dy = 0;   // (used or not: a later switch to the touchpad starts from rest)
    uint32_t mbit = ih__pointer_modifier_bit(ih);
    int mod = mbit && (ih->ptr_btn & mbit);
    int both = src == 1 && ih__pointer_stick_adds(ih);
    if (src == 2 || ((src == 1 || src == 3) && mod) || both) {   // (with a gyro or touchpad: the modifier's stick adds to it; gyro_stick: pointer_stick too)
        int s = mod ? 0 : ih->set[S_POINTER_STICK].i;   // right left none
        int32_t x = s == 0 ? ih->ptr_ax[2] : s == 1 ? ih->ptr_ax[0] : 0, y = s == 0 ? ih->ptr_ax[3] : s == 1 ? ih->ptr_ax[1] : 0;
        float fx = x / 32767.0f, fy = y / 32767.0f, mag = sqrtf(fx * fx + fy * fy);
        if (mag > 1) fx /= mag, fy /= mag, mag = 1;
        if (mag < 0.08f) {
            fx = fy = 0;
            if (++m->rest >= 3) m->ramp_t = 0, m->px = m->py = 0;
        } else {
            m->rest = 0;
            float ux = fx / mag, uy = fy / mag;
            if (m->px * ux + m->py * uy < -0.3f) m->ramp_t = 0;   // reversed: start over
            m->px = ux, m->py = uy;
            m->ramp_t += (float)(m->slot_ns / 1e9);
            float curve = mag * powf(mag, 0.6f);
            float acc = (float)ih->set[S_POINTER_ACCEL].f, T = 0.4f * (acc > 1 ? acc : 1), f0 = 1 - 0.75f * (acc < 1 ? acc : 1);
            float u = m->ramp_t / T > 1 ? 1 : m->ramp_t / T;
            float rampf = acc > 0 ? f0 + (1 - f0) * u * u * (3 - 2 * u) : 1;
            fx = ux * curve * rampf, fy = uy * curve * rampf;
        }
        // stick right = yaw right, stick up = pitch up
        float sp = 0.30f * (float)ih->set[S_POINTER_SPEED].f, v[3] = {fy * (float)TURN * sp, -fx * (float)TURN * sp, 0};
        float k = (float)(1 / TURN);
        w = add(w, (F3){v[0] * k, -v[2] * k, v[1] * k});
        flags |= INPUTHOST_MOTION_VIRTUAL;
    }
    w = add(w, gyro_test(ih));
    F3 ga = {0, 0, 0};
    if (gestures(ih, t, &w, &ga)) flags |= INPUTHOST_MOTION_VIRTUAL;
    {   // activity: moving, a finger on the pointer's touchpad, or a pointer control held (the port's activity buttons,
        // the modifier, the recentre, the touchpad click's control)
        uint32_t keys = ih->ptr_activity | mbit | ih__pointer_recenter_bit(ih) | (src == 3 ? ih__pointer_click_bit(ih) : 0);
        int finger = src == 3 && m->tp_down && m->tp_dev == ih->owner;
        if ((ih->ptr_btn & keys) || finger || dot(w, w) > 0.01f * 0.01f || !m->active_ns) m->active_ns = ih__now(ih);
    }
    F3 dir[3], ang = {m->angle[0], m->angle[1], m->angle[2]};
    memcpy(dir, m->dir, sizeof dir);
    rotate(dir, w, m->slot_ns / 1e9);
    ang = add(ang, scale(w, (float)(m->slot_ns / 1e9)));
    if (!have_acc) {   // what an accelerometer reads at rest: 1 G up in the controller's frame
        F3 up = {0, 0, 1};
        a = (F3){dot(dir[0], up), dot(dir[1], up), dot(dir[2], up)};
    }
    if (ga.x != 0 || ga.y != 0 || ga.z != 0) a = add(a, ga);   // (no gesture: a stays bit for bit)
    memcpy(m->dir, dir, sizeof dir);
    m->angle[0] = ang.x, m->angle[1] = ang.y, m->angle[2] = ang.z;
    m->head = (m->head + 1) % IH_MOTION_HIST;
    if (m->count < IH_MOTION_HIST) m->count++;
    InputhostMotionSample *s = &m->hist[m->head];
    memset(s, 0, sizeof *s);
    s->size = sizeof *s, s->flags = flags, s->seq = ++m->seq, s->t_ns = t, s->dt_ns = (uint32_t)m->slot_ns;
    s->gyro[0] = w.x, s->gyro[1] = w.y, s->gyro[2] = w.z;
    s->accel[0] = a.x, s->accel[1] = a.y, s->accel[2] = a.z;
    memcpy(s->angle, m->angle, sizeof s->angle);
    memcpy(s->dir, m->dir, sizeof s->dir);
}

// Make the samples due since the last read (at most the history: a paused reader catches up from where it is)
static void catch_up(InputhostInstance *ih) {
    Motion *m = &ih->mo;
    uint64_t now = ih__now(ih);
    if (!m->last_ns || now - m->last_ns > IH_MOTION_HIST * m->slot_ns) m->last_ns = now - m->slot_ns;
    while (now - m->last_ns >= m->slot_ns) { m->last_ns += m->slot_ns; sample(ih, m->last_ns); }
}

API InputhostErr inputhost_motion_read(InputhostInstance *ih, int player, int sensor, uint64_t after_seq,
                                       InputhostMotionSample *out, int cap, int *count) {
    if (count) *count = 0;
    // sensor 0 / 1: the left and right controller of a pair (or the console's two); both read the player's one stream
    if (!ih || !out || !count || cap < 0 || sensor < 0 || sensor > 1) return INPUTHOST_E_INVALID;
    if (player < 0 || (uint32_t)player >= ih->max_players) return INPUTHOST_E_NO_PLAYER;
    if (player > 0) return INPUTHOST_OK;   // (M3: the other players)
    ih__lock(&ih->st_mu);
    Motion *m = &ih->mo;
    catch_up(ih);
    int n = cap < m->count ? cap : m->count, hide = hidden(ih);
    if (hide != m->hidden_logged) { m->hidden_logged = hide; ih__log(ih, 2, "[inputhost] pointer %s\n", hide ? "hidden" : "shown"); }
    int got = 0;
    for (int i = 0; i < n; i++) {
        const InputhostMotionSample *s = &m->hist[(m->head - i + IH_MOTION_HIST) % IH_MOTION_HIST];
        if (s->seq <= after_seq) break;
        out[got] = *s;
        if (hide) out[got].flags |= INPUTHOST_MOTION_HIDDEN;
        got++;
    }
    *count = got;
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_pointer_state(InputhostInstance *ih, int player, InputhostPointer *out) {
    if (!ih || !out || out->size < sizeof *out) return INPUTHOST_E_INVALID;
    uint32_t size = out->size;
    memset(out, 0, size);
    out->size = size;
    if (player < 0 || (uint32_t)player >= ih->max_players) return INPUTHOST_E_NO_PLAYER;
    if (player > 0) return INPUTHOST_OK;
    ih__lock(&ih->st_mu);
    out->source = (uint32_t)ih__pointer_source(ih);
    out->hidden = (uint32_t)hidden(ih);
    uint32_t mbit = ih__pointer_modifier_bit(ih);
    out->modifier = mbit && (ih->ptr_btn & mbit) ? 1 : 0;
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

API void inputhost_test_motion_stats(InputhostInstance *ih, uint64_t *slots, uint64_t *held, uint64_t *stale) {
    if (!ih) return;
    ih__lock(&ih->st_mu);
    if (slots) *slots = ih->mo.slots;
    if (held) *held = ih->mo.held;
    if (stale) *stale = ih->mo.stale;
    ih__unlock(&ih->st_mu);
}
