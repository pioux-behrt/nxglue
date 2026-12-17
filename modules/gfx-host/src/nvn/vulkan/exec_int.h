// gfx-host Vulkan executor: the state and helpers the exec_*.c files share (exec.c split, research/
// optimization-study-20261125.md row S1). Types, macros and inline helpers moved here from exec.c; the
// extern declarations name the executor's file-scope state and functions used by more than one exec_*.c file.
#pragma once

#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#ifdef __linux__
#include <errno.h>
#include <sys/mman.h>
#if defined(__linux__)
#include <sys/resource.h>
#endif
#include <unistd.h>
#endif

#include "pass_rules.h"
#include "../hud_sys.h"
#include "shaders.h"
#include "vk.h"
#include "record.h"
#include "../ring_stats.h"
#include "vtx_kind.h"
#include "../frame_audit.h"
#include "spirv_varyings.h"
#include "../be.h"
#include "../screen_filter.h"
#include "../shader_prep.h"
#include "../regions.h"
#include "memtrace.h"
#include "keytab.h"
#include "chg.h"
#include "drvconst.h"
#include "joblane.h"
#include "../guest_mem_log.h"
#include "../drawhist.h"  // (NXGLUE_DEBUG_TRACE=drawhist: draw_ hands each draw to the draw history)
#include "../hud_text.h"

extern uint64_t stat_draws, stat_skipped, stat_passes, stat_dispatches, stat_wait_ns, stat_flushes, stat_feedback_copies;
extern uint64_t stat_upload_bytes;
extern uint64_t prof_cb_reused, prof_cb_copied;
extern uint64_t prof_cbpad_n[2], prof_cbpad_bytes[2];
extern uint64_t prof_prog_memo, prof_pipe_memo, prof_key_draws;
extern uint64_t prof_sets_reused, prof_sets_new;
extern int prof;
extern uint32_t prof_end_line[4096];
extern _Atomic int stat_compiles;
extern _Atomic uint64_t stat_compiles_total;
static void stat_compile_note(void);
extern _Atomic uint64_t stat_pipes[2], stat_pipe_hits[2], stat_pipe_hits_fb;
static void stat_pipe_note(bool fb_hit, uint64_t create_ns);
extern bool g_debug_frame;
extern int tc_on, tc_begin_line;
extern bool in_pass;
extern uint16_t pass_wiped, pass_drawn, fb_inplace;
extern int lazy_pass;
extern bool pass_pending;
extern VkCommandBuffer pend_cb;
extern VkRenderingInfo pend_ri;
extern VkRenderingAttachmentInfo pend_ca[8], pend_da, pend_sa;
extern int stencil_ops;
extern bool pass_sten_dc;
extern uint64_t stat_sops_dc, stat_sops_reopen;
extern uint64_t stat_sops_restored;
extern TexBackend *sten1[32];
extern int sten1_n;
extern int sten_reload;
bool sops_on(void);
static void sten_keep(TexBackend *b);
bool sten_set1(TexBackend *b, uint8_t v);
extern uint64_t stat_lazy_elided, stat_lazy_folded;
extern NvnTexture *open_tex[9];
extern int ctd_n;
extern uint64_t stat_ctd_held, stat_ctd_folded, stat_ctd_done;
extern NvnTexture *hd_tex[16];
extern int hd_n;
extern uint64_t stat_hd_marked, stat_hd_used;
static void hd_forget(NvnTexture *t);
static void hd_open_written(void);
static bool hd_take(NvnTexture *t);
extern int passes_in_sub;
extern uint64_t stat_snap_bytes, stat_snap_copies;
extern bool gmem_mprotect_broken;
// The page the "is there write tracking?" probes query (a query may protect it): the top of the heap range, which
// the game's heap never reaches - not HEAP_BASE, where the game's heap allocator keeps its header and lock.
#define TRACK_PROBE_PAGE (HEAP_BASE + HEAP_MAX - 4096)
bool overlap_on(void);
enum { OVS_MERGE = 1, OVS_DEFER_WB = 2, OVS_NO_SNAP = 4, OVS_NO_INPLACE = 8, OVS_MARKS = 16, OVS_ALL = 15 };
extern int ipg_mode;
unsigned ovs_flags(void);
extern int ovv_n;
uint64_t vk_completed_seq(void);
extern __thread const char *wait_why;
void vk_wait_seq(uint64_t seq);
VkResult gfxhost__vk_submit2(const VkSubmitInfo2 *si, VkFence fence);
uint64_t vk_pending_seq(void);
VkCommandBuffer vk_cmd(void);
VkCommandBuffer vk_upload_cmd(void);
void vk_full_barrier(VkCommandBuffer cb);
extern uint64_t dec_window_bytes, dec_early_flushes;
bool ring_trim_on(void);
extern bool sub_host_writes;
extern bool g_gpuprof_frame;
extern int dl_on;
void dl_note(const char *fmt, ...);
void vk_devlost_dump(void);
void gp_mark(VkCommandBuffer cb, const char *fmt, ...);
void renderer_submit(void);
extern _Atomic uint64_t told_seq;
void orw_note(uint64_t lo, uint64_t hi);
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout layout);
#define CHUNK_SIZE (64ull << 20)
// Decoded staging (vk_ring_note_decoded): the bytes of decoded block texels allocated in the submission being
// recorded. All of a submission's spans stay live until it completes, so a load burst of decoded textures in one
// submission grew the ring by its whole decoded size. Past DEC_FLUSH_BYTES the next render pass start submits early
// (begin_pass, where the pass chunking submits too); the chunks then come free while the next ones decode.
#define DEC_FLUSH_BYTES CHUNK_SIZE
VkSpan vk_transient(uint64_t size, uint64_t align);
VkSpan vk_transient_copy(const void *data, uint64_t size, uint64_t align);
// Per-draw constants that usually repeat the previous draw's (scale table, tint, driver constants): reuse that copy
// while it's identical, within one submission. slot: one per kind of data.
enum { DEDUPE_RSCALE_V, DEDUPE_RSCALE_F, DEDUPE_DRV_V, DEDUPE_DRV_F, DEDUPE_DRV_C, DEDUPE_AREF, DEDUPE_PSIZE, DEDUPE_HB_V, DEDUPE_HB_F, DEDUPE_HB_C, DEDUPE_SLOTS };
VkSpan copy_dedupe(int slot, const void *data, uint64_t size, uint64_t align);
extern uint64_t dmap_ubo_seq;
extern uint64_t gcopy_gen;
extern uint64_t prof_scan_calls, prof_scan_bytes, prof_scan_skipped;
VkSpan guest_copy_pad(uint64_t addr, uint64_t size, uint64_t total, bool scan, int cls);
VkSpan guest_copy_ex(uint64_t addr, uint64_t size, bool scan);
static VkSpan guest_copy(uint64_t addr, uint64_t size);
extern pthread_mutex_t translate_lock;
void run_translate(void (*fn)(void *), void *arg);
void run_job_lane(void (*fn)(void *), void *arg, const void *obj, int lane);
static void run_job(void (*fn)(void *), void *arg);
typedef struct {
    NvnTexture *color[8];
    NvnTextureView cview[8];
    uint8_t has_cview[8];
    int ncolor;
    NvnTexture *depth;
    NvnTextureView dview;
    uint8_t has_dview;
} RtState;
typedef struct { uint64_t addr, size; } Range;
extern struct {
    RtState rt;
    bool rt_dirty;
    NvnProgram *program;
    uint8_t blend[8][8];
    uint32_t channel_mask;
    uint8_t color_state[4], ds[8], ms[0x18], poly[4];
    float poly_offset[3];
    uint32_t attrib[16];
    int nattrib;
    uint32_t stream[16][2];
    int nstream;
    Range vbuf[16], ubuf[6][18], sbuf[6][16];
    uint64_t tex[6][32], img[6][8];
    NvnDescPool *tpool, *spool;
    float viewport[16][4];
    int32_t scissor[16][4];
    float depth_range[16][2];
    float blend_color[4];
    uint32_t stencil_ref[2], stencil_mask[2], stencil_vmask[2];
    bool prim_restart;
    bool depth_clamp;  // nvnCommandBufferSetDepthClamp: no near/far clipping, depth clamped to the range (shadow casters behind the light)
    uint32_t restart_index;
    uint64_t copy_row_stride, copy_image_stride;
    float alpha_ref;  // nvnCommandBufferSetAlphaRef (the alpha test's reference: alpha_test_func)
    float point_size;  // nvnCommandBufferSetPointSize (0: never set, NVN's default 1; point_size_now)
    uint64_t sep_tex[6][128], sep_smp[6][32];  // separate texture / sampler slots (CMD_BIND_SEPARATE_*): c[2] from SEP_TEX_BASE / SEP_SMP_BASE
} st;
// Builds in flight (programs, graphics / compute pipelines): one still running after 10 s is logged once, with its
// shaders' code addresses. "[shader] slow build" only comes when a build finishes, so one that never does (its draws
// or dispatches skipped for good, compile 0 in the stats) left no trace.
#define BUILDS_MAX 64
extern pthread_mutex_t builds_lock;
extern struct { const char *what; uint64_t c0, c1, t0; bool logged; } builds[BUILDS_MAX];
int build_begin(const char *what, uint64_t c0, uint64_t c1);
static void build_end(int s);
void st_defaults(void);
void renderer_texture_scale(NvnTexture *t, float *sx, float *sy);
void renderer_get_scale(float *sx, float *sy);
void renderer_texture_fraction(NvnTexture *t, float *fx, float *fy);
void vk_tex_user_extent(const NvnTexture *t, const TexBackend *b, uint32_t lv, uint32_t *ew, uint32_t *eh);  // (textures.c)
void vk_tex_note_write(const NvnTexture *t, TexBackend *b);  // (textures.c: size alias, the last-written user size)
bool renderer_texture_first_write(NvnTexture *t);
bool renderer_texture_level_fresh(NvnTexture *t);
bool renderer_texture_frame_fresh(NvnTexture *t);
extern float pass_sx, pass_sy;
extern float vp_sx, vp_sy, vp_ox, vp_oy;
extern float tex_sc[2][64][2];
extern float tex_fr[2][64][2];
extern uint32_t tex_wh[2][64][2];
extern VkFormat pass_color[8], pass_depth, pass_stencil;
extern uint32_t pass_ncolor, pass_samples, pass_w, pass_h;
// generated motion vectors (exec_mv.c; NXGLUE_DEBUG_FEATURE=temporal_mv, off by default)
extern int g_mv_on, pass_mv;
int mv_read_settings(void);
bool mv_frame_inputs(const TexBackend **depth, VkImage *mv, VkImageView *mvv, uint32_t *w, uint32_t *h, float *jx, float *jy);
static inline int mv_on(void) { return __builtin_expect(g_mv_on < 0, 0) ? mv_read_settings() : g_mv_on; }
void mv_tally(void);
int mv_pass_index(void);
int mv_attach(int idx, VkRenderingAttachmentInfo *ca, VkFormat *fmt, uint32_t *ncolor);
void mv_draw_blocks(const ShaderInfo *vi, int dh, const float *viewport, VkDescriptorBufferInfo (*cur)(const ShaderInfo *, int));
bool mv_prev_info(int k, VkDescriptorBufferInfo *out);
bool mv_nht_info(VkDescriptorBufferInfo *out);
void mv_draw_done(void);
void mv_fs_off(void);
void mv_pass_end(TexBackend *color0);
void mv_note_depth_clear(const TexBackend *b, float d);   // (diagnostic: the scene depth's clear value, CONTRACTS §1.38 depth flags)
void mv_frame_end(uint64_t frame);
// ray tracing (exec_rt.c; NXGLUE_RT, gfxhost_rt.h; off by default: g_rt_on 0, one int test per draw)
extern int g_rt_on;
extern int32_t g_rt_rd[4];   // the capture variant's slot block for the draw being made (RTD_BINDING)
bool rt_draw_wanted(const CmdRec *r, bool indexed);
void rt_draw_capture(const CmdRec *r, bool indexed);
void rt_draw_viewport(void);
void rt_draw_commit(void);
VkDescriptorBufferInfo rt_cap_info(void);
TexBackend *rt_view_image(void);
// (exec_ao.c, the "ao" action with the AO profile key rt=on) ray-traced AO in place of XeGTAO's main pass: builds this frame's
// structures from the draws captured so far (later draws are not captured this frame), then traces into out (RGBA16F
// storage, w x h, half the scene size) reading zh (the half-size view depth); prm: fov_y (rad), radius, rays, power.
// False: not live / nothing captured (the caller runs XeGTAO's pass instead).
bool rt_ao_trace(VkImageView zh, VkImageView out, uint32_t w, uint32_t h, const float prm[4]);
// the scene / UI split's detection (exec_split.c; NXGLUE_DEBUG_LOG=split_log, off by default; logging only)
extern int g_split_on;
extern int g_split_rec;   // (exec_split.c) this frame is recorded (GFXHOST_UI_TARGETS=auto alone samples frames once its chain joined)
int split_read_settings(void);
static inline int split_on(void) { return __builtin_expect(g_split_on < 0, 0) ? split_read_settings() : g_split_rec; }
void split_copy(NvnTexture *src, NvnTexture *dst);
// The aspect crop / zoom (research/aspect-narrow-design-20261202.md §4.2, exec_split.c): the layout the present
// published for the next frame (on: crop / zoom live and the split stable), each presented texture's latch of it, and
// the split's scene class of a sampled texture (the last answer's)
typedef struct { int on; float k, cx, cy, uv[4], vis[4]; } AspectLive;
extern AspectLive g_asp_live;
extern uint32_t g_asp_gen, g_asp_frame_gen;
extern uint64_t g_split_prev_tag;
const TexBackend *aspect_latch(NvnTexture *t);   // (NULL: no UI squeeze into this texture this frame)
static inline bool split_scene_class(const NvnTexture *t) {
    const TexBackend *b = t ? (const TexBackend *)t->backend : NULL;
    return b && g_split_prev_tag && b->split_scene_tag == g_split_prev_tag;
}
// the last answer's final chain held it (the aspect crop: the UI drawn into a UI base that reaches the presented image by a
// composite draw, not a copy, is squeezed as the presented image's is)
static inline bool split_chain_member(const NvnTexture *t) {
    const TexBackend *b = t ? (const TexBackend *)t->backend : NULL;
    return b && g_split_prev_tag && b->split_chain_tag == g_split_prev_tag;
}
int renderer_texture_split_why(const NvnTexture *t);   // (textures.c) split_rule.h SPLIT_WHY_*
VkDescriptorBufferInfo mv_cur_cbuf(const ShaderInfo *vi, int k);   // (exec_bind.c: cbuf_info of the vertex stage)
// A draw's vertex layout. Without dynamic vertex input it is copied into the PipeKey (each layout its own pipeline);
// with it (g_vk.vids) the key leaves it out and draw_ sets it (vkCmdSetVertexInputEXT) when it changes.
typedef struct {
    uint32_t attr_mask, used_streams;
    uint32_t attr_fmt[32], attr_off[32], attr_bind[32];
    uint32_t stride[17], divisor[17];  // divisor 0: per vertex; else per instance
    uint32_t zero_bind;                // the binding unbound attributes read (0, 0, 0, 1) from; 32: none
} VtxLayout;
// Redundant-state filter: what exec_draw() last set in the current command buffer, so unchanged pipeline binds, dynamic
// state and vertex / index buffer binds are not recorded again (a draw used to issue ~20 vkCmd* calls; most repeat the
// previous draw's). Forgotten (ss_forget) whenever something else may have recorded state: a new command buffer, a new
// render pass (present, ImGui, post-processing and copies all run between game passes) and the clear pipeline.
// Descriptor sets are always bound (sharing identical sets within a submission was tried: a third matched, but
// comparing them cost more than allocating and writing them on NVIDIA; with dynamic uniform buffers most sets repeat
// their program's previous one, which stage_set keeps: "set reuse").
// NXGLUE_DEBUG_FEATURE=state_filter=0: every draw sets everything, as before.
enum { SS_PIPE = 1 << 0, SS_DT = 1 << 1, SS_DW = 1 << 2, SS_DOP = 1 << 3, SS_STEN = 1 << 4, SS_SFACE0 = 1 << 5, SS_SFACE1 = 1 << 6,
       SS_BC = 1 << 7, SS_CULL = 1 << 8, SS_FF = 1 << 9, SS_TOPO = 1 << 10, SS_PRE = 1 << 11, SS_DBE = 1 << 12, SS_DB = 1 << 13,
       SS_VP = 1 << 14, SS_SC = 1 << 15, SS_IB = 1 << 16, SS_VI = 1 << 17 };
extern struct {
    uint32_t known;  // SS_* bits: the value below is what the command buffer has
    uint32_t vb_known;  // per vertex binding
    const void *pipe;   // the Pipe bound (a building one has no handle yet: WAIT_PIPES)
    VkBool32 dt, dw, sten, pre, dbe;
    VkCompareOp dop;
    uint32_t sface[2][7];  // fail, pass, depth fail, compare, compare mask, write mask, reference
    float bc[4], db[3];
    VkCullModeFlags cull;
    VkFrontFace ff;
    VkPrimitiveTopology topo;
    VkViewport vp;
    VkRect2D sc;
    VkBuffer ib; VkDeviceSize io; VkIndexType it;
    VkBuffer vb[17]; VkDeviceSize vo[17];
    VtxLayout vi;  // (dynamic vertex input)
} ss;
extern int ss_on;
static void ss_forget(void);
static bool ss_enabled(void);
static inline bool ss_need(uint32_t bit, bool same);
extern int vb_order, vbm_on;
static bool vb_new_order(void);
static bool vb_vi_on_pipe(void);
// per command buffer, as RADV 25.2 keeps it: the addresses' low bits survive a begin, the rest doesn't
typedef struct { VkCommandBuffer cb; uint32_t has_addr, bound, inv, known; uint8_t lo[17]; } VbmCb;
static bool vbm_enabled(void);
VbmCb *vbm_of(VkCommandBuffer cb);
static void vbm_begin(VkCommandBuffer cb);
void vbm_set_vi(VkCommandBuffer cb, const VtxLayout *l);
void vbm_bind(VkCommandBuffer cb, const VtxLayout *l, uint32_t first, uint32_t n, const VkDeviceSize *offs);
void vbm_draw(VkCommandBuffer cb, const VtxLayout *l, const VkDeviceSize *offs);
void vk_end_pass_at(int line);
static uint32_t level_extent(uint32_t v, uint32_t lv);
static int content_extent(int e, bool scalable, float sc, float al);
static void pass_open(VkCommandBuffer cb);
void stencil_use(void);
void sten_restore(TexBackend *b);
static void sten_restore_all(void);
void begin_pass(void);
// The executor's pass ends name their line (NXGLUE_DEBUG_LOG=prof: pass ends by line); vk_end_pass (vk.h) is line 0
void vk_end_pass_at(int line);
#define vk_end_pass() vk_end_pass_at(__LINE__)
void pass_size(int *w, int *h);
VkRect2D scissor_rect(void);
static void apply_scissor(void);
void set_viewport(float x, float y, float w, float h, float zn, float zf);
static const VkDynamicState DYN[] = {
    VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
    VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
    VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
    VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE};
#define NDYN (sizeof DYN / sizeof DYN[0])
extern KeyTab prog_kt;
extern KeyTab pipe_kt;
extern KeyTab cs_kt;
extern KeyTab prog_alias_kt;
extern KeyTab cs_alias_kt;
uint64_t alias_key(uint64_t k, uint64_t a, uint64_t b);
void kt_note(KeyTab *t, int rc);
static void fullscreen_vertex_dyn(VkDynamicState *dyn, uint32_t *n, uint32_t cap);
void fullscreen_vertex_bind(VkCommandBuffer cb);
// (exec_present.c) the temporal upscaler's images and the post passes' layout, also used by upscaler_sgsr2.c
TexBackend *vk_up_image(TexBackend *d, VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags usage);
void vk_post_layout(VkPipelineLayout *pl, VkDescriptorSetLayout *sl);
void clear(int index, int kind, const void *color, uint32_t mask, bool depth, float dval, bool stencil, uint32_t sval, uint32_t smask);
#define MAX_BIND 96
typedef struct {
    ShaderInfo *vi, *fi;
    uint64_t code[2], cmax[2];  // translation inputs (copied: translated on the translator thread)
    uint32_t csize[2];          // (their compiler constants' size, at code + cmax: maxwell_const_data)
    ShaderKey vkey, fkey;
    VkShaderModule vs, fs;
    VkShaderModule fs_late;  // (lazy chunks) fs without early fragment tests, for alpha to coverage pipelines; or NULL
    VkBindingInfo binds[MAX_BIND];
    int nbinds;
    VkDescriptorSetLayout set_layout[4];  // [2] (compute: [1]): the heap chunk set (gmem_chunk_layout); [POOL_SET]: pool.c's
    uint32_t pool_need;                   // the pool set's bindings its shaders declare (ShaderInfo.pool_mask); 0: no pool set
    VkPipelineLayout layout;
    bool vs_uses_vid;
    // (vkey.xfb) the vertex stage's transform feedback layout, copied from the program (translated from it); and
    // xfb_discard: a program with no fragment stage, drawn only for its capture (rasterizer discard; its fragment stage is the null fragment shader)
    MaxwellXfb xfb;
    bool xfb_discard;
    _Atomic int state;  // 0 building, 1 ready, 2 failed
    _Atomic uint8_t urged;      // (pool_urge: 1 moved to the critical lane, 2 to its head)
    uint64_t prep_vh, prep_fh;  // (prepared programs: their code hashes, for NXGLUE_DEBUG_TEST=prep_check)
    uint64_t fs_rt_hash;        // (NXGLUE_DEBUG_LOG=shader_stats: the fragment hash the GPU profile shows)
    ShaderFp fp[2];             // (stale-program detector, shader_prep.h; compute: [0]; touched by the replay only)
    struct PipeMemo *pmemo;     // (render thread) draw_'s pipeline key memo for this program
    uint64_t fswin_code, fswin_hash;  // (render thread) draw_'s fragment window hash (fs_window_hash) and the code address it is of
    bool reuse;                 // set reuse (stage_set): some uniform buffers are dynamic, sets are kept while their contents repeat
    struct SetCache *scache[2]; // (render thread) stage_set's last set per set index
} Prog;
char split_draw(const Prog *pr);   // (exec_split.c, NXGLUE_DEBUG_LOG=split_log / ASPECT_CROP: the draw's class, 0 not recorded)
extern int set_reuse;
extern uint32_t ds_gen;
static bool set_reuse_on(void);
static bool is_ubo(VkDescriptorType t);
VkPipelineLayout make_layout(Prog *p, int nsets, VkShaderStageFlags s0, VkShaderStageFlags s1);
void save_glsl(const char *src, uint64_t addr, const char *suffix);
void slow_note_cache_hit(void);
ShaderInfo *slow_translate(const uint8_t *code, size_t max_size, int stage, const ShaderKey *key);
#define maxwell_translate slow_translate  // (the translations below: counted and timed for the slow-frame log)
// (r24: chained only where the device has it: 1.3, or VK_EXT_pipeline_creation_feedback on the 1.2 path)
#define SLOW_FEEDBACK(info) VkPipelineCreationFeedback fb_ = {0}; VkPipelineCreationFeedbackCreateInfo fbi_ = \
    {.sType = VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, .pNext = (info).pNext, .pPipelineCreationFeedback = &fb_}; \
    if (g_vk.creation_feedback) (info).pNext = &fbi_
#define SLOW_FEEDBACK_HIT(ns) do { bool fbh_ = (fb_.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) != 0; \
    if (fbh_ || (ns) < 5000000) slow_note_cache_hit(); \
    stat_pipe_note(fbh_, (ns)); } while (0)
void slow_build(uint64_t t0, const char *what, uint64_t code0, uint64_t code1);
void compile_program(void *arg);
void tierc_hint(const char *err);
bool translate_program_now(Prog *p);
extern pthread_mutex_t prep_lock;
typedef struct { uint64_t key; void *obj; } PrepEnt;
extern PrepEnt *prep_progs, *prep_pipes, *prep_cs;
extern size_t prep_progs_cap, prep_pipes_cap, prep_cs_cap, prep_progs_n, prep_pipes_n, prep_cs_n;
extern _Atomic int prep_pending;
void *prep_get(PrepEnt *t, size_t cap, uint64_t key);
void prep_put(PrepEnt **t, size_t *cap, size_t *n, uint64_t key, void *obj);
#define PREP_GET(tab, key) ({ pthread_mutex_lock(&prep_lock); void *o_ = prep_get(tab, tab##_cap, key); pthread_mutex_unlock(&prep_lock); o_; })
#define PREP_PUT(tab, key, obj) do { pthread_mutex_lock(&prep_lock); prep_put(&tab, &tab##_cap, &tab##_n, key, obj); pthread_mutex_unlock(&prep_lock); } while (0)
uint64_t prog_content_key(uint64_t vh, uint64_t fh, const ShaderKey *vkey, const ShaderKey *fkey);
extern int key_memo;
extern uint32_t key_gen;
static bool key_memo_on(void);
Prog *get_program(NvnProgram *np, ShaderKey *vkey, ShaderKey *fkey);
static int attr_kind(uint32_t fmt);
VkStencilOp stencil_op(uint8_t o);
int rt_kind(uint32_t f);
static int rt_kind_key(uint32_t f);
typedef struct {
    Prog *prog;
    VkFormat color[8], depth, stencil;
    uint32_t ncolor, samples;
    uint32_t attr_fmt[32], attr_off[32], attr_bind[32];
    uint32_t attr_mask;
    uint32_t stride[17], divisor[17], used_streams;
    uint8_t blend[8][8];
    uint8_t blend_on, a2c, topo_class, poly_fill;
    uint32_t write_mask[8];
    uint8_t mv_mode, mv_idx;  // (exec_mv.c) the motion-vector attachment mv_idx: 1 opaque (R, G, A), 2 blended (B, max), 3 none
} PipeKey;
typedef struct { PipeKey k; uint64_t hash; VkPipeline pipe; _Atomic int state; _Atomic uint8_t urged; } Pipe;  // (urged: pool_urge)  // state: 0 building, 1 ready, 2 failed
VkPipeline pipe_resolve(void *obj, bool wait);
// (key memo, see get_program) everything pipe_key_fill reads besides the program: the pass's formats and the PipeIn.
// One per program (draws often alternate between a few programs): the last pipeline that program drew with.
struct PipeMemo {
    uint32_t gen, ncolor, samples, channel_mask;
    int nattrib, nstream;
    VkFormat color[8], depth, stencil;
    uint32_t attrib[16], stream[16][2], rt_fmt[8];
    uint8_t blend[8][8], blend_on, a2c, cls, poly_fill, mv_mode;
    Pipe *pp;
    VtxLayout vl;  // the layout pipe_key_fill made from these inputs (dynamic vertex input leaves it out of pp's key)
};
static uint64_t hash_words(uint64_t h, const void *p, size_t n);
static uint64_t hmix(uint64_t h, const void *p, size_t n);
// What a pipeline is built from, besides its program and the pass's attachment formats: the draw's state (draw_) or a
// variant record (renderer_prepare)
typedef struct {
    const uint32_t *attrib; int nattrib;
    const uint32_t (*stream)[2]; int nstream;
    const uint32_t *rt_fmt;         // color target texture formats (0: none)
    uint32_t channel_mask;
    uint8_t blend_on;               // color state blend enables
    const uint8_t (*blend)[8];
    uint8_t a2c, topo_class, poly_fill;  // (poly_fill: bit 0 filled, bit 1 depth clamp)
    uint8_t mv_mode, mv_idx;        // (exec_mv.c) PipeKey.mv_mode / mv_idx; 0: no motion-vector attachment
} PipeIn;
void pipe_key_fill(PipeKey *k, Prog *pr, const PipeIn *in, const VkFormat color[8], uint32_t ncolor, VkFormat depth, VkFormat stencil, uint32_t samples, VtxLayout *vl);
// A pipeline's create info from its key (the structures point into each other and into the key: filled in place)
typedef struct {
    VkPipelineShaderStageCreateInfo stages[2];
    VkVertexInputAttributeDescription va[32];
    VkVertexInputBindingDescription vb[17];
    VkVertexInputBindingDivisorDescriptionEXT vd[17];
    VkPipelineVertexInputDivisorStateCreateInfoEXT dvi;
    VkPipelineVertexInputStateCreateInfo vi;
    VkPipelineInputAssemblyStateCreateInfo ia;
    VkPipelineViewportStateCreateInfo vs;
    VkPipelineRasterizationStateCreateInfo rs;
    VkPipelineMultisampleStateCreateInfo ms;
    VkPipelineDepthStencilStateCreateInfo ds;
    VkPipelineColorBlendAttachmentState cba[8];
    VkPipelineColorBlendStateCreateInfo cb;
    VkDynamicState dyn[NDYN + 2];  // (+ the vertex layout with dynamic vertex input: draw_ sets it; + its strides, see pipe_ci_fill)
    VkPipelineDynamicStateCreateInfo dy;
    VkPipelineRenderingCreateInfo ri;
    VkGraphicsPipelineCreateInfo pi;
} PipeCI;
void pipe_ci_fill(PipeCI *c, const PipeKey *k);
void build_pipeline(void *arg);
void set_vertex_input(VkCommandBuffer cb, const VtxLayout *l);
typedef struct { NvnTexture *tex; uint32_t lv0, nlv, ly0; VkImageView view; } Feedback;
extern Feedback feedback[4];
extern int nfeedback;
extern uint64_t g_cur_fs_hash;
int feedback_levels(void);
extern uint64_t bindless_reads, bindless_invalid;
uint64_t shader_texture_handle(int stage, const ShaderTexture *st_);
static void bindless_bad(int stage, const ShaderTexture *st_, uint64_t h, const char *why);
extern struct {
    uint64_t passes, empty, empty_clearop, same_prev, same_prev_direct, aba, loads, loads_cleared, loads_empty, stores,
        store_read, store_wasted, dc, dds, disc_start, disc_end, disc_mid, disc_then_draw, disc_read, disc_over, disc_dispatch,
        dispatches, clears_full, clears_part, partial_loads, dup_att, fb_color, fb_depth_w, fb_depth_r, s_pass, s_used, s_never,
        samp, samp_wsub;
} tc;
static bool tc_enabled(void);
void tc_begin(const VkRenderingAttachmentInfo *ca, uint32_t ncolor, bool placed, const VkRenderingAttachmentInfo *da, const VkRenderingAttachmentInfo *sa, uint32_t w, uint32_t h);
void tc_clear(int index, bool depth, bool stencil, bool full);
void tc_end(int line);
extern uint32_t vk_view_gen;
extern int naliases;
NvnTexture *alias_read(NvnTexture *t);
extern int cbuf_lean_v;
static bool cbuf_lean(void);
// the storage copies' ring: two halves of NXGLUE_DEBUG_TUNE=snap_half_mb (a profile value, 1 .. 256, default 8), set once when
// the ring is placed after the game's heap (snap_on, exec_bind.c)
#define SNAP_HALF_DEFAULT (8ull << 20)
extern uint64_t snap_half_bytes;
#define SNAP_HALF snap_half_bytes
#define SNAP_RING (2 * SNAP_HALF)
extern uint64_t snap_base;
extern Range sb_eff[6][16];
extern bool sb_eff_on;
static inline const Range *sbufs(int stage);
extern int heap_cc;
void heap_note_type(uint32_t type);
bool heap_noncoherent(void);
static inline void heap_clean(uint64_t addr, uint64_t size);
uint64_t snap_ring_end(void);
void csw_note(uint64_t code, uint16_t covered, uint16_t written);
extern bool st_cs_stores;
void bind_note(int kind, uint64_t addr, uint64_t size);
void snap_apply(int stage, uint32_t read_mask);
int cbuf_pad_mode(void);
// Constant buffer k of a stage (renderer.m bind_cbufs), copied into transient memory.
// (indirect draws / dispatches: ind_* below) the draw or dispatch being recorded takes its counts from buf + off
typedef struct { bool on; VkBuffer buf; VkDeviceSize off; uint32_t hint; } IndSrc;
extern IndSrc g_ind, g_ind_cs;
extern VkDescriptorBufferInfo g_ind_cs_drv;
extern bool g_ind_cs_drv_set;
extern VkBuffer gmem_buf;
extern VkDeviceMemory gmem_mem;
extern uint64_t gmem_size;
extern bool gmem_dmabuf;
extern bool gmem_placed;
void heap_unmap_placed(void);
extern bool gmem_userptr;
bool heap_is_userptr(void);
const char *heap_tracking_reason(void);
static bool heap_whole_userptr(void);
extern uint64_t gmem_tried;
VkDescriptorBufferInfo gmem_info(void);
#define GC_MAX GMEM_CHUNKS_MAX
extern struct {
    VkBuffer buf;
    VkDeviceMemory mem;
    uint64_t size, addr;  // (addr: the chunk's device address, lazy mode)
} gc[GC_MAX];
extern int gc_n;
extern uint32_t gc_shift;
extern bool gc_lazy;
extern uint32_t *gc_miss;
extern VkDescriptorSetLayout gc_layout;
extern uint32_t gc_gen, gc_set_gen;
extern int gc_scanned;
extern uint64_t gc_remembered_heap;
extern int gc_imported;
extern uint64_t gc_imported_bytes, stat_gc_misses;
extern int gc_shift_decided;
extern pthread_once_t gc_decide_once;
static uint32_t gmem_chunk_shift(void);
void gmem_chunk_decide(void);
uint64_t gmem_heap_size(void);
void snap_ring_import_tail(void);
void gc_scan_pointers(const uint32_t *w, uint64_t bytes);
bool gc_scan_needed(void);
extern pthread_once_t gc_layout_once;
static VkDescriptorSetLayout gmem_chunk_layout(void);
void gmem_chunk_layout_make(void);
void gmem_chunk_bind(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout, uint32_t set_index, uint32_t stages);
void gc_frame(void);
extern uint32_t gmap_tab[(GMAP_MAX + 1) * 4];
VkDescriptorBufferInfo gfast_info(void);
void gfast_prepare(VkCommandBuffer cb);
void gfast_finish(VkCommandBuffer cb);
uint64_t gmir_size(void);
#define GMIR_SIZE gmir_size()
extern VkBuffer gmir_buf;
extern pthread_mutex_t gmir_lock;
bool gmir_on(void);
void gmir_init(void);
void gmir_writeback(void);
uint64_t gmir_place_locked(int stage, uint64_t lo, uint64_t hi, bool store, bool ro, VkCommandBuffer cb, uint64_t pending);
void gmir_table(int stage, bool store, VkCommandBuffer cb, uint32_t *tab);
void gmir_after_dispatch(VkCommandBuffer cb);
bool gmir_direct(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off);
void gmir_reset(void);
#define VC_PAGE 4096ull
typedef struct { uint64_t lo, hi, used_seq; uint32_t gen, epoch; VkBuffer buf; VmaAllocation mem; bool gpu; } VcEnt;
extern VcEnt *vc_tab;  // (vc_cap entries, a power of two: NXGLUE_DEBUG_TUNE=vcache_entries; NULL until the cache turns on)
extern uint32_t vc_cap;
extern int vc_npend;
extern ChgTab chg;
#define vc_page_gen chg.gen   // (per heap page: the generation of its last CPU write seen)
#define vc_page_gpu chg.gpu   // (per heap page: written by the GPU)
extern uint32_t vc_epoch;
extern uint64_t vc_bytes;
extern uint64_t prof_vc_hits, prof_vc_bypass, prof_vc_copied, prof_vc_queries, prof_vc_scan_pages, prof_vc_scan_ns;
void vc_free_dead(bool all);
extern int pt_state;
static bool pt_tables(void);
bool pt_init(const char *who);
void vk_chg_mark(uint64_t addr, uint64_t size);
void chg_stats(void);
int pages_cpu_written(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now);
int pages_seen_written(uint64_t addr, uint64_t size, uint32_t since);
static void vc_mark_gpu(uint64_t lo, uint64_t hi);
void gw_inval_done(uint64_t done);
void gw_inval_finished(void);
void vc_mark_sbufs(int stage);
void vc_flush(void);
void ovv_note(int kind, uint64_t addr, uint64_t size, VkBuffer buf, VkDeviceSize off, uint8_t pol, uint8_t dm);
void ovv_submit(void);
void ovv_record_end(VkCommandBuffer cb);
void ovv_stats(void);
unsigned ipg_init(unsigned f, bool env_mask);
bool ipg_dmap_ok(void);
bool region_direct(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off);
void region_imports_reset(void);
bool guest_direct(int kind, uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off);
typedef struct {
    uint64_t id, lo, hi, plo;    // region; plo: lo rounded down to a page (the mirror's offset 0)
    uint32_t np;
    VkBuffer buf;
    VmaAllocation mem;
    uint8_t *map;                // (mapped: verify reads)
    uint8_t *shadow;             // what the mirror holds (np pages)
    uint64_t *chk;               // per page: the submission it was last brought up to date in (0: never)
    uint64_t *fill;              // per page: the submission whose upload last wrote it
    uint32_t *gen;               // per page: the write tracking generation at its last look (track mode)
    uint64_t last_use;
    bool cls;                    // a window of a shader-code pool bound as data (pool classes below), not a whole region
} Mirror;
extern Mirror *mir;  // (mir_cap entries, allocated once when mirrors or windows first turn on: NXGLUE_DEBUG_TUNE=region_mirror_slots)
extern int mir_cap;
extern int n_mir, mir_last;
extern struct { VkBuffer b; VmaAllocation m; uint64_t seq; } mir_dead[64];
extern int n_mir_dead;
extern uint64_t cls_win, cls_budget, cls_bytes, cls_rej_lo, cls_rej_hi;
void mirror_free(Mirror *m, bool now);
bool mirror_bind(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off);
void mirror_stats(void);
void ovs_stats(void);
static void mirror_reset(void);
void texture_info(int stage, ShaderInfo *si, int i, VkDescriptorImageInfo *out, float sc[2], uint32_t wh[2], float fr[2]);
extern float g_alpha_ref;
extern float g_point_size;
// (set reuse) what a set holds, one entry per descriptor written, in stage_set's order (fixed per program)
typedef struct { uint32_t binding, type; uint64_t a, b, c; } SetEnt;
typedef struct SetCache { uint64_t seq; uint32_t view_gen, ds_gen; int n; VkDescriptorSet set; SetEnt e[MAX_BIND]; } SetCache;
VkDescriptorSet stage_set(Prog *p, VkDescriptorSetLayout layout, uint32_t set, int stage, ShaderInfo *si, const float *rscale_row0, uint32_t gx, uint32_t gy, uint32_t gz, const VkDescriptorImageInfo *pre_ii, uint32_t *dyn, uint32_t *ndyn);
extern uint64_t renderer_exec_frame(void);
void xfb_writeback(void);
void renderer_save_texture_tex(TexBackend *b, const char *path);
// Deferred ClearTexture (NXGLUE_DEBUG_FEATURE=clear_defer, default on). A ClearTexture ran as a pass of its own: on a tiler that
// loads the texture (unless the pass's load op already clears it), clears it and stores it, and the next pass that
// draws into it loads it again. A whole-texture, all-channel clear of a texture that the open pass doesn't draw into
// is held instead and becomes the load op (CLEAR) of the next pass that binds the texture as a colour target with the
// same view and the render area covers it whole: no pass of its own, one store and one load fewer. Before anything
// else can see the texture the held clear is done as before (clear_texture_now): a draw that samples it (or that uses
// storage images, or a bindless texture the executor can't name: all held clears), a copy from or into it, a compute
// dispatch, a pass that binds it otherwise (another view, a render area smaller than it), the present (all held
// clears), and destroying the texture drops its clear. =0: every ClearTexture is its own pass, as before.
#define CTD_MAX 16
extern struct { NvnTexture *t; NvnTextureView view; bool has_view; int32_t rg[6]; float color[4]; int kind; uint32_t mask; } ctd[CTD_MAX];
static int ctd_find(NvnTexture *t);
static void ctd_drop(int i);
static void ctd_fold(int i, VkRenderingAttachmentInfo *a);
void ctd_before_pass(void);

// ---- exec.c split S2 (exec_compute / xfb / draw / indirect / copy / present.c): more shared state and helpers
extern uint64_t prof_exec, prof_draw, prof_sets, prof_vtx, prof_submit, prof_pre, prof_key, prof_dyn, prof_tex, prof_up, prof_gpu;
extern uint64_t cum_exec, cum_wait, cum_draws, cum_submits;
extern uint64_t prof_stencil_views, prof_stencil_draws;
#define PROF_T0() uint64_t prof_t0_ = prof ? gfxhost__now_ns() : 0
#define PROF_ADD(v) do { if (prof) v += gfxhost__now_ns() - prof_t0_; } while (0)
extern uint64_t fb_restarted, fb_restarted_drawn;
static void sten_mark(NvnTexture *t);
extern int ctd_why;
extern int exec_gp_n;
extern char exec_gp_label[512][112];
extern uint32_t exec_gp_draws[512];
void vk_dl_note_upload(void *img, uint32_t w, uint32_t h, uint32_t lv);
void vk_ring_note_decoded(uint64_t bytes);
void vk_readback_sync(uint64_t size);
VkSpan vk_readback(uint64_t size);
void pool_urge(_Atomic uint8_t *once, const void *obj, bool to_head);
uint32_t nvn_window_origin(void);
uint32_t nvn_depth_mode(void);
bool renderer_origin_lower_left(void);
// NXGLUE_DEBUG_LOG=log_skips=1: the skipped draws and dispatches of each stats interval by reason, and the top offenders
// (shader code addresses and content hashes, as in "[shader] slow build" / shader_variants.txt, and how long they
// have been skipped without a break). "building" for tens of seconds is a build that never finishes.
enum { SK_NO_PROGRAM, SK_NO_STAGES, SK_PROG_BUILDING, SK_PROG_FAILED, SK_PIPE_BUILDING, SK_PIPE_FAILED, SK_CS_BUILDING,
       SK_CS_FAILED, SK_TOPOLOGY, SK_DEBUG_SKIP, SK_HIDDEN, SK_NO_POOL, SK_N };
extern int exec_log_skips;
void skip_note(int why, bool compute);
#define SKIP(why) do { stat_skipped++; if (exec_log_skips) skip_note(why, false); } while (0)
#define SKIP_CS(why) do { stat_skipped++; if (exec_log_skips) skip_note(why, true); } while (0)
bool renderer_texture_presented(NvnTexture *t);
void renderer_texture_mark_presented(NvnTexture *t);
extern const char *snap_reason;
void snapshots_invalidate(NvnTexture *t);
void snapshots_invalidate_level(NvnTexture *t, uint32_t lv);
extern int fb_skip_v;
static NvnTexEntry *shader_texture_entry(int stage, ShaderTexture *st_);
static NvnTexture *shader_texture_object(int stage, ShaderTexture *st_);
bool stencil_sample_on(void);
uint32_t stencil_slots(int stage, ShaderInfo *si);
void fs_dispatch(ShaderInfo *si);
bool fs_draw(Prog *pr);
void tc_read(TexBackend *b, const char *why);
static void tc_read_tex(NvnTexture *t, const char *why);
void tc_draw(Prog *pr, bool sten);
static uint32_t attachment_level(int i);
bool exec_ct_on(void);
void exec_ct_draw(Prog *pr, const char *what);
int exec_copy_opt(void);
void alias_before_write(NvnTexture *t, VkImageAspectFlags full, const char *why);
bool alias_make(NvnTexture *src, NvnTexture *dst, TexBackend *s, TexBackend *d);
void alias_draw_check(void);
int fb_wiped_on(void);
void resolve_feedback(Prog *pr);
typedef struct CsFold { struct CsProg *cp; uint32_t g[3]; VkPipeline pipe; _Atomic int state; } CsFold;
#define CS_FOLD_MAX 4
typedef struct CsProg { Prog p; ShaderInfo *si; VkPipeline pipe; uint32_t local[3]; uint64_t code;
                        VkShaderModule fold_mod; CsFold fold[CS_FOLD_MAX]; int nfold; } CsProg;
void build_compute(void *arg);
static uint64_t cs_content_key(uint64_t code_hash, const uint32_t local[3]);
bool translate_compute(CsProg *cp, const uint8_t *code, size_t max, uint64_t addr, uint32_t shared_bytes);
void dispatch_compute(uint32_t gx, uint32_t gy, uint32_t gz);
#define IND_REACH_MIN 0x10000u  // (indirect draws: the least index / vertex reach bound, as Ryujinx's MinIndirectIndexCount)
bool exec_topology(uint32_t mode, VkPrimitiveTopology *t, uint8_t *cls);
extern uint64_t xfb_bound[4][2];
void xfb_log_missing(void);
static void xfb_cmd_bind(const CmdRec *r, const void *x);
void xfb_cmd(uint32_t op, uint64_t ctrl);
uint32_t xfb_draw_begin(VkCommandBuffer cb, const Prog *pr);
void xfb_draw_end(VkCommandBuffer cb, uint32_t n);
void exec_draw(CmdRec *r, bool indexed);
extern uint64_t ps_drops, ps_copies, ps_copy_dropped, ps_ups, ps_upins, ps_aos;   // (ps_aos: exec_ao.c)
void pass_ao(Prog *pr);   // (exec_ao.c: the "ao" action, before the matched draw)
static void ps_count(uint64_t *c);
void ind_stats(void);
uint64_t ind_index_reach(uint64_t iaddr, uint32_t isz, uint32_t hint);
void ind_draw(CmdRec *r, bool indexed, uint64_t ia, uint64_t pa, uint32_t most, uint32_t stride);
void ind_dispatch(uint64_t ia);
void ind_clear(uint64_t addr, uint64_t size, uint32_t value);
typedef struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; } TexRefRec;
void copy_buffer_to_texture(uint64_t src, const TexRefRec *dst);
void copy_texture_to_buffer(const TexRefRec *src, uint64_t dst);
void copy_texture(const TexRefRec *src, const TexRefRec *dst, uint64_t flags);
void pass_skip_copy(Prog *pr);
void pass_skip_up(Prog *pr, bool aa);   // (exec_copy.c; GFXHOST_PASS_RULES action "up", aa false: "up:noaa")
// (exec_copy.c; GFXHOST_PASS_RULES action "upin", split L3) the matched draw's input image: while tex is set (this draw
// only; draw_ clears it at the next draw), exec_bind.c texture_info binds view in place of tex in fragment slots, at
// scale sc (the image's size over tex's guest size), fraction 1
typedef struct { NvnTexture *tex; VkImageView view; float sc[2]; } UpinBind;
extern UpinBind g_upin;
void pass_upin(Prog *pr, bool noaa);
bool renderer_ui_group_on(void);   // (textures.c: GFXHOST_UI_TARGETS set and the game size is not the UI size)
// (textures.c) GFXHOST_UI_TARGETS=auto: the chain the split finds joins the UI group by identity (exec_split.c split_auto)
bool renderer_ui_auto(void);
bool renderer_ui_auto_has(uint64_t addr, uint32_t fmt, uint32_t w, uint32_t h);
bool renderer_ui_auto_add(uint64_t addr, uint32_t fmt, uint32_t w, uint32_t h, uint32_t target, uint32_t samples, uint32_t pw, uint32_t ph);
bool vk_tex_ui_mark(TexBackend *b);   // (made again in the UI group at its next use; false: already there)
bool vk_tex_ui_group(const TexBackend *b);   // (textures.c: in the UI image group, GFXHOST_UI_TARGETS)
bool renderer_texture_frame_shaped(const NvnTexture *t);   // (textures.c)
bool vk_inframe_up(VkCommandBuffer cb, TexBackend *src, uint32_t sw, uint32_t sh, TexBackend *dst, uint32_t dw, uint32_t dh, bool aa);   // (exec_present.c)
VkImageView vk_inframe_upin(VkCommandBuffer cb, TexBackend *src, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, bool noaa);   // (exec_present.c)
extern int mv_inputs_lag;   // (exec_mv.c mv_frame_inputs: 1 at the present, 0 inside the frame)
bool depth_upsample_draw(VkCommandBuffer cb, TexBackend *s, TexBackend *d, uint32_t slv, uint32_t sly, int sx, int sy, int sw, int sh, uint32_t dlv, uint32_t dly, int dx, int dy, int dw, int dh);
bool fs_peek(TexBackend *b, float v[8]);
void ctd_flush_tex(NvnTexture *t);
void sten_before_draw(Prog *pr);
void ctd_before_draw(Prog *pr);

// ---- the small helpers (moved from exec.c unchanged; static, so each file inlines them)
static void stat_compile_note(void) { atomic_fetch_add(&stat_compiles, 1); atomic_fetch_add(&stat_compiles_total, 1); }
static void stat_pipe_note(bool fb_hit, uint64_t create_ns) {
    bool hit = fb_hit || create_ns < 5000000;
    for (int i = 0; i < 2; i++) atomic_fetch_add(&stat_pipes[i], 1), atomic_fetch_add(&stat_pipe_hits[i], hit);
    atomic_fetch_add(&stat_pipe_hits_fb, fb_hit);
}
static void sten_keep(TexBackend *b) {
    if (!b) return;
    if (b->sten_state == 1)
        for (int i = 0; i < sten1_n; i++) if (sten1[i] == b) { sten1[i] = sten1[--sten1_n]; break; }
    b->sten_state = 2;
}
static void hd_forget(NvnTexture *t) {
    for (int i = 0; i < hd_n; i++) if (hd_tex[i] == t || !t) hd_tex[i--] = hd_tex[--hd_n];
}
static void hd_open_written(void) {  // (draw_ / clear(), in their pass) a mark on a target written after it ends
    for (int i = 0; i < 9 && hd_n; i++) if (open_tex[i]) hd_forget(open_tex[i]);
}
static bool hd_take(NvnTexture *t) {  // (begin_pass) t was discarded and nothing read it since: true once
    for (int i = 0; i < hd_n; i++) if (hd_tex[i] == t) { hd_tex[i] = hd_tex[--hd_n]; stat_hd_used++; return true; }
    return false;
}
static VkSpan guest_copy(uint64_t addr, uint64_t size) { return guest_copy_ex(addr, size, false); }
static void run_job(void (*fn)(void *), void *arg) { run_job_lane(fn, arg, arg, LANE_CRIT); }
static void build_end(int s) {
    if (s < 0) return;
    pthread_mutex_lock(&builds_lock);
    builds[s].what = NULL;
    pthread_mutex_unlock(&builds_lock);
}
static void ss_forget(void) { ss.known = 0; ss.vb_known = 0; }
static bool ss_enabled(void) {
    if (ss_on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:state_filter"); ss_on = !e || atoi(e) != 0; }
    return ss_on;
}
// true: the state must be recorded (and is remembered as known)
static inline bool ss_need(uint32_t bit, bool same) {
    if (ss_on && (ss.known & bit) && same) return false;
    ss.known |= bit;
    return true;
}
static bool vb_new_order(void) {
    if (vb_order < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:vb_order"); vb_order = !e || !*e || atoi(e) != 0; }
    return vb_order;
}
static bool vb_vi_on_pipe(void) { return vb_new_order() && g_vk.dq.radv_vb_mask_bug; }
static bool vbm_enabled(void) {
    if (vbm_on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:vb_order_log"); vbm_on = e && atoi(e) != 0; }
    return vbm_on;
}
static void vbm_begin(VkCommandBuffer cb) {
    if (!vbm_enabled()) return;
    VbmCb *m = vbm_of(cb);
    m->bound = m->inv = m->known = 0;
}
static uint32_t level_extent(uint32_t v, uint32_t lv) { v >>= lv; return v ? v : 1; }
// The part of a level extent `e` a scalable image's contents occupy (Dynamic resolution: drawn at scale `sc` into an
// image allocated at scale `al`, the top-left part); the whole extent otherwise.
static int content_extent(int e, bool scalable, float sc, float al) {
    if (!scalable || sc == al || al <= 0) return e;
    int c = (int)lroundf(e * sc / al);
    return c < 1 ? 1 : c > e ? e : c;
}
static void pass_open(VkCommandBuffer cb) {
    pass_pending = false;
    rec_CmdBeginRendering(cb, &pend_ri);
}
static void sten_restore_all(void) {
    while (sten1_n) sten_restore(sten1[sten1_n - 1]);
}
static void apply_scissor(void) {
    VkRect2D r = scissor_rect();
    if (!ss_need(SS_SC, !memcmp(&r, &ss.sc, sizeof r))) return;
    ss.sc = r;
    rec_CmdSetScissor(vk_cmd(), 0, 1, &r);
}
// This AMD driver draws nothing from a pipeline with fixed vertex input while dynamic vertex input is enabled.
// These triangles are generated from gl_VertexIndex and have no attributes, so the dynamic state is an empty layout.
// Without it the movie and the upscaler present uninitialised memory (red noise) while the audio plays.
static void fullscreen_vertex_dyn(VkDynamicState *dyn, uint32_t *n, uint32_t cap) {
    if (g_vk.vids && *n < cap) dyn[(*n)++] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
}
static bool set_reuse_on(void) {
    if (set_reuse < 0) set_reuse = gfxhost__env_on("NXGLUE_DEBUG_FEATURE:set_reuse", 1);
    return set_reuse;
}
static bool is_ubo(VkDescriptorType t) { return t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; }
static bool key_memo_on(void) {
    if (key_memo < 0) key_memo = gfxhost__env_on("NXGLUE_DEBUG_FEATURE:key_memo", 1);
    return key_memo;
}
static int attr_kind(uint32_t fmt) { return vtx_attr_kind(fmt); }   // (vtx_kind.h: shared with tests/capture/keytest.c)
// The shader key's kind of a colour target: rt_kind, and 3 for the 16-bit float formats (R16F, RG16F, RGBA16F, RGBX16F).
// The translator then saturates finite colour values past +-65504 to +-65504 (Inf and NaN stay). Without it, Mali (and
// likely Adreno) store an overflow as +Inf, where RADV's round-toward-zero export keeps 65504: one game's G-buffer
// depth (R16F) held +Inf on a far polygon every 6th frame on libmali, the moon light pass turned that into 2048 and
// bloom into a white flash (<private notes> section 8).
// NXGLUE_DEBUG_TEST=f16_rtz=1 (a port profile flag; default 0): 4 instead, the value also rounded toward zero to fp16 before the
// store, as Maxwell converts it (a round-to-nearest GPU turned one game's RG16F linear depth, tested against an R32F
// depth with a 1e-5 tolerance, into dark patches and a halo). Read once, at the first key.
static int rt_kind_key(uint32_t f) {
    static int rtz = -1;
    if (rtz < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:f16_rtz");
        rtz = e && atoi(e) != 0;
        if (rtz) LOG("[vk] 16-bit float colour targets: values rounded toward zero to fp16 in the shader (NXGLUE_DEBUG_TEST=f16_rtz=1)\n");
    }
    return f == 0x05 || f == 0x11 || f == 0x29 || f == 0x71 ? (rtz ? 4 : 3) : rt_kind(f);
}

// 8 bytes a step (PipeKey is ~700 bytes, hashed per draw); in-memory tables only - hmix values are compared with
// stored constants (fragment-shader hashes) and must not change.
static uint64_t hash_words(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (; n >= 8; n -= 8, b += 8) { uint64_t w; memcpy(&w, b, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (; n; n--, b++) { h = (h ^ *b) * 0x100000001B3ull; }
    return h ^ (h >> 32);
}
static uint64_t hmix(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001B3ull; }
    return h;
}
static void bindless_bad(int stage, const ShaderTexture *st_, uint64_t h, const char *why) {
    uint64_t n = ++bindless_invalid;
    if (n <= 8 || (n & (n - 1)) == 0)
        LOG("[vk] bindless texture: %s (stage %d, c[%u][%#x], handle %#llx): dummy texture (%llu of %llu bindless lookups)\n", why, stage,
            st_->bindless_cbuf, st_->bindless_offset, (unsigned long long)h, (unsigned long long)n, (unsigned long long)bindless_reads);
}
static bool tc_enabled(void) {
    if (!tc_on) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:tile_census"); tc_on = e && atoi(e) != 0 ? 1 : -1; }
    return tc_on > 0;
}
static bool cbuf_lean(void) {
    if (cbuf_lean_v < 0) cbuf_lean_v = gfxhost__env_on("NXGLUE_DEBUG_FEATURE:cbuf_lean", 1);
    return cbuf_lean_v;
}
static inline const Range *sbufs(int stage) { return sb_eff_on ? sb_eff[stage] : st.sbuf[stage]; }
static inline void heap_clean(uint64_t addr, uint64_t size) {  // (before the GPU reads [addr, addr+size) of the heap)
    if (heap_cc > 0 && addr && size) gfxhost__cache_op(addr, size, false);
}
// The whole heap as one userptr import (not chunks) on AMD: each submission has amdgpu check all of its pages
static bool heap_whole_userptr(void) { return gmem_userptr && !gc_lazy && g_vk.dq.heap_whole_userptr; }
static uint32_t gmem_chunk_shift(void) {
    pthread_once(&gc_decide_once, gmem_chunk_decide);
    return (uint32_t)gc_shift_decided;
}
static VkDescriptorSetLayout gmem_chunk_layout(void) {
    pthread_once(&gc_layout_once, gmem_chunk_layout_make);
    return gc_layout;
}
static bool pt_tables(void) {  // (also before tracking starts: the GPU-written marks must not be lost meanwhile)
    if (!vc_page_gen) vc_page_gen = calloc(HEAP_MAX / VC_PAGE, sizeof *vc_page_gen);
    if (!vc_page_gpu) vc_page_gpu = calloc(HEAP_MAX / VC_PAGE, 1);
    chg.npages = HEAP_MAX / VC_PAGE;
    return vc_page_gen && vc_page_gpu;
}
// Heap pages [lo, hi) (offsets) written by the GPU: never cached from now on.
static void vc_mark_gpu(uint64_t lo, uint64_t hi) {
    if (pt_state == 0 || !pt_tables()) return;  // (kept before tracking starts too: a later start must know them)
    for (uint64_t p = lo / VC_PAGE; p < (hi + VC_PAGE - 1) / VC_PAGE && p < HEAP_MAX / VC_PAGE; p++) vc_page_gpu[p] = 1;
    vc_epoch++;
}
static void mirror_reset(void) {  // (vk_exec_reset: GPU idle)
    for (int i = 0; i < n_mir; i++) if (mir[i].buf) mirror_free(&mir[i], true);
    n_mir = 0, mir_last = -1, cls_rej_lo = cls_rej_hi = 0;
    for (int i = 0; i < n_mir_dead; i++) vmaDestroyBuffer(g_vk.vma, mir_dead[i].b, mir_dead[i].m);
    n_mir_dead = 0;
}
static int ctd_find(NvnTexture *t) {
    for (int i = 0; i < ctd_n; i++) if (ctd[i].t == t) return i;
    return -1;
}
static void ctd_drop(int i) { ctd[i] = ctd[--ctd_n]; }
static void ctd_fold(int i, VkRenderingAttachmentInfo *a) {  // (begin_pass) the held clear as the attachment's load op
    a->loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    memcpy(a->clearValue.color.float32, ctd[i].color, 16);
    ctd_drop(i);
    stat_ctd_folded++;
}
// something writes part of t's stencil (or all of it with contents we don't follow): passes keep it from now on
static void sten_mark(NvnTexture *t) {
    if (!t || !t->backend) return;
    sten_restore(t->backend);
    sten_keep(t->backend);
}
static NvnTexEntry *shader_texture_entry(int stage, ShaderTexture *st_) {
    uint64_t h = shader_texture_handle(stage, st_);
    uint32_t tic = h & 0xFFFFF;
    if (!h || !st.tpool || tic >= (uint32_t)st.tpool->count) return NULL;
    return &((NvnTexEntry *)st.tpool->entries)[tic];
}
static NvnTexture *shader_texture_object(int stage, ShaderTexture *st_) {
    NvnTexEntry *e = shader_texture_entry(stage, st_);
    return e ? e->tex : NULL;
}
static void tc_read_tex(NvnTexture *t, const char *why) { if (tc_on > 0 && t && t->backend) tc_read(t->backend, why); }
// the level a draw writes of attachment colour i (i < 0: the depth buffer)
static uint32_t attachment_level(int i) {
    const NvnTextureView *v = i < 0 ? (st.rt.has_dview ? &st.rt.dview : NULL) : (st.rt.has_cview[i] ? &st.rt.cview[i] : NULL);
    return v && (v->setmask & 1) ? v->base_level : 0;
}
// the level of t a draw or clear renders into as attachment i (< 0: the depth buffer), clamped as the attachment's view
// is (vk_view_range: a base level past the last level renders into the last one); no backend: every level (32)
static uint32_t written_level(NvnTexture *t, int i) {
    const TexBackend *b = t->backend;
    uint32_t lv = attachment_level(i);
    if (!b || !b->levels) return 32;
    return lv < b->levels ? lv : b->levels - 1;
}
static uint64_t cs_content_key(uint64_t code_hash, const uint32_t local[3]) {
    uint64_t h = code_hash;
    for (int i = 0; i < 3; i++) { h ^= local[i]; h *= 0x100000001B3ull; }
    return h;
}
static void xfb_cmd_bind(const CmdRec *r, const void *x) {
    const uint64_t *rg = x;
    for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 4; i++) xfb_bound[r->x[0] + i][0] = rg[2 * i], xfb_bound[r->x[0] + i][1] = rg[2 * i + 1];
}
static void ps_count(uint64_t *c) {   // (a drop or a copy: logged at the first ones and each power of two)
    uint64_t n = ++*c;
    if (n <= 2 || !(n & (n - 1)))
        LOG("[vk] pass skip: %llu dropped, %llu copied, %llu copies dropped (no texture or target), %llu upscaled, %llu inputs upscaled, %llu ambient occlusion\n",
            (unsigned long long)ps_drops, (unsigned long long)ps_copies, (unsigned long long)ps_copy_dropped, (unsigned long long)ps_ups,
            (unsigned long long)ps_upins, (unsigned long long)ps_aos);
}
