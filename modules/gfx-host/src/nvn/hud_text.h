// The debug HUD's pure part (NXGLUE_HUD=off|fps|frametime|full): the smoothing window, the per-frame tables and the
// text lines. No Vulkan and no globals but the level and size (gfxhost__hud_mode / gfxhost__hud_size, also the menu's), so
// tests/core/t_core_hud.c can drive it with made-up numbers. The Vulkan side is vulkan/hud.c, the OS readings (thread CPU
// clocks, sysfs) hud_sys.c.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { HUD_OFF = 0, HUD_FPS = 1, HUD_FRAMETIME = 2, HUD_FULL = 3 };
enum { HUD_SMALL = 0, HUD_MEDIUM = 1, HUD_LARGE = 2 };

// "off" / "0" / "" -> HUD_OFF, "fps" / "1" -> HUD_FPS, "frametime" / "2" -> HUD_FRAMETIME, "full" / "3" / "on" -> HUD_FULL;
// anything else: -1
int gfxhost__hud_parse(const char *s);
// "small" / "medium" / "large" (also 0 / 1 / 2, and "" -> small); anything else: -1
int gfxhost__hud_size_parse(const char *s);
// The HUD's corner of the window (NXGLUE_HUD_CORNER): bit 0 right, bit 1 bottom (the toast stack's bits, mirrored
// for the bottom: gfxhost_toast.h's TOP is its own bit). -1 until read; the menu's row and the settings item set it.
#define HUD_CORNER_TL 0
#define HUD_CORNER_TR 1
#define HUD_CORNER_BL 2
#define HUD_CORNER_BR 3
extern int gfxhost__hud_corner;
int gfxhost__hud_corner_parse(const char *s);   // top-left|top-right|bottom-left|bottom-right (or 0..3; unset / empty: top-left), -1 not known

// (the glyphs: ui_font.h, the overlay face)

// Counters that only go up (the renderer's statistics, folded so the 2 s log line's reset doesn't show: exec.c)
typedef struct {
    uint64_t draws, passes, flushes, upload_bytes, fbcopy, compiles;
    uint64_t pipes, pipe_hits;      // pipelines made, and those the cache had (feedback bit, or made in under 5 ms)
} HudCounters;

// One reading, at the end of one update interval
typedef struct {
    double t;                       // seconds
    uint64_t frames;                // presents so far
    HudCounters c;
    uint64_t tex_created, tex_live, tex_reused;   // reused: image heirs adopted so far (textures.c)
    int64_t gpu_ns;                 // GPU time so far (game + window submissions); -1: no GPU timer
    int64_t wait_ns;                // time threads waited on the GPU so far (vk_cum_wait_ns); -1: not known
    double rss_mb, heap_mb;         // -1: not known here
    double max_gap_ms;              // the longest present-to-present gap since the reading before
} HudSample;

// One frame (present to present), for the percentiles: its length and the CPU time the two threads used in it (-1: not known)
// gpu_ms: the GPU time of the frame, for the full HUD's graph (gfxhost__hud_frame_gpu; -1: not known)
typedef struct { double t, ms, game_ms, render_ms, gpu_ms; } HudFrame;

#define HUD_KEEP 3                  // readings kept: 3 at 0.5 s apart = a window of 1 s
#define HUD_FRAMES 512              // frames kept (a second of frames up to 512 fps)
typedef struct {
    HudSample s[HUD_KEEP];
    int n;
    double prev_present;            // seconds of the last present; 0: none yet
    double gap_max_ms;              // the longest gap since the last reading
    int64_t prev_game_ns, prev_render_ns;   // the CPU clocks at the last present (-1: none)
    HudFrame f[HUD_FRAMES];         // a ring: the newest at (nf - 1) % HUD_FRAMES
    uint64_t nf;
} Hud;

// A present at `now` (seconds): the gap to the one before goes into the max and the frame ring; game_ns / render_ns are
// the two threads' CPU clocks now (ns, -1: not known: that frame has no CPU time)
void gfxhost__hud_frame(Hud *h, double now, int64_t game_ns, int64_t render_ns);
// The GPU ms of the newest frame (the full HUD's graph: its second trace); < 0: not known
void gfxhost__hud_frame_gpu(Hud *h, double gpu_ms);
// A reading (call about every 0.5 s). Fills `max_gap_ms` itself from the frames noted since the last one.
void gfxhost__hud_reading(Hud *h, HudSample s);

enum { HUD_BOUND_NONE = 0, HUD_BOUND_CPU, HUD_BOUND_GPU };
typedef struct { double avg, p99, max; } HudStat;   // one unit per stat; < 0: blank (not known)

typedef struct {
    bool ok;                        // false until two readings exist
    double fps, avg_ms, max_ms, span_s;
    double p99_ms;                  // the 99th percentile frame time (nearest rank) over the window's frames; < 0: none
    double fps_low;                 // the 1% low: 1000 / p99_ms; < 0: none
    HudStat game, render;           // CPU ms per frame of the guest's main thread and of the present thread (< 0: blank)
    double gpu_ms;                  // per frame; < 0: not available
    double wait_ms;                 // per frame: time waited on the GPU; < 0: not known
    int bound;                      // HUD_BOUND_*
    double draws_f, passes_f, flushes_f;     // per frame
    double upload_mbs, fbcopy_s, compile_s, tex_created_s, tex_reused_s;
    double rss_mb, heap_mb;
    uint64_t tex_live;
    double pipes, pipe_hit_pct;     // pipelines made so far, and the cache's share of them (< 0: none made yet)
} HudView;
// The window's numbers: the newest reading against the oldest kept (about 1 s back)
HudView gfxhost__hud_view(const Hud *h);

// What `full` shows beside the window's numbers (not smoothed: read once a second; -1 / "": blank)
typedef struct {
    int render_w, render_h, out_w, out_h;
    int drs, scaler;                // 1 on, 0 off, -1 not known
    char driver[56];                // driver name, version and device
    double cpu_ghz, gpu_mhz, temp_c;   // cpu_ghz: the clock of the CPU the game thread last ran on (else the fastest core's)
    double ram_total_mb, vram_total_mb;   // system memory; the Vulkan heaps' size (-1: not known)
} HudInfo;

#define HUD_LINE_MAX 64             // columns in a line (the pipeline takes 64 characters)
#define HUD_LINES 16
// The text for `level`: returns the line count; lines are at most 62 characters (the box adds a blank column each side: 64).
//  fps: one line "60.0 fps".
//  frametime: a header and rows fps / frame ms / game ms / render ms / GPU ms with columns avg, p99, max:
//    label 13 characters, then three value fields of 7 characters, right-aligned; one decimal; a blank field is 7 spaces.
//    The fps row's p99 column is the 1% low (labelled "fps (1%lo)"); its max column is blank. GPU ms has only an avg.
//    The row that limits the frame rate has " (B)" after its label ("GPU ms (B)"; for CPU-bound "game ms (B)" or "render ms (B)", the busier
//    thread); no row when nothing is near the frame time. The label column is fixed, so the box width does not change.
//  full: that table, then key/value rows in three columns (label 11, value field 7, gap 2), then a text row for the
//    resolutions and one for the driver. `info` may be NULL (the rows with it are left out).
int gfxhost__hud_lines(const HudView *v, const HudInfo *info, int level, char lines[HUD_LINES][HUD_LINE_MAX]);

// The integer text scale for an output `height` pixels high: height / 360, at least 1 (720p: 2, 1080p: 3, 1440p: 4): the menu's
int gfxhost__hud_scale(uint32_t height);
// The overlay's font ladder, see hud_text.c: a rung is a pixel face and its whole scale (s2 in half steps,
// always even). Output height -> base rung by the nearest capital height (height / 150): Tiny5 1x up to 720p, m5x7 1x at 1080p,
// Pixel Operator 16 1x at 1440p, m5x7 2x at 4K (5th rung Pixel Operator 16 2x); `size` (HUD_SMALL..LARGE) steps up 0..2 rungs, beyond the top the top font at
// the next whole scale.
#define HUD_LADDER_N 5
typedef struct { int face, s2; } HudRung;
int gfxhost__hud_rung_base(uint32_t height);   // the base rung's index, 0..HUD_LADDER_N - 1
HudRung gfxhost__hud_rung_at(int step);        // a rung by index (steps past the last: the top font at the next scales)
HudRung gfxhost__hud_rung(uint32_t height, int size);

// ---- the frame-time graph: right of the timing rows (header .. GPU ms), inside the box, as tall as those six rows (less
// a few pixels of padding). Four lines, one a series: frame ms (present to present; a segment is in the warning colour
// where the frame was a spike), game ms, render ms and GPU ms, in the colours the table's row labels carry (the key). The
// 16.7 and 33.3 ms limits are dashed lines with their ms written small on the graph. The full level draws it; so does
// frametime when HUD_GRAPH_FRAMETIME is 1 (the owner's try: set it to 0 to drop it there; the box is wider by
// HUD_GRAPH_FT_COLS cells then). The levels go 0..HUD_GRAPH_TOP_MS (a longer frame sits on the top; the top is automatic, see gfxhost__hud_graph_step); no fps on it.
#define HUD_GRAPH_FRAMETIME 1
#define HUD_GRAPH_FT_COLS 24        // frametime's graph width, in cells
#define HUD_GRAPH_MAX 240           // points at most (the frame ring above holds more)
#define HUD_GRAPH_TOP_MS 50.0
#define HUD_GRAPH_SPIKE 1.5         // a frame longer than 1.5 x the window's average frame time is a spike
#define HUD_GRAPH_COL 36            // box columns: the table is 1..34; the graph from 36 to the last column but one
#define HUD_GRAPH_PAD 3             // text-scale pixels between the graph's bottom and the row under it
// Series, in the order of the arrays below and of the table's rows 3..6
enum { HUD_S_FRAME = 0, HUD_S_GAME, HUD_S_RENDER, HUD_S_GPU, HUD_S_N };
// Where it goes, in pixels from the box's top-left, for a box `ncols` cells wide at text scale `s2` half steps (a cell is 8 x 9
// times s2 / 2): x, y, w, h the graph's area (rows 1..6, the header row's top to the GPU row's bottom less the padding),
// `bar_w` = (s2 + 1) / 2 pixels a point, `n` points (at most HUD_GRAPH_MAX). false: the box is too narrow (under 8 columns).
typedef struct { int x, y, w, h, n, bar_w; } HudGraphPlace;
bool gfxhost__hud_graph_place(int ncols, int face, int s2, HudGraphPlace *g);  // (the overlay face and its scale in half steps)
// The y of `ms` in a graph `h` pixels high, from its top: 0 ms at h, HUD_GRAPH_TOP_MS and over at 0
int gfxhost__hud_graph_y(double ms, int h, double top_ms);
// A point's byte: the level 1..127 of `ms` against HUD_GRAPH_TOP_MS (127 = the top or more), 0 = not known (ms < 0); bit 7
// set for a spike (when avg_ms > 0: ms > HUD_GRAPH_SPIKE x avg_ms; avg_ms <= 0: never)
uint8_t gfxhost__hud_graph_byte(double ms, double avg_ms, double top_ms);
// The newest `n` (at most HUD_GRAPH_MAX) frames as bytes, oldest first, into out[HUD_S_N]: the frame ms (spike bits
// against avg_ms), game ms, render ms and GPU ms (no spike bits; 0 where not known); returns how many frames there were
// (<= n). No allocation.
int gfxhost__hud_graph_bytes(const Hud *h, int n, double avg_ms, double top_ms, uint8_t *out[HUD_S_N]);
// The vertical scale is automatic: the top (ms) is the smallest of 20, 25, 33.3, 50, 100, 200 that holds a p99 of `p99_ms`
// (the caller keeps it from jumping: it rises at once and falls after a few seconds); HUD_GRAPH_TOP_MS is the default
double gfxhost__hud_graph_step(double p99_ms);
// The p99 of the frame ms over the newest `n` frames (stack only); -1 when there are none
double gfxhost__hud_graph_p99(const Hud *h, int n);
// ---- overlay v3 (owner 11-18, research/ui-style-20261118.md "Overlay v3"; the mock art/ui-style/scripts/overlay_v3.py):
// the frametime (compact) and full levels as panels: a plate, a frame ring with titles cut into its border, a tight
// fps / ms table, a one-colour frame-time graph (full height = 2 x the frame budget, a dashed budget line at mid-height) and
// 10-segment meters for load and memory. Laid out here, on the CPU, into a fixed list of items (no heap); vulkan/hud.c
// draws the list. Everything is in units of the face's pixel `t` (its whole scale), cell `cw` (the grid cell + t: Tiny5 6 at
// 1x) and row `p` (ui_font.h), so x1 / x2 / x3 are the same picture. Full: frame panel on top, load + mem below it, both
// rows the same width (a solver picks the two meter pitches, at least HUD_OV_PITCH_MIN t, owner 11-18: 5). Compact: three
// panels in one column, the table sets the width.
#define HUD_OV_PITCH_MIN 5          // the full overlay's meter pitch, at least (in t); segment = pitch - t lit, t gap
#define HUD_OV_GRAPH_PCT 51         // fit check: the full graph at most this % of the frame panel's inner width (40-50 in the
                                    // mock; pitch 5 puts it at 50.0-50.2 %)
#define HUD_OV_ITEMS 96
#define HUD_OV_TEXT 24
enum { HUD_OV_FULL = 0, HUD_OV_COMPACT = 1 };
enum { HUD_OV_PLATE = 0, HUD_OV_RING, HUD_OV_TICK, HUD_OV_TEXT_I, HUD_OV_METER, HUD_OV_GRAPH };
enum { HUD_OC_TXT = 0, HUD_OC_DIM, HUD_OC_FRAME, HUD_OC_LOAD, HUD_OC_MEM, HUD_OC_N };   // colour roles (the theme's)
typedef struct {
    uint8_t kind, col;
    int16_t x, y, w, h;             // pixels from the overlay's top-left (its plates' bounding box)
    int16_t a, b;                   // PLATE: radius; RING: radius, thickness; METER: pitch (px), lit segments (of 10);
                                    // GRAPH: bar width, quantum (t)
    int16_t c;                      // RING: its cuts, cut[c & 255] and the (c >> 8) after it
    char s[HUD_OV_TEXT];            // TEXT
} HudOvItem;
typedef struct { int16_t x0, x1, top; } HudOvCut;   // a gap in a ring's top (top 1) or bottom border, ring-relative x
typedef struct {
    int w, h;                       // the whole overlay, plate edge to plate edge
    int n, ncut;
    HudOvItem it[HUD_OV_ITEMS];
    HudOvCut cut[16];
    int issues;                     // fit check: texts outside their frame, touching texts, rows not filling, graph share
    char issue[160];                // the first issue's text
    // geometry, for the tests and the log
    int t, cw, p, frame_w, load_w, mem_w, gap, graph_w, table_w, meter_load, meter_mem, pitch_load, pitch_mem, left_load, left_mem;
} HudOvList;
// What the overlay shows (strings already formatted where the panel takes them as they are)
typedef struct {
    const HudView *v;
    int out_h;                      // the output height (the "1080p" cut-in)
    const char *driver;             // short driver name (gfxhost__hud_ov_driver)
    double cpu_pct, gpu_pct;        // 0..100, < 0 not known
    double cpu_ghz, gpu_mhz, temp_c;
    double rss_mb, ram_mb, vram_mb, vram_total_mb;
    double tex_live, upload_mbs;
    double budget_ms;               // the frame budget (gfxhost__hud_budget_ms); the graph's top is twice it
    double span_s;                  // the graph's time span; < 0 not known
} HudOvIn;
// Lays the overlay out for the face at s2 (half steps, even for the pixel faces); `in` NULL: the worst-case strings only
// (the sizes table, the fit check). Returns the issue count. No allocation.
int gfxhost__hud_ov_layout(int mode, int face, int s2, const HudOvIn *in, HudOvList *out);
// The frame budget for the graph: 1000/60 ms, or 1000/30 (1000/20) when the window's average frame time is over 1.25 x the
// one below (a 30 fps game sits on the line); avg_ms <= 0: 1000/60
double gfxhost__hud_budget_ms(double avg_ms);
// The driver for the bottom cut-in: the driver's name and the device without the Mesa / driver version ("RADV RENOIR",
// "Turnip Adreno 643", "Mali-G610"): drops version-looking words (a digit after a letter-free start: "26.0.3", "v1.r38p1")
// and "Mesa"; at most cap - 1 bytes
void gfxhost__hud_ov_driver(const char *name, const char *info, const char *device, char *out, int cap);
// "803M/16G": used MB and the total (G when >= 1024 MB); "-" when used < 0
void gfxhost__hud_ov_mem(double used_mb, double total_mb, char *out, int cap);

// Where the whole seconds of wall time fall in the newest `k` points (as gfxhost__hud_graph_bytes gave them): the index
// (1..k-1) of each point that is in a later second than the one before it, into out[max]; returns how many. No allocation.
int gfxhost__hud_graph_secs(const Hud *h, int k, uint8_t *out, int max);
