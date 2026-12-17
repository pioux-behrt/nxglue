// The debug HUD (NXGLUE_HUD=off|fps|frametime|full, default off; NXGLUE_HUD_SIZE=small|medium|large): text in the window's top-left
// corner, drawn in the present path after the game image and before the port's overlay. fps: one line "60.0 fps"; frametime: a
// table avg / p99 / max of frame, game-thread, render-thread and GPU ms; full: that and the renderer's counters per frame / second,
// memory, texture counts, resolutions, driver, clocks and temperature.
// Off it costs one branch in the present and nothing else: no pipeline, no readings. The numbers and the lines are
// hud_text.c's (tested without a GPU); this file reads the counters, makes the pipeline and records the draws.
// One pipeline, no buffers: a line is one draw of 6 vertices per character, and the line's characters, colours, place and
// cell size are push constants (112 bytes). The vertex shader makes the cell's corners from gl_VertexIndex, the fragment
// shader reads the glyph's coverage from its face's atlas (ui_font.h: Tiny5, Inconsolata, Barlow, baked on the CPU at the
// first use of a face and scale, one small R8 image and descriptor set each) and blends the text colour over the cell's
// background. Vulkan 1.2 features only.
// full (and frametime, HUD_GRAPH_FRAMETIME) also draws a frame-time graph right of the timing rows, inside the box (hud_text.h: place, levels, spikes): a
// second pipeline with the same layout and push constants, one quad per bar, 64 bars a draw (a byte each), no buffers.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../adaptive.h"
#include "../nvn.h"
#include "vk.h"
#include "record.h"
#include "../hud_text.h"
#include "../hud_sys.h"
#include "../rqueue.h"
#include "../output_scale.h"
#include "../host.h"
#include <math.h>
#include "hud_draw.h"
#include "../menu.h"
#include "../toast.h"
#include "../i18n.h"
#include "../hdr_cal.h"

extern int gfxhost__hud_size;  // (hud_text.c)
extern int gfxhost__hud_corner;  // (hud_text.c; -1: not read yet)
// The box the HUD drew at the last present (the toasts keep clear of it when they share its corner): its corner, size in
// pixels (valid while the HUD is on: gfxhost__hud_mode > 0; the toasts draw after it in the same present)
static struct { int corner, w, h; } hud_placed = {-1, 0, 0};
extern int gfxhost__hud_mode;  // (hud_text.c; -1: not read yet. device.c's one branch: `if (gfxhost__hud_mode) gfxhost__hud_draw(cb)`)

void gfxhost__hud_counters(HudCounters *out);                                   // exec.c
uint64_t vk_cum_wait_ns(void);                                                  // exec.c
void vk_tex_heir_stats(uint64_t *parked, uint64_t *adopted);                    // textures.c
uint64_t gfxhost__tex_life_created(void);                                       // objects.c
void gfxhost__tex_life_stats(uint64_t *live, uint64_t *copies, uint64_t *zombies, uint64_t *zombie_bytes);  // objects.c
bool vk_gpu_split_ns(uint64_t out[4]);                                          // exec.c
void vk_hud_vertex_bind(VkCommandBuffer cb);                                    // exec.c (fullscreen_vertex_bind)

#define HUD_INTERVAL 0.5   // seconds between readings: the text changes twice a second

typedef struct {
    float origin[2], fb[2];
    uint32_t ncols, scale, fg, bg;
    uint32_t ch[16];       // 64 characters, 4 a word, the first in the low byte
    uint32_t cell;         // text: the atlas cell, width | height << 16 (pixels at 1x of `scale`)
    uint32_t pad_[3];
} HudPC;
_Static_assert(sizeof(HudPC) == 112, "push constants");

// (the character is picked with constant indices, not pc.ch[cell >> 2]: RADV took that index as the same for a whole wave,
// so every cell of a wave showed the word of the wave's first cell)
static const char *hud_vs =
    "#version 450\n"
    "layout(push_constant) uniform PC { vec2 origin; vec2 fb; uint ncols; uint scale; uint fg; uint bg; uint ch[16]; uint cell; } pc;\n"
    "layout(location = 0) out vec2 v_loc;\n"
    "layout(location = 1) flat out uint v_ch;\n"
    "void main() {\n"
    "  uint cell = uint(gl_VertexIndex) / 6u, k = uint(gl_VertexIndex) % 6u;\n"
    "  vec2 c = vec2(float(k == 1u || k == 3u || k == 4u), float(k == 2u || k == 4u || k == 5u));\n"
    "  vec2 cs = vec2(float(pc.cell & 65535u), float(pc.cell >> 16));\n"
    "  float s = float(pc.scale);\n"
    "  vec2 px = pc.origin + vec2((float(cell) + c.x) * cs.x * s, c.y * cs.y * s);\n"
    "  px = floor(px + 0.5);  // whole pixels\n"
    "  gl_Position = vec4(px / pc.fb * 2.0 - 1.0, 0.0, 1.0);\n"
    "  v_loc = c * cs;\n"
    "  uint wi = cell >> 2u, w = 0u;\n"
    "  for (uint i = 0u; i < 16u; i++) w = (i == wi) ? pc.ch[i] : w;\n"
    "  v_ch = (w >> ((cell & 3u) * 8u)) & 255u;\n"
    "}\n";

// the glyph's coverage from the atlas (16 cells a row), the text colour over the cell's background (both may be translucent)
static const char *hud_fs =
    "#version 450\n"
    "layout(push_constant) uniform PC { vec2 origin; vec2 fb; uint ncols; uint scale; uint fg; uint bg; uint ch[16]; uint cell; } pc;\n"
    "layout(set = 0, binding = 0) uniform sampler2D atlas;\n"
    "layout(location = 0) in vec2 v_loc;\n"
    "layout(location = 1) flat in uint v_ch;\n"
    "layout(location = 0) out vec4 o;\n"
    "vec4 unp(uint c) { return vec4(float(c & 255u), float((c >> 8) & 255u), float((c >> 16) & 255u), float(c >> 24)) / 255.0; }\n"
    "void main() {\n"
    "  ivec2 cs = ivec2(int(pc.cell & 65535u), int(pc.cell >> 16));\n"
    "  uint g = v_ch;  // (the atlas slot: ASCII its own code, other codepoints cached, ui_font.h)\n"
    "  ivec2 at = ivec2(int(g % 16u), int(g / 16u)) * cs + clamp(ivec2(v_loc), ivec2(0), cs - 1);\n"
    "  float a = texelFetch(atlas, at, 0).r;\n"
    "  vec4 f = unp(pc.fg), b = unp(pc.bg);\n"
    "  float fa = f.a * a, A = fa + b.a * (1.0 - fa);\n"
    "  if (A <= 0.0) discard;\n"
    "  o = vec4((f.rgb * fa + b.rgb * b.a * (1.0 - fa)) / A, A);\n"
    "}\n";

// The graph's shaders: the same push-constant block, read as the graph's origin and the window; `ncols` = the line's
// colour (ABGR), `bw` a point's width in pixels (mode 2: the dashes' width), `mode` 1 a line / 2 a dashed horizontal
// line, `gh` the graph's height in pixels, `ch` a byte a point (gfxhost__hud_graph_byte: level 1..127, bit 7 a spike, 0
// nothing). A line's cell joins the cell before's level to its own (so a draw's cell 0 only carries the level before).
// Line thickness: gh / 45 = about the text scale. (The byte is picked with constant indices, as in hud_vs.)
static const char *graph_vs =
    "#version 450\n"
    "layout(push_constant) uniform PC { vec2 origin; vec2 fb; uint col; uint bw; uint mode; uint gh; uint ch[16]; } pc;\n"
    "layout(location = 0) flat out uint v_b;\n"
    "uint byte_at(uint i) { uint wi = i >> 2u, w = 0u; for (uint j = 0u; j < 16u; j++) w = (j == wi) ? pc.ch[j] : w; return (w >> ((i & 3u) * 8u)) & 255u; }\n"
    "void main() {\n"
    "  uint cell = uint(gl_VertexIndex) / 6u, k = uint(gl_VertexIndex) % 6u;\n"
    "  vec2 c = vec2(float(k == 1u || k == 3u || k == 4u), float(k == 2u || k == 4u || k == 5u));\n"
    "  float H = float(pc.gh), bw = float(pc.bw), t = max(1.0, floor(H / 45.0));\n"
    "  uint b = byte_at(cell);\n"
    "  v_b = b;\n"
    "  float lv = floor(float(b & 127u) / 127.0 * H + 0.5);\n"
    "  float x0 = float(cell) * bw, x1 = x0 + bw, y0, y1;\n"
    "  float q = max(1.0, floor(bw * 0.5)), mid = H - floor(H / 2.0 / q + 0.5) * q;\n"
    "  float hv = min(H, max(q, floor(lv / q + 0.5) * q));\n"
    "  if (pc.mode == 4u) {\n"
    "    y0 = H - hv; y1 = H;\n"
    "  } else if (pc.mode == 5u) {\n"
    "    y0 = mid; y1 = mid + q; v_b = (b != 0u && H - hv <= mid) ? 1u : 0u;\n"
    "  } else if (pc.mode == 3u) {\n"
    "    x0 = float(b) * bw; x1 = x0 + 1.0; y0 = 0.0; y1 = H;\n"
    "  } else if (pc.mode == 1u) {\n"
    "    uint p = cell > 0u ? byte_at(cell - 1u) & 127u : 0u;\n"
    "    float lp = p != 0u ? floor(float(p) / 127.0 * H + 0.5) : lv;\n"
    "    y0 = H - max(lv, lp) - floor(0.5 * t); y1 = H - min(lv, lp) + t - floor(0.5 * t);\n"
    "  } else {\n"
    "    x0 = 0.0; x1 = bw; y0 = H - lv - floor(0.5 * t); y1 = y0 + t;\n"
    "  }\n"
    "  if (b == 0u && pc.mode != 5u) x1 = x0;\n"
    "  y0 = clamp(y0, 0.0, H); y1 = clamp(y1, 0.0, H);\n"
    "  vec2 px = pc.origin + vec2(mix(x0, x1, c.x), mix(y0, y1, c.y));\n"
    "  gl_Position = vec4(px / pc.fb * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
static const char *graph_fs =
    "#version 450\n"
    "layout(push_constant) uniform PC { vec2 origin; vec2 fb; uint col; uint bw; uint mode; uint gh; uint ch[16]; } pc;\n"
    "layout(location = 0) flat in uint v_b;\n"
    "layout(location = 0) out vec4 o;\n"
    "void main() {\n"
    "  uint c = pc.col;\n"
    "  if (pc.mode == 5u) {  // overlay v3's budget line: dashes 2q on, 2q off; over a bar it darkens the bar 45 % toward the plate, over the plate the bar colour at 50 %\n"
    "    float q = max(1.0, floor(float(pc.bw) * 0.5));\n"
    "    if (mod(floor(gl_FragCoord.x), 4.0 * q) >= 2.0 * q) discard;\n"
    "    vec3 bc = vec3(float(c & 255u), float((c >> 8) & 255u), float((c >> 16) & 255u)) / 255.0;\n"
    "    o = v_b != 0u ? vec4(mix(bc, vec3(0.0784, 0.0941, 0.1216), 0.45), 1.0) : vec4(bc, 0.5);\n"
    "    return;\n"
    "  }\n"
    "  if (pc.mode == 3u) {  // the seconds: faint, dashed (down the line)\n"
    "    if (mod(floor(gl_FragCoord.y / 3.0), 2.0) > 0.5) discard;\n"
    "  } else if (pc.mode == 2u) {  // dashes: 4 on, 3 off (in line widths)\n"
    "    float t = max(1.0, floor(float(pc.gh) / 45.0));\n"
    "    if (mod(floor(gl_FragCoord.x / (3.0 * t)), 2.0) > 0.5) discard;\n"
    "  } else if (pc.mode == 1u && (v_b & 128u) != 0u) c = 0xFF2E40FFu;  // a spike: the warning colour\n"
    "  o = vec4(float(c & 255u), float((c >> 8) & 255u), float((c >> 16) & 255u), float(c >> 24)) / 255.0;\n"
    "}\n";
// the table's row labels and the lines they key (ABGR); the limits' lines and text in grey. Four colours that stay apart on
// the dim box and on a bright scene: green, orange, magenta, cyan (the spike red is another).
#define GRAPH_COL_FRAME  0xFF59E659u
#define GRAPH_COL_GAME   0xFF2DA6FFu
#define GRAPH_COL_RENDER 0xFFF566F0u
#define GRAPH_COL_GPU    0xFFFFCC4Du
#define GRAPH_COL_LIMIT  0xFFD8D8D8u
#define GRAPH_COL_SECOND 0xFF5C5C5Cu   // the 1 s lines: faint


// The screen view's rectangles (gfxhost__rect_draw): the same push-constant block, read as the rect's origin, the
// window, its width (`ncols`) and height (`scale`) in pixels and its colour (`fg`, ABGR); one quad, no buffers.
static const char *rect_vs =
    "#version 450\n"
    "layout(push_constant) uniform PC { vec2 origin; vec2 fb; uint w; uint h; uint fg; uint bg; uint ch[16]; } pc;\n"
    "void main() {\n"
    "  uint k = uint(gl_VertexIndex) % 6u;\n"
    "  vec2 c = vec2(float(k == 1u || k == 3u || k == 4u), float(k == 2u || k == 4u || k == 5u));\n"
    "  vec2 px = pc.origin + c * vec2(float(pc.w), float(pc.h));\n"
    "  gl_Position = vec4(px / pc.fb * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
// Overlay v3 (hud_text.h HUD_OV_*): `bg` 0 is the plain rectangle; else its low byte a corner radius and the next a ring
// thickness (bg & 0xFFFF: a rounded plate, or a ring with up to 8 cuts in ch[0..7]: x0 | x1 << 15 | top << 30 | 1 << 31, in
// the rect's pixels), or (bg >> 16) a meter's segment pitch: 10 segments, ch[0] lit, ch[1] the gap, ch[2] the unlit colour.
// Coverage as the mock's (art/ui-style/scripts/style.py sdf): 0.5 - d at the pixel centre.
static const char *rect_fs =
    "#version 450\n"
    "layout(push_constant) uniform PC { vec2 origin; vec2 fb; uint w; uint h; uint fg; uint bg; uint ch[16]; } pc;\n"
    "layout(location = 0) out vec4 o;\n"
    "vec4 unp(uint c) { return vec4(float(c & 255u), float((c >> 8) & 255u), float((c >> 16) & 255u), float(c >> 24)) / 255.0; }\n"
    "void main() {\n"
    "  vec4 col = unp(pc.fg);\n"
    "  float cov = 1.0;\n"
    "  vec2 p = gl_FragCoord.xy - pc.origin, sz = vec2(float(pc.w), float(pc.h));\n"
    "  uint R = pc.bg & 255u, T = (pc.bg >> 8) & 255u, P = (pc.bg >> 16) & 255u;\n"
    "  if (P > 0u) {\n"
    "    float i = floor(p.x / float(P));\n"
    "    if (p.x - i * float(P) >= float(P) - float(pc.ch[1])) discard;\n"
    "    if (i >= float(pc.ch[0])) col = unp(pc.ch[2]);\n"
    "  } else if (R > 0u || T > 0u) {\n"
    "    vec2 c = sz * 0.5, q = abs(p - c) - (c - float(R));\n"
    "    float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - float(R);\n"
    "    cov = clamp(0.5 - d, 0.0, 1.0);\n"
    "    if (T > 0u) {\n"
    "      cov *= clamp(0.5 + d + float(T), 0.0, 1.0);\n"
    "      for (int k = 0; k < 8; k++) {\n"
    "        uint e = pc.ch[k];\n"
    "        if ((e >> 31) == 0u) continue;\n"
    "        float x0 = float(e & 32767u), x1 = float((e >> 15) & 32767u);\n"
    "        bool top = ((e >> 30) & 1u) != 0u;\n"
    "        bool band = top ? (p.y > -1.0 && p.y < float(T) + 1.0) : (p.y > sz.y - float(T) - 1.0 && p.y < sz.y + 1.0);\n"
    "        if (band && p.x > x0 && p.x < x1) cov = 0.0;\n"
    "      }\n"
    "    }\n"
    "  }\n"
    "  if (cov <= 0.0) discard;\n"
    "  o = vec4(col.rgb, col.a * cov);\n"
    "}\n";

static bool hud_failed, graph_failed, rect_failed;
static VkPipeline hud_pipe, graph_pipe, rect_pipe;
static VkPipelineLayout hud_layout;
static VkDescriptorSetLayout atlas_dsl;   // (the text pipeline's one set: its face's atlas; the graph and rects bind none)
static VkDescriptorPool atlas_pool;
static VkSampler atlas_smp;
static VkFormat hud_fmt, graph_fmt, rect_fmt;
enum { PIPE_TEXT = 0, PIPE_GRAPH = 1, PIPE_RECT = 2 };

// The text pipeline (PIPE_TEXT), the graph's or the rectangles', into the window image's format: one layout, the same state
static bool hud_make_pipeline(VkFormat fmt, int kind) {
    bool graph = kind == PIPE_GRAPH;
    if (!hud_layout) {
        VkDescriptorSetLayoutBinding sb = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = VKI(DescriptorSetLayoutCreateInfo, .bindingCount = 1, .pBindings = &sb);
        if (!atlas_dsl && vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &atlas_dsl) != VK_SUCCESS) { atlas_dsl = VK_NULL_HANDLE; return false; }
        VkPushConstantRange r = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(HudPC)};
        VkPipelineLayoutCreateInfo ci = VKI(PipelineLayoutCreateInfo, .pushConstantRangeCount = 1,
                                         .pPushConstantRanges = &r, .setLayoutCount = 1, .pSetLayouts = &atlas_dsl);
        if (vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &hud_layout) != VK_SUCCESS) { hud_layout = VK_NULL_HANDLE; return false; }
    }
    VkShaderModule vs, fs;
    if (kind == PIPE_RECT) {
        vs = vk_compile_glsl(rect_vs, STAGE_VERTEX, "hudrect.vert"), fs = vk_compile_glsl(rect_fs, STAGE_FRAGMENT, "hudrect.frag");
    } else if (graph) {
        vs = vk_compile_glsl(graph_vs, STAGE_VERTEX, "hudgraph.vert"), fs = vk_compile_glsl(graph_fs, STAGE_FRAGMENT, "hudgraph.frag");
    } else {
        vs = vk_compile_glsl(hud_vs, STAGE_VERTEX, "hud.vert"), fs = vk_compile_glsl(hud_fs, STAGE_FRAGMENT, "hud.frag");
    }
    if (!vs || !fs) return false;
    VkPipelineColorBlendAttachmentState cba = {.blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
                                               .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
                                               .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                               .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xF};
    VkFsPipe fp = {.dev = g_vk.dev, .pcache = g_vk.pcache, .vids = g_vk.vids, .vs = vs, .fs = fs, .layout = hud_layout, .fmt = fmt,
                   .ncolor = 1, .cba = &cba};
    VkPipeline p;
    if (vk_fs_pipeline(&fp, &p) != VK_SUCCESS) return false;
    // (a pipeline for an older swapchain format is left to the device's destroy: it may still be in flight)
    if (kind == PIPE_RECT) rect_pipe = p, rect_fmt = fmt;
    else if (graph) graph_pipe = p, graph_fmt = fmt;
    else hud_pipe = p, hud_fmt = fmt;
    return true;
}

// ---- readings
static double mb_rss(void) {
#ifdef __linux__
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return -1;
    unsigned long total = 0, res = 0;
    int n = fscanf(f, "%lu %lu", &total, &res);
    fclose(f);
    return n == 2 ? (double)res * (double)sysconf(_SC_PAGESIZE) / 1048576.0 : -1;
#else
    return -1;
#endif
}
static double mb_heap(void) {  // every Vulkan heap's usage (VK_EXT_memory_budget through VMA): on an integrated GPU, system memory
    if (!g_vk.vma) return -1;
    const VkPhysicalDeviceMemoryProperties *mp;
    vmaGetMemoryProperties(g_vk.vma, &mp);
    VmaBudget bud[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(g_vk.vma, bud);
    uint64_t use = 0;
    for (uint32_t i = 0; i < mp->memoryHeapCount; i++) use += bud[i].usage;
    return (double)use / 1048576.0;
}

static Hud hud;
static double graph_avg_ms;  // the window's average frame time at the last reading (the spike threshold); 0: none yet
static double hud_next;
static uint64_t hud_frames;
static char hud_row[HUD_LINES + 2][HUD_LINE_MAX + 1];  // the rows as drawn: padded, with a blank one above and below
static int hud_nrow, hud_ncol;
static bool hud_graph_on(void) { return gfxhost__hud_mode == HUD_FULL || (HUD_GRAPH_FRAMETIME && gfxhost__hud_mode == HUD_FRAMETIME); }

static const char *game_name;            // NXGLUE_HUD_GAME_THREAD: part of the game thread's name (default: the heaviest guest thread)
static int hud_render_w, hud_render_h, hud_drs = -1, hud_scaler = -1;  // set by hud_note_frame (device.c) every present
static char hud_driver[56];

static void hud_driver_init(void) {  // (the facts device.c read once into g_vk.dq: no driver query here)
    int k = snprintf(hud_driver, sizeof hud_driver, "%s %s", g_vk.dq.driver_name, g_vk.dq.driver_info);
    if (k > 0 && k < (int)sizeof hud_driver - 4) snprintf(hud_driver + k, sizeof hud_driver - (size_t)k, " / %s", g_vk.dq.name);
}

// device.c, every present: what the game image's size and the settings are now (only read for `full`)
void gfxhost__hud_note_frame(uint32_t tex_w, uint32_t tex_h, double sx, double sy) {
    if (gfxhost__hud_mode != HUD_FULL) return;
    hud_render_w = (int)lround(tex_w * sx), hud_render_h = (int)lround(tex_h * sy);  // (the guest texture is the game size; sx, sy the render scale)
    hud_drs = adaptive_scale_lever();   // (the render scale lever of Adaptive performance, adaptive.c)
    hud_scaler = (gfxhost__option(GFXHOST_OPT_UPSCALER) == GFXHOST_UPSCALE_FSR1 || gfxhost__option(GFXHOST_OPT_UPSCALER) == GFXHOST_UPSCALE_GSR1) && (g_vk.sc_extent.width > (uint32_t)hud_render_w + 1 || g_vk.sc_extent.height > (uint32_t)hud_render_h + 1);  // (FSR 1 / GSR 1 act on an upscale only: exec_present.c post_process)
}

// ---- overlay v3 (hud_text.h HUD_OV_*): the frametime level is the compact overlay, full the full one. The inputs are kept
// at each reading; the layout is redone when they change (twice a second) or the face / scale / window height does.
static HudView ov_v;
static HudOvIn ov_in;
static char ov_drv[40], ov_govs[256];
static bool ov_dirty = true;
static HudOvList ov_list;
static int ov_key[4] = {-1, -1, -1, -1};   // mode, face, s2, height of ov_list
static double mb_heap_total(void) {   // the Vulkan heaps' size, MB
    if (!g_vk.vma) return -1;
    const VkPhysicalDeviceMemoryProperties *mp;
    vmaGetMemoryProperties(g_vk.vma, &mp);
    double t = 0;
    for (uint32_t i = 0; i < mp->memoryHeapCount; i++) t += (double)mp->memoryHeaps[i].size;
    return t / 1048576.0;
}
static void ov_note(double now, const HudView *v, const HudInfo *info) {
    static double clocks_next;
    static HudInfo hi = {.cpu_ghz = -1, .gpu_mhz = -1, .temp_c = -1, .ram_total_mb = -1};
    if (info) hi = *info;
    else if (now >= clocks_next) {   // (compact: the clocks and the temperature too, once a second)
        clocks_next = now + 1.0;
        gfxhost__hud_sys_clocks(&hi);
    }
    {   // the governors, logged when they change (hud-clocks, owner 11-14: a bench on schedutil shows in its log)
        static double gov_next;
        if (now >= gov_next) {
            gov_next = now + 2.0;
            char g[256];
            int ng;
            gfxhost__hud_sys_govs(g, sizeof g, &ng);
            char sig[256], *o = sig;   // (the governors only: the clocks move every reading)
            for (const char *p = g; *p && o < sig + sizeof sig - 1; p++) if (!(*p >= '0' && *p <= '9') && *p != '.') *o++ = *p;
            *o = 0;
            static char last[256];
            if (ng && strcmp(sig, last)) snprintf(last, sizeof last, "%s", sig), snprintf(ov_govs, sizeof ov_govs, "%s", g), LOG("[hud] clocks: %s\n", g);
        }
    }
    if (!ov_drv[0]) gfxhost__hud_ov_driver(g_vk.dq.driver_name, g_vk.dq.driver_info, g_vk.dq.name, ov_drv, sizeof ov_drv);
    ov_v = *v;
    if (ov_v.heap_mb < 0) ov_v.heap_mb = mb_heap();
    double cpu = v->game.avg > v->render.avg ? v->game.avg : v->render.avg;
    ov_in = (HudOvIn){.v = &ov_v, .out_h = (int)g_vk.sc_extent.height, .driver = ov_drv,
                      .cpu_pct = v->ok && v->avg_ms > 0 && cpu >= 0 ? 100.0 * cpu / v->avg_ms : -1,
                      .gpu_pct = v->ok && v->avg_ms > 0 && v->gpu_ms >= 0 ? 100.0 * v->gpu_ms / v->avg_ms : -1,
                      .cpu_ghz = hi.cpu_ghz, .gpu_mhz = hi.gpu_mhz, .temp_c = hi.temp_c,
                      .rss_mb = v->rss_mb >= 0 ? v->rss_mb : mb_rss(), .ram_mb = hi.ram_total_mb, .vram_total_mb = mb_heap_total(),
                      .tex_live = (double)v->tex_live, .upload_mbs = v->ok ? v->upload_mbs : -1,
                      .budget_ms = gfxhost__hud_budget_ms(v->ok ? v->avg_ms : 0), .span_s = -1};
    ov_dirty = true;
}

static void hud_reading(double now) {
    HudSample s = {.t = now, .frames = hud_frames, .gpu_ns = -1};
    gfxhost__hud_counters(&s.c);
    uint64_t gpu[4], copies, zomb, zb;
    if (vk_gpu_split_ns(gpu)) s.gpu_ns = (int64_t)(gpu[0] + gpu[1]);
    s.tex_created = gfxhost__tex_life_created();
    gfxhost__tex_life_stats(&s.tex_live, &copies, &zomb, &zb);
    s.wait_ns = (int64_t)vk_cum_wait_ns();
    uint64_t parked;
    vk_tex_heir_stats(&parked, &s.tex_reused);
    s.rss_mb = gfxhost__hud_mode == HUD_FULL ? mb_rss() : -1;
    s.heap_mb = gfxhost__hud_mode == HUD_FULL ? mb_heap() : -1;
    gfxhost__hud_reading(&hud, s);
    if (gfxhost__hud_mode >= HUD_FRAMETIME && rq_on()) {
        static char last_game[32];
        gfxhost__hud_sys_pick_game(game_name);
        const char *gn = gfxhost__hud_sys_game_name();
        if (strcmp(gn, last_game)) snprintf(last_game, sizeof last_game, "%s", gn), LOG("[hud] game thread: \"%s\"\n", gn);
    }
    HudView v = gfxhost__hud_view(&hud);
    graph_avg_ms = v.ok ? v.avg_ms : 0;
    HudInfo *info = NULL;
    if (gfxhost__hud_mode == HUD_FULL) {
        static HudInfo hi;
        static double clocks_next;
        if (now >= clocks_next) clocks_next = now + 1.0, gfxhost__hud_sys_clocks(&hi);  // (sysfs: once a second)
        hi.out_w = (int)g_vk.sc_extent.width, hi.out_h = (int)g_vk.sc_extent.height;
        hi.render_w = hud_render_w, hi.render_h = hud_render_h, hi.drs = hud_drs, hi.scaler = hud_scaler;
        snprintf(hi.driver, sizeof hi.driver, "%s", hud_driver);
        info = &hi;
    }
    if (gfxhost__hud_mode >= HUD_FRAMETIME) ov_note(now, &v, info);
    char lines[HUD_LINES][HUD_LINE_MAX];
    int n = gfxhost__hud_lines(&v, info, gfxhost__hud_mode, lines);
    int w = 0;
    for (int i = 0; i < n; i++) if (gfxhost__utf8_len(lines[i]) > w) w = gfxhost__utf8_len(lines[i]);
    if (w > HUD_LINE_MAX - 2) w = HUD_LINE_MAX - 2;
    hud_ncol = w + 2;
    if (hud_graph_on() && gfxhost__hud_mode == HUD_FRAMETIME && hud_ncol < HUD_GRAPH_COL + 1 + HUD_GRAPH_FT_COLS) hud_ncol = HUD_GRAPH_COL + 1 + HUD_GRAPH_FT_COLS;  // (room for the graph)
    hud_nrow = n + 2;
    for (int r = 0; r < hud_nrow; r++) {
        memset(hud_row[r], ' ', (size_t)hud_ncol);
        hud_row[r][hud_ncol] = 0;
        if (r >= 1 && r <= n) memcpy(hud_row[r] + 1, lines[r - 1], strnlen(lines[r - 1], (size_t)w));
    }
}

static void hud_init(void) {
    const char *e = gfxhost__getenv("NXGLUE_HUD");
    int m = gfxhost__hud_parse(e);
    if (m < 0) {
        LOG("[hud] NXGLUE_HUD=%s is not off, fps, frametime or full: the HUD stays off\n", e);
        m = 0;
    }
    if (m) LOG("[hud] on: %s\n", m == HUD_FULL ? "full" : m == HUD_FRAMETIME ? "frametime" : "fps");
    gfxhost__hud_mode = m;
}

// ---- the atlases: one a face and bake scale (the overlay face: one for every scale), made at its first draw. The
// upload is recorded in the frame's command buffer between a suspend and a resume of the window's rendering (as the HUD
// layers' uploads): the HUD, the menu, the toasts and the screen view all draw inside vk_frame_begin .. vk_frame_end.
// The staging buffer stays with the atlas (a few KB; freed with it). A glyph baked later (ui_font.h's glyph cache: a codepoint
// past ASCII on its first use) is copied in by atlas_flush before the draw that needs it, from a staging buffer of its own
// (kept until the atlas goes, at most ATLAS_OLD of them: then one wait for the device and all are freed).
#define ATLAS_MAX 12
#define ATLAS_OLD 16
typedef struct { int face, s2, cw, rh; UiAtlas u; VkImage img; VmaAllocation mem; VkImageView view;
                 VkBuffer stage; VmaAllocation stage_mem; VkDescriptorSet set;
                 VkBuffer old[ATLAS_OLD]; VmaAllocation old_mem[ATLAS_OLD]; int n_old; } HudAtlas;
static HudAtlas atlases[ATLAS_MAX];
static int n_atlas;
static bool atlas_failed;
extern void vk_frame_suspend(void);
extern void vk_frame_resume(void);

static void atlas_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b = vk_color_layout_barrier(img, from, to);
    VkDependencyInfo di = VKI(DependencyInfo, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b);
    rec_CmdPipelineBarrier2(cb, &di);
}

static bool atlas_upload(VkCommandBuffer cb, const UiAtlas *u, HudAtlas *A) {
    if (!atlas_pool) {
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, ATLAS_MAX};
        VkDescriptorPoolCreateInfo pi = VKI(DescriptorPoolCreateInfo, .maxSets = ATLAS_MAX, .poolSizeCount = 1, .pPoolSizes = &ps);
        if (vkCreateDescriptorPool(g_vk.dev, &pi, NULL, &atlas_pool) != VK_SUCCESS) return atlas_pool = VK_NULL_HANDLE, false;
        VkSamplerCreateInfo si = VKI(SamplerCreateInfo, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
                                  .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0);
        if (vkCreateSampler(g_vk.dev, &si, NULL, &atlas_smp) != VK_SUCCESS) return atlas_smp = VK_NULL_HANDLE, false;
    }
    VkDeviceSize bytes = (VkDeviceSize)u->w * (VkDeviceSize)u->h;
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = bytes, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    VmaAllocationCreateInfo bai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                   .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VmaAllocationInfo info;
    if (vmaCreateBuffer(g_vk.vma, &bi, &bai, &A->stage, &A->stage_mem, &info) != VK_SUCCESS) return A->stage = VK_NULL_HANDLE, false;
    memcpy(info.pMappedData, u->px, (size_t)bytes);
    vmaFlushAllocation(g_vk.vma, A->stage_mem, 0, VK_WHOLE_SIZE);
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8_UNORM,
                            .extent = {(uint32_t)u->w, (uint32_t)u->h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &A->img, &A->mem, NULL) != VK_SUCCESS) return A->img = VK_NULL_HANDLE, false;
    VkImageViewCreateInfo vi = VKI(ImageViewCreateInfo, .image = A->img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = VK_FORMAT_R8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &A->view) != VK_SUCCESS) return A->view = VK_NULL_HANDLE, false;
    VkDescriptorSetAllocateInfo sa = VKI(DescriptorSetAllocateInfo, .descriptorPool = atlas_pool,
                                      .descriptorSetCount = 1, .pSetLayouts = &atlas_dsl);
    if (vkAllocateDescriptorSets(g_vk.dev, &sa, &A->set) != VK_SUCCESS) return A->set = VK_NULL_HANDLE, false;
    VkDescriptorImageInfo ii = {atlas_smp, A->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w = VKI(WriteDescriptorSet, .dstSet = A->set, .descriptorCount = 1,
                              .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii);
    vkUpdateDescriptorSets(g_vk.dev, 1, &w, 0, NULL);
    vk_frame_suspend();
    atlas_barrier(cb, A->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy cp = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {(uint32_t)u->w, (uint32_t)u->h, 1}};
    rec_CmdCopyBufferToImage(cb, A->stage, A->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    atlas_barrier(cb, A->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vk_frame_resume();
    return true;
}

// The atlas for a face at text scale s2 (the overlay face's s2 is its 1x bake for every scale); NULL: none (logged once)
static void atlas_old_free(HudAtlas *A) {
    for (int i = 0; i < A->n_old; i++) vmaDestroyBuffer(g_vk.vma, A->old[i], A->old_mem[i]);
    A->n_old = 0;
}
static HudAtlas *atlas_get(VkCommandBuffer cb, int face, int s2) {
    int bs2 = gfxhost__ui_pixel(face) ? 2 : gfxhost__ui_s2(face, s2);
    for (int i = 0; i < n_atlas; i++)
        if (atlases[i].face == face && atlases[i].s2 == bs2) return &atlases[i];
    if (atlas_failed) return NULL;
    if (n_atlas == ATLAS_MAX) {  // (many window sizes in one run: drop the oldest; the device may still read it, so wait)
        vkDeviceWaitIdle(g_vk.dev);
        HudAtlas *o = &atlases[0];
        if (o->set) vkFreeDescriptorSets(g_vk.dev, atlas_pool, 1, &o->set);
        if (o->view) vkDestroyImageView(g_vk.dev, o->view, NULL);
        if (o->img) vmaDestroyImage(g_vk.vma, o->img, o->mem);
        if (o->stage) vmaDestroyBuffer(g_vk.vma, o->stage, o->stage_mem);
        atlas_old_free(o);
        gfxhost__ui_atlas_free(&o->u);
        memmove(&atlases[0], &atlases[1], sizeof atlases[0] * (ATLAS_MAX - 1));
        n_atlas--;
    }
    UiAtlas u;
    HudAtlas *A = &atlases[n_atlas];
    memset(A, 0, sizeof *A);
    bool ok = gfxhost__ui_atlas_bake(face, bs2, &u) && (atlas_pool || !atlas_failed) && atlas_upload(cb, &u, A);
    if (!ok) {
        LOG("[hud] the font atlas (face %d, scale %d/2) could not be made: no text\n", face, bs2);
        atlas_failed = true;
        gfxhost__ui_atlas_free(&u);
        return NULL;
    }
    A->face = face, A->s2 = bs2, A->cw = u.cw, A->rh = u.rh;
    A->u = u;   // (kept: later glyphs are baked into it)
    n_atlas++;
    return A;
}

// Copy the glyphs baked since the last flush into the atlas image (between a suspend and a resume of the window's rendering,
// as atlas_upload). Before a draw that may use them.
static void atlas_flush(VkCommandBuffer cb, HudAtlas *A) {
    UiAtlas *u = &A->u;
    VkBufferImageCopy rg[UI_SLOTS];
    int n = 0;
    for (int s = 0; s < UI_SLOTS; s++)
        if (u->dirty[s >> 5] >> (s & 31) & 1u)
            rg[n] = (VkBufferImageCopy){.bufferOffset = (VkDeviceSize)n * (VkDeviceSize)(u->cw * u->rh), .bufferRowLength = (uint32_t)u->cw,
                                        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                        .imageOffset = {(s % UI_ATLAS_COLS) * u->cw, (s / UI_ATLAS_COLS) * u->rh, 0},
                                        .imageExtent = {(uint32_t)u->cw, (uint32_t)u->rh, 1}}, n++;
    if (!n) return;
    memset(u->dirty, 0, sizeof u->dirty);
    if (A->n_old == ATLAS_OLD) { vkDeviceWaitIdle(g_vk.dev); atlas_old_free(A); }
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = (VkDeviceSize)n * (VkDeviceSize)(u->cw * u->rh),
                             .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    VmaAllocationCreateInfo bai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                   .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VmaAllocationInfo info;
    VkBuffer b;
    VmaAllocation m;
    if (vmaCreateBuffer(g_vk.vma, &bi, &bai, &b, &m, &info) != VK_SUCCESS) return;   // (the new glyphs show blank)
    uint8_t *d = info.pMappedData;
    for (int i = 0; i < n; i++)
        for (int y = 0; y < u->rh; y++)
            memcpy(d + (size_t)rg[i].bufferOffset + (size_t)(y * u->cw), u->px + (size_t)(rg[i].imageOffset.y + y) * (size_t)u->w + (size_t)rg[i].imageOffset.x, (size_t)u->cw);
    vmaFlushAllocation(g_vk.vma, m, 0, VK_WHOLE_SIZE);
    A->old[A->n_old] = b, A->old_mem[A->n_old++] = m;
    vk_frame_suspend();
    atlas_barrier(cb, A->img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    rec_CmdCopyBufferToImage(cb, b, A->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)n, rg);
    atlas_barrier(cb, A->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vk_frame_resume();
}

// ---- the text box: what the HUD draws with, and what a menu can draw with (hud_draw.h)
// Rows of text: row r at (x, y + r * the row height), `ncols` cells wide (the rows are padded with spaces by the caller),
// the highlighted row in the highlight colours. One draw per row. The cell is the face's at the scale (ui_font.h).
// fg, bg: the colours of the rows that are not highlighted
static void text_draw_f(VkCommandBuffer cb, const HudTextBox *b, uint32_t fg, uint32_t bg, float y_extra) {  // (y_extra: pixels, may be .5)
    if (!b || b->nrows <= 0 || b->ncols <= 0) return;
    if (!hud_pipe || hud_fmt != g_vk.sc_format) {
        if (!hud_make_pipeline(g_vk.sc_format, PIPE_TEXT)) {
            if (!hud_failed) LOG("[hud] the text pipeline could not be made: no text overlay\n");
            hud_failed = true;
            return;
        }
    }
    int s2 = b->scale2 > 0 ? b->scale2 : b->scale > 0 ? 2 * b->scale : 2 * gfxhost__hud_scale(g_vk.sc_extent.height);  // (half steps)
    int face = b->face;
    HudAtlas *A = atlas_get(cb, face, s2);
    if (!A) { hud_failed = true; return; }
    int k = gfxhost__ui_pixel(face) ? gfxhost__ui_s2(face, s2) / 2 : 1;   // (the pixel atlases are 1x: whole multiples)
    int ncols = b->ncols > HUD_LINE_MAX ? HUD_LINE_MAX : b->ncols;
    for (int r = 0; r < b->nrows; r++) {   // (the glyphs the rows need, baked and copied in before the first draw)
        const char *p = b->rows[r] ? b->rows[r] : "";
        for (int i = 0; i < ncols && *p; i++) gfxhost__ui_atlas_slot(&A->u, gfxhost__utf8_next(&p));
    }
    atlas_flush(cb, A);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, hud_pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, hud_layout, 0, 1, &A->set, 0, NULL);
    vk_hud_vertex_bind(cb);
    for (int r = 0; r < b->nrows; r++) {
        HudPC pc = {0};
        pc.origin[0] = (float)(b->x >= 0 ? b->x : 2 * s2);
        pc.origin[1] = (float)(b->y >= 0 ? b->y : 2 * s2) + y_extra + (float)(r * A->rh * k);
        pc.fb[0] = (float)g_vk.sc_extent.width, pc.fb[1] = (float)g_vk.sc_extent.height;
        pc.ncols = (uint32_t)ncols, pc.scale = (uint32_t)k;
        pc.cell = (uint32_t)A->cw | (uint32_t)A->rh << 16;
        bool hi = r == b->highlight;
        pc.fg = hi ? HUD_COL_HI_FG : fg;
        pc.bg = hi ? HUD_COL_HI_BG : bg;
        const char *row = b->rows[r] ? b->rows[r] : "";
        for (int i = 0; i < ncols; i++) {   // (one cell a codepoint: its glyph, '?' for one the atlas lacks)
            uint32_t cp = gfxhost__utf8_next(&row);
            uint8_t c = cp ? (uint8_t)gfxhost__ui_atlas_slot(&A->u, cp) : ' ';
            pc.ch[i >> 2] |= (uint32_t)c << ((i & 3) * 8);
        }
        rec_CmdPushConstants(cb, hud_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        rec_CmdDraw(cb, 6 * (uint32_t)ncols, 1, 0, 0);
    }
}

// One line in a proportional face (TITLE: Barlow; OVERLAY: Tiny5, for the toasts' text): a draw a glyph, each cell at the pen
// (TITLE: less its 1 px inset), the pen moving by the glyph's own advance (the overlay's times the whole scale). Returns the width.
static int prop_line(VkCommandBuffer cb, int face, const char *text, int x, int y, int s2, uint32_t fg) {
    if (!text || !*text) return 0;
    HudAtlas *A = NULL;
    {   // (the pipeline, the descriptor set and the atlas: text_draw_f's checks, through an empty box)
        const char *e[1] = {" "};
        HudTextBox b = {.rows = e, .nrows = 1, .ncols = 1, .highlight = -1, .x = x, .y = y, .scale2 = s2, .face = face};
        text_draw_f(cb, &b, 0, 0, 0.0f);
        if (hud_failed) return 0;
        A = atlas_get(cb, face, s2);
        if (!A) return 0;
    }
    int k = gfxhost__ui_pixel(face) ? gfxhost__ui_s2(face, s2) / 2 : 1, inset = gfxhost__ui_prop(face) ? 1 : 0, pen = x;
    for (const char *p = text; *p;) gfxhost__ui_atlas_slot(&A->u, gfxhost__utf8_next(&p));   // (bake, then copy, the glyphs first)
    atlas_flush(cb, A);
    for (const char *p = text; *p;) {
        int g = gfxhost__ui_atlas_slot(&A->u, gfxhost__utf8_next(&p));
        HudPC pc = {0};
        pc.origin[0] = (float)(pen - inset), pc.origin[1] = (float)y;
        pc.fb[0] = (float)g_vk.sc_extent.width, pc.fb[1] = (float)g_vk.sc_extent.height;
        pc.ncols = 1, pc.scale = (uint32_t)k, pc.fg = fg, pc.bg = 0;
        pc.cell = (uint32_t)A->cw | (uint32_t)A->rh << 16;
        pc.ch[0] = (uint8_t)g;
        rec_CmdPushConstants(cb, hud_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        rec_CmdDraw(cb, 6, 1, 0, 0);
        pen += A->u.adv[g] * k;
    }
    return pen - x;
}
int gfxhost__title_draw(VkCommandBuffer cb, const char *text, int x, int y, int s2, uint32_t fg) {
    return prop_line(cb, UI_FACE_TITLE, text, x, y, s2, fg);
}

static void text_draw(VkCommandBuffer cb, const HudTextBox *b, uint32_t fg, uint32_t bg) { text_draw_f(cb, b, fg, bg, 0.0f); }
void gfxhost__text_box_draw(VkCommandBuffer cb, const HudTextBox *b) { text_draw(cb, b, HUD_COL_FG, HUD_COL_BG); }
void gfxhost__text_box_draw_c(VkCommandBuffer cb, const HudTextBox *b, uint32_t fg, uint32_t bg) { text_draw(cb, b, fg, bg); }

// A filled rectangle in window pixels, blended (the screen view's scrim, boxes, bars and highlights)
void gfxhost__rect_draw(VkCommandBuffer cb, int x, int y, int w, int h, uint32_t abgr) {
    if (w <= 0 || h <= 0 || rect_failed) return;
    if (!rect_pipe || rect_fmt != g_vk.sc_format) {
        if (!hud_make_pipeline(g_vk.sc_format, PIPE_RECT)) {
            LOG("[hud] the rectangle pipeline could not be made: no screen boxes\n");
            rect_failed = true;
            return;
        }
    }
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, rect_pipe);
    vk_hud_vertex_bind(cb);
    HudPC pc = {0};
    pc.origin[0] = (float)x, pc.origin[1] = (float)y;
    pc.fb[0] = (float)g_vk.sc_extent.width, pc.fb[1] = (float)g_vk.sc_extent.height;
    pc.ncols = (uint32_t)w, pc.scale = (uint32_t)h, pc.fg = abgr;
    rec_CmdPushConstants(cb, hud_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    rec_CmdDraw(cb, 6, 1, 0, 0);
}

// GPU ms per frame for the graph: the timer's total is cumulative and its results land a submission or two late, so one
// present's difference jitters (0, then double); the average over the last 4 presents is steady. < 0: no timer, too early
static bool graph_have_gpu;
static double graph_gpu_ms(void) {
    static uint64_t cum[4], n;
    uint64_t sp[4];
    graph_have_gpu = vk_gpu_split_ns(sp);
    if (!graph_have_gpu) return -1;
    uint64_t now = sp[0] + sp[1];
    double r = n >= 4 && now >= cum[n & 3] ? (double)(now - cum[n & 3]) / 1e6 / 4.0 : -1;  // (cum[n & 3]: 4 presents ago)
    cum[n & 3] = now;
    n++;
    return r;
}

// One line of text at (x, y) on no background (the graph's caption and labels: the box is under them already)
static void graph_text(VkCommandBuffer cb, const char *t, int x, float y, int face, int s2, uint32_t fg) {  // (y: pixels, may be .5)
    const char *rows[1] = {t};
    int yi = (int)floorf(y);
    HudTextBox b = {.rows = rows, .nrows = 1, .ncols = gfxhost__utf8_len(t), .highlight = -1, .x = x, .y = yi, .scale2 = s2, .face = face};
    text_draw_f(cb, &b, fg, 0, y - (float)yi);
}

// The graph, in the box drawn at (bx, by), `ncols` wide, at text scale `scale` (hud_text.h gfxhost__hud_graph_place)
static void graph_draw(VkCommandBuffer cb, int bx, int by, int ncols, int face, int scale) {  // (the overlay face; scale: half steps)
    HudGraphPlace g;
    if (graph_failed || !gfxhost__hud_graph_place(ncols, face, scale, &g)) return;
    if (!graph_pipe || graph_fmt != g_vk.sc_format) {
        if (!hud_make_pipeline(g_vk.sc_format, PIPE_GRAPH)) {
            LOG("[hud] the graph pipeline could not be made: no frame graph\n");
            graph_failed = true;
            return;
        }
    }
    static const uint32_t col[HUD_S_N] = {GRAPH_COL_FRAME, GRAPH_COL_GAME, GRAPH_COL_RENDER, GRAPH_COL_GPU};
    static const char *const name[HUD_S_N] = {"frame ms", "game ms", "render ms", "GPU ms"};
    static uint8_t buf[HUD_S_N][HUD_GRAPH_MAX + 1];  // (one ahead: [0] is the point before the first)
    uint8_t *o[HUD_S_N];
    for (int s = 0; s < HUD_S_N; s++) buf[s][0] = 0, o[s] = buf[s] + 1;
    // the vertical scale: the smallest step holding the p99 of the window; up at once, down (to the p99's step) after 3 s
    static double top = HUD_GRAPH_TOP_MS, lower_since;
    double p99 = gfxhost__hud_graph_p99(&hud, g.n), tnow = hud.nf ? hud.f[(hud.nf - 1) % HUD_FRAMES].t : 0;
    if (p99 > 0) {
        double want = gfxhost__hud_graph_step(p99);
        if (want >= top) top = want, lower_since = 0;
        else if (lower_since == 0) lower_since = tnow;
        else if (tnow - lower_since >= 3.0) top = want, lower_since = 0;
    }
    int k = gfxhost__hud_graph_bytes(&hud, g.n, graph_avg_ms, top, o);
    int cw = gfxhost__ui_cw(face, scale), rh = gfxhost__ui_rh(face, scale);   // (the overlay face's cell and row; scale is even)
    int gx = bx + g.x + (g.n - k) * g.bar_w, gy = by + g.y;  // (the newest point at the right end; empty on the left until full)
    // the key: the row labels (rows 3..6, from column 1) in their line's colour, over the table's own text
    for (int s = 0; s < HUD_S_N; s++)
        if (s != HUD_S_GPU || graph_have_gpu) graph_text(cb, name[s], bx + cw, (float)(by + (3 + s) * rh), face, scale, col[s]);
    // the limits' small text on the graph, above their lines, at its left
    static const double ref[2] = {16.7, 33.3};
    static const char *const ref_l[2] = {"16.7", "33.3"};
    for (int i = 0; i < 2; i++) {  // (a limit above the top is not drawn; one equal to it is the top label's: not twice)
        if (ref[i] > top + 1e-6 || fabs(ref[i] - top) < 0.05) continue;
        float ly = (float)(gy + gfxhost__hud_graph_y(ref[i], g.h, top)) - (float)rh;  // (above its line)
        float row2 = (float)(by + 2 * rh);  // (the header row is above this: keep clear of it, label below its line then)
        if (ly < row2) ly = (float)(gy + gfxhost__hud_graph_y(ref[i], g.h, top)) + 2.0f;
        if (ly < row2) ly = row2;
        graph_text(cb, ref_l[i], bx + g.x + scale / 2, ly, face, scale, GRAPH_COL_LIMIT);
    }
    {   // the current top, small, in the graph's top right corner
        char tl[12];
        if (top == (int)top) snprintf(tl, sizeof tl, "%d", (int)top);
        else snprintf(tl, sizeof tl, "%.1f", top);
        int w = (int)strlen(tl) * cw;
        graph_text(cb, tl, bx + g.x + g.w - w - scale / 2, (float)(gy + 1), face, scale, GRAPH_COL_SECOND | 0x00404040u);
    }
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, graph_pipe);
    vk_hud_vertex_bind(cb);
    const uint32_t stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    HudPC pc = {0};
    pc.fb[0] = (float)g_vk.sc_extent.width, pc.fb[1] = (float)g_vk.sc_extent.height;
    pc.bg = (uint32_t)g.h;  // (ncols = the colour, scale = a point's width, fg = the mode, bg = the height)
    // whole seconds of wall time: faint dashed verticals at the points that start a new second, under everything
    {
        uint8_t sec[16];
        int ns = gfxhost__hud_graph_secs(&hud, k, sec, 16);
        if (ns > 0) {
            pc.fg = 3, pc.ncols = GRAPH_COL_SECOND, pc.scale = (uint32_t)g.bar_w;
            pc.origin[0] = (float)gx, pc.origin[1] = (float)gy;
            memset(pc.ch, 0, sizeof pc.ch);
            memcpy(pc.ch, sec, (size_t)ns);
            rec_CmdPushConstants(cb, hud_layout, stages, 0, sizeof pc, &pc);
            rec_CmdDraw(cb, 6 * (uint32_t)ns, 1, 0, 0);
        }
    }
    // the limits: dashed lines the whole width (under the series)
    pc.fg = 2, pc.ncols = GRAPH_COL_LIMIT, pc.scale = (uint32_t)g.w;
    pc.origin[0] = (float)(bx + g.x), pc.origin[1] = (float)gy;
    memset(pc.ch, 0, sizeof pc.ch);
    for (int i = 0; i < 2; i++) ((uint8_t *)pc.ch)[i] = ref[i] <= top + 1e-6 ? gfxhost__hud_graph_byte(ref[i], 0, top) : 0;
    rec_CmdPushConstants(cb, hud_layout, stages, 0, sizeof pc, &pc);
    rec_CmdDraw(cb, 12, 1, 0, 0);
    // the series, the frame ms last (on top: its spikes show); a draw is 63 points + the one before
    pc.fg = 1, pc.scale = (uint32_t)g.bar_w;
    static const int order[HUD_S_N] = {HUD_S_GPU, HUD_S_RENDER, HUD_S_GAME, HUD_S_FRAME};
    for (int oi = 0; oi < HUD_S_N; oi++) {
        int s = order[oi];
        if (s == HUD_S_GPU && !graph_have_gpu) continue;
        pc.ncols = col[s];
        for (int c0 = 0; c0 < k; c0 += 63) {
            int nc = k - c0 < 63 ? k - c0 : 63;
            pc.origin[0] = (float)(gx + (c0 - 1) * g.bar_w), pc.origin[1] = (float)gy;
            memset(pc.ch, 0, sizeof pc.ch);
            memcpy(pc.ch, buf[s] + c0, (size_t)nc + 1);  // (buf[s][c0] is the point before point c0)
            rec_CmdPushConstants(cb, hud_layout, stages, 0, sizeof pc, &pc);
            rec_CmdDraw(cb, 6 * (uint32_t)nc, 1, 6, 0);
        }
    }
}

// The overlay's theme (the theme pack's part for the HUD, owner 11-28: Pixel the default, AAA the alternate; the Menu theme
// row picks both). Colours from the v3 mock (art/ui-style/scripts/style.py: F_BLUE / F_CORAL / F_LAV frames at luminance
// 0.50, paper text, DIM labels, night plates at 85 %; unlit = the colour 24 % of the way from night). Pixel draws the frame
// rings with their cut-in ticks; AAA draws the plates only (clean plates, as its menu), the titles in the same places.
typedef struct { uint32_t plate, col[HUD_OC_N], unlit[HUD_OC_N]; int rings; } HudOvTheme;
static const HudOvTheme ov_theme_pixel = {
    .plate = 0xD91F1814u,
    .col = {[HUD_OC_TXT] = 0xFFEFF4F6u, [HUD_OC_DIM] = 0xFFBDAEA4u, [HUD_OC_FRAME] = 0xFFEAC47Eu, [HUD_OC_LOAD] = 0xFF8BABF2u, [HUD_OC_MEM] = 0xFFF1A8DEu},
    .unlit = {[HUD_OC_FRAME] = 0xFF50412Du, [HUD_OC_LOAD] = 0xFF393B49u, [HUD_OC_MEM] = 0xFF513B44u},
    .rings = 1};
static const HudOvTheme ov_theme_aaa = {
    .plate = 0xD91F1814u,
    .col = {[HUD_OC_TXT] = 0xFFEFF4F6u, [HUD_OC_DIM] = 0xFFBDAEA4u, [HUD_OC_FRAME] = 0xFFEAC47Eu, [HUD_OC_LOAD] = 0xFF8BABF2u, [HUD_OC_MEM] = 0xFFF1A8DEu},
    .unlit = {[HUD_OC_FRAME] = 0xFF50412Du, [HUD_OC_LOAD] = 0xFF393B49u, [HUD_OC_MEM] = 0xFF513B44u},
    .rings = 0};

// One shaped rectangle (rect_fs's modes); bg / ch as there
static void ov_rect(VkCommandBuffer cb, int x, int y, int w, int h, uint32_t abgr, uint32_t bg, const uint32_t *ch, int nch) {
    if (w <= 0 || h <= 0 || rect_failed) return;
    if (!rect_pipe || rect_fmt != g_vk.sc_format) {
        if (!hud_make_pipeline(g_vk.sc_format, PIPE_RECT)) {
            LOG("[hud] the rectangle pipeline could not be made: no overlay panels\n");
            rect_failed = true;
            return;
        }
    }
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, rect_pipe);
    vk_hud_vertex_bind(cb);
    HudPC pc = {0};
    pc.origin[0] = (float)x, pc.origin[1] = (float)y;
    pc.fb[0] = (float)g_vk.sc_extent.width, pc.fb[1] = (float)g_vk.sc_extent.height;
    pc.ncols = (uint32_t)w, pc.scale = (uint32_t)h, pc.fg = abgr, pc.bg = bg;
    for (int i = 0; i < nch && i < 16; i++) pc.ch[i] = ch[i];
    rec_CmdPushConstants(cb, hud_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    rec_CmdDraw(cb, 6, 1, 0, 0);
}

// The overlay's graph: one bar a frame (frame ms against twice the budget), the newest at the right; the dashed budget line
static void ov_graph(VkCommandBuffer cb, const HudOvItem *it, int ox, int oy, uint32_t col) {
    if (graph_failed) return;
    if (!graph_pipe || graph_fmt != g_vk.sc_format) {
        if (!hud_make_pipeline(g_vk.sc_format, PIPE_GRAPH)) {
            LOG("[hud] the graph pipeline could not be made: no frame graph\n");
            graph_failed = true;
            return;
        }
    }
    int bw = it->a > 0 ? it->a : 2, n = it->w / bw;
    if (n > HUD_GRAPH_MAX) n = HUD_GRAPH_MAX;
    static uint8_t buf[HUD_S_N][HUD_GRAPH_MAX + 1], pad[HUD_GRAPH_MAX + 1];
    uint8_t *o[HUD_S_N];
    for (int s = 0; s < HUD_S_N; s++) buf[s][0] = 0, o[s] = buf[s] + 1;
    double top = 2 * ov_in.budget_ms;
    int k = gfxhost__hud_graph_bytes(&hud, n, 0, top, o);
    memset(pad, 0, sizeof pad);   // (the budget line's points: the bars right-aligned, none on the left until full)
    memcpy(pad + 1 + (n - k), o[HUD_S_FRAME], (size_t)k);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, graph_pipe);
    vk_hud_vertex_bind(cb);
    const uint32_t stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    HudPC pc = {0};
    pc.fb[0] = (float)g_vk.sc_extent.width, pc.fb[1] = (float)g_vk.sc_extent.height;
    pc.bg = (uint32_t)it->h, pc.ncols = col, pc.scale = (uint32_t)bw;
    int gx = ox + it->x, gy = oy + it->y;
    for (int pass = 0; pass < 2; pass++) {   // the bars, then the budget line over them
        pc.fg = pass ? 5u : 4u;
        for (int c0 = 0; c0 < n; c0 += 63) {
            int nc = n - c0 < 63 ? n - c0 : 63;
            pc.origin[0] = (float)(gx + (c0 - 1) * bw), pc.origin[1] = (float)gy;
            memset(pc.ch, 0, sizeof pc.ch);
            memcpy(pc.ch, pad + c0, (size_t)nc + 1);
            rec_CmdPushConstants(cb, hud_layout, stages, 0, sizeof pc, &pc);
            rec_CmdDraw(cb, 6 * (uint32_t)nc, 1, 6, 0);
        }
    }
}

// The overlay at (ox, oy): plates, rings, ticks, meters, the graph, then the texts (one draw a glyph: the faces are
// proportional, as the layout measured them)
static void ov_draw(VkCommandBuffer cb, const HudOvList *L, int ox, int oy, int face, int s2) {
    const HudOvTheme *T = gfxhost__menu_theme_now() == MENU_THEME_AAA ? &ov_theme_aaa : &ov_theme_pixel;
    for (int i = 0; i < L->n; i++) {
        const HudOvItem *it = &L->it[i];
        int x = ox + it->x, y = oy + it->y;
        switch (it->kind) {
        case HUD_OV_PLATE: ov_rect(cb, x, y, it->w, it->h, T->plate, (uint32_t)it->a & 255u, NULL, 0); break;
        case HUD_OV_RING: {
            if (!T->rings) break;
            uint32_t ch[8] = {0};
            int c0 = it->c & 255, nc = it->c >> 8, k = 0;
            for (int j = 0; j < nc && k < 8; j++) {
                const HudOvCut *c = &L->cut[c0 + j];
                ch[k++] = (uint32_t)c->x0 | (uint32_t)c->x1 << 15 | (uint32_t)(c->top ? 1u : 0u) << 30 | 1u << 31;
            }
            ov_rect(cb, x, y, it->w, it->h, T->col[it->col], ((uint32_t)it->a & 255u) | ((uint32_t)it->b & 255u) << 8, ch, 8);
            break;
        }
        case HUD_OV_TICK: if (T->rings) ov_rect(cb, x, y, it->w, it->h, T->col[it->col], 0, NULL, 0); break;
        case HUD_OV_METER: {   // (the mock's meter(): segments 62 % of the row high, centred)
            int hh = (int)lround(L->p * 0.62), ya = y + (L->p - hh) / 2;
            uint32_t ch[3] = {(uint32_t)it->b, (uint32_t)L->t, T->unlit[it->col]};
            ov_rect(cb, x, ya, it->w, hh, T->col[it->col], ((uint32_t)it->a & 255u) << 16, ch, 3);
            break;
        }
        case HUD_OV_GRAPH: ov_graph(cb, it, ox, oy, T->col[it->col]); break;
        default: break;
        }
    }
    for (int i = 0; i < L->n; i++) {
        const HudOvItem *it = &L->it[i];
        if (it->kind == HUD_OV_TEXT_I) prop_line(cb, face, it->s, ox + it->x, oy + it->y, s2, T->col[it->col]);
    }
}

// Inside the window image's rendering, after the game image (device.c backend_present_now)
void gfxhost__hud_draw(VkCommandBuffer cb) {
    if (gfxhost__hud_mode < 0) hud_init();
    if (gfxhost__hud_mode <= 0) return;
    if (gfxhost__hud_corner < 0) {
        const char *ce = gfxhost__getenv("NXGLUE_HUD_CORNER");
        int c = gfxhost__hud_corner_parse(ce);
        if (c < 0) LOG("[hud] NXGLUE_HUD_CORNER=%s is not top-left, top-right, bottom-left or bottom-right: top-left\n", ce), c = HUD_CORNER_TL;
        gfxhost__hud_corner = c;
    }
    if (gfxhost__hud_size < 0) {
        const char *e = gfxhost__getenv("NXGLUE_HUD_SIZE");
        int z = gfxhost__hud_size_parse(e);
        if (z < 0) LOG("[hud] NXGLUE_HUD_SIZE=%s is not small, medium or large: small\n", e), z = HUD_SMALL;
        gfxhost__hud_size = z;
        const char *g = gfxhost__getenv("NXGLUE_HUD_GAME_THREAD");
        game_name = g && *g ? g : NULL;
    }
    if (!hud_driver[0]) hud_driver_init();
    double now = (double)gfxhost__now_ns() / 1e9;
    int64_t self = gfxhost__hud_mode >= HUD_FRAMETIME ? gfxhost__hud_sys_self_cpu_ns() : -1, game = -1, render = -1;
    if (self >= 0) {
        if (rq_on()) game = gfxhost__hud_sys_game_cpu_ns(), render = self;
        else game = self;  // (no render thread: this one is the game's; its render share is not separable)
    }
    gfxhost__hud_frame(&hud, now, game, render);
    if (hud_graph_on()) gfxhost__hud_frame_gpu(&hud, graph_gpu_ms());
    hud_frames++;
    if (now >= hud_next) {
        hud_next = now + HUD_INTERVAL;
        hud_reading(now);
    }
    if (!hud_nrow) return;
    if (gfxhost__hud_mode >= HUD_FRAMETIME && ov_in.v) {   // overlay v3: frametime = compact, full = full
        HudRung rr = gfxhost__hud_rung(g_vk.sc_extent.height, gfxhost__hud_size);
        int mode = gfxhost__hud_mode == HUD_FULL ? HUD_OV_FULL : HUD_OV_COMPACT, face = rr.face;
        if (face == UI_FACE_OVERLAY && gfxhost__ui_face_for(face, ov_drv) != face) face = UI_FACE_OVL_M5X7;   // (Tiny5 lacks a letter)
        int key[4] = {mode, face, rr.s2, (int)g_vk.sc_extent.height};
        if (ov_dirty || memcmp(key, ov_key, sizeof key)) {
            uint64_t have = hud.nf < HUD_FRAMES ? hud.nf : HUD_FRAMES;   // (the graph's span: its bars' frames at the window's average)
            int bars = 0;
            for (int i = 0; i < ov_list.n; i++) if (ov_list.it[i].kind == HUD_OV_GRAPH && ov_list.it[i].a > 0) bars = ov_list.it[i].w / ov_list.it[i].a;
            if (bars > HUD_GRAPH_MAX) bars = HUD_GRAPH_MAX;
            if (bars && ov_v.ok) ov_in.span_s = (double)((uint64_t)bars < have ? (uint64_t)bars : have) * ov_v.avg_ms / 1000.0;
            ov_in.out_h = key[3];
            int n = gfxhost__hud_ov_layout(mode, face, rr.s2, &ov_in, &ov_list);
            static int logged_issue;
            if (n && !logged_issue++) LOG("[hud] overlay v3: %d fit issue(s) at %dp (face %d, s2 %d): %s\n", n, key[3], face, rr.s2, ov_list.issue);
            memcpy(ov_key, key, sizeof key), ov_dirty = false;
        }
        int margin = 2 * rr.s2;
        int bx = gfxhost__hud_corner & HUD_CORNER_TR ? (int)g_vk.sc_extent.width - margin - ov_list.w : margin;
        int by = gfxhost__hud_corner & HUD_CORNER_BL ? (int)g_vk.sc_extent.height - margin - ov_list.h : margin;
        if (bx < 0) bx = 0;
        if (by < 0) by = 0;
        ov_draw(cb, &ov_list, bx, by, face, rr.s2);
        if (hud_failed || rect_failed) { gfxhost__hud_mode = 0; return; }
        hud_placed.corner = gfxhost__hud_corner, hud_placed.w = ov_list.w, hud_placed.h = ov_list.h;
        return;
    }
    const char *rows[HUD_LINES + 2];
    for (int r = 0; r < hud_nrow; r++) rows[r] = hud_row[r];
    HudRung rung = gfxhost__hud_rung(g_vk.sc_extent.height, gfxhost__hud_size);   // (the font ladder)
    int scale = rung.s2, ofc = rung.face;   // (half steps)
    for (int r = 0; r < hud_nrow && ofc == UI_FACE_OVERLAY; r++) ofc = gfxhost__ui_face_for(ofc, rows[r]);   // (Tiny5 lacks the letter: m5x7)
    // the box in its corner (the margin is the one the top-left box always had: 2 half-steps = one text pixel at scale 1);
    // a cell is the rung face's (Tiny5 5 x 9, m5x7 7 x 11, Pixel Operator 8 x 13 pixels at 1x; the scale is whole), as the toasts' boxes
    int bw = hud_ncol * gfxhost__ui_cw(ofc, scale), bh = hud_nrow * gfxhost__ui_rh(ofc, scale), margin = 2 * scale;
    int bx = gfxhost__hud_corner & HUD_CORNER_TR ? (int)g_vk.sc_extent.width - margin - bw : margin;
    int by = gfxhost__hud_corner & HUD_CORNER_BL ? (int)g_vk.sc_extent.height - margin - bh : margin;
    if (bx < 0) bx = 0;
    if (by < 0) by = 0;
    HudTextBox b = {.rows = rows, .nrows = hud_nrow, .ncols = hud_ncol, .highlight = -1, .x = bx, .y = by, .scale2 = scale, .face = ofc};
    gfxhost__text_box_draw(cb, &b);
    if (hud_failed) { gfxhost__hud_mode = 0; return; }
    hud_placed.corner = gfxhost__hud_corner, hud_placed.w = bw, hud_placed.h = bh;
    if (hud_graph_on() && hud_nrow >= 8) graph_draw(cb, b.x, b.y, hud_ncol, ofc, scale);  // (8: the table is there)
}

// The in-game menu (menu v2 P0/P1, CONTRACTS §1.17 r67; menu redesign stage 1, design 2): src/nvn/menu.c builds the view
// on the thread that feeds the pad, src/nvn/menu_layout.c lays it out in cells of a logical canvas (k = window height /
// 360, whole multiples); here it is drawn with the rectangle and text pipelines that exist (no new pipeline, no buffer,
// no heap): full screen, a header with the tab strip, the rows (section headers, choice / slider / switch / button
// widgets), the description panel, the footer. After the HUD and before the port's overlay (device.c); only while up.
// Two themes (owner 11-28): Pixel (the default: Pixel Operator body and m5x7 small text at k, 1-cell frames, the blue
// block cursor) and AAA (Barlow Medium text drawn at the window's size, no frames, clean plates, an underlined tab).
// Layout rule (owner 11-28, both themes): values and action buttons centred in the value column, switches at its left.
typedef struct {
    uint32_t plate, text, dim, sel_bg, sel_fg, title, frame, note, alt, game_dim, chip, seg_off, band, panel, accent;
    int frames;   // 1: 1-cell frames around the content, the panel and the prompt (Pixel)
} MenuTheme;
static const MenuTheme menu_theme_pixel = {   // (ABGR, the low byte red)
    .plate = 0xE61A130Eu,    // #0E131A at 90 %
    .text = 0xFFEFF4F6u,     // paper #F6F4EF
    .dim = 0xFFBDAEA4u,      // #A4AEBD
    .sel_bg = 0xFFAA6A34u,   // #346AAA (5.5 : 1 with white)
    .sel_fg = 0xFFFFFFFFu,
    .title = 0xFF40C8FFu,    // amber #FFC840: marks, pending, the restart note
    .frame = 0xFFEAC47Eu,    // blue #7EC4EA: the menu's frame, section headers
    .note = 0xFF8BABF2u,     // coral #F2AB8B: the description panel, the prompt
    .alt = 0xFFF1A8DEu,      // lavender #DEA8F1: the Advanced sub-list
    .game_dim = 0x45000000u, // the game behind: 27 % dim
    .chip = 0xFF40332Au,     // #2A3340: shoulder chips, empty segments, the switch track
    .seg_off = 0xFF40332Au,
    .band = 0x00000000u,     // (no bands: the plate is one)
    .panel = 0x00000000u,
    .accent = 0xFFEAC47Eu,
    .frames = 1,
};
static const MenuTheme menu_theme_aaa = {
    .plate = 0xB0000000u,    // the game behind at 69 % dim (design 2)
    .text = 0xFFF2F2F2u,
    .dim = 0xFFB4AAA0u,      // #A0AAB4
    .sel_bg = 0xD0A0602Cu,   // #2C60A0 at 82 %
    .sel_fg = 0xFFFFFFFFu,
    .title = 0xFF3CBEFFu,    // amber #FFBE3C
    .frame = 0xFFF0B45Au,    // blue #5AB4F0: section headers, the tab underline
    .note = 0xFFDCDCDCu,
    .alt = 0xFFF1A8DEu,
    .game_dim = 0x00000000u,
    .chip = 0xFF4A4038u,     // #38404A
    .seg_off = 0xFF4A4038u,
    .band = 0x60000000u,     // header and footer bands, darker
    .panel = 0x80201812u,    // the description panel's plate
    .accent = 0xFFF0B45Au,
    .frames = 0,
};
typedef struct { VkCommandBuffer cb; const MenuLayout *L; int k, body, small; } MenuPen;
static void mrect(const MenuPen *p, int x, int y, int w, int h, uint32_t c) {
    gfxhost__rect_draw(p->cb, p->L->ox + x * p->k, p->L->oy + y * p->k, w * p->k, h * p->k, c);
}
static void mframe(const MenuPen *p, MenuRect r, uint32_t c) {
    mrect(p, r.x, r.y, r.w, 1, c), mrect(p, r.x, r.y + r.h - 1, r.w, 1, c);
    mrect(p, r.x, r.y + 1, 1, r.h - 2, c), mrect(p, r.x + r.w - 1, r.y + 1, 1, r.h - 2, c);
}
// text in a menu face (gfxhost__menu_face): a pixel face at k, a smooth face at its own scale, centred in the pixel
// face's row; returns the width in cells
static int mtext(const MenuPen *p, int mf, const char *s, int x, int y, uint32_t c) {
    int face = mf & 0xFF, k = p->k, px = p->L->ox + x * k, py = p->L->oy + y * k;
    if (gfxhost__ui_pixel(face)) return prop_line(p->cb, face, s, px, py, 2 * k, c) / k;
    int s2 = gfxhost__menu_face_s2(mf), cellh = ((mf >> 16) & 1 ? 11 : 13) * k;
    return (prop_line(p->cb, face, s, px, py + (cellh - gfxhost__ui_rh(face, s2)) / 2, s2, c) + k - 1) / k;
}
static void mtext_fit(const MenuPen *p, int mf, const char *s, int x, int y, int w, uint32_t c) {
    char f[160];
    gfxhost__menu_fit(mf, s, w, f, sizeof f);
    mtext(p, mf, f, x, y, c);
}
static int tw(int mf, const char *s) { return gfxhost__menu_tw(mf, s); }

// How long the cursor row has shown this value (the marquee's clock, step 8): restarts when the row, its page, its value or
// the language (the i18n epoch) changes. NXGLUE_DEBUG_TEST=menu_marquee_ms fixes it (shots of one marquee frame; debug).
static uint32_t marquee_ms(const MenuView *v, const char *value) {
    static int fixed = -2;
    static uint64_t key, t0;
    if (fixed == -2) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:menu_marquee_ms"); fixed = e && *e ? atoi(e) : -1; }
    if (fixed >= 0) return (uint32_t)fixed;
    uint64_t h = 1469598103934665603ull;
    for (const char *s = value; *s; s++) h = (h ^ (uint8_t)*s) * 1099511628211ull;
    h ^= (uint64_t)(uint32_t)v->sel << 32 ^ (uint64_t)(uint32_t)v->tab << 16 ^ (uint64_t)v->sub << 8 ^ gfxhost__i18n_epoch();
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
    if (h != key) key = h, t0 = now;
    return (uint32_t)(now - t0);
}

// the restart mark (amber loop arrow, design 2): a 7 x 7 ring open at the top right with a tick; rebuild adds a dot
static void restart_mark(const MenuPen *p, int x, int y, uint32_t c, bool rebuild) {
    mrect(p, x, y + 1, 1, 5, c), mrect(p, x + 6, y + 2, 1, 4, c);   // (the sides)
    mrect(p, x + 1, y, 3, 1, c), mrect(p, x + 1, y + 6, 5, 1, c);   // (the top, open to the right; the bottom)
    mrect(p, x + 4, y - 1, 1, 3, c), mrect(p, x + 5, y, 1, 1, c);   // (the arrow's tick)
    if (rebuild) mrect(p, x + 3, y + 3, 1, 1, c);
}

// the footer legend: the '*' / '#' marks drawn as the rows' own restart glyph (7 wide), so row and legend match
static int legend_w(int mf, const char *s) {
    int w = 0; char seg[160]; int n = 0;
    for (const char *c = s;; c++) {
        if (*c == '*' || *c == '#' || !*c) { seg[n] = 0; w += n ? tw(mf, seg) : 0; n = 0; if (!*c) break; w += 8; }
        else if (n < (int)sizeof seg - 1) seg[n++] = *c;
    }
    return w;
}
static void legend_draw(const MenuPen *p, int mf, const char *s, int x, int y, uint32_t col, uint32_t mark) {
    char seg[160]; int n = 0;
    for (const char *c = s;; c++) {
        if (*c == '*' || *c == '#' || !*c) {
            seg[n] = 0;
            if (n) x += mtext(p, mf, seg, x, y, col);
            n = 0;
            if (!*c) break;
            restart_mark(p, x, y + 3, mark, *c == '#'), x += 8;
        } else if (n < (int)sizeof seg - 1) seg[n++] = *c;
    }
}

static void menu_row_draw(const MenuPen *p, const MenuTheme *T, const MenuView *v, int i, int ry) {
    const MenuLayout *L = p->L;
    const MenuViewRow *r = &v->rows[i];
    int x0 = L->list.x, ty = ry + 3;
    if (r->kind == MV_HEADER) {   // a section header: small capitals-sized text in the accent, a rule to its right
        int w = mtext(p, p->small, r->label, x0 + 2, ty + 1, T->frame);
        mrect(p, x0 + 2 + w + 6, ry + MENU_ROW_H / 2, L->list.w - w - 10, 1, T->chip);
        return;
    }
    bool sel = i == v->sel, locked = (r->flags & MV_F_LOCKED) != 0, pend = (r->flags & MV_F_PENDING) != 0;
    bool info = r->kind == MV_INFO;   // (a Now line: dim like a locked value, no arrows, no "locked" word)
    int vx = x0 + L->value_x, vw = L->value_w;
    if (sel) {   // the cursor: the blue plate with a white bar at its left (colour is never the only sign)
        mrect(p, x0, ry, L->list.w, MENU_ROW_H, T->sel_bg);
        mrect(p, x0, ry, T->frames ? 2 : 1, MENU_ROW_H, T->sel_fg);
    }
    uint32_t fg = sel ? T->sel_fg : locked || info ? T->dim : T->text, accent = sel ? T->sel_fg : T->title;
    if (r->mark == '*' || r->mark == '#') restart_mark(p, x0 + 3, ry + 6, accent, r->mark == '#');
    bool wide_label = r->kind == MV_LINK;
    int lw = (wide_label ? L->list.w - 20 : L->value_x - 4) - L->label_x;
    mtext_fit(p, p->body, r->label, x0 + L->label_x, ty, lw, fg);
    switch (r->kind) {
    case MV_LINK:
        mtext(p, p->body, ">", x0 + L->list.w - 10, ty, sel ? T->sel_fg : T->dim);
        break;
    case MV_ACTION: {   // a button: a plate across the value column, its word centred
        const char *t = (r->flags & MV_F_ARMED) ? gfxhost__tr("Press again to confirm") : r->value[0] ? r->value : gfxhost__tr("Select");
        mrect(p, vx, ry + 2, vw, MENU_ROW_H - 4, sel ? T->sel_fg : T->chip);
        if (T->frames) mframe(p, (MenuRect){vx, ry + 2, vw, MENU_ROW_H - 4}, sel ? T->sel_fg : T->frame);
        char f[160];
        gfxhost__menu_fit(p->body, t, vw - 8, f, sizeof f);
        mtext(p, p->body, f, vx + (vw - tw(p->body, f)) / 2, ty, sel ? T->sel_bg : (r->flags & MV_F_ARMED) ? T->title : T->text);
        break;
    }
    case MV_TOGGLE: {   // a switch at the value column's left (owner 11-28), then On / Off
        int sw = 22, sh = 10, sy = ry + (MENU_ROW_H - sh) / 2;
        mrect(p, vx, sy, sw, sh, locked ? T->chip : r->on ? (sel ? T->sel_fg : T->frame) : T->chip);
        mrect(p, r->on ? vx + sw - 9 : vx + 2, sy + 2, 7, sh - 4, r->on ? T->sel_bg : (sel ? T->sel_fg : T->dim));
        mtext_fit(p, p->body, r->value, vx + sw + 8, ty, vw - sw - 8, pend ? accent : fg);
        break;
    }
    case MV_RANGE: {   // a slider: the bar, the knob at the value's place, the number with its unit at the right
        int numw = L->num_w > 0 ? L->num_w : 48, bw = vw - numw - 8, by = ry + MENU_ROW_H / 2 - 1, f = r->frac < 0 ? 0 : r->frac > 1000 ? 1000 : r->frac;
        int kx = vx + (bw - 4) * f / 1000;
        mrect(p, vx, by, bw, 3, T->seg_off);
        mrect(p, vx, by, kx - vx + 2, 3, sel ? T->sel_fg : locked ? T->dim : T->frame);
        mrect(p, kx, ry + 4, 4, MENU_ROW_H - 8, sel ? T->sel_fg : locked ? T->dim : T->text);
        char nb[64];
        gfxhost__menu_fit(p->body, r->value, numw, nb, sizeof nb);
        mtext(p, p->body, nb, vx + vw - tw(p->body, nb), ty, pend ? accent : fg);
        break;
    }
    default: {   // a choice: "<  value  >", the value centred, the arrows faint until the row is selected; too wide: the ladder (step 8)
        uint32_t ac = sel ? T->sel_fg : T->chip;
        int mark_room = locked ? 12 + tw(p->small, "locked") : 8;   // (the changed mark at x - 7, "locked" left of it)
        MenuValueFit f;
        gfxhost__menu_value_fit(p->body, L, tw(p->body, r->label), mark_room, r->value, r->value_short, sel, sel ? marquee_ms(v, r->value) : 0, &f);
        vx = x0 + f.x, vw = f.w;
        if (!locked && !info) mtext(p, p->body, "<", vx, ty, ac), mtext(p, p->body, ">", vx + vw - 6, ty, ac);   // (a locked value does not step)
        if (f.mode == MENU_FIT_MARQUEE) {   // (clipped to the text room; the full window again after)
            VkRect2D sc = {{L->ox + (x0 + f.tx) * p->k, L->oy + ry * p->k}, {(uint32_t)(f.tw * p->k), (uint32_t)(MENU_ROW_H * p->k)}};
            rec_CmdSetScissor(p->cb, 0, 1, &sc);
            mtext(p, p->body, f.text, x0 + f.tx - f.scroll, ty, pend ? accent : fg);
            VkRect2D all = {{0, 0}, g_vk.sc_extent};
            rec_CmdSetScissor(p->cb, 0, 1, &all);
        } else {
            int w = tw(p->body, f.text);
            mtext(p, p->body, f.text, x0 + f.tx + (f.tw - w) / 2, ty, pend ? accent : fg);
        }
        break;
    }
    }
    if (r->flags & MV_F_CHANGED) mrect(p, vx - 7, ry + 7, 3, 3, accent);   // (not the default: the amber square; left of a grown column too)
    if (locked) mtext(p, p->small, "locked", vx - 12 - tw(p->small, "locked"), ry + 4, sel ? T->sel_fg : T->dim);   // (left of the changed mark)
}

// The description panel's cost block (settings format 1.1: "gpu:N,cpu:N,vram:N[;note]", hints by rule, 0..3): three
// labelled 3-segment bars; an empty cost reads "not measured" (never a made-up figure). Returns the lines it took.
static int cost_block(const MenuPen *p, const MenuTheme *T, const char *cost, int x, int y, int w) {
    mtext(p, p->small, gfxhost__tr("PERFORMANCE COST"), x, y, T->dim);
    if (!cost || !cost[0]) { mtext(p, p->small, gfxhost__tr("not measured"), x, y + 11, T->dim); return 2; }
    static const char *const keys[3] = {"gpu:", "cpu:", "vram:"}, *const names[3] = {"GPU", "CPU", "VRAM"};
    int cx = x, col = w / 3;
    for (int i = 0; i < 3; i++, cx += col) {
        const char *at = strstr(cost, keys[i]);
        int n = at ? at[strlen(keys[i])] - '0' : 0;
        n = n < 0 ? 0 : n > 3 ? 3 : n;
        int lw = mtext(p, p->small, names[i], cx, y + 11, T->text);
        for (int s = 0; s < 3; s++) mrect(p, cx + lw + 4 + s * 6, y + 13, 5, 6, s < n ? T->title : T->seg_off);
    }
    const char *note = strchr(cost, ';');
    if (note && note[1] && strncmp(note + 1, "ev:", 3)) { mtext_fit(p, p->small, note + 1, x, y + 22, w, T->dim); return 3; }
    return 2;
}

// The HDR calibration screen (stage 2, hdr_cal.h; layout A as approved 11-28) in the menu's place, with the menu's faces
// and row widgets (the slider under each card). Page 1: black everywhere but the two cards, which the encode pass draws
// straight to PQ over these pixels (device.c, the logo mask); a frame around the chosen card, outside it. Page 2: the game
// dimmed, a mid-grey card with sample menu text, a HUD line and a white swatch, shown at the candidate paper white.
static void cal_row(const MenuPen *p, const MenuTheme *T, const MenuView *v, int i, int x, int y, int w) {
    MenuLayout L2 = *p->L;
    L2.list = (MenuRect){x, y, w, MENU_ROW_H};
    L2.label_x = 6, L2.value_x = w / 4, L2.value_w = w - L2.value_x - 6, L2.num_w = 76;
    MenuPen p2 = *p;
    p2.L = &L2;
    menu_row_draw(&p2, T, v, i, y);
}
static void cal_draw(const MenuPen *p, const MenuTheme *T, const MenuView *v, int W, int H) {
    const MenuLayout *L = p->L;
    int k = L->s.k;
    VkCommandBuffer cb = p->cb;
    gfxhost__rect_draw(cb, 0, 0, W, H, v->cal == HDR_CAL_RANGE ? 0xFF000000u : 0xB0000000u);
    if (v->theme == MENU_THEME_AAA) gfxhost__title_draw(cb, v->cal_title, L->ox + L->head.x * k, L->oy + L->head.y * k, gfxhost__menu_s2(UI_FACE_TITLE, k), T->text);
    else mtext(p, p->body, v->cal_title, L->head.x, L->head.y + 2, T->frame);
    char f[160];
    gfxhost__menu_fit(p->small, v->cal_display, L->head.w / 2, f, sizeof f);
    mtext(p, p->small, f, L->head.x + L->head.w - tw(p->small, f), L->head.y + 4, T->dim);
    int below = 0;
    if (v->cal == HDR_CAL_RANGE) {
        HdrCalRect cr[2];
        gfxhost__hdr_cal_cards(W, H, cr);
        for (int i = 0; i < 2 && i < v->nrows; i++) {
            int cx = (cr[i].x - L->ox) / k, cy = (cr[i].y - L->oy) / k, cw = (cr[i].w + k - 1) / k + 1, ch = (cr[i].h + k - 1) / k + 1;
            MenuRect fr = {cx - 4, cy - 4, cw + 8, ch + 8};   // (outside the card: the pattern owns its pixels)
            if (i == v->sel) mframe(p, fr, T->accent), mframe(p, (MenuRect){fr.x - 1, fr.y - 1, fr.w + 2, fr.h + 2}, T->accent);
            else if (T->frames) mframe(p, fr, T->chip);
            cal_row(p, T, v, i, fr.x, fr.y + fr.h + 4, fr.w);
            below = fr.y + fr.h + 4 + MENU_ROW_H;
        }
    } else {
        int cw = (L->panel.w * 2) / 5, ch = L->panel.h * 3 / 10, cx = L->panel.x + (L->panel.w - cw) / 2, cy = L->panel.y + L->panel.h * 2 / 5 - ch / 2;
        if (T->frames) mframe(p, (MenuRect){cx - 2, cy - 2, cw + 4, ch + 4}, T->frame);
        mrect(p, cx, cy, cw, ch, 0xFF7F7F7Fu);   // (mid grey: SDR 50 %)
        int y = cy + 8;
        if (v->theme == MENU_THEME_AAA) gfxhost__title_draw(cb, "nxglue", L->ox + (cx + 8) * k, L->oy + y * k, gfxhost__menu_s2(UI_FACE_TITLE, k), T->text);
        else mtext(p, p->body, "nxglue", cx + 8, y, T->text);
        y += 22;
        mtext_fit(p, p->body, gfxhost__tr("Resume   Settings   Quit"), cx + 8, y, cw - 16, T->text);
        y += 18;
        mtext_fit(p, p->small, "60 fps  16.7 ms  GPU 9.8 ms", cx + 8, y, cw - 16, T->title);
        mrect(p, cx + cw - 40, cy + 8, 32, 24, 0xFFFFFFFFu);   // (white: SDR white = the paper white)
        if (v->nrows) cal_row(p, T, v, 0, cx - 2, cy + ch + 8, cw + 4);
        below = cy + ch + 8 + MENU_ROW_H;
    }
    // what to do, the known limit, the override note: wrapped and centred in the content under the cards
    char wr[6][128];
    int x = L->panel.x + 8, w = L->panel.w - 16, y = below + 10;
    for (int i = 0; i < v->cal_nlines; i++) {
        int n = gfxhost__menu_wrap(p->small, v->cal_lines[i], w, wr, 6);
        for (int j = 0; j < n && y + 11 < L->footer.y - 2; j++, y += 11) mtext(p, p->small, wr[j], x + (w - tw(p->small, wr[j])) / 2, y, i == 0 ? T->text : T->dim);
        y += 4;
    }
    const MenuRect *ft = &L->footer;
    if (T->frames) mrect(p, ft->x, ft->y - 2, ft->w, 1, T->chip);
    mtext(p, p->small, v->hints, ft->x + 2, ft->y + 3, T->dim);
}

void gfxhost__menu_draw(VkCommandBuffer cb) {
    static MenuView v;  // (the render thread's copy: one present at a time)
    if (!gfxhost__menu_view(&v) || hud_failed) return;
    int W = (int)g_vk.sc_extent.width, H = (int)g_vk.sc_extent.height;
    gfxhost__menu_win_w = W, gfxhost__menu_win_h = H;   // (menu.c scrolls by the rows this window shows)
    if (v.peek) return;   // (hold WEST: the game, nothing over it)
    const MenuTheme *T = v.theme == MENU_THEME_AAA ? &menu_theme_aaa : &menu_theme_pixel;
    static MenuLayout L;
    gfxhost__menu_layout(&v, W, H, gfxhost__menu_size_now(), &L);
    MenuPen pen = {cb, &L, L.s.k, gfxhost__menu_face(v.theme, 0, L.s.k), gfxhost__menu_face(v.theme, 1, L.s.k)}, *p = &pen;
    if (v.cal) { cal_draw(p, T, &v, W, H); return; }   // (HDR stage 2: the calibration screen in the menu's place)
    // the backdrop: the game dimmed (part c: the held frame, blurred once); the content plate; the bands
    if (T->game_dim) gfxhost__rect_draw(cb, 0, 0, W, H, T->game_dim);
    if (T->frames) {
        MenuRect c = {L.panel.x + 2, L.panel.y + 1, L.panel.w - 4, L.panel.h - 2};
        mrect(p, c.x, c.y, c.w, c.h, T->plate), mframe(p, c, T->frame);
    } else {
        gfxhost__rect_draw(cb, 0, 0, W, H, T->plate);
        gfxhost__rect_draw(cb, 0, 0, W, L.oy + (L.head.y + L.head.h) * L.s.k, T->band);
        gfxhost__rect_draw(cb, 0, L.oy + (L.footer.y - 2) * L.s.k, W, H, T->band);
    }
    // the header: the title line, then the tab strip (LB / RB chips; the active tab a blue block (Pixel) or underlined (AAA))
    const MenuRect *tb = &L.tabs;
    if (L.tabs.y > L.head.y) {
        const char *st = gfxhost__tr("Settings");
        if (v.theme == MENU_THEME_AAA) gfxhost__title_draw(cb, st, L.ox + L.head.x * L.s.k, L.oy + L.head.y * L.s.k, gfxhost__menu_s2(UI_FACE_TITLE, L.s.k), T->text);
        else mtext(p, p->body, st, L.head.x, L.head.y + 2, T->frame);
    }
    mrect(p, L.lchip.x, L.lchip.y, L.lchip.w, L.lchip.h, T->chip), mrect(p, L.rchip.x, L.rchip.y, L.rchip.w, L.rchip.h, T->chip);
    mtext(p, p->small, "LB", L.lchip.x + (L.lchip.w - tw(p->small, "LB")) / 2, L.lchip.y + 2, T->text);
    mtext(p, p->small, "RB", L.rchip.x + (L.rchip.w - tw(p->small, "RB")) / 2, L.rchip.y + 2, T->text);
    for (int i = L.tab_first; i <= L.tab_last && i < v.ntabs; i++) {
        MenuRect r = L.tab[i];
        bool act = i == v.tab;
        if (act && T->frames) mrect(p, r.x, r.y, r.w, r.h, T->sel_bg);
        if (act && !T->frames) mrect(p, r.x + 4, r.y + r.h - 2, r.w - 8, 2, T->accent);
        char f[64];
        gfxhost__menu_fit(p->body, v.tabs[i], r.w - 4, f, sizeof f);
        mtext(p, p->body, f, r.x + (r.w - tw(p->body, f)) / 2, r.y + 3, act ? T->sel_fg : T->dim);
    }
    if (L.more_left) mtext(p, p->body, "<", L.lchip.x + L.lchip.w + 4, tb->y + 3, T->dim);
    if (L.more_right) mtext(p, p->body, ">", L.rchip.x - 8, tb->y + 3, T->dim);
    mrect(p, tb->x, tb->y + tb->h, tb->w, T->frames ? 2 : 1, T->frames ? T->sel_bg : T->chip);
    // the rows (the Advanced sub-list in its own frame, titled)
    if (v.sub) {
        MenuRect f = {L.list.x - 2, L.list.y - 2, L.list.w + 9, L.list.h + 3};
        mframe(p, f, T->alt);
        const char *adv = gfxhost__tr("Advanced");   // (titled in the tab strip, right, before the RB chip)
        int w = tw(p->body, adv) + 8, x = L.rchip.x - 4 - w - (L.more_right ? 10 : 0);
        mrect(p, x, tb->y, w, tb->h, T->frames ? T->plate : T->chip);
        mtext(p, p->body, adv, x + 4, tb->y + 3, T->alt);
    }
    int end = v.nrows < v.top + L.vis ? v.nrows : v.top + L.vis;
    for (int i = v.top; i < end; i++) menu_row_draw(p, T, &v, i, L.list.y + (i - v.top) * MENU_ROW_H);
    if (v.nrows > L.vis) {   // the scrollbar
        int tx = L.list.x + L.list.w + 2, th = L.vis * MENU_ROW_H, kh = th * L.vis / v.nrows;
        if (kh < 6) kh = 6;
        int ky = L.list.y + (th - kh) * v.top / (v.nrows - L.vis);
        mrect(p, tx, L.list.y, 3, th, T->chip), mrect(p, tx, ky, 3, kh, T->frame);
    }
    // the description panel (or its strip): the cursor row's title, its help, the cost block, then the facts and notes
    const MenuRect *hp = &L.help;
    if (T->panel) mrect(p, hp->x, hp->y, hp->w, hp->h, T->panel);
    if (T->frames) mframe(p, *hp, T->note);
    int x = hp->x + 6, w = hp->w - 12, y = hp->y + 4;
    if (v.sel_title[0]) mtext_fit(p, p->body, v.sel_title, x, y, L.strip ? w / 2 : w, T->text);
    char wr[MENU_VIEW_NOTES + 12][128];
    if (L.strip) {   // (the strip: the title and the cost on one line, then the help)
        char c[96];
        snprintf(c, sizeof c, "%s: %s", gfxhost__tr("Cost"), v.cost[0] ? v.cost : gfxhost__tr("not measured"));
        mtext_fit(p, p->small, c, x + w / 2 + 4, y + 2, w / 2 - 4, T->dim);
        int n = v.help[0] ? gfxhost__menu_wrap(p->small, v.help, w, wr, L.help_lines) : 0, line = 0;
        char wn[8][128];   // (the notes wrap too, in the lines the help leaves)
        for (int i = 0; i < v.nnotes && line < L.help_lines - n; i++) {
            int left = L.help_lines - n - line, k = gfxhost__menu_wrap(p->small, v.notes[i], w, wn, left < 8 ? left : 8);
            for (int j = 0; j < k; j++, line++) mtext(p, p->small, wn[j], x, y + 16 + line * 11, T->text);
        }
        for (int i = 0; i < n && line < L.help_lines; i++, line++) mtext(p, p->small, wr[i], x, y + 16 + line * 11, T->dim);
    } else {
        y += 18;
        int room = (hp->y + hp->h - 4 - y) / 11 - 5;   // (the help's lines: what the cost block and the facts leave)
        int n = v.help[0] && room > 0 ? gfxhost__menu_wrap(p->small, v.help, w, wr, room < MENU_VIEW_NOTES + 12 ? room : MENU_VIEW_NOTES + 12) : 0;
        for (int i = 0; i < n; i++, y += 11) mtext(p, p->small, wr[i], x, y, T->dim);
        y += 6;
        if (v.sel_title[0] && v.applies[0]) y += 11 * cost_block(p, T, v.cost, x, y, w) + 4;
        // (the applies line and the notes wrap in the panel's width, as the help does; '..' only when the panel is full)
        int bottom = hp->y + hp->h - 2;
        for (int i = -1; i < v.nnotes && y + 11 <= bottom; i++) {
            const char *s = i < 0 ? v.applies : v.notes[i];
            if (!s[0]) continue;
            if (i < 0 && v.sel >= 0 && v.sel < v.nrows && (v.rows[v.sel].mark == '*' || v.rows[v.sel].mark == '#')) continue;   // (the row's mark and the footer legend say it)
            int left = (bottom - y) / 11, cap = MENU_VIEW_NOTES + 12;
            int k = gfxhost__menu_wrap(p->small, s, w, wr, left < cap ? left : cap);
            for (int j = 0; j < k; j++, y += 11) mtext(p, p->small, wr[j], x, y, T->text);
        }
    }
    // the footer: the button words on the left; on the right the status (changes waiting), else the marks' legend
    const MenuRect *ft = &L.footer;
    if (T->frames) mrect(p, ft->x, ft->y - 2, ft->w, 1, T->chip);
    int hw = mtext(p, p->small, v.hints, ft->x + 2, ft->y + 3, T->dim);
    const char *right = v.status[0] ? v.status : v.pending[0] ? v.pending : v.legend;
    if (right[0]) {
        char f[160];
        gfxhost__menu_fit(p->small, right, ft->w - hw - 16, f, sizeof f);
        if (v.status[0] || v.pending[0]) mtext(p, p->small, f, ft->x + ft->w - 2 - tw(p->small, f), ft->y + 3, T->title);
        else legend_draw(p, p->small, f, ft->x + ft->w - 2 - legend_w(p->small, f), ft->y + 3, T->dim, T->title);
    }
    if (v.prompt) {   // q11: keep or revert (part c: the set-wide countdown)
        MenuRect r = L.prompt;
        mrect(p, r.x, r.y, r.w, r.h, 0xFF1A130Eu);
        mframe(p, r, T->note);
        char f[128], s[64];
        gfxhost__menu_fit(p->body, v.prompt_text, r.w - 12, f, sizeof f);
        mtext(p, p->body, f, r.x + (r.w - tw(p->body, f)) / 2, r.y + 10, T->text);
        gfxhost__trf(s, sizeof s, "Reverting in %1$d s", (GfxhostArg[]){TR_D(v.prompt_s)}, 1);
        mtext(p, p->small, s, r.x + (r.w - tw(p->small, s)) / 2, r.y + 30, T->title);
        const char *k = "A  keep        B  revert";
        mtext(p, p->small, k, r.x + (r.w - tw(p->small, k)) / 2, r.y + 46, T->dim);
    }
}

// On-screen notices (gfxhost_toast.h, src/nvn/toast.c): in the corner the port chose (gfxhost_toast_mode; bottom-left by
// default), one box each in its severity's colour, the errors nearest the corner, the newest of a stack nearest it;
// drawn with the HUD off too (device.c: `if (gfxhost__toast_live) gfxhost__toast_draw(cb)`), after the HUD and before
// the menu. The font is the overlay's ladder rung at the medium size or more (one rung above the small one). A box has a blank column
// each side and a 5 px strip of its background above and below the text (TOAST_PAD).
#define TOAST_BG_WARN  0xE0005A8Cu  // dark amber (the low byte is red)
#define TOAST_BG_ERROR 0xE0141496u  // dark red
#define TOAST_PAD 5                 // pixels of padding above and below the rows
void gfxhost__toast_draw(VkCommandBuffer cb) {
    static ToastSnap snap;  // (the render thread's copy: one present at a time; kept when a poster holds the lock)
    gfxhost__toast_frame(gfxhost__now_ns(), &snap);
    if (snap.n <= 0 || hud_failed) return;
    int size = gfxhost__hud_size > HUD_MEDIUM ? gfxhost__hud_size : HUD_MEDIUM;
    HudRung rung = gfxhost__hud_rung(g_vk.sc_extent.height, size);
    int s2 = rung.s2;
    int margin = 2 * s2, W = (int)g_vk.sc_extent.width, H = (int)g_vk.sc_extent.height;
    bool top = snap.place & GFXHOST_TOAST_TOP, right = snap.place & GFXHOST_TOAST_RIGHT;
    int y = top ? margin : H - margin;   // the stack grows away from its corner; snap.t[n - 1] (an error, else the newest) is nearest
    // the HUD in the same corner: the stack starts beyond its box, one text pixel clear
    if (gfxhost__hud_mode > 0 && hud_placed.corner >= 0 && (hud_placed.corner & 1) == (right ? 1 : 0) &&
        (hud_placed.corner >> 1 & 1) == (top ? 0 : 1))
        y = top ? y + hud_placed.h + s2 : y - hud_placed.h - s2;
    for (int i = snap.n - 1; i >= 0; i--) {
        char rows[2][TOAST_COLS + 12];
        int nc = 0, nr = gfxhost__toast_rows(&snap.t[i], rows, &nc), ofc = gfxhost__ui_face_for(rung.face, rows[0]);
        (void)nc;   // (the text is proportional: the box is as wide as its widest row)
        if (nr > 1) ofc = gfxhost__ui_face_for(ofc, rows[1]);   // (Tiny5 lacks a letter of the notice: the box is m5x7)
        int bw = gfxhost__ui_text_w(ofc, s2, rows[0]);
        if (nr > 1 && gfxhost__ui_text_w(ofc, s2, rows[1]) > bw) bw = gfxhost__ui_text_w(ofc, s2, rows[1]);
        int bh = nr * gfxhost__ui_rh(ofc, s2) + 2 * TOAST_PAD;
        int by = top ? y : y - bh;
        if (by < 0 || by + bh > H) break;
        int bx = right ? W - margin - bw : margin;
        if (bx < 0) bx = 0;
        uint32_t sev = snap.t[i].sev, bg = sev >= HOSTNOTICE_ERROR ? TOAST_BG_ERROR : sev == HOSTNOTICE_WARN ? TOAST_BG_WARN : HUD_COL_BG;
        gfxhost__rect_draw(cb, bx, by, bw, bh, bg);   // (the box, then each row's glyphs over it)
        for (int r = 0; r < nr; r++)
            prop_line(cb, ofc, rows[r], bx, by + TOAST_PAD + r * gfxhost__ui_rh(ofc, s2), s2, HUD_COL_FG);
        y = top ? y + bh + s2 : y - bh - s2;  // (the gap between boxes: one text pixel)
    }
}
