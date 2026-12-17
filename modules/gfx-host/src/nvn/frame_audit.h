// SPDX-License-Identifier: MIT
// The frame audit (research/no-fixed-frames-20261202.md NF1; logging only, nothing drawn changes): what each frame's
// chain was on the host, from the scene to the window, as one "[frame-audit]" line whenever it changes (held 30
// presents, at most 100 lines a run). Fields (key=value, scripts parse them; nxglue-ops bench-profile.sh reads the last one):
//   drawable=WxH  the swapchain;  A=WxH  the game area (where the game image is drawn in the window)
//   ui=WxH  the UI class: the image the present shows (an in-frame upscale's output when there is one)
//   scene=WxH pct=N  the scene class (the in-frame upscale's input, else the largest scalable frame-shaped colour target
//     outside the UI group, else the presented image) and its lines in percent of A's
//   upscale=<points> kind=<k>  where the image is resampled between the scene and the swapchain: in-frame (the split's up
//     rule), game (the game's own pass draws the scene into a frame of another size), present (the present scales the
//     image to A), none; kind = the upscaler of the in-frame or present step (linear, fsr1, asr, sgsr2, fsr3, aa+linear, aa+fsr1)
//   resamples=N  how many of those steps (the model: <= 1, and 0 at 100%)
//   present=1:1 | WxH->WxH  the present's step
//   fixed=N [fixed_sizes=WxH,...]  frame-shaped host images whose size does not follow the host: not scalable and neither A
//     nor A / k (k = 2..16). At a 1080-line window a fixed 1920x1080 image equals A and is not counted: run 720 / 800 lines.
//   targets=WxH<c>,...  the frame-shaped colour targets of the frame by area (6 at most): c = s scene scale, u UI group,
//     F fixed, f not scalable but A-sized (or a fraction of A)
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { FA_K_LINEAR, FA_K_FSR1, FA_K_ASR, FA_K_SGSR2, FA_K_FSR3, FA_K_AA_LINEAR, FA_K_AA_FSR1, FA_K_GSR1, FA_K_AA_GSR1, FA_K_N };
enum { FA_MAX_TARGETS = 16 };
typedef struct { uint32_t w, h; uint8_t scalable, ui; } FaTarget;
typedef struct {
    uint32_t dw, dh;           // drawable
    uint32_t aw, ah;           // game area A
    uint32_t pw, ph;           // the presented image's contents
    bool p_scalable;           // the presented image follows the host scale
    int post;                  // the present's upscaler (FA_K_*): only read when the present resamples
    int inframe;               // the in-frame upscale's kind this frame (FA_K_*), -1: none
    uint32_t isw, ish, idw, idh;  // its input and output sizes
    FaTarget t[FA_MAX_TARGETS];
    int nt;
} FaFrame;
typedef struct {
    uint32_t uw, uh, sw, sh;
    int pct, resamples, nfixed;
    bool present_1to1;
    char points[32];
    int kind;                  // FA_K_*, -1: no resample
    FaTarget fixed[FA_MAX_TARGETS + 1];
} FaResult;

void fa_classify(const FaFrame *f, FaResult *r);
// the line's fields after "[frame-audit] frame=N " (no newline); returns snprintf's count
int fa_format(const FaFrame *f, const FaResult *r, char *buf, size_t n);
const char *fa_kind_name(int k);
bool fa_size_fits(uint32_t w, uint32_t h, uint32_t aw, uint32_t ah);   // A or A / k (k = 2..16), 1 pixel slack

// Runtime (Vulkan backend): the colour targets of each pass (frame-shaped ones only), the in-frame upscale, then the
// present, which classifies what was noted since the last one and logs on a change. A present with nothing noted since
// the last (a repeat or an in-between frame) is not judged.
void fa_note_target(uint32_t w, uint32_t h, bool scalable, bool ui);
void fa_note_inframe(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, int kind);
void fa_present(unsigned long long frame, uint32_t dw, uint32_t dh, uint32_t aw, uint32_t ah, uint32_t pw, uint32_t ph,
                bool p_scalable, int post);
void fa_test_reset(void);
