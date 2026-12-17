// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/maxwell/shader.h (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// Maxwell (GM20B) shader translation to Metal Shading Language (macOS) or Vulkan GLSL (Windows; compiled to
// SPIR-V at runtime with shaderc). ShaderKey.glsl selects the dialect; the MSL output does not depend on it.
//
// GLSL contract (what the Vulkan renderer binds):
//  - `#version 460`, entry point `main`. Descriptor set: vertex 0, fragment 1, compute 0.
//  - hardware cbuf k -> binding k: `layout(std140, set=S, binding=k) uniform CB<k> { uvec4 cb<k>[N]; };`
//    (anonymous block). N = max(cbuf_size[k] / 16, highest constant-index vec4 + 1), and at least 4096 when
//    cbuf_dynamic has bit k (the renderer binds up to 64 KB). Register-indexed reads are clamped to N - 1.
//  - global memory (LDG/STG) -> binding GMEM_BUFFER_INDEX (17):
//    `layout(std430, set=S, binding=17) [readonly] buffer GMem { uint w[]; } gmem_;`, 32-bit words relative to
//    maxwell_gmem_base. `readonly` unless the shader stores (needs vertexPipeline/fragmentStoresAndAtomics then);
//    byte / short stores are atomicAnd + atomicOr on the containing word.
//  - rscale table -> binding 18: `uniform RScale { vec4 rscale[65]; };` (std140, the MSL buffer 18 contents).
//  - alpha test reference -> binding AREF_BINDING (23): `uniform ARef { vec4 aref; };` (fragment, when uses_aref:
//    key->alpha_func set; .x = the command buffer's nvnCommandBufferSetAlphaRef value).
//  - point size -> binding PSIZE_BINDING (24): `uniform PSize { vec4 psize; };` (vertex, when uses_psize: key->point_size
//    set and the shader writes no point size; .x = nvnCommandBufferSetPointSize, clamped to the device's range).
//  - texture slot i (ShaderInfo.tex[i]) -> binding 32 + i, a combined image sampler: sampler1D/2D/3D/Cube/
//    1DArray/2DArray/CubeArray, or its *Shadow variant when tex[i].shadow, or its usampler variant when tex[i].stencil
//    (key stencil mask: the texture's stencil aspect, read as integer bits).
//  - vertex inputs `layout(location=i) in vec4|ivec4|uvec4 a<i>;` (key->attr_kind); varyings: location i =
//    generic attribute i, `vec4 v<i>` (fragment side flat / noperspective as in MSL); `invariant gl_Position`;
//    gl_PointSize when writes_point_size. Fragment outputs `layout(location=rt) out vec4|ivec4|uvec4 c<rt>;`,
//    gl_FragDepth when writes_depth.
//  - clip space exactly as the MSL output (key->flip_y / depth_minus_one epilogue unchanged): the renderer uses
//    a negative-height viewport so Vulkan matches Metal's y-up NDC, clip z in [0, 1].
//  - compute: `layout(local_size_x_id = 0, local_size_y_id = 1, local_size_z_id = 2) in;` (spec constants 0..2).
//  - extensions: GL_EXT_shader_explicit_arithmetic_types_int64 (64-bit carry / address math -> shaderInt64),
//    GL_KHR_shader_subgroup_basic/_shuffle/_shuffle_relative (SHFL, FSWZADD lane: fragment/compute subgroup
//    support), GL_EXT_texture_shadow_lod (explicit-LOD array / cube shadow lookups).
//  - not in GLSL: the maxwell_dbg_vs position dump (buffer 29) is MSL only.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { STAGE_VERTEX = 0, STAGE_FRAGMENT = 1, STAGE_GEOMETRY = 2, STAGE_TESS_CTRL = 3, STAGE_TESS_EVAL = 4,
       STAGE_COMPUTE = 5 };

enum { TEXTYPE_1D, TEXTYPE_2D, TEXTYPE_3D, TEXTYPE_CUBE, TEXTYPE_2D_ARRAY, TEXTYPE_CUBE_ARRAY, TEXTYPE_1D_ARRAY,
       TEXTYPE_BUFFER, TEXTYPE_2D_MS };

typedef struct {
    uint8_t attr_kind[32];  // vertex inputs: 0 float, 1 signed int, 2 unsigned int
    uint8_t rt_kind[8];     // fragment outputs: 0 float, 1 signed int, 2 unsigned int, 3 float stored as fp16 (GLSL:
                            // finite values past +-65504 saturate to +-65504; Inf and NaN stay), 4 the same rounded
                            // toward zero to fp16 first (GLSL; NXGLUE_DEBUG_TEST=f16_rtz; MSL: as 0)
    bool depth_minus_one;   // NVN depth mode [-1,1]: remap clip z
    bool flip_y;            // lower-left window origin
    bool flip_x;            // mirror the image left to right (mirror mode's scene composite). (In the padding
                            // after flip_y: keys without it hash as before - shader caches stay valid.)
    uint8_t stencil_lo;     // (GLSL) texture slots 0-7 (bit i: ShaderInfo.tex[i]) that read the stencil aspect of a
                            // depth / stencil texture (NVN DepthStencilMode STENCIL on the texture or its view): the
                            // slot is a usampler and each texel read gives the integer's bits (uintBitsToFloat), as
                            // the console's registers get them. Slots 8-15: stencil_hi. Set by the runtime only where
                            // such a texture is bound (vulkan/exec.c stencil_slots). (In the padding after flip_x:
                            // keys without it hash as before.)
    uint32_t vs_out_mask;   // fragment: varyings the vertex shader provides
    uint8_t glsl;           // emit Vulkan GLSL (see the contract above) instead of MSL
    uint8_t alpha_func;     // fragment, GLSL: NVN's alpha test (NVNalphaFunc 1 NEVER .. 7 GEQUAL; 0 / 8 ALWAYS: none) on
                            // colour target 0's alpha against aref.x (binding AREF_BINDING): the fragment is discarded
                            // when it fails. Vulkan has no fixed-function alpha test. (In the padding after glsl: keys
                            // without it hash as before.)
    uint8_t point_size;     // vertex, GLSL: the draw is a point list. A shader that writes no point size of its own
                            // (writes_point_size false) writes gl_PointSize = psize.x (binding PSIZE_BINDING: the
                            // command buffer's nvnCommandBufferSetPointSize value, clamped to the device). Vulkan leaves
                            // the size undefined otherwise (VUID-...-primitiveTopology-10748 / topology-08773). (In
                            // the padding after alpha_func: keys without it hash as before - non-point shaders keep
                            // their GLSL and SPIR-V byte for byte.)
    uint8_t stencil_hi;     // texture slots 8-15 of the stencil_lo mask (in the padding after point_size)
    // The fields above are SHADERKEY_BASE (52) bytes with no padding left. A field after them is not part of the base:
    // the hashes and the memo compare take the base bytes (shaderkey_base) and mix a later field in only when it is set,
    // so keys without it hash as before.
    uint8_t xfb;            // vertex, GLSL: the program captures outputs with transform feedback (maxwell_xfb: the
                            // layout)
    uint8_t depth_keep;     // fragment, GLSL: keep a depth output that is gl_FragCoord.z (ShaderInfo.depth_class 1) as
                            // gl_FragDepth: the draw has depth bias on or a multisampled target, where the shader's value
                            // (no bias on some drivers, one per pixel) may differ from the fixed-function depth. Set by
                            // the runtime only for a fragment stage that declares a depth output (exec.c)
    uint8_t velocity;       // (GLSL; NXGLUE_DEBUG_FEATURE=temporal_mv, vulkan/exec_mv.c; design research/mv-hook-design-20261121.md
                            // 3.1 / 3.2) the velocity variant of a draw in the scene pass. Vertex (1): the main body runs
                            // once more first with last frame's constant buffers (pcb<k> at PCB_BINDING + k, push words
                            // read from them too) and writes no output of its own; the clip positions of both runs, after
                            // the y / x flips and before the jitter and the depth remap, go out at VEL_LOC (current x, y,
                            // w, the draw's mask value) and VEL_LOC + 1 (previous x, y, w); then the jitter offset
                            // (NhT.jit at NHT_BINDING) moves gl_Position. Fragment (1 + n): colour target n gets the
                            // motion vector (canonical form: UV delta from this pixel to where it was last frame, y down,
                            // no jitter), the reactive value and the mask (VEL_* below). 0: off, the text of before.
    uint8_t rt_cap;         // (GLSL, vertex; NXGLUE_RT, vulkan/exec_rt.c; research/rt-hooks-design-20261201.md 1.1) the
                            // ray-tracing capture variant: after the main body (and the flips, jitter and depth remap),
                            // the final clip position goes to nh_rc[] (RTC_BINDING) as (x, y, w, z): a linear image of
                            // the camera's view space, camera at the origin, so a ray from it through a pixel is
                            // (ndc x, ndc y, 1) and its parameter is the view depth. The slot: nh_rd.x + gl_VertexIndex
                            // + (gl_InstanceIndex - nh_rd.z) * nh_rd.y, clamped to nh_rd.w (RTD_BINDING, per draw).
                            // Non-finite positions store 0. 0: off, the text of before.
} ShaderKey;
// ray-tracing capture variant (ShaderKey.rt_cap): bindings in the vertex set
#define RTC_BINDING 26      // (vertex) buffer NhRtCap { vec4 nh_rc[]; } (writeonly): the frame's captured positions
#define RTD_BINDING 27      // (vertex) uniform NhRtD { ivec4 nh_rd; }: slot offset, instance stride, first instance, last slot
// velocity variant (ShaderKey.velocity): varyings, bindings, the motion-vector target's channels
#define VEL_LOC 28          // nh_c / nh_p at 28 and 29 (transform feedback takes 31 and down, the game's own 0 up)
#define NHT_BINDING 25      // (vertex) uniform NhT { vec4 jit; }: .xy the jitter in clip units (x right, y down), .z the mask
#define PCB_BINDING 120     // (vertex) last frame's constant buffer k at PCB_BINDING + k (3..17)
#define VEL_MASK_MATCHED 1.0f    // A channel: the draw matched last frame's (its own blocks)
#define VEL_MASK_CAMERA 0.5f     // no match: camera-only (this frame's object blocks, last frame's shared blocks)
#define VEL_MASK_ZERO 0.25f      // the program cannot run twice (side effects, a varying clash): zero motion
                                 // 0: nothing drawn there this frame (no vector: a backend fills from depth)
#define SHADERKEY_BASE 52
_Static_assert(offsetof(ShaderKey, xfb) == SHADERKEY_BASE, "ShaderKey: the base fields are 52 bytes (keys without the later fields hash as before)");
static inline uint32_t maxwell_key_stencil(const ShaderKey *k) { return k ? (uint32_t)k->stencil_lo | (uint32_t)k->stencil_hi << 8 : 0; }

typedef struct {
    uint32_t handle_offset;  // byte offset of the texture handle in the bound texture cbuf
    uint8_t type;            // TEXTYPE_*
    bool shadow, is_array, is_image, bindless;
    bool pool;               // (in the padding) a pool lookup (maxwell_pool_textures): no binding of its own, the
                             // handle is a register's value at run time - see POOL_SET below
    bool stencil;            // (in the padding; GLSL) the key's stencil mask has the slot: a usampler on the texture's
                             // stencil aspect (the runtime binds a stencil view and a nearest, compare-off sampler)
    uint32_t bindless_cbuf, bindless_offset;
} ShaderTexture;

// A storage image (SUST.B; GLSL only) -> binding IMG_BINDING + i: `layout(set=S, binding=...) uniform writeonly
// image1D / 1DArray / 2D / 2DArray / 3D img<i>;` (no format: shaderStorageImageWriteWithoutFormat; float data). Its
// handle is the word at c[bindless_cbuf][bindless_offset], a uniform buffer the runtime reads at draw / dispatch time;
// bindless_cbuf 2 (the texture handle buffer): bound image slot (bindless_offset - IMG_SLOT_BASE) / 8, the handle the
// game bound there (nvnCommandBufferBindImage).
typedef struct {
    uint8_t type;            // TEXTYPE_1D, _1D_ARRAY, _2D, _2D_ARRAY or _3D
    uint8_t bindless_cbuf;
    // (fragment / compute, 2D and 2D array) the stores address a resolution-scaled image directly: row IMG_RSCALE_ROW(k)
    // of the rscale table holds (contents scale x, y, the game's level width, height); scale 1 = the stores as written
    uint8_t scaled;
    uint32_t bindless_offset;
} ShaderImage;
#define IMG_RSCALE_ROW(k) (64 - (k))  // (rows 57..64: the textures' rows 1..ntex must stay below)
#define IMG_BINDING 64
#define IMG_MAX 8
#define IMG_SLOT_BASE 0x120  // c[2]: bound image slot k's handle at 0x120 + 8k (after the 32 texture handles)
#define IMG_SLOTS 8
// c[2], NVN's texture handle buffer, past the bound images: separate texture slot k (nvnCommandBufferBindSeparateTexture)
// at SEP_TEX_BASE + 8k, separate sampler slot k at SEP_SMP_BASE + 8k. A shader ORs the two words into one handle (Tier C:
// a pool lookup). Seen in a Unity title: it binds slot 0 and its shaders read slot 0 at 0x168 / 0x568 (12-01).
#define SEP_TEX_BASE 0x168
#define SEP_TEX_SLOTS 128
#define SEP_SMP_BASE 0x568  // (SEP_TEX_BASE + 8 * SEP_TEX_SLOTS)
#define SEP_SMP_SLOTS 32

typedef struct {
    int stage;
    char *msl;              // complete MSL or GLSL source (MSL entry "main0", GLSL "main"); NULL on failure
    uint32_t cbuf_mask;     // hardware constant buffers read
    uint32_t cbuf_size[18];
    uint32_t cbuf_used[18]; // bytes read at fixed offsets (the block's declared end; 0 when indexed with a register)
    uint32_t cbuf_dynamic;  // cbufs indexed with a register: bind the whole buffer
    int ntex;
    ShaderTexture tex[64];
    uint32_t attr_mask;     // vertex: input attributes; fragment: input varyings
    uint32_t out_mask;      // vertex: output varyings; fragment: render targets written
    bool writes_depth, uses_discard, writes_point_size;
    uint8_t depth_class;    // (fragment, GLSL, the header declares a depth output) 1: it is gl_FragCoord.z (fs_depth_fragz,
                            // left out unless the key's depth_keep or NXGLUE_DEBUG_FEATURE=fs_depth_fragz=0), 2: another value
    uint64_t depth_other;   // (depth_class 2) the first word that may write the depth register otherwise (census)
    bool uses_gmem;         // global memory access: bind the guest heap at GMEM_BUFFER_INDEX
    bool uses_gmem_map;     // (GLSL compute only) gmem loads look their address up in GMap (uniform, binding
                            // GMAP_BUFFER_INDEX) and read GFast (storage, GFAST_BUFFER_INDEX) - a device-local copy of the
                            // dispatch's storage buffers - when found, stores too (copied back after the dispatch).
                            // runtime/nvn/vulkan/exec.c
    bool uses_gmem_store;   // writes global memory (STG)
    bool uses_aref;        // fragment: emulates the alpha test (key->alpha_func), reading aref (buffer AREF_BINDING)
    bool uses_psize;       // vertex: writes gl_PointSize = psize.x (key->point_size, no point size of its own; PSIZE_BINDING)
    uint16_t ssbo_read;     // storage buffer slots whose binding (address) the shader reads from the driver constants
                            // (c0 0x110 + 16 * i vertex, 0x510 + 16 * i fragment): the slots it actually uses
    bool uses_rscale;       // reads the resolution-scale table (fragment/compute buffer 18): float4 [0] = render
                            // target scale, [1 + i] = allocation scale of texture i
    uint32_t local_mem;     // bytes of local memory
    uint32_t num_insts;
    // (GLSL fragment, NXGLUE_DEBUG_FEATURE=push_cb=1) constant buffer words moved into push constants (pcw[k]: the word at byte
    // push_off[k] of cbuf push_cb[k]): the most read, loops first - kept in fast uniform registers where a driver
    // doesn't promote uniform buffer words itself (Mesa's PanVK)
    uint8_t npush, push_cb[64];
    uint16_t push_off[64], push_base;  // (push_base: the block's offset in the push range, bytes)
    uint8_t nimg;           // storage images (SUST.B): img[i] at binding IMG_BINDING + i
    ShaderImage img[IMG_MAX];
    char error[256];        // set when translation fails
    uint16_t gss_mask;      // (GLSL vertex / fragment, maxwell_gmem_ssbo) storage slots read as their own buffers GS<k>
                            // (binding GSS_BINDING + k), each LDG traced to the slot's descriptor (translate.c gss_plan)
    bool mrt_bcast;         // fragment: MRT enable clear in the header, colour 0 written to targets 1-7 too (out_mask)
    uint32_t pool_mask;     // (GLSL, maxwell_pool_textures) the pool set's bindings the shader declares: 1 << POOL_TEX_BINDING
                            // + type, 1 << POOL_DEP_BINDING + type (shadow taps), POOL_META / SMP / SMPC_BINDING
    uint32_t uint_in_mask;  // (fragment) varyings declared `flat in uvec4`: a pool handle comes from them (IPA, flat). The
                            // vertex shader of the pair has to write them as uvec4: maxwell_vs_uint_outs
    uint8_t xfb_mask;       // (vertex, key->xfb) transform feedback buffers the shader writes (XfbBuffer b: bit b)
    uint8_t vel;            // (key->velocity) vertex: 1 the previous run is emitted (pcb<k> bound for each cbuf_mask bit
                            // 3..17), 2 zero motion (side effects or a varying clash: no previous run, no pcb bindings);
                            // fragment: 1 the motion-vector output is written, 2 it is not (a varying clash)
} ShaderInfo;

// Global memory (LDG/STG) is addressed through one buffer that wraps the guest heap.
#define GMEM_BUFFER_INDEX 17
// (GLSL fragment) the alpha test reference (ShaderKey.alpha_func): uniform ARef { vec4 aref; }, .x the reference
#define AREF_BINDING 23
// (GLSL vertex) a point list draw's point size (ShaderKey.point_size): uniform PSize { vec4 psize; }, .x the size
#define PSIZE_BINDING 24
// (MSL) Metal's sampler slots a stage. A shader with more textures takes its samplers as an array of all the slots
// and the slot of each texture from a table of uints at SMAP_BUFFER_INDEX (fragment, compute; [i] = texture i's slot).
#define MSL_MAX_SAMPLERS 16
#define SMAP_BUFFER_INDEX 22
// (GLSL compute, Vulkan) the fast copy of a dispatch's storage buffers: its address table and its data
#define GMAP_BUFFER_INDEX 20
#define GFAST_BUFFER_INDEX 21
#define GMAP_MAX 16  // ranges in the table (GMap { uvec4 gmap[GMAP_MAX + 1]; }: [i].x = heap offset, .y = size, .z = word
                     // offset in GFast, .w = the bound bytes (from the entry's start: their first byte in the low 8 bits,
                     // their end in words above); [GMAP_MAX].x = count, .y = the dispatch's stamp)
// (GLSL compute) A store into table entry i's bound bytes also writes the dispatch's stamp to GFast word
// GFAST_FLAG_WORD + i: the entries a dispatch stored into, read back by exec.c (gfast_flags_poll) and turned into storage
// slots by the entry's slot bits (exec.c gmap_build) - which slots each program writes.
#define GFAST_FLAG_WORD ((32u << 20) / 4 - 64u)
extern uint64_t maxwell_gmem_base, maxwell_gmem_size;
// (GLSL / Vulkan) The heap reaches shaders in chunks of 1 << maxwell_gmem_chunk_shift bytes in two cases:
// - windows of one import where a storage buffer can't span the heap (issue #8) and lazy chunks aren't possible (or
//   NXGLUE_DEBUG_FEATURE=gmem_lazy=0): one binding per window (GMEM_CHUNK_BINDING + k in set GMEM_CHUNK_SET) and plain
//   branches, each word picking its own window (a wide access over a window's end reads both);
// - chunks imported as the game binds them (AMD APUs, Intel: vulkan/exec.c gmem_lazy; maxwell_gmem_lazy): the shader takes
//   the chunk's device address and size from a table (GChunks, binding 0) and goes through a buffer reference after
//   one bounds check per LDG / STG (an aligned 8 or 16 byte access never crosses a chunk). A chunk not imported has
//   size 0: the access reads 0 / drops the store and counts in GMiss (binding 1), with the lowest word index hit.
//   (A per-access switch over constant descriptors, tried first, took the NVIDIA driver ~40 s to compile for the
//   chain chomps' compute shader with 87 access sites, and Intel ran it as a loop over the wave.)
// 0: one buffer.
extern uint32_t maxwell_gmem_chunk_shift;
extern bool maxwell_gmem_lazy;
// Lazy mode, fragment: a shader without discard / depth output / stores declares early fragment tests (its GMiss
// atomics would turn them off); one with discard / depth output (no stores) counts no misses - the
// runtime imports the bound storage buffers' chunks before the draw. true (NXGLUE_DEBUG_FEATURE=gmem_fs_miss=1): every shader
// counts, none declares early tests.
extern bool maxwell_gmem_fs_miss;
// (GLSL) The branch state machine's SSY / PBK / PCNT stacks: true 16 named variables each, the index masked; false
// arrays of 16. The runtime picks true on Intel only (exec.c vk_exec_init; NXGLUE_DEBUG_FEATURE=stack_arrays=1 / =0 overrides):
// Intel's driver (Arc 140T, 101.9150) puts a dynamically indexed array in scratch memory and hung the GPU (device lost)
// in the lit fragment shaders' light loop (#462), while Mali-G610 (libmali g29p1) never finished building the
// variables form's pipelines (#526).
extern bool maxwell_glsl_stack_vars;
extern bool maxwell_glsl_structured;  // (the backend's default for this GPU: NXGLUE_DEBUG_FEATURE=static_stacks / _STRUCTURE override)
extern bool maxwell_glsl_push;  // (the backend's default: c1 inlined + push constants; NXGLUE_DEBUG_FEATURE=inline_c1 / _PUSH_CB override)
// (GLSL) The stages (1 << STAGE_*) whose subgroups have vote and ballot (VkPhysicalDeviceVulkan11Properties: subgroup
// supported stages, with VK_SUBGROUP_FEATURE_VOTE_BIT and _BALLOT_BIT; Mali: fragment and compute only). VOTE elsewhere
// fails by name. Default: all (exec.c sets the device's).
extern uint32_t maxwell_subgroup_vote_stages;
// RED / ATOM in vertex, tessellation and geometry shaders: the device's vertexPipelineStoresAndAtomics (exec.c); false:
// they fail by name (Mali: no driver has it). Default true.
extern bool maxwell_vertex_stores;
// SUST.B (storage images): the runtime binds them (IMG_BINDING). False: they fail by name (a runtime without the
// storage-image path, LASRecomp's). Default true.
extern bool maxwell_storage_images;
// (fragment / compute) false: SUST.B to a 2D / 2D array image addresses a resolution-scaled image directly (ShaderImage
// .scaled, rows IMG_RSCALE_ROW). True: the stores as written.
extern bool gfxhost__mx_no_scaled_stores;
// (tests) the store-coordinate class of register r at the end of a (pre-rewrite) GLSL body: bits 1 x ids, 2 y ids, 4 z ids,
// 8 data (translate.c sust_per_pixel: direct stores need x == 1, y == 2, layer without 8 / 1 / 2)
int gfxhost__mx_sust_reg_class(const char *body, int r);
// (tests) the same over EVERY write of r in the whole body (each classed by the block test at its line; a store in
// another block than its pixel math, e.g. after SSY branches)
int gfxhost__mx_sust_reg_class_global(const char *body, int r);
// (tests, glsl_finish) register r's class at body offset at (the store's line start): the block test, then over labels
// every write that can reach
int gfxhost__mx_sust_reg_class_at(const char *body, size_t at, int r);
// (GLSL) Pool lookups (Tier C bindless): a TEX.B / TXQ.B / TMML.B / TLD.B / TLD4.B whose handle register is computed,
// written under a predicate or loaded from a flat attribute (IPA .CONSTANT) samples through descriptor arrays that
// mirror the NVN texture and sampler pools, indexed by the register's value at run time: tic = h & 0xFFFFF, tsc =
// h >> 20 (Ryujinx TextureHandle.UnpackOffsets), each clamped to the pool's count, which is the index of a dummy.
// Set POOL_SET(stage) (graphics 3, compute 2; the runtime makes it, one per texture / sampler pool pair):
//  - POOL_META_BINDING: `readonly buffer PMeta { uvec4 n; vec4 m[]; } pmeta_;` n.x / n.y the texture / sampler counts,
//    m[tic] the texture's rscale row (allocation scale, content part; m[n.x] = 1)
//  - POOL_SMP_BINDING `sampler psmp[]`, POOL_SMPC_BINDING `samplerShadow psmpc[]` (the same, compare on)
//  - POOL_TEX_BINDING + type: `textureND ptex<type>[]` (nonuniformEXT); POOL_DEP_BINDING + type: the shadow taps' views
//    (depth formats only, the depth dummy elsewhere)
// A handle carried by a varying travels as bits: the fragment shader declares the location `flat in uvec4`
// (ShaderInfo.uint_in_mask) and the vertex shader writes it as `flat out uvec4` when the runtime sets
// maxwell_vs_uint_outs (the fragment shader's uint_in_mask) around its translation. An interpolated (non-flat) or
// saturated attribute, or a location read both ways, fails by name. Default false: those lookups fail as before.
extern bool maxwell_pool_textures;
extern uint32_t maxwell_vs_uint_outs;

// Transform feedback (XFB): what a vertex shader's program captures into up to four buffers while the game has
// transform feedback on (nvnCommandBufferBegin/EndTransformFeedback). Per buffer b: stride[b] bytes per vertex, and
// count[b] 32-bit words, word j (byte 4 * j of the vertex's record) taking output word loc[b][j]. Output words are
// Maxwell attribute addresses / 4, as in the hardware's varying-location table (Ryujinx TransformFeedbackDescriptor,
// MIT): 0x1C-0x1F gl_Position xyzw, 0x20 + 4 * i + c generic output i component c; MAXWELL_XFB_SKIP and anything
// else at or past 0xA0: no output there (the word is left as it was). The runtime decodes it from the program
// (xfb.c nvn_xfb_decode) and sets maxwell_xfb around the vertex stage's translation (key->xfb set).
#define MAXWELL_XFB_SKIP 0xFF
typedef struct MaxwellXfb {
    uint32_t stride[4];
    uint8_t count[4];
    uint8_t loc[4][128];
} MaxwellXfb;
extern const MaxwellXfb *maxwell_xfb;
#define POOL_SET(stage) ((stage) == STAGE_COMPUTE ? 2 : 3)
#define POOL_META_BINDING 0
#define POOL_SMP_BINDING 1
#define POOL_SMPC_BINDING 2
#define POOL_TEX_BINDING 4   // + TEXTYPE_* (9 types: 4..12)
#define POOL_DEP_BINDING 16  // + TEXTYPE_* (shadow: 1D, 2D, CUBE, 2D_ARRAY, CUBE_ARRAY, 1D_ARRAY)
// (GLSL) fmin / fmax / saturate as the GPU's own min / max / clamp instead of the helpers that test for NaN: for GPUs
// whose min / max return the operand that isn't NaN and whose clamp to [0, 1] saturates NaN to 0 (Adreno, as D3D
// requires). The backend's default (exec.c: Android); NXGLUE_DEBUG_FEATURE=fast_minmax=1 / =0 overrides.
extern bool maxwell_glsl_fast_minmax;
// (GLSL) a 32-bit I2F (int / uint -> float) as float(x >> 8) * 256 + float(x & 255) instead of float(x): the high part
// converts exactly and the one fp32 add rounds to nearest even, as Maxwell's I2F.RN does. For drivers whose int -> float
// truncates above 2^24 (Turnip, Mesa 26.1.3 on Adreno 643: tools/driver-probes p4, 14 of 32 values truncated; the split
// form 0 of 32). exec.c: GFXHOST_I2F_RNE, default the device fact (Turnip).
extern bool maxwell_glsl_i2f_rne;
// (exec.c, NXGLUE_DEBUG_FEATURE=fs_depth_fragz, default on) a fragment depth output that only ever holds gl_FragCoord.z (ShaderInfo
// depth_class 1) is left out: the fixed-function depth is that value, and early depth tests / HiZ stay on for the draw
extern bool maxwell_glsl_depth_fragz;
extern _Atomic unsigned maxwell_depth_fragz_dropped;
// (GLSL) fragment quad xor shuffles (SHFL.BFLY, immediate lane mask 1 / 2 / 3) as the neighbour's value from the fine
// derivatives, the lane as the pixel's place in its 2x2 quad, other fragment shuffles as the invocation's own value:
// for drivers without subgroup shuffles in fragment shaders (Turnip on Adreno 6xx lists compute only). The backend's
// default (exec.c, the device policy NXGLUE_DEBUG_FEATURE=quad_deriv); NXGLUE_DEBUG_FEATURE=quad_deriv=1 / =0 overrides.
extern bool maxwell_glsl_quad_deriv;
// (GLSL) gathers (TLD4, TLD4S, with or without a depth compare) on 2D textures and 2D arrays, every stage: when not
// 0, each coordinate moves by 1 / (size of level 0 * 2^(maxwell_glsl_gather_nudge_bits + 1)) - half a subtexel, 1/512
// texel at 8 bits - after the offsets and the Dynamic-resolution scale, before textureGather; the layer and the depth
// reference are left alone, and so are cube gathers. Maxwell rounds a gather coordinate to 1/256 texel before it picks
// the 2x2 footprint; hardware that doesn't (Turnip on Adreno: the boundary test) picks the footprint one texel lower
// for a coordinate a hair below a texel centre. The bias is Ryujinx's (Ryujinx.Graphics.Shader
// Translation/Transforms/TexturePass.cs InsertCoordGatherBias, MIT). The backend sets it to the device's
// subTexelPrecisionBits where the device policy NXGLUE_DEBUG_FEATURE=gather_nudge is on (exec.c); NXGLUE_DEBUG_FEATURE=gather_nudge=1 / =0
// overrides.
extern int maxwell_glsl_gather_nudge_bits;
// (GLSL) The stages (1 << STAGE_*) whose subgroups have the basic operations (VkPhysicalDeviceSubgroupProperties:
// supportedStages, with VK_SUBGROUP_FEATURE_BASIC_BIT): S2R SR_LANEID reads gl_SubgroupInvocationID & 31 there; in
// any other stage the invocation is lane 0 of its warp. Default: all (exec.c sets the device's; Mali: fragment and
// compute only).
extern uint32_t maxwell_subgroup_lane_stages;
// (GLSL) The stages (1 << STAGE_*) whose subgroups have the basic operations and shuffles (supportedStages, with
// VK_SUBGROUP_FEATURE_BASIC_BIT and _SHUFFLE_BIT): SHFL is a subgroup shuffle within the invocation's 32-lane slice
// there; in any other stage the invocation is lane 0 of its warp (its own value, Maxwell's predicate). Default: all.
extern uint32_t maxwell_subgroup_shuffle_stages;
// (GLSL) The stages (1 << STAGE_*) whose subgroups have the shuffles and the quad operations (supportedStages, with
// VK_SUBGROUP_FEATURE_QUAD_BIT): a fragment quad xor (SHFL.BFLY, lane mask 1 / 2 / 3) is subgroupQuadSwapHorizontal /
// Vertical / Diagonal there, which include helper invocations (translate.c quad_swap_fn; GFXHOST_QUAD_SWAP=0: the
// subgroupShuffleXor text). Default: none (exec.c sets the device's).
extern uint32_t maxwell_subgroup_quad_stages;
// SHFL's helpers (translate.c shfl_segment), one text for GLSL, MSL and C (tests/core/t_core_shfl.c compiles it with
// `typedef uint32_t uint`; no bool / true / false in it, which C's stdbool.h would rename). m = the mode (0 IDX, 1 UP,
// 2 DOWN, 3 BFLY), l = the Maxwell lane (0-31), h = the host subgroup lane (the Maxwell lane is h & 31: each 32-lane
// slice of the subgroup is a warp), b = SHFL's b (lane, offset or xor mask: its low 5 bits), c = SHFL's c (clamp in
// bits 0-4, segment mask in bits 8-12), n = the host subgroup size. nvx_shfl_j: the Maxwell source lane before the
// bounds test; nvx_shfl_ok: Maxwell's in-bounds predicate (1 / 0); nvx_shfl: the host lane to read (the invocation's
// own when out of bounds or at / past n). (The predicate is a function of its own, not a bit packed beside the lane:
// RADV in Mesa 25.2.8 (780M) dropped the inner mask of a shuffle index of the form ((x & m) | 0x10000u) & 0xFFFFu
// and read the wrong lane; lavapipe read the right one. tests/core/shfl_gpu.c.)
#define MAXWELL_SHFL_FN \
uint nvx_shfl_j(uint m, uint l, uint b, uint c) { \
    uint s = b & 31u, g = (c >> 8u) & 31u; \
    return m == 0u ? ((l & g) | (s & ~g)) : m == 1u ? l - s : m == 2u ? l + s : l ^ s; \
} \
uint nvx_shfl_ok(uint m, uint l, uint b, uint c) { \
    uint s = b & 31u, g = (c >> 8u) & 31u, j = nvx_shfl_j(m, l, b, c), hi = (l & g) | (c & 31u & ~g); \
    return (m == 1u ? (s <= l && j >= hi) : j <= hi) ? 1u : 0u; \
} \
uint nvx_shfl(uint m, uint h, uint b, uint c, uint n) { \
    uint src = nvx_shfl_ok(m, h & 31u, b, c) != 0u ? (h & ~31u) | nvx_shfl_j(m, h & 31u, b, c) : h; \
    return src < n ? src : h; \
}
// (rt_kind 4, translate.c) a colour value for a 16-bit float target rounded toward zero to an fp16 value, one text for
// GLSL and C (tests/core/t_core_f16rtz.c compiles it with `typedef uint32_t uint` and C forms of floatBitsToUint /
// uintBitsToFloat / floor). On the bits: Inf and NaN pass (masking a NaN's low mantissa bits could make it Inf); past
// 65504 (0x477FE000): 65504 with the value's sign; the fp16 normal range (from 2^-14, 0x38800000): the top 10 mantissa
// bits kept; below it: a multiple of the fp16 subnormal step 2^-24 (5.9604644775390625e-8), toward zero, sign kept.
#define MAXWELL_F16RTZ_FN \
float f16rtz(float v) { \
    uint u = floatBitsToUint(v), m = u & 0x7FFFFFFFu, sg = u & 0x80000000u; \
    if (m >= 0x7F800000u) return v; \
    if (m > 0x477FE000u) return uintBitsToFloat(sg | 0x477FE000u); \
    if (m >= 0x38800000u) return uintBitsToFloat(u & 0xFFFFE000u); \
    return uintBitsToFloat(floatBitsToUint(floor(uintBitsToFloat(m) * 16777216.0) * 5.9604644775390625e-8) | sg); \
}

#define MAXWELL_STR_(...) #__VA_ARGS__
#define MAXWELL_STR(...) MAXWELL_STR_(__VA_ARGS__)
// The stage's compiler constants (c1: the bytes after its code), set by the caller around maxwell_translate (under its
// lock). GLSL with NXGLUE_DEBUG_FEATURE=inline_c1=1: statically indexed c1 reads become literals (no buffer load).
extern const uint8_t *maxwell_const_data;
extern uint32_t maxwell_const_size;
// NXGLUE_DEBUG_FEATURE=push_cb: the fragment shader's push words start at maxwell_push_base (bytes: after the vertex shader's),
// at most maxwell_push_cap words in all (set by the caller around maxwell_translate)
extern uint32_t maxwell_push_base, maxwell_push_cap;
// (GLSL / Vulkan) No heap import (panvk, Honeykrisp: no VK_EXT_external_memory_host, issue #483): every stage reaches
// its storage buffers through the address table (GMap / GFast, as compute does), which points into copies of the
// guest memory they cover (vulkan/exec.c gmir_). Accesses outside the table read 0 and drop their stores.
extern bool maxwell_gmem_mirror;
// (GLSL compute) workgroup shared memory (LDS / STS / ATOMS -> `shared uint smem[]`): the program's shared size in
// bytes from its control section (exec.c; 0 = unknown: the immediate addresses, or the limit when register-indexed)
// and the device's maxComputeSharedMemorySize
extern uint32_t maxwell_cs_shared_bytes, maxwell_cs_shared_max;
// (GLSL / Vulkan, NXGLUE_DEBUG_FEATURE=gmem_ssbo) Vertex / fragment loads whose address is a storage buffer descriptor (c0
// 0x110 + 16 * i vertex, 0x510 + 16 * i fragment) plus an offset read that slot's range as their own storage buffer
// GS<i> (binding GSS_BINDING + i of the stage's set; ShaderInfo.gss_mask), at (address - descriptor address + the
// descriptor's fourth word, which the runtime sets to where the address sits in the binding: exec.c gss_prepare). Past
// the range: the usual path; with the copies' table (maxwell_gmem_mirror) a shader whose every global access is such a
// load takes no heap and no table, and reads 0 past its ranges (as the table does).
extern bool maxwell_gmem_ssbo;
#define GSS_BINDING 100
// Lazy mode, vertex / fragment: the chunks under the draw's storage buffers (where the heap reads are) come as push
// constants, GDirect { uvec4 gd[GMEM_DIRECT_MAX]; } (x = first word, y = words, 0: unused, z, w = device address), and
// as storage buffers GDir<k> at GMEM_DIRECT_BINDING + k of the chunk set: an access in one is a compare and a plain
// storage buffer load (not a buffer reference: on Intel those miss the bindless surface path and the translator's
// dispatch loop can't hoist them), no table read and no miss path (exec.c gmem_direct_pick). The table after them.
#define GMEM_DIRECT_MAX 4
#define GMEM_DIRECT_BINDING 2  // lazy: GDir<k> at 2 + k (k < GMEM_DIRECT_MAX; unused: a small zero buffer)
#define GMEM_CHUNKS_MAX 256  // chunks at most (HEAP_MAX in 16 MB chunks is 208)
#define GMEM_CHUNK_SET(stage) ((stage) == STAGE_COMPUTE ? 1 : 2)
#define GMEM_CHUNK_BINDING 0  // windows: GMem<k> at binding k; lazy: the GChunks table
#define GMEM_MISS_BINDING 1   // lazy: GMiss { uint n[GMEM_CHUNKS_MAX]; uint w[GMEM_CHUNKS_MAX]; } (accesses, lowest word hit)
static inline int maxwell_gmem_chunks(void) {
    return maxwell_gmem_chunk_shift ? (int)((maxwell_gmem_size + (1ull << maxwell_gmem_chunk_shift) - 1) >> maxwell_gmem_chunk_shift) : 1;
}
// Debug: when translating the shader whose code starts at maxwell_dbg_code, output register
// maxwell_dbg_reg as captured after the instruction at maxwell_dbg_pc (greyscale, all targets).
extern const uint8_t *maxwell_dbg_code;
extern uint32_t maxwell_dbg_pc;
extern int maxwell_dbg_reg;
// Debug: the vertex shader at maxwell_dbg_vs writes each vertex's position to buffer 18 (slot iid*8+vid).
extern const uint8_t *maxwell_dbg_vs;
#define DBG_VS_BUFFER_INDEX 29

// code: shader binary (with the 0x50-byte SPH header for graphics stages)
ShaderInfo *maxwell_translate(const uint8_t *code, size_t max_size, int stage, const ShaderKey *key);
void maxwell_free(ShaderInfo *s);
// Disassemble for debugging (writes text to f).
void maxwell_disassemble(const uint8_t *code, size_t max_size, int stage, void *file);
