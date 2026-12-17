// HDR output, stage 1 (research/hdr-design-20261128.md 1.1 / 1.2 / 1.4): the swapchain pick, the encode maths, the
// three calibrated values and the per-monitor store. Pure: no Vulkan calls or types (the Vulkan-facing pick and metadata fill are src/nvn/vulkan/hdr_vk.c), no library state, so G0 tests every part
// with fixture lists (tests/core/t_core_hdr.c). Built into the core and the B2 library like the other src/device files.
//
// Sources: SMPTE ST 2084 (the PQ curve), ITU-R BT.2100 (PQ constants, the HDR10 signal), ITU-R BT.2087 (the BT.709 to
// BT.2020 matrix), ITU-R BT.2390 (the EETF: roll-off and black lift), the Vulkan specification (VK_EXT_swapchain_colorspace,
// VK_EXT_hdr_metadata). No code from any other project.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// the hdr row (NXGLUE_HDR): off (today's path, the default), auto (HDR where the surface offers it and the OS output is
// in HDR mode), on (HDR wherever the surface offers it)
enum { GFXHOST_HDR_OFF = 0, GFXHOST_HDR_AUTO = 1, GFXHOST_HDR_ON = 2 };
// the output kind of a swapchain
enum { GFXHOST_HDR_OUT_SDR = 0, GFXHOST_HDR_OUT_HDR10 = 1, GFXHOST_HDR_OUT_SCRGB = 2 };
// NXGLUE_DEBUG_TEST=hdr_output (diag): which HDR kind to prefer (a driver workaround, the design's hdr_output)
enum { GFXHOST_HDR_PREF_AUTO = 0, GFXHOST_HDR_PREF_HDR10 = 1, GFXHOST_HDR_PREF_SCRGB = 2 };
// how SDR content (the window image's bytes) is decoded to linear light
enum { GFXHOST_HDR_EOTF_GAMMA22 = 0, GFXHOST_HDR_EOTF_SRGB = 1 };

const char *gfxhost__hdr_kind_name(int kind);                          // sdr, hdr10, scrgb

// ---- the encode maths (the C reference of present_encode.frag; device.c keeps the shader text in step)
double gfxhost__pq_encode(double nits);   // ST 2084 inverse EOTF: absolute nits (0..10000) -> signal 0..1
double gfxhost__pq_decode(double e);      // ST 2084 EOTF: signal 0..1 -> nits
double gfxhost__sdr_decode(double v, int eotf);   // a window byte (0..1) -> linear, 1.0 = SDR white
void gfxhost__bt709_to_bt2020(const double in[3], double out[3]);
// BT.2390 EETF in the PQ domain, source range 0..src_max nits, target black..peak nits: below the knee unchanged, a
// Hermite roll-off above it to peak, then the black lift (E + b (1 - E)^4). The knee never goes below src_max's own
// signal when peak >= src_max (no roll-off at all then), so SDR content at or under paper white passes unchanged.
double gfxhost__hdr_eetf(double nits, double black, double peak, double src_max);

typedef struct {
    float paper_nits, peak_nits, black_nits;   // the values in effect
    int kind;                                  // GFXHOST_HDR_OUT_HDR10 / _SCRGB
    int eotf;                                  // GFXHOST_HDR_EOTF_*
    float src_nits;                            // the top of the window image's range (the EETF's source): 0 = paper
                                               // white (SDR content); an outside HDR frame kept above it: 10000
} GfxhostHdrEncode;
// One window pixel (r, g, b as 0..1 bytes-as-meaning; above 1 for an outside HDR frame) to the swapchain value: HDR10 =
// PQ signal per channel (BT.2020), before the dither; scRGB = linear BT.709, 1.0 = 80 nits.
void gfxhost__hdr_encode_px(const GfxhostHdrEncode *p, const double in[3], double out[3]);

// ---- an outside renderer's HDR frame (CONTRACTS §1.40 Colour space; the C reference of ext_present.c hx_fs): one pixel
// of the frame (cs 1 EXTENDED_SRGB_LINEAR: scRGB, BT.709, 1.0 = 80 nits; cs 2 HDR10_ST2084: the PQ signal, BT.2020) to
// the window image's value: nits / paper white, SDR-encoded (the inverse of gfxhost__sdr_decode). wide (HDR output on,
// float window images): kept above 1.0 (the encode pass takes it back to nits over a 10000-nit source range); else
// tone-mapped to SDR: the BT.2390 EETF from GFXHOST_HDR_EXT_SDR_SRC nits (above it clips) to paper white, then 0..1.
// Colours outside BT.709 are clipped to it (negative channels 0).
#define GFXHOST_HDR_EXT_SDR_SRC 1000.0    // (the usual top of an HDR game's range; as GFXHOST_HDR_PEAK_DEFAULT)
#define GFXHOST_HDR_EXT_WIDE_SRC 10000.0  // (the PQ range: an HDR frame's encode-pass source)
double gfxhost__sdr_encode(double l, int eotf);   // linear (1.0 = SDR white; above 1 kept) -> the window value
void gfxhost__bt2020_to_bt709(const double in[3], double out[3]);
void gfxhost__hdr_ext_px(int cs, const double in[3], double paper_nits, int eotf, bool wide, double out[3]);

// ---- the three values: environment > the port's ini (both arrive as the [video] rows' values, non-auto) >
// displays.ini for this monitor > the OS (Linux: the monitor's EDID HDR block, peak only) > the fallback 1000 / 0 / 203
#define GFXHOST_HDR_PEAK_DEFAULT 1000.0f
#define GFXHOST_HDR_PAPER_DEFAULT 203.0f   // (BT.2408 reference white)
typedef struct {
    bool have;
    int32_t peak_nits, black_mnits, paper_white;   // 0 / -1 / 0: not in the entry
    char state[16];                                // calibrated, skipped
} GfxhostHdrCal;
typedef struct {
    float peak, black, paper;   // nits
    const char *src;            // set, cal, os (or the OS source's name: edid), default: the lowest source in use
    const char *src_peak, *src_black, *src_paper;   // (each value's own source, same names)
} GfxhostHdrValues;
// row_peak: 0 auto, else nits; row_black: -1 auto, else thousandths of a nit; row_paper: 0 auto, else nits.
// os_peak / os_paper: 0 unknown. cal: NULL or not have = none.
void gfxhost__hdr_resolve(int32_t row_peak, int32_t row_black, int32_t row_paper, const GfxhostHdrCal *cal,
                          float os_peak, float os_paper, GfxhostHdrValues *out);
// the same with the OS values' source named (os_src: "edid" for the monitor's EDID; NULL = "os")
void gfxhost__hdr_resolve_os(int32_t row_peak, int32_t row_black, int32_t row_paper, const GfxhostHdrCal *cal,
                             float os_peak, float os_paper, const char *os_src, GfxhostHdrValues *out);

// ---- displays.ini (hdr_store.c): one section per monitor, shared by every port, written by rename
//   [<display name>]
//   peak_nits = 1015
//   black_mnits = 20
//   paper_white = 203
//   state = calibrated
// The path: NXGLUE_DEBUG_FACT=hdr_displays_file (tests), else $XDG_CONFIG_HOME/nxglue/displays.ini, else
// $HOME/.config/nxglue/displays.ini (Windows: %APPDATA%\nxglue\displays.ini). false: no home to put it in.
// Pure: the caller passes the values (the library reads no environment itself, B2 F5.4; device.c asks the port's
// setting callback, gfxhost__getenv).
bool gfxhost__hdr_cal_path(const char *env_override, const char *xdg_config_home, const char *home, const char *appdata,
                           char *out, size_t n);
void gfxhost__hdr_display_key(const char *name, char *out, size_t n);   // the section name: [ ] and control characters -> _
bool gfxhost__hdr_cal_parse(const char *text, const char *display, GfxhostHdrCal *out);   // true: the section is there
bool gfxhost__hdr_cal_load(const char *path, const char *display, GfxhostHdrCal *out);
// Replaces (or appends) the monitor's section and keeps every other line; temp file + rename. 0 ok, else errno-like.
int gfxhost__hdr_cal_save(const char *path, const char *display, const GfxhostHdrCal *c);
