// SPDX-License-Identifier: MIT
// gfx-host: the scene size watch ([drs] lines; drs_watch.c) and the lever registry behind include/gfxhost_drs.h
// (CONTRACTS §1.46, HOST_ABI 37). proposals/gfx-host/20261204-game-drs-lever.md (owner 12-04: game DRS off must be checked, not assumed).
//
// What it watches: the largest colour target (attachment 0, the game's own size) of the render passes that also have a
// depth target, per frame: the game's scene. The executor (vulkan/exec_pass.c begin_pass) hands each such pass to
// gfxhost__drs_pass (inline: one multiply and one compare per render pass, never per draw); the present
// (vulkan/device.c backend_present_now, not on a repeated frame) calls gfxhost__drs_frame_end once a frame, which
// closes the frame. A new size counts once it held GFXHOST__DRS_HOLD frames in a row (scene cuts and one-off passes
// do not count); then one line, and only then:
//   [drs] scene size WxH at frame N (game DRS <on|off>, lever <name>)                      (the first size)
//   [drs] scene size change WxH -> WxH at frame N (game DRS <on|off>, lever <name>): <moved|other target>
//   [drs] scene size change IxJ -> WxH at frame N (game DRS <on|off>, lever <name>; before the first size: its image's size): moved
// (the last one right after the first size line, when that first size is a smaller view of a larger image IxJ of the same
// shape: the game's own scaler stepped down before the watch counted a size; 12-05 gate drsdet-g01, an arm64 board run:
// a 1408x792 scene in its 1920x1080 image at frame 210, no change line)
// moved = the same shape (width:height within 3 %) at another size, what a game's own dynamic resolution does; other
// target = another shape (a different pass became the largest). With game DRS off a "moved" line is the bench flag:
// nxglue-ops bench/bench-profile.sh (bench_drs_state) makes such a run INVALID (drs_moved). At the first frame end, one line:
//   [drs] game DRS: <on|off>, lever <gpu_timer|gpu_frozen|none> (<the setting that holds it>)
// The lever: a port hook registered through gfxhost_game_drs_lever (include/gfxhost_drs.h, CONTRACTS §1.46: port_hook,
// its name in the brackets; a hook flagged GPU_TIMER is the port's own timer lever, "<name>: gpu_timer 256"), else the
// DEPRECATED fallback GFXHOST_FAST_GPU_TIME (>= 2: gpu_timer) or GFXHOST_COUNTER=frozen (gpu_frozen); no lever = on
// (nothing pins the game's own scaler, whatever game_dynamic_resolution says).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define GFXHOST__DRS_HOLD 30u      // frames a new size must hold before it counts
#define GFXHOST__DRS_MIN_W 256u    // smaller targets never count as the scene (probes, reductions)
#define GFXHOST__DRS_MIN_H 144u
#define GFXHOST__DRS_LOG_MAX 64u   // change lines logged (then counted only)

// the open frame's largest scene-pass colour target and the size of the image it draws into (iw x ih: w x h, or larger
// when the target is a smaller view of an image, its top-left part) (the executor thread's; read and reset at the frame end)
extern uint32_t gfxhost__drs_fw, gfxhost__drs_fh, gfxhost__drs_iw, gfxhost__drs_ih;
static inline void gfxhost__drs_pass(uint32_t w, uint32_t h, uint32_t iw, uint32_t ih) {
    if ((uint64_t)w * h > (uint64_t)gfxhost__drs_fw * gfxhost__drs_fh)
        gfxhost__drs_fw = w, gfxhost__drs_fh = h, gfxhost__drs_iw = iw, gfxhost__drs_ih = ih;
}
// the present: closes the frame (vulkan/device.c)
void gfxhost__drs_frame_end(uint64_t frame);
// the instance exists: cache the setting and apply a registered lever (once; the first counter or the first present)
void gfxhost__drs_settle(void);
// the registered lever: NONE, HOOK (apply pins the scale), GPU_TIMER or GPU_FROZEN (the port's own counter levers); name: its log name
enum { GFXHOST__DRS_LEVER_NONE = 0, GFXHOST__DRS_LEVER_HOOK = 1, GFXHOST__DRS_LEVER_GPU_TIMER = 2, GFXHOST__DRS_LEVER_GPU_FROZEN = 3 };
int gfxhost__drs_lever(const char **name);
// what the game's GPU timing counters are divided by (vulkan/exec.c fast_gpu_div; 1 = real time) and why (its log line)
uint64_t gfxhost__drs_fast_gpu_div(const char **why);
// true: the game's GPU timing counters read one value per presented frame (a GPU_FROZEN lever with game DRS off;
// vulkan/exec.c vk_counter_mode, when GFXHOST_COUNTER is unset)
bool gfxhost__drs_counter_frozen(void);
// the "[drs] game DRS:" line (with its newline), from the lever and the settings as they are now
void gfxhost__drs_start_line(char *out, int n);
void gfxhost__drs_reset_for_test(void);   // (tests only)

// The step, pure (tests/core/t_core_drswatch.c): one frame's largest scene target (0 x 0: no scene pass this frame).
typedef struct GfxhostDrsWatch {
    uint32_t cur_w, cur_h;      // the size in effect (0: none yet)
    uint32_t cand_w, cand_h;    // a new size being held
    uint32_t cand_n;            // frames it held
    uint64_t cand_frame;        // the frame it first appeared
    uint32_t changes, moves;    // accepted changes; of them "moved" (same shape)
    bool game_drs_off;
    const char *lever;
} GfxhostDrsWatch;
enum { GFXHOST_DRS_NONE = 0, GFXHOST_DRS_FIRST = 1, GFXHOST_DRS_CHANGE = 2 };
// returns NONE, FIRST (line: the first size) or CHANGE (line: the change); line gets the log line (with its newline)
// when the result is not NONE and line is not NULL
int gfxhost__drs_step(GfxhostDrsWatch *d, uint32_t w, uint32_t h, uint64_t frame, char *line, int n);
// right after FIRST: the first size in effect is a smaller view of an image iw x ih of the same shape (the game's scaler
// stepped down before the first size): counts as a change and a move; returns CHANGE (line: the change) or NONE
int gfxhost__drs_first_image(GfxhostDrsWatch *d, uint32_t iw, uint32_t ih, char *line, int n);
// the same shape: w1:h1 and w2:h2 within 3 %
bool gfxhost__drs_same_shape(uint32_t w1, uint32_t h1, uint32_t w2, uint32_t h2);
