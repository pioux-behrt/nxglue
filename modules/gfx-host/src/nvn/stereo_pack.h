// gfx-host internal: 3D display output, the packing math (VR V1 step S1, research/vr-v1-plan-20261202.md). Pure: no
// Vulkan, no window, no settings, no clock. The present path (vulkan/exec_present.c vk_present_draw, vulkan/device.c)
// asks stereo_plan for the draws of one present; tests/core/t_core_stereo.c drives this part alone, and the CPU
// reference (stereo_pack_cpu) plus the checker (stereo_measure) are the headless packed-frame check of S6.
//
// Formats (all default off; NXGLUE_STEREO and its rows, settings_video.c):
//   SBS  half side-by-side: the window splits into a left and a right half; each eye's image is squeezed 2:1 into its
//        half (left eye left, unless swapped).
//   TB   half top / bottom: the window splits into a top and a bottom half (left eye top, unless swapped).
//   SEQ  frame-sequential: the whole window shows one eye, picked by a parity counter (S4 / S4b: the vblank counter;
//        until then the present count). Stub in S1: the pick only, no pacer lock.
// Eye source in S1: the mono image, shifted horizontally per eye by a fixed test disparity (stereo_parallax at
// STEREO_TEST_INV_Z), so the output path is testable without a depth warp (S2) or per-eye rendering (S5).
// Parallax convention: p > 0 is crossed (in front of the screen): the left eye's image moves right by p/2 and the right
// eye's left by p/2, in units of the eye image's width. p = S * (inv_z - C), S = separation * STEREO_SEP_UNIT, C =
// convergence / 10 (the inv_z plane at screen depth).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { STEREO_OFF = 0, STEREO_SBS = 1, STEREO_TB = 2, STEREO_SEQ = 3 };
// 3D output is built for x86 only (owner 12-05: the Arm boards are too weak for stereo; an x86 box drives the projector).
// GFXHOST_STEREO_BUILD 0 (aarch64 / 32-bit Arm builds, or -DGFXHOST_STEREO_BUILD=0 in a test): the 3D rows are hidden and
// the mode the present and the window open read is off whatever the ini or the environment stored (settings_video.c),
// the output request never runs (stereo_out.c) and the present stays the mono one (device.c / textures.c add nothing).
#ifndef GFXHOST_STEREO_BUILD
#if defined(__aarch64__) || defined(__arm__)
#define GFXHOST_STEREO_BUILD 0
#else
#define GFXHOST_STEREO_BUILD 1
#endif
#endif
// The 3D mode row's value as this build takes it (off on a build without 3D output)
static inline int32_t stereo_build_mode(int32_t mode) { return GFXHOST_STEREO_BUILD ? mode : STEREO_OFF; }
#define STEREO_SEP_MAX 10
#define STEREO_CONV_MAX 10
#define STEREO_SEP_UNIT 0.005f       // one separation step: 0.5% of the eye image's width (10: 5%)
#define STEREO_TEST_INV_Z 0.0f       // S1's test plane: the mono image as a plane at infinity (behind the screen)

typedef struct {
    int mode;                        // STEREO_*
    int format;                      // the output size row (S3 reads it; S1 stores it only)
    int sep;                         // 0..STEREO_SEP_MAX
    int conv;                        // 0..STEREO_CONV_MAX
    bool swap;                       // swap eyes (the left eye goes right / bottom)
} StereoCfg;

typedef struct { float x, y, w, h; } StereoRect;
// One present's draws: up to two, each the game image (or a port's HUD layers) into vp, its source crop moved by du
// (a fraction of the crop's width, added to the crop origin's u), eye 0 left, 1 right
typedef struct {
    int n;
    StereoRect vp[2];
    float du[2];
    int eye[2];
} StereoPlan;

// on: a mode that changes the present (the off path draws exactly as before)
static inline bool stereo_on(const StereoCfg *c) { return c && c->mode >= STEREO_SBS && c->mode <= STEREO_SEQ; }
// The half (slot 0: left / top, 1: right / bottom) of a W x H window, integer split: slot 0 gets the floor
void stereo_half(int mode, int W, int H, int slot, int *x, int *y, int *w, int *h);
// Parallax in eye-image widths at the inverse depth inv_z (0 far .. 1 near); > 0 in front of the screen
float stereo_parallax(const StereoCfg *c, float inv_z);
// The eye a frame-sequential present shows for parity counter n (swap inverts it); S4 stub
int stereo_seq_eye(const StereoCfg *c, uint64_t n);
// The draws for one present of the game rect (vx, vy, vw, vh) in a W x H window. Off: one draw, the rect as given,
// du 0 (exactly the mono present). n_seq: the parity counter for SEQ. Returns out->n.
int stereo_plan(const StereoCfg *c, int W, int H, float vx, float vy, float vw, float vh, uint64_t n_seq, StereoPlan *out);
// A rect (window pixels) moved into eye slot of the plan: what a port's HUD layers or a zero-disparity overlay uses
StereoRect stereo_to_half(int mode, int W, int H, int slot, StereoRect r);

// ---- CPU reference and checker (tests, the shot check): RGBA8, tightly packed
// Pack a mono sw x sh source as the present would (game rect = the whole window, nearest sampling, a source u outside
// [0, 1) clamped to the edge texel) into dst W x H
void stereo_pack_cpu(const StereoCfg *c, const uint8_t *src, int sw, int sh, uint8_t *dst, int W, int H, uint64_t n_seq);
typedef struct {
    int size_w, size_h;              // the frame
    int half_w, half_h;              // the halves compared (the smaller of the two)
    bool differ;                     // the halves differ (any pixel)
    int shift;                       // the best horizontal shift, pixels of the half: right half x = left half x - shift
    double err;                      // its mean absolute error per channel (0..255)
    double err0;                     // the error at shift 0
} StereoMeasure;
// Split a packed SBS / TB frame into its halves and find the horizontal shift (|shift| <= max_shift) that matches them
// best (rows step: every step-th row, columns away from the edges by max_shift). false: not SBS / TB or a bad size.
bool stereo_measure(const uint8_t *rgba, int W, int H, int mode, int max_shift, int step, StereoMeasure *m);
// The shift stereo_measure should find for cfg on a half of half_w pixels (crossed parallax p: the left image moved
// right by p/2, the right left by p/2, so right x = left x - p * half_w); swap negates it
float stereo_expected_shift(const StereoCfg *c, int half_w, float inv_z);

// ---- Output size (VR V1 step S3): the NXGLUE_STEREO_FORMAT row's values (settings.tsv) and the display mode for it.
// SBS / TB keep the game area 16:9 per eye with no extra step: the present letterboxes the game rect in the whole
// window (output_scale), then squeezes that rect into each half (stereo_to_half), and the display stretches each half
// back over the whole screen, so each eye sees the window's letterbox. The render size stays the whole window's
// (output_scale's; each eye is the image downsampled 2:1 along the squeezed axis); a per-eye render size is S5's.
enum { STEREO_FMT_AUTO = 0, STEREO_FMT_1080P60 = 1, STEREO_FMT_720P60 = 2, STEREO_FMT_720P120 = 3, STEREO_FMT_800P120 = 4 };
#define STEREO_HZ_TOL 1.5f           // a display mode's rate within this of the format's counts (59.94 for 60)
// The size (pixels) and refresh rate (Hz) of a format; false: auto (the window as it is) or not a format
bool stereo_format_size(int format, int *w, int *h, int *hz);
typedef struct { int w, h; float hz, density; } StereoMode;
// The display mode for w x h at hz among n: the exact size at pixel density 1, the rate nearest hz within
// STEREO_HZ_TOL (ties: the first). -1: none (the caller keeps the display's mode and logs it)
int stereo_pick_mode(const StereoMode *m, int n, int w, int h, int hz);
// The window's logical size for a pixel size at pixel density d (a HiDPI window: SDL sizes windows in points)
void stereo_logical_size(int w, int h, float d, int *lw, int *lh);

// ---- Output-mode filter (owner 12-03, item vr-s3-wayland-720). Where the library cannot set the output mode (the device
// fact "output mode fixed": a Wayland compositor such as Batocera's labwc or ROCKNIX's sway, a desktop compositor we do
// not drive; stereo_out.c), the 3D rows offer only what the live output mode carries, so a 3D frame is never laid out
// for a size the display does not show. The mapping (output mode -> 3D mode and size row), from the owner's projector
// table (research/vr-design-20261202.md) and the owner's 12-03 example (1080p60: side by side only):
//   1920x1080 @60  -> side by side (+ top / bottom), 1080p60    1280x720 @60  -> top / bottom, 720p60
//   1280x720 @120  -> frame sequential, 720p120      1280x800 @120 -> frame sequential, 800p120
//   any other mode (4K, 1440p, 1080p at 50 / 120 Hz, ...) -> no 3D mode (off only)
// Rates match within STEREO_HZ_TOL. Off is always offered; the size row's auto (the window as it is) too.
typedef struct { int w, h; float hz; } StereoOutput;
// The size row's value the output mode is (STEREO_FMT_*); STEREO_FMT_AUTO: none of them
int stereo_output_format(StereoOutput o);
// The 3D mode a fixed output of that size carries first (STEREO_SBS / TB / SEQ; the fallback); STEREO_OFF: none.
// 1080p60 also offers top / bottom (owner 12-03 vr-s3-wayland-720-fu1: the projector lists it); stereo_offers_mode.
int stereo_output_mode(StereoOutput o);
bool stereo_offers_mode(StereoOutput o, int mode);
bool stereo_offers_format(StereoOutput o, int format);
// A mode / size row value the output does not offer -> the best one it does (the output's own; off / auto when none).
// Returns true when either changed.
bool stereo_output_fallback(StereoOutput o, int *mode, int *format);

// ---- Fill check (the window shot, S3e): each half of a packed SBS / TB frame filled out to its far edges. A frame laid
// out for one size but shown at another without a scale leaves each half's right and bottom part black (G3c rock5,
// 720p60 under labwc: the top-left two thirds only). The share of lit pixels (any channel over 8) in the right third
// and in the bottom third of each half; *min_share: the smallest of the four. false: not SBS / TB or too small.
#define STEREO_FILL_MIN 0.02f
bool stereo_fill(const uint8_t *rgba, int W, int H, int mode, float *min_share);

// ---- EDID 3D hints (owner 12-03): the display's own 3D list, a hint only, never a filter (many projectors accept 1080p60
// side by side without listing it). Our own parser of the CTA-861 extension's HDMI vendor-specific data block (IEEE OUI
// 00-0C-03), written from the HDMI 1.4 / CTA-861 layout: 3D_present, 3D_Multi_present, 3D_Structure_ALL_15..0,
// 3D_MASK_15..0 and the 2D_VIC_order / 3D_Structure entries. Structures: bit 0 frame packing, bit 6 top-and-bottom,
// bit 8 side-by-side (half). 3D_present alone means the HDMI mandatory set (frame packing + top-and-bottom at 720p50/60
// and 1080p24, side-by-side half at 1080i50/60), counted for the listed VICs of those timings.
#define STEREO_EDID_FP (1u << 0)
#define STEREO_EDID_TB (1u << 6)
#define STEREO_EDID_SBS (1u << 8)
#define STEREO_EDID_MAX_SVD 64
typedef struct {
    bool cta;                        // a CTA-861 extension was found
    bool hdmi;                       // ... with an HDMI vendor-specific data block
    bool present3d;                  // 3D_present
    int multi;                       // 3D_Multi_present (0..3)
    uint16_t all, mask;              // 3D_Structure_ALL_15..0, 3D_MASK_15..0 (as read; 0 when absent)
    int nsvd;                        // the video data blocks' VICs, in order (2D_VIC_order indexes them)
    uint8_t vic[STEREO_EDID_MAX_SVD];
    uint16_t st[STEREO_EDID_MAX_SVD]; // the 3D structures each listed VIC carries (STEREO_EDID_*)
} StereoEdid;
// false: not an EDID (header / size) or no CTA extension; *e filled as far as it was read
bool stereo_edid_parse(const uint8_t *edid, size_t n, StereoEdid *e);
// The 3D structures the display lists for a VIC (STEREO_EDID_*), 0: none
unsigned stereo_edid_vic_3d(const StereoEdid *e, int vic);
// 1: the display lists this 3D mode at this size row's timing (SBS 1080p60 = VIC 16 side-by-side half, TB 720p60 = VIC 4
// top-and-bottom, TB 1080p60 = VIC 16 top-and-bottom); frame sequential is a 2D 120 Hz timing to HDMI: never listed
bool stereo_edid_lists(const StereoEdid *e, int mode, int format);
