// gfx-host: variable refresh (VRR) detection for the frame-rate pacer (fps_target.c, CONTRACTS §1.22).
//
// One source today, the kernel's display state (Linux DRM, read-only, no master): the connector's vrr_capable, the
// CRTC's VRR_ENABLED (what the compositor or X server committed: KWin's "Automatic" sets it only while a fullscreen
// window is on that output, sway's adaptive_sync on sets it for the output, Xorg amdgpu for a fullscreen
// _VARIABLE_REFRESH window), the CRTC's mode, and the panel's range from the EDID range-limits descriptor. Other
// systems (Windows, macOS, no DRM node) report "not known" and auto stays off. No Vulkan, Wayland or SDL call.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GFXHOST_VRR_OFF 0
#define GFXHOST_VRR_ON 1
#define GFXHOST_VRR_AUTO 2   // (default: on while the output reports VRR active)

typedef struct GfxhostVrrOutput {   // one lit output (a connected connector with a CRTC)
    bool capable, active;
    double mode_hz, min_hz, max_hz;    // (range 0: the EDID has none)
    char name[24];                     // "DP-2"
    char model[32];                    // the EDID's monitor name ("KTC H27T22"), "" when it has none
    int mode_w, mode_h;                // the CRTC mode's active size
    float hdr_max, hdr_avg, hdr_min;   // the EDID's HDR static metadata in nits (CTA-861.3; 0: not given)
} GfxhostVrrOutput;

typedef struct GfxhostVrr {
    bool known;              // a source answered (else: nothing readable here)
    bool capable;            // the output can run variable
    bool active;             // it runs variable now
    double min_hz, max_hz;   // the panel's range (0: not known)
    double mode_hz;          // the output's mode
    int outputs;             // lit outputs seen (> 1: picked by refresh, then VRR active, then capable)
    char output[24];
    char model[32];          // (the picked output's EDID monitor name)
    int mode_w, mode_h;      // (its mode size)
    float hdr_max, hdr_avg, hdr_min;   // (its EDID HDR luminances in nits; 0: not given)
    char source[8];          // "drm" or "none"
} GfxhostVrr;

int gfxhost__vrr_mode(const char *env);   // NXGLUE_DEBUG_TUNE=vrr: on / 1, off / 0, else auto
// the EDID's display range limits (base block descriptor 0xFD, EDID 1.4 +255 offsets); false: none
// the EDID's monitor name (descriptor 0xFC, else the 3-letter maker id + product code); false: none
bool gfxhost__vrr_edid_name(const uint8_t *edid, size_t n, char *out, size_t cap);
bool gfxhost__vrr_edid_range(const uint8_t *edid, size_t n, double *min_hz, double *max_hz);
// the EDID's HDR static metadata data block (CTA-861.3 extended tag 6, in a CTA extension block): the panel's desired
// content max, max frame-average and min luminance in nits (0: a value the block leaves out); false: no such block
bool gfxhost__vrr_edid_hdr(const uint8_t *edid, size_t n, float *max_nits, float *avg_nits, float *min_nits);
// the output the window is most likely on: the refresh matches (refresh_hz > 1), then VRR active, then capable
int gfxhost__vrr_pick(const GfxhostVrrOutput *o, int n, double refresh_hz);
void gfxhost__vrr_fill(GfxhostVrr *s, const GfxhostVrrOutput *o, int n, double refresh_hz, const char *source);
// the live state (Linux DRM; elsewhere s->known = false). Cheap enough for every 30th frame (a few dozen ioctls).
bool gfxhost__vrr_probe(double refresh_hz, GfxhostVrr *s);
int gfxhost__vrr_scan(GfxhostVrrOutput *o, int cap);   // (the probe's outputs; -1: no DRM node opened)
bool gfxhost__vrr_use(int mode, const GfxhostVrr *s);  // the pacer's VRR ladder: on, off, or auto = capable && active
// one line for the menu footer / the log: "VRR on: DP-2 48-144 Hz (drm)"
void gfxhost__vrr_text(int mode, const GfxhostVrr *s, char *out, size_t n);
