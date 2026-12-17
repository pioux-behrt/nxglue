// SPDX-License-Identifier: MIT
// gfx-host: 3D display output, the output size request (VR V1 step S3, stereo_pack.h; research/vr-v1-plan-20261202.md).
// With NXGLUE_STEREO on and NXGLUE_STEREO_FORMAT not auto at the start, the window is asked for the format's size
// before the swapchain is made (gfxhost__core_window_open, main thread, once):
//   fullscreen: the display mode of that size and rate (stereo_pick_mode) is set on the window
//     (SDL_SetWindowFullscreenMode): a real mode set on KMSDRM and X11; on Wayland SDL emulates it (the compositor
//     scales the window to its output, whose mode stays the OS's: docs/stereo-output.md says where each board OS sets
//     its output mode). No such mode: the display's mode is kept and the log says so;
//   a window: its size (in points at its pixel density). A maximised or tiled window may keep its size (the window
//     manager's); the swapchain follows the window either way.
// While 3D is on this wins over the port's window size (<P>_WINDOW): the format row is the player's ask for 3D.
// The window is the port's (CONTRACTS rows B1-B8) and every port's window is an SDL3 window: the SDL calls are found at
// run time (dlsym in the process, as perf_hold.c opens sd-bus): no link dependency, no ABI or GfxhostWindow change. A
// process with no SDL window (tools, tests, an outside window system) logs it and keeps its window. 3D off or format
// auto: nothing is called (the off path is unchanged).
#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "host.h"
#include "stereo_pack.h"
#include <SDL3/SDL_video.h>
#include <dirent.h>
#include <dlfcn.h>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void gfxhost__sv_stereo_start(int32_t v[2]);   // (settings_video.c: the 3D mode and the output size at the start)

static void *sdl_sym(const char *name) {
    void *p = dlsym(RTLD_DEFAULT, name);
    if (!p) {
        void *h = dlopen("libSDL3.so.0", RTLD_LAZY | RTLD_NOLOAD);   // (loaded already, by the port; never loads it)
        if (h) p = dlsym(h, name);
    }
    return p;
}
#define SDL_FN(n) __typeof__(&n) p_##n = (__typeof__(&n))sdl_sym(#n)

// ---- The output-mode filter (owner 12-03, vr-s3-wayland-720; stereo_pack.h stereo_output_*): the device fact "output
// mode fixed" holds where the window system keeps the output's mode whatever the window asks (SDL's Wayland driver:
// labwc on Batocera, sway on ROCKNIX, KDE / GNOME desktops; SDL only emulates a fullscreen mode there, and the compositor
// scales). Elsewhere (KMSDRM, X11, Windows, macOS, offscreen) the size request below sets a real mode: every row offered.
// NXGLUE_DEBUG_FACT=stereo_output_fixed=0/1 overrides the fact; NXGLUE_DEBUG_FACT=stereo_output_mode=WxH@Hz the output mode read (tests).
// The rows' offered values and the display's hints go to settings_video.c (gfxhost__sv_stereo_output) for the menu.
static int st_fixed;   // (window open, main thread, once)
static const char *st_mode_name(int m) {
    return m == STEREO_SBS ? "side by side" : m == STEREO_TB ? "top / bottom" : m == STEREO_SEQ ? "frame sequential" : "off";
}
static const char *st_fmt_name(int f) {
    static const char *const n[] = {"auto", "1080p60", "720p60", "720p120", "800p120"};
    return f >= 0 && f <= STEREO_FMT_800P120 ? n[f] : "?";
}
void gfxhost__sv_stereo_fallback(int32_t mode, int32_t format);   // (settings_video.c: the values in effect, not saved)
void gfxhost__sv_stereo_output(unsigned mode_ok, unsigned fmt_ok, unsigned mode_hint, unsigned fmt_hint, bool no3d);

// ---- EDID 3D hints (owner 12-03): the connector in use's EDID from sysfs (/sys/class/drm/card*-<connector>/edid, no root
// needed), parsed by stereo_edid_parse; a hint only (labels in the menu, the mode a 3D switch-on starts at), never a
// filter. The device fact "EDID readable": /sys/class/drm readable with exactly one connected + enabled connector
// (NXGLUE_DEBUG_FACT=stereo_edid=0 turns it off; x86 desktops without sysfs access skip it with a log line).
static bool st_edid_read(StereoEdid *e, char *conn, size_t cn) {
    const char *en = gfxhost__getenv("NXGLUE_DEBUG_FACT:stereo_edid");
    if (en && *en && !atoi(en)) { LOG("[stereo] edid: off (NXGLUE_DEBUG_FACT=stereo_edid=0)\n"); return false; }
    DIR *d = opendir("/sys/class/drm");
    if (!d) { LOG("[stereo] edid: /sys/class/drm not readable: no display 3D hints\n"); return false; }
    char found[64] = "";
    int n = 0;
    for (struct dirent *de; (de = readdir(d));) {
        if (strncmp(de->d_name, "card", 4) || !strchr(de->d_name, '-')) continue;
        char path[320], st[32] = "", ena[32] = "";
        snprintf(path, sizeof path, "/sys/class/drm/%s/status", de->d_name);
        FILE *f = fopen(path, "r");
        if (f) { if (!fgets(st, sizeof st, f)) st[0] = 0; fclose(f); }
        snprintf(path, sizeof path, "/sys/class/drm/%s/enabled", de->d_name);
        f = fopen(path, "r");
        if (f) { if (!fgets(ena, sizeof ena, f)) ena[0] = 0; fclose(f); }
        if (!strncmp(st, "connected", 9) && !strncmp(ena, "enabled", 7)) { n++; snprintf(found, sizeof found, "%s", de->d_name); }
    }
    closedir(d);
    if (n != 1) { LOG("[stereo] edid: %d connected + enabled connectors: no display 3D hints\n", n); return false; }
    snprintf(conn, cn, "%s", found);
    char path[320];
    snprintf(path, sizeof path, "/sys/class/drm/%s/edid", found);
    static uint8_t buf[32768];
    FILE *f = fopen(path, "rb");
    size_t len = f ? fread(buf, 1, sizeof buf, f) : 0;
    if (f) fclose(f);
    if (!len) { LOG("[stereo] edid %s: not readable: no display 3D hints\n", found); return false; }
    if (!stereo_edid_parse(buf, len, e)) { LOG("[stereo] edid %s: %zu bytes, no CTA-861 extension: no 3D block\n", found, len); return true; }
    char lst[256] = "";
    size_t o = 0;
    for (int i = 0; i < e->nsvd && o + 24 < sizeof lst; i++)
        if (e->st[i]) o += (size_t)snprintf(lst + o, sizeof lst - o, " vic%d:%s%s%s", e->vic[i], e->st[i] & STEREO_EDID_FP ? "fp" : "",
                                            e->st[i] & STEREO_EDID_TB ? "+tb" : "", e->st[i] & STEREO_EDID_SBS ? "+sbs" : "");
    LOG("[stereo] edid %s: %zu bytes, %d VICs, HDMI block %d, 3D_present %d, 3D_Multi_present %d, 3D_Structure_ALL %#06x, 3D_MASK %#06x,"
        " 3D per VIC:%s\n", found, len, e->nsvd, e->hdmi, e->present3d, e->multi, e->all, e->mask, o ? lst : " none");
    return true;
}

// Reads the facts (once, at window open), then moves a 3D mode / size the output does not offer to the best one it does,
// with a log line: never a frame laid out for a size the display does not show.
static void stereo_output_filter(SDL_Window *win, int32_t v[2]) {
    SDL_FN(SDL_GetCurrentVideoDriver); SDL_FN(SDL_GetDisplayForWindow); SDL_FN(SDL_GetCurrentDisplayMode);
    const char *drv = p_SDL_GetCurrentVideoDriver ? p_SDL_GetCurrentVideoDriver() : NULL;
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FACT:stereo_output_fixed");
    const int fixed = e && *e ? atoi(e) != 0 : drv && !strcmp(drv, "wayland");
    int ow = 0, oh = 0;
    float ohz = 0;
    const char *me = gfxhost__getenv("NXGLUE_DEBUG_FACT:stereo_output_mode");
    if (me && sscanf(me, "%dx%d@%f", &ow, &oh, &ohz) != 3) ow = oh = 0, ohz = 0;
    if (!ow && win && p_SDL_GetDisplayForWindow && p_SDL_GetCurrentDisplayMode) {
        const SDL_DisplayMode *dm = p_SDL_GetCurrentDisplayMode(p_SDL_GetDisplayForWindow(win));
        if (dm) ow = dm->w, oh = dm->h, ohz = dm->refresh_rate;
    }
    const StereoOutput o = {ow, oh, ohz};
    st_fixed = fixed && ow > 0 && oh > 0;
    if (fixed && !st_fixed) LOG("[stereo] output mode fixed (%s) but not readable: every 3D row offered\n", drv ? drv : "-");
    unsigned mode_ok = 0, fmt_ok = 0, mode_hint = 0, fmt_hint = 0;
    if (st_fixed)
        for (int k = 0; k < 5; k++) {
            if (k <= STEREO_SEQ && stereo_offers_mode(o, k)) mode_ok |= 1u << k;
            if (stereo_offers_format(o, k)) fmt_ok |= 1u << k;
        }
    StereoEdid ed;
    char conn[64] = "";
    bool no3d = false;
    if (st_edid_read(&ed, conn, sizeof conn)) {
        for (int m = STEREO_SBS; m <= STEREO_TB; m++)
            for (int f = STEREO_FMT_1080P60; f <= STEREO_FMT_720P60; f++)
                if (stereo_edid_lists(&ed, m, f) && (!st_fixed || f == stereo_output_format(o))) mode_hint |= 1u << m, fmt_hint |= 1u << f;
        no3d = !ed.present3d && !mode_hint;
        if (no3d) LOG("[stereo] edid %s: no 3D block: the display may need its 3D mode (side by side / top and bottom) set by hand\n", conn);
    }
    gfxhost__sv_stereo_output(mode_ok, fmt_ok, mode_hint, fmt_hint, no3d);
    if (!st_fixed) return;
    int m = v[0], f = v[1];
    const int om = stereo_output_mode(o), of = stereo_output_format(o);
    LOG("[stereo] output mode fixed (%s%s): %dx%d@%.2f offers 3D %s, size %s\n", drv ? drv : "-", e && *e ? ", NXGLUE_DEBUG_FACT=stereo_output_fixed" : "",
        ow, oh, (double)ohz, om == STEREO_OFF ? "off only" : st_mode_name(om), of == STEREO_FMT_AUTO ? "auto only" : st_fmt_name(of));
    if (stereo_output_fallback(o, &m, &f)) {
        LOG("[stereo] output %dx%d@%.2f does not offer 3D %s at size %s: %s at size %s instead (this run)\n",
            ow, oh, (double)ohz, st_mode_name(v[0]), st_fmt_name(v[1]), st_mode_name(m), st_fmt_name(f));
        gfxhost__sv_stereo_fallback(m, f);
        v[0] = m, v[1] = f;
    }
}

static SDL_Window *st_vulkan_window(void) {
    SDL_FN(SDL_GetWindows); SDL_FN(SDL_GetWindowFlags); SDL_FN(SDL_free);
    if (!p_SDL_GetWindows || !p_SDL_GetWindowFlags || !p_SDL_free) return NULL;
    int nw = 0;
    SDL_Window **ws = p_SDL_GetWindows(&nw), *win = NULL;
    for (int i = 0; ws && i < nw && !win; i++)
        if (p_SDL_GetWindowFlags(ws[i]) & SDL_WINDOW_VULKAN) win = ws[i];
    p_SDL_free(ws);
    return win;
}

void gfxhost__stereo_output_request(void) {
    if (!GFXHOST_STEREO_BUILD) return;   // (x86 builds only: no filter, no EDID read, no size request)
    int32_t v[2];
    gfxhost__sv_stereo_start(v);
    stereo_output_filter(st_vulkan_window(), v);
    StereoCfg c = {.mode = v[0]};
    int w, h, hz;
    if (!stereo_on(&c)) return;
    if (st_fixed) {   // (the output's own mode is the format, or the size row is auto: nothing to ask)
        LOG("[stereo] output fixed: the window keeps the output's size; the present scales once into the surface\n");
        return;
    }
    if (!stereo_format_size(v[1], &w, &h, &hz)) {
        LOG("[stereo] output: format auto, the window keeps its size\n");
        return;
    }
    SDL_FN(SDL_GetWindows); SDL_FN(SDL_GetWindowFlags); SDL_FN(SDL_GetDisplayForWindow); SDL_FN(SDL_free);
    SDL_FN(SDL_GetFullscreenDisplayModes); SDL_FN(SDL_SetWindowFullscreenMode); SDL_FN(SDL_SyncWindow);
    SDL_FN(SDL_GetWindowPixelDensity); SDL_FN(SDL_SetWindowSize); SDL_FN(SDL_GetWindowSizeInPixels); SDL_FN(SDL_GetError);
    if (!p_SDL_GetWindows || !p_SDL_GetWindowFlags || !p_SDL_GetDisplayForWindow || !p_SDL_free ||
        !p_SDL_GetFullscreenDisplayModes || !p_SDL_SetWindowFullscreenMode || !p_SDL_SyncWindow ||
        !p_SDL_GetWindowPixelDensity || !p_SDL_SetWindowSize || !p_SDL_GetWindowSizeInPixels || !p_SDL_GetError) {
        LOG("[stereo] output %dx%d@%d: no SDL3 in the process, the window keeps its size\n", w, h, hz);
        return;
    }
    int nw = 0;
    SDL_Window **ws = p_SDL_GetWindows(&nw), *win = NULL;
    for (int i = 0; ws && i < nw && !win; i++)
        if (p_SDL_GetWindowFlags(ws[i]) & SDL_WINDOW_VULKAN) win = ws[i];
    p_SDL_free(ws);
    if (!win) {
        LOG("[stereo] output %dx%d@%d: no SDL Vulkan window, its size kept\n", w, h, hz);
        return;
    }
    // The port asks for fullscreen just before the window open (SDL_SetWindowFullscreen); on Wayland and X11 the flag
    // only shows once the window system has acknowledged it (G3 vrs3, rock5 Batocera labwc: the windowed branch was
    // taken and the 720p60 ask ended at the compositor's 1920x1080). Wait for the pending state first.
    p_SDL_SyncWindow(win);
    if (p_SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN) {
        SDL_DisplayID did = p_SDL_GetDisplayForWindow(win);
        int n = 0;
        SDL_DisplayMode **dm = did ? p_SDL_GetFullscreenDisplayModes(did, &n) : NULL;
        StereoMode sm[128];
        const int k = dm ? (n < 128 ? n : 128) : 0;
        for (int i = 0; i < k; i++) sm[i] = (StereoMode){dm[i]->w, dm[i]->h, dm[i]->refresh_rate, dm[i]->pixel_density};
        const int pick = stereo_pick_mode(sm, k, w, h, hz);
        if (pick < 0) {
            LOG("[stereo] output %dx%d@%d: the display has no such mode (%d modes): its mode kept\n", w, h, hz, n);
            p_SDL_free(dm);
            return;
        }
        SDL_DisplayMode m = *dm[pick];
        p_SDL_free(dm);
        const bool ok = p_SDL_SetWindowFullscreenMode(win, &m);
        if (ok) p_SDL_SyncWindow(win);
        int pw = 0, ph = 0;
        p_SDL_GetWindowSizeInPixels(win, &pw, &ph);
        LOG("[stereo] output %dx%d@%d: fullscreen mode %dx%d@%.2f %s (window %dx%d pixels)\n", w, h, hz, m.w, m.h,
            (double)m.refresh_rate, ok ? "set" : p_SDL_GetError(), pw, ph);
        return;
    }
    int lw, lh;
    const float d = p_SDL_GetWindowPixelDensity(win);
    stereo_logical_size(w, h, d, &lw, &lh);
    const bool ok = p_SDL_SetWindowSize(win, lw, lh);
    if (ok) p_SDL_SyncWindow(win);
    int pw = 0, ph = 0;
    p_SDL_GetWindowSizeInPixels(win, &pw, &ph);
    LOG("[stereo] output %dx%d@%d: window size %dx%d at density %.2f %s (window %dx%d pixels%s)\n", w, h, hz, lw, lh,
        (double)d, ok ? "set" : p_SDL_GetError(), pw, ph, pw == w && ph == h ? "" : ": the window manager's size");
}
