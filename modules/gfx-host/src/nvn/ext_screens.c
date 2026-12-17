// gfx-host: an outside renderer's screens, the parts with no GPU (ext_screens.h, CONTRACTS §1.40 Screens, HOST_ABI 45; actions r99).
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include "ext_screens.h"
#include "host.h"
#include "toast.h"
#include "gfxhost_menu.h"
#include "gfxhost_vk_external.h"

#define PEEK_NS 400000000ull   // R3 held this long: a peek, not a tap

static _Atomic int scr_on;
#define ALL_LAYOUTS ((1u << SCREEN_LAYOUT_N) - 1u)
static uint32_t scr_mask = ALL_LAYOUTS, scr_flags;
static int32_t scr_dflt = -1;
static float scr_sub_scale, scr_opacity;
static _Atomic int scr_peek;              // R3 held: the sub screens shown while MAIN_ONLY / SINGLE_HUD is the row
static _Atomic int scr_act_peek;          // the port's peek action held (gfxhost_vk_external_screen_actions)
static _Atomic int scr_menu_open;         // (gfxhost_menu_pad's last call) the menu is up: no action runs
static _Atomic int32_t scr_last_two = -1; // the last layout that showed the sub screens (the toggle's way back)
static pthread_mutex_t scr_mu = PTHREAD_MUTEX_INITIALIZER;   // toggle / cycle: the menu's thread and the port's

static const char *const scr_names[SCREEN_LAYOUT_N] = {"Auto", "Stacked", "Side by side", "Main only",
                                                       "Main large", "Sub over main", "Sub only", "One screen"};
// a layout that shows the sub screens whole (the toggle's way back, the peek's)
static bool two_screen(int32_t l) { return l >= 0 && l < SCREEN_LAYOUT_N && l != SCREEN_MAIN_ONLY && l != SCREEN_SINGLE_HUD; }

// ---- (HOST_ABI 47) the HUD widget table and (HOST_ABI 51) its sets: hud_mu guards both (any thread writes, the
// render thread reads once a present)
static pthread_mutex_t hud_mu = PTHREAD_MUTEX_INITIALIZER;
static ExtHud hud_tab[SCREEN_HUD_MAX];
static uint32_t hud_n;
static bool hud_shown[SCREEN_HUD_MAX];
static uint64_t hud_gen;
#define HUD_SETS_MAX 32u   // (GFXHOST_HUD_SETS)
static ExtHudSet hs_tab[HUD_SETS_MAX];
static uint32_t hs_n, hs_flags;
static float hs_safe;
static int32_t hs_cur = -1, hs_want = -2;   // the set in effect (-1 none); the one waiting for its hold (-2 none)
static uint32_t hs_frames;                  // frames drawn since hs_cur took effect
static _Atomic int scr_land = 1;            // the last area was landscape (after rotation): AUTO's meaning for the toggle
static _Atomic int scr_set_noted;           // the notice of a set's layout posted (once a run)

// (HOST_ABI 51) AUTO resolves to SINGLE_HUD: the port's default is the HUD (1: landscape areas, 2: any)
static uint32_t auto_hud(void) {
    if (scr_dflt != SCREEN_SINGLE_HUD) return 0;
    pthread_mutex_lock(&hud_mu);
    uint32_t r = hs_flags & EXT_HUD_TALL ? 2u : 1u;
    pthread_mutex_unlock(&hud_mu);
    return r;
}
// the row's layout shows the sub screens whole now (AUTO resolving to the HUD does not)
static bool shows_two(int32_t l) {
    if (!two_screen(l)) return false;
    uint32_t ah = l == SCREEN_AUTO ? auto_hud() : 0;
    return !(ah > 1 || (ah && atomic_load_explicit(&scr_land, memory_order_relaxed)));
}
static void scr_toast(const char *text, const char *arg);
// (hud_mu held) set k (-1: none) in effect: every widget's shown state from its mask (none: the table's flags)
static void hud_apply_locked(int32_t k) {
    hs_cur = k, hs_frames = 0;
    for (uint32_t i = 0; i < hud_n; i++)
        hud_shown[i] = k >= 0 ? (hs_tab[k].mask >> i & 1u) != 0 : !(hud_tab[i].flags & EXT_HUD_HIDDEN);
    LOG("[ext] HUD set: %s\n", k >= 0 ? hs_tab[k].name : "(none)");
}

void gfxhost__ext_screens_offer(uint32_t mask, int32_t dflt, uint32_t flags, float sub_scale, float opacity) {
    scr_mask = (mask ? mask : ALL_LAYOUTS) | 1u << SCREEN_AUTO | 1u << SCREEN_MAIN_ONLY;
    scr_dflt = dflt, scr_flags = flags, scr_sub_scale = sub_scale, scr_opacity = opacity;
    if (two_screen(dflt)) scr_last_two = dflt;
    gfxhost__sv_screens_offer(dflt);
    if (!atomic_exchange(&scr_on, 1))
        LOG("[ext] screens offered: layouts %#x, default %d%s\n", scr_mask, dflt, flags & GFXHOST_SCREEN_HOTKEYS_OFF ? ", no hotkeys" : "");
}
bool gfxhost__ext_screens_on(void) { return atomic_load_explicit(&scr_on, memory_order_relaxed) != 0; }

void gfxhost__ext_screens_area(float w, float h, uint32_t n, ScreenArea *a) {
    int32_t v[3], hv[2];
    gfxhost__sv_screens(v);
    gfxhost__sv_screens_hud(hv);
    uint32_t l = v[0] >= 0 && v[0] < SCREEN_LAYOUT_N ? (uint32_t)v[0] : SCREEN_AUTO, swap = v[1] != 0, rot = (uint32_t)v[2] & 3u;
    bool land = (rot & 1 ? h : w) >= (rot & 1 ? w : h);
    atomic_store_explicit(&scr_land, land, memory_order_relaxed);
    uint32_t ah = auto_hud();
    bool one = l == SCREEN_SINGLE_HUD || (l == SCREEN_AUTO && (ah > 1 || (ah && land)));   // (the player's row: one screen)
    pthread_mutex_lock(&hud_mu);
    uint32_t sl = hs_cur >= 0 ? hs_tab[hs_cur].layout : EXT_HUD_KEEP;
    float safe = hs_safe;
    pthread_mutex_unlock(&hud_mu);
    if (one && hv[1] && sl != EXT_HUD_KEEP && (sl & 0xFFu) != SCREEN_SINGLE_HUD && n >= 2) {
        // (HOST_ABI 51) the set in effect asks for both screens (Both screens when needed on): its layout and swap
        l = sl & 0xFFu, swap = (sl & 0x100u) != 0, ah = 0;
        if (!atomic_exchange(&scr_set_noted, 1)) {
            LOG("[ext] HUD set layout: %s (Both screens when needed)\n", scr_names[l]);
            scr_toast("The game shows both screens here: {0}", scr_names[l]);
        }
    } else if ((l == SCREEN_MAIN_ONLY || one) &&
               (atomic_load_explicit(&scr_peek, memory_order_relaxed) || atomic_load_explicit(&scr_act_peek, memory_order_relaxed))) {
        int32_t t = scr_last_two;
        l = two_screen(t) ? (uint32_t)t : SCREEN_AUTO, ah = 0;   // (a peek: AUTO as two screens)
    }
    *a = (ScreenArea){.x = 0, .y = 0, .w = w, .h = h, .layout = l, .swap = swap, .rot = rot, .sub_scale = scr_sub_scale,
                      .opacity = scr_opacity, .auto_hud = ah, .hud_safe = safe, .hud_scale = (float)hv[0] / 100.0f};
}

// ---- the rects drawn last (render thread writes once a present; map_point / screen_rects read; a mutex, rarely contended)
typedef struct {
    uint32_t nw;                       // (HOST_ABI 47) the HUD widgets drawn: rects, crops, source screens
    ScreenRect wr[SCREEN_HUD_MAX];
    float crop[4 * SCREEN_HUD_MAX];
    uint32_t src[SCREEN_HUD_MAX];
    uint32_t slot[SCREEN_HUD_MAX];     // (HOST_ABI 51) each one's table index, its GFXHOST_HUD_* flags
    uint32_t pub[SCREEN_HUD_MAX];
    uint32_t ntab;                     // (HOST_ABI 51) the table's widgets then, and each one's GFXHOST_HUD_* flags
    uint32_t tpub[SCREEN_HUD_MAX];
} HudSnap;
typedef struct { uint32_t n, touch, layout, swap, rot; ScreenRect r[SCREEN_LAYOUT_MAX]; ScreenIn in[SCREEN_LAYOUT_MAX]; HudSnap h; } Snap;
static pthread_mutex_t snap_mu = PTHREAD_MUTEX_INITIALIZER;
static Snap snap_now, snap_touch;   // (the frame drawn last; the last frame that drew the touch screen)
static HudSnap hud_next;            // (the widgets of the present being placed: taken with its screens)

void gfxhost__ext_hud_publish(const ScreenRect *r, const float *crop, const ExtHud *w, const uint32_t *slot, uint32_t n) {
    if (n > SCREEN_HUD_MAX) n = SCREEN_HUD_MAX;
    pthread_mutex_lock(&snap_mu);
    hud_next.nw = n;
    if (n) memcpy(hud_next.wr, r, n * sizeof *r), memcpy(hud_next.crop, crop, 4 * n * sizeof *crop), memcpy(hud_next.slot, slot, n * sizeof *slot);
    for (uint32_t i = 0; i < n; i++) hud_next.src[i] = w[i].in.screen, hud_next.pub[i] = w[i].pub;
    pthread_mutex_unlock(&snap_mu);
}

void gfxhost__ext_screens_publish(const ScreenRect *r, const ScreenIn *in, uint32_t n, uint32_t touch, uint32_t layout, uint32_t swap,
                                  uint32_t rot) {
    if (n > SCREEN_LAYOUT_MAX) n = SCREEN_LAYOUT_MAX;
    uint32_t ntab, tpub[SCREEN_HUD_MAX];
    pthread_mutex_lock(&hud_mu);   // (HOST_ABI 51) the table's flags for hud_rects; a set's hold counts drawn frames
    ntab = hud_n;
    for (uint32_t i = 0; i < ntab; i++) tpub[i] = hud_tab[i].pub;
    hs_frames++;
    if (hs_want != -2 && (hs_cur < 0 || hs_frames >= hs_tab[hs_cur].hold)) {   // (a set waited for the one in effect's hold)
        int32_t k = hs_want;
        hs_want = -2;
        hud_apply_locked(k);
    }
    pthread_mutex_unlock(&hud_mu);
    pthread_mutex_lock(&snap_mu);
    hud_next.ntab = ntab;
    memcpy(hud_next.tpub, tpub, ntab * sizeof *tpub);
    snap_now.n = n, snap_now.touch = touch, snap_now.layout = layout, snap_now.swap = swap, snap_now.rot = rot;
    memcpy(snap_now.r, r, n * sizeof *r), memcpy(snap_now.in, in, n * sizeof *in);
    snap_now.h = hud_next, hud_next.nw = 0;
    if (touch < n && r[touch].visible) snap_touch = snap_now;
    pthread_mutex_unlock(&snap_mu);
}

uint32_t gfxhost__ext_screens_map(float wx, float wy, uint32_t *screen, uint32_t *inside, uint32_t *hidden, float *x, float *y) {
    pthread_mutex_lock(&snap_mu);
    Snap s = snap_now, t = snap_touch;
    pthread_mutex_unlock(&snap_mu);
    if (!s.n) return GFXHOST_E_BUSY;
    float sx = 0, sy = 0;
    *hidden = 0;
    // (HOST_ABI 47) a HUD widget there (drawn over every screen): its source screen's pixel (HOST_ABI 51: not NO_TOUCH ones)
    for (uint32_t i = 0; i < s.h.nw; i++) if (s.h.pub[i] & GFXHOST_HUD_NO_TOUCH) s.h.wr[i].visible = 0;
    uint32_t wi = screen_hud_map(s.h.wr, s.h.crop, s.h.nw, wx, wy, &sx, &sy);
    if (wi != UINT32_MAX && s.h.src[wi] < s.n) {
        *screen = s.h.src[wi], *inside = 1, *x = sx, *y = sy;
        return GFXHOST_OK;
    }
    uint32_t in = 0, hit = screen_map(s.r, s.in, s.n, wx, wy, s.touch, &sx, &sy, &in);
    // (the touch screen not drawn now: every point through the last frame that drew it, so the game still gets touch)
    if (s.touch < s.n && !s.r[s.touch].visible && t.n) {
        uint32_t tin = 0;
        float tx, ty;
        uint32_t th = screen_map(t.r, t.in, t.n, wx, wy, t.touch, &tx, &ty, &tin);
        if (th == t.touch) hit = th, in = tin, sx = tx, sy = ty, *hidden = 1;
    }
    if (hit == UINT32_MAX) return GFXHOST_E_BUSY;
    *screen = hit, *inside = in, *x = sx, *y = sy;
    return GFXHOST_OK;
}

// (HOST_ABI 51) gfxhost_vk_external_hud_rects: one entry per table widget (NO_TOUCH left out), or the drawn fallback
uint32_t gfxhost__ext_hud_rects(GfxhostHudRect *out, uint32_t cap, uint32_t *n) {
    pthread_mutex_lock(&snap_mu);
    HudSnap h = snap_now.n ? snap_now.h : (HudSnap){0};
    pthread_mutex_unlock(&snap_mu);
    uint32_t k = 0;
    uint32_t ne = h.ntab ? h.ntab : h.nw ? 1u : 0u;   // (no table: the fallback, drawn or not at all)
    for (uint32_t t = 0; t < ne; t++) {
        uint32_t pub = h.ntab ? h.tpub[t] : 0;
        if (pub & GFXHOST_HUD_NO_TOUCH) continue;
        if (k < cap) {
            GfxhostHudRect e = {.index = t, .flags = pub};
            for (uint32_t i = 0; i < h.nw; i++) {
                if (h.slot[i] != t || !h.wr[i].visible) continue;
                const float *c = &h.crop[4 * i];
                e.x = h.wr[i].x, e.y = h.wr[i].y, e.w = h.wr[i].w, e.h = h.wr[i].h, e.rot = h.wr[i].rot, e.screen = h.src[i];
                e.sx = c[0], e.sy = c[1], e.sw = c[2], e.sh = c[3], e.shown = 1;
            }
            out[k] = e;
        }
        k++;
    }
    *n = k;
    return cap < k ? GFXHOST_E_LIMIT : GFXHOST_OK;
}

uint32_t gfxhost__ext_screens_rects(float *xywh, uint32_t *rot, uint32_t *visible, uint32_t cap, uint32_t *n) {
    pthread_mutex_lock(&snap_mu);
    Snap s = snap_now;
    pthread_mutex_unlock(&snap_mu);
    *n = s.n;
    for (uint32_t i = 0; i < s.n && i < cap; i++)
        xywh[4 * i] = s.r[i].x, xywh[4 * i + 1] = s.r[i].y, xywh[4 * i + 2] = s.r[i].w, xywh[4 * i + 3] = s.r[i].h,
        rot[i] = s.r[i].rot, visible[i] = s.r[i].visible;
    return cap < s.n ? GFXHOST_E_LIMIT : GFXHOST_OK;
}

uint32_t gfxhost__ext_screens_cur(void) {
    pthread_mutex_lock(&snap_mu);
    Snap s = snap_now;
    pthread_mutex_unlock(&snap_mu);
    if (!s.n) {   // (no frame yet: the rows)
        ScreenArea a;
        gfxhost__ext_screens_area(16, 9, 2, &a);
        s.layout = a.layout, s.swap = a.swap, s.rot = a.rot;
    }
    return s.layout | (s.swap ? GFXHOST_SCREEN_LAYOUT_SWAP : 0u) | s.rot << GFXHOST_SCREEN_LAYOUT_ROT_SHIFT;
}

// ---- the hotkeys
static void scr_toast(const char *text, const char *arg) {
    HostNotice n = {.size = sizeof n, .severity = HOSTNOTICE_INFO, .duration_ms = 1500, .interval_ms = 1, .key = "video.screen_layout",
                    .text = text, .arg = arg};
    gfxhost__toast_post_at(&n, gfxhost__now_ns());
}
static void scr_set(int32_t l, const char *text) {
    int32_t r = gfxhost__sv_screens_set(l);
    if (r < 0) {   // (NXGLUE_SCREEN_LAYOUT set: locked)
        LOG("[ext] screen layout hotkey: the row is locked (%d)\n", r);
        scr_toast("Screen layout is set by NXGLUE_SCREEN_LAYOUT", NULL);
        return;
    }
    LOG("[ext] screen layout hotkey: %s\n", scr_names[l]);
    scr_toast(text, scr_names[l]);
}
static void scr_toggle(void) {
    int32_t v[3];
    pthread_mutex_lock(&scr_mu);
    gfxhost__sv_screens(v);
    if (shows_two(v[0])) {
        scr_last_two = v[0];
        // (HOST_ABI 47) with a widget table (HOST_ABI 51: or the HUD as the port's default) and the HUD layout offered:
        // the HUD, else the main screen alone
        if ((scr_mask >> SCREEN_SINGLE_HUD & 1u) && (gfxhost__ext_hud_table() || scr_dflt == SCREEN_SINGLE_HUD))
            scr_set(SCREEN_SINGLE_HUD, "Second screen: {0}");
        else scr_set(SCREEN_MAIN_ONLY, "Second screen hidden");
    } else {
        int32_t t = scr_last_two;
        // (HOST_ABI 51: AUTO that would resolve to the HUD again: the landed AUTO's two-screen pick)
        if (!shows_two(t)) t = shows_two(SCREEN_AUTO) ? SCREEN_AUTO : atomic_load(&scr_land) ? SCREEN_MAIN_LARGE : SCREEN_STACKED;
        scr_set(t, "Second screen: {0}");
    }
    pthread_mutex_unlock(&scr_mu);
}
static void scr_cycle(void) {
    int32_t v[3];
    pthread_mutex_lock(&scr_mu);
    gfxhost__sv_screens(v);
    for (int32_t k = 1; k <= SCREEN_LAYOUT_N; k++) {
        int32_t l = (v[0] + k) % SCREEN_LAYOUT_N;
        if (scr_mask >> l & 1u) {
            if (two_screen(l)) scr_last_two = l;
            scr_set(l, "Screen layout: {0}");
            break;
        }
    }
    pthread_mutex_unlock(&scr_mu);
}

static void scr_swap(void) {
    int32_t now = 0;
    pthread_mutex_lock(&scr_mu);
    int32_t r = gfxhost__sv_screens_swap_flip(&now);
    pthread_mutex_unlock(&scr_mu);
    if (r < 0) {   // (NXGLUE_SCREEN_SWAP set: locked)
        LOG("[ext] screen swap action: the row is locked (%d)\n", r);
        scr_toast("Screen swap is set by NXGLUE_SCREEN_SWAP", NULL);
        return;
    }
    LOG("[ext] screen swap action: %s\n", now ? "on" : "off");
    scr_toast(now ? "Screens swapped" : "Screens swap off", NULL);
}

static struct { bool armed, r3, l3, r3_other, l3_other, peek; uint64_t r3_t; } K;
uint32_t gfxhost__ext_screens_keys(uint32_t b, uint64_t t, bool menu_open) {
    atomic_store_explicit(&scr_menu_open, menu_open, memory_order_relaxed);
    if (!gfxhost__ext_screens_on() || (scr_flags & GFXHOST_SCREEN_HOTKEYS_OFF)) return 0;
    const uint32_t L3 = GFXHOST_PAD_LSTICK, R3 = GFXHOST_PAD_RSTICK;
    bool r3 = b & R3, l3 = b & L3;
    if (menu_open || !K.armed) {   // (the menu, or buttons still down from it: nothing until both are up)
        if (K.peek) atomic_store(&scr_peek, 0);
        memset(&K, 0, sizeof K);
        K.armed = !menu_open && !r3 && !l3;
        return L3 | R3;
    }
    if (r3 && l3) K.r3_other = K.l3_other = true;   // (the menu chord, not ours)
    if (r3 && !K.r3) K.r3 = true, K.r3_t = t, K.r3_other = l3;
    if (l3 && !K.l3) K.l3 = true, K.l3_other = r3;
    if (K.r3 && r3 && !K.r3_other && !K.peek && t - K.r3_t >= PEEK_NS) {
        K.peek = true;
        atomic_store(&scr_peek, 1);
        LOG("[ext] screen peek\n");
    }
    if (K.r3 && !r3) {
        if (K.peek) atomic_store(&scr_peek, 0);
        else if (!K.r3_other) scr_toggle();
        K.r3 = K.peek = K.r3_other = false;
    }
    if (K.l3 && !l3) {
        if (!K.l3_other) scr_cycle();
        K.l3 = K.l3_other = false;
    }
    return L3 | R3;
}

// ---- the port's screen actions (gfxhost_vk_external_screen_actions): the hotkeys' work, any thread
void gfxhost__ext_screens_actions(uint32_t pressed, uint32_t held) {
    if (!gfxhost__ext_screens_on()) return;
    if (atomic_load_explicit(&scr_menu_open, memory_order_relaxed)) pressed = held = 0;   // (the menu: nothing; a peek ends)
    int pk = (held & GFXHOST_SCREEN_ACT_PEEK) != 0;
    if (atomic_exchange(&scr_act_peek, pk) != pk) LOG("[ext] screen peek (action) %s\n", pk ? "on" : "off");
    if (pressed & GFXHOST_SCREEN_ACT_TOGGLE) scr_toggle();
    if (pressed & GFXHOST_SCREEN_ACT_CYCLE) scr_cycle();
    if (pressed & GFXHOST_SCREEN_ACT_SWAP) scr_swap();
}

void gfxhost__ext_screens_test_reset(void) {
    atomic_store(&scr_on, 0), atomic_store(&scr_peek, 0), scr_last_two = -1;
    atomic_store(&scr_act_peek, 0), atomic_store(&scr_menu_open, 0);
    scr_mask = ALL_LAYOUTS, scr_flags = 0, scr_dflt = -1, scr_sub_scale = scr_opacity = 0;
    memset(&K, 0, sizeof K);
    pthread_mutex_lock(&snap_mu);
    memset(&snap_now, 0, sizeof snap_now), memset(&snap_touch, 0, sizeof snap_touch), hud_next.nw = 0;
    pthread_mutex_unlock(&snap_mu);
    gfxhost__ext_hud_set(NULL, 0);
    atomic_store(&scr_land, 1), atomic_store(&scr_set_noted, 0);
}

// ---- (HOST_ABI 47) HUD widgets: the port's table (replaced whole; shown flags flip on their own) and the fallback
void gfxhost__ext_hud_set(const ExtHud *w, uint32_t n) {
    if (n > SCREEN_HUD_MAX) n = SCREEN_HUD_MAX;
    pthread_mutex_lock(&hud_mu);
    hud_n = w ? n : 0;
    for (uint32_t i = 0; i < hud_n; i++) hud_tab[i] = w[i], hud_shown[i] = !(w[i].flags & EXT_HUD_HIDDEN);
    hud_gen++;
    bool had = hs_n > 0;
    hs_n = 0, hs_cur = -1, hs_want = -2, hs_frames = 0, hs_flags = 0, hs_safe = 0;   // (HOST_ABI 51: the sets go with the table)
    pthread_mutex_unlock(&hud_mu);
    if (hud_n) LOG("[ext] HUD widgets: %u%s\n", hud_n, had ? " (the sets dropped)" : "");
}
bool gfxhost__ext_hud_table(void) {
    pthread_mutex_lock(&hud_mu);
    bool r = hud_n > 0;
    pthread_mutex_unlock(&hud_mu);
    return r;
}
uint32_t gfxhost__ext_hud_count(void) {
    pthread_mutex_lock(&hud_mu);
    uint32_t r = hud_n;
    pthread_mutex_unlock(&hud_mu);
    return r;
}

// ---- (HOST_ABI 51) the sets
void gfxhost__ext_hud_sets(const ExtHudSet *s, uint32_t n, float safe, uint32_t flags) {
    if (n > HUD_SETS_MAX) n = HUD_SETS_MAX;
    pthread_mutex_lock(&hud_mu);
    hs_n = s ? n : 0;
    for (uint32_t i = 0; i < hs_n; i++) hs_tab[i] = s[i];
    hs_safe = safe, hs_flags = flags, hs_want = -2;
    hud_apply_locked(-1);
    pthread_mutex_unlock(&hud_mu);
    LOG("[ext] HUD sets: %u, safe %.3f%s\n", hs_n, (double)safe, flags & EXT_HUD_TALL ? ", the HUD in upright windows too" : "");
}
uint32_t gfxhost__ext_hud_pick(const char *name) {
    uint32_t r = GFXHOST_OK;
    pthread_mutex_lock(&hud_mu);
    int32_t k = -1;
    if (name) {
        k = -2;
        for (uint32_t i = 0; i < hs_n; i++) if (!strncmp(hs_tab[i].name, name, sizeof hs_tab[i].name)) k = (int32_t)i;
    }
    if (k == -2) r = GFXHOST_E_INVALID;
    else if (k == hs_cur) hs_want = -2;   // (the set in effect: nothing changes; a waiting one is dropped)
    else if (hs_cur >= 0 && hs_frames < hs_tab[hs_cur].hold) hs_want = k;   // (waits for the hold: the last asked)
    else hs_want = -2, hud_apply_locked(k);
    pthread_mutex_unlock(&hud_mu);
    return r;
}
uint32_t gfxhost__ext_hud_visible(const char *name, bool on) {
    uint32_t r = GFXHOST_E_INVALID;
    pthread_mutex_lock(&hud_mu);
    for (uint32_t i = 0; i < hud_n; i++)
        if (!strncmp(hud_tab[i].name, name, sizeof hud_tab[i].name)) hud_shown[i] = on, r = GFXHOST_OK;
    pthread_mutex_unlock(&hud_mu);
    return r;
}
uint32_t gfxhost__ext_hud_get(ExtHud *out, uint32_t *slot, const ScreenIn *in, uint32_t n, uint32_t touch, uint64_t *gen) {
    uint32_t k = 0;
    pthread_mutex_lock(&hud_mu);
    *gen = hud_gen;
    for (uint32_t i = 0; i < hud_n; i++) if (hud_shown[i]) out[k] = hud_tab[i], slot[k++] = i;
    bool table = hud_n > 0;
    pthread_mutex_unlock(&hud_mu);
    if (table) return k;
    // no table: the touch screen (else the first sub) whole, small in the main screen's bottom-right corner, as the
    // overlay layout's small screen (its scale and opacity)
    uint32_t s = touch < n && !in[touch].main ? touch : UINT32_MAX;
    for (uint32_t i = 0; s == UINT32_MAX && i < n; i++) if (!in[i].main) s = i;
    if (s == UINT32_MAX) return 0;
    out[0] = (ExtHud){.in = {.screen = s, .sw = (float)in[s].w, .sh = (float)in[s].h, .anchor = 8,
                             .scale = scr_sub_scale > 0 ? scr_sub_scale : 0.35f},
                      .opacity = scr_opacity > 0 ? scr_opacity : 0.6f};
    slot[0] = 0;
    return 1;
}
