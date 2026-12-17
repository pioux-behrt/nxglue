// ombres: Echoes of Wisdom 1.1.0's game-unique options (hand-written addresses of main 9f221e1afa65ba54; the patch
// sites are tools/game_patches.tsv, word-checked by the generator):
//  - Frame mode (runtime/values.tsv row frame_mode, a hook row): the game's frame controller switches its 30 / 60 mode by its own frame timer
//    (a frame slower than 1/60 s in the 60 mode -> 30). Its three loads of that limit (patch rows) return the port's
//    limit: 1.0 s (the 60 mode), 0 (the 30 mode) or the game's own 1/60 s (game). Auto follows the shown frame rate:
//    under 42 fps for a whole second the 30 mode, over 48 fps the 60 mode. (ReTri FPS_LIMIT_* sites, MIT, re-implemented)
//  - Depth of field (runtime/values.tsv row dof, a hook row): Off puts the whole screen in focus through the game's own tilt-shift object (its
//    in-focus band +0x20 set to 100 each frame; the pass still runs, since it also warps the scene). The renderer
//    set-up hands the object over (patch row at main+0x27d42f8). (ReTri TILT_SITE, MIT, re-implemented)
//  - Aspect (the library Aspect row; [nvn] ASPECT_FILL = both): no port code. The camera projection's 16:9 aspect and the
//    6 "layout at a spot on screen" stores are tools/game_patches.tsv rows calling the library (core/port nxglue_wide.h:
//    nxglue_wide_camera, nxglue_wide_spot).
// SPDX-License-Identifier: MIT
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "hooks.h"      // (ct_env: the OMBRES_<knob> dev knobs)
#include "nxglue_rt.h"
#include "nxglue_rt_hooks.h"
#include "nxglue_cheats.h"
#include "gfxhost_next.h"
#include "ombres.h"

#define API __attribute__((visibility("default")))   // (the game code library calls these: patch rows)

// pointer paths are game data: a read below the guest modules is refused, the rest cannot fault (nxrt_guest_peek)
static int peek(uint64_t a, void *out, size_t n) { return a >= MAIN_BASE && nxrt_guest_peek(a, out, n) ? 0 : -1; }

// ---- the option rows (runtime/values.tsv hook rows; the library keeps them in [game] and the menu)
static _Atomic int32_t h_frame_mode = -1, h_dof = -1;
static int row(_Atomic int32_t *h, const char *id) {
    int32_t v = atomic_load_explicit(h, memory_order_relaxed);
    if (v < 0) atomic_store_explicit(h, v = nxrt_cheat_handle(id), memory_order_relaxed);
    return nxrt_cheat_get(v);
}
static int frame_mode(void) { int v = row(&h_frame_mode, "frame_mode"); return v < FM_AUTO || v > FM_GAME ? FM_AUTO : v; }
static int dof(void) { return row(&h_dof, "dof") == OM_DOF_OFF ? OM_DOF_OFF : OM_DOF_GAME; }

// ---- Frame mode
#define FM_LIMIT_60 0x3f800000u   // 1.0 s: no frame is slow
#define FM_LIMIT_30 0u            // 0 s: every frame is slow
static _Atomic int fm_auto30;
static _Atomic uint64_t fm_ctl;
static _Atomic uint32_t fm_hits[3];
API uint32_t om_fm_limit(int site, uint64_t ctl, uint32_t w) {
    atomic_store_explicit(&fm_ctl, ctl, memory_order_relaxed);
    atomic_fetch_add_explicit(&fm_hits[site == 30 ? 0 : site == 60 ? 1 : 2], 1, memory_order_relaxed);
    int s = frame_mode();
    if (s == FM_AUTO) s = atomic_load_explicit(&fm_auto30, memory_order_relaxed) ? FM_30 : FM_60;
    if (s == FM_60) return FM_LIMIT_60;
    if (s == FM_30) return FM_LIMIT_30;
    return (w & 0xffffu) | 0x3c880000u;   // (the game's own: movk wD, #0x3c88, lsl #16)
}
static void fm_frame(uint64_t now_ns) {
    static uint64_t win_t0, win_n, log_t0, log_n, t_start;
    static int log_on = -1, last_logged = -1, mode_logged = -1;
    static float gt0;
    if (log_on < 0) { const char *e = ct_env("FRAMEMODE_LOG"); log_on = e && atoi(e) > 0; }   // (dev census line)
    if (!win_t0) win_t0 = log_t0 = t_start = now_ns;
    int m = frame_mode();
    if (m != mode_logged) {
        LOG("[framemode] frame_mode %s\n", m == FM_AUTO ? "auto (follows the shown frame rate)" : m == FM_60 ? "60" : m == FM_30 ? "30" : "game (its own switch)");
        mode_logged = m;
    }
    win_n++, log_n++;
    if (now_ns - win_t0 >= 1000000000ull) {   // one-second windows
        double fps = win_n * 1e9 / (double)(now_ns - win_t0);
        int a30 = atomic_load(&fm_auto30);
        if (!a30 && fps < 42.0) a30 = 1;
        else if (a30 && fps > 48.0) a30 = 0;
        atomic_store(&fm_auto30, a30);
        if (a30 != last_logged && m == FM_AUTO) {
            LOG("[framemode] auto: the %s mode (%.1f fps shown)\n", a30 ? "30" : "60", fps);
            last_logged = a30;
        }
        win_t0 = now_ns, win_n = 0;
    }
    if (log_on > 0 && now_ns - log_t0 >= 1000000000ull) {
        // the game's accumulated time (main+0x34c900c) against the wall clock: speed 1.00 = real time
        float gt = 0, step = 0;
        int mode = -1;
        uint64_t ctl = atomic_load(&fm_ctl);
        peek(0x70034c900cull, &gt, 4), peek(0x70034c9008ull, &step, 4);
        if (ctl) peek(ctl + 0x3b0, &mode, 4);
        double wall = (now_ns - log_t0) / 1e9;
        LOG("[framemode] t=%.0f fps=%.1f game_mode=%s sites30/60/flag=%u/%u/%u game_time=+%.3f s wall=%.3f s speed=%.2f step=%.4f\n",
            (now_ns - t_start) / 1e9, log_n / wall, mode == 0 ? "60" : mode == 1 ? "30" : "?", atomic_exchange(&fm_hits[0], 0),
            atomic_exchange(&fm_hits[1], 0), atomic_exchange(&fm_hits[2], 0), (double)(gt - gt0), wall, gt0 != 0 ? (gt - gt0) / wall : 0.0, (double)step);
        gt0 = gt, log_t0 = now_ns, log_n = 0;
    }
}

// ---- Depth of field (the game's tilt-shift object)
#define TILT_SITE     (MAIN_BASE + 0x27d42f8)  // add x19, x23, #0x600
#define TILT_WORD     0x911802f3u
#define TILT_BAND     0x20                     // the in-focus band (float)
#define TILT_BAND_ALL 100.0f
static int g_tilt_ok;          // 1: word checked; -1: disabled (logged)
static uint64_t g_tilt_obj;
static int g_tilt_seen, g_tilt_applied = -1;
static float g_tilt_band = -1;
RT_ON_RESET(ombres_game_reset) { g_tilt_obj = 0, g_tilt_seen = 0, g_tilt_applied = -1, g_tilt_band = -1; }

API void om_tilt_obj(uint64_t obj) {   // patch row at TILT_SITE (game thread, the renderer's set-up): x19 = the object
    if (g_tilt_ok != 1 || obj == g_tilt_obj) return;
    g_tilt_obj = obj, g_tilt_seen = 0, g_tilt_applied = -1, g_tilt_band = -1;
    LOG("[tilt] object %llx\n", (unsigned long long)obj);
}
static void tilt_frame(uint64_t f) {
    if (g_tilt_ok != 1 || !g_tilt_obj) return;
    if (!g_tilt_seen) {
        float b = 0;
        if (peek(g_tilt_obj + TILT_BAND, &b, 4) || b == 0) return;
        if (!((b > 0 && b <= 1.0f) || b == TILT_BAND_ALL)) {
            LOG("[tilt] disabled: object +0x20 holds %g, not an in-focus band\n", (double)b);
            g_tilt_ok = -1;
            return;
        }
        g_tilt_seen = 1;
    }
    int off = dof() == OM_DOF_OFF;
    float *band = (float *)(uintptr_t)(g_tilt_obj + TILT_BAND);
    if (*band != TILT_BAND_ALL) g_tilt_band = *band;   // (the game's: a new preset)
    if (off) *band = TILT_BAND_ALL;
    else if (*band == TILT_BAND_ALL && g_tilt_band >= 0) *band = g_tilt_band;
    if (off != g_tilt_applied) {
        LOG("[tilt] dof %s frame=%llu (game band %.3f)\n", off ? "off: all in focus" : "game", (unsigned long long)f, (double)g_tilt_band);
        g_tilt_applied = off;
    }
}

void ombres_game_boot(void) {   // (port.c on_boot, kernel ready: the main is loaded, no guest code ran yet)
    uint32_t w = 0;
    if (peek(TILT_SITE, &w, 4) || w != TILT_WORD) {
        LOG("[tilt] disabled: main+0x27d42f8 holds 0x%08x, expected 0x%08x: not patched\n", w, TILT_WORD);
        g_tilt_ok = -1;
    } else {
        g_tilt_ok = 1;
        LOG("[tilt] armed (dof %s)\n", dof() == OM_DOF_OFF ? "off" : "game");
    }
}

void ombres_game_tick(uint64_t frame) {   // (the game tick, port.c: once per presented frame)
    fm_frame(plat_now_ns());
    tilt_frame(frame);
}
