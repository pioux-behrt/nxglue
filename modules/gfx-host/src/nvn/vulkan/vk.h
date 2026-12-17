// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/vulkan/vk.h (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// Vulkan backend for the NVN layer (Windows; macOS uses runtime/nvn/metal.m + renderer.m).
// Files: device.c (instance, window, swapchain, present, screenshots, ImGui hooks), textures.c (images, uploads,
// views), exec.c (command execution: passes, draws, clears, copies, compute), shaders.c (GLSL -> SPIR-V, programs,
// pipelines). Mirrors the Metal backend's behaviour; differences are noted where they happen.
//
// Synchronisation model: every image lives in VK_IMAGE_LAYOUT_GENERAL, and a full memory barrier separates
// render passes, copies and dispatches (Metal tracks these hazards itself). Submissions are numbered; a timeline
// semaphore signals each number, which is what NVN fences (renderer_fence_seq / renderer_wait_seq) wait for.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "vk_init.h"  // (VKI: the Vk struct builders)
#if __has_include(<vma/vk_mem_alloc.h>)
#include <vma/vk_mem_alloc.h>
#else
#include <vk_mem_alloc.h>  // (Debian / Ubuntu libvulkan-memory-allocator-dev)
#endif

#include "../nvn.h"
#include "../texdec.h"
#include "../maxwell/shader.h"
#include "../../device/device.h"  // (device facts: GfxhostDevInfo; the shared instance / device setup)

void vk_device_fault_report(void);
#define VK_CHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { if (r_ == VK_ERROR_DEVICE_LOST) vk_device_fault_report(); \
    FATAL("%s failed: %d (%s:%d)\n", #x, r_, __FILE__, __LINE__); } } while (0)

// Swapchain images the renderer keeps (the driver decides how many it makes from the count asked)
#define VK_SC_MAX 8
typedef struct {
    VkInstance inst;
    VkPhysicalDevice phys;
    VkDevice dev;
    VkQueue queue;
    uint32_t qfam;
    uint32_t ts_bits;          // the queue's timestampValidBits (0: no timestamps)
    VmaAllocator vma;
    VkPhysicalDeviceProperties props;
    GfxhostDevInfo dq;           // named device facts (src/device/policy.c): no vendor / driver ids outside src/device/
    VkPipelineCache pcache;
    VkSemaphore timeline;      // value = last completed submission number
    VkCommandPool pool;        // render thread only
    bool custom_border, divisor, host_import, dmabuf;
    bool easu_f16;             // the input upscale's EASU / RCAS in half precision (NXGLUE_DEBUG_FEATURE=easu_fp16; shaderFloat16 enabled)
    // decoded video as DMA-BUFs (textures.c renderer_upload_dmabuf; src/device/device.h GfxhostVkDev vid_*)
    bool vid_modifier, vid_sem_fd, vid_foreign, vid_drm, vid_render;
    int64_t vid_render_major, vid_render_minor;
    // VK_EXT_vertex_input_dynamic_state (exec.c): the vertex layout is set per draw (vkCmdSetVertexInputEXT), not
    // baked into each pipeline - fewer pipelines. Off: no extension / feature, or NXGLUE_DEBUG_FEATURE=dyn_vertex=0.
    bool vids;
    PFN_vkCmdSetVertexInputEXT set_vertex_input;
    // (r24) the device path (src/device/vk_setup.c gfxhost__vk_caps): api_eff VK_API_VERSION_1_3, or _1_2 with khr13
    // (the 1.3 functionality from extensions: SPIR-V 1.5, the KHR / EXT entry points in fn). Every 1.3 command goes
    // through fn. creation_feedback / format_props3: those structs may be chained.
    uint32_t api_eff;
    bool khr13, creation_feedback, format_props3;
    // (r48) khr12: used at 1.1 (timeline semaphores, buffer addresses by their KHR names in fn); terminate: discard
    // may be OpTerminateInvocation; maint4: VkPhysicalDeviceMaintenance4Properties readable; spirv: the SPIR-V
    // target 13 .. 16 (shaders.c, in the cache key)
    bool khr12, terminate, maint4;
    uint32_t spirv;
    GfxhostVkFn fn;
    // VK_EXT_transform_feedback (exec.c xfb_*, record.c): on, the buffer count it may bind (at most 4), the commands
    bool xfb;
    uint32_t xfb_buffers;
    PFN_vkCmdBindTransformFeedbackBuffersEXT xfb_bind;
    PFN_vkCmdBeginTransformFeedbackEXT xfb_begin;
    PFN_vkCmdEndTransformFeedbackEXT xfb_end;
    // NXGLUE_DEBUG_TEST=gpl_probe=1 only (exec.c gpl_probe, measurement): VK_EXT_graphics_pipeline_library enabled
    bool gpl_probe;
    // NXGLUE_DEBUG_FEATURE=gpl=1 / =2 / =3 (exec_pipe.c gpl_build, default off; the device enables the extension for it): a
    // pipeline the cache does not hold is fast-linked from graphics pipeline libraries, then replaced by an optimized
    // one built behind it: =1 a whole pipeline (into the cache, so the next run finds it), =3 a link-time optimized
    // link of the same libraries; =2 fast link only (measurement: the fast-linked pipelines' GPU cost)
    uint8_t gpl;
    bool gpl_cc;  // pipelineCreationCacheControl on (the cache-only try before the libraries)
    bool map_placed, unmap_reserve;  // VK_EXT_map_memory_placed: driver memory mapped at a given address (exec.c guest_heap_dmabuf)
    bool heap_dmabuf_default;  // the heap as driver memory by default: RADV and Mesa's PanVK (device.c; NXGLUE_DEBUG_FEATURE=heap_dmabuf overrides)
    bool cb_release;  // command buffers reset with RELEASE_RESOURCES before each begin: Arm's driver (device.c; NXGLUE_DEBUG_FEATURE=cb_release)
    bool ssbo_chunks;  // stores and atomics from fragment and vertex shaders (exec.c: the heap in chunks counts misses)
    bool lazy_heap, bda;  // the heap imported chunk by chunk (device.c lazy_heap_predicted), buffer device addresses enabled for it
    bool heap_probe;      // one import tried at the start, lazy chunks if it runs out of memory (exec.c whole_import_probe_oom)
    // on by default on integrated GPUs only (device.c; NXGLUE_DEBUG_FEATURE=lean_usage / NXGLUE_DEBUG_FEATURE=smaa_stencil /
    // NXGLUE_DEBUG_FEATURE=+/-frame_clear override):
    bool lean_usage;      // colour images list their view formats instead of a bare MUTABLE_FORMAT (textures.c create_image)
    bool srgb_twin_lazy;  // (lean usage) UNORM RGBA8 / BGRA8 images made without their sRGB twin until a view asks for it
                          // (device.c: Intel Gen9 by default, NXGLUE_DEBUG_FEATURE=srgb_twin_lazy=0 / =1; textures.c create_image)
    bool smaa_stencil;    // SMAA's weights pass only where the edge pass found edges (exec.c post_process)
    bool no_frame_clear;  // scene targets not cleared at their first use in each frame (textures.c renderer_texture_frame_fresh)
    // each vertex + fragment program's varyings renumbered from 0 (exec.c compile_program, spirv_varyings.c):
    // the NXGLUE_DEBUG_FEATURE=varying_compact row, on for Mesa drivers (PanVK before 26.1 misreads Locations 16 and up)
    bool varying_compact;
    bool pool_on;  // GFXHOST_POOL_TEXTURES=1 and the descriptor-indexing features enabled (pool.c, translate.c maxwell_pool_textures)
    bool pool_uab; // the pool set is update-after-bind (vk_setup.c; else plain: written only while no command buffer uses it)
    // window
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat sc_format;
    VkExtent2D sc_extent;
    uint32_t sc_count;
    VkImage sc_images[VK_SC_MAX];
    VkImageView sc_views[VK_SC_MAX];
    BeCaps caps;          // (backend split stage 3) the neutral caps, filled at device init (adopt_device); be_caps()
} VkG;
void vk_exec_tables_report(const char *why);  // (exec.c: the object caches' use, with the memory report)
void vk_log_memory(const char *why);  // (device.c: per-heap budget and use, at start and on allocation failures)
extern VkG g_vk;
// ---- the pool set (pool.c): Tier C bindless lookups
VkDescriptorSetLayout vk_pool_layout(void);  // VK_NULL_HANDLE: pool lookups off
VkDescriptorSet vk_pool_set(NvnDescPool *tp, NvnDescPool *sp, uint32_t need);  // (per pool draw / dispatch, before its pass begins: may submit)
void vk_pool_bound(VkDescriptorSet set);     // (where that set is bound)
void vk_pool_view_dead(VkImageView v);       // (textures.c defer)
const char *vk_pool_stats(void);             // (the fps line)

// ---- submissions (exec.c)
// Work is recorded into the current command buffer; uploads go into a separate one that runs first.
VkCommandBuffer vk_cmd(void);         // current command buffer (outside any rendering unless exec.c began one)
VkCommandBuffer vk_upload_cmd(void);  // upload command buffer of the pending submission
uint64_t vk_pending_seq(void);        // number the pending submission will get
uint64_t vk_completed_seq(void);      // the timeline's value: queries the driver (and raises vk_done_seq)
// Cached: the highest completed value seen by a query or a finished wait (only grows; stale = conservative)
extern uint64_t vk_done_seq;
static inline uint64_t vk_completed_cached(void) { return __atomic_load_n(&vk_done_seq, __ATOMIC_ACQUIRE); }
bool vk_seq_done(uint64_t seq);       // seq is done: the cache first, the driver only when seq is past it
// One scan over seqs ("which of these are done"): at most one driver query, none when every seq it asks about is at
// or below the cache. Same answers as one vk_completed_seq() before the scan (the value can only be newer).
typedef struct { uint64_t v; bool fresh; } VkDone;
static inline VkDone vk_done_begin(void) { VkDone d = {vk_completed_cached(), false}; return d; }
static inline bool vk_done(VkDone *d, uint64_t seq) {
    if (seq <= d->v) return true;
    if (d->fresh) return false;
    d->v = vk_completed_seq(), d->fresh = true;
    return seq <= d->v;
}
void vk_wait_seq(uint64_t seq);
void renderer_submit(void);           // submit the pending work (ends the open pass)
void vk_full_barrier(VkCommandBuffer cb);
// (NXGLUE_DEBUG_LOG=prof / NXGLUE_DEBUG_LOG=gpuprof_at) one counter per barrier site of the audit (research/tile-audit-20261204.md section D): B_D<n> = its row
// there; counted where the barrier is recorded; printed by vk_barstat_report (exec.c) with the profiler line and the gpuprof summary.
enum { B_D1A, B_D1B, B_D2, B_D4A, B_D4B, B_D4C, B_D4D, B_D4E, B_D4F, B_D5, B_D6, B_D7, B_D8, B_D9, B_D11, B_D12, B_D13, B_D15, B_D16, B_N };
extern uint64_t stat_bar[B_N];
extern bool g_gpuprof_frame;
void gp_mark(VkCommandBuffer cb, const char *fmt, ...);
#define BAR_FULL(cb, id) (stat_bar[id]++, vk_full_barrier(cb))
// GPM: a gpuprof mark that names the library pass recorded next (off = one load and a not-taken branch)
#define GPM(cb, ...) do { if (__builtin_expect(g_gpuprof_frame, 0)) gp_mark((cb), __VA_ARGS__); } while (0)
#define BAR_FULLM(cb, id, ...) do { GPM(cb, __VA_ARGS__); BAR_FULL(cb, id); } while (0)
void vk_end_pass(void);
// An NVN / Maxwell compare function (1 never .. 7 greater-or-equal; 0, 8 and any other value: always) as a VkCompareOp:
// the depth / stencil tests (exec_draw.c) and depth-compare samplers (textures.c)
static inline VkCompareOp vk_compare_op(uint32_t f) {
    static const VkCompareOp ops[8] = {VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL,
                                       VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL,
                                       VK_COMPARE_OP_GREATER_OR_EQUAL};
    return f < 8 ? ops[f] : VK_COMPARE_OP_ALWAYS;
}
void vk_submit_extra(VkSemaphore wait, VkSemaphore signal, VkCommandBuffer extra);  // submit + one more cb (present)
#define VK_SUBMIT_WAITS 3  // (the recorder carries 4 waits: the present image and these)
bool vk_submit_add_wait(VkSemaphore s);  // exec.c: the next submission waits on s (decoded video); false: full
// GPU timer (exec.c gpu_timer_add): the window image's submission starts its counted work here (after its acquire wait)
void vk_gpu_timer_window_start(void);
uint32_t vk_gpu_frame_stats(double *med, double *p90);  // exec.c: GPU ms per frame since the last call (median, p90); the sample count, 0: none
bool vk_gpu_split_ns(uint64_t out[4]);  // cumulative: game GPU ns, window GPU ns, frame spans' ns, frames; false: no timer
uint64_t vk_cum_wait_ns(void);          // cumulative vk_wait_seq time
// dma-heap pool backing (dmapool.c, GFXHOST_POOL_DMAHEAP): CPU_CACHED pools moved onto system-heap dma-bufs at their
// guest address and read in place through one import each
bool vk_ovs_no_inplace(void);  // (exec.c: the overlap safety reads no pool region in place)
bool vk_dmap_on(void);
bool vk_dmap_ubo(void);
bool vk_dmap_census(void);  // (GFXHOST_POOL_DMAHEAP=3: heavy pools read in place, also under the in-place guard)
void vk_dmap_ubo_seen(uint64_t addr, uint64_t size);  // (census: a uniform buffer bound from a moved pool: copied for good)
bool vk_dmap_direct(uint64_t addr, uint64_t size, bool ubo, VkBuffer *buf, VkDeviceSize *off);  // (render thread)
bool vk_dmap_overlaps(uint64_t addr, uint64_t size);
void vk_chg_mark(uint64_t addr, uint64_t size);  // (exec.c, any thread: guest memory the CPU certainly wrote just now; chg.h)
void vk_dmap_inline_flush(void);
void vk_dmap_submit(void);  // (before the pending submission is queued: the pages read in place cleaned)
void vk_dmap_reset(void);
void vk_dmap_stats(void);
// (device.c) CPU time blocked presenting, cumulative ns: [0] frame slot's fence, [1] window image acquire, [2] present;
// [3]: frames presented
extern uint64_t g_vk_frame_waits[4];

// Transient GPU-visible memory that lives until the submission it was allocated for completes.
typedef struct { VkBuffer buf; uint64_t off; void *ptr; } VkSpan;
VkSpan vk_transient(uint64_t size, uint64_t align);
VkSpan vk_transient_copy(const void *data, uint64_t size, uint64_t align);
VkSpan vk_readback(uint64_t size);  // host-cached GPU -> CPU staging (read right after the copy completes)
void vk_readback_sync(uint64_t size);   // after the GPU wait, before the CPU reads the first size bytes (non-coherent types)
void vk_readback_wrote(uint64_t size);  // after the CPU wrote into the first size bytes
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout layout);

// ---- textures (textures.c)
typedef struct TexBackend {
    VkImage image;
    VmaAllocation mem;
    VkFormat format;
    VkImageViewType base_type;
    uint32_t width, height, depth, layers, levels, samples;
    VkImageAspectFlags aspect;
    bool gpu_owned, uploaded, dynamic;
    uint64_t data_hash, sample_hash, checked_frame, full_frame;
    uint32_t wgen;  // page write tracking generation at the last upload check (textures.c)
    bool scalable, presented;
    bool ui_pending;   // (GFXHOST_UI_TARGETS=auto) a chain member to be made again in the UI group at its next use (textures.c vk_tex_ui_mark)
    bool slice_views;  // (3D colour images) made 2D_ARRAY_COMPATIBLE: a slice can be a render target (textures.c vk_view)
    uint32_t group, tclass;  // (scalable) the plugins' scale group (allocated at its own scale) and target class (textures.c tex_group)
    uint64_t touched_frame, frame_cleared;
    uint64_t dbg_rt_frame;  // the last frame it was a colour target (NXGLUE_DEBUG_LOG=log_present_src; exec.c draw_bakes)
    uint64_t rt_prev_frame; // the one before that (exec.c draw_bakes: was it a target in the frame before this one)
    uint32_t level_gen;
    float sx, sy;        // the scale the contents were drawn at (scalable textures)
    float ax, ay;        // the allocation scale (the image's size; Dynamic: the contents use a part of it)
    void *pending_rgba;  // host-produced pixels (video) waiting to be uploaded on the render thread
    uint32_t pending_w, pending_h, pending_stride;
    bool pending_nv12;        // pending_rgba holds NV12 (Y, then UV at pending_uv_off): converted on the GPU
    uint32_t pending_uv_off;
    uint32_t pending_colour;  // (NV12) the frame's colour word (renderer_upload_nv12_cs; 0 = BT.601 limited)
    bool pending_dmabuf;      // pending_rgba is a decoded frame as DMA-BUFs (textures.c VidFrame): imported, the NV12 pass
    TexDec dec;          // a block format decoded on the CPU on upload (texdec.h: ASTC, BC); kind 0: the guest's own format
    // (NXGLUE_DEBUG_TUNE=texdec_async, textures.c td_*) upload generation (a newer upload drops older decodes still queued), decodes
    // queued and not in the image yet, decoded data ever copied in, placeholder clear made
    uint32_t td_gen, td_pending;
    bool td_landed, td_cleared;
    // (textures.c tex_define) the image holds contents someone put there: zeroed when made (depth / stencil, scalable
    // colour targets) or at its first use before any upload or GPU write (every other colour image that can be cleared)
    bool defined;
    int reg;  // slot in textures.c's live list + 1 (a reboot destroys them all)
    // (g_vk.lean_usage) the only formats views of this image may have: nview_fmt 0 = any compatible one
    VkFormat view_fmt[2];
    uint8_t nview_fmt;
    // (NXGLUE_DEBUG_TUNE=stencil_ops) 0: nothing put in the stencil yet; 1: cleared whole to sten_val and not read since (passes
    // need not load or store it: the value comes back as a load-op clear or a clear before a read); 2: passes keep it
    uint8_t sten_state, sten_val;
    // (textures.c tex_backend) live texture objects over the same memory and shape share one backend (objects.c
    // nvn_tex_live_twin): users[0] is the one textures.c's live list holds; the backend goes with the last user
    // (NXGLUE_DEBUG_FEATURE=tex_size_alias, objects.c nvn_tex_size_aliases) a user may be a smaller view of the same memory: its
    // contents are the image's top-left part (gw x gh: the guest size the image was made for, its first user's)
    NvnTexture *users[16];
    uint8_t nusers;
    uint32_t gw, gh;
    // (size alias) the guest size of the user the image was last rendered through (0: none yet): a smaller user reads
    // its top-left part only when that write came through a smaller user; after a write through a user of the full size
    // gw x gh (a game pass that writes the full-size object at full viewport) it reads the whole image
    uint32_t cw, ch;
    VkImageUsageFlags usage;  // the image's (STORAGE: create_image storage_usage_ok)
    bool storage_checked;     // (tex_backend) the storage safety net looked at it
    // (g_vk.srgb_twin_lazy) made without its sRGB twin (twin_dropped); a view asked for the twin (twin_wanted: tex_backend
    // makes the image again with it, once: twin_kept)
    bool twin_dropped, twin_wanted, twin_kept;
    int64_t sbytes;           // (scalable, frame group) its bytes in the render-scale budget's count (game_size.c)
    int64_t sunit;            // ... the same bytes at allocation scale 1 (sbytes / (ax x ay)): the projection's input
    // (scalable, textures.c vk_storage_view: storage_side.h) the game-size image a compute dispatch stores through when the
    // texture is not at exactly 1x; made at the first such bind, dropped with the image (destroy_image)
    struct TexBackend *side;
    // (textures.c views, R0) the view cache slots that hold its views, so views_forget clears those and does not scan the
    // whole table; a listed slot may since hold another backend's view (checked). view_over: more than fit, or view_self
    // is not this backend (made zeroed or copied outside textures.c): views_forget scans, as before
#define TEX_VIEW_SLOTS 16
    uint16_t view_slot[TEX_VIEW_SLOTS];
    uint8_t nview_slot;
    bool view_over;
    const struct TexBackend *view_self;
    // (exec_split.c, NXGLUE_DEBUG_LOG=split_log) the frame tag it was last entered in the split's target table, and its index there
    uint64_t split_frame;
    uint16_t split_idx;
    // (exec_split.c) the frame tag of the split answer that classed it scene (the aspect crop's composite test)
    uint64_t split_scene_tag;
    // (exec_split.c) the frame tag of the split answer whose final chain held it (the presented image, or the UI base and
    // the targets that reach the presented image by a copy or a composite draw): the aspect crop squeezes the UI drawn there
    uint64_t split_chain_tag;
    // (exec_split.c aspect_latch, aspect crop / zoom) the layout its draws use this frame, latched at the frame's first
    // draw or copy into it (asp_gen: the latch's generation; the present uses its presented texture's latch)
    uint32_t asp_gen;
    float asp_k, asp_cx, asp_cy;   // the UI squeeze (1: none) and its box centre in the image (0..1)
    float asp_uv[4], asp_vis[4];   // the image part presented and the window rect it goes to
    struct DepthTwin *dtwin;  // (textures.c vk_depth_twin_view) a shadow sampler reads this colour image: its depth copy
} TexBackend;

// (textures.c, NXGLUE_DEBUG_TUNE=texdec_async) block decodes on worker threads: queued ones land at each submission
// (vk_submit_extra), before a copy touches the texture (settle); per-frame accounting from vk_frame_end
void vk_texdec_submit_point(void);
void vk_texdec_settle(TexBackend *b);
void vk_texdec_frame(void);
// Linear render targets the CPU reads (textures.c): noted at begin_pass, copied at submission end, written to guest
// memory once done (next to gmir_writeback), stats per interval, reset with the GPU idle
void vk_lrt_note(NvnTexture *t, TexBackend *b);
void vk_lrt_record(VkCommandBuffer cb);
void vk_lrt_writeback(void);
void vk_lrt_stats(void);
void vk_lrt_reset(void);

TexBackend *vk_tex(NvnTexture *t, bool for_render);  // backend image (uploads CPU contents unless for_render)
// Decoded block textures (texdec.h, NXGLUE_BC_DECODE): what the decode paths could not serve as the console would,
// counted for the [texdec] stats line (render thread). readback_guest: texture -> buffer copies served from the
// guest's own blocks; readback_skip: not served (GPU-owned or no guest storage); copy_skip: texture <-> texture copies
// skipped (decoded vs not, or texels of another size); view_own: views kept in the image's own format (a non-BC view
// format, another BC kind or the other signedness); img_fallback: decoded images whose creation failed (the RGBA8
// fallback, left empty unless its texels are 4 bytes); buf_short: buffer -> texture copies whose row stride is shorter
// than the region's block row.
typedef struct { uint64_t readback_guest, readback_skip, copy_skip, view_own, img_fallback, buf_short; } VkDecCounts;
extern VkDecCounts vk_dec_counts;
// (exec.c copy_texture_to_buffer) a decoded texture's region as the guest's own blocks, read from guest memory: true
// when served (t has guest storage, no GPU copy wrote it since its upload; rows of `row` bytes, slices `img` apart)
bool vk_tex_guest_blocks(NvnTexture *t, int level, const int32_t rg[6], uint64_t row, uint64_t img, uint8_t *dst);
// (exec.c) decoded bytes staged in the submission being recorded: past a budget, the next pass start submits early
void vk_ring_note_decoded(uint64_t bytes);
// SUST.B (exec.c image_info): a storage view of one level of t, VK_NULL_HANDLE with *why when it can't have one.
// compute: a compute dispatch's bind (outside any render pass); a resolution-scaled texture then gets a view of its
// game-size side image (storage_side.h), its contents blitted in on cb now; vk_storage_sides_finish(cb) after the
// dispatch blits them back. vk_storage_sides_pending: side images bound since the last finish (a barrier is due).
// row (NULL: the shader stores the game's texels as written): the shader can address a resolution-scaled image itself
// (translate.c emit_sust, ShaderImage.scaled); a scaled texture in a compute dispatch then gets a view of its own image
// and row its rscale row (contents scale x, y, the game's level width, height) instead of a side image; otherwise row
// is (1, 1, ...): the stores as written.
VkImageView vk_storage_view(NvnTexture *t, const NvnTextureView *v, bool has_view, int textype, bool compute, const char **why,
                            float row[4]);
int vk_storage_sides_pending(void);
void vk_storage_sides_finish(VkCommandBuffer cb);
VkImageView vk_dummy_storage_view(int textype);  // 1x1 RGBA8 storage image of that type: stores go nowhere
VkFormat vk_format(uint32_t nvn_format);
VkFormat vk_image_format(uint32_t nvn_format, VkImageAspectFlags *aspect);  // (shader preparation)
void vk_pipeline_cache_save(void);
// The device acceptance (kept by M1b): the core takes a device gfxhost__vk_create_device made on
// inst (headless: no surface, no swapchain) instead of making its own; ts_bits as gfxhost__vk_pick_device gave it.
// Then the core's device-level init (vk_exec_init, vk_shaders_init), as after the window's device.
// pcache: the owner's VkPipelineCache (H7, D32; VK_NULL_HANDLE: an empty one of the core's), never saved here
void gfxhost__core_vk_adopt(VkInstance inst, const GfxhostVkDev *d, uint32_t ts_bits, VkPipelineCache pcache);
// An owner's present target (C2b, D18; NULL in stage A): at the end of each executed present, on the thread that ran
// it, with the presented texture's image (layout GENERAL, as the core keeps every image), its format and size. The
// frame's submissions are on the queue and the recorder is drained and idle when it is called, so the owner may
// submit on g_vk.queue from inside it (the core makes no queue call until it returns).
extern void (*gfxhost__core_on_frame_image)(uint64_t frame, VkImage image, VkFormat format, uint32_t w, uint32_t h);
// An owner's render scale (B3 C3, D26; NULL in stage A, which keeps output_scale's): at the end of each executed
// present, before the frame image goes to the owner, with the presented texture's guest size; *sx, *sy (preset to
// the current scale) become the render and allocation scale of the scalable targets from the next frame on.
extern void (*gfxhost__core_render_scale)(uint32_t guest_w, uint32_t guest_h, float *sx, float *sy);
// Device loss through an owner (C4; NULL in stage A, which submits to the driver itself and stops
// on a lost device as before). queue_submit2: every submission of the core goes through it (the B2 library's one
// submit wrapper: its fault point, LOST, the queue's lock); a VK_ERROR_DEVICE_LOST from it is not fatal: the core
// signals the submission's timeline value from the host (gfxhost__vk_submit2), so nothing waits for work that never
// reaches the GPU. device_lost: a wait (vk_wait_seq) saw the driver's VK_ERROR_DEVICE_LOST; the wait returns.
extern VkResult (*gfxhost__core_queue_submit2)(const VkSubmitInfo2 *si, VkFence fence);
extern void (*gfxhost__core_device_lost)(const char *why);
VkResult gfxhost__vk_submit2(const VkSubmitInfo2 *si, VkFence fence);  // (exec.c) the core's one vkQueueSubmit2
int gfxhost__vk_seq_wait_for(uint64_t seq, uint64_t timeout_ns);     // (exec.c) 1: the timeline reached seq (or an error)
void vk_exec_init(void);
void vk_shaders_init(void);
// (device.c) pipelines as vkCreate*Pipelines with g_vk.pcache, or from / into our stored binaries (VK_KHR_pipeline_binary)
VkResult vk_create_graphics_pipeline(const VkGraphicsPipelineCreateInfo *ci, VkPipeline *out);
// A fullscreen / overlay graphics pipeline (the nv12, present, post, depth-upsample, clear, HUD, HUD layer and HDR
// encode passes): shaders vs / fs, no vertex input, triangle list, fill, no culling; colour attachments cba[0..ncolor);
// rasterization samples (0: one); ds (NULL: no depth / stencil test); dynamic states dyn[0..ndyn) (NULL: viewport +
// scissor) plus VERTEX_INPUT_EXT when vids (with dynamic vertex input on, a pipeline with a fixed layout draws nothing
// on one AMD driver); ri: the attachment formats (NULL: one colour attachment of format fmt). dev / pcache as given:
// the HUD layers (hud_layers_vk.c) also run on a device of their own (tests).
typedef struct {
    VkDevice dev;
    VkPipelineCache pcache;
    bool vids;
    VkShaderModule vs, fs;
    VkPipelineLayout layout;
    const VkPipelineRenderingCreateInfo *ri;
    VkFormat fmt;
    VkSampleCountFlagBits samples;
    const VkPipelineDepthStencilStateCreateInfo *ds;
    uint32_t ncolor;
    const VkPipelineColorBlendAttachmentState *cba;
    const VkDynamicState *dyn;
    uint32_t ndyn;
} VkFsPipe;
VkResult vk_fs_pipeline(const VkFsPipe *p, VkPipeline *out);
// A layout change of a colour image (level 0, layer 0): ALL_COMMANDS on both sides, memory writes before it made
// visible to reads and writes after it (the window image: device.c; the HUD atlases and HUD layer images)
static inline VkImageMemoryBarrier2 vk_color_layout_barrier(VkImage img, VkImageLayout from, VkImageLayout to) {
    return VKI(ImageMemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
               .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
               .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
}
VkResult vk_create_compute_pipeline(const VkComputePipelineCreateInfo *ci, VkPipeline *out);
bool vk_pipeline_binary_on(void);  // (exec_pipe.c gpl_build: off with stored binaries)
const char *vk_device_policy_fact(const char *key, const char *user, const char *user_name, const char *fact,
                                  const char *fact_name, const char **from);   // (device.c) user > policy > fact > default
const char *vk_device_policy(const char *key, const char **from);   // (device.c) a device-policy row's value here
bool vk_format_alpha_one(uint32_t nvn_format);
// View of t (optionally through an NVN texture view) for rendering or sampling.
VkImageView vk_view(NvnTexture *t, const NvnTextureView *v, bool has_view, bool render, int want_textype);
VkImageView vk_view_aspect(NvnTexture *t, const NvnTextureView *v, bool has_view, bool render, int want_textype, bool stencil);
void vk_view_range(const TexBackend *b, const NvnTextureView *v, uint32_t *lv0, uint32_t *nlv, uint32_t *ly0, uint32_t *nly);
uint32_t vk_texel_bytes(VkFormat f);  // (statistics)
VkImageView vk_image_view(TexBackend *b, VkImageViewType type, VkFormat fmt, uint32_t lv0, uint32_t nlv, uint32_t ly0,
                          uint32_t nly, VkComponentMapping sw, VkImageAspectFlags aspect);
VkImageView vk_dummy_view(int textype);
VkImageView vk_dummy_depth_view(int textype);  // shadow (depth compare) slots: 1x1 depth, cleared to 1.0
bool vk_format_depth_compare(VkFormat f);  // SAMPLED_IMAGE_DEPTH_COMPARISON
bool vk_tex_depth_compare(NvnTexture *t);  // t's image can be sampled with a depth compare
VkImageView vk_depth_twin_view(TexBackend *b, int textype);  // a shadow slot reads colour image b: its depth twin (or none)
void vk_depth_twin_pass_end(VkCommandBuffer cb, TexBackend *b);  // a pass drew into b: its depth twin follows
VkFormat vk_view_format(TexBackend *b, VkFormat want);  // want, or the image's own format where want isn't allowed
void vk_convert_nv12(TexBackend *b, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off,
                     uint32_t colour);  // exec_present.c (colour: the movie's colour word, renderer_upload_nv12_cs)
// exec.c: decoded video as imported DMA-BUF planes (textures.c renderer_upload_dmabuf); false: nothing recorded
bool vk_convert_dmabuf(TexBackend *b, const VkImage img[2], const VkImageView view[2], uint32_t w, uint32_t h, uint32_t src_qf);
bool vk_upload_rgba_scaled(TexBackend *b, const void *rgba, uint32_t w, uint32_t h, uint32_t stride);  // exec.c
VkImageView vk_dummy_color_view(uint32_t w, uint32_t h, uint32_t samples);
VkSampler vk_sampler(NvnSamplerDesc *d);
VkSampler vk_sampler_shadow(const NvnSamplerDesc *d);  // (a compare tap through a compare-off sampler)
VkSampler vk_sampler_stencil(const NvnSamplerDesc *d);  // (a stencil slot: nearest, compare off; d NULL: defaults)
VkSampler vk_default_sampler(bool linear);
void vk_image_init_layout(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect);
// Destruction once every submission that may use the object has completed.
void vk_defer_image(VkImage img, VmaAllocation mem);
void vk_defer_view(VkImageView v);
void vk_defer_buffer(VkBuffer b, VkDeviceMemory m);  // raw memory (an import); destroyed once the pending submission is done
void vk_views_forget(TexBackend *b);  // drop (deferred) the cached views of an image being replaced
void vk_image_drop(TexBackend *b);  // vk_views_forget + vk_defer_image of its image, then image / mem NULL
uint64_t vk_frame_counter(void);

// ---- shaders / pipelines (shaders.c)
VkShaderModule vk_compile_glsl(const char *src, int stage, const char *name);  // NULL on failure (logged)
VkShaderModule vk_builtin_shader(const char *name);  // internal shaders (clear, copy, present)

// ---- device / window (device.c)
void vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h);
