// Draw history (library-internal; no public header, no HOST_ABI or CONTRACTS change).
// research/mv-hook-design-20261121.md section 3.1 step 1 (S1): one component shared by the generated motion vectors
// (S2: the velocity variant reads last frame's bytes of a draw's position blocks) and the replay backend of the frame
// generation seam (fg.h).
//
// The executor (vulkan/exec.c draw_) hands every draw it makes to gfxhost__dh_draw: a draw key (the vertex program,
// the vertex stream 0 and index buffer identity, the draw's arguments) plus the draw's ordinal among draws with the
// same key in the frame, and the bytes of the vertex-stage constant buffers its shader reads. Blocks are stored once
// per content hash per frame (a camera block bound to 2,000 draws is one copy). Two frames are kept: the open one
// and the previous one. At the present (vulkan/device.c, before the fg seam) gfxhost__dh_frame_end closes the frame:
// the match rate against the previous frame, the cut heuristic (more than NXGLUE_DEBUG_TRACE=drawhist_cut % of the scene
// draws unmatched, with at least 16 in this frame and the last, or a jump in the most shared block beyond NXGLUE_DEBUG_TRACE=drawhist_jump) and its log line. A cut sets
// GFXHOST_FG_CUT on the open frame record (gfxhost__fg_cut) and drops the history.
//
// Off unless NXGLUE_DEBUG_TRACE=drawhist (a debug value) or NXGLUE_DEBUG_FEATURE=temporal_mv (vulkan/exec_mv.c) is set: then gfxhost__dh_enabled() is false and the executor calls
// nothing else (one predictable branch per draw).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// NXGLUE_DEBUG_TRACE=drawhist_key bits: what identifies a draw across frames (the base key; the ordinal is always added)
#define GFXHOST_DH_KEY_ARGS 1u     // the draw's arguments (mode, first / index type, count, base vertex / instance, instances)
#define GFXHOST_DH_KEY_INDEX 2u    // the index buffer's guest address (indexed draws)
#define GFXHOST_DH_KEY_PROG 4u     // the vertex program (its code address)
#define GFXHOST_DH_KEY_VBUF 8u     // vertex stream 0's guest address and size
#define GFXHOST_DH_KEY_TARGET 16u  // the colour target's format and aspect (depth-only draws apart)
// default: arguments + program. The buffer addresses (2, 8) are off: transient vertex / index buffers move every frame
// (a 2D title screen, 11-22: 48 % matched with them, 99.5 % without)
#define GFXHOST_DH_KEY_DEFAULT (GFXHOST_DH_KEY_ARGS | GFXHOST_DH_KEY_PROG)

typedef struct GfxhostDhDraw {
    uint64_t vs;              // the vertex program's identity (its guest code address)
    uint64_t vs_hash;         // the runtime's label hash of it (0x200 code bytes after the 0x30 prefix): the per-program table
    uint64_t vbuf, vbuf_size; // vertex stream 0
    uint64_t index;           // the index buffer's guest address (0: not indexed)
    uint32_t args[6];         // mode, first or index type, count, base vertex, base instance, instances
    uint32_t target;          // the colour target's format << 8 | aspect class (GFXHOST_DH_KEY_TARGET)
    bool scene;               // the draw writes colour with a depth target bound (a velocity-pass candidate)
} GfxhostDhDraw;

typedef struct GfxhostDhBlock {
    uint32_t slot;            // the hardware constant buffer (3..17: the game's uniform blocks)
    uint32_t len;             // bytes the shader can read
    const void *data;
} GfxhostDhBlock;

#define GFXHOST_DH_NEW 0      // gfxhost__dh_draw: no draw with this key last frame
#define GFXHOST_DH_MOVED 1    // matched, some block changed
#define GFXHOST_DH_SAME 2     // matched, every block identical

typedef struct GfxhostDhStats {
    uint64_t frame;
    uint32_t draws, scene_draws, matched, scene_matched, same, blocks, unique_blocks;
    uint32_t prev_draws;
    float jump;               // the most shared block's relative change from last frame (-1: none to compare)
    bool cut;                 // this frame was taken as a cut
    uint64_t store_bytes;     // block bytes this frame kept (after content sharing)
    uint64_t mem_bytes;       // both frames: blocks, tables
    uint64_t cpu_ns;          // time spent in gfxhost__dh_draw and frame_end for this frame
} GfxhostDhStats;

bool gfxhost__dh_enabled(void);   // NXGLUE_DEBUG_TRACE=drawhist set (read once; gfxhost__dh_reset reads it again)
void gfxhost__dh_need(void);   // the history on from now on (vulkan/exec_mv.c: the motion vectors on for the temporal upscaler, CONTRACTS §1.38)
int gfxhost__dh_level(void);      // 0 off, 1 history + log, 2 also the per-program table (NXGLUE_DEBUG_TRACE=drawhist_vs)
void gfxhost__dh_reset(void);     // drop both frames and read the settings again (tests; a device loss)
int gfxhost__dh_draw(const GfxhostDhDraw *d, const GfxhostDhBlock *b, int nb);   // GFXHOST_DH_*
// The draw last given to gfxhost__dh_draw: last frame's bytes of its block in slot (NULL: no match, or the slot was
// not bound then). For an unmatched draw gfxhost__dh_prev_shared gives the previous frame's most shared block of that
// slot and length (the camera, typically): the camera-only fallback of design 3.1.
const void *gfxhost__dh_prev(uint32_t slot, uint32_t *len);
const void *gfxhost__dh_prev_shared(uint32_t slot, uint32_t len);
// The draw last given, unmatched (the generated motion vectors' camera-only fallback): last frame's most shared block
// of slot when this draw's block there is shared in this frame too (the camera); NULL for the draw's own blocks.
const void *gfxhost__dh_prev_camera(uint32_t slot, uint32_t *len);
void gfxhost__dh_frame_end(uint64_t frame);
const GfxhostDhStats *gfxhost__dh_last(void);   // the frame closed last
