// src/core/core.c: the instance, the device table (back-end seam), the per-player pipeline (shaping, UI tap, gate,
// bindings, keyboard pad, merge, script, inject), capture, the rumble router, events and the published states.
// Design sections 3.3, 4, 7.4 (policy single), 8. CONTRACTS r1 section 3.
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "internal.h"

#ifndef INPUTHOST_GIT_REV
#define INPUTHOST_GIT_REV "unknown"
#endif
#define STR2(x) #x
#define STR(x) STR2(x)

API const char *inputhost_version_string(void) {
    return "input-host " STR(INPUTHOST_VERSION_MAJOR) "." STR(INPUTHOST_VERSION_MINOR) "." STR(INPUTHOST_VERSION_PATCH)
           " abi " STR(NXGLUE_ABI) " (" INPUTHOST_GIT_REV ")";
}

// The build id as an ELF note: core/rt names it in the run-ident line, read from the running process.
#if defined(__ELF__)
#include <stdint.h>
#define INPUTHOST__ID_NOTE "input-host=" STR(INPUTHOST_VERSION_MAJOR) "." STR(INPUTHOST_VERSION_MINOR) "." STR(INPUTHOST_VERSION_PATCH) "+g" INPUTHOST_GIT_REV
__attribute__((section(".note.nxglue"), used, aligned(4))) static const struct {
    uint32_t namesz, descsz, type; char name[8]; char desc[(sizeof INPUTHOST__ID_NOTE + 3) & ~3u];
} inputhost__id_note = {7, sizeof INPUTHOST__ID_NOTE, 1, "nxglue", INPUTHOST__ID_NOTE};
#endif

// ---------------------------------------------------------------- locks, log, notify
static _Thread_local int t_held;
int inputhost__locks_held(void) { return t_held; }
void ih__lock(pthread_mutex_t *m) { pthread_mutex_lock(m); t_held++; }
void ih__unlock(pthread_mutex_t *m) { t_held--; pthread_mutex_unlock(m); }

void ih__log(InputhostInstance *ih, int level, const char *fmt, ...) {
    char line[240];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&ih->q_mu);
    if (ih->logn < IH_LOGQ) { memcpy(ih->logq[ih->logn], line, sizeof line); ih->loglevel[ih->logn++] = level; }
    else ih->logdrop++;
    pthread_mutex_unlock(&ih->q_mu);
}
void ih__notify(InputhostInstance *ih, uint32_t ev) {
    pthread_mutex_lock(&ih->q_mu);
    ih->notify_pending |= ev;
    pthread_mutex_unlock(&ih->q_mu);
}
void ih__flush(InputhostInstance *ih) {
    if (!ih || t_held) return;   // (rule 10: callbacks never run under a library lock; the outermost call flushes)
    for (;;) {
        char line[240];
        int level = 0, have = 0, drop = 0;
        uint32_t ev = 0;
        pthread_mutex_lock(&ih->q_mu);
        if (ih->logn) {
            memcpy(line, ih->logq[0], sizeof line), level = ih->loglevel[0], have = 1;
            memmove(ih->logq[0], ih->logq[1], sizeof ih->logq[0] * (size_t)(ih->logn - 1));
            memmove(&ih->loglevel[0], &ih->loglevel[1], sizeof ih->loglevel[0] * (size_t)(ih->logn - 1));
            ih->logn--;
        } else {
            drop = ih->logdrop, ih->logdrop = 0;
            ev = ih->notify_pending, ih->notify_pending = 0;
        }
        pthread_mutex_unlock(&ih->q_mu);
        if (have) { if (ih->host.log) ih->host.log(ih->host.ctx, level, line); continue; }
        if (drop && ih->host.log) {
            snprintf(line, sizeof line, "[inputhost] %d log line(s) dropped\n", drop);
            ih->host.log(ih->host.ctx, 1, line);
        }
        if (ev && ih->host.notify) ih->host.notify(ih->host.ctx, ev);
        if (ih->dirty_pending) { ih->dirty_pending = 0; if (ih->host.settings_dirty) ih->host.settings_dirty(ih->host.ctx); }
        return;
    }
}
uint64_t ih__now(InputhostInstance *ih) {
    if (ih->host.now_ns) return ih->host.now_ns(ih->host.ctx);
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
void ih__event(InputhostInstance *ih, uint32_t type, int player, uint32_t dev, int a, int b) {
    if (ih->evn == IH_EVQ) ih->evh = (ih->evh + 1) % IH_EVQ, ih->evn--;   // (full: the oldest goes)
    InputhostEvent *e = &ih->evq[(ih->evh + ih->evn++) % IH_EVQ];
    *e = (InputhostEvent){sizeof *e, type, player, dev, a, b};
    ih__notify(ih, type);
}
static void unsupported(InputhostInstance *ih, int bit, const char *what) {
    if (!ih || (ih->unsupported_logged >> bit & 1)) return;
    pthread_mutex_lock(&ih->q_mu);
    int first = !(ih->unsupported_logged >> bit & 1);
    ih->unsupported_logged |= 1u << bit;
    pthread_mutex_unlock(&ih->q_mu);
    if (first) ih__log(ih, 1, "[inputhost] %s: not supported yet\n", what);
    ih__flush(ih);
}

// ---------------------------------------------------------------- helpers
const InputhostControl *ih__ctl(const InputhostInstance *ih, int c) {
    return c >= 0 && (uint32_t)c < ih->layout->count ? &ih->layout->controls[c] : NULL;
}
API int inputhost_control_from_name(InputhostInstance *ih, const char *name) {
    if (!ih || !name) return -1;
    for (uint32_t c = 0; c < ih->layout->count; c++)
        if (ih->layout->controls[c].ini && !strcmp(name, ih->layout->controls[c].ini)) return (int)c;
    return -1;
}
void ih__bindings_reset(InputhostInstance *ih, int p, int dev_class) {
    for (uint32_t c = 0; c < ih->layout->count; c++) {
        const InputhostControl *ctl = &ih->layout->controls[c];
        if (dev_class == INPUTHOST_DEV_PAD) ih->bind_pad[p][c] = ctl->kind == INPUTHOST_CTL_BUTTON ? ctl->def_pad : -1;
        else ih->bind_key[p][c] = ctl->def_key;
    }
}
static uint32_t host_to_std(uint32_t h) {
    uint32_t b = h & 0x7FFFu;
    if (h >> INPUTHOST_PADH_LTRIGGER & 1) b |= INPUTHOST_BTN_LTRIGGER;
    if (h >> INPUTHOST_PADH_RTRIGGER & 1) b |= INPUTHOST_BTN_RTRIGGER;
    for (int k = 15; k <= 25; k++) if (h >> k & 1) b |= 1u << (k + 5);   // misc1 20, paddles 21-24, touchpad 25, misc2-6 26-30
    return b;
}
static uint32_t std_to_host_ui(uint32_t b) {   // (only what the menu passes: positions 0-14 and the triggers)
    return (b & 0x7FFFu) | ((b >> 16) & 1u) << INPUTHOST_PADH_LTRIGGER | ((b >> 17) & 1u) << INPUTHOST_PADH_RTRIGGER;
}
#define TRIG_HOST ((1u << INPUTHOST_PADH_LTRIGGER) | (1u << INPUTHOST_PADH_RTRIGGER))

// Radial deadzone: inside the circle a stick is at rest, the travel outside is stretched to the full range, a
// diagonal keeps its direction. Exactly the v0.2.1 front end's arithmetic (float), so the goldens match bit for bit.
static void deadzone(int pct, int32_t *x, int32_t *y) {
    float dz = pct / 100.0f;
    if (dz <= 0) return;
    float fx = *x / 32767.0f, fy = *y / 32767.0f, r = sqrtf(fx * fx + fy * fy);
    if (r <= dz) { *x = *y = 0; return; }
    float k = fminf((r - dz) / (1 - dz), 1) / r;
    *x = (int32_t)lroundf(fx * k * 32767), *y = (int32_t)lroundf(fy * k * 32767);
}


// A pad whose D-pad is its left stick axes (a cheap "2-axis 8-button" pad): the axes are D-pad buttons, not a stick. Auto: the back
// end says so (INPUTHOST_CAP_AXIS_DPAD, a device fact), or the axes jumped to the end of their range (>= 85 %) at least 4 times
// and were never part-way (15..85 %), which a real stick passes through. Threshold 50 % of the half range.
static int axis_digital(const InputhostInstance *ih, const Dev *d) {
    int m = ih->set[S_AXIS_DPAD].i;
    if (m == ADPAD_OFF) return 0;
    if (m == ADPAD_ON || (d->info.caps & INPUTHOST_CAP_AXIS_DPAD)) return 1;
    return d->ext_jumps >= 4 && !d->seen_mid;   // (a real stick's first flick or two may skip the middle)
}
// the left stick as the game sees it from one pad: shaped x, y (y up) and the D-pad bits a digital pair gives
static void shape_left(const InputhostInstance *ih, const Dev *d, int32_t *x, int32_t *y, uint32_t *dp) {
    *x = d->axis[0], *y = -d->axis[1], *dp = 0;
    if (axis_digital(ih, d)) {
        const int32_t thr = 16384;
        if (*x < -thr) *dp |= 1u << INPUTHOST_PADH_DPAD_LEFT;
        if (*x > thr) *dp |= 1u << INPUTHOST_PADH_DPAD_RIGHT;
        if (*y > thr) *dp |= 1u << INPUTHOST_PADH_DPAD_UP;
        if (*y < -thr) *dp |= 1u << INPUTHOST_PADH_DPAD_DOWN;
        *x = *y = 0;
    } else deadzone(ih->set[S_STICK_DEADZONE].i, x, y);
}

static Dev *dev_find(InputhostInstance *ih, uint32_t id) {
    if (!id) return NULL;
    for (int i = 0; i < IH_MAX_DEV; i++) if (ih->dev[i].used && ih->dev[i].info.id == id) return &ih->dev[i];
    return NULL;
}
static int drives(const Dev *d) {
    return d->used && !d->removed && !d->blocked && (d->info.dev_class == INPUTHOST_DEV_PAD || d->info.dev_class == INPUTHOST_DEV_FAKE);
}
static int key_held(const InputhostInstance *ih, int u) {
    return u > 0 && u < INPUTHOST_KEY_COUNT && (ih->keys[u] || ih->skeys[u] || ih->evkeys[u]);
}
static uint32_t family_now(InputhostInstance *ih) {
    const char *t = ih->set[S_PAD_TYPE].text;
    if (t[0]) return !strcmp(t, "xbox") ? INPUTHOST_FAMILY_XBOX : !strcmp(t, "playstation") || !strcmp(t, "ps") ?
                     INPUTHOST_FAMILY_PLAYSTATION : INPUTHOST_FAMILY_NINTENDO;
    Dev *o = dev_find(ih, ih->owner);
    return o ? o->info.family : INPUTHOST_FAMILY_GENERIC;
}
static const char *family_word(uint32_t f) {
    static const char *const w[] = {"generic", "Xbox", "PlayStation", "Nintendo", "built-in", "Steam"};
    return f < 6 ? w[f] : "?";
}

// ---------------------------------------------------------------- the pipeline (st_mu held)
static void publish(InputhostInstance *ih, int p, const InputhostPlayerState *s) {
    Published *pb = &ih->pub[p];
    uint32_t w[15] = {s->connected, s->buttons, (uint32_t)s->lx, (uint32_t)s->ly, (uint32_t)s->rx, (uint32_t)s->ry,
                      (uint32_t)s->lt, (uint32_t)s->rt, s->caps, s->family, s->builtin, (uint32_t)s->seq,
                      (uint32_t)(s->seq >> 32), (uint32_t)s->t_ns, (uint32_t)(s->t_ns >> 32)};
    uint32_t q = atomic_load_explicit(&pb->seq, memory_order_relaxed);
    atomic_store_explicit(&pb->seq, q + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    for (int i = 0; i < 15; i++) atomic_store_explicit(&pb->w[i], w[i], memory_order_relaxed);
    atomic_store_explicit(&pb->seq, q + 2, memory_order_release);
}

// The menu keys (rule 6): F1 = Guide always; while the menu is open: the arrows, Return / Space (A), Escape / Backspace (B),
// and (menu v2) Q / Page Up and E / Page Down for the L / R tabs, F (Y: hold to see the game) and
// R (X: restore defaults). USB usage numbers.
static const struct { uint8_t key; uint32_t btn; } menu_keys_open[] = {
    {82, INPUTHOST_BTN_DPAD_UP}, {81, INPUTHOST_BTN_DPAD_DOWN}, {80, INPUTHOST_BTN_DPAD_LEFT}, {79, INPUTHOST_BTN_DPAD_RIGHT},
    {40, INPUTHOST_BTN_EAST}, {44, INPUTHOST_BTN_EAST}, {41, INPUTHOST_BTN_SOUTH}, {42, INPUTHOST_BTN_SOUTH},
    {20, INPUTHOST_BTN_LSHOULDER}, {75, INPUTHOST_BTN_LSHOULDER}, {8, INPUTHOST_BTN_RSHOULDER}, {78, INPUTHOST_BTN_RSHOULDER},
    {9, INPUTHOST_BTN_WEST}, {21, INPUTHOST_BTN_NORTH}};
static int is_menu_key(const InputhostInstance *ih, int k) {
    if (k == 58) return 1;
    for (size_t i = 0; ih->ui_open && i < sizeof menu_keys_open / sizeof menu_keys_open[0]; i++) if (menu_keys_open[i].key == k) return 1;
    return 0;
}
static int game_key_on(const InputhostInstance *ih, int k) {   // a key as the game side sees it (rule 6, rule 7)
    return key_held(ih, k) && !(ih->latch_any && ih->latch_keys[k]) && !is_menu_key(ih, k);
}
// The pads' sum: slot -1 every driving pad (policy single's player 1, and the UI path); under policy multi slot p the
// pads of player p (its one pad; player 0 also the host script's pad and other non-pad drivers).
typedef struct PadSum { uint32_t host, caps; int64_t ax[4]; int32_t lt, rt; } PadSum;
static int pad_in(const InputhostInstance *ih, const Dev *d, int slot) {
    if (slot < 0) return 1;
    if (d->info.id == ih->script_dev || d->info.dev_class != INPUTHOST_DEV_PAD) return slot == 0;
    return ih->slot_dev[slot] == d->info.id;
}
static void pad_sum(InputhostInstance *ih, int slot, PadSum *o) {
    int dz = ih->set[S_STICK_DEADZONE].i, thr = ih->set[S_TRIGGER_THRESHOLD].i;
    memset(o, 0, sizeof *o);
    for (int i = 0; i < IH_MAX_DEV; i++) {
        Dev *d = &ih->dev[i];
        if (!drives(d) || !pad_in(ih, d, slot)) continue;
        uint32_t h = d->host;
        int32_t a4 = d->axis[INPUTHOST_AXIS_LT] < 0 ? 0 : d->axis[INPUTHOST_AXIS_LT];
        int32_t a5 = d->axis[INPUTHOST_AXIS_RT] < 0 ? 0 : d->axis[INPUTHOST_AXIS_RT];
        if (a4 > thr) h |= 1u << INPUTHOST_PADH_LTRIGGER;
        if (a5 > thr) h |= 1u << INPUTHOST_PADH_RTRIGGER;
        int32_t x, y, rx = d->axis[2], ry = -d->axis[3];
        uint32_t dp;
        if (d->info.id == ih->script_dev) x = ih->hs_lx, y = ih->hs_ly, rx = ih->hs_rx, ry = ih->hs_ry, h |= ih->hs_pad | ih->ev_pad;
        else shape_left(ih, d, &x, &y, &dp), h |= dp, deadzone(dz, &rx, &ry);
        o->host |= h, o->ax[0] += x, o->ax[1] += y, o->ax[2] += rx, o->ax[3] += ry;
        o->lt = a4 > o->lt ? a4 : o->lt, o->rt = a5 > o->rt ? a5 : o->rt;
        o->caps |= d->info.caps;
    }
}
static void sum_axes(const PadSum *s, int32_t out[6]) {
    for (int k = 0; k < 4; k++) out[k] = (int32_t)(s->ax[k] > 32768 ? 32768 : s->ax[k] < -32768 ? -32768 : s->ax[k]);
    out[4] = s->lt, out[5] = s->rt;
}
// the pad that speaks for player p (rumble, light, family, labels): policy single the owner for every player
static uint32_t player_pad(const InputhostInstance *ih, int p) {
    return ih->multi && p > 0 ? ih->slot_dev[p] : ih->owner;
}
static uint32_t family_of(InputhostInstance *ih, int p) {
    if (!ih->multi || p == 0) return family_now(ih);
    Dev *d = dev_find(ih, ih->slot_dev[p]);
    return !d ? INPUTHOST_FAMILY_GENERIC : ih->set[S_PAD_TYPE].text[0] ? family_now(ih) : d->info.family;
}

// One player's state from its pads. Player 0 also gets the keyboard, the port actions, scripts, inject and the pointer.
// gate / gb: the menu's answer (5.1); withheld (policy multi): the host controls the menu took from the merged pad.
static void player_recompute(InputhostInstance *ih, int p, const PadSum *own, const int32_t a[6], int gate, uint32_t gb,
                             uint32_t withheld, int masked) {
    // what the game's pad side gets: the menu's answer when the port gates (5.1), else the raw pad
    uint32_t ghost = own->host;
    int32_t g[6] = {a[0], a[1], a[2], a[3], a[4], a[5]};
    if (gate && !ih->multi) {
        ghost = ih->ui_mask ? 0 : (own->host & ~(0x7FFFu | TRIG_HOST)) | std_to_host_ui(gb);
        g[0] = ih->ui_game.lx, g[1] = ih->ui_game.ly, g[2] = ih->ui_game.rx, g[3] = ih->ui_game.ry;
    } else if (gate) ghost = ih->ui_mask ? 0 : own->host & ~withheld;   // (multi: each player's own pad, less the menu's controls)
    ghost &= ~ih->latch_host;   // (rule 7, library focus: withheld until released; 0 when no latch)
    if (p == 0) ih__actions_apply(ih, &ghost, masked, game_key_on);   // (port actions: no work when none is declared)
    int stylus = p == 0 ? ih__stylus_mode(ih) : 0;   // the virtual stylus (touch.c): its button is not the game's
    if (p == 0) {
        int hb = ih__stylus_host_bit(ih);
        ih->tc.sbtn = 0;
        if (stylus >= 1 && stylus <= 3 && hb >= 0 && (ghost >> hb & 1)) ghost &= ~(1u << hb), ih->tc.sbtn = !masked;
    }
    // bindings: the player's (the keyboard drives player 1: rule 15)
    const InputhostLayout *L = ih->layout;
    uint32_t padlog = 0, keylog = 0;
    int dir[8] = {0};
    for (uint32_t c = 0; c < L->count; c++) {
        const InputhostControl *ctl = &L->controls[c];
        int h = ih->bind_pad[p][c], k = p == 0 ? ih->bind_key[0][c] : 0;
        int menu_key = is_menu_key(ih, k);
        int kh = key_held(ih, k) && !(ih->latch_any && ih->latch_keys[k]) && !menu_key && !ih->act_whk[k];   // (rule 6; withheld by an action)
        if (ctl->kind == INPUTHOST_CTL_BUTTON) {
            if (h >= 0 && h < INPUTHOST_PADH_COUNT && (ghost >> h & 1)) padlog |= ctl->bit;
            if (kh) keylog |= ctl->bit;
        } else if (ctl->bit < 8 && kh) dir[ctl->bit] = 1;
    }
    int32_t kx = (dir[INPUTHOST_DIR_LS_RIGHT] - dir[INPUTHOST_DIR_LS_LEFT]) * 32767;
    int32_t ky = (dir[INPUTHOST_DIR_LS_UP] - dir[INPUTHOST_DIR_LS_DOWN]) * 32767;
    int32_t krx = (dir[INPUTHOST_DIR_RS_RIGHT] - dir[INPUTHOST_DIR_RS_LEFT]) * 32767;
    int32_t kry = (dir[INPUTHOST_DIR_RS_UP] - dir[INPUTHOST_DIR_RS_DOWN]) * 32767;
    uint32_t sbtn = p == 0 ? ih->script_btn | (ih->frame_count < ih->inject_until ? ih->inject_btn : 0) : 0;
    int32_t sax[4] = {0};
    if (p == 0) memcpy(sax, ih->script_ax, sizeof sax);
    Dev *o = dev_find(ih, player_pad(ih, p));
    InputhostPlayerState s = {sizeof s};
    s.connected = p == 0 || o;   // (the keyboard always drives player 1: rule 15)
    s.buttons = (masked ? 0 : padlog | keylog) | sbtn;
    s.lx = ih__clamp_axis((int64_t)(masked ? 0 : kx + g[0]) + sax[0]);
    s.ly = ih__clamp_axis((int64_t)(masked ? 0 : ky + g[1]) + sax[1]);
    s.rx = ih__clamp_axis((int64_t)(masked ? 0 : krx + g[2]) + sax[2]);
    s.ry = ih__clamp_axis((int64_t)(masked ? 0 : kry + g[3]) + sax[3]);
    s.lt = masked ? 0 : g[4], s.rt = masked ? 0 : g[5];
    if (p == 0) {
        ih->ptr_btn = (masked ? 0 : padlog | keylog) | ih->script_btn;
        ih->ptr_ax[0] = s.lx, ih->ptr_ax[1] = s.ly, ih->ptr_ax[2] = s.rx, ih->ptr_ax[3] = s.ry;
    }
    if (p == 0 && (ih->flags & INPUTHOST_CFG_POINTER)) {   // the pointer's stick and its modifier are not the game's (virtual sources)
        uint32_t mb = ih__pointer_modifier_bit(ih), rb = ih__pointer_recenter_bit(ih);
        int ps = 2;   // right left none
        if (mb && (s.buttons & mb)) s.buttons &= ~mb, ps = 0;
        else if (ih__pointer_source(ih) == 2 || ih__pointer_stick_adds(ih)) ps = ih->set[S_POINTER_STICK].i;
        if (ps == 1) s.lx = s.ly = 0;
        if (ps == 0) s.rx = s.ry = 0;
        if (rb && ih->ptr_recenter && rb != ih->ptr_recenter && (s.buttons & rb)) s.buttons = (s.buttons & ~rb) | ih->ptr_recenter;
        uint32_t cb = ih__pointer_click_bit(ih);   // the touchpad click presses pointer_touchpad_click (touchpad pointer only)
        if (cb && !masked && (ghost >> INPUTHOST_PADH_TOUCHPAD & 1) && ih__pointer_source(ih) == 3) s.buttons |= cb, ih->ptr_btn |= cb;
    }
    if (stylus == 1) s.rx = s.ry = 0;   // (the stylus's stick: ptr_ax keeps it for the cursor)
    if (stylus == 2) s.lx = s.ly = 0;
    if (p == 0) ih__stylus_sync(ih);
    s.caps = own->caps;
    s.family = s.connected ? family_of(ih, p) : INPUTHOST_FAMILY_GENERIC;
    s.builtin = o && (o->info.flags & INPUTHOST_DEVF_BUILTIN) ? 1 : 0;
    InputhostPlayerState *prev = &ih->st[p];
    s.t_ns = ih->last_t_ns;
    s.seq = prev->seq;
    if (memcmp(&s.connected, &prev->connected, offsetof(InputhostPlayerState, seq) - offsetof(InputhostPlayerState, connected)) ||
        s.t_ns != prev->t_ns || !s.seq) {
        s.seq = prev->seq + 1;
        *prev = s;
        publish(ih, p, &s);
    }
    uint32_t *lf = p == 0 ? &ih->last_family : &ih->last_family_p[p];
    if (s.family != *lf) {
        ih__log(ih, 2, "[inputhost] player %d prompts: %s\n", p + 1, family_word(s.family));
        ih__event(ih, INPUTHOST_EV_FAMILY_CHANGED, p, player_pad(ih, p), (int)s.family, 0);
        *lf = s.family;
    }
}
static void policy_follow(InputhostInstance *ih);
// no_user_input (1 on, 0 off, -1: on while a script is set): at create, and again when a port value sets it later
// (inputhost_setting_set, e.g. core/port's warp rule); the devices already there follow. Under st_mu or before create returns.
void ih__user_block(InputhostInstance *ih) {
    int nui = ih->set[S_NO_USER_INPUT].i;
    int was = ih->user_blocked;
    ih->user_blocked = nui >= 0 ? nui : (ih->set[S_SCRIPT].text[0] || ih->set[S_HOST_SCRIPT].text[0] || ih->set[S_BIND_TEST].text[0]);
    if (ih->user_blocked && !was) ih__log(ih, 2, "[inputhost] scripted run: the user's keyboard, mouse and pads drive nothing\n");
    for (int i = 0; i < IH_MAX_DEV; i++) {
        Dev *d = &ih->dev[i];
        if (d->used) d->blocked = ih->user_blocked && !(d->info.flags & INPUTHOST_DEVF_SYNTHETIC);
    }
}

void ih__recompute(InputhostInstance *ih) {
    if ((ih->set[S_PLAYERS].i == PLAYERS_MULTI && ih->max_players > 1) != ih->multi) policy_follow(ih);
    PadSum all;
    pad_sum(ih, -1, &all);
    uint32_t host = all.host;
    ih->raw_host = host;
    sum_axes(&all, ih->raw_ax);
    // the menu keys (rule 6, menu_keys_open): F1 = Guide always; the others only while the menu is open
    uint32_t mk = key_held(ih, 58) ? INPUTHOST_BTN_GUIDE : 0;
    if (ih->focus == INPUTHOST_FOCUS_TEXT) {   // (rule 6b: text entry. Return, Escape, Backspace and Delete are text, be_key;
        // the menu_keys_open letters and Space are text too, so the table is off)
        if (key_held(ih, 82)) mk |= INPUTHOST_BTN_DPAD_UP;
        if (key_held(ih, 81)) mk |= INPUTHOST_BTN_DPAD_DOWN;
        if (key_held(ih, 80)) mk |= INPUTHOST_BTN_LSHOULDER;   // (left / right move the text cursor)
        if (key_held(ih, 79)) mk |= INPUTHOST_BTN_RSHOULDER;
    } else
        for (size_t i = 0; ih->ui_open && i < sizeof menu_keys_open / sizeof menu_keys_open[0]; i++)
            if (key_held(ih, menu_keys_open[i].key)) mk |= menu_keys_open[i].btn;
    ih->menu_keys = mk;
    int gate = (ih->flags & INPUTHOST_CFG_UI_GATE) && ih->ui_have;
    uint32_t gb = gate ? ih->ui_game.buttons & ~(ih->ui_keys_at_feed & ~host_to_std(host)) : 0;   // (menu keys never reach the game)
    int masked = ((ih->flags & INPUTHOST_CFG_UI_GATE) && ih->ui_mask) || ih->focus != INPUTHOST_FOCUS_GAME;
    if (ih->latch_any) {   // (rule 7, library focus: withheld until released)
        ih->latch_host &= host;
        int any = ih->latch_host != 0;
        for (int u = 1; u < INPUTHOST_KEY_COUNT; u++) if (ih->latch_keys[u]) { ih->latch_keys[u] = (uint8_t)key_held(ih, u); any |= ih->latch_keys[u]; }
        ih->latch_any = any;
    }
    if (!ih->multi) { player_recompute(ih, 0, &all, ih->raw_ax, gate, gb, 0, masked); return; }
    uint32_t withheld = gate ? (host & (0x7FFFu | TRIG_HOST)) & ~std_to_host_ui(gb) : 0;
    for (uint32_t p = 0; p < ih->max_players; p++) {
        PadSum own;
        int32_t a[6];
        pad_sum(ih, (int)p, &own);
        sum_axes(&own, a);
        player_recompute(ih, (int)p, &own, a, gate, gb, withheld, masked);
    }
}

// ---------------------------------------------------------------- lifecycle
API InputhostErr inputhost_create(const InputhostConfig *cfg, InputhostInstance **out) {
    if (out) *out = NULL;
    if (!cfg || !out || cfg->size < offsetof(InputhostConfig, pointer_activity) || !cfg->host || cfg->host->size < sizeof(InputhostHost))
        return INPUTHOST_E_INVALID;
    if (!NXGLUE_ABI_OK(cfg->abi) || !NXGLUE_ABI_OK(cfg->host->abi)) return INPUTHOST_E_ABI;   // (one library version, S2L F2)
    if (cfg->max_players < 1 || cfg->max_players > INPUTHOST_MAX_PLAYERS) return INPUTHOST_E_INVALID;
    const InputhostLayout *L = cfg->layout ? cfg->layout : &ih__position_layout;
    if (L->size < sizeof(InputhostLayout) || !L->controls || L->count < 1 || L->count > INPUTHOST_MAX_CONTROLS)
        return INPUTHOST_E_INVALID;
    for (uint32_t c = 0; c < L->count; c++) {
        const InputhostControl *k = &L->controls[c];
        if (!k->ini || (k->kind == INPUTHOST_CTL_BUTTON && (!k->bit || (k->bit & (k->bit - 1)))) ||
            (k->kind == INPUTHOST_CTL_STICK_DIR && k->bit > 7) || k->kind > 1) return INPUTHOST_E_INVALID;
    }
    InputhostInstance *ih = calloc(1, sizeof *ih);
    if (!ih) return INPUTHOST_E_LIMIT;
    ih->host = *cfg->host;
    ih->layout = L;
    ih->max_players = cfg->max_players;
    ih->flags = cfg->flags;
    snprintf(ih->prefix, sizeof ih->prefix, "%s", cfg->port_prefix ? cfg->port_prefix : "");
    const char *ppfx = ih__profile_prefix();   // the profile's [port] prefix when the port gave none in code
    if (!cfg->port_prefix && ppfx && strlen(ppfx) + 1 < sizeof ih->prefix) snprintf(ih->prefix, sizeof ih->prefix, "%s_", ppfx);
    pthread_mutex_init(&ih->dev_mu, NULL), pthread_mutex_init(&ih->st_mu, NULL), pthread_mutex_init(&ih->q_mu, NULL);
    ih->next_id = 0;
    ih->last_family = INPUTHOST_FAMILY_GENERIC;
    if (INPUTHOST_HAS(cfg, InputhostConfig, pointer_recenter))
        ih->ptr_activity = cfg->pointer_activity, ih->ptr_recenter = cfg->pointer_recenter;
    ih__motion_init(ih, cfg->motion_rate_hz);
    ih__touch_init(ih);
    ih__log(ih, 2, "[inputhost] %s, layout %s, players %u\n", inputhost_version_string(), L->name ? L->name : "?", ih->max_players);
    ih__settings_defaults(ih);
    ih__settings_profile(ih);
    ih__settings_env(ih);
    for (uint32_t p = 0; p < INPUTHOST_MAX_PLAYERS; p++) ih__bindings_reset(ih, (int)p, INPUTHOST_DEV_PAD), ih__bindings_reset(ih, (int)p, INPUTHOST_DEV_KEYBOARD);
    for (uint32_t p = 0; p < INPUTHOST_MAX_PLAYERS; p++) ih->last_family_p[p] = INPUTHOST_FAMILY_GENERIC;
    ih__user_block(ih);
    if (ih->set[S_RECORD].text[0]) {
        ih->record = fopen(ih->set[S_RECORD].text, "w");
        if (!ih->record) ih__log(ih, 1, "[inputhost] record: cannot write %s\n", ih->set[S_RECORD].text);
        else fprintf(ih->record, "# inputhost-trace 1\n# %s, layout %s\n", inputhost_version_string(), L->name ? L->name : "?");
    }
    if (ih->set[S_HOST_SCRIPT].text[0]) {   // (the host script's own pad: synthetic, unshaped, exempt from the block)
        Dev *d = &ih->dev[IH_MAX_DEV - 1];
        d->used = 1;
        d->info = (InputhostDeviceInfo){sizeof d->info, ++ih->next_id, INPUTHOST_DEV_FAKE, INPUTHOST_FAMILY_GENERIC, 0,
                                        INPUTHOST_DEVF_SYNTHETIC, 0, 0, "host script", "host-script", "host-script"};
        d->raw_sticks = 1;
        ih->script_dev = d->info.id;
    }
    ih__recompute(ih);
    *out = ih;
    ih__flush(ih);
    return INPUTHOST_OK;
}

static void rumble_zero(InputhostInstance *ih, int forget, const char *why);
static void rumble_stop_everything(InputhostInstance *ih, const char *why);
static void rumble_tick(InputhostInstance *ih);
static void dev_stop(InputhostInstance *ih, Dev *d, const char *why);
static void dev_stop_pair(InputhostInstance *ih, Dev *d, const char *why);
static void multi_post(InputhostInstance *ih);
API void inputhost_destroy(InputhostInstance *ih) {
    if (!ih) return;
    rumble_stop_everything(ih, "destroy");
    ih__lock(&ih->dev_mu);
    for (int i = 0; i < IH_MAX_DEV; i++) {
        Dev *d = &ih->dev[i];
        if (d->used && d->ops.close) d->ops.close(d->ctx);
        d->used = 0;
    }
    ih__unlock(&ih->dev_mu);
    if (ih->record) fclose(ih->record);
    ih__scripts_free(ih);
    ih__flush(ih);
    pthread_mutex_destroy(&ih->dev_mu), pthread_mutex_destroy(&ih->st_mu), pthread_mutex_destroy(&ih->q_mu);
    for (int i = 0; i < S_COUNT; i++) free(ih->set[i].big);
    free(ih);
}

// ---------------------------------------------------------------- players (policy single, 7.4 / 7.4.1)
static Dev *pick_owner(InputhostInstance *ih) {   // the most recently used (then most recently added) driving pad
    Dev *best = NULL;
    for (int i = 0; i < IH_MAX_DEV; i++) {
        Dev *d = &ih->dev[i];
        if (!drives(d) || d->info.id == ih->script_dev) continue;
        if (!best || d->active_ns > best->active_ns || (d->active_ns == best->active_ns && d->added_order > best->added_order)) best = d;
    }
    return best;
}
static void set_owner(InputhostInstance *ih, Dev *d, const char *event, const char *step) {
    uint32_t id = d ? d->info.id : 0;
    if (id == ih->owner && strcmp(event, "added")) return;
    if (d) ih__log(ih, 2, "[inputhost] assign %s: player 1 <- %s (%s), step %s, policy single\n", event, d->info.name, d->info.identity, step);
    else ih__log(ih, 2, "[inputhost] assign %s: player 1 <- keyboard only (no pad left), policy single\n", event);
    if (id != ih->owner) ih__event(ih, INPUTHOST_EV_PLAYER_CHANGED, 0, id, 0, 0);
    ih->owner = id;
}

// ---------------------------------------------------------------- players (policy multi, r8; st_mu held)
// One pad per player: the first pad takes player 1, later pads the lowest free player; a pad past the last player waits
// (drives nothing) until a player frees. A removed pad frees its player; when player 1 empties, the most recently used
// pad moves into it (never keyboard-only while a pad is there). Player 1 follows the controller in use: a press on
// another player's pad swaps it into player 1 while player 1's pad is untouched this session or idle for 30 s and no
// other player's pad was used in the last 30 s; the pad it replaces takes its player number. No swaps once local co-op
// is seen: two players' pads used within 1 s of each other, or the game granted 2+ players (players_request).
#define SWAP_IDLE_NS 30000000000ull
#define COOP_NS 1000000000ull
static int slot_of_dev(const InputhostInstance *ih, uint32_t id) {
    if (!id) return -1;
    for (uint32_t p = 0; p < ih->max_players; p++) if (ih->slot_dev[p] == id) return (int)p;
    return -1;
}
static void slot_set(InputhostInstance *ih, int p, uint32_t id, const char *event, const char *step) {
    if (ih->slot_dev[p] == id) return;
    ih->slot_dev[p] = id;
    if (p == 0) ih->owner = id;
    Dev *d = dev_find(ih, id);
    if (d) ih__log(ih, 2, "[inputhost] assign %s: player %d <- %s (%s), step %s, policy multi\n", event, p + 1, d->info.name,
                   d->info.identity, step);
    else ih__log(ih, 2, "[inputhost] assign %s: player %d <- %s, policy multi\n", event, p + 1,
                 p == 0 ? "keyboard only (no pad left)" : "no pad");
    ih__event(ih, INPUTHOST_EV_PLAYER_CHANGED, p, id, 0, 0);
    ih->leds_due = 1;
    ih->stop_players |= 1u << p;   // (the motors of the player's old pad stop: multi_post)
}
static int pad_waits(const InputhostInstance *ih, const Dev *d) {   // a driving pad with no player
    return drives(d) && d->info.dev_class == INPUTHOST_DEV_PAD && d->info.id != ih->script_dev && slot_of_dev(ih, d->info.id) < 0;
}
static int lowest_free(const InputhostInstance *ih) {
    for (uint32_t p = 0; p < ih->max_players; p++) if (!ih->slot_dev[p]) return (int)p;
    return -1;
}
static void fill_slots(InputhostInstance *ih, const char *event) {   // waiting pads take free players, oldest first
    for (;;) {
        int p = lowest_free(ih);
        Dev *best = NULL;
        for (int i = 0; p >= 0 && i < IH_MAX_DEV; i++)
            if (pad_waits(ih, &ih->dev[i]) && (!best || ih->dev[i].added_order < best->added_order)) best = &ih->dev[i];
        if (!best) return;
        slot_set(ih, p, best->info.id, event, p == 0 ? "first pad" : "free player");
    }
}
static void slot_freed(InputhostInstance *ih, int s, const char *event) {   // player s lost its pad
    if (s == 0) {   // the most recently used pad (any player, or waiting) moves into player 1
        Dev *best = NULL;
        for (int i = 0; i < IH_MAX_DEV; i++) {
            Dev *d = &ih->dev[i];
            if (!drives(d) || d->info.dev_class != INPUTHOST_DEV_PAD || d->info.id == ih->script_dev || d->info.id == ih->slot_dev[0]) continue;
            if (!best || d->active_ns > best->active_ns || (d->active_ns == best->active_ns && d->added_order > best->added_order)) best = d;
        }
        if (best) {
            int q = slot_of_dev(ih, best->info.id);
            if (q > 0) slot_set(ih, q, 0, event, "moved to player 1");
            slot_set(ih, 0, best->info.id, event, "last used");
        } else slot_set(ih, 0, 0, event, "none");
    } else slot_set(ih, s, 0, event, "none");
    fill_slots(ih, event);
}
static void swap_slots(InputhostInstance *ih, int a, int b, const char *event, const char *step) {
    uint32_t da = ih->slot_dev[a], db = ih->slot_dev[b];
    if (a == b || da == db) return;
    slot_set(ih, a, db, event, step);
    slot_set(ih, b, da, event, step);
}
// The players row changed (the port's profile, ini or menu: a restart row, but the ini arrives after create):
// multi takes the pads in slot order from the owner; single keeps player 1's pad as the owner, players 2-8 read empty.
static void policy_follow(InputhostInstance *ih) {
    ih->multi = !ih->multi;
    if (ih->multi) {
        ih__log(ih, 2, "[inputhost] policy multi: one pad per player, %u players\n", ih->max_players);
        uint32_t o = ih->owner;
        memset(ih->slot_dev, 0, sizeof ih->slot_dev);
        ih->owner = 0;
        for (int i = 0; i < IH_MAX_DEV; i++) ih->dev[i].led_slot = -1;
        if (o) slot_set(ih, 0, o, "policy", "player 1's pad");
        fill_slots(ih, "policy");
        return;
    }
    ih__log(ih, 2, "[inputhost] policy single: every pad drives player 1\n");
    memset(ih->slot_dev, 0, sizeof ih->slot_dev);
    if (!ih->owner) set_owner(ih, pick_owner(ih), "policy", "any pad");
    ih->coop = ih->p1_touched = 0, ih->stop_players = 0;
    for (uint32_t p = 1; p < INPUTHOST_MAX_PLAYERS; p++) {
        InputhostPlayerState z = {sizeof z};
        z.seq = ih->st[p].seq + 1;
        ih->st[p] = z;
        publish(ih, (int)p, &z);
        ih->last_family_p[p] = INPUTHOST_FAMILY_GENERIC;
    }
}
static void multi_touch(InputhostInstance *ih, Dev *d, uint64_t t) {
    int s = slot_of_dev(ih, d->info.id);
    if (s < 0) return;   // (a waiting pad drives nothing)
    for (uint32_t q = 0; q < ih->max_players && !ih->coop; q++) {   // two players at once: local co-op for the session
        Dev *e = (int)q == s ? NULL : dev_find(ih, ih->slot_dev[q]);
        if (e && e->active_ns && t - e->active_ns <= COOP_NS) {
            ih->coop = 1;
            ih__log(ih, 2, "[inputhost] players %d and %u both in use: local co-op, player 1 stays on its pad, policy multi\n",
                    s + 1, q + 1);
        }
    }
    if (s == 0) { ih->p1_touched = 1; return; }
    if (ih->coop) return;
    Dev *o = dev_find(ih, ih->slot_dev[0]);
    if (ih->p1_touched && o && o->active_ns && t - o->active_ns <= SWAP_IDLE_NS) return;   // player 1 is in use
    for (uint32_t q = 1; q < ih->max_players; q++) {   // another player in use: no swaps
        Dev *e = (int)q == s ? NULL : dev_find(ih, ih->slot_dev[q]);
        if (e && e->active_ns && t - e->active_ns <= SWAP_IDLE_NS) return;
    }
    swap_slots(ih, 0, s, "used", "player 1 follows the controller in use");
    ih->p1_touched = 1;
}

// ---------------------------------------------------------------- back-end seam
API void inputhost_be_log(InputhostInstance *ih, int level, const char *fmt, ...) {
    if (!ih || !fmt) return;
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    size_t n = strlen(msg);
    ih__log(ih, level, n && msg[n - 1] == '\n' ? "%s" : "%s\n", msg);
    ih__flush(ih);   // (a no-op under a library lock: the outermost call flushes)
}
static uint64_t ev_time(InputhostInstance *ih, uint64_t t) { return t ? t : ih__now(ih); }

API InputhostErr inputhost_be_add(InputhostInstance *ih, InputhostDeviceInfo *info, const InputhostDeviceOps *ops, void *ctx,
                                  uint32_t *id_out) {
    if (id_out) *id_out = 0;
    if (!ih || !info || info->size < sizeof *info || (ops && ops->size < sizeof *ops)) return INPUTHOST_E_INVALID;
    ih__lock(&ih->dev_mu);
    ih__lock(&ih->st_mu);
    Dev *d = NULL;
    for (int i = 0; i < IH_MAX_DEV - 1 && !d; i++) if (!ih->dev[i].used) d = &ih->dev[i];
    if (!d) { ih__unlock(&ih->st_mu); ih__unlock(&ih->dev_mu); return INPUTHOST_E_LIMIT; }
    memset(d, 0, sizeof *d);
    d->used = 1;
    info->id = ++ih->next_id;
    d->info = *info;
    d->info.name[sizeof d->info.name - 1] = d->info.identity[sizeof d->info.identity - 1] = d->info.model[sizeof d->info.model - 1] = 0;
    if (ops) d->ops = *ops;
    d->ctx = ctx;
    d->added_order = ++ih->add_counter;
    d->blocked = ih->user_blocked && !(info->flags & INPUTHOST_DEVF_SYNTHETIC);
    ih->last_t_ns = ev_time(ih, 0);
    if (ih->record) fprintf(ih->record, "dev %u %u %u %u %04x:%04x %s\n%llu add %u\n", d->info.id, d->info.dev_class, d->info.family,
                            d->info.caps, d->info.vendor, d->info.product, d->info.name,
                            (unsigned long long)(ih->last_t_ns / 1000000ull), d->info.id);
    ih__event(ih, INPUTHOST_EV_DEVICE_ADDED, -1, d->info.id, (int)d->info.dev_class, 0);
    int led = 0;
    if (d->blocked) ih__log(ih, 2, "[inputhost] %s: user input is off, the pad drives nothing\n", d->info.name);
    else if (d->info.dev_class == INPUTHOST_DEV_PAD && ih->multi) {
        d->led_slot = -1;
        fill_slots(ih, "added");
        if (slot_of_dev(ih, d->info.id) < 0)
            ih__log(ih, 2, "[inputhost] assign added: %s (%s) waits, every player has a pad, policy multi\n", d->info.name, d->info.identity);
    } else if (d->info.dev_class == INPUTHOST_DEV_PAD) {
        if (!ih->owner) set_owner(ih, d, "added", "any pad");
        else ih__log(ih, 2, "[inputhost] assign added: %s (%s) joins player 1, policy single\n", d->info.name, d->info.identity);
        led = ih->set[S_PLAYER_LEDS].i && d->ops.player_index;
    }
    ih__recompute(ih);
    ih__unlock(&ih->st_mu);
    if (led) d->ops.player_index(d->ctx, 0);   // (the indicator follows the slot: rule 19; under the device lock only)
    if (ih->multi) multi_post(ih);
    if (d->info.dev_class == INPUTHOST_DEV_PAD) dev_stop(ih, d, "pad added");   // (a pad left buzzing by an earlier run stops)
    ih__unlock(&ih->dev_mu);
    if (id_out) *id_out = d->info.id;
    ih__flush(ih);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_be_remove(InputhostInstance *ih, uint32_t id) {
    if (!ih) return INPUTHOST_E_INVALID;
    ih__lock(&ih->dev_mu);   // (rule 9: waits for a rumble call in flight on another thread)
    ih__lock(&ih->st_mu);
    Dev *d = dev_find(ih, id);
    if (!d || id == ih->script_dev) { ih__unlock(&ih->st_mu); ih__unlock(&ih->dev_mu); return INPUTHOST_E_NO_DEVICE; }
    d->removed = 1;
    ih->last_t_ns = ev_time(ih, 0);
    if (ih->record) fprintf(ih->record, "%llu remove %u\n", (unsigned long long)(ih->last_t_ns / 1000000ull), id);
    for (int p = 0; p < INPUTHOST_MAX_PLAYERS; p++) if (ih->rum[p].rumble_dev == id) ih->rum[p].rumble_dev = 0;
    if (ih->multi) {
        int s = slot_of_dev(ih, id);
        if (s >= 0) {
            ih__log(ih, 2, "[inputhost] assign removed: %s (%s) left player %d\n", d->info.name, d->info.identity, s + 1);
            slot_freed(ih, s, "removed");
        }
    } else if (ih->owner == id) {
        ih__log(ih, 2, "[inputhost] assign removed: %s (%s) left player 1\n", d->info.name, d->info.identity);
        set_owner(ih, pick_owner(ih), "removed", "any pad");
    }
    ih__event(ih, INPUTHOST_EV_DEVICE_REMOVED, -1, id, (int)d->info.dev_class, 0);
    ih__recompute(ih);
    ih__unlock(&ih->st_mu);
    // (removed stays set through the teardown, and the slot is cleared under both locks (internal.h): a frame computed
    //  meanwhile never sees the departed pad as present - review F5, 11-21)
    if (d->info.dev_class == INPUTHOST_DEV_PAD) dev_stop_pair(ih, d, "pad removed");   // (before the close; a pad that is gone ignores it)
    if (ih->multi) multi_post(ih);
    if (d->ops.close) d->ops.close(d->ctx);
    ih__lock(&ih->st_mu);
    memset(d, 0, sizeof *d);
    ih__unlock(&ih->st_mu);
    ih__unlock(&ih->dev_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

static void touch(InputhostInstance *ih, Dev *d, uint64_t t) {
    d->active_ns = t;
    if (d->blocked || d->info.dev_class != INPUTHOST_DEV_PAD) return;
    if (ih->multi) multi_touch(ih, d, t);
    else if (ih->owner != d->info.id) set_owner(ih, d, "used", "last used");
}
// after a call under st_mu alone: a slot change (multi) moves the indicators and stops the old motors
void ih__slots_follow(InputhostInstance *ih, int due) {
    if (!due) return;
    ih__lock(&ih->dev_mu);
    multi_post(ih);
    ih__unlock(&ih->dev_mu);
}

API InputhostErr inputhost_be_button(InputhostInstance *ih, uint32_t id, int code, int down, uint64_t t) {
    if (!ih || code < 0 || code >= INPUTHOST_PADH_LTRIGGER) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    Dev *d = dev_find(ih, id);
    if (!d) { ih__unlock(&ih->st_mu); return INPUTHOST_E_NO_DEVICE; }
    t = ev_time(ih, t);
    ih->consumed = 0;
    if (ih->record) fprintf(ih->record, "%llu btn %u %d %d\n", (unsigned long long)(t / 1000000ull), id, code, down != 0);
    if (ih->cap.state == INPUTHOST_CAPTURE_WAITING && !d->blocked) {
        if (down) ih__capture_take(ih, 1, code);
        ih->consumed = 1;
    } else {
        if (down) d->host |= 1u << code; else d->host &= ~(1u << code);
        if (down) touch(ih, d, t);
        ih->last_t_ns = t;
        ih__recompute(ih);
    }
    int due = ih->leds_due;
    ih__unlock(&ih->st_mu);
    ih__slots_follow(ih, due);
    ih__flush(ih);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_be_axis(InputhostInstance *ih, uint32_t id, int axis, int value, uint64_t t) {
    if (!ih || axis < 0 || axis >= INPUTHOST_AXIS_COUNT) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    Dev *d = dev_find(ih, id);
    if (!d) { ih__unlock(&ih->st_mu); return INPUTHOST_E_NO_DEVICE; }
    t = ev_time(ih, t);
    ih->consumed = 0;
    if (ih->record) fprintf(ih->record, "%llu axis %u %d %d\n", (unsigned long long)(t / 1000000ull), id, axis, value);
    value = value < -32768 ? -32768 : value > 32767 ? 32767 : value;
    if (ih->cap.state == INPUTHOST_CAPTURE_WAITING && !d->blocked) {   // (sticks: nothing moves while waiting)
        if (axis >= INPUTHOST_AXIS_LT && value > ih->set[S_TRIGGER_THRESHOLD].i)
            ih__capture_take(ih, 2, axis == INPUTHOST_AXIS_LT ? INPUTHOST_PADH_LTRIGGER : INPUTHOST_PADH_RTRIGGER);
        ih->consumed = 1;
    } else {
        int active = 0, same = 0;
        if (axis >= INPUTHOST_AXIS_LT) {
            d->axis[axis] = value;
            active = value > ih->set[S_TRIGGER_THRESHOLD].i;
        } else if (axis < 2) {   // the left stick: shaped before and after, so rest-to-rest jitter changes nothing
            int32_t bx, by, ax, ay;
            uint32_t bd, ad;
            shape_left(ih, d, &bx, &by, &bd);
            d->axis[axis] = value;
            int a = abs(value);
            if (a >= 27853) { if (!(d->in_ext & (1 << axis)) && d->ext_jumps < 255) d->ext_jumps++; d->in_ext |= (uint8_t)(1 << axis); }
            else { d->in_ext &= (uint8_t)~(1 << axis); if (a >= 4915) d->seen_mid = 1; }
            shape_left(ih, d, &ax, &ay, &ad);
            same = bx == ax && by == ay && bd == ad;
            active = ax || ay || ad;
        } else {   // the right stick
            int32_t x = d->axis[axis & ~1], y = d->axis[axis | 1], bx, by, dz = ih->set[S_STICK_DEADZONE].i;
            bx = x, by = y;
            deadzone(dz, &bx, &by);
            d->axis[axis] = value;
            x = d->axis[axis & ~1], y = d->axis[axis | 1];
            deadzone(dz, &x, &y);
            same = bx == x && by == y;
            active = x || y;   // (a noisy stick inside the deadzone cannot take over: 7.4)
        }
        if (active) touch(ih, d, t);
        ih->last_t_ns = t;
        if (!same || ih->leds_due) ih__recompute(ih);
    }
    int due = ih->leds_due;
    ih__unlock(&ih->st_mu);
    ih__slots_follow(ih, due);
    ih__flush(ih);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_be_sensor(InputhostInstance *ih, uint32_t id, int kind, const float v[3], uint64_t t) {
    if (!ih || !v || (kind != INPUTHOST_SENSOR_GYRO && kind != INPUTHOST_SENSOR_ACCEL)) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    Dev *d = dev_find(ih, id);
    if (!d) { ih__unlock(&ih->st_mu); return INPUTHOST_E_NO_DEVICE; }
    t = ev_time(ih, t);
    if (ih->record) fprintf(ih->record, "%llu sens %u %d %.6g %.6g %.6g\n", (unsigned long long)(t / 1000000ull), id, kind,
                            (double)v[0], (double)v[1], (double)v[2]);
    if (!d->blocked && id == ih->owner) ih__motion_reading(ih, id, kind, v, t);   // (no recompute: read by motion_read)
    ih__unlock(&ih->st_mu);
    return INPUTHOST_OK;
}
API InputhostErr inputhost_be_touchpad(InputhostInstance *ih, uint32_t id, int touchpad, int ntouchpads, int finger, int down,
                                      float x, float y, uint64_t t) {
    if (!ih || touchpad < 0 || ntouchpads <= touchpad || finger < 0) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    Dev *d = dev_find(ih, id);
    if (!d) { ih__unlock(&ih->st_mu); return INPUTHOST_E_NO_DEVICE; }
    t = ev_time(ih, t);
    if (ih->record) fprintf(ih->record, "%llu tpad %u %d %d %d %d %.6g %.6g\n", (unsigned long long)(t / 1000000ull), id, touchpad,
                            ntouchpads, finger, down != 0, (double)x, (double)y);
    x = x < 0 ? 0 : x > 1 ? 1 : x, y = y < 0 ? 0 : y > 1 ? 1 : y;
    uint32_t owner = ih->owner;
    if (!d->blocked && down && ih->cap.state != INPUTHOST_CAPTURE_WAITING) touch(ih, d, t);   // (a finger is use: it owns the slot)
    if (!d->blocked && id == ih->owner && !ih__touchpad_touch(ih, id, touchpad, ntouchpads, finger, down != 0, x, y, t))   // (touch_stylus touchpad: the surface's)
        ih__motion_touchpad(ih, id, touchpad, ntouchpads, finger, down != 0, x, y);
    if (ih->owner != owner || ih->leds_due) ih__recompute(ih);   // (no state of its own: read by motion_read, like a sensor)
    int due = ih->leds_due;
    ih__unlock(&ih->st_mu);
    ih__slots_follow(ih, due);
    ih__flush(ih);
    return INPUTHOST_OK;
}
// rule 6b (focus TEXT): the keys a text entry reads as text: Return / keypad Enter, Escape, Backspace, Delete
static const char *text_key(int usage) {
    switch (usage) {
    case 40: case 88: return "\r";
    case 41: return "\x1b";
    case 42: return "\b";
    case 76: return "\x7f";
    default: return NULL;
    }
}
API InputhostErr inputhost_be_key(InputhostInstance *ih, uint32_t id, int usage, int down, int repeat, uint64_t t) {
    if (!ih || usage <= 0 || usage >= INPUTHOST_KEY_COUNT) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    Dev *d = id ? dev_find(ih, id) : NULL;
    int synthetic = d && (d->info.flags & INPUTHOST_DEVF_SYNTHETIC);
    t = ev_time(ih, t);
    ih->consumed = 0;
    if (ih->record) fprintf(ih->record, "%llu key %d %d\n", (unsigned long long)(t / 1000000ull), usage, down != 0);
    if (ih->user_blocked && !synthetic) {
        ih__unlock(&ih->st_mu);
        return INPUTHOST_E_DENIED;
    }
    if (ih->cap.state == INPUTHOST_CAPTURE_WAITING) {
        if (down && !repeat) ih__capture_take(ih, 0, usage);
        ih->consumed = 1;
    } else if (ih->focus == INPUTHOST_FOCUS_TEXT && down && text_key(usage)) {   // (rule 6b: the key as text, repeats too)
        ih__text_push(ih, text_key(usage));
        if (!repeat) (synthetic ? ih->evkeys : ih->keys)[usage] = 1, ih->last_t_ns = t, ih__recompute(ih);
    } else if (!repeat) {
        (synthetic ? ih->evkeys : ih->keys)[usage] = down != 0;
        ih->last_t_ns = t;
        ih__recompute(ih);
    }
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

void ih__text_push(InputhostInstance *ih, const char *utf8) {
    if (ih->textn < 8) snprintf(ih->textq[ih->textn++], sizeof ih->textq[0], "%s", utf8);
}
API InputhostErr inputhost_be_text(InputhostInstance *ih, uint32_t id, const char *utf8) {
    if (!ih || !utf8) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    Dev *d = id ? dev_find(ih, id) : NULL;
    int ok = !(ih->user_blocked && !(d && (d->info.flags & INPUTHOST_DEVF_SYNTHETIC))) && ih->cap.state != INPUTHOST_CAPTURE_WAITING;
    if (ok) ih__text_push(ih, utf8);
    ih->consumed = !ok && ih->cap.state == INPUTHOST_CAPTURE_WAITING;
    ih__unlock(&ih->st_mu);
    return ok ? INPUTHOST_OK : INPUTHOST_E_DENIED;
}
API int inputhost_be_consumed(InputhostInstance *ih) { return ih ? ih->consumed : 0; }

// the host script's own events (script.c, st_mu held): through capture first, as a player's presses
int ih__synthetic_button(InputhostInstance *ih, int code, int down) {
    if (ih->cap.state == INPUTHOST_CAPTURE_WAITING) { if (down) ih__capture_take(ih, 1, code); return 0; }
    uint32_t before = ih->ev_pad;
    if (down) ih->ev_pad |= 1u << code; else ih->ev_pad &= ~(1u << code);
    return before != ih->ev_pad;
}
void ih__synthetic_key(InputhostInstance *ih, int usage, int down) {
    if (usage <= 0 || usage >= INPUTHOST_KEY_COUNT) return;
    if (ih->cap.state == INPUTHOST_CAPTURE_WAITING) { if (down) ih__capture_take(ih, 0, usage); return; }
    ih->evkeys[usage] = down != 0;
}

// ---------------------------------------------------------------- queries
API InputhostErr inputhost_player_state(InputhostInstance *ih, int player, InputhostPlayerState *out) {
    if (!out || out->size < sizeof(InputhostPlayerState)) return INPUTHOST_E_INVALID;
    uint32_t size = out->size;
    memset(out, 0, sizeof *out);
    out->size = size;
    if (!ih) return INPUTHOST_E_INVALID;
    if (player < 0 || (uint32_t)player >= ih->max_players) return INPUTHOST_E_NO_PLAYER;
    Published *pb = &ih->pub[player];
    uint32_t w[15], q0, q1;
    do {   // (seqlock: wait-free for the reader unless a write is in progress on another thread)
        q0 = atomic_load_explicit(&pb->seq, memory_order_acquire);
        for (int i = 0; i < 15; i++) w[i] = atomic_load_explicit(&pb->w[i], memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        q1 = atomic_load_explicit(&pb->seq, memory_order_relaxed);
    } while ((q0 & 1) || q0 != q1);
    out->connected = w[0], out->buttons = w[1];
    out->lx = (int32_t)w[2], out->ly = (int32_t)w[3], out->rx = (int32_t)w[4], out->ry = (int32_t)w[5];
    out->lt = (int32_t)w[6], out->rt = (int32_t)w[7];
    out->caps = w[8], out->family = w[9], out->builtin = w[10];
    out->seq = w[11] | (uint64_t)w[12] << 32, out->t_ns = w[13] | (uint64_t)w[14] << 32;
    return INPUTHOST_OK;
}

API InputhostErr inputhost_player_info(InputhostInstance *ih, int player, InputhostPlayerInfo *out) {
    if (!ih || !out || out->size < sizeof *out) return INPUTHOST_E_INVALID;
    uint32_t size = out->size;
    memset(out, 0, sizeof *out);
    out->size = size;
    if (player < 0 || (uint32_t)player >= ih->max_players) return INPUTHOST_E_NO_PLAYER;
    if (player > 0 && !ih->multi) return INPUTHOST_OK;
    ih__lock(&ih->st_mu);
    uint32_t pad = player_pad(ih, player);
    Dev *o = dev_find(ih, pad);
    out->connected = player == 0 || o;
    out->device_id = pad;
    for (int i = 0; i < IH_MAX_DEV; i++)
        if (drives(&ih->dev[i]) && ih->dev[i].info.id != ih->script_dev && (!ih->multi || ih->dev[i].info.id == pad)) out->device_count++;
    out->family = out->connected ? family_of(ih, player) : INPUTHOST_FAMILY_GENERIC;
    out->caps = o ? o->info.caps : 0;
    out->builtin = o && (o->info.flags & INPUTHOST_DEVF_BUILTIN);
    snprintf(out->name, sizeof out->name, "%s", o ? o->info.name : player == 0 ? "Keyboard" : "");
    ih__unlock(&ih->st_mu);
    return INPUTHOST_OK;
}

API InputhostErr inputhost_keys_state(InputhostInstance *ih, uint8_t bits[32]) {
    if (!ih || !bits) return INPUTHOST_E_INVALID;
    memset(bits, 0, 32);
    ih__lock(&ih->st_mu);
    for (int u = 0; u < INPUTHOST_KEY_COUNT; u++) if (ih->keys[u]) bits[u >> 3] |= (uint8_t)(1u << (u & 7));
    ih__unlock(&ih->st_mu);
    return INPUTHOST_OK;
}
API InputhostErr inputhost_text_next(InputhostInstance *ih, char *utf8, int cap) {
    if (!ih || !utf8 || cap < 1) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    InputhostErr r = INPUTHOST_E_NO_DEVICE;
    if (ih->textn) {
        snprintf(utf8, (size_t)cap, "%s", ih->textq[0]);
        memmove(ih->textq[0], ih->textq[1], sizeof ih->textq[0] * (size_t)(--ih->textn));
        r = INPUTHOST_OK;
    }
    ih__unlock(&ih->st_mu);
    return r;
}
API InputhostErr inputhost_light(InputhostInstance *ih, int player, uint8_t r, uint8_t g, uint8_t b) {
    (void)player, (void)r, (void)g, (void)b;
    unsupported(ih, 3, "light (M5)");
    return ih ? INPUTHOST_E_NOT_SUPPORTED : INPUTHOST_E_INVALID;
}
// policy multi: a pad to a player (the player's pad, if any, takes the pad's old player); single: not supported
API InputhostErr inputhost_assign(InputhostInstance *ih, int player, uint32_t device_id) {
    if (ih && !ih->multi) { unsupported(ih, 4, "assign (policy single)"); return INPUTHOST_E_NOT_SUPPORTED; }
    if (!ih) return INPUTHOST_E_INVALID;
    if (player < 0 || (uint32_t)player >= ih->max_players) return INPUTHOST_E_NO_PLAYER;
    ih__lock(&ih->dev_mu);
    ih__lock(&ih->st_mu);
    Dev *d = dev_find(ih, device_id);
    InputhostErr r = INPUTHOST_OK;
    if (!d || !drives(d) || d->info.dev_class != INPUTHOST_DEV_PAD || device_id == ih->script_dev) r = INPUTHOST_E_NO_DEVICE;
    else {
        int from = slot_of_dev(ih, device_id);
        uint32_t other = ih->slot_dev[player];
        if (from >= 0) swap_slots(ih, player, from, "port", "inputhost_assign");
        else {
            slot_set(ih, player, device_id, "port", "inputhost_assign");
            if (other) fill_slots(ih, "port");   // (the pad it replaced takes a free player, or waits)
        }
        if (player == 0) ih->p1_touched = 1;
        ih__recompute(ih);
    }
    ih__unlock(&ih->st_mu);
    if (r == INPUTHOST_OK) multi_post(ih);
    ih__unlock(&ih->dev_mu);
    ih__flush(ih);
    return r;
}
API InputhostErr inputhost_swap(InputhostInstance *ih, int a, int b) {
    if (ih && !ih->multi) { unsupported(ih, 5, "swap (policy single)"); return INPUTHOST_E_NOT_SUPPORTED; }
    if (!ih) return INPUTHOST_E_INVALID;
    if (a < 0 || b < 0 || (uint32_t)a >= ih->max_players || (uint32_t)b >= ih->max_players) return INPUTHOST_E_NO_PLAYER;
    ih__lock(&ih->dev_mu);
    ih__lock(&ih->st_mu);
    swap_slots(ih, a, b, "port", "inputhost_swap");
    ih__recompute(ih);
    ih__unlock(&ih->st_mu);
    multi_post(ih);
    ih__unlock(&ih->dev_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}
// The game asks for min..max players (the controller-support applet). Single: one player, at once, as the v0.2.1 front
// end answered. Multi: the players that have a pad (at least 1), clamped to min .. min(max, max_players).
API InputhostErr inputhost_players_request(InputhostInstance *ih, int min, int max, int *granted) {
    if (granted) *granted = 0;
    if (!ih || min < 0 || max < min) return INPUTHOST_E_INVALID;
    if (!ih->multi) {
        if (granted) *granted = max >= 1 ? 1 : 0;
        return INPUTHOST_OK;
    }
    ih__lock(&ih->st_mu);
    int n = 0;
    for (uint32_t p = 0; p < ih->max_players; p++) n += ih->slot_dev[p] != 0;
    int cap = max < (int)ih->max_players ? max : (int)ih->max_players;
    n = n < 1 ? 1 : n;
    n = n < min ? min : n;
    n = n > cap ? cap : n;
    if (n >= 2) ih->coop = 1;   // (the game set up local co-op: no swaps)
    ih__unlock(&ih->st_mu);
    if (granted) *granted = n;
    ih__log(ih, 2, "[inputhost] players request %d..%d: %d, policy multi\n", min, max, n);
    ih__flush(ih);
    return INPUTHOST_OK;
}
API void inputhost_viewport(InputhostInstance *ih, int x, int y, int w, int h, int ww, int wh) {
    if (!ih) return;
    ih__lock(&ih->st_mu);
    int v[6] = {x, y, w, h, ww, wh};
    memcpy(ih->viewport, v, sizeof v);
    ih__unlock(&ih->st_mu);
}

API int inputhost_event_next(InputhostInstance *ih, InputhostEvent *out) {
    if (!ih || !out || out->size < sizeof *out) return 0;
    ih__lock(&ih->st_mu);
    int got = ih->evn > 0;
    if (got) { *out = ih->evq[ih->evh]; ih->evh = (ih->evh + 1) % IH_EVQ, ih->evn--; }
    ih__unlock(&ih->st_mu);
    return got;
}

// ---------------------------------------------------------------- UI path and focus (5.1, rules 3 6 7)
API InputhostErr inputhost_ui_state(InputhostInstance *ih, InputhostPadState *out) {
    if (!ih || !out || out->size < sizeof *out) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    out->buttons = host_to_std(ih->raw_host) | ih->menu_keys;
    out->lx = ih->raw_ax[0], out->ly = ih->raw_ax[1], out->rx = ih->raw_ax[2], out->ry = ih->raw_ax[3];
    out->lt = ih->raw_ax[4], out->rt = ih->raw_ax[5];
    ih__unlock(&ih->st_mu);
    return INPUTHOST_OK;
}
API InputhostErr inputhost_ui_result(InputhostInstance *ih, const InputhostPadState *game, uint32_t flags) {
    if (!ih || !game || game->size < sizeof *game) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    int rose = (flags & INPUTHOST_UI_MASK_GAME) && !ih->ui_mask;
    ih->ui_have = 1, ih->ui_game = *game, ih->ui_keys_at_feed = ih->menu_keys;
    ih->ui_mask = (flags & INPUTHOST_UI_MASK_GAME) != 0, ih->ui_open = (flags & INPUTHOST_UI_OPEN) != 0;
    ih__recompute(ih);
    ih__unlock(&ih->st_mu);
    if (rose) rumble_zero(ih, 0, "menu opened");   // (rule 8: the menu opening stops the motors)
    ih__flush(ih);
    return INPUTHOST_OK;
}
API int inputhost_pad_masked(InputhostInstance *ih) {
    if (!ih) return 0;
    ih__lock(&ih->st_mu);
    int m = ih->ui_mask != 0;   // (the last inputhost_ui_result: the library menu, an ImGui menu or name entry, a port settings UI)
    ih__unlock(&ih->st_mu);
    return m;
}
API InputhostErr inputhost_focus_set(InputhostInstance *ih, uint32_t focus) {
    if (!ih || focus > INPUTHOST_FOCUS_NONE) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    uint32_t old = ih->focus;
    ih->focus = focus;
    if (focus == INPUTHOST_FOCUS_GAME && old != INPUTHOST_FOCUS_GAME) {   // (rule 7: held controls stay withheld)
        ih->latch_host = ih->raw_host;
        for (int u = 0; u < INPUTHOST_KEY_COUNT; u++) ih->latch_keys[u] = (uint8_t)key_held(ih, u);
        ih->latch_any = 1;
    }
    if (focus == INPUTHOST_FOCUS_NONE) memset(ih->keys, 0, sizeof ih->keys);   // (the window lost focus: no key-up will come)
    ih__recompute(ih);
    ih__unlock(&ih->st_mu);
    if (old == INPUTHOST_FOCUS_GAME && focus != INPUTHOST_FOCUS_GAME) rumble_zero(ih, 0, "focus left the game");
    else rumble_tick(ih);   // (a port may call this every loop turn: the timed stops do not depend on presented frames)
    ih__flush(ih);
    return INPUTHOST_OK;
}

// ---------------------------------------------------------------- bindings and capture
static int bind_set_action(InputhostInstance *ih, int p, int dev_class, int a, int host) {   // swaps within its group
    int16_t *t = dev_class == INPUTHOST_DEV_PAD ? ih->act_pad[p] : ih->act_key[p];
    int other = -1;
    for (int i = 0; i < ih->nact; i++)
        if (i != a && t[i] == host && host != (dev_class == INPUTHOST_DEV_PAD ? -1 : 0) && ih->act[i].group == ih->act[a].group)
            other = i, t[i] = t[a];
    t[a] = (int16_t)host;
    const char *hn = dev_class == INPUTHOST_DEV_PAD ? inputhost_pad_name(host) : inputhost_key_name(host);
    ih__log(ih, 2, "[inputhost] bind %s %s -> %s%s%s%s\n", dev_class == INPUTHOST_DEV_PAD ? "pad" : "key", ih->act[a].label,
            hn ? hn : "none", other >= 0 ? " (swapped with " : "", other >= 0 ? ih->act[other].label : "", other >= 0 ? ")" : "");
    return other >= 0 ? INPUTHOST_ACTION(other) : -1;
}
static int bind_set_locked(InputhostInstance *ih, int p, int dev_class, int c, int host) {
    if (ih__action_index(ih, c) >= 0) return bind_set_action(ih, p, dev_class, ih__action_index(ih, c), host);
    int16_t *t = dev_class == INPUTHOST_DEV_PAD ? ih->bind_pad[p] : ih->bind_key[p];
    int other = -1;
    for (uint32_t i = 0; i < ih->layout->count; i++)
        if ((int)i != c && t[i] == host && host != (dev_class == INPUTHOST_DEV_PAD ? -1 : 0) &&   // (none: no swap, review F6)
            (dev_class != INPUTHOST_DEV_PAD || ih->layout->controls[i].kind == INPUTHOST_CTL_BUTTON))
            other = (int)i, t[i] = t[c];
    t[c] = (int16_t)host;
    const char *hn = dev_class == INPUTHOST_DEV_PAD ? inputhost_pad_name(host) : inputhost_key_name(host);
    ih__log(ih, 2, "[inputhost] bind %s %s -> %s%s%s%s\n", dev_class == INPUTHOST_DEV_PAD ? "pad" : "key", ih->layout->controls[c].label,
            hn ? hn : "none", other >= 0 ? " (swapped with " : "", other >= 0 ? ih->layout->controls[other].label : "", other >= 0 ? ")" : "");
    return other;
}
static int bind_args(InputhostInstance *ih, int p, int dev_class, int c) {
    if (!ih || p < 0 || (uint32_t)p >= ih->max_players) return 0;
    if (ih__action_index(ih, c) >= 0) return dev_class == INPUTHOST_DEV_PAD || dev_class == INPUTHOST_DEV_KEYBOARD;
    const InputhostControl *ctl = ih__ctl(ih, c);
    if (dev_class == INPUTHOST_DEV_PAD) return ctl && ctl->kind == INPUTHOST_CTL_BUTTON;
    return dev_class == INPUTHOST_DEV_KEYBOARD && ctl;
}
API InputhostErr inputhost_bind_get(InputhostInstance *ih, int p, int dev_class, int c, int *host) {
    if (!host) return INPUTHOST_E_INVALID;
    *host = dev_class == INPUTHOST_DEV_PAD ? -1 : 0;
    if (!bind_args(ih, p, dev_class, c)) return ih && p >= 0 && (uint32_t)p < ih->max_players ? INPUTHOST_E_INVALID : INPUTHOST_E_NO_PLAYER;
    ih__lock(&ih->st_mu);
    int a = ih__action_index(ih, c);
    if (a >= 0) *host = dev_class == INPUTHOST_DEV_PAD ? ih->act_pad[p][a] : ih->act_key[p][a];
    else *host = dev_class == INPUTHOST_DEV_PAD ? ih->bind_pad[p][c] : ih->bind_key[p][c];
    ih__unlock(&ih->st_mu);
    return INPUTHOST_OK;
}
API InputhostErr inputhost_bind_set(InputhostInstance *ih, int p, int dev_class, int c, int host) {
    if (!bind_args(ih, p, dev_class, c)) return ih && p >= 0 && (uint32_t)p < ih->max_players ? INPUTHOST_E_INVALID : INPUTHOST_E_NO_PLAYER;
    if (dev_class == INPUTHOST_DEV_PAD ? (host < -1 || host >= INPUTHOST_PADH_COUNT) : (host < 0 || host >= INPUTHOST_KEY_COUNT))
        return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    bind_set_locked(ih, p, dev_class, c, host);
    ih__recompute(ih);
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}
API InputhostErr inputhost_bind_reset(InputhostInstance *ih, int p, int dev_class) {
    if (!ih || (dev_class != INPUTHOST_DEV_PAD && dev_class != INPUTHOST_DEV_KEYBOARD)) return INPUTHOST_E_INVALID;
    if (p < 0 || (uint32_t)p >= ih->max_players) return INPUTHOST_E_NO_PLAYER;
    ih__lock(&ih->st_mu);
    ih__bindings_reset(ih, p, dev_class);
    ih__actions_reset(ih, p, dev_class);
    ih__log(ih, 2, "[inputhost] %s bindings of player %d reset to the defaults\n", dev_class == INPUTHOST_DEV_PAD ? "pad" : "key", p + 1);
    ih->cap.state = INPUTHOST_CAPTURE_RESET, ih->cap.player = p, ih->cap.dev_class = dev_class, ih->cap.control = -1, ih->cap.other = -1;
    ih->cap.serial++;
    ih__recompute(ih);
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

static void cap_result(InputhostInstance *ih, uint32_t state, int other) {
    ih->cap.state = state, ih->cap.other = other, ih->cap.ms_left = 0, ih->cap.serial++;
    ih__event(ih, INPUTHOST_EV_CAPTURE_DONE, ih->cap.player, 0, (int)state, other);
}
// kind 0: a key down (usage), 1: a pad button down (host code), 2: a trigger past the threshold (26 / 27)
void ih__capture_take(InputhostInstance *ih, int kind, int code) {
    if (ih->cap.state != INPUTHOST_CAPTURE_WAITING) return;
    int dc = ih->cap.dev_class;
    if (kind == 0) {
        if (code == 41) { cap_result(ih, INPUTHOST_CAPTURE_CANCELLED, -1); return; }   // Escape cancels
        if (dc != INPUTHOST_DEV_KEYBOARD || code == 58 || code == 66 || code == 68) return;   // F1 F9 F11 stay the overlay's
    } else if (dc != INPUTHOST_DEV_PAD || (kind == 1 && (code == INPUTHOST_PADH_GUIDE || code >= 26))) return;
    int other = bind_set_locked(ih, ih->cap.player, dc, ih->cap.control, code);
    if (kind != 0) ih->latch_host |= 1u << code, ih->latch_any = 1;   // (the press that bound it is not a game press)
    cap_result(ih, other >= 0 ? INPUTHOST_CAPTURE_SWAPPED : INPUTHOST_CAPTURE_SET, other);
    ih->dirty_pending = 1;
    ih__recompute(ih);
}
static void cap_timeout(InputhostInstance *ih) {
    if (ih->cap.state != INPUTHOST_CAPTURE_WAITING) return;
    uint64_t now = ih__now(ih);
    if (now >= ih->cap_deadline) cap_result(ih, INPUTHOST_CAPTURE_TIMEOUT, -1);
    else ih->cap.ms_left = (int32_t)((ih->cap_deadline - now) / 1000000ull);
}
API InputhostErr inputhost_capture_begin(InputhostInstance *ih, int p, int dev_class, int c, int timeout_ms) {
    if (!bind_args(ih, p, dev_class, c)) return ih && p >= 0 && (uint32_t)p < ih->max_players ? INPUTHOST_E_INVALID : INPUTHOST_E_NO_PLAYER;
    ih__lock(&ih->st_mu);
    cap_timeout(ih);
    InputhostErr r = INPUTHOST_E_BUSY;
    if (ih->cap.state != INPUTHOST_CAPTURE_WAITING) {
        ih->cap.state = INPUTHOST_CAPTURE_WAITING, ih->cap.player = p, ih->cap.dev_class = dev_class, ih->cap.control = c;
        ih->cap.other = -1;
        ih->cap_deadline = ih__now(ih) + (uint64_t)(timeout_ms > 0 ? timeout_ms : 5000) * 1000000ull;
        ih->cap.ms_left = timeout_ms > 0 ? timeout_ms : 5000;
        ih__log(ih, 2, "[inputhost] capture %s %s for player %d\n", dev_class == INPUTHOST_DEV_PAD ? "pad" : "key",
                ih__action_index(ih, c) >= 0 ? ih->act[ih__action_index(ih, c)].id : ih->layout->controls[c].ini, p + 1);
        r = INPUTHOST_OK;
    }
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return r;
}
API InputhostErr inputhost_capture_cancel(InputhostInstance *ih) {
    if (!ih) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    if (ih->cap.state == INPUTHOST_CAPTURE_WAITING) cap_result(ih, INPUTHOST_CAPTURE_CANCELLED, -1);
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}
API InputhostErr inputhost_capture_status(InputhostInstance *ih, InputhostCapture *out) {
    if (!ih || !out || out->size < sizeof *out) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    cap_timeout(ih);
    uint32_t size = out->size;
    *out = ih->cap;
    out->size = size;
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}
API const char *inputhost_label(InputhostInstance *ih, int p, int c) {
    if (!ih || p < 0 || (uint32_t)p >= ih->max_players) return "(none)";
    ih__lock(&ih->st_mu);
    const char *s;
    int a = ih__action_index(ih, c);
    if (a >= 0) {   // (an action: the pad's word when a pad drives the player, else the key)
        s = player_pad(ih, p) ? inputhost_pad_label(ih->act_pad[p][a], family_of(ih, p)) : NULL;
        if (!s) { const char *k = inputhost_key_name(ih->act_key[p][a]); s = k ? k : "(none)"; }
        ih__unlock(&ih->st_mu);
        return s;
    }
    if (!ih__ctl(ih, c)) { ih__unlock(&ih->st_mu); return "(none)"; }
    if (player_pad(ih, p) || ih->layout->controls[c].kind != INPUTHOST_CTL_BUTTON) {
        s = ih->layout->controls[c].kind == INPUTHOST_CTL_BUTTON ? inputhost_pad_label(ih->bind_pad[p][c], family_of(ih, p)) : NULL;
        if (!s) { const char *k = inputhost_key_name(ih->bind_key[p][c]); s = k ? k : "(none)"; }
    } else {
        const char *k = inputhost_key_name(ih->bind_key[p][c]);
        s = k ? k : "(none)";
    }
    ih__unlock(&ih->st_mu);
    return s;
}

// ---------------------------------------------------------------- rumble router (rule 8, 9, amendment curve)
// Stops at device level (rule 8a; port commit a2e9f9d "stuck rumble"): some pads keep their last motor values until told
// otherwise, and layers under a back end drop a stop that equals what they last sent (equal values are deduped,
// failed writes ignored). So a stop is sent again as the pair (1, 1, 0) then (0, 0, 0), values such a layer cannot
// dedupe against (0, 0): 300 ms after the last nonzero value ended, when the port has sent nothing for 500 ms, when
// the menu opens or focus leaves the game, when a pad is added or removed, on stop-all and destroy.
#define RUMBLE_RESEND_NS 300000000ull
#define RUMBLE_SILENT_NS 500000000ull
static void dev_stop(InputhostInstance *ih, Dev *d, const char *why) {   // dev_mu held, st_mu not
    if (!d || d->removed) return;
    dev_stop_pair(ih, d, why);
}
static void dev_stop_pair(InputhostInstance *ih, Dev *d, const char *why) {   // dev_mu held, st_mu not; also a pad being removed
    if (!d || !d->used || !d->ops.rumble) return;
    if (ih->set[S_LOG_RUMBLE].i) ih__log(ih, 2, "[inputhost] rumble stop sent again at device level (%s): %s\n", why, d->info.name);
    d->ops.rumble(d->ctx, 1, 1, 0);
    d->ops.rumble(d->ctx, 0, 0, 0);
}
// Per player (policy single: player 0 alone, the owner's pad): the pad the player's motors were last sent to, else its pad.
static int rum_players(const InputhostInstance *ih) { return ih->multi ? (int)ih->max_players : 1; }
static Dev *rum_dev(InputhostInstance *ih, int p) {
    return dev_find(ih, ih->rum[p].rumble_dev ? ih->rum[p].rumble_dev : player_pad(ih, p));
}
static void rum_log_stop(InputhostInstance *ih, int p) {
    if (!ih->set[S_LOG_RUMBLE].i) return;
    if (p == 0) ih__log(ih, 2, "[inputhost] rumble stop\n");
    else ih__log(ih, 2, "[inputhost] rumble stop (player %d)\n", p + 1);
}
static void rumble_zero_locked(InputhostInstance *ih, uint32_t mask, int forget, const char *why) {   // dev_mu held
    Dev *dd[INPUTHOST_MAX_PLAYERS] = {0};
    int send[INPUTHOST_MAX_PLAYERS] = {0}, again[INPUTHOST_MAX_PLAYERS] = {0}, n = rum_players(ih);
    ih__lock(&ih->st_mu);
    for (int p = 0; p < n; p++) {
        if (!(mask >> p & 1)) continue;
        struct IhRumble *r = &ih->rum[p];
        send[p] = r->last_l || r->last_h, again[p] = r->rumble_dirty;
        dd[p] = rum_dev(ih, p);
        r->last_l = r->last_h = 0;
        r->rumble_dirty = 0, r->rumble_resend_ns = 0;
        if (forget) r->rlo[0] = r->rlo[1] = r->rhi[0] = r->rhi[1] = 0;
        if (send[p]) rum_log_stop(ih, p);
    }
    ih__unlock(&ih->st_mu);
    for (int p = 0; p < n; p++) {
        Dev *d = dd[p];
        if (send[p] && d && !d->removed && d->ops.rumble) d->ops.rumble(d->ctx, 0, 0, 0);
        if (again[p]) dev_stop(ih, d, why);
    }
}
static void rumble_zero(InputhostInstance *ih, int forget, const char *why) {
    ih__lock(&ih->dev_mu);
    rumble_zero_locked(ih, ~0u, forget, why);
    ih__unlock(&ih->dev_mu);
}
static void rumble_stop_everything(InputhostInstance *ih, const char *why) {   // every pad, dirty or not
    ih__lock(&ih->dev_mu);
    Dev *dd[INPUTHOST_MAX_PLAYERS] = {0};
    int send[INPUTHOST_MAX_PLAYERS] = {0}, n = rum_players(ih);
    ih__lock(&ih->st_mu);
    for (int p = 0; p < n; p++) {
        struct IhRumble *r = &ih->rum[p];
        send[p] = r->last_l || r->last_h;
        dd[p] = rum_dev(ih, p);
        r->last_l = r->last_h = 0;
        r->rumble_dirty = 0, r->rumble_resend_ns = 0;
        r->rlo[0] = r->rlo[1] = r->rhi[0] = r->rhi[1] = 0;
        if (send[p]) rum_log_stop(ih, p);
    }
    ih__unlock(&ih->st_mu);
    for (int p = 0; p < n; p++)
        if (send[p] && dd[p] && !dd[p]->removed && dd[p]->ops.rumble) dd[p]->ops.rumble(dd[p]->ctx, 0, 0, 0);
    for (int i = 0; i < IH_MAX_DEV; i++)
        if (ih->dev[i].used && ih->dev[i].info.dev_class == INPUTHOST_DEV_PAD) dev_stop(ih, &ih->dev[i], why);
    ih__unlock(&ih->dev_mu);
}
static const char *rum_due(const struct IhRumble *r, uint64_t now) {
    if (!r->rumble_dirty) return NULL;
    if (r->rumble_resend_ns && now >= r->rumble_resend_ns) return "300 ms after the rumble ended";
    if (r->rumble_call_ns && now - r->rumble_call_ns > RUMBLE_SILENT_NS) return "port silent for 500 ms";
    return NULL;
}
static void rumble_tick(InputhostInstance *ih) {
    int n = rum_players(ih), due = 0;
    ih__lock(&ih->st_mu);
    uint64_t now = ih__now(ih);
    for (int p = 0; p < n && !due; p++) due = rum_due(&ih->rum[p], now) != NULL;
    ih__unlock(&ih->st_mu);
    if (!due) return;
    ih__lock(&ih->dev_mu);
    ih__lock(&ih->st_mu);
    const char *why[INPUTHOST_MAX_PLAYERS] = {0};
    Dev *dd[INPUTHOST_MAX_PLAYERS] = {0};
    for (int p = 0; p < n; p++) {
        struct IhRumble *r = &ih->rum[p];
        if (!(why[p] = rum_due(r, now))) continue;
        dd[p] = rum_dev(ih, p);
        r->rumble_dirty = 0, r->rumble_resend_ns = 0, r->last_l = r->last_h = 0;
    }
    ih__unlock(&ih->st_mu);
    for (int p = 0; p < n; p++) if (why[p]) dev_stop(ih, dd[p], why[p]);
    ih__unlock(&ih->dev_mu);
}
// policy multi, after a slot change (dev_mu held, st_mu not): each pad's indicator shows its player (rule 19), and
// the motors of the players whose pad changed stop on the pad they ran on
static void multi_post(InputhostInstance *ih) {
    struct { Dev *d; int slot; } led[IH_MAX_DEV];
    int n = 0;
    ih__lock(&ih->st_mu);
    int leds = ih->set[S_PLAYER_LEDS].i;
    uint32_t stop = ih->stop_players;
    ih->stop_players = 0, ih->leds_due = 0;
    for (int i = 0; i < IH_MAX_DEV; i++) {
        Dev *d = &ih->dev[i];
        if (!d->used || d->removed || d->info.dev_class != INPUTHOST_DEV_PAD) continue;
        int s = slot_of_dev(ih, d->info.id);
        if (s < 0 || s == d->led_slot) continue;
        d->led_slot = s;
        if (leds && d->ops.player_index) led[n].d = d, led[n++].slot = s;
    }
    ih__unlock(&ih->st_mu);
    for (int i = 0; i < n; i++) led[i].d->ops.player_index(led[i].d->ctx, led[i].slot);
    if (stop) rumble_zero_locked(ih, stop, 1, "player changed");
}
API void inputhost_rumble_stop_all(InputhostInstance *ih) {
    if (!ih) return;
    ih__lock(&ih->st_mu);
    ih->rumble_off = 1;   // (rule 8b: the game's sends during the teardown after a quit stay zero)
    ih__unlock(&ih->st_mu);
    rumble_stop_everything(ih, "stop all");
    ih__flush(ih);
}
API InputhostErr inputhost_rumble(InputhostInstance *ih, int player, int act, const InputhostRumble *rq) {
    if (!ih || !rq || rq->size < sizeof *rq || act < 0 || act > 1) return INPUTHOST_E_INVALID;
    if (player < 0 || (uint32_t)player >= ih->max_players) return INPUTHOST_E_NO_PLAYER;
    if (player > 0 && !ih->multi) return INPUTHOST_OK;
    ih__lock(&ih->dev_mu);   // (the output lock: a close on the event thread waits for this call)
    ih__lock(&ih->st_mu);
    struct IhRumble *r = &ih->rum[player];
    r->rlo[act] = isfinite(rq->low) ? rq->low : 0, r->rhi[act] = isfinite(rq->high) ? rq->high : 0;
    float l = fmaxf(r->rlo[0], r->rlo[1]), h = fmaxf(r->rhi[0], r->rhi[1]);   // (the stronger side per band)
    int gated = ((ih->flags & INPUTHOST_CFG_UI_GATE) && ih->ui_mask) || ih->focus != INPUTHOST_FOCUS_GAME;
    if (!ih->set[S_VIBRATION].i || gated || ih->rumble_off) l = h = 0;   // (rule 8b: nothing after stop-all)
    l = ih__rumble_curve(ih, l), h = ih__rumble_curve(ih, h);
    uint16_t L = (uint16_t)(l * 65535.0f), H = (uint16_t)(h * 65535.0f);
    uint64_t now = ih__now(ih);
    r->rumble_call_ns = now;
    Dev *d = NULL;
    if (!(L == r->last_l && H == r->last_h && (!(L | H) || now - r->last_rumble_ns < 100000000ull))) {   // (again every 100 ms)
        r->last_l = L, r->last_h = H, r->last_rumble_ns = now;
        if (ih->set[S_LOG_RUMBLE].i) {
            if (player == 0) ih__log(ih, 2, "[inputhost] rumble %.2f %.2f\n", L / 65535.0, H / 65535.0);
            else ih__log(ih, 2, "[inputhost] rumble player %d %.2f %.2f\n", player + 1, L / 65535.0, H / 65535.0);
        }
        d = dev_find(ih, player_pad(ih, player));
        r->rumble_dev = d ? d->info.id : 0;
        if (d && (L | H)) r->rumble_dirty = 1, r->rumble_resend_ns = 0;
        else if (r->rumble_dirty) r->rumble_resend_ns = now + RUMBLE_RESEND_NS;
    }
    ih__unlock(&ih->st_mu);
    if (d && !d->removed && d->ops.rumble) d->ops.rumble(d->ctx, L, H, (L | H) ? 250 : 0);   // (a 250 ms life: rule 8)
    ih__unlock(&ih->dev_mu);
    ih__flush(ih);
    return INPUTHOST_OK;
}

// ---------------------------------------------------------------- time, inject
API uint32_t inputhost_frame(InputhostInstance *ih, uint64_t frame_no) {
    if (!ih) return 0;
    rumble_tick(ih);
    ih__lock(&ih->st_mu);
    ih->frame_count++, ih->frame_no = frame_no;
    if (ih->record) fprintf(ih->record, "%llu frame %llu\n", (unsigned long long)(ih__now(ih) / 1000000ull), (unsigned long long)frame_no);
    int ui = ih__scripts_frame(ih, frame_no);
    cap_timeout(ih);
    ih__stylus_step(ih);   // (the cursor moves by the stick read at the last recompute; the press follows in it)
    ih__recompute(ih);
    ih__unlock(&ih->st_mu);
    ih__flush(ih);
    return ui ? INPUTHOST_FRAME_UI_CHANGED : 0;
}
API InputhostErr inputhost_inject(InputhostInstance *ih, int player, uint32_t buttons, int frames) {
    if (!ih || frames < 0) return INPUTHOST_E_INVALID;
    if (player < 0 || (uint32_t)player >= ih->max_players) return INPUTHOST_E_NO_PLAYER;
    if (player > 0) return INPUTHOST_OK;
    ih__lock(&ih->st_mu);
    ih->inject_btn = buttons, ih->inject_until = ih->frame_count + (uint64_t)frames;
    ih__recompute(ih);
    ih__unlock(&ih->st_mu);
    return INPUTHOST_OK;
}
