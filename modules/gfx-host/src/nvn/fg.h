// Frame generation seam (library-internal; no public header, no HOST_ABI or CONTRACTS change).
// research/frame-gen-20261121.md P0 and research/mv-hook-design-20261121.md sections 2, 3.5, 4 and 6.
//
// One shared pacer/scheduler (this file's fg.c: the display rate, the GPU budget, the spacing of the presents and the
// [interp] stats) and one backend behind it. The seam sits in the present (vulkan/device.c backend_present_now): after
// the game's image is submitted and before window composition, so the HUD layers, notices, menu and the port's
// overlay are drawn on every image, the in-betweens' too.
//
// The backend gets the frame record (GfxhostFgFrame, the canonical record of mv-hook section 2): the colour image
// always, and the optional inputs the taps fill on the execution side while the frame runs (depth, motion vectors,
// jitter, exposure, reactive mask, the pre-UI colour, the camera, the cut flag). The record is open from one present
// to the next on the thread that executes the frame's commands (the render thread with rqueue on, else the game's), and
// closes at the present: taps write it through gfxhost__fg_record(). The replay backend leaves the optional inputs
// empty; a motion-vector backend (FSR 3.1 frame generation, mvgen) reads them, with no change to the pacer or the present.
//
// Without a backend (the default) the seam does nothing: the present's behaviour and timing are as before.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define GFXHOST_FG_OFF 0       // (wanted(): the row C8 table's values, checked in plugins.c)
#define GFXHOST_FG_MEASURE 1   // frames matched and logged, no in-betweens
#define GFXHOST_FG_ON 2

// A frame record image: the library's own image (a VkImage; void * keeps this header free of Vulkan), its format
// (VkFormat), its size, and the part this frame used (the render-scale lever draws into part of a target: the
// backends' renderSize). image NULL: not given.
typedef struct GfxhostFgSurface {
    void *image;
    uint32_t format, w, h;
    uint32_t x, y, rw, rh;     // used rectangle (rw 0: the whole image)
} GfxhostFgSurface;

// flags
#define GFXHOST_FG_CUT (1u << 0)             // camera cut, scene change, teleport, base-rate change > 2x: drop all history
#define GFXHOST_FG_NO_GENERATE (1u << 1)     // no in-betweens from this frame (movie, loading, 2D screen)
#define GFXHOST_FG_JITTER (1u << 2)          // jitter[] is set
#define GFXHOST_FG_CAMERA (1u << 3)          // view / proj are set
#define GFXHOST_FG_PREV_CAMERA (1u << 4)     // prev_view / prev_proj are set
#define GFXHOST_FG_DEPTH_REVERSED (1u << 5)  // depth: greater is nearer
#define GFXHOST_FG_DEPTH_INFINITE (1u << 6)
#define GFXHOST_FG_ORTHO (1u << 7)
#define GFXHOST_FG_HDR (1u << 8)             // colour is linear before tonemap (else SDR gamma)

typedef struct GfxhostFgFrame {
    uint64_t frame;            // the present's number
    uint32_t flags, reserved0;
    GfxhostFgSurface color;    // the game's image before window composition (always set at frame_end)
    GfxhostFgSurface hudless;  // optional: the pre-UI scene colour (the `scene` tap)
    GfxhostFgSurface depth;    // optional: the game's depth target as is, 0..1 (see flags)
    GfxhostFgSurface mv;       // optional: motion vectors, this pixel -> last frame, no jitter, at render size
    GfxhostFgSurface reactive; // optional: R8 reactive / transparency mask
    GfxhostFgSurface exposure; // optional: 1x1 exposure target
    float mv_scale[2];         // mv's units -> canonical UV delta (1, 1: canonical already)
    float jitter[2];           // render pixels, +x right, +y down (GFXHOST_FG_JITTER)
    float pre_exposure;        // 1 by default
    float near_z, far_z, fov_y;
    float view[16], proj[16], prev_view[16], prev_proj[16];   // column-major, no jitter (GFXHOST_FG_CAMERA / _PREV_CAMERA)
} GfxhostFgFrame;

// The backend. Every entry is set (the pacer calls them unchecked); one backend for the instance.
#define GFXHOST_FG_NEEDS_FIFO (1u << 0)      // its presents need a FIFO swapchain (the replay backend)
typedef struct GfxhostFgBackend {
    uint32_t size, flags;
    const char *name;
    int (*wanted)(void);                                       // GFXHOST_FG_OFF / MEASURE / ON
    bool (*frame_end)(const GfxhostFgFrame *f, bool log_next); // the frame closed; true: in-betweens can be made from it
    int (*mids_allowed)(int mids, double budget_ms);           // of mids wanted, how many fit in budget_ms of GPU time
                                                               // (budget_ms infinite: no budget known; <= 0: none left)
    bool (*ready)(uint64_t frame, uint64_t game_frame, uint64_t now_ns);   // false: none this frame (a cut, say)
    bool (*lock)(void);                                        // around the in-betweens of one frame
    void (*unlock)(void);
    bool (*make_mid)(float t, void *out);                      // the in-between at t (0..1) into out (the game's image)
    void (*rotate)(void);                                      // after frame_end and the in-betweens
    void (*stats)(void);                                       // its own stats line (MEASURE / ON)
    void (*note_images)(int made);                             // in-betweens shown for this frame
} GfxhostFgBackend;

// The present's side of the seam (vulkan/device.c): what the pacer needs from the window and the GPU.
typedef struct GfxhostFgEnv {
    void *ctx;
    void *out;                                    // the game's image (make_mid's out)
    bool can_mid;                                 // the image is placed in the window and is a single 2D layer
    double (*refresh_hz)(void *ctx, uint32_t *display);   // the window's display mode (<= 1: unknown)
    bool (*hold)(void *ctx, bool restore);        // copy the game's image aside (false: no memory) / back
    void (*present_mid)(void *ctx);               // one in-between through window composition (calls gfxhost__fg_space)
    void (*wait_ns)(void *ctx, uint64_t ns);      // gfxhost__fg_space's sleep, ctx NULL (NULL: gfxhost__sleep_rel_ns)
} GfxhostFgEnv;

void gfxhost__fg_register(const GfxhostFgBackend *b);   // NULL: none (the default); an incomplete table is refused
const GfxhostFgBackend *gfxhost__fg_backend(void);
int gfxhost__fg_wanted(void);                           // the backend's wanted(), GFXHOST_FG_OFF without one
bool gfxhost__fg_needs_fifo(void);                      // on, and its backend needs FIFO
GfxhostFgFrame *gfxhost__fg_record(void);               // the open frame record (execution side: taps fill it)
void gfxhost__fg_cut(void);                             // sets GFXHOST_FG_CUT on the open record
// The seam: once a present, after the game's image is submitted and before window composition.
// repeat: the game presented the same image again (nothing closes). game_frame: the game's frames so far.
void gfxhost__fg_present(const GfxhostFgEnv *e, uint64_t frame, uint64_t game_frame, bool repeat);
void gfxhost__fg_space(void);                           // before each in-between's present: spaced a refresh apart
