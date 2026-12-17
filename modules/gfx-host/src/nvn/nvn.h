// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/nvn.h (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// NVN implemented on the host. Guest NVN objects hold a pointer to a host object at offset 0;
// builders and small state objects store their fields directly in guest memory.
#pragma once
#include "tegra.h"
#include <string.h>

#include "be.h"  // (the backend seam: backend_* / renderer_*)

// NVN(name) { ... }: the entry point gfxhost__p_<name>, found by name through gfxhost_proc() (tools/gen_tables.sh)
#define NVN(name) void gfxhost__p_##name(GfxhostArgs *c); void gfxhost__p_##name(GfxhostArgs *c)

// argument helpers
#define A(i) (c->x[(i)])
#define AP(i) ((void *)(uintptr_t)c->x[(i)])
#define AF(i) (*(float *)GFXHOST__V(c, i))
// Widths an ILP32 (A32) guest needs: its thunk fills x[i] from AAPCS32 slots by the class tools/gen_nvn_signatures.py
// derives from these reads (column a32). On an LP64 guest both are plain reads.
#define AD(i) (c->x[(i)])          // a 64-bit integer: NVNbufferAddress, texture / image / sampler handles, timeouts
#define AS(i) ((int64_t)c->x[(i)]) // a signed machine word (ptrdiff_t offsets and strides)
#define RET(v) (c->x[0] = (uint64_t)(v))
#define RETF(f) do { memset(GFXHOST__V(c, 0), 0, 16); *(float *)GFXHOST__V(c, 0) = (f); } while (0)
#define HOST(T, guest) ((T *)(uintptr_t)(*(uint64_t *)(uintptr_t)(guest)))
#define SET_HOST(guest, p) (*(uint64_t *)(uintptr_t)(guest) = (uint64_t)(uintptr_t)(p))
#define G(T, base, off) (*(T *)((uint8_t *)(uintptr_t)(base) + (off)))

typedef struct NvnPool {
    uint64_t storage, size;
    uint32_t flags;
    bool virt;  // a VIRTUAL pool without memory: storage comes from MapVirtual, no region of its own
} NvnPool;

typedef struct NvnTexture {
    TexLayout layout;
    uint32_t target, format, flags, width, height, depth, levels, samples, ds_mode;
    uint8_t swizzle[4];
    uint64_t stride;
    uint64_t addr;  // guest address of texel storage
    NvnPool *pool;
    uint64_t pool_obj;  // the guest memory pool object it was made in (what nvnTextureGetMemoryPool returns)
    uint64_t pool_offset;
    void *backend;  // renderer-side texture
    uint64_t debug_id;
    uint32_t pool_refs;  // texture pool entries that name it (cleared when it is finalized: runtime/nvn/objects.c)
    // (g_pool_lock, objects.c) the texture pool entries (NvnTexEntry *) that name it, while they fit: its finalize
    // empties those instead of scanning every slot of every pool (cache-audit-20261125 fix 1). slot_ref_ovf: more
    // named it at once than fit, the finalize scans as before.
    void *slot_ref[4];
    uint8_t nslot_ref;
    bool slot_ref_ovf;
    bool ended;          // nvn_texture_destroy ran: the object waits a few frames before it is freed (NXGLUE_DEBUG_TUNE=tex_free_delay)
    uint64_t ended_frame;
    bool slot_zombie;    // finalized while texture pool slots still name it, kept until the last is overwritten (NXGLUE_DEBUG_FEATURE=tex_slot_keep)
    bool format_views;   // named through a view in a format the backend can only give with a flag (Metal: PixelFormatView)
    bool storage_wanted; // a shader stored to it as a storage image (SUST.B) - the Vulkan backend then gives it STORAGE usage
    char label[64];
    // (objects.c bookkeeping, g_pool_lock unless noted; nothing allocated per texture. The pool slot back-references
    // are prop/gfx-host/tex-backrefs, not here.)
    int kept_ix;                                // its index in kept[] + 1 while slot_zombie (0: not kept)
    struct NvnTexture *mem_next, **mem_pprev;    // the by-memory index chain (mem_pprev NULL: not in it)
    struct NvnTexture *life_next;                // (life_mu) the live-texture chain
    uint64_t life_obj;                           // (life_mu) the object it was initialized in
    bool life_in;                                // (life_mu) in the live-texture chain
} NvnTexture;
NvnTexture *nvn_tex_of(uint64_t guest_texture_object);   // (objects.c: notes copies of the object)
// Texture builder flag bits, with gfx-host's own names. What each does was measured by calling the games' own NVN
// texture builder (storage size, alignment, the texture descriptor it writes).
#define GFXHOST_TEXFLAG_BH2       0x002u  // block height 2 GOBs, whatever the height (storage size follows)
#define GFXHOST_TEXFLAG_COMPRESS  0x008u  // compressible: needs a compressible memory pool; descriptor word 6 bit 0
#define GFXHOST_TEXFLAG_PITCH     0x010u  // pitch storage, rows `stride` apart; alignment 32; one level
#define GFXHOST_TEXFLAG_TILEX     0x020u  // descriptor tile width 8 GOBs (16-GOB blocks); no storage change seen
#define GFXHOST_TEXFLAG_PITCH_RT  0x040u  // pitch storage as PITCH, alignment 128
#define GFXHOST_TEXFLAG_NOPAD     0x200u  // the default block height only if it divides the height in GOBs, else 1 GOB
// Pitch (linear) storage rather than block-linear: PITCH (0x10) or PITCH_RT (0x40). One game makes its
// 64x1 RGBA16F sky gradient ramps with 0x40 alone and writes them from the CPU row by row: read as block-linear, every
// texel after the first two came out zero, and the sky sphere drew black.
static inline bool nvn_flags_linear(uint32_t flags) { return (flags & (GFXHOST_TEXFLAG_PITCH | GFXHOST_TEXFLAG_PITCH_RT)) != 0; }
// The storage alignment the console reports: block-linear 512, PITCH 32, PITCH_RT 128 (also with PITCH set)
static inline uint32_t nvn_flags_alignment(uint32_t flags) {
    return (flags & GFXHOST_TEXFLAG_PITCH_RT) ? 128 : (flags & GFXHOST_TEXFLAG_PITCH) ? 32 : 512;
}
// The block height the flags give a block-linear layout (after tegra_layout_init): BH2 2 GOBs; NOPAD 1 GOB unless the
// default block divides the height in GOBs (24 rows = 3 GOBs: 1 GOB, not a 4-GOB block with a padding row).
static inline void nvn_flags_layout(TexLayout *t, uint32_t flags) {
    if (t->three_d) return;
    if (flags & GFXHOST_TEXFLAG_BH2) t->block_height_log2 = 1;
    else if (flags & GFXHOST_TEXFLAG_NOPAD) {
        uint32_t rows = t->fmt->bh * 8, gobs = (t->height + rows - 1) / rows;
        if (gobs % (1u << t->block_height_log2)) t->block_height_log2 = 0;
    }
}
// Storage size with samples: the samples laid out as a bigger surface, 2 = 2x1, 4 = 2x2, 8 = 4x2, 16 = 4x4 (the
// console's sizes: 1280x720 RGBA8 is 3.75 MB with 1 sample, 7.5 / 15 / 30 MB with 2 / 4 / 8), its block height
// chosen from the taller surface (unless the flags or a packaged layout set it). Storage size only: the texture's own
// layout (uploads, views) keeps the texel size.
static inline uint64_t nvn_tex_storage_size(const TexLayout *l, uint32_t samples, bool bh_fixed) {
    if (samples <= 1) return tegra_total_size(l);
    TexLayout m = *l;
    m.width *= samples >= 8 ? 4 : 2;
    m.height *= samples >= 16 ? 4 : samples >= 4 ? 2 : 1;
    if (!bh_fixed) tegra_layout_init(&m);
    return tegra_total_size(&m);
}

typedef struct {
    uint32_t min_filter, mag_filter, wrap[3], compare_mode, compare_func, reduction;
    float lod_min, lod_max, lod_bias, max_aniso;
    float border[4];
    void *backend;
} NvnSamplerDesc;

typedef struct {
    uint8_t setmask;   // which fields are overridden
    uint8_t ds_mode;
    uint16_t target;
    uint16_t base_level, num_levels, min_layer, num_layers;
    uint32_t format;
    uint8_t swizzle[4];
} NvnTextureView;  // the host's copy of a view (nvn_view_load); never stored in the guest object itself

// The guest NVNtextureView object is 16 bytes: one game (NVN 55.15, LP64) keeps one at sp+8 with the colour target
// pointer of nvnCommandBufferSetRenderTargets at sp+0x18, so a wider write clobbers that pointer (a 20-byte SetDefaults
// zeroed its low half: no colour target, black frames). Our packing inside those 16 bytes:
//   0 setmask, 1 ds_mode, 2 target, 3 base_level, 4 num_levels, 5 (0), 6 u16 min_layer, 8 u16 num_layers,
//   10 u16 swizzle (4 bits per channel, r in the low bits), 12 u32 format.
#define NVN_TEXVIEW_GUEST_SIZE 16
static inline void nvn_view_load(NvnTextureView *v, const void *guest) {
    const uint8_t *g = (const uint8_t *)guest;
    uint16_t u16;
    memset(v, 0, sizeof *v);
    v->setmask = g[0], v->ds_mode = g[1], v->target = g[2], v->base_level = g[3], v->num_levels = g[4];
    memcpy(&u16, g + 6, 2), v->min_layer = u16;
    memcpy(&u16, g + 8, 2), v->num_layers = u16;
    memcpy(&u16, g + 10, 2);
    for (int i = 0; i < 4; i++) v->swizzle[i] = (uint8_t)((u16 >> (4 * i)) & 0xF);
    memcpy(&v->format, g + 12, 4);
}

// A view naming a texture (pool entry, render target, clear, copy): one in another format is told to the backend before
// the texture is used through it (backend_texture_view_format: be.h).
static inline void nvn_texture_note_view(NvnTexture *t, const NvnTextureView *v) {
    if (t && v && (v->setmask & 4) && v->format != t->format) backend_texture_view_format(t, v->format);
}

// Depth / stencil mode (NVNtextureDepthStencilMode: 0 depth, 1 stencil): the view's when it sets one (setmask bit 16),
// else the texture's. nvn_stencil_mode_seen: some texture or view was put in a non-depth mode (objects.c), the
// runtime's cue to look at the modes of what is bound.
extern bool nvn_stencil_mode_seen;
static inline uint32_t nvn_ds_mode(const NvnTexture *t, const NvnTextureView *v, bool has_view) {
    return has_view && v && (v->setmask & 16) ? v->ds_mode : t ? t->ds_mode : 0;
}

typedef struct {
    NvnTexture *tex;
    NvnTextureView view;
    bool has_view;
    uint32_t dead_format;  // the texture registered here was finalized (NVN format + 1; 0 = no): tex is NULL
    NvnPool *dead_pool;    // (dead_format) the memory it named and its size: a texture made there again takes the slot
    uint64_t dead_addr;    //   back when a draw samples it (nvn_slot_revive, objects.c)
    uint32_t dead_w, dead_h;
} NvnTexEntry;

// A draw named a texture pool slot whose texture was finalized (runtime/nvn/objects.c): logged, a few times
void nvn_dead_slot_sampled(const NvnTexEntry *e, uint32_t slot);

typedef struct NvnDescPool {
    uint64_t addr;
    int count;
    void *entries;  // NvnTexEntry[] or NvnSamplerDesc[]
} NvnDescPool;

typedef struct NvnShaderStage {
    uint32_t stage;           // NVNshaderStage
    uint64_t code_addr;       // GPU (== CPU) address of the code
    const uint8_t *control;   // control section
    uint32_t const_offset, const_size;  // compiler constants (bound as c1), within the code blob
    void *backend;
} NvnShaderStage;

struct MaxwellXfb;
typedef struct NvnProgram {
    NvnShaderStage stages[6];
    uint32_t stage_mask;
    void *backend;
    // the vertex stage's transform feedback layout from its control section (xfb.c nvn_xfb_decode); NULL: none. Kept
    // (and reused) until the program is finalized
    struct MaxwellXfb *xfb;
    bool has_xfb;
} NvnProgram;

typedef struct NvnWindow {
    uint64_t textures[8];  // guest NVNtexture*
    int num, active, interval, next;
    int crop[4];
} NvnWindow;

typedef struct NvnSync {
    volatile int signaled;
    volatile uint64_t seq;  // GPU submission this fence belongs to (renderer_fence_seq), 0 = none
} NvnSync;

// ---- command recording (stored in guest command memory)
typedef struct {
    uint64_t mem;    // current command memory chunk (guest address)
    uint64_t size;   // chunk size
    uint64_t used;   // bytes used in chunk
    uint64_t start;  // first record of the list being recorded
    uint64_t callback, callback_data;
    bool recording;
    uint64_t guest;  // the guest NVNcommandBuffer*
    uint64_t draws;  // draw records so far (an owner's marker limit, D27)
    uint64_t origin_lo, origin_hi;  // the game's command memory the current chunk continues (overflow chunks: cmdbuf.c)
    uint8_t *nopool;                // host memory for AddCommandMemory without a memory pool (cmdbuf.c)
    uint64_t nopool_n;
    // GFXHOST_CMD_ARENA (cmdbuf.c): records in host arenas, the game's memory only counted
    uint64_t at;                    // the guest address the last record counted at
    struct CmdArena *arena;         // where the records go (host memory)
    uint64_t next_list, list_gen;   // the next alive list begun in this memory past `used`; when that was found
    // The list being recorded (cmdbuf.c): its first record, and its first and last CMD_FENCE_SYNC / CMD_CALL record.
    // Those records are chained through x[6] (unused by both), the chain's head is put in the first record at
    // EndRecording: rq_submit's prescan follows it instead of walking every record (cache-audit-20261125 fix 2).
    void *begin_rec, *first_sync, *last_sync;
} NvnCmdBuf;

// One recorded command: header, the call's integer and float arguments, then copied data.
// x[4] of a texture / image bind record made by a Deferred bind in the array form: the executor reads the game's array
// (x[3]) again when it replays the record (exec.c deferred_bind_src)
#define DEFERRED_ARRAY_TAG 0x44464152524159ull
typedef struct {
    uint32_t op, size;  // size includes the header, multiple of 8
    uint64_t x[7];      // x1..x7 of the call
    float f[4];         // s0..s3 of the call
    uint8_t extra[];
} CmdRec;
// A list's first record (a CMD_BARRIER, cmdbuf.c) after its EndRecording: x[5] = this, x[6] = its first CMD_FENCE_SYNC /
// CMD_CALL record (0: none), each of those the next in x[6].
#define NVN_SYNC_CHAIN_MAGIC 0x4e56485359434831ull
#define NVN_SYNC_LINK 6
// A list's first record from its command handle (cmdbuf.c). Records in the game's command memory (the default): the
// handle itself. GFXHOST_CMD_ARENA=1: the handle is the guest address the list began at, its records are in host
// memory; NULL if no list was begun there or its memory has been recorded over since.
const CmdRec *gfxhost__cmd_list(uint64_t handle);

enum {
    CMD_END = 0, CMD_JUMP, CMD_CALL,
    CMD_BIND_PROGRAM, CMD_BIND_BLEND, CMD_BIND_CHANNEL_MASK, CMD_BIND_COLOR, CMD_BIND_DEPTH_STENCIL,
    CMD_BIND_MULTISAMPLE, CMD_BIND_POLYGON, CMD_BIND_VERTEX_ATTRIB, CMD_BIND_VERTEX_STREAM,
    CMD_BIND_VERTEX_BUFFERS, CMD_BIND_UNIFORM_BUFFERS, CMD_BIND_STORAGE_BUFFERS, CMD_BIND_TEXTURES,
    CMD_BIND_IMAGES, CMD_SET_TEXTURE_POOL, CMD_SET_SAMPLER_POOL, CMD_SET_RENDER_TARGETS,
    CMD_SET_VIEWPORTS, CMD_SET_SCISSORS, CMD_SET_DEPTH_RANGES, CMD_SET_BLEND_COLOR, CMD_SET_STENCIL,
    CMD_SET_PRIMITIVE_RESTART, CMD_SET_ALPHA_REF, CMD_SET_DEPTH_BOUNDS, CMD_SET_POLYGON_OFFSET,
    CMD_SET_LINE_WIDTH, CMD_SET_POINT_SIZE, CMD_SET_SAMPLE_MASK, CMD_SET_RENDER_ENABLE,
    CMD_CLEAR_COLOR, CMD_CLEAR_DEPTH_STENCIL, CMD_CLEAR_TEXTURE, CMD_CLEAR_BUFFER,
    CMD_DRAW_ARRAYS, CMD_DRAW_ELEMENTS, CMD_DRAW_ARRAYS_INDIRECT, CMD_DRAW_ELEMENTS_INDIRECT,
    CMD_DISPATCH, CMD_DISPATCH_INDIRECT,
    CMD_COPY_BUFFER_TO_BUFFER, CMD_COPY_BUFFER_TO_TEXTURE, CMD_COPY_TEXTURE_TO_BUFFER,
    CMD_COPY_TEXTURE_TO_TEXTURE, CMD_DOWNSAMPLE, CMD_UPDATE_UNIFORM_BUFFER, CMD_FENCE_SYNC, CMD_WAIT_SYNC,
    CMD_BARRIER, CMD_SIGNAL_EVENT, CMD_WAIT_EVENT, CMD_REPORT_COUNTER, CMD_DISCARD_COLOR,
    CMD_DISCARD_DEPTH_STENCIL, CMD_SET_COPY_STRIDES, CMD_DRAW_TEXTURE, CMD_RESOLVE_DEPTH,
    CMD_OWNER_MARKER,  // (an owner's marker, D27: x[0] = payload bytes in extra; recorded only by an owned core)
    CMD_RESET_COUNTER,  // (nvnCommandBufferResetCounter: x[0] = counter type)
    // transform feedback (exec.c xfb_*): BIND x[0] = first buffer, x[1] = count, extra = {u64 address, u64 size}[count];
    // BEGIN / END / PAUSE / RESUME x[0] = the game's control buffer address (cmdbuf.c)
    CMD_XFB_BIND, CMD_XFB_BEGIN, CMD_XFB_END, CMD_XFB_PAUSE, CMD_XFB_RESUME,
    CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT,    // (x: mode, indirect, count buffer, most draws, stride)
    CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT,  // (x: mode, index type, index buffer, indirect, count buffer, most draws, stride)
    CMD_SET_DEPTH_CLAMP,  // (nvnCommandBufferSetDepthClamp: x[0] = enable)
    // separate textures / samplers (nvnCommandBufferBindSeparateTexture(s) / Sampler(s), and their Deferred forms): x[0]
    // stage, x[1] first slot, x[2] count, extra the handles; kept apart from the combined slots (exec.c st.sep_tex / sep_smp)
    CMD_BIND_SEPARATE_TEXTURES, CMD_BIND_SEPARATE_SAMPLERS,
    CMD_COUNT
};



// renderer backend: be.h

#include "host.h"  // (last)
