// SPDX-License-Identifier: MIT
// gfx-host PICA200 front end (CONTRACTS §1.48, versioned by NXGLUE_ABI).
//
// A 3DS port's GPU: the gsp GX operations (command lists, memory fill, display transfer, texture copy) and the LCD
// registers. Selected by the port's profile value guest_gpu=pica200 (sys-host personality=ctr); NVN ports never call
// it. Design after UprisingRecompiled's zakuro-gpu (MIT, (c) 2026 fearkov; PROVENANCE), re-implemented in C.
//
// G1 (this ABI 1 core): the command processor, the register file, the shader units' uploads (program, operand
// descriptors, uniforms), the lookup tables, fixed and immediate-mode attributes, the GX operations on the CPU, the
// texture formats and the vertex input. G4 (CONTRACTS §1.48 r95, additive): the library's renderer on the
// instance's Vulkan device (gfxhost_pica_setup before the window, gfxhost_pica_renderer after it) and the two screens
// each frame (gfxhost_pica_frame) through the outside-renderer screens (gfxhost_vk_external.h, §1.40). Without
// gfxhost_pica_renderer a draw is counted only (the GX operations still run on the CPU).
//
// Addresses are 3DS physical addresses (VRAM 0x18000000.., FCRAM 0x20000000..). The port gives the memory access.
// Thread rule: one gfxhost_pica is used from one thread at a time (the port's GPU thread).
#ifndef GFXHOST_PICA_H
#define GFXHOST_PICA_H

#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2: the PICA front end has no version of its own)

#ifdef __cplusplus
extern "C" {
#endif


#if defined(_WIN32)
#  define GFXHOST_PICA_API
#else
#  define GFXHOST_PICA_API __attribute__((visibility("default")))
#endif

typedef struct gfxhost_pica gfxhost_pica;
struct GfxhostInstance;

// The port's guest memory. span is optional: a host pointer to len bytes at paddr when they are one piece of host
// memory, else NULL (then read / write copy). read and write are required. Unmapped bytes read as zero.
typedef struct gfxhost_pica_mem {
    uint32_t size;  // sizeof(gfxhost_pica_mem)
    void *user;
    uint8_t *(*span)(void *user, uint32_t paddr, uint32_t len);
    void (*read)(void *user, uint32_t paddr, void *dst, uint32_t len);
    void (*write)(void *user, uint32_t paddr, const void *src, uint32_t len);
} gfxhost_pica_mem;

typedef struct gfxhost_pica_desc {
    uint32_t size;  // sizeof(gfxhost_pica_desc)
    gfxhost_pica_mem mem;
} gfxhost_pica_desc;


// NULL when desc is too small, a required callback is missing, or memory runs out.
GFXHOST_PICA_API gfxhost_pica *gfxhost_pica_create(const gfxhost_pica_desc *desc);
GFXHOST_PICA_API void gfxhost_pica_destroy(gfxhost_pica *p);

// gsp ProcessCommandList: runs the list at paddr (size bytes, 8-byte units), following its buffer jumps.
GFXHOST_PICA_API void gfxhost_pica_run_list(gfxhost_pica *p, uint32_t paddr, uint32_t size);

// gsp MemoryFill: [start, end) filled with value's low width bytes (width 2, 3 or 4; anything else = 4).
GFXHOST_PICA_API void gfxhost_pica_memory_fill(gfxhost_pica *p, uint32_t start, uint32_t end, uint32_t value,
                                               uint32_t width);

// gsp DisplayTransfer: dims = width | height << 16; flags as the GX command carries them (flip bit 0, linear input
// bit 1, crop bit 2, keep layout bit 5, input format bits 8-10, output format bits 12-14, downscale bits 24-25).
GFXHOST_PICA_API void gfxhost_pica_display_transfer(gfxhost_pica *p, uint32_t in_paddr, uint32_t out_paddr,
                                                    uint32_t in_dims, uint32_t out_dims, uint32_t flags);

// gsp TextureCopy: size bytes; each gap word = line width | gap << 16, both in 16-byte units (width 0 = contiguous).
GFXHOST_PICA_API void gfxhost_pica_texture_copy(gfxhost_pica *p, uint32_t in_paddr, uint32_t out_paddr, uint32_t size,
                                                uint32_t in_gap, uint32_t out_gap);

// The GPU's external registers (gsp Write/ReadHWRegs offsets, relative to 0x1EB00000; the GPU block starts at
// 0x400000). Writes to the LCD framebuffer registers update the screens' framebuffer state.
GFXHOST_PICA_API void gfxhost_pica_write_ext(gfxhost_pica *p, uint32_t gsp_offset, uint32_t value);
GFXHOST_PICA_API uint32_t gfxhost_pica_read_ext(const gfxhost_pica *p, uint32_t gsp_offset);

// gsp SetBufferSwap for screen 0 (top) or 1 (bottom).
GFXHOST_PICA_API void gfxhost_pica_set_framebuffer(gfxhost_pica *p, uint32_t screen, uint32_t active, uint32_t left,
                                                   uint32_t right, uint32_t stride, uint32_t format);

typedef struct gfxhost_pica_fb {
    uint32_t left, right;  // the active buffer pair's addresses
    uint32_t stride;
    uint32_t format;       // the raw LCD format register (low 3 bits: colour format)
    uint32_t active;       // 0: pair A, 1: pair B
} gfxhost_pica_fb;

// The scanned-out buffer of screen 0 (top) or 1 (bottom); 0 = ok, -1 = bad screen.
GFXHOST_PICA_API int gfxhost_pica_framebuffer(const gfxhost_pica *p, uint32_t screen, gfxhost_pica_fb *out);

// The CPU is about to read (write = 0) or write (write = 1) guest memory the GPU may have drawn into; the library
// brings memory up to date first. A no-op while nothing is drawn on the host GPU.
GFXHOST_PICA_API void gfxhost_pica_sync(gfxhost_pica *p, uint32_t paddr, uint32_t len, int write);

typedef struct gfxhost_pica_stats {
    uint32_t size;  // sizeof(gfxhost_pica_stats), set by the caller; fields past it are not written
    uint64_t lists, draws, vertices, fills, transfers, copies;
    // (G4) gfxhost_pica_frame calls that presented; the renderer's render scale (0: no renderer)
    uint64_t frames;
    uint32_t scale;
    uint32_t wide;   // (widescreen, §1.48) the top screen's columns while the Widescreen row is on (426), else 0
} gfxhost_pica_stats;

GFXHOST_PICA_API void gfxhost_pica_get_stats(const gfxhost_pica *p, gfxhost_pica_stats *out);

// ---- (G4) the library's renderer and the two screens (CONTRACTS §1.48 r95) ---------------------------------------
// Screen numbers, in gfxhost_pica_framebuffer and in the frame's screens (gfxhost_vk_external_map_point /
// _screen_rects): the top screen is screen 0, the main screen; the bottom screen is screen 1, the touch screen.
#define GFXHOST_PICA_SCREEN_TOP    0u
#define GFXHOST_PICA_SCREEN_BOTTOM 1u

// gfxhost_pica_setup_info.flags: this game's default for the Widescreen row is on (a port table value: the
// player's choice in the menu or the ini wins; off without it)
#define GFXHOST_PICA_SETUP_WIDESCREEN 0x1u

typedef struct gfxhost_pica_setup_info {
    uint32_t size;               // sizeof(gfxhost_pica_setup_info)
    uint32_t flags;              // GFXHOST_PICA_SETUP_* (0: none)
    const char *cache_id;        // the game's cache id (GfxhostVkExternalConfig.cache_id: 1..63 of [A-Za-z0-9._-],
                                 // e.g. "ctr-0004000000AB0100"); NULL: "default"
    uint64_t mem_reserve_bytes;  // the GPU memory the renderer may use (GfxhostVkExternalConfig); 0: 256 MB
} gfxhost_pica_setup_info;
// Once, before gfxhost_window_open (main thread): the instance draws an outside renderer's frames. It calls
// gfxhost_vk_external_enable, asks the device for what the renderer uses (gfxhost_vk_external_want: logicOp) and gives
// the cache id and the renderer's pipeline key (gfxhost_vk_external_config). The port states its screens' default
// layout itself, as any outside renderer does (gfxhost_vk_external_layouts, a port table value). The Widescreen row
// shows from here on, its default from flags. Returns a GFXHOST_* code (gfxhost_vk_external.h): GFXHOST_OK;
// GFXHOST_E_INVALID (NULL, size, flags beyond GFXHOST_PICA_SETUP_WIDESCREEN, cache_id); GFXHOST_E_BUSY (the device
// exists already).
GFXHOST_PICA_API uint32_t gfxhost_pica_setup(struct GfxhostInstance *inst, const gfxhost_pica_setup_info *s);

// After gfxhost_window_open, on the thread that uses p: p draws on the instance's device (its queue, queue lock and
// device-loss path, its pipeline cache, its shader compiler and store) from here until gfxhost_pica_destroy. The
// render scale follows the render size hint (gfxhost_vk_external_hint: the main screen's place x the Internal
// resolution row; 1x..4x of the top screen's 400 x 240, 426 x 240 with Widescreen on), changed between frames. GFXHOST_OK; GFXHOST_E_INVALID (NULL); GFXHOST_E_UNSUPPORTED (no gfxhost_pica_setup, or a
// device below Vulkan 1.3); GFXHOST_E_DEVICE (no device yet, or the renderer could not be made); GFXHOST_E_BUSY (p
// has one).
GFXHOST_PICA_API uint32_t gfxhost_pica_renderer(gfxhost_pica *p, struct GfxhostInstance *inst);

// One frame (the port's VBlank, on the thread that uses p, which is the presenting thread): both screens' scanned-out
// buffers (gfxhost_pica_framebuffer, the left eye) as the frame's two screens: the top screen the main one (the menu's
// Upscaler), the bottom screen a sub screen with the touch flag (bilinear). Layouts, hotkeys and the touch map are the
// outside-renderer screens'. A buffer a display transfer drew on the GPU is presented from the GPU at the render
// scale; a buffer the CPU wrote is uploaded. A screen with no buffer (address 0) is black. With the Widescreen row on
// the top screen is 426 x 240 (16:9): a 3D draw over the whole colour buffer goes on into the 13 columns at
// each side (no guest memory backs them; what the game reads back is the centre 400), a buffer the CPU wrote sits in
// the centre with black sides. The row's changes apply between frames. Returns the
// gfxhost_vk_external_present_screens code (GFXHOST_OK, ...); GFXHOST_E_UNSUPPORTED without gfxhost_pica_renderer.
GFXHOST_PICA_API uint32_t gfxhost_pica_frame(gfxhost_pica *p);

#ifdef __cplusplus
}
#endif
#endif
