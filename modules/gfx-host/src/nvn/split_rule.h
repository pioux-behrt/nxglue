// SPDX-License-Identifier: MIT
// The scene / UI split's classifier (research/scene-ui-split-20261129.md §3.3, stage S1: detection and logging only).
// Pure: no Vulkan, no globals. One frame's recorded pass list in, the answer out: the final chain (the presented
// target and the targets pure copies into it read), the UI base U (the chain member furthest from the present), the
// scene depth, U's draws by class, the shape (A: U holds no scene draws; B: scene and UI share U, with the split
// marker) and each target's class (UI: the chain; scene: every other scalable colour target).
// The executor side (vulkan/exec_split.c, NXGLUE_DEBUG_LOG=split_log) records the passes; tests/core/t_core_split.c the cases.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SPLIT_MAX_TARGETS 64
#define SPLIT_MAX_PASSES 512
#define SPLIT_MAX_CHAIN 8
#define SPLIT_NO 0xFFFFu     // no target (a pass without depth; a draw pass's src with no composite draw)
#define SPLIT_MANY 0xFFFEu   // (src) the pass's composite draws sample more than one target

// why a colour target is not scalable (SplitTarget.why)
enum {
    SPLIT_WHY_SCALABLE = 0,   // scalable at the frame's scale
    SPLIT_WHY_OFF,            // NXGLUE_DEBUG_FEATURE=-scale
    SPLIT_WHY_TYPE,           // not a 2D / 2D array texture
    SPLIT_WHY_MSAA,           // multisampled
    SPLIT_WHY_SMALL,          // under 32x16
    SPLIT_WHY_SHAPE,          // not 16:9 nor a frame fraction
    SPLIT_WHY_FLAG,           // frame-shaped, but no render-target flag and not promoted
    SPLIT_WHY_GROUP,          // scalable in a scale group of its own (the shadow maps')
    SPLIT_WHY_N
};

typedef struct {
    uint64_t id;          // identity across frames (the executor: guest address ^ format)
    uint32_t w, h, fmt;   // the guest size and format
    uint32_t bpp;         // host bytes a texel (the MB estimate)
    uint8_t depth;        // a depth / stencil target
    uint8_t why;          // SPLIT_WHY_* (colour targets)
} SplitTarget;

// A pass: a run of draws into one colour target 0 with one depth binding, or one copy command.
// A draw is, in this order: composite (it covers the target and samples a target written earlier this frame),
// depth-tested (depth test on, a depth target bound), mixed (samples a frame target, not full, not depth-tested),
// else UI-like (samples no target of this frame). Depth-tested draws are scene draws when the pass's depth is the
// frame's scene depth, UI-like otherwise; mixed draws count as scene (the bias: unsure = scene).
typedef struct {
    uint16_t tgt, depth;   // colour target 0, depth target (SPLIT_NO): indices into the target table
    uint16_t src;          // copy: the source; draws: the one target the composite draws sample (SPLIT_NO, SPLIT_MANY)
    uint8_t copy;          // a copy command tgt <- src (no draws)
    uint32_t draws, ztest, comp, mixed, ui;
    uint32_t z_before_comp;   // depth-tested draws before the pass's first composite draw (all of them with none)
    // the UI-like draws after the pass's last non-UI draw, depth-tested draws taken as non-UI (z) or as UI (nz), and
    // the first of those draws' fragment-shader hash; first_fs: the pass's first draw's
    uint32_t tail_z, tail_nz;
    uint64_t tail_z_fs, tail_nz_fs, first_fs;
} SplitPass;

typedef struct {
    const SplitTarget *t;
    int nt;
    const SplitPass *p;
    int np;
    int presented;       // the presented target's index (-1: none)
    uint32_t ui_lines;   // the port's UI lines (GFXHOST_UI_LINES; 0: no size shortcut)
    bool overflow;       // the recorder ran out of table (no answer)
} SplitIn;

enum { SPLIT_SHAPE_NONE = 0, SPLIT_SHAPE_A, SPLIT_SHAPE_B };
enum { SPLIT_NONE_OK = 0, SPLIT_NONE_NO_PRESENT, SPLIT_NONE_OVERFLOW, SPLIT_NONE_NO_DRAWS, SPLIT_NONE_NO_SCENE };
enum { SPLIT_CLASS_NONE = 0, SPLIT_CLASS_SCENE, SPLIT_CLASS_UI };

typedef struct {
    int shape, why_none;          // SPLIT_SHAPE_*, SPLIT_NONE_* (shape NONE)
    int chain[SPLIT_MAX_CHAIN];   // the final chain: [0] the presented target, [nchain - 1] the UI base
    int nchain;
    int ui_base, scene_depth;     // target indices (-1: none)
    uint32_t scene_depth_draws;   // depth-tested draws against the scene depth, all targets
    uint32_t u_scene, u_comp, u_ui;   // the UI base's draws by class
    int marker_pass;              // shape B: the pass of U's last scene or composite draw (-1)
    uint64_t marker_fs;           // shape B: the first UI draw after it: its fragment-shader hash (0: none)
    uint64_t marker;              // shape B: the marker (marker_fs and "the depth binding leaves the scene depth")
    uint8_t cls[SPLIT_MAX_TARGETS];   // SPLIT_CLASS_* per target
    uint8_t by_size[SPLIT_MAX_TARGETS];   // UI class by the size shortcut (guest lines = UI lines, scene smaller)
    uint32_t n_scene, n_ui;       // targets per class
    uint64_t key;                 // the answer's identity (flip counting): shape, chain and scene depth by size + format (not ids), marker
} SplitOut;

void split_rule(const SplitIn *in, SplitOut *o);
const char *split_why_name(int why);
const char *split_none_name(int why_none);
