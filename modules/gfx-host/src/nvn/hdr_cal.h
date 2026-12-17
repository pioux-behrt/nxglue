// gfx-host internal: the HDR calibration screen (stage 2, research/hdr-design-20261128.md section 2, layout A as approved
// 11-28): screen 1 shows two faint black-and-white nxglue logos side by side (the dark logo on a 0-nit card, raised until
// it can just be seen = the black level; the light logo 8 PQ codes under a card at the candidate peak, raised until it
// is gone, then stepped back = the peak), screen 2 the paper white. The result goes to this monitor's section of
// displays.ini (gfxhost__hdr_cal_save, src/device/hdr_store.c); a non-auto HDR row in the port's own ini still wins
// (gfxhost__hdr_resolve). menu.c runs the screen on the thread that feeds the pad; vulkan/device.c's encode pass draws
// the two cards straight to PQ (no paper white, no roll-off) from the pattern below; vulkan/hud.c draws the words with
// the menu's widgets. Pure: no Vulkan, no I/O but gfxhost__hdr_cal_store (G0: tests/core/t_core_hdrcal.c).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include "../device/hdr_out.h"

// the steps (design 2.1): 10-bit PQ codes. Black 0 .. 153 (1 nit) one code a step; peak 668 (400 nits) .. 923 (4000 nits)
// two codes a step; the light logo sits 8 codes under its card (about 7 % less light); paper white 80 .. 500 nits, 10 a step
#define HDR_CAL_BLACK_MAX   153
#define HDR_CAL_PEAK_MIN    668
#define HDR_CAL_PEAK_MAX    923
#define HDR_CAL_PEAK_STEP   2
#define HDR_CAL_LOGO_CODES  8
#define HDR_CAL_PAPER_MIN   80
#define HDR_CAL_PAPER_MAX   500
#define HDR_CAL_PAPER_STEP  10
#define HDR_CAL_COARSE      10   // (the shoulders: ten steps)

enum { HDR_CAL_CLOSED = 0, HDR_CAL_RANGE = 1, HDR_CAL_PAPER = 2 };    // the screen up
enum { HDR_CAL_SEL_BLACK = 0, HDR_CAL_SEL_PEAK = 1 };                // screen 1's selected card
enum { HDR_CAL_STAY = 0, HDR_CAL_CANCEL = 1, HDR_CAL_SAVE = 2 };      // gfxhost__hdr_cal_input's answer

typedef struct {
    int screen, sel;
    int black_code, peak_code, paper;               // the candidates
    int def_black_code, def_peak_code, def_paper;   // NORTH (reset): the display's own values (the OS, else 0 / 1000 / 203)
    uint32_t run_dir;                               // a held direction's repeats (they speed up)
    int run_n;
    char display[160];                              // the displays.ini section (gfxhost__hdr_display_key form)
    const char *src;                                // where the start values came from: cal, os, default
} GfxhostHdrCalState;

int gfxhost__hdr_cal_code(double nits);   // the nearest 10-bit PQ code (0 .. 1023)
double gfxhost__hdr_cal_nits(int code);   // a code's light in nits
// Start: the saved entry for this monitor (have, and not "skipped"), else the OS values (0: unknown), else 0 / 1000 / 203
void gfxhost__hdr_cal_begin(GfxhostHdrCalState *s, const char *display, const GfxhostHdrCal *saved, float os_peak, float os_paper);
// the same with the OS black level (os_black nits, 0 unknown) and the OS values' source named (os_src "edid"; NULL = "os"):
// the start values and Y's reset come from them when this monitor has no saved entry
void gfxhost__hdr_cal_begin_os(GfxhostHdrCalState *s, const char *display, const GfxhostHdrCal *saved, float os_peak,
                               float os_black, float os_paper, const char *os_src);
// One pad feed (press: new buttons, fire: directions with their repeats, as the menu's nav_fire): EAST next / save, SOUTH
// back (screen 1: cancel), Left / Right choose the card, Up / Down adjust (held: faster), shoulders ten steps, NORTH reset
int gfxhost__hdr_cal_input(GfxhostHdrCalState *s, uint32_t press, uint32_t fire);
// the displays.ini entry for the candidates (state calibrated)
void gfxhost__hdr_cal_result(const GfxhostHdrCalState *s, GfxhostHdrCal *out);
// Writes it to this monitor's section (the path as device.c reads it: NXGLUE_DEBUG_FACT=hdr_displays_file, else XDG / HOME /
// APPDATA through the port's setting callback). 0 ok, else errno-like (-1: no place for the file)
int gfxhost__hdr_cal_store(const GfxhostHdrCalState *s);
// the value texts ("0.020 nits", "1015 nits") and the slider places (0 .. 1000)
void gfxhost__hdr_cal_text(const GfxhostHdrCalState *s, int which, char *out, int n);   // which: 0 black, 1 peak, 2 paper
int gfxhost__hdr_cal_frac(const GfxhostHdrCalState *s, int which);

// The two cards in window pixels (pure; device.c and hud.c ask the same): each about 8 % of the window (many panels dim
// large bright areas), 4:3, far apart (centres at 25 % and 75 % of the 16:9 content width), above the middle
typedef struct { int x, y, w, h; } HdrCalRect;
void gfxhost__hdr_cal_cards(int win_w, int win_h, HdrCalRect out[2]);

// ---- between the threads
// what device.c put on screen (each HDR swapchain and value change; kind SDR after an SDR swapchain)
typedef struct {
    int kind;                       // GFXHOST_HDR_OUT_*
    char display[160];              // the displays.ini section
    bool have_cal;
    GfxhostHdrCal cal;              // this monitor's entry
    float os_peak, os_paper;        // the OS values (Linux: the monitor's EDID HDR block; 0 unknown)
    float os_black, os_avg;         // (the EDID's min and max frame-average luminance; 0 unknown)
    char os_src[8];                 // "edid", "" none
    GfxhostHdrValues vals;          // the values in effect and their sources (the menu's Now block)
    int32_t rows[4];                // the HDR rows (mode, peak, black, paper): a non-auto value overrides the calibration
} GfxhostHdrNow;
extern _Atomic int gfxhost__hdr_out_kind;   // the swapchain's kind: the Calibrate HDR row shows only while it is HDR
void gfxhost__hdr_now_set(const GfxhostHdrNow *n);
void gfxhost__hdr_now_get(GfxhostHdrNow *out);
// the pattern the encode pass draws (menu.c sets it at each change, device.c reads it when the generation moves)
typedef struct {
    int screen;                     // HDR_CAL_CLOSED: the normal encode
    float card[2], logo[2];         // screen 1: PQ signals (0..1) of each card's ground and its logo (0 black, 1 peak)
    float black_nits, peak_nits, paper_nits;   // the candidates (screen 2 previews with them)
} GfxhostHdrCalPattern;
void gfxhost__hdr_cal_pattern(const GfxhostHdrCalState *s, GfxhostHdrCalPattern *out);
void gfxhost__hdr_cal_publish(const GfxhostHdrCalPattern *p);   // (also after a save: device.c re-reads displays.ini)
uint32_t gfxhost__hdr_cal_gen(void);
void gfxhost__hdr_cal_get(GfxhostHdrCalPattern *out);
void gfxhost__hdr_cal_test_reset(void);
