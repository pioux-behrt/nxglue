// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/vulkan/exec.c (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// Executes recorded NVN command lists with Vulkan (port of renderer.m; same structure, same behaviour).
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
#include "vtx_kind.h"
#include "spirv_varyings.h"
#include "../be.h"
#include "../screen_filter.h"
#include "../shader_prep.h"
#include "../shader_guard.h"
#include "../regions.h"
#include "memtrace.h"
#include "cbstat.h"
#include "keytab.h"
#include "chg.h"
#include "drvconst.h"
#include "joblane.h"
#include "../drs_watch.h"
#include "poolquit.h"
#include "../guest_mem_log.h"
#include "../limit_stats.h"
#include "../drawhist.h"  // (NXGLUE_DEBUG_TRACE=drawhist: draw_ hands each draw to the draw history)
#include "../hud_text.h"
#include "exec_int.h"  // (the executor's shared state and helpers: exec_*.c)
void ctd_before_draw(Prog *pr);  // (deferred texture clears)
void sten_before_draw(Prog *pr);  // (NXGLUE_DEBUG_TUNE=stencil_ops)
static void stat_pipe_note(bool fb_hit, uint64_t create_ns);

uint64_t stat_draws, stat_skipped, stat_passes, stat_dispatches, stat_wait_ns, stat_flushes, stat_feedback_copies;
void ind_stats(void);  // (indirect draws / dispatches, buffer clears: ind_*)
static void feedback_stats(void);
// (the guest heap for shaders in chunks: with the heap import below)
extern uint32_t gc_shift;
void gc_scan_pointers(const uint32_t *w, uint64_t bytes);
extern bool gc_lazy;
extern int gc_imported;
extern uint64_t gc_imported_bytes, stat_gc_misses;
uint64_t gmem_heap_size(void);
void gc_frame(void);
uint64_t stat_upload_bytes;
uint64_t prof_cb_reused, prof_cb_copied;  // (VK_PROF) lean constant blocks: copies reused, made (cbuf_lean)
uint64_t prof_cbpad_n[2], prof_cbpad_bytes[2];  // (VK_PROF) uniform buffers bound zero-padded (cbuf_info), new zero bytes uploaded:
                                                       // [0] fixed-offset slots, [1] register-indexed slots
int cbuf_pad_mode(void);
uint64_t prof_prog_memo, prof_pipe_memo, prof_key_draws;  // (VK_PROF) key memo answers (get_program), draws
uint64_t prof_sets_reused, prof_sets_new;  // (VK_PROF) set reuse (allocations: record.c RecStats)
static uint64_t prof_slot_wait;  // (VK_PROF) sub(): ring slot waits (ns; GPU waits, inside "pre" when begin_pass starts a submission)
// NXGLUE_DEBUG_LOG=prof=1: render-thread time per category in the fps log (exec = whole command lists, draw = exec_draw(),
// sets = descriptor sets incl. cbuf copies, vtx = index scan + vertex copies, submit = vkQueueSubmit2)
int prof = -1;
uint64_t prof_exec, prof_draw, prof_sets, prof_vtx, prof_submit, prof_pre, prof_key, prof_dyn, prof_tex, prof_up, prof_gpu;
static VkQueryPool prof_qp;  // the GPU timer's timestamps (3 per ring slot: start, end, window image acquired)
static uint64_t prof_win, prof_span, prof_wframes;  // (profiling) the window image's submissions: GPU ns, frame spans, count
uint64_t cum_exec, cum_wait, cum_draws, cum_submits;  // (profiling) never reset: hitch log
uint32_t prof_end_line[4096];  // passes ended, by the exec.c line that ended them (0: submit / present)
uint64_t prof_views_created;  // textures.c vk_image_view cache misses
// (stencil sampling) stencil-aspect views of depth / stencil images made (textures.c vk_image_view) and draws whose
// program has stencil slots (draw_ stencil_slots); never reset: both stay 0 in a game that never sets the mode
uint64_t prof_stencil_views, prof_stencil_draws;
uint64_t prof_up_ns = ~0ull;  // textures.c upload checks (~0: profiling off)
_Atomic int stat_compiles;
_Atomic uint64_t stat_compiles_total;  // (never reset: the HUD's)
// Pipelines made (graphics + compute) and cache hits: the driver's feedback bit, or made in under 5 ms (Turnip never
// sets the bit). [0] since the last 2 s log line, [1] since the start; hits_fb:
// the bit alone, since the start.
_Atomic uint64_t stat_pipes[2], stat_pipe_hits[2], stat_pipe_hits_fb;
void renderer_pipe_hits(uint64_t *pipes, uint64_t *hits, uint64_t *hits_fb);  // (device.c: the pipeline cache's save line)
void renderer_pipe_hits(uint64_t *pipes, uint64_t *hits, uint64_t *hits_fb) {
    *pipes = atomic_load(&stat_pipes[1]), *hits = atomic_load(&stat_pipe_hits[1]), *hits_fb = atomic_load(&stat_pipe_hits_fb);
}
// The HUD's (vulkan/hud.c) counters that only go up: the statistics below are reset by every renderer_stats (the 2 s
// log line), so each reset first folds what they hold into hud_base. Read on the render thread, like renderer_stats.
static HudCounters hud_base;
void gfxhost__hud_counters(HudCounters *o) {
    o->draws = hud_base.draws + stat_draws;
    o->passes = hud_base.passes + stat_passes;
    o->flushes = hud_base.flushes + stat_flushes;
    o->upload_bytes = hud_base.upload_bytes + stat_upload_bytes;
    o->fbcopy = hud_base.fbcopy + stat_feedback_copies;
    o->compiles = atomic_load(&stat_compiles_total);
    o->pipes = atomic_load(&stat_pipes[1]), o->pipe_hits = atomic_load(&stat_pipe_hits[1]);
}
static uint64_t op_counts[CMD_COUNT];
static uint64_t bar_d3(void) { return op_counts[CMD_BARRIER] + op_counts[CMD_WAIT_SYNC]; }
bool g_debug_frame;
static char stats_text[2048];
int tc_on, tc_begin_line;  // (the tile census, below)
static bool tc_enabled(void);
void tc_end(int line);
void tc_begin(const VkRenderingAttachmentInfo *ca, uint32_t ncolor, bool placed, const VkRenderingAttachmentInfo *da,
                     const VkRenderingAttachmentInfo *sa, uint32_t w, uint32_t h);
void tc_clear(int index, bool depth, bool stencil, bool full);
void tc_read(TexBackend *b, const char *why);
static void tc_stats(void);
void vk_collect_dead(void);

// ================================================================== submissions
// A submission = optional upload command buffer + the main one, signalling the timeline with its number.
// Every call on a command buffer, the descriptor pools and the queue goes through record.c (the recorder thread, or
// at once with it off): this file decides, the recorder calls. submit_seq counts what this thread handed to the
// recorder (what it will have submitted, in this order); rec_submitted() is what the driver has.
#define SUBS VK_SUBS
typedef struct {
    VkCommandBuffer main, upload;       // (allocated once, vk_exec_init: the pool is the recorder's from then on)
    bool main_begun, upload_begun, ts;  // ts: GPU timestamps written (the GPU timer)
    bool ts_skip;                       // (waits on the window image: not counted, see vk_gpu_total_ns)
    bool ts_win;                        // the window image's submission: a 3rd timestamp after its acquire wait
    uint64_t seq;
    // (its descriptor pools: record.c, per slot)
} Sub;
static Sub subs[SUBS];
static int cur_sub;
static uint64_t submit_seq;  // last handed to the recorder (= submitted, with the recorder off)
static pthread_mutex_t seq_lock = PTHREAD_MUTEX_INITIALIZER;
bool in_pass;
// (NXGLUE_DEBUG_FEATURE=feedback_skip) what the open pass has changed: bit i colour attachment i, bit 8 depth - a load op other
// than LOAD (CLEAR, or DONT_CARE for a discard), a clear() or a draw that writes it since the pass began. A tiler
// writes those contents to memory only at the pass's end, so a draw that samples such an attachment in place reads
// what the memory held before the pass, not what the pass put there. For a target that keeps its image from frame to
// frame (one made again over its parked heir, eab3ae3) that is the frame before's contents: a bloom chain that draws a
// target and then samples it in the same pass fed last frame's bloom back in and washed out (Rock 5B libmali, 11-12).
// draw_ then ends the pass and begins it again with LOAD, so the read sees this pass's contents, as the snapshot copy
// (FEEDBACK_SKIP=0) and the console do; no copy is made.
uint16_t pass_wiped, pass_drawn, fb_inplace;  // (pass_drawn: by draws; fb_inplace: what the draw being recorded samples in place)
uint64_t fb_restarted, fb_restarted_drawn;
// Lazy pass begin (NXGLUE_DEBUG_FEATURE=lazy_pass, default on): begin_pass records its barrier and marks as before but holds the
// vkCmdBeginRendering until the next vk_cmd() - until anything is recorded into the pass, in the same order as
// before. Meanwhile a clear (clear()) of a whole attachment over the whole render area becomes that attachment's
// loadOp CLEAR (the same result: a load op clear covers the render area, as the clear rect did) instead of a load +
// vkCmdClearAttachments, and a pass that ends with nothing recorded and no clear load op is not recorded at all (it
// would load and store its attachments unchanged). On a tiler both drop whole-attachment tile loads. (From the
// 2026-11-09 rpass-splits prototype; RK3588 PanVK LAS Recomp Field: empty-pass time 1.8 -> 1.1 ms. =0: begin at once.)
int lazy_pass = -1;
bool pass_pending;
VkCommandBuffer pend_cb;
VkRenderingInfo pend_ri;
VkRenderingAttachmentInfo pend_ca[8], pend_da, pend_sa;
// NXGLUE_DEBUG_TUNE=stencil_ops (default 1 since 11-26, owner stencil-ops-default; =0 turns it off): passes load and store the stencil of their depth / stencil target only once it
// holds something a later pass, draw or copy could read (TexBackend sten_state). Until then (nothing in it, or a
// whole-image clear nothing has tested since) it is bound DONT_CARE / DONT_CARE: on Mali the stencil is a plane of its
// own, so each such pass saves a stencil tile load and store. The first stencil-tested draw (or partial clear) makes
// it kept: a pending pass gets its store op (and the clear's value as its load op), an open one is ended and begun
// again that way. A copy, a draw that samples it or a dispatch (any image) first clears it back to the value.
// =2 (a test for desktop GPUs, where DONT_CARE keeps the contents anyway): such passes load 0xA5 instead.
// The idea (a pass loads and stores the stencil only when it is used) is linuxer32/lm3-recomp's (MIT,
// crates/recomp-gfx-vulkan/src/gpu.rs RenderPassKey::stencil_ops, commit 5956df3); this is our own code, and stricter:
// it keys on the image's history, not on the one pass, so a stencil a later pass tests is never dropped.
int stencil_ops = -1;
bool pass_sten_dc;  // the open pass binds the stencil DONT_CARE
uint64_t stat_sops_dc, stat_sops_reopen;
uint64_t stat_sops_restored;
TexBackend *sten1[32];  // the images in sten_state 1
int sten1_n;
int sten_reload;  // (stencil_use) the pass begun again loads the stencil as this clear value + 1 (0: LOAD)
bool sops_on(void) {
    if (stencil_ops < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:stencil_ops");
        stencil_ops = e ? atoi(e) : 1;
        LOG("[vk] stencil load / store only once it holds something: %s (NXGLUE_DEBUG_TUNE=stencil_ops)\n", stencil_ops ? "on" : "off");
    }
    return stencil_ops;
}
// b's stencil was cleared whole to v (false: not tracked, the caller keeps it instead)
bool sten_set1(TexBackend *b, uint8_t v) {
    if (b->sten_state == 2 || b->levels != 1 || b->layers != 1 || b->uploaded) return false;
    if (b->sten_state != 1) {
        if (sten1_n == 32) return false;
        sten1[sten1_n++] = b;
    }
    b->sten_state = 1;
    b->sten_val = v;
    return true;
}
void sten_restore(TexBackend *b);
uint64_t stat_lazy_elided, stat_lazy_folded;
NvnTexture *open_tex[9];  // the open pass's colour targets and depth target (deferred texture clears)
void ctd_before_pass(void);
int ctd_n;
static int ctd_find(NvnTexture *t);
static void ctd_fold(int i, VkRenderingAttachmentInfo *a);
void ctd_flush_tex(NvnTexture *t);
static void ctd_flush_all(void);
uint64_t stat_ctd_held, stat_ctd_folded, stat_ctd_done;
static uint64_t stat_ctd_why[6];  // (done: 0 sampled, 1 another view / size, 2 copy, 3 dispatch / storage image / bindless, 4 present, 5 full)
int ctd_why;
// NXGLUE_DEBUG_TEST=honor_discards (a per-game setting a port may default; core default off): what DiscardColor /
// DiscardDepthStencil may change. off: nothing (colour discards clear to zero, depth / stencil ones are kept: the
// Switch behaviour games are known to rely on, e.g. The Great Ace Attorney Chronicles and Re:ZERO per seedds/nxnative's
// notes); depth: the next pass that binds the discarded depth / stencil target loads it as DONT_CARE; color: the
// same for a discarded colour target, with no clear (areas the game leaves undrawn are undefined, not black); all:
// both. A discard of a target the pending pass has recorded nothing into yet makes that pass's load op DONT_CARE.
// Anything that reads the texture first (a draw sampling it, a copy, the present) cancels the mark. Store ops are
// not changed: dynamic rendering fixes them when the pass begins, before the game's discard comes.
enum { HD_DEPTH = 1, HD_COLOR = 2 };
static int hd_v = -1;
NvnTexture *hd_tex[16];
int hd_n;
uint64_t stat_hd_marked, stat_hd_used;
static int honor_discards(void) {
    if (hd_v < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:honor_discards");
        hd_v = !e || !*e || !strcmp(e, "off") || !strcmp(e, "0") ? 0 : !strcmp(e, "depth") ? HD_DEPTH : !strcmp(e, "color") ? HD_COLOR
             : !strcmp(e, "all") || !strcmp(e, "1") ? HD_DEPTH | HD_COLOR : 0;
        LOG("[vk] discards honoured: %s (NXGLUE_DEBUG_TEST=honor_discards)\n", hd_v == 3 ? "all" : hd_v == 2 ? "color" : hd_v == 1 ? "depth" : "off");
    }
    return hd_v;
}
int passes_in_sub;  // render passes in the submission being recorded (NXGLUE_DEBUG_TUNE=chunk_passes, begin_pass)

// CPU / GPU overlap (as renderer.m: the Metal backend, metal-overlap). The game's frame loop submits a frame, presents
// it, and at once waits on that frame's fence (every SyncWait is on the newest submission), so it builds frame N+1
// only once the GPU has finished frame N: a frame costs CPU + GPU time in series. Here the wait is taken one fence
// late: SyncWait(fence N) waits for fence N-1's submission and returns, and the next SyncWait waits for N. The CPU
// builds frame N+1 while the GPU draws N; at most two frames of GPU work are queued; a fence already complete is never
// waited for. Everything this backend recycles is keyed on the timeline (sub(), vk_transient, the set pools after the
// slot's wait, readbacks and screenshots wait on their own submission), not on the game's fence, so only the game
// thread's wait changes. What the game may touch in that frame while the GPU still reads it: its per-frame vertex /
// index data in the guest heap (bound in place; an engine built to overlap double-buffers it anyway), uniform data is
// copied at translation (guest_copy), GPU results the CPU reads (texture / buffer copies) are flushed synchronously,
// and the storage buffers it rewrites one frame ahead get copies (snap_storage). The timing counters are read a frame
// before their GPU time is known: in this mode an end counter reports the latest completed frame's GPU span
// (cq_resolve keeps it host side and no longer writes the game's memory late - the game may have reused the slot).
// NXGLUE_DEBUG_FEATURE=gpu_overlap=0: off (the wait on the fence's own submission, as before); =1: on.
#define VK_OVERLAP_DEFAULT 1  // on where the write watch can run (overlap_on: off by itself without page write tracking)
static uint64_t deferred_seq;   // (seq_lock) the fence the game was told is done but whose submission wasn't waited for
static uint64_t stat_deferred;  // SyncWaits returned without waiting (stats)
uint64_t stat_snap_bytes, stat_snap_copies;  // storage copies made (snap_storage; stats, per period)
// The overlap needs the storage write watch (snap_storage: the OS's page write tracking), the only thing that catches
// the game rewriting its light lists with the same bytes while the GPU reads them. Where the OS gives no tracking
// (Linux over a userptr or dma-buf heap - AMD, the Steam Deck -, a kernel before 6.7 without PAGEMAP_SCAN, a
// container without userfaultfd, a Windows window reserved without write watch) the overlap turns itself off: the
// full fence wait as before. NXGLUE_DEBUG_FEATURE=gpu_overlap=1 forces it on anyway (tests; the hash probe stands in for the
// watch then), =0 turns it off.
int pages_cpu_written(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now);  // (the page tables below)
bool pt_init(const char *who);  // (... started for a consumer that needs the tracking)
const char *heap_tracking_reason(void);  // (why the heap has no page write tracking, for the log)
void chg_stats(void);       // (the change oracle's stats line: marks, flush-trusted looks)
bool gmir_on(void);         // (shader global memory as copies: no heap import, issue #483)
void mirror_stats(void);    // (region mirrors: the stats line)
void gmir_writeback(void);  // (... what the GPU stored, into guest memory)
#ifdef __linux__
bool gmem_mprotect_broken;  // (exec.c guest heap: driver memory that page protection corrupts)
#endif
bool overlap_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gpu_overlap"), *w = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:overlap_watch");
        uint32_t g;
        const bool turnip = g_vk.dq.overlap_default;  // (device fact, Turnip / PanVK / libmali: on by default, with the safety fixes)
        if (!e && gmir_on() && !turnip) {  // (the GPU's stores reach guest memory only at the fence waits: the game must wait)
            on = 0;
            LOG("[vk] GPU overlap off: shader global memory goes through copies here\n");
            return on;
        }
        bool tracked = (!w || atoi(w) != 0) && pt_init("the GPU overlap") && pages_cpu_written(TRACK_PROBE_PAGE, 4096, 0, &g) >= 0;
        if (e) on = atoi(e) != 0;
        else if (turnip) {  // (Turnip: on, with or without page write tracking - the Dragon Q6A has none: the hash probe stands in)
            on = 1;
            LOG("[vk] GPU overlap default on for this driver (NXGLUE_DEBUG_FEATURE=gpu_overlap=0 turns it off)\n");
        }
#ifdef __linux__
        else if (VK_OVERLAP_DEFAULT && !tracked && gmem_mprotect_broken) on = 1;  // (driver memory without page
                                                                                  //  protection: the hash probe)
#endif
        else if (VK_OVERLAP_DEFAULT && !tracked) {
            on = 0;
            LOG("[vk] GPU overlap off: no page write tracking on this system (%s); NXGLUE_DEBUG_FEATURE=gpu_overlap=1 forces it on\n",
                w && atoi(w) == 0 ? "NXGLUE_DEBUG_FEATURE=overlap_watch=0" : heap_tracking_reason());
            return on;
        } else on = VK_OVERLAP_DEFAULT;
        LOG("[vk] GPU overlap %s (the game's frame fence waited one frame late; NXGLUE_DEBUG_FEATURE=gpu_overlap=%d: %s%s)\n", on ? "on" : "off",
            !on, on ? "off" : "on", on && !tracked ? "; forced without page write tracking: the hash probe instead of the write watch" : "");
    }
    return on;
}
static _Atomic uint64_t g_last_gpu_frame_ticks;  // (overlap) the latest resolved counter pair's GPU span, in Switch GPU ticks
static const uint64_t *cq_last_out;              // (cq_lock) the counter resolved last and its GPU ticks: a pair may straddle
static uint64_t cq_last_ticks;                   // two submissions
uint64_t snap_ring_end(void);             // (snap_storage: the copies' ring after the game's heap, for gmem_heap_size)
// ---- overlap safety (tests/core/test_vulkan_overlap_safety.py). With the overlap the game is told a frame's fence is
// done one submission early, so four things that were safe while every SyncWait waited for the GPU are not (research
// overlap-safety-20261113; the same fixes as our LASRecomp line, 1c83dc7 / 421878e / 434073d):
//  OVS_MERGE   the gmem copies' writeback (gmir_merge_words) is a three-way merge where the CPU wins, stored with a
//              compare-and-swap: a readback merged after the game's next CPU write no longer undoes it;
//  OVS_DEFER_WB the SyncWait that returns early still writes back what the GPU stored in the submissions done so far;
//  OVS_NO_SNAP the storage snapshots stay off where storage goes through the gmem copies (they would move a range
//              away from its slot; the copies are already taken in GPU order);
//  OVS_NO_INPLACE pool regions are not read in place (an import the GPU reads while the game, told the fence is done,
//              writes the next frame): region mirrors (staged, GPU-ordered) or copies instead.
// NXGLUE_DEBUG_FEATURE=overlap_safety=0: none (as v0.2.1, for A/B), =1: all four, =724: all four and the merge tells a CPU change
// after a readback by a mark per word (also a word changed and changed back); other values: a mask of the OVS_ bits
// below (e.g. =7: H1-H3 without OVS_NO_INPLACE, whose copies cost render-thread time). Default: all four while the overlap is
// on, none while it is off (then nothing here changes: the code paths are v0.2.1's).
static unsigned ovs_flags_for(const char *env, bool overlap, unsigned dflt) {
    if (env && *env) {
        int v = atoi(env);
        return v == 724 ? OVS_ALL | OVS_MARKS : v == 1 ? OVS_ALL : (unsigned)v & (OVS_ALL | OVS_MARKS);
    }
    return overlap ? (dflt ? dflt : OVS_ALL) : 0;  // (dflt: the device fact overlap_safety_default, libmali 7)
}
// ---- end overlap safety
int ipg_mode;  // (the in-place guard, below with the pool regions: 0 off / idle, 1 on)
unsigned ipg_init(unsigned f, bool env_mask);
bool ipg_dmap_ok(void);
unsigned ovs_flags(void) {  // (decided once the overlap is: after the device)
    static int f = -1;
    if (f < 0) {
        if (!g_vk.dev) return 0;
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:overlap_safety");
        f = (int)ovs_flags_for(e, overlap_on(), g_vk.dq.overlap_safety_default);
        f = (int)ipg_init((unsigned)f, e && *e);  // (the in-place guard: on, idle, or nothing in place without tracking)
        if (f || e)
            LOG("[vk] overlap safety: %s%s (NXGLUE_DEBUG_FEATURE=overlap_safety%s%s)\n", f ? "CPU-wins gmem merge, writeback at deferred waits, "
                "no snapshots over gmem copies, pool regions not read in place" : "off", f & OVS_MARKS ? ", per-word marks" : "",
                e ? "=" : ": default with the GPU overlap ", e ? e : overlap_on() ? "on" : "off");
    }
    return (unsigned)f;
}
void ovs_stats(void);  // (the stats line, with the overlap safety on)
int ovv_n = -1;         // (NXGLUE_DEBUG_TEST=overlap_verify: every n-th submission; 0 off, -1 not read yet)
void ovv_submit(void);  // (NXGLUE_DEBUG_TEST=overlap_verify, below with the pool regions)
void ovv_record_end(VkCommandBuffer cb);
void ovv_stats(void);
void ovv_note(int kind, uint64_t addr, uint64_t size, VkBuffer buf, VkDeviceSize off, uint8_t pol, uint8_t dm);  // (kind 2: uniform; dm: dma-heap pool)
bool vk_ovs_no_inplace(void) { return (ovs_flags() & OVS_NO_INPLACE) != 0; }  // (dmapool.c: nothing read in place, nothing to move)

// The timeline's completed value, cached (vk-create census 4.1): vkGetSemaphoreCounterValue is a syscall on RADV /
// ANV / Turnip (2.4-3.8 us), asked 58-95 times a frame, mostly about submissions done long ago. vk_done_seq is the
// highest value any query or finished wait has seen; it only grows, so a stale value is conservative (a done
// submission looks pending until the next query, as it would have a moment earlier). vk_completed_seq() still
// queries (and raises the cache); VkDone / vk_done() (vk.h) query only when a seq is past the cache, once per scan.
uint64_t vk_done_seq;
static void done_seq_raise(uint64_t v) {
    uint64_t c = __atomic_load_n(&vk_done_seq, __ATOMIC_RELAXED);
    while (v > c && !__atomic_compare_exchange_n(&vk_done_seq, &c, v, true, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
}
uint64_t vk_completed_seq(void) {
    uint64_t v = 0;
    VK_CHECK(g_vk.fn.GetSemaphoreCounterValue(g_vk.dev, g_vk.timeline, &v));
    done_seq_raise(v);
    return v;
}
bool vk_seq_done(uint64_t seq) { return seq <= __atomic_load_n(&vk_done_seq, __ATOMIC_ACQUIRE) || seq <= vk_completed_seq(); }

// (NXGLUE_DEBUG_LOG=prof) waits on the GPU by cause: the caller names it in wait_why just before waiting
__thread const char *wait_why;
static struct { const char *why; uint64_t ns, n; } wait_tab[12];
static pthread_mutex_t wait_tab_lock = PTHREAD_MUTEX_INITIALIZER;
static void wait_account(uint64_t ns) {
    const char *why = wait_why ? wait_why : "other";
    wait_why = NULL;
    pthread_mutex_lock(&wait_tab_lock);
    for (int i = 0; i < 12; i++)
        if (!wait_tab[i].why || wait_tab[i].why == why) { wait_tab[i].why = why; wait_tab[i].ns += ns; wait_tab[i].n++; break; }
    pthread_mutex_unlock(&wait_tab_lock);
}

static void cq_resolve_done(uint64_t done);

void vk_wait_seq(uint64_t seq) {
    if (!seq) { wait_why = NULL; return; }
    if (seq > rec_submitted()) {  // not handed to the driver yet: the recorder first (a timeline value can't be waited for sooner)
        pthread_mutex_lock(&seq_lock);
        uint64_t issued = submit_seq;
        pthread_mutex_unlock(&seq_lock);
        if (seq > issued) {  // (not even queued: a caller's mistake - everything queued so far instead, logged)
            static int n;
            if (n++ < 5) LOG("[vk] wait for submission %llu, only %llu queued\n", (unsigned long long)seq, (unsigned long long)issued);
            seq = issued;
            if (!seq) { wait_why = NULL; return; }
        }
        rec_wait_submitted(seq);
    }
    VkSemaphoreWaitInfo wi = VKI(SemaphoreWaitInfo, .semaphoreCount = 1, .pSemaphores = &g_vk.timeline,
                              .pValues = &seq);
    uint64_t t0 = gfxhost__now_ns();
    extern void rq_watch(const char *what, uint64_t arg);
    rq_watch("vkWaitSemaphores (GPU submission)", seq);
    VkResult r = g_vk.fn.WaitSemaphores(g_vk.dev, &wi, 10ull * 1000000000ull);
    rq_watch(NULL, 0);
    uint64_t waited = gfxhost__now_ns() - t0;  // (the game thread's fence waits and the render thread's: atomic sums)
    __atomic_fetch_add(&stat_wait_ns, waited, __ATOMIC_RELAXED);
    __atomic_fetch_add(&cum_wait, waited, __ATOMIC_RELAXED);
    wait_account(waited);
    // Callers recycle command buffers and allocations after this returns; a timeout is not completion.
    if (r == VK_TIMEOUT) FATAL("[vk] GPU did not finish submission %llu within 10 s; stopping before reusing in-flight resources\n",
                              (unsigned long long)seq);
    else if (r == VK_SUCCESS) done_seq_raise(seq), cq_resolve_done(seq);  // (the game reads its timing counters after waiting)
    else if (r == VK_ERROR_DEVICE_LOST && gfxhost__core_device_lost) {  // (an owner: LOST is its state, C4)
        gfxhost__core_device_lost("vkWaitSemaphores returned VK_ERROR_DEVICE_LOST");
    } else {
        extern void vk_devlost_dump(void);
        vk_devlost_dump();
        vk_device_fault_report();
        FATAL("vkWaitSemaphores: %d (device lost)\n", r);
    }
}

// The core's one queue submission (C4, D28): the driver's in stage A; an owner's wrapper when it set one. A
// submission the owner refuses as lost never reaches the GPU, so its timeline value is signalled from the host
// (greater than every pending one: submissions are in order, and every later one is refused too): the core's waits
// and recycling then go on as if it had run.
VkResult gfxhost__vk_submit2(const VkSubmitInfo2 *si, VkFence fence) {
    if (!gfxhost__core_queue_submit2) return g_vk.fn.QueueSubmit2(g_vk.queue, 1, si, fence);
    VkResult r = gfxhost__core_queue_submit2(si, fence);
    if (r != VK_ERROR_DEVICE_LOST) return r;
    for (uint32_t i = 0; i < si->signalSemaphoreInfoCount; i++) {
        const VkSemaphoreSubmitInfo *s = &si->pSignalSemaphoreInfos[i];
        uint64_t cur = 0;
        if (s->semaphore != g_vk.timeline || g_vk.fn.GetSemaphoreCounterValue(g_vk.dev, g_vk.timeline, &cur) != VK_SUCCESS ||
            s->value <= cur)
            continue;
        VkSemaphoreSignalInfo ss = VKI(SemaphoreSignalInfo, .semaphore = g_vk.timeline, .value = s->value);
        g_vk.fn.SignalSemaphore(g_vk.dev, &ss);
    }
    return r;
}

int gfxhost__vk_seq_wait_for(uint64_t seq, uint64_t timeout_ns) {
    VkSemaphoreWaitInfo wi = VKI(SemaphoreWaitInfo, .semaphoreCount = 1, .pSemaphores = &g_vk.timeline,
                              .pValues = &seq);
    VkResult r = g_vk.fn.WaitSemaphores(g_vk.dev, &wi, timeout_ns);
    if (r == VK_SUCCESS) done_seq_raise(seq);
    return r != VK_TIMEOUT;
}

uint64_t vk_pending_seq(void) { return submit_seq + 1; }

// ---- the game's GPU timing counters (nvnCommandBufferReportCounter, two per frame)
// The game times its GPU work with these and drops to 30 fps when frames look slow. They used to get the host clock
// at translation time, so our command translation counted as GPU time: busy scenes (outdoors, ~400 draws) looked slow
// and the game locked itself at 30 even on fast GPUs, at any resolution. Now each counter also records a GPU
// timestamp at its place in the command stream; once that submission is done (the game waits on its fence before
// reading - on the Switch the GPU writes them too) the GPU time replaces the provisional host value, in the host
// clock's terms (offset calibrated at each resolve: a timestamp can't be later than the moment its submission is seen
// done). GFXHOST_COUNTER=cpu: host clock only; =frozen: one value per presented frame (test); =legacy: the host
// clock in ns instead of GPU ticks, as before (test: reproduces the locked 30).
#define CQ_MAX 64
typedef struct { VkQueryPool pool; uint32_t n; uint64_t seq; uint64_t *out[CQ_MAX]; } CounterQ;
static CounterQ cq[SUBS];
static pthread_mutex_t cq_lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t cq_offset;  // host ns - GPU ns (the smallest seen)
// Counter timestamps are in the Switch GPU's ticks (614.4 MHz): the game converts the difference to ns itself
// (x 625 / 384). Writing ns made every GPU time look 1.63x as long.
static uint64_t ns_to_gpu_ticks(uint64_t ns) { return (uint64_t)((unsigned __int128)ns * 384 / 625); }
// "Fast GPU time" divides every value the game's GPU timing counters report by n, as if the GPU clock ran n times
// slower: each span the game measures is n times shorter, so a title with its own dynamic resolution (or a 30 fps
// fallback) sees a fast GPU and keeps its full size. Who decides n (../drs_watch.c gfxhost__drs_fast_gpu_div,
// include/gfxhost_drs.h, CONTRACTS §1.46): a port lever registered through gfxhost_game_drs_lever = real time (1); a
// port lever flagged GPU_TIMER = GFXHOST_FAST_GPU_TIME (else 256) while game DRS is off; no lever = the DEPRECATED
// fallback GFXHOST_FAST_GPU_TIME=<n> (n >= 2; unset, 0 or 1: real time), removed at the proposal's step R.
// Applied to the clock itself (provisional host values, resolved GPU values, the frozen and legacy modes), so counter
// pairs, the overlap path's spans and the port's pacing hook all see one clock; the test scaling of pairs
// (NXGLUE_DEBUG_TEST=test_counter_scale) and the target rules (GFXHOST_SCALE_DRS_TARGETS) work on top of it unchanged.
// nvnDeviceGetCurrentTimestampInNanoseconds (the CPU's clock) is not divided, as in Ryujinx.
// The idea and the usual factor (256) are Ryujinx's: GraphicsConfig.FastGpuTime and GpuContext.GetTimestamp
// (src/Ryujinx.Graphics.Gpu, MIT, Copyright (c) Ryujinx Team and Contributors); lm3-recomp @ 5956df3 (MIT OR
// Apache-2.0, used under MIT) does the same in crates/recomp-services/src/gpu.rs gpu_time(). Written here from the
// description; no code taken.
static uint64_t fast_gpu_div(void) {
    static uint64_t div;
    if (!div) {
        const char *why = "";
        uint64_t d = gfxhost__drs_fast_gpu_div(&why);
        if (d > 1) LOG("[nvn] fast GPU time: the game's GPU timing counters run %llu times slow (%s)\n", (unsigned long long)d, why);
        else LOG("[nvn] GPU timing counters: real GPU time (%s)\n", why);
        div = d;
    }
    return div;
}
static uint64_t gpu_clock(uint64_t ticks) { return ticks / fast_gpu_div(); }
static bool cq_calibrated;
static int counter_mode = -1;  // 0 cpu, 1 frozen, 2 gpu
static uint64_t stat_counters_gpu;

static int vk_counter_mode(void) {
    if (counter_mode < 0) {
        const char *e = gfxhost__getenv("GFXHOST_COUNTER");
        counter_mode = e && !strcmp(e, "cpu") ? 0 : e && !strcmp(e, "frozen") ? 1 : e && !strcmp(e, "legacy") ? 3 : 2;
        if ((!e || !*e) && gfxhost__drs_counter_frozen()) counter_mode = 1;   // (a GPU_FROZEN lever, game DRS off)
        if (counter_mode == 2 && !g_vk.props.limits.timestampComputeAndGraphics) counter_mode = 0;
    }
    return counter_mode;
}

// ---- occlusion (ReportCounter SAMPLES_PASSED, type 1). There is no Vulkan occlusion query behind it: every object a
// game tests is reported visible. Each report since the last ResetCounter of that type adds OCC_VISIBLE samples, so a
// report read on its own (reset, draw, report) and the difference of a begin / end pair both say "visible". A game
// that culls by these counts draws everything (correct, never faster), and one that scales an effect by the count (a
// sun glare) sees a mid-size count. They used to read 0: everything hidden (objects or effects culled). Real
// queries were not taken: no game on gfx-host is seen reporting type 1 (one game: types 0 and 16 only; another: 0),
// so nothing could check them, and their results would land only after the submission, later than the game's fence
// wait under GPU overlap. The same fake as Power Moon's runtime (0x10000) and lm3-recomp @ 5956df3 (MIT OR
// Apache-2.0, used under MIT; crates/recomp-gfx/src/maxwell/mod.rs report(): a count that grows with every report);
// written here, no code taken. NXGLUE_DEBUG_TEST=occlusion_counts=zero: 0, the old behaviour.
#define OCC_VISIBLE 0x10000ull
static uint64_t occ_reports;  // (exec thread) SAMPLES_PASSED reports since its last reset
static uint64_t occlusion_value(void) {
    static int zero = -1;
    if (zero < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:occlusion_counts");
        zero = e && !strcmp(e, "zero");
        LOG("[nvn] occlusion counters (SAMPLES_PASSED): %s\n", zero ? "0, everything hidden (NXGLUE_DEBUG_TEST=occlusion_counts=zero)" : "always visible");
    }
    return zero ? 0 : ++occ_reports * OCC_VISIBLE;
}

// ---- frame pacing (runtime/nvn/pace.c): the game's 30 fps mode when frames don't fit 60, through these counters
static void cq_resolve(int i) {  // (cq_lock held) submission slot i is done: its counters get their GPU times
    CounterQ *q = &cq[i];
    if (!q->n) return;
    uint64_t t[CQ_MAX];
    if (vkGetQueryPoolResults(g_vk.dev, q->pool, 0, q->n, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        double per = g_vk.props.limits.timestampPeriod;
        int64_t cand = (int64_t)gfxhost__now_ns() - (int64_t)((double)t[q->n - 1] * per);
        if (!cq_calibrated || cand < cq_offset) cq_offset = cand, cq_calibrated = true;
        static int log = -1;  // NXGLUE_DEBUG_LOG=log_counter=1: the host (provisional) and GPU times of each counter
        if (log < 0) log = gfxhost__env_on("NXGLUE_DEBUG_LOG:log_counter", 0);
        for (uint32_t k = 0; k < q->n; k++) {
            uint64_t gpu = gpu_clock(ns_to_gpu_ticks((uint64_t)((int64_t)((double)t[k] * per) + cq_offset)));
            if (log) LOG("[counter] seq %llu #%u at %llx host %.3f gpu %.3f ms\n", (unsigned long long)q->seq, k,
                         (unsigned long long)(uintptr_t)q->out[k], q->out[k][1] * 625.0 / 384 / 1e6, gpu * 625.0 / 384 / 1e6);
            if (overlap_on()) {
                // kept host side: the pair's span becomes the next end counter's reading (the game has read this pair
                // already - its fence wait returned a frame early - and may have reused the slot for the next frame)
                if (cq_last_out && q->out[k] - cq_last_out == 2 && gpu >= cq_last_ticks && gpu - cq_last_ticks < 614400000ull)
                    atomic_store(&g_last_gpu_frame_ticks, gpu - cq_last_ticks);  // (an end counter 16 bytes after its start; under a second)
                cq_last_out = q->out[k], cq_last_ticks = gpu;
            } else {
                {   // (test) NXGLUE_DEBUG_TEST=test_counter_scale=<f>: an end counter (16 bytes after its start) reports its pair's
                    // GPU span times f - a slow GPU for the game's own dynamic resolution on a fast host
                    static double scale = -1;
                    static uint64_t *seen_out[8], seen_val[8];  // (the last counters: the start may be a few before)
                    static unsigned seen_n;
                    if (scale < 0) scale = gfxhost__getenv("NXGLUE_DEBUG_TEST:test_counter_scale") ? atof(gfxhost__getenv("NXGLUE_DEBUG_TEST:test_counter_scale")) : 0;
                    if (scale > 0) {
                        uint64_t raw = gpu;
                        for (unsigned j = 0; j < 8; j++)
                            if (seen_out[j] && q->out[k] - seen_out[j] == 2 && gpu >= seen_val[j]) {
                                gpu = seen_val[j] + (uint64_t)((double)(gpu - seen_val[j]) * scale);
                                break;
                            }
                        seen_out[seen_n & 7] = q->out[k], seen_val[seen_n & 7] = raw, seen_n++;
                    }
                }
                q->out[k][1] = gpu;
            }
        }
        stat_counters_gpu += q->n;
    }
    q->n = 0;
}

static void cq_resolve_done(uint64_t done) {  // every slot whose submission is done, in submission order
    pthread_mutex_lock(&cq_lock);
    for (;;) {
        int best = -1;
        for (int i = 0; i < SUBS; i++)
            if (cq[i].n && cq[i].seq <= done && (best < 0 || cq[i].seq < cq[best].seq)) best = i;
        if (best < 0) break;
        cq_resolve(best);
    }
    pthread_mutex_unlock(&cq_lock);
}

// ---- GPU timer (dynamic resolution, runtime/nvn/output_scale.c; and NXGLUE_DEBUG_LOG=prof's "gpu"): a timestamp at the
// start and the end of each submission's main command buffer, read when its ring slot comes round again (so a few
// submissions late; the controller averages half a second). Submissions overlap a little (the next one's commands
// may start before the previous one's end): their union is counted, the time the GPU was busy.
// The window image's submission (device.c: the game's image drawn into the window - FSR / scaling - and the menu) waits
// for the image, which can be a vsync's wait, so its start timestamp isn't its work's: it has a 3rd timestamp, written
// after the barrier that waits for the image (vk_gpu_timer_window_start), and its time is counted from there - in a
// total of its own (vk_gpu_split_ns): device.c adds it to what dynamic resolution sees unless
// NXGLUE_DEBUG_FEATURE=dynres_count_present=0. Also per frame: the span from the GPU starting the frame's first game submission
// to the end of its window submission; span - game - window = the GPU idle / doing work no timestamp covers
// (uploads ahead of a submission's main command buffer, waiting for the window image).
static uint64_t gpu_total_ns, gpu_last_end;  // ns counted; (ticks) the latest submission end seen
static uint64_t gpu_win_ns, gpu_span_ns, gpu_frames, span_from;  // window submissions: ns, frame spans' ns, count; (ticks)
static bool gpu_timer_on;
// Per-frame GPU ms for the fps line (vk_gpu_frame_stats): a frame's sample = the game submissions' ns since the last
// window submission + this window submission's ns, taken when gpu_timer_add sees the window submission. A ring of
// the latest samples, written here (once per frame, no extra queries or waits), read once per log interval.
#define GPUF_RING 1024
static uint32_t gpuf_ns[GPUF_RING];
static uint64_t gpuf_head, gpuf_read, gpuf_game_at;

static void gpu_timer_add(const uint64_t *t, bool skip, bool win) {
    double per = g_vk.props.limits.timestampPeriod;
    uint64_t t0 = t[0], t1 = t[1], tw = win ? t[2] : 0;
    if (g_vk.ts_bits < 64) { uint64_t m = (1ull << g_vk.ts_bits) - 1; t0 &= m, t1 &= m, tw &= m; }
    if (t1 < t0 || (t1 - t0) * per > 1e9) { span_from = 0; return; }  // (wrapped, or nonsense)
    if (gpu_last_end > t0 && (gpu_last_end - t0) * per > 1e9) gpu_last_end = 0;  // (the counter wrapped)
    if (span_from > t1 || (span_from && (t1 - span_from) * per > 1e9)) span_from = 0;
    uint64_t prev_end = gpu_last_end;
    uint64_t from = t0 > gpu_last_end ? t0 : gpu_last_end;
    if (t1 > gpu_last_end) gpu_last_end = t1;
    if (win) {  // from after the image was acquired (and the work before it ended), to the end
        if (tw >= t0 && tw <= t1) {
            uint64_t wf = tw > prev_end ? tw : prev_end;
            if (t1 > wf) {
                uint64_t ns = (uint64_t)((double)(t1 - wf) * per);
                __atomic_add_fetch(&gpu_win_ns, ns, __ATOMIC_RELAXED);
                if (prof) prof_win += ns;
                {   // (this frame's GPU time: the game's since the last frame + the window's)
                    uint64_t g = __atomic_load_n(&gpu_total_ns, __ATOMIC_RELAXED), fr = g - gpuf_game_at + ns;
                    gpuf_game_at = g;
                    uint64_t h = __atomic_load_n(&gpuf_head, __ATOMIC_RELAXED);
                    __atomic_store_n(&gpuf_ns[h % GPUF_RING], fr > 0xffffffffu ? 0xffffffffu : (uint32_t)fr, __ATOMIC_RELAXED);
                    __atomic_store_n(&gpuf_head, h + 1, __ATOMIC_RELEASE);
                }
            }
        }
        if (span_from && t1 > span_from) {
            uint64_t ns = (uint64_t)((double)(t1 - span_from) * per);
            __atomic_add_fetch(&gpu_span_ns, ns, __ATOMIC_RELAXED);
            __atomic_add_fetch(&gpu_frames, 1, __ATOMIC_RELAXED);
            if (prof) prof_span += ns, prof_wframes++;
        }
        span_from = 0;
        return;
    }
    if (!span_from && !skip) span_from = from;  // the frame's first game submission (from where the GPU got to it)
    if (skip || t1 <= from) return;
    uint64_t ns = (uint64_t)((double)(t1 - from) * per);
    __atomic_add_fetch(&gpu_total_ns, ns, __ATOMIC_RELAXED);
    if (prof) prof_gpu += ns;
}

// The GPU ms per frame since the last call (the fps line): median and p90 of the frames' samples; returns the sample
// count, 0 with no timer or no frame (then med / p90 are untouched). Reads only what gpu_timer_add already stored.
uint32_t vk_gpu_frame_stats(double *med, double *p90) {
    if (!gpu_timer_on) return 0;
    uint64_t h = __atomic_load_n(&gpuf_head, __ATOMIC_ACQUIRE), from = gpuf_read;
    if (h - from > GPUF_RING) from = h - GPUF_RING;
    gpuf_read = h;
    uint32_t n = (uint32_t)(h - from), a[GPUF_RING];
    if (!n) return 0;
    for (uint32_t i = 0; i < n; i++) a[i] = __atomic_load_n(&gpuf_ns[(from + i) % GPUF_RING], __ATOMIC_RELAXED);
    for (uint32_t i = 1; i < n; i++) {  // (insertion sort: <= 1024 values once per interval)
        uint32_t v = a[i], j = i;
        for (; j && a[j - 1] > v; j--) a[j] = a[j - 1];
        a[j] = v;
    }
    *med = (n & 1 ? a[n / 2] : (a[n / 2 - 1] + (double)a[n / 2]) / 2) / 1e6;
    *p90 = a[(uint32_t)((uint64_t)(n - 1) * 9 / 10)] / 1e6;
    return n;
}
// GPU time of all counted submissions so far (ns); -1: no GPU timer on this device
int64_t vk_gpu_total_ns(void) { return gpu_timer_on ? (int64_t)__atomic_load_n(&gpu_total_ns, __ATOMIC_RELAXED) : -1; }
// (cumulative) out: game submissions' GPU ns, window submissions' GPU ns, frame spans' ns, frames with a span.
// false: no GPU timer.
bool vk_gpu_split_ns(uint64_t out[4]) {
    if (!gpu_timer_on) return false;
    out[0] = __atomic_load_n(&gpu_total_ns, __ATOMIC_RELAXED);
    out[1] = __atomic_load_n(&gpu_win_ns, __ATOMIC_RELAXED);
    out[2] = __atomic_load_n(&gpu_span_ns, __ATOMIC_RELAXED);
    out[3] = __atomic_load_n(&gpu_frames, __ATOMIC_RELAXED);
    return true;
}
// Frame pacing (pace.c): GPU time so far, the game's submissions and the window image's; -1: no GPU timer.
int64_t pace_gpu_ns(void) {
    uint64_t t[4];
    return vk_gpu_split_ns(t) ? (int64_t)(t[0] + t[1]) : -1;
}
uint64_t vk_cum_wait_ns(void) { return __atomic_load_n(&cum_wait, __ATOMIC_RELAXED); }  // (all vk_wait_seq waits so far)

static Sub *sub(void) {
    Sub *s = &subs[cur_sub];
    if (s->seq != submit_seq + 1) {  // slot reused: its previous submission must be done
        wait_why = "ring slot";
        uint64_t tw = prof ? gfxhost__now_ns() : 0;
        vk_wait_seq(s->seq);
        if (prof) prof_slot_wait += gfxhost__now_ns() - tw;
        cq_resolve_done(s->seq);
        if (s->ts) {  // GPU time of that submission
            uint64_t t[3];
            uint32_t nq = s->ts_win ? 3 : 2;
            if (vkGetQueryPoolResults(g_vk.dev, prof_qp, (uint32_t)cur_sub * 3, nq, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                gpu_timer_add(t, s->ts_skip, s->ts_win);
            s->ts = s->ts_skip = s->ts_win = false;
        }
        rec_reset_pools(cur_sub);  // (its sets went with the submission; the recorder resets in order)
        pthread_mutex_lock(&seq_lock);
        s->main_begun = s->upload_begun = false;
        s->seq = submit_seq + 1;
        pthread_mutex_unlock(&seq_lock);
    }
    return s;
}

static void begin_cb(VkCommandBuffer *cb, bool *begun) {
    if (*begun) return;
    rec_BeginCommandBuffer(*cb);
    pthread_mutex_lock(&seq_lock);
    *begun = true;
    pthread_mutex_unlock(&seq_lock);
}

void gp_mark(VkCommandBuffer cb, const char *fmt, ...);
VkCommandBuffer vk_cmd(void) {
    Sub *s = sub();
    if (!s->main_begun) {
        begin_cb(&s->main, &s->main_begun);
        ss_forget();  // (a new command buffer starts with no state)
        vbm_begin(s->main);
        if (vk_counter_mode() == 2) {  // this slot's timing counter queries (reset outside any render pass)
            CounterQ *q = &cq[cur_sub];
            if (!q->pool) {
                VkQueryPoolCreateInfo qi = VKI(QueryPoolCreateInfo, .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                            .queryCount = CQ_MAX);
                if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &q->pool) != VK_SUCCESS) q->pool = VK_NULL_HANDLE;
            }
            pthread_mutex_lock(&cq_lock);
            q->n = 0;  // (resolved when the slot was freed: sub())
            q->seq = s->seq;
            pthread_mutex_unlock(&cq_lock);
            if (q->pool) rec_CmdResetQueryPool(s->main, q->pool, 0, CQ_MAX);
        }
        gp_mark(s->main, "(submission start)");
        if (prof_qp) {
            rec_CmdResetQueryPool(s->main, prof_qp, (uint32_t)cur_sub * 3, 3);
            // TOP_OF_PIPE, not NONE: NONE is a stage with no work (a driver may map it to no queue/subqueue, as PanVK CSF does,
            // and the timestamp reads 0); TOP_OF_PIPE is the earliest real stage - the timestamp is written when the GPU
            // reaches this command, which is what "start" means here (ALL_COMMANDS would wait for earlier work to finish)
            rec_CmdWriteTimestamp2(s->main, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, prof_qp, (uint32_t)cur_sub * 3);
            s->ts = true;
        }
    }
    if (pass_pending) pass_open(s->main);
    return s->main;
}

// (device.c vk_frame_begin) the window image's submission: its work starts here, after the barrier that waits for the
// image (ALL_COMMANDS: after it, so not while the GPU waits for the image)
void vk_gpu_timer_window_start(void) {
    Sub *s = sub();
    if (!s->ts || s->ts_win) return;
    rec_CmdWriteTimestamp2(s->main, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, prof_qp, (uint32_t)cur_sub * 3 + 2);
    s->ts_win = true;
}

VkCommandBuffer vk_upload_cmd(void) {
    Sub *s = sub();
    if (!s->upload_begun) {
        begin_cb(&s->upload, &s->upload_begun);
        // after everything submitted before it: a submission's commands may start while the previous one's still run,
        // and these copies overwrite what those may read (textures being replaced, vertex cache pages)
        BAR_FULL(s->upload, B_D1A);
    }
    return s->upload;
}


static void ring_retire(void);
uint64_t dec_window_bytes, dec_early_flushes;  // (decoded staging this submission: vk_ring_note_decoded)
bool ring_trim_on(void) {  // NXGLUE_DEBUG_FEATURE=ring_trim (default 1): idle chunks destroyed, decoded bursts submitted early
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:ring_trim");
        on = !e || atoi(e) != 0;
        if (e) LOG("[vk] transient ring: trim and early decoded submits %s (NXGLUE_DEBUG_FEATURE=ring_trim)\n", on ? "on" : "off");
    }
    return on;
}
void vc_flush(void);

// NXGLUE_DEBUG_FEATURE=compute_barrier (default 1): the guest heap's GPU writes made visible to the host. Every dispatch, pass, copy
// and blit already starts with vk_full_barrier, whose first scope is everything before it, so a dispatch's storage and
// image writes reach the later graphics (vertex, index, uniform, sampled), compute and transfer reads in any command
// buffer after it (the NVN backend issues no indirect draws or dispatches). What that leaves out is the host: a fence
// (or the timeline wait) makes device writes available, not visible to the CPU (Vulkan: a memory dependency with
// dstStage HOST and dstAccess HOST_READ is needed). With this, a submission in which a shader stored to the guest heap
// (gmem STG: compute, vertex or fragment) or a copy wrote to it ends with ALL_COMMANDS / MEMORY_WRITE -> HOST /
// HOST_READ: before the CPU reads the results after its wait (the game after its fence, a buffer -> buffer copy's
// memmove after renderer_flush). Idea described in a prose report (no code); designed here.
// =0: no such barrier (as before).
bool sub_host_writes;   // (the submission being recorded: GPU writes into the guest heap)
static bool compute_barrier_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:compute_barrier");
        on = !e || atoi(e) != 0;
        LOG("[vk] guest-heap GPU writes -> host barrier at submission end: %s%s\n", on ? "on" : "off",
            e ? " (NXGLUE_DEBUG_FEATURE=compute_barrier)" : "");
    }
    return on;
}
static void host_barrier(VkCommandBuffer cb) {
    stat_bar[B_D15]++;
    VkMemoryBarrier2 mb = VKI(MemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                           .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT);
    VkDependencyInfo di = VKI(DependencyInfo, .memoryBarrierCount = 1, .pMemoryBarriers = &mb);
    rec_CmdPipelineBarrier2(cb, &di);
}

// ---- NXGLUE_DEBUG_LOG=gpuprof_at=<frame>: GPU time per pass / dispatch / copy of that frame, logged as "[gpuprof]".
// A timestamp (ALL_COMMANDS: after everything before it) at each mark; a row = the work since the previous mark.
bool g_gpuprof_frame;
static VkQueryPool gp_qp;
int exec_gp_n;
char exec_gp_label[512][112];
uint32_t exec_gp_draws[512];
// NXGLUE_DEBUG_TRACE=devlost_trace=1: the last 64 GPU operations, dumped on device loss (with NXGLUE_DEBUG_TEST=sync_submit=1 the
// dump ends with the command list that faulted).
static char dl_ring[64][128];
static unsigned dl_n;
int dl_on = -1;
void dl_note(const char *fmt, ...) {
    if (dl_on < 0) dl_on = gfxhost__getenv("NXGLUE_DEBUG_TRACE:devlost_trace") ? atoi(gfxhost__getenv("NXGLUE_DEBUG_TRACE:devlost_trace")) : 0;
    if (!dl_on) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(dl_ring[dl_n++ & 63], sizeof dl_ring[0], fmt, ap);
    va_end(ap);
}
void vk_dl_note_upload(void *img, uint32_t w, uint32_t h, uint32_t lv) { dl_note("  upload %p %ux%u lv%u", img, w, h, lv); }
void vk_devlost_dump(void) {
    if (!dl_on) return;
    LOG("[vk] last GPU operations before the device loss (oldest first):\n");
    for (unsigned i = dl_n > 64 ? dl_n - 64 : 0; i < dl_n; i++) LOG("[vk]   %s\n", dl_ring[i & 63]);
}
// ---- barrier counters (vk.h B_D*): one per site of the tile audit's section D; cumulative, plain (render thread)
uint64_t stat_bar[B_N];
static const char *const bar_name[B_N] = {"D1a upload-start", "D1b upload-end", "D2 pass-start", "D4a copy", "D4b feedback", "D4c depth-twin",
    "D4d storage-sides", "D4e lrt", "D4f depth-copy-draw", "D5 dispatch", "D6 mirror", "D7 indirect", "D8 stencil-restore", "D9 post-pass",
    "D11 inframe", "D12 ao", "D13 movie", "D15 host", "D16 debug"};
// one "[barriers]" line: the counts since `base` (nonzero only; D3 = the game's own CMD_BARRIER / CMD_WAIT_SYNC, recorded but not executed)
static void bar_line(const char *tag, const uint64_t *base, uint64_t d3) {
    char buf[512];
    size_t n = 0;
    for (int i = 0; i < B_N && n < sizeof buf - 40; i++)
        if (stat_bar[i] != base[i]) n += (size_t)snprintf(buf + n, sizeof buf - n, " %s %llu", bar_name[i], (unsigned long long)(stat_bar[i] - base[i]));
    LOG("[barriers] %s:%s | D3 game barriers/waits (not executed) %llu\n", tag, n ? buf : " none", (unsigned long long)d3);
}
static uint64_t gp_bar0[B_N], gp_d3_0;
void gp_mark(VkCommandBuffer cb, const char *fmt, ...) {
    if (!g_gpuprof_frame || exec_gp_n >= 511) return;
    if (!gp_qp) {
        VkQueryPoolCreateInfo qi = VKI(QueryPoolCreateInfo, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 512);
        if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &gp_qp) != VK_SUCCESS) { g_gpuprof_frame = false; return; }
    }
    if (!exec_gp_n) { rec_CmdResetQueryPool(cb, gp_qp, 0, 512); memcpy(gp_bar0, stat_bar, sizeof gp_bar0); gp_d3_0 = bar_d3(); }
    rec_CmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, gp_qp, (uint32_t)exec_gp_n);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(exec_gp_label[exec_gp_n], sizeof exec_gp_label[0], fmt, ap);
    va_end(ap);
    exec_gp_draws[exec_gp_n] = 0;
    exec_gp_n++;
}
void renderer_flush(void);
void vk_gpuprof_report(void) {
    if (!exec_gp_n) return;
    renderer_flush();
    uint64_t t[512];
    if (vkGetQueryPoolResults(g_vk.dev, gp_qp, 0, (uint32_t)exec_gp_n, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
        double per = g_vk.props.limits.timestampPeriod / 1e6, total = (t[exec_gp_n - 1] - t[0]) * per;
        LOG("[gpuprof] %d marks, %.2f ms first to last (rows: the work after each mark, until the next)\n", exec_gp_n, total);
        bar_line("gpuprof frame", gp_bar0, bar_d3() - gp_d3_0);
        for (int i = 0; i + 1 < exec_gp_n; i++) {
            double ms = (t[i + 1] - t[i]) * per;
            LOG("[gpuprof] %6.3f ms %5.1f%%  %s%s", ms, 100 * ms / (total > 0 ? total : 1), exec_gp_label[i], exec_gp_draws[i] ? "" : "\n");
            if (exec_gp_draws[i]) LOG(", %u draws\n", exec_gp_draws[i]);
        }
    }
    exec_gp_n = 0;
}

// Binary semaphores the next submission waits on (render thread): decoded video frames still being written
// (textures.c vid_sync, a sync_file imported). false: full (the caller waits on the CPU instead).
static VkSemaphore sub_waits[VK_SUBMIT_WAITS];
static uint32_t n_sub_waits;
bool vk_submit_add_wait(VkSemaphore s) {
    if (n_sub_waits == VK_SUBMIT_WAITS) return false;
    sub_waits[n_sub_waits++] = s;
    return true;
}

// Submit the pending work (if any). wait/signal: binary semaphores for presentation (may be null).
void vk_submit_extra(VkSemaphore wait, VkSemaphore signal, VkCommandBuffer extra) {
    (void)extra;
    vk_end_pass_at(0);
    Sub *s = sub();
    if (!s->main_begun && !s->upload_begun && !wait && !signal && !n_sub_waits) return;
    VkCommandBufferSubmitInfo cbs[2];
    int n = 0;
    vc_flush();
    if (ovv_n) ovv_submit();  // (NXGLUE_DEBUG_TEST=overlap_verify: the ranges read in place, hashed again; off: one compare. Before the
                              //  dma-heap clean, so a NXGLUE_DEBUG_TEST=overlap_verify_poke byte restored here is cleaned too)
    vk_dmap_submit();  // (pools on dma-bufs: the pages this submission reads in place cleaned, CPU writes until now)
    vk_texdec_submit_point();  // (NXGLUE_DEBUG_TUNE=texdec_async, textures.c: decoded textures queued so far go into the upload buffer)
    if (s->upload_begun) {
        BAR_FULL(s->upload, B_D1B);  // uploads complete before anything in the main buffer reads them
        rec_EndCommandBuffer(s->upload);
        cbs[n++] = VKI(CommandBufferSubmitInfo, .commandBuffer = s->upload);
    }
    vk_cmd();  // (an empty main buffer still carries the semaphores)
    s->ts_skip = wait != VK_NULL_HANDLE;
    if (s->ts_win && !s->ts_skip) s->ts_win = false;  // (not the window image's after all: counted as game work)
    if (sub_host_writes && compute_barrier_on()) host_barrier(s->main);   // (NXGLUE_DEBUG_FEATURE=compute_barrier)
    sub_host_writes = false;
    GPM(s->main, "(submission end: end copies, then GPU idle and upload buffer until the next submission start)");
    ovv_record_end(s->main);  // (NXGLUE_DEBUG_TEST=overlap_gpucheck: the end copies)
    vk_lrt_record(s->main);  // (linear render targets drawn in this submission: their copies for guest memory)
    if (s->ts) rec_CmdWriteTimestamp2(s->main, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, prof_qp, (uint32_t)cur_sub * 3 + 1);
    rec_EndCommandBuffer(s->main);
    cbs[n++] = VKI(CommandBufferSubmitInfo, .commandBuffer = s->main);
    VkSemaphoreSubmitInfo sig[2] = {{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = g_vk.timeline,
                                     .value = submit_seq + 1, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT},
                                    {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = signal,
                                     .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT}};
    VkSemaphoreSubmitInfo wt[1 + VK_SUBMIT_WAITS];
    uint32_t nw = 0;
    if (wait) wt[nw++] = VKI(SemaphoreSubmitInfo, .semaphore = wait,
                                                 .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
    for (uint32_t i = 0; i < n_sub_waits; i++)  // (decoded video: read from the fragment stage of the upload buffer on)
        wt[nw++] = VKI(SemaphoreSubmitInfo, .semaphore = sub_waits[i],
                                           .stageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT);
    n_sub_waits = 0;
    VkSubmitInfo2 si = VKI(SubmitInfo2, .commandBufferInfoCount = (uint32_t)n, .pCommandBufferInfos = cbs,
                        .signalSemaphoreInfoCount = signal ? 2 : 1, .pSignalSemaphoreInfos = sig,
                        .waitSemaphoreInfoCount = nw, .pWaitSemaphoreInfos = wt);
    dl_note("submit %llu", (unsigned long long)submit_seq + 1);
    rec_QueueSubmit2(&si, submit_seq + 1);  // (the recorder: in order with the commands; its vkQueueSubmit2 time is in RecStats)
    pthread_mutex_lock(&seq_lock);
    submit_seq++;
    cur_sub = (cur_sub + 1) % SUBS;
    pthread_mutex_unlock(&seq_lock);
    passes_in_sub = 0;
    dec_window_bytes = 0;
    stat_flushes++;
    cum_submits++;
    gmir_writeback();  // (the readbacks already done)
    vk_lrt_writeback();  // (linear render targets drawn, likewise)
    ring_retire();
    vk_collect_dead();
    if (signal) gc_frame();  // (a present: once a frame)
}

void renderer_submit(void) { vk_submit_extra(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE); }

static uint64_t group_prev, group_cur;  // (seq_lock; overlap_defer_group) the previous wait group's newest fence, this one's
static _Atomic bool group_new;          // the game queued a list since its last SyncWait (renderer_fence_group)
_Atomic uint64_t told_seq;       // the newest submission a SyncWait has returned for (done or not: NXGLUE_DEBUG_TEST=overlap_verify)
void renderer_fence_group(void) { atomic_store_explicit(&group_new, true, memory_order_relaxed); }
// NXGLUE_DEBUG_FEATURE=overlap_group=1: the fence waits are deferred by wait group (overlap_defer_group), =0: by fence
// (overlap_defer). Default (device fact overlap_group_default): by group on every driver but libmali (Turnip,
// PanVK, RADV and other desktop drivers), by fence on libmali: its default safety 7 reads pools in place, and a game
// with two fences a frame is kept safe there only by its second wait landing on the frame just queued.
unsigned ovs_flags(void);
static bool overlap_group_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:overlap_group");
        on = e ? atoi(e) != 0 : g_vk.dq.overlap_group_default;
        if (overlap_on()) LOG("[vk] GPU overlap: fence waits deferred by %s (NXGLUE_DEBUG_FEATURE=overlap_group%s%s)\n", on ? "wait group" : "fence",
                              e ? "=" : ": default, ", e ? e : on ? "device default, every driver but libmali" : "device default, libmali reads pools in place");
    }
    return on;
}
static void overlap_clear(void) {  // (a full wait was made: everything queued so far is done)
    pthread_mutex_lock(&seq_lock);
    deferred_seq = 0;
    group_prev = group_cur = 0;
    pthread_mutex_unlock(&seq_lock);
}

void renderer_events_done(void);
void renderer_flush(void) {
    renderer_submit();
    if (!wait_why) wait_why = "flush";
    vk_wait_seq(submit_seq);
    overlap_clear();
    gmir_writeback();  // (what the GPU stored, in guest memory: a buffer copy reads it next)
    vk_lrt_writeback();  // (linear render targets drawn, likewise)
    renderer_events_done();
}

// The latest submission the driver has (rqueue.h): with the recorder, behind renderer_issued_seq until it catches up.
uint64_t renderer_submit_seq(void) { return rec_submitted(); }

// The latest submission this backend queued (rqueue.c: an item's work ends with it; renderer_wait_seq waits for the
// recorder to hand it to the driver, then for the GPU)
uint64_t renderer_issued_seq(void) {
    pthread_mutex_lock(&seq_lock);
    uint64_t s = submit_seq;
    pthread_mutex_unlock(&seq_lock);
    return s;
}

void renderer_sync(void) {
    pthread_mutex_lock(&seq_lock);
    uint64_t s = submit_seq;
    pthread_mutex_unlock(&seq_lock);
    wait_why = "QueueFinish / sync all";
    vk_wait_seq(s);
    overlap_clear();
    gmir_writeback();
    vk_lrt_writeback();
    renderer_events_done();
}

// (overlap) The game's SyncWait on submission seq: done is the latest complete submission, *deferred the one a previous
// call returned early for (0: none). Returns the submission to wait for now (0: none); updates *deferred. A fence
// that is complete is never waited for; a newer fence than the deferred one waits for the deferred one and takes its
// place; the deferred fence itself, or an older one, is waited for. (tools/test_vulkan_overlap.py)
static uint64_t overlap_defer(uint64_t seq, uint64_t done, uint64_t *deferred) {
    uint64_t prev = *deferred;
    if (seq <= done) {  // complete (in order: a deferred one no newer than it is complete too)
        if (seq >= prev) *deferred = 0;
        return 0;
    }
    if (seq > prev) {  // a newer fence: the deferred one is waited for now, this one at the next call
        *deferred = seq;
        return prev > done ? prev : 0;
    }
    if (seq == prev) *deferred = 0;  // the deferred fence again, or an older one: a real wait on it
    return seq;
}

// (overlap, wait groups) overlap_defer takes one fence late, which is one frame late only for a game with one fence a
// frame. A game that waits on two fences back to back (one game: the previous frame's main list, then this frame's
// first list, with nothing queued between the two waits) has the second wait land on the first one's submission - the
// frame it has just queued: CPU and GPU in series again (research fence-overlap-20261117). Here the unit is the wait
// group: the SyncWaits the game makes with no SubmitCommands between them. A fence newer than the previous group's
// newest waits for that one (the group before: one frame late for every fence of the group); the previous group's
// newest fence itself, or an older one, is waited for; a complete fence never. newgroup: the game queued a list since
// its last SyncWait. With one fence a frame every wait is its own group: overlap_defer's rule exactly.
static uint64_t overlap_defer_group(uint64_t seq, uint64_t done, int newgroup, uint64_t *prev, uint64_t *cur) {
    if (newgroup) {
        if (*cur) *prev = *cur;
        *cur = 0;
    }
    if (seq > *cur) *cur = seq;
    if (seq <= done) return 0;
    if (seq <= *prev) return seq;
    return *prev > done ? *prev : 0;
}

uint64_t renderer_fence_seq(void) {
    pthread_mutex_lock(&seq_lock);
    Sub *s = &subs[cur_sub];
    // A reused slot still has its old begun flags until sub() prepares it. An empty queue fence must refer to
    // the last submission, not a future value that submit's empty-work fast path will never signal.
    bool pending = s->seq == submit_seq + 1 && (s->main_begun || s->upload_begun);
    uint64_t q = submit_seq + (pending ? 1 : 0);
    pthread_mutex_unlock(&seq_lock);
    return q;
}

void renderer_events_done(void);          // (GPU-signalled events whose submission is done, into guest memory: below)
bool heap_noncoherent(void);       // (the heap's import is cached without HOST_COHERENT: below, with the snapshots)
void gw_inval_done(uint64_t done);  // (the GPU's writes into the heap, invalidated in the CPU's caches once done)
void renderer_wait_seq(uint64_t seq) {
    if (!seq) return;
    pthread_mutex_lock(&seq_lock);
    uint64_t s = submit_seq;
    pthread_mutex_unlock(&seq_lock);
    wait_why = seq > s ? "SyncWait (fence not submitted yet)" : "SyncWait";
    if (seq > s) seq = s;  // not queued yet (other thread): everything queued so far (vk_wait_seq: the recorder, then the GPU)
    if (overlap_on()) {  // (see deferred_seq) wait for the fence deferred last time, defer this one
        uint64_t done = vk_completed_seq();  // (the timeline's value: a submission the recorder hasn't made yet isn't done)
        bool grp = overlap_group_on(), ng = atomic_exchange_explicit(&group_new, false, memory_order_relaxed);
        pthread_mutex_lock(&seq_lock);
        uint64_t w = grp ? overlap_defer_group(seq, done, ng, &group_prev, &group_cur) : overlap_defer(seq, done, &deferred_seq);
        pthread_mutex_unlock(&seq_lock);
        if (seq > atomic_load_explicit(&told_seq, memory_order_relaxed)) atomic_store_explicit(&told_seq, seq, memory_order_relaxed);
        if (!w) {
            __atomic_fetch_add(&stat_deferred, 1, __ATOMIC_RELAXED);  // (the game thread; stats read on the render thread)
            wait_why = NULL;
            cq_resolve_done(done);  // (the game reads its timing counters now: what is complete so far)
            gw_inval_done(done);
            vk_lrt_writeback();  // (linear render targets the submissions done so far drew: the game reads them now)
            if (ovs_flags() & OVS_DEFER_WB) gmir_writeback();  // (what the GPU stored in the submissions done so far: the
                                                               //  game reads it now, as after a real wait)
            renderer_events_done();
            return;
        }
        seq = w;
    }
    vk_wait_seq(seq);
    if (!overlap_on() && seq > atomic_load_explicit(&told_seq, memory_order_relaxed)) atomic_store_explicit(&told_seq, seq, memory_order_relaxed);
    gw_inval_finished();  // (non-coherent heap: the GPU's writes the game may read now)
    gmir_writeback();  // (what the GPU stored, in guest memory before the game reads it)
    vk_lrt_writeback();  // (linear render targets drawn, likewise)
    renderer_events_done();
}

// ---- read-once results under the overlap (tests/capture/overlap.sh --raw; the bug class of totk-pc-recomp PR #1275,
// from its description, no code taken). With the overlap a SyncWait returns before the GPU has finished the
// submission it names. Data the game reads every frame is then one frame old (the overlap's contract). A result read
// once - a GPU store the game invalidates and reads right after its frame wait (a pick, a probe, a count made by
// compute) - would be the previous frame's for good. So the GPU's writes into guest memory are noted per submission
// at recording (the storage ranges of storing shaders, buffer clears on the GPU: orw_note), and the game's
// nvnMemoryPoolInvalidateMappedRange / nvnBufferInvalidateMappedRange on a range one of them overlaps, in a submission
// the game was told is done but which isn't, waits for that submission (and its writebacks), as a real SyncWait would
// have. It does not wait when the same range was invalidated within the last ORW_WINDOW submissions: read every frame,
// kept one frame old. The ring keeps the newest ORW_N writes; an older one is no longer seen (no wait: as before).
// NXGLUE_DEBUG_FEATURE=overlap_readonce=0: no notes, no waits. The overlap off: nothing (the game's waits are real).
#define ORW_N 256
#define ORI_N 64
#define ORW_WINDOW 64
typedef struct { uint64_t lo, hi, seq; } OrwRange;
static OrwRange orw[ORW_N], ori[ORI_N];  // (orw_lock) the GPU's writes (a ring), the game's recent invalidates
static int orw_head, ori_head;
static pthread_mutex_t orw_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int orw_state = -1;  // -1 not decided yet, 0 off, 1 on
static uint64_t stat_readonce_waits;
static bool orw_on(void) {
    int s = atomic_load_explicit(&orw_state, memory_order_relaxed);
    if (s < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:overlap_readonce");
        s = overlap_on() && (!e || atoi(e) != 0);
        int u = -1;
        if (atomic_compare_exchange_strong(&orw_state, &u, s) && overlap_on())
            LOG("[vk] GPU overlap: results read once after a fence wait %s (NXGLUE_DEBUG_FEATURE=overlap_readonce%s)\n",
                s ? "wait for their submission at the game's invalidate" : "are one frame old", e ? "=0" : ": default");
    }
    return s > 0;
}
// (recording) the GPU writes guest memory [lo, hi) in the pending submission
void orw_note(uint64_t lo, uint64_t hi) {
    if (lo >= hi || !orw_on()) return;
    uint64_t seq = vk_pending_seq();
    pthread_mutex_lock(&orw_lock);
    int k = -1;
    for (int i = 0; i < 8 && k < 0; i++) {  // (the same range again, as every frame: one entry)
        int j = (orw_head - 1 - i + ORW_N) % ORW_N;
        if (orw[j].lo == lo && orw[j].hi == hi) k = j;
    }
    if (k < 0) {
        k = orw_head, orw_head = (orw_head + 1) % ORW_N;
        // (a plain compare: the ring turned over within ORW_WINDOW submissions, so a write that may still be pending is gone)
        if (orw[k].seq && orw[k].seq + ORW_WINDOW > seq) gfxhost__lim_hit(GFXHOST_LIM_ORW, "overlap watch ring (ORW_N 256): a recent GPU write dropped, its read-once wait may be lost");
        orw[k].lo = lo, orw[k].hi = hi;
    }
    orw[k].seq = seq;
    pthread_mutex_unlock(&orw_lock);
}
// (the game's thread) nvnMemoryPoolInvalidateMappedRange / nvnBufferInvalidateMappedRange: the CPU reads [addr, addr + size)
void backend_pool_invalidate(uint64_t addr, uint64_t size) {
    if (!size || !orw_on()) return;
    uint64_t told = atomic_load_explicit(&told_seq, memory_order_relaxed), hi = addr + size, need = 0;
    VkDone d = vk_done_begin();
    if (vk_done(&d, told)) return;  // (everything the game was told is done is done; else d.v is the driver's value)
    uint64_t done = d.v;
    bool every = false;
    pthread_mutex_lock(&orw_lock);
    for (int i = 0; i < ORW_N; i++)
        if (orw[i].seq > done && orw[i].seq <= told && orw[i].seq > need && orw[i].lo < hi && addr < orw[i].hi) need = orw[i].seq;
    int k = -1;
    for (int i = 0; i < ORI_N && k < 0; i++)
        if (ori[i].lo == addr && ori[i].hi == hi) k = i;
    if (k >= 0) every = ori[k].seq + ORW_WINDOW > told;
    else {
        k = ori_head, ori_head = (ori_head + 1) % ORI_N;
        if (ori[k].seq && ori[k].seq + ORW_WINDOW > told) gfxhost__lim_hit(GFXHOST_LIM_ORI, "overlap watch invalidates (ORI_N 64): one inside the window dropped");
        ori[k].lo = addr, ori[k].hi = hi;
    }
    ori[k].seq = told;
    pthread_mutex_unlock(&orw_lock);
    if (!need || every) return;
    uint64_t n = __atomic_add_fetch(&stat_readonce_waits, 1, __ATOMIC_RELAXED);
    if (n <= 4 || (n & 1023) == 0)
        LOG("[vk] GPU overlap: %llx + %llu read once after a fence wait: waiting for submission %llu (done %llu; %llu such waits)\n",
            (unsigned long long)addr, (unsigned long long)size, (unsigned long long)need, (unsigned long long)done, (unsigned long long)n);
    wait_why = "InvalidateMappedRange (a result read once, overlap)";
    vk_wait_seq(need);
    gw_inval_finished();
    gmir_writeback();
    vk_lrt_writeback();
    renderer_events_done();
}

// ---- GPU-signalled events (nvnCommandBufferSignalEvent; tests/capture/overlap.sh --event). The GPU writes (or adds)
// an event's value when it reaches the command, and the game polls it (nvnEventGetValue) or reads the memory after a
// fence wait. The command was dropped: the value never changed. Now each signal is noted with its submission at
// recording, and the value goes into guest memory once that submission is done: at the game's fence waits (with the
// overlap, only what is complete: one frame old, its contract), its flushes and finishes, and at every
// nvnEventGetValue, so a game that spins on an event sees it land. The bottom-of-pipe point is taken for every
// location (a top-of-pipe signal lands later than on the console, never earlier). Full: the oldest lands at once.
#define EVS_N 1024
static struct { uint64_t addr, seq; uint32_t value, add; } evs[EVS_N];
static int evs_n;
static pthread_mutex_t evs_lock = PTHREAD_MUTEX_INITIALIZER;
static void ev_land(int i) {
    uint32_t *m = (uint32_t *)(uintptr_t)evs[i].addr;
    *m = evs[i].add ? *m + evs[i].value : evs[i].value;
}
void renderer_events_done(void) {
    if (!__atomic_load_n(&evs_n, __ATOMIC_RELAXED)) return;
    VkDone d = vk_done_begin();
    pthread_mutex_lock(&evs_lock);
    int o = 0;
    for (int i = 0; i < evs_n; i++)  // (recording order: a later signal of an event lands after an earlier one)
        if (o == 0 && vk_done(&d, evs[i].seq)) ev_land(i);
        else evs[o++] = evs[i];
    __atomic_store_n(&evs_n, o, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&evs_lock);
}
static void ev_note(uint64_t ev, uint32_t mode, uint32_t value) {  // (recording) mode 0 WRITE, 1 ADD
    uint64_t addr = ev ? *(const uint64_t *)(uintptr_t)ev : 0;
    if (!addr) return;
    pthread_mutex_lock(&evs_lock);
    if (evs_n == EVS_N) {  // (not seen: 1024 signals pending)
        static int logged;
        if (!logged++) LOG("[vk] events: %d GPU signals pending, the oldest lands before its submission is done\n", EVS_N);
        ev_land(0);
        memmove(&evs[0], &evs[1], (EVS_N - 1) * sizeof evs[0]);
        evs_n--;
    }
    evs[evs_n].addr = addr, evs[evs_n].seq = vk_pending_seq(), evs[evs_n].value = value, evs[evs_n].add = mode == 1;
    __atomic_store_n(&evs_n, evs_n + 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&evs_lock);
    static bool logged;
    if (!logged) { logged = true; LOG("[vk] events: GPU signals land in guest memory once their submission is done\n"); }
}

// A descriptor set for the pending submission (record.c: the slot's pools, allocated in batches per layout). With
// the recorder on it is a stand-in, to be written and bound through rec_* only, and only for this submission.
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout layout) {
    sub();
    return rec_alloc_set(cur_sub, layout);
}

// ================================================================== transient memory ring
// 64 MB host-visible chunks (device-local when the GPU exposes resizable BAR); a chunk is reused once every
// submission that allocated from it has completed. Without resizable BAR the device-local host-visible memory is a
// small window (256 MB on a GTX 1060): once it's full, later chunks go to system memory (issue #45: it stopped the
// game with "out of device memory").
// Chunks past the first two (and any larger than CHUNK_SIZE) are destroyed once idle for RING_IDLE_NS (ring_retire):
// a load burst - decoded block textures stage 4-8x their guest size - no longer keeps its chunks for the life of the
// process. NXGLUE_DEBUG_FEATURE=ring_trim=0: never destroyed, and no early submit for decoded bursts (vk_ring_note_decoded): as before.
#define RING_KEEP 2
// NXGLUE_DEBUG_TUNE=ring_keep=<n> (a profile value, 1 .. 64; default 2): chunks kept for the life of the process; past 2 they
// are created at the executor's start (vk_exec_init), so a game whose draw data needs n chunks in gameplay no longer
// makes (and, 5 s idle, destroys) them on the translating thread ("[rings] transient ... grow").
static int ring_keep = RING_KEEP;
#define RING_IDLE_NS (5ull * 1000000000ull)
typedef struct { VkBuffer buf; VmaAllocation mem; uint8_t *ptr; uint64_t size, used, seq, idle_ns; } Chunk;
static Chunk *chunks;
static int nchunks, active = -1;
static int ring_peak;          // the most chunks alive at once (logged as it grows past RING_KEEP, and in the stats)
static uint64_t ring_bytes, ring_peak_bytes;

static int new_chunk(uint64_t size) {
    chunks = realloc(chunks, (nchunks + 1) * sizeof *chunks);
    Chunk *c = &chunks[nchunks];
    memset(c, 0, sizeof *c);
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = size,
                             .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                  .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    static bool sysmem;  // (the device-local window ran out: system memory from then on)
    // Without resizable BAR the device-local host-visible window is ~256 MB, shared with other programs and the driver:
    // two 64 MB chunks took 128 of its 132 MB in use while its budget fell to 81 MB (RTX 3080 Ti), and a GTX 1060 ran
    // out (issue #45). A chunk goes there only while the window's use stays under half its budget; past that, system
    // memory (~1 ms more GPU time a frame on a 3080 Ti at 1x). The first chunks, which most frames use, stay fast.
    // NXGLUE_DEBUG_FEATURE=ring_bar=1: no budget check.
    bool spill = false;
    if (!sysmem && !gfxhost__env_on("NXGLUE_DEBUG_FEATURE:ring_bar", 0)) {
        uint32_t type;
        if (vmaFindMemoryTypeIndexForBufferInfo(g_vk.vma, &bi, &ai, &type) == VK_SUCCESS) {
            const VkPhysicalDeviceMemoryProperties *mp;
            vmaGetMemoryProperties(g_vk.vma, &mp);
            uint32_t heap = mp->memoryTypes[type].heapIndex;
            VmaBudget bud[VK_MAX_MEMORY_HEAPS];
            vmaGetHeapBudgets(g_vk.vma, bud);
            spill = (mp->memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
                    bud[heap].usage + size > bud[heap].budget / 2;
            static bool logged;
            if (spill && !logged) {
                logged = true;
                LOG("[vk] transient ring: device-local window %llu of %llu MB budget in use: new chunks in system memory\n",
                    (unsigned long long)(bud[heap].usage >> 20), (unsigned long long)(bud[heap].budget >> 20));
            }
        }
    }
    if (sysmem || spill || gfxhost__env_on("NXGLUE_DEBUG_TEST:ring_sysmem", 0)) ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;  // (test: a GPU without resizable BAR)
    VmaAllocationInfo info;
    VkResult r = vmaCreateBuffer(g_vk.vma, &bi, &ai, &c->buf, &c->mem, &info);
    bool moved = false;
    // (a driver may report the full window as out of host memory too; if memory is really gone, the retry fails as well)
    if ((r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY) && ai.usage != VMA_MEMORY_USAGE_AUTO_PREFER_HOST) {
        LOG("[vk] transient ring: device-local memory full after %d chunks, system memory from now on\n", nchunks);
        vk_log_memory("ring chunk failed");
        sysmem = moved = true;
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        r = vmaCreateBuffer(g_vk.vma, &bi, &ai, &c->buf, &c->mem, &info);
    }
    if (r != VK_SUCCESS) {  // (system memory too: vk_transient waits for a chunk to come free instead - issue #45)
        LOG("[vk] transient ring: no memory for chunk %d (%llu MB, error %d)\n", nchunks, (unsigned long long)(size >> 20), r);
        vk_log_memory("ring chunk failed");
        return -1;
    }
    c->ptr = info.pMappedData;
    c->size = size;
    gfxhost__memtrace_note("transient ring chunk", size, (int)info.memoryType);
    ring_bytes += size;
    if (ring_bytes > ring_peak_bytes) ring_peak_bytes = ring_bytes;
    if (nchunks + 1 > ring_peak) {
        ring_peak = nchunks + 1;
        if (ring_peak > ring_keep) LOG("[vk] transient ring: peak %d chunks (%llu MB)\n", ring_peak, (unsigned long long)(ring_peak_bytes >> 20));
    }
    static bool spilled;  // (the first chunk in system memory: logged too)
    if (!nchunks || moved || (spill && !spilled)) {  // where the ring lives: device-local (resizable BAR) or system memory read across PCIe
        if (spill) spilled = true;
        VkMemoryPropertyFlags f;
        vmaGetMemoryTypeProperties(g_vk.vma, info.memoryType, &f);
        LOG("[vk] transient ring: memory type %u (%s%s%s)\n", info.memoryType, f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "device-local " : "system memory ",
            f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ? "host-visible " : "", f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "cached" : "");
    }
    return nchunks++;
}

// (each submission) chunks are recycled lazily in vk_transient; idle ones past RING_KEEP are destroyed here, at most
// one check a second. A chunk is idle from the time vk_transient left it; it may go once every submission that
// allocated from it has completed (the same rule as its reuse), and never while it is the active one.
static void ring_retire(void) {
    static uint64_t last_check, trimmed, trimmed_bytes;
    if (nchunks <= ring_keep || !ring_trim_on()) return;
    uint64_t now = gfxhost__now_ns();
    if (now - last_check < 1000000000ull) return;
    last_check = now;
    uint64_t done = vk_completed_seq();
    int n0 = nchunks;
    for (int i = nchunks - 1; i >= 0; i--) {
        Chunk *c = &chunks[i];
        if ((i < ring_keep && c->size <= CHUNK_SIZE) || i == active || c->seq > done || now - c->idle_ns < RING_IDLE_NS) continue;
        vmaDestroyBuffer(g_vk.vma, c->buf, c->mem);
        ring_bytes -= c->size;
        trimmed++, trimmed_bytes += c->size;
        int last = nchunks - 1;
        if (i != last) { chunks[i] = chunks[last]; if (active == last) active = i; }
        nchunks--;
    }
    if (nchunks != n0) {
        static int nlog;
        if (nlog++ < 20) LOG("[vk] transient ring: %d idle chunks destroyed, %d left (%llu MB); %llu destroyed since start (%llu MB)\n",
                             n0 - nchunks, nchunks, (unsigned long long)(ring_bytes >> 20), (unsigned long long)trimmed,
                             (unsigned long long)(trimmed_bytes >> 20));
    }
}

void vk_ring_note_decoded(uint64_t bytes) { dec_window_bytes += bytes; }

VkSpan vk_transient(uint64_t size, uint64_t align) {
    if (align < 16) align = 16;
    uint64_t pending = vk_pending_seq();
    if (active >= 0) {
        Chunk *c = &chunks[active];
        uint64_t off = (c->used + align - 1) & ~(align - 1);
        if (off + size <= c->size) {
            c->used = off + size;
            c->seq = pending;
            stat_upload_bytes += size;
            return (VkSpan){c->buf, off, c->ptr + off};
        }
    }
    VkDone d = vk_done_begin();
    if (active >= 0) chunks[active].idle_ns = gfxhost__now_ns();  // (left: idle from now, ring_retire)
    int pick = -1;
    for (int i = 0; i < nchunks; i++)
        if (i != active && chunks[i].size >= size && vk_done(&d, chunks[i].seq)) { pick = i; break; }
    if (pick < 0) {
        uint64_t g0 = gfxhost__now_ns();
        bool past = nchunks >= ring_keep;  // (grows past its kept size: counted)
        pick = new_chunk(size > CHUNK_SIZE ? size : CHUNK_SIZE);
        if (pick >= 0 && past) gfxhost__ring_grow(GFXHOST_RING_TRANSIENT, gfxhost__now_ns() - g0);
        gfxhost__ring_use(GFXHOST_RING_TRANSIENT, (uint64_t)nchunks);
    }
    if (pick < 0) {
        uint64_t w0 = gfxhost__now_ns();  // no memory for another chunk (a GTX 1060 with 6 GB: issue #45): wait for the work already submitted,
        // which frees the chunks only it used, and take one of those (the recording in progress keeps its own)
        vk_wait_seq(submit_seq);
        d = vk_done_begin();
        for (int i = 0; i < nchunks; i++)
            if (i != active && chunks[i].size >= size && vk_done(&d, chunks[i].seq)) { pick = i; break; }
        gfxhost__ring_full(GFXHOST_RING_TRANSIENT, gfxhost__now_ns() - w0);
        if (pick < 0) FATAL("the graphics card ran out of memory for uploads (%llu MB needed, %d chunks in use)\n",
                            (unsigned long long)(size >> 20), nchunks);
        static int nlog;
        if (nlog++ < 5) LOG("[vk] transient ring: reused chunk %d after waiting for the GPU\n", pick);
    }
    active = pick;
    chunks[pick].used = size;
    chunks[pick].seq = pending;
    stat_upload_bytes += size;
    return (VkSpan){chunks[pick].buf, 0, chunks[pick].ptr};
}

// GPU -> CPU copies: the ring is write-combined (often device-local over the BAR), where CPU reads crawl (a
// 1280x720 screenshot took 7 s). Readbacks use one host-cached buffer instead. Every user waits for the GPU and
// reads the data before the next readback (render thread), so a single grow-only buffer suffices.
// The buffer is host-cached, and need not be HOST_COHERENT (libmali: its only cached type is not). So after the wait
// and before the CPU reads, vk_readback_sync drops the CPU cache lines of the range (they may be older than the GPU
// copy: 16-pixel dashes in shots, stale texels in a texture -> buffer copy); a user that writes into the buffer
// (the window shot, in place) ends with vk_readback_wrote, so no dirty line is written back over a later copy.
// Both do nothing on a coherent type.
static VmaAllocation readback_mem;
void vk_readback_sync(uint64_t size) { if (readback_mem && size) vmaInvalidateAllocation(g_vk.vma, readback_mem, 0, size); }
void vk_readback_wrote(uint64_t size) { if (readback_mem && size) vmaFlushAllocation(g_vk.vma, readback_mem, 0, size); }
VkSpan vk_readback(uint64_t size) {
    static VkBuffer buf;
    static VmaAllocation mem;
    static uint8_t *ptr;
    static uint64_t cap;
    if (size > cap) {
        if (buf) { vk_wait_seq(submit_seq); readback_mem = NULL; vmaDestroyBuffer(g_vk.vma, buf, mem); }
        cap = (size + (16 << 20) - 1) & ~((16ull << 20) - 1);
        VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = cap, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &buf, &mem, &info));
        ptr = info.pMappedData;
        readback_mem = mem;
    }
    return (VkSpan){buf, 0, ptr};
}

VkSpan vk_transient_copy(const void *data, uint64_t size, uint64_t align) {
    VkSpan s = vk_transient(size ? size : 16, align);
    if (size) memcpy(s.ptr, data, size);
    return s;
}

VkSpan copy_dedupe(int slot, const void *data, uint64_t size, uint64_t align) {
    static struct { uint64_t seq, size; uint8_t data[0x800]; VkSpan span; } last[DEDUPE_SLOTS];
    uint64_t seq = vk_pending_seq();
    if (size > sizeof last[0].data) return vk_transient_copy(data, size, align);
    if (last[slot].seq == seq && last[slot].size == size && !memcmp(last[slot].data, data, size)) return last[slot].span;
    VkSpan s = vk_transient_copy(data, size, align);
    last[slot].seq = seq; last[slot].size = size; memcpy(last[slot].data, data, size); last[slot].span = s;
    return s;
}

uint64_t dmap_ubo_seq;  // (the last submission a uniform buffer was read in place in: NXGLUE_DEBUG_TUNE=pool_dmaheap_ubo)
// Guest memory copied once per submission: draws binding the same range share the copy.
#define GCOPY_TAB 4096
static struct { uint64_t addr, size, total, seq; VkSpan span; uint64_t scanned; } gcopy[GCOPY_TAB];  // (scanned: heap size then, 0 not)
uint64_t gcopy_gen;  // bumped to drop every shared copy (guest memory written mid-list)
static void guest_copy_flush(void) { gcopy_gen++; }
// scan: (lazy heap chunks, a uniform buffer of a shader with global memory) the range is also scanned for heap
// pointers (gc_scan_pointers), once per shared copy: its contents can't change while the copy is shared (again if the
// heap grew since: pointers past its end were passed over).
bool gc_scan_needed(void);
uint64_t prof_scan_calls, prof_scan_bytes, prof_scan_skipped;  // (VK_PROF, lazy chunks) pointer scans
// total > size: the copy is total bytes long, the guest's size bytes and then zeros (a uniform buffer bound shorter than
// its shader reads: cbuf_info; cls: its prof_cbpad_bytes counter). Shared like any other copy, keyed by both lengths.
VkSpan guest_copy_pad(uint64_t addr, uint64_t size, uint64_t total, bool scan, int cls) {
    if (total < size) total = size;
    if (gfxhost__gml()) gfxhost__gml_scan((const void *)(uintptr_t)addr, size);  // (NXGLUE_DEBUG_LOG=log_guest_mem)
    uint64_t seq = vk_pending_seq() + (gcopy_gen << 40), h = (addr * 0x9E3779B97F4A7C15ull) ^ (size * 0xC2B2AE3D27D4EB4Full) ^ (total << 17);
    uint32_t slot = (uint32_t)(h ^ (h >> 32)) & (GCOPY_TAB - 1);
    bool hit = gcopy[slot].seq == seq && gcopy[slot].addr == addr && gcopy[slot].size == size && gcopy[slot].total == total;
    uint64_t heap = 0;
    if (scan) {
        heap = gmem_heap_size();
        if ((!hit || gcopy[slot].scanned != heap) && gc_scan_needed()) gc_scan_pointers((const uint32_t *)(uintptr_t)addr, size);
        else prof_scan_skipped++;
    }
    if (hit) {
        if (scan) gcopy[slot].scanned = heap;
        return gcopy[slot].span;
    }
    if (gcopy[slot].seq == seq) gfxhost__lim_count(GFXHOST_LIM_GCOPY);  // (another range of this submission in the slot: it copies again)
    VkSpan s;
    if (total > size) {
        s = vk_transient(total, 256);
        memcpy(s.ptr, (const void *)(uintptr_t)addr, size);
        memset((uint8_t *)s.ptr + size, 0, total - size);
        prof_cbpad_bytes[cls & 1] += total - size;
    } else s = vk_transient_copy((const void *)(uintptr_t)addr, size, 256);
    gcopy[slot].addr = addr; gcopy[slot].size = size; gcopy[slot].total = total; gcopy[slot].seq = seq; gcopy[slot].span = s;
    gcopy[slot].scanned = heap;
    return s;
}
VkSpan guest_copy_ex(uint64_t addr, uint64_t size, bool scan) { return guest_copy_pad(addr, size, size, scan, 0); }

// ================================================================== worker threads (shader / pipeline builds)
// First-use compiles run off the render thread; draws needing them are skipped until ready (as on Metal).
// NXGLUE_DEBUG_FEATURE=sync_shaders=1 builds on first use, blocking (deterministic tests).
// Two lanes (joblane.h): the builds draws asked for or were skipped for go ahead of prepare / replay jobs, and the
// one a bake draw waits for goes first (pool_urge).
typedef LaneJob Job;
static JobLanes jobs;  // (under jobs_lock)
static pthread_mutex_t jobs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jobs_cond = PTHREAD_COND_INITIALIZER;
static pthread_cond_t burst_cond = PTHREAD_COND_INITIALIZER;  // (burst workers: they wait for critical jobs only)
static int n_burst;  // (burst workers started; NXGLUE_DEBUG_FEATURE=burst_workers)

uint64_t gfxhost__core_draws(void);
uint64_t gfxhost__core_draws(void) { return cum_draws; }  // (device.c: an owner's frame records)

// (an owned core: the threads are kept and joined by gfxhost__exec_join, after every queued job ran)
static pthread_t pool_threads[32], translator_thread;
static int n_pool_threads;
static bool have_translator, workers_leave, translator_leave;  // (under jobs_lock / tjobs_lock)
static PoolQuit jobs_quit = PQ_INIT, tjobs_quit = PQ_INIT;  // (poolquit.h: backend_quit; under jobs_lock / tjobs_lock)
static __thread uint8_t t_pool_role;  // (1: a build worker, 2: the translator: gfxhost__exec_quit from inside a job)
// The install-time preparation (gfxhost_prepare_run, the setup's "Preparing graphics" step: no game runs yet) uses
// cpu_count - 1 builders: install workers join the pool while install_on and leave when it ends, so the game's own
// pool is the usual one afterwards. (under jobs_lock)
static bool install_on;
static int n_install;  // (install workers alive)
#define WORKER_BURST ((void *)1)
#define WORKER_INSTALL ((void *)2)
static void *worker(void *a) {
    gfxhost__thread_name(a == WORKER_INSTALL ? "nvnh-wrk-inst" : "nvnh-wrk");
    bool burst = a == WORKER_BURST;  // (a burst worker: critical jobs only, asleep while that lane is empty)
    bool inst = a == WORKER_INSTALL;
    gfxhost__hud_sys_note_lib_thread();
    gfxhost__thread_hint(GFXHOST_THREAD_DEFAULT_CORE, 0);  // (not the big cores of the thread that started it: platform.h)
    t_pool_role = 1;
    for (bool ran = false;; ran = true) {
        pthread_mutex_lock(&jobs_lock);
        if (ran) pq_done(&jobs_quit);
        if (inst && !install_on) { n_install--; pthread_mutex_unlock(&jobs_lock); return NULL; }  // (the install step ended)
        Job *j = NULL;
        while (!pq_stopped(&jobs_quit) && !(inst && !install_on) && !(j = jl_pop(&jobs, burst)) && !workers_leave)
            pthread_cond_wait(burst ? &burst_cond : &jobs_cond, &jobs_lock);
        if (!j && inst) n_install--;
        if (!j) { pthread_mutex_unlock(&jobs_lock); return NULL; }  // (workers_leave, nothing queued; or quitting)
        pq_take(&jobs_quit);
        pthread_mutex_unlock(&jobs_lock);
        j->fn(j->arg);
        free(j);
    }
    return NULL;
}

static bool sync_shaders(void) {
    static int v = -1;
    if (v < 0) v = gfxhost__env_on("NXGLUE_DEBUG_FEATURE:sync_shaders", 0);
    return v;
}

// Shader translation: one dedicated thread (the translator isn't re-entrant - translate.c's RSC2 string ring - and
// translating on the game thread cost up to ~90 ms per frame on entering an area). Compiles go on to the workers.
pthread_mutex_t translate_lock = PTHREAD_MUTEX_INITIALIZER;  // (compute shaders translate on the game thread)
static JobLanes tjobs;  // (the critical lane only; under tjobs_lock)
static pthread_mutex_t tjobs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tjobs_cond = PTHREAD_COND_INITIALIZER;
static void *translator(void *a) {
    gfxhost__thread_name("nvnh-shtrans");
    (void)a;
    gfxhost__hud_sys_note_lib_thread();
    gfxhost__thread_hint(GFXHOST_THREAD_DEFAULT_CORE, 0);
    t_pool_role = 2;
    for (bool ran = false;; ran = true) {
        pthread_mutex_lock(&tjobs_lock);
        if (ran) pq_done(&tjobs_quit);
        Job *j = NULL;
        while (!pq_stopped(&tjobs_quit) && !(j = jl_pop(&tjobs, false)) && !translator_leave)
            pthread_cond_wait(&tjobs_cond, &tjobs_lock);
        if (!j) { pthread_mutex_unlock(&tjobs_lock); return NULL; }  // (translator_leave, nothing queued; or quitting)
        pq_take(&tjobs_quit);
        pthread_mutex_unlock(&tjobs_lock);
        j->fn(j->arg);
        free(j);
    }
    return NULL;
}
static bool sync_shaders(void);
void run_translate(void (*fn)(void *), void *arg) {
    if (sync_shaders()) { fn(arg); return; }
    static bool started;
    if (!started) {
        started = true;
        pthread_t t;
        if (pthread_create(&t, NULL, translator, NULL) == 0 && gfxhost__core_owned) translator_thread = t, have_translator = true;
    }
    Job *j = malloc(sizeof *j);
    j->fn = fn; j->arg = arg; j->obj = arg; j->next = NULL;
    pthread_mutex_lock(&tjobs_lock);
    jl_push(&tjobs, j, LANE_CRIT);
    pthread_cond_signal(&tjobs_cond);
    pthread_mutex_unlock(&tjobs_lock);
}

static int pool_normal_workers(void) {  // the game's pool: cpu_count - 4, 4..16
    int n = gfxhost__cpu_count() - 4;
    if (n < 4) n = 4;
    if (n > 16) n = 16;
    return n;
}

// (shader_prep.c, the install-time preparation) on: install workers join the pool so that cpu_count - 1 threads build
// (want > 0: that many in all instead); returns the builders in all. off: they finish their job and leave; returns
// once they are gone (so the game's pool is the usual one).
int gfxhost__exec_install_workers(bool on, int want);
int gfxhost__exec_install_workers(bool on, int want) {
    if (sync_shaders()) return 1;
    int base = pool_normal_workers() + n_burst;
    if (!on) {
        pthread_mutex_lock(&jobs_lock);
        install_on = false;
        pthread_cond_broadcast(&jobs_cond);
        pthread_mutex_unlock(&jobs_lock);
        for (;;) {  // (each ends after its current build: one pipeline at most)
            pthread_mutex_lock(&jobs_lock);
            int left = n_install;
            pthread_mutex_unlock(&jobs_lock);
            if (!left) break;
            gfxhost__sleep_ms(2);
        }
        return base;
    }
    int total = want > 0 ? want : gfxhost__cpu_count() - 1;
    if (total > 32) total = 32;
    pthread_mutex_lock(&jobs_lock);
    install_on = true;
    int add = total - base - n_install;
    pthread_mutex_unlock(&jobs_lock);
    for (int i = 0; i < add; i++) {
        pthread_t t;
        pthread_mutex_lock(&jobs_lock);
        n_install++;
        pthread_mutex_unlock(&jobs_lock);
        if (pthread_create(&t, NULL, worker, WORKER_INSTALL) != 0) {
            pthread_mutex_lock(&jobs_lock);
            n_install--;
            pthread_mutex_unlock(&jobs_lock);
            break;
        }
        pthread_detach(t);
    }
    pthread_mutex_lock(&jobs_lock);
    int all = base + n_install;
    pthread_mutex_unlock(&jobs_lock);
    LOG("[vk] install builders: %d (%d of the game's pool + %d for the install step)\n", all, base, all - base);
    return all;
}

// obj: the object the job builds (Prog, Pipe, CsProg), for pool_urge; lane: LANE_CRIT (a draw's or a dispatch's own
// build) or LANE_BG (prepare / replay: prep_job)
void run_job_lane(void (*fn)(void *), void *arg, const void *obj, int lane) {
    if (sync_shaders()) { fn(arg); return; }
    static bool started;
    if (!started) {
        started = true;
        // first entry into an area builds dozens of pipelines at once: use most of the CPU (draws wait for them)
        int cpus = gfxhost__cpu_count();  // (the process's affinity mask: a process held to a few cores, few workers)
        int n = pool_normal_workers();
        // NXGLUE_DEBUG_FEATURE=burst_workers=1: cpu_count - 2 workers while builds a draw waits for are queued (a stage entry): the
        // ones past the usual count take critical jobs only and sleep otherwise. Default 0 for all ports.
        const char *bw = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:burst_workers");
        int nb = bw && atoi(bw) > 0 ? cpus - 2 - n : 0;
        if (nb > 32 - n) nb = 32 - n;
        if (nb < 0) nb = 0;
        for (int i = 0; i < n + nb; i++) {
            pthread_t t;
            bool b = i >= n;
            if (pthread_create(&t, NULL, worker, b ? (void *)1 : NULL) != 0) continue;
            if (b) n_burst++;
            if (gfxhost__core_owned) pool_threads[n_pool_threads++] = t;
        }
        LOG("[vk] build workers: %d (+%d during bursts)\n", n, n_burst);
    }
    Job *j = malloc(sizeof *j);
    j->fn = fn; j->arg = arg; j->obj = obj; j->next = NULL;
    pthread_mutex_lock(&jobs_lock);
    jl_push(&jobs, j, lane);
    pthread_cond_signal(&jobs_cond);
    if (n_burst && jobs.n[LANE_CRIT]) pthread_cond_signal(&burst_cond);
    pthread_mutex_unlock(&jobs_lock);
}

// (render thread) a draw is skipped for obj (to_head false) or a bake draw waits for it (true): its queued job moves
// to the critical lane, or to its head (joblane.h). *once keeps it to one lock per object and kind. A program a bake
// draw waits for may still be translating: its translation moves to the head of the translator's queue too.
void pool_urge(_Atomic uint8_t *once, const void *obj, bool to_head) {
    uint8_t bit = to_head ? 2 : 1;
    if (sync_shaders() || (atomic_load_explicit(once, memory_order_relaxed) & bit)) return;
    if (!to_head && !__atomic_load_n(&jobs.n[LANE_BG], __ATOMIC_RELAXED)) return;  // (nothing to move ahead of)
    atomic_fetch_or(once, bit);
    pthread_mutex_lock(&jobs_lock);
    if (jl_urge(&jobs, obj, to_head) && n_burst) pthread_cond_signal(&burst_cond);
    pthread_mutex_unlock(&jobs_lock);
    if (to_head) {
        pthread_mutex_lock(&tjobs_lock);
        jl_urge(&tjobs, obj, true);
        pthread_mutex_unlock(&tjobs_lock);
    }
}

// (device.c backend_quit, before the GPU idle wait; any thread, once) quitting with builds in flight (poolquit.h):
// the translator and the workers take no queued job any more (dropped: the process ends), and the jobs they run are
// waited for, up to ms in all; a background preparation job waiting for a dropped compile gives up (prep_pipeline).
// The threads are not joined here (a stage-A core's are not joinable); an owned core joins them in exec_join.
void gfxhost__exec_quit(uint32_t ms);
void gfxhost__exec_quit(uint32_t ms) {
    uint64_t t0 = gfxhost__now_ns();
    struct timespec dl = pq_deadline(ms);
    pthread_mutex_lock(&tjobs_lock);
    uint32_t tq = tjobs.n[LANE_CRIT], trun = tjobs_quit.busy;
    pthread_cond_broadcast(&tjobs_cond);
    uint32_t tleft = pq_quit_wait(&tjobs_quit, &tjobs_lock, t_pool_role == 2, &dl);  // (first: it queues compiles)
    pthread_mutex_unlock(&tjobs_lock);
    pthread_mutex_lock(&jobs_lock);
    uint32_t q = jobs.n[LANE_CRIT] + jobs.n[LANE_BG], run = jobs_quit.busy;
    pthread_cond_broadcast(&jobs_cond);
    pthread_cond_broadcast(&burst_cond);
    uint32_t left = pq_quit_wait(&jobs_quit, &jobs_lock, t_pool_role == 1, &dl);
    pthread_mutex_unlock(&jobs_lock);
    if (run + trun + q + tq == 0) return;  // (nothing was building: no line)
    double dt = (gfxhost__now_ns() - t0) / 1e6;
    if (left + tleft)
        LOG("[vk] quit: %u shader builds still running after %.0f ms (of %u running, %u translations); exit goes on\n",
            left + tleft, dt, run, trun);
    else
        LOG("[vk] quit: waited %.1f ms for %u running shader builds and %u translations; %u queued builds and %u "
            "translations dropped\n", dt, run, trun, q, tq);
}

// (gfxhost__core_shutdown, an owned core only, after backend_quit's gfxhost__exec_quit: nothing queued runs any
// more) the translator and the workers end and are joined
void gfxhost__exec_join(void);
void gfxhost__exec_join(void) {
    shader_prep_bg_stop();  // (its builds go to the workers below)
    pthread_mutex_lock(&tjobs_lock);
    translator_leave = true;
    pthread_cond_broadcast(&tjobs_cond);
    pthread_mutex_unlock(&tjobs_lock);
    if (have_translator) pthread_join(translator_thread, NULL), have_translator = false;  // (it may queue compiles)
    pthread_mutex_lock(&jobs_lock);
    workers_leave = true;
    pthread_cond_broadcast(&jobs_cond);
    pthread_cond_broadcast(&burst_cond);
    pthread_mutex_unlock(&jobs_lock);
    for (int i = 0; i < n_pool_threads; i++) pthread_join(pool_threads[i], NULL);
    n_pool_threads = 0;
}

// ================================================================== state


__typeof__(st) st;

// nvnCommandBufferBindProgram(cmd, program, stage bits) binds the program to those stages only; a NULL program unbinds
// them. Games with separable programs (one game: a VS program and an FS program, two binds) need the stages of
// several programs at once, so st.program is the program bound to every bound stage, else a composite of the stages
// bound now (cached by stage code; never freed: a few hundred per game at most). Bits: vertex 1, fragment 2,
// geometry 4, tess control 8, tess eval 0x10, compute 0x20 = the NvnProgram stage indices. 0 bits: all stages.
static NvnProgram *st_stage[6];
#define COMPOSITE_TAB 4096
static NvnProgram *composite_tab[COMPOSITE_TAB];
static NvnProgram *composite_program(void) {
    NvnProgram key;
    memset(&key, 0, sizeof key);
    uint64_t h = 0xcbf29ce484222325ull;
    for (int i = 0; i < 6; i++) {
        if (!st_stage[i]) continue;
        key.stages[i] = st_stage[i]->stages[i];
        key.stages[i].backend = NULL;
        key.stage_mask |= 1u << i;
        h = (h ^ key.stages[i].code_addr ^ ((uint64_t)i << 60)) * 0x100000001B3ull;
    }
    for (uint32_t k = 0, j = (uint32_t)(h ^ (h >> 29)) & (COMPOSITE_TAB - 1); k < 64; k++, j = (j + 1) & (COMPOSITE_TAB - 1)) {
        NvnProgram *c = composite_tab[j];
        if (!c) {
            c = malloc(sizeof *c);
            if (!c) return NULL;
            *c = key;
            composite_tab[j] = c;
            return c;
        }
        bool same = c->stage_mask == key.stage_mask;
        for (int i = 0; same && i < 6; i++)
            same = c->stages[i].code_addr == key.stages[i].code_addr && c->stages[i].control == key.stages[i].control;
        if (same) return c;
    }
    NvnProgram *c = malloc(sizeof *c);  // (table neighbourhood full: an uncached one)
    if (c) *c = key;
    return c;
}
static void bind_program(NvnProgram *p, uint32_t bits) {
    if (!bits) bits = 0x3F;
    for (int i = 0; i < 6; i++)
        if (bits & (1u << i)) st_stage[i] = p && (p->stage_mask & (1u << i)) ? p : NULL;
    NvnProgram *one = NULL;
    bool single = true, any = false;
    uint32_t mask = 0;
    for (int i = 0; i < 6; i++) {
        if (!st_stage[i]) continue;
        any = true;
        mask |= 1u << i;
        if (!one) one = st_stage[i];
        else if (st_stage[i] != one) single = false;
    }
    if (!any) { st.program = NULL; return; }
    // (one program bound to all of its own stages: itself, as before - its backend and every lookup unchanged)
    st.program = single && one->stage_mask == mask ? one : composite_program();
}

uint32_t nvn_window_origin(void);
uint32_t nvn_depth_mode(void);
bool renderer_origin_lower_left(void) { return nvn_window_origin() == 0; }

// (NXGLUE_DEBUG_LOG=prof) called once per presented frame: frames over 50 ms are logged with where their time went.
// present_ns: time in backend_present's acquire/blit/present.
void vk_prof_frame(uint64_t frame, uint64_t present_ns) {
    if (!prof) return;
    static uint64_t last_t, l_exec, l_wait, l_draws, l_subs;
    uint64_t now = gfxhost__now_ns();
    if (last_t && now - last_t > 50000000) {
        uint64_t dt = now - last_t, ex = cum_exec - l_exec, wt = cum_wait - l_wait;
        LOG("[hitch] frame %llu: %.0f ms = backend exec %.1f (of which GPU waits %.1f) + present %.1f + other %.1f; %llu draws, "
            "%llu submits, compiles %d pending\n", (unsigned long long)frame, dt / 1e6, ex / 1e6, wt / 1e6, present_ns / 1e6,
            ((double)dt - ex - present_ns) / 1e6, (unsigned long long)(cum_draws - l_draws), (unsigned long long)(cum_submits - l_subs),
            atomic_load(&stat_compiles));
    }
    last_t = now; l_exec = cum_exec; l_wait = cum_wait; l_draws = cum_draws; l_subs = cum_submits;
}

// (the slow-frame log, slowframe.h; the game thread) running totals this file keeps anyway
void renderer_slow_counters(uint64_t *submits, uint64_t *gpu_wait_ns, uint64_t *imports) {
    *submits = __atomic_load_n(&cum_submits, __ATOMIC_RELAXED);
    *gpu_wait_ns = __atomic_load_n(&cum_wait, __ATOMIC_RELAXED);
    *imports = (uint64_t)__atomic_load_n(&gc_imported, __ATOMIC_RELAXED);
}

static const char *const skip_names[SK_N] = {
    "no program", "program missing a stage", "program building", "program failed", "pipeline building", "pipeline failed",
    "compute building", "compute failed", "topology", "debug skip list", "hidden on purpose", "pool lookups without a pool set"};
int exec_log_skips = -1;  // (-1: not read yet: the first skip reads it)
static uint64_t skip_n[SK_N];
#define SKIP_TOP 32
static struct { int why; uint64_t a, b, ha, hb, n, first_ns; } skip_top[SKIP_TOP];
static int skip_ntop;
void skip_note(int why, bool compute) {
    if (exec_log_skips < 0) exec_log_skips = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_skips") && atoi(gfxhost__getenv("NXGLUE_DEBUG_LOG:log_skips")) != 0;
    if (!exec_log_skips) return;
    skip_n[why]++;
    const NvnProgram *p = st.program;
    uint64_t a = p ? p->stages[compute ? 5 : 0].code_addr : 0, b = p && !compute ? p->stages[1].code_addr : 0;
    int j = 0;
    while (j < skip_ntop && !(skip_top[j].why == why && skip_top[j].a == a && skip_top[j].b == b)) j++;
    if (j == skip_ntop) {
        if (skip_ntop < SKIP_TOP) skip_ntop++;
        else {  // (full: the entry skipped least this interval goes)
            j = 0;
            for (int i = 1; i < SKIP_TOP; i++) if (skip_top[i].n < skip_top[j].n) j = i;
        }
        skip_top[j].why = why; skip_top[j].a = a; skip_top[j].b = b; skip_top[j].n = 0;
        skip_top[j].ha = p ? shader_stage_hash(&p->stages[compute ? 5 : 0]) : 0;
        skip_top[j].hb = p && !compute ? shader_stage_hash(&p->stages[1]) : 0;
        skip_top[j].first_ns = gfxhost__now_ns();
    }
    skip_top[j].n++;
}
static void skip_log(void) {
    if (exec_log_skips <= 0) return;
    uint64_t total = 0;
    for (int i = 0; i < SK_N; i++) total += skip_n[i];
    if (total) {
        LOG("[skips] %llu:", (unsigned long long)total);
        for (int i = 0; i < SK_N; i++) if (skip_n[i]) LOG(" %s %llu", skip_names[i], (unsigned long long)skip_n[i]);
        uint64_t now = gfxhost__now_ns();
        bool shown[SKIP_TOP] = {0};
        for (int t = 0; t < 4; t++) {  // the top offenders of this interval
            int best = -1;
            for (int i = 0; i < skip_ntop; i++)
                if (skip_top[i].n && !shown[i] && (best < 0 || skip_top[i].n > skip_top[best].n)) best = i;
            if (best < 0) break;
            shown[best] = true;
            bool cs = skip_top[best].why == SK_CS_BUILDING || skip_top[best].why == SK_CS_FAILED;
            LOG("%s %s: %s %llx (%016llx)", t ? "," : " | top", skip_names[skip_top[best].why], cs ? "cs" : "vs",
                (unsigned long long)skip_top[best].a, (unsigned long long)skip_top[best].ha);
            if (!cs) LOG(" fs %llx (%016llx)", (unsigned long long)skip_top[best].b, (unsigned long long)skip_top[best].hb);
            LOG(" x%llu, for %llu s", (unsigned long long)skip_top[best].n,
                (unsigned long long)((now - skip_top[best].first_ns) / 1000000000ull));
        }
        LOG("\n");
    }
    memset(skip_n, 0, sizeof skip_n);
    int k = 0;  // (an offender not skipped this interval is dropped: its "for N s" starts again if it comes back)
    for (int i = 0; i < skip_ntop; i++)
        if (skip_top[i].n) { skip_top[k] = skip_top[i]; skip_top[k++].n = 0; }
    skip_ntop = k;
}

pthread_mutex_t builds_lock = PTHREAD_MUTEX_INITIALIZER;
__typeof__(builds) builds;
int build_begin(const char *what, uint64_t c0, uint64_t c1) {
    pthread_mutex_lock(&builds_lock);
    int s = 0;
    while (s < BUILDS_MAX && builds[s].what) s++;
    if (s < BUILDS_MAX) { builds[s].what = what; builds[s].c0 = c0; builds[s].c1 = c1; builds[s].t0 = gfxhost__now_ns(); builds[s].logged = false; }
    pthread_mutex_unlock(&builds_lock);
    return s < BUILDS_MAX ? s : -1;
}
static void builds_check(void) {
    uint64_t now = gfxhost__now_ns();
    pthread_mutex_lock(&builds_lock);
    for (int s = 0; s < BUILDS_MAX; s++) {
        if (!builds[s].what || builds[s].logged || now - builds[s].t0 < 10000000000ull) continue;
        builds[s].logged = true;
        LOG("[shader] still building after %llu s: %s %llx %llx\n", (unsigned long long)((now - builds[s].t0) / 1000000000ull),
            builds[s].what, (unsigned long long)builds[s].c0, (unsigned long long)builds[s].c1);
    }
    pthread_mutex_unlock(&builds_lock);
}

// ------------------------------------------------------------------ fixed-limit overflow counters (limit_stats.h)
_Atomic uint64_t gfxhost__lim[GFXHOST_LIM_N];
void gfxhost__lim_first(int k, uint64_t n, const char *what) {
    LOG("[vk] limit hit (%llu so far): %s\n", (unsigned long long)n, what);
    (void)k;
}
// "[vk] limits:" totals since the start: the first stats window, then whenever one changed
static void vk_limits_stats(void) {
    static const char *const name[GFXHOST_LIM_N] = {"gss cut", "gss range", "gmem fifo", "gmem nofit", "view evict", "seen",
                                                     "code", "csw", "orw", "ori", "lrt", "lrt ranges", "gw inv", "cq",
                                                     "gc sets", "region imports", "heirs", "gcopy"};
    static uint64_t last[GFXHOST_LIM_N];
    static bool told;
    uint64_t v[GFXHOST_LIM_N];
    bool chg = !told;
    for (int i = 0; i < GFXHOST_LIM_N; i++) {
        v[i] = atomic_load_explicit(&gfxhost__lim[i], memory_order_relaxed);
        if (v[i] != last[i]) chg = true;
    }
    if (!chg) return;
    told = true;
    char line[512];
    int l = snprintf(line, sizeof line, "[vk] limits (since start):");
    for (int i = 0; i < GFXHOST_LIM_N && l < (int)sizeof line; i++) {
        l += snprintf(line + l, sizeof line - l, "%s %s %llu", i ? "," : "", name[i], (unsigned long long)v[i]);
        last[i] = v[i];
    }
    LOG("%s\n", line);
}

const char *renderer_stats(void) {
    hud_base.draws += stat_draws, hud_base.passes += stat_passes, hud_base.flushes += stat_flushes;
    hud_base.upload_bytes += stat_upload_bytes, hud_base.fbcopy += stat_feedback_copies;
    skip_log();
    builds_check();
    static int dumps;
    if (dumps++ < 3) {
        LOG("[vk] command counts:");
        for (int i = 0; i < CMD_COUNT; i++) if (op_counts[i]) LOG(" %d:%llu", i, (unsigned long long)op_counts[i]);
        LOG("\n");
    }
    snprintf(stats_text, sizeof stats_text,
             "%llu draws, %llu skipped, %llu passes, %llu dispatches, %llu flushes, wait %.0fms, compile %d, fbcopy %llu, upload %.1fMB, "
             "deferred %llu, snap %lluKB/%llu, pipes %llu hit %llu",
             (unsigned long long)stat_draws, (unsigned long long)stat_skipped, (unsigned long long)stat_passes,
             (unsigned long long)stat_dispatches, (unsigned long long)stat_flushes, (double)stat_wait_ns / 1e6,
             atomic_exchange(&stat_compiles, 0), (unsigned long long)stat_feedback_copies, (double)stat_upload_bytes / 1048576.0,
             (unsigned long long)__atomic_exchange_n(&stat_deferred, 0, __ATOMIC_RELAXED), (unsigned long long)(stat_snap_bytes >> 10),
             (unsigned long long)stat_snap_copies,  // (overlap: SyncWaits returned early; storage copies made)
             (unsigned long long)atomic_exchange(&stat_pipes[0], 0), (unsigned long long)atomic_exchange(&stat_pipe_hits[0], 0));
    feedback_stats();
    tc_stats();
    mirror_stats();
    chg_stats();
    vk_dmap_stats();
    ovs_stats();
    ind_stats();
    ovv_stats();
    vk_lrt_stats();
    vk_limits_stats();
    if (maxwell_pool_textures) {  // (pool lookups: resident / live entries, pool.c)
        size_t l = strlen(stats_text);
        snprintf(stats_text + l, sizeof stats_text - l, "%s", vk_pool_stats());
    }
    stat_feedback_copies = stat_upload_bytes = stat_snap_bytes = stat_snap_copies = 0;
    {
        extern void vk_alias_stats(void), vk_texdec_stats(void);
        vk_alias_stats();
        vk_texdec_stats();
    }
    if (prof) {
        static uint64_t bar_last[B_N], bar_d3_last;
        bar_line("per interval", bar_last, bar_d3() - bar_d3_last);
        memcpy(bar_last, stat_bar, sizeof bar_last), bar_d3_last = bar_d3();
        prof_up = prof_up_ns;
        prof_up_ns = 0;
        RecStats rs;  // (the recorder's counters for this interval: record.c)
        rec_stats_take(&rs);
        prof_submit = rs.submit_ns;
        size_t n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | gpu %.0f cpu exec %.0f draw %.0f (pre %.0f key %.0f dyn %.0f sets %.0f tex %.0f (upload %.0f) vtx %.0f) submit %.0f ms",
                 prof_gpu / 1e6, prof_exec / 1e6, prof_draw / 1e6, prof_pre / 1e6, prof_key / 1e6, prof_dyn / 1e6, prof_sets / 1e6,
                 prof_tex / 1e6, prof_up / 1e6, prof_vtx / 1e6, prof_submit / 1e6);
        extern uint64_t prof_tex_checks, prof_tex_samples, prof_tex_full, prof_tex_full_bytes, prof_tex_dyn;
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | tex checks %llu samples %llu full %llu (%.1f MB, dynamic %llu)",
                 (unsigned long long)prof_tex_checks, (unsigned long long)prof_tex_samples, (unsigned long long)prof_tex_full,
                 prof_tex_full_bytes / 1048576.0, (unsigned long long)prof_tex_dyn);
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | pass ends:");
        for (int l = 0; l < 4096; l++)
            if (prof_end_line[l] > 20) { n = strlen(stats_text); snprintf(stats_text + n, sizeof stats_text - n, " %d:%u", l, prof_end_line[l]); }
        memset(prof_end_line, 0, sizeof prof_end_line);
        n = strlen(stats_text);
        if (gc_shift) {
            snprintf(stats_text + n, sizeof stats_text - n, " | heap chunks %d imported (%llu MB), %llu misses", gc_imported,
                     (unsigned long long)gc_imported_bytes >> 20, (unsigned long long)stat_gc_misses);
            n = strlen(stats_text);
            if (gc_lazy) {
                snprintf(stats_text + n, sizeof stats_text - n, ", pointer scans %llu (%.2f MB), %llu skipped",
                         (unsigned long long)prof_scan_calls, prof_scan_bytes / 1048576.0, (unsigned long long)prof_scan_skipped);
                n = strlen(stats_text);
            }
            prof_scan_calls = prof_scan_bytes = prof_scan_skipped = 0;
        }
        snprintf(stats_text + n, sizeof stats_text - n, " | views created %llu | counters gpu %llu | pace %s, %llu frames over", (unsigned long long)prof_views_created,
                 (unsigned long long)stat_counters_gpu, "60", 0ull);
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | stencil views %llu draws %llu", (unsigned long long)prof_stencil_views,
                 (unsigned long long)prof_stencil_draws);
        stat_counters_gpu = 0;
        {
            extern uint64_t prof_vc_hits, prof_vc_bypass, prof_vc_copied, prof_vc_queries, prof_vc_scan_pages, prof_vc_scan_ns;
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n,  " | vcache %llu hit %llu in place %.1f MB copied, %llu queries %.2f ms, %llu pages written",
                     (unsigned long long)prof_vc_hits, (unsigned long long)prof_vc_bypass, prof_vc_copied / 1048576.0,
                     (unsigned long long)prof_vc_queries, prof_vc_scan_ns / 1e6, (unsigned long long)prof_vc_scan_pages);
            prof_vc_hits = prof_vc_bypass = prof_vc_copied = prof_vc_queries = prof_vc_scan_pages = prof_vc_scan_ns = 0;
            extern uint64_t prof_tex_watch_skips;
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, " | tex unwritten %llu", (unsigned long long)prof_tex_watch_skips);
            prof_tex_watch_skips = 0;
            extern void vk_tex_why_log(void);  // (its own line: the stats line is near the log line's 2 KB)
            vk_tex_why_log();
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, " | const blocks %s: %llu reused %llu copied", cbuf_lean() ? "lean" : "full",
                     (unsigned long long)prof_cb_reused, (unsigned long long)prof_cb_copied);
            prof_cb_reused = prof_cb_copied = 0;
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, " | short uniform buffers zero-padded (mode %d): fixed-offset %llu binds (%.1f KB zeros) indexed %llu binds (%.1f KB zeros)",
                     cbuf_pad_mode(), (unsigned long long)prof_cbpad_n[0], prof_cbpad_bytes[0] / 1024.0,
                     (unsigned long long)prof_cbpad_n[1], prof_cbpad_bytes[1] / 1024.0);
            prof_cbpad_n[0] = prof_cbpad_n[1] = prof_cbpad_bytes[0] = prof_cbpad_bytes[1] = 0;
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, " | key memo %s: program %llu pipeline %llu of %llu", key_memo_on() ? "on" : "off",
                     (unsigned long long)prof_prog_memo, (unsigned long long)prof_pipe_memo, (unsigned long long)prof_key_draws);
            prof_prog_memo = prof_pipe_memo = prof_key_draws = 0;
            {   // full stage-code hashes taken (shader_prep.c), and those answered from a program's fingerprint (exec_draw.c)
                extern _Atomic uint64_t gfxhost__stage_hash_n, gfxhost__stage_hash_bytes;
                extern uint64_t prof_stage_memo;
                n = strlen(stats_text);
                snprintf(stats_text + n, sizeof stats_text - n, " | stage hash %llu (%.1f KB) memo %llu",
                         (unsigned long long)atomic_exchange(&gfxhost__stage_hash_n, 0),
                         atomic_exchange(&gfxhost__stage_hash_bytes, 0) / 1024.0, (unsigned long long)prof_stage_memo);
                prof_stage_memo = 0;
                extern uint64_t prof_fswin_hash, prof_fswin_memo;  // fragment window hashes (exec_draw.c fs_window_hash)
                n = strlen(stats_text);
                snprintf(stats_text + n, sizeof stats_text - n, " | fs window hash %llu memo %llu",
                         (unsigned long long)prof_fswin_hash, (unsigned long long)prof_fswin_memo);
                prof_fswin_hash = prof_fswin_memo = 0;
                extern uint64_t prof_iscan_cp, prof_iscan_cp_run;  // index max scans of mirrored / copied index buffers (exec_draw.c)
                n = strlen(stats_text);
                snprintf(stats_text + n, sizeof stats_text - n, " | index scan (copied ib) deferred %llu run %llu",
                         (unsigned long long)prof_iscan_cp, (unsigned long long)prof_iscan_cp_run);
                prof_iscan_cp = prof_iscan_cp_run = 0;
                extern uint64_t prof_gmir_lookups, prof_gmir_skips;  // gmem copies slot lookups (exec_mirror.c gmir_direct)
                n = strlen(stats_text);
                snprintf(stats_text + n, sizeof stats_text - n, " | gmir lookups %llu slots passed on packed range %llu",
                         (unsigned long long)prof_gmir_lookups, (unsigned long long)prof_gmir_skips);
                prof_gmir_lookups = prof_gmir_skips = 0;
            }
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, " | sets (reuse %s, batch %s, recycle %s): %llu reused %llu written, %llu allocated"
                     " (%llu new from the pools in %llu calls), pool resets %llu %.2f ms%s",
                     set_reuse_on() ? "on" : "off", rec_set_batch() ? "on" : "off", rec_set_recycle() ? "on" : "off",
                     (unsigned long long)prof_sets_reused, (unsigned long long)prof_sets_new, (unsigned long long)rs.set_allocs,
                     (unsigned long long)rs.sets_fresh, (unsigned long long)rs.set_calls, (unsigned long long)rs.pool_resets,
                     rs.pool_reset_ns / 1e6, rec_on() ? " (on the recorder)" : "");
            prof_sets_reused = prof_sets_new = 0;
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, " | slot wait %.1f ms", prof_slot_wait / 1e6);
            prof_slot_wait = 0;
            n = strlen(stats_text);
            // the recorder thread (record.c): packets queued, the translating thread's time queuing them, the recorder's
            // time making the calls, and the waits on it (drain: ImGui / idle waits; seq: GPU waits that had to wait for a
            // submission to be handed to the driver first; present: the next frame's acquire waiting for the last present;
            // full: the ring full)
            snprintf(stats_text + n, sizeof stats_text - n, " | recorder %s: %llu packets (%.1f MB) enqueue %.1f ms, busy %.1f ms (%llu wakes), waits:"
                     " drain %llux %.1f ms, seq %llux %.1f ms, present %llux %.1f ms, full %llux %.1f ms, pipes %llux %.1f ms, dropped %llu",
                     rec_on() ? "on" : "off", (unsigned long long)rs.packets, rs.bytes / 1048576.0, rs.enqueue_ns / 1e6, rs.busy_ns / 1e6,
                     (unsigned long long)rs.wakeups, (unsigned long long)rs.drains, rs.drain_ns / 1e6, (unsigned long long)rs.seq_waits,
                     rs.seq_wait_ns / 1e6, (unsigned long long)rs.present_waits, rs.present_wait_ns / 1e6, (unsigned long long)rs.full_waits,
                     rs.full_ns / 1e6, (unsigned long long)rs.pipe_waits, rs.pipe_wait_ns / 1e6, (unsigned long long)rs.draws_dropped);
        }
        {   // GPU time per frame by part (see gpu_timer_add), CPU waits per frame by place (device.c g_vk_frame_waits)
            static uint64_t lw[4];
            uint64_t dw[4];
            for (int i = 0; i < 4; i++) {  // ([2], [3]: the recorder's)
                uint64_t v = __atomic_load_n(&g_vk_frame_waits[i], __ATOMIC_RELAXED);
                dw[i] = v - lw[i], lw[i] = v;
            }
            double nf = prof_wframes ? (double)prof_wframes : 1, np = dw[3] ? (double)dw[3] : 1;
            double gap = ((double)prof_span - (double)prof_gpu - (double)prof_win) / nf / 1e6;
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, " | gpu/frame game %.1f window %.1f span %.1f gap %.1f ms (%llu frames)"
                     " | cpu wait/frame slot %.1f acquire %.1f present %.1f ms",
                     prof_gpu / nf / 1e6, prof_win / nf / 1e6, prof_span / nf / 1e6, prof_wframes ? gap : 0.0,
                     (unsigned long long)prof_wframes, dw[0] / np / 1e6, dw[1] / np / 1e6, dw[2] / np / 1e6);
            rec_kinds_log(prof_wframes);  // (its own line: the recorder per packet kind, W4)
            prof_win = prof_span = prof_wframes = 0;
        }
        pthread_mutex_lock(&wait_tab_lock);
        for (int i = 0; i < 12 && wait_tab[i].why; i++) {
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, "%s%s %llux %.0f ms", i ? "," : " | waits:", wait_tab[i].why,
                     (unsigned long long)wait_tab[i].n, wait_tab[i].ns / 1e6);
        }
        memset(wait_tab, 0, sizeof wait_tab);
        pthread_mutex_unlock(&wait_tab_lock);
        prof_views_created = 0;
        prof_tex_checks = prof_tex_samples = prof_tex_full = prof_tex_full_bytes = prof_tex_dyn = 0;
        prof_exec = prof_draw = prof_sets = prof_vtx = prof_submit = prof_pre = prof_key = prof_dyn = prof_tex = prof_up = prof_gpu = 0;
    }
    stat_draws = stat_skipped = stat_passes = stat_dispatches = stat_flushes = stat_wait_ns = 0;
    return stats_text;
}

void st_defaults(void) {
    memset(&st, 0, sizeof st);
    memset(st_stage, 0, sizeof st_stage);
    for (int i = 0; i < 16; i++) {
        st.viewport[i][2] = 1280; st.viewport[i][3] = 720;
        st.scissor[i][2] = 16384; st.scissor[i][3] = 16384;
        st.depth_range[i][1] = 1.0f;
    }
    st.channel_mask = 0xFFFFFFFF;
    st.stencil_mask[0] = st.stencil_mask[1] = 0xFF;
    st.stencil_vmask[0] = st.stencil_vmask[1] = 0xFF;
    st.ds[1] = 1; st.ds[2] = 2;
    st.poly[1] = 1; st.poly[2] = 2;
    for (int i = 0; i < 8; i++) { st.blend[i][1] = 2; st.blend[i][2] = 1; st.blend[i][3] = 2; st.blend[i][4] = 1; st.blend[i][5] = 1; st.blend[i][6] = 1; }
}

VkPipeline pipe_resolve(void *obj, bool wait);
void vk_exec_init(void) {
    prof = gfxhost__env_on("NXGLUE_DEBUG_LOG:prof", 0);
    if (prof) prof_up_ns = 0;
    // the GPU timer (NXGLUE_DEBUG_FEATURE=gpu_timer=0: off - dynamic resolution then goes by the frame times)
    const char *gt = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gpu_timer");
    if (g_vk.ts_bits && g_vk.props.limits.timestampComputeAndGraphics && g_vk.props.limits.timestampPeriod > 0 && !(gt && !atoi(gt))) {
        VkQueryPoolCreateInfo qi = VKI(QueryPoolCreateInfo, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = SUBS * 3);
        if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &prof_qp) != VK_SUCCESS) prof_qp = VK_NULL_HANDLE;
    }
    gpu_timer_on = prof_qp != VK_NULL_HANDLE;
    LOG("[vk] GPU timer %s (dynamic resolution goes by %s)\n", gpu_timer_on ? "on" : "off", gpu_timer_on ? "GPU time" : "frame times");
    st_defaults();
    {   // the transient ring's kept chunks (NXGLUE_DEBUG_TUNE=ring_keep): past the default, made now
        const char *rk = gfxhost__getenv("NXGLUE_DEBUG_TUNE:ring_keep");
        int k = rk ? atoi(rk) : RING_KEEP;
        ring_keep = k < 1 ? 1 : k > 64 ? 64 : k;
        gfxhost__ring_cap(GFXHOST_RING_TRANSIENT, (uint64_t)ring_keep);
        if (ring_keep > RING_KEEP) {
            while (nchunks < ring_keep && new_chunk(CHUNK_SIZE) >= 0) {}
            LOG("[vk] transient ring: %d chunks kept (NXGLUE_DEBUG_TUNE=ring_keep), %d made now (%llu MB)\n", ring_keep, nchunks,
                (unsigned long long)(ring_bytes >> 20));
        }
    }
    // The heap's chunk / lazy decision now, on this thread, before the render thread and the build workers exist:
    // they read gc_shift / gc_lazy directly (a buffer copy can come before any shader was translated)
    gmem_chunk_shift();
    // The branch stacks' form (shader.h maxwell_glsl_stack_vars): variables on Intel, arrays elsewhere (Mali's
    // build of the variables form never finished, #526). NXGLUE_DEBUG_FEATURE=stack_arrays=1 / =0 overrides. The caches key on
    // the GLSL text (SPIR-V) and the driver's hash of the SPIR-V (pipelines), so the other form's binaries aren't reused.
    const char *sa = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:stack_arrays");
    maxwell_glsl_stack_vars = sa ? atoi(sa) == 0 : g_vk.dq.stack_vars_default;
    LOG("[vk] shader branch stacks as %s (%s)\n", maxwell_glsl_stack_vars ? "variables" : "arrays",
        sa ? "NXGLUE_DEBUG_FEATURE:stack_arrays" : "default for this GPU");
    // VOTE (translate.c, shader.h maxwell_subgroup_vote_stages): the stages whose subgroups have vote and ballot. On
    // Mali (Arm's driver and PanVK) fragment and compute only; a VOTE in a vertex shader there fails by name.
    {
        // (r48: VkPhysicalDeviceSubgroupProperties, core in 1.1; Vulkan11Properties is a 1.2 struct)
        VkPhysicalDeviceSubgroupProperties p11 = VKI(PhysicalDeviceSubgroupProperties);
        VkPhysicalDeviceProperties2 p2 = VKI(PhysicalDeviceProperties2, .pNext = &p11);
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
        const VkSubgroupFeatureFlags ops = VK_SUBGROUP_FEATURE_VOTE_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT;
        static const struct { VkShaderStageFlags vk; int stage; } map[] = {
            {VK_SHADER_STAGE_VERTEX_BIT, STAGE_VERTEX}, {VK_SHADER_STAGE_FRAGMENT_BIT, STAGE_FRAGMENT},
            {VK_SHADER_STAGE_GEOMETRY_BIT, STAGE_GEOMETRY}, {VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, STAGE_TESS_CTRL},
            {VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, STAGE_TESS_EVAL}, {VK_SHADER_STAGE_COMPUTE_BIT, STAGE_COMPUTE}};
        uint32_t st = 0;
        if ((p11.supportedOperations & ops) == ops)
            for (size_t i = 0; i < sizeof map / sizeof *map; i++)
                if (p11.supportedStages & map[i].vk) st |= 1u << map[i].stage;
        maxwell_subgroup_vote_stages = st;
        LOG("[vk] subgroup vote + ballot: %s%s%s (subgroup size %u)\n", st & (1u << STAGE_VERTEX) ? "vertex " : "",
            st & (1u << STAGE_FRAGMENT) ? "fragment " : "", st & (1u << STAGE_COMPUTE) ? "compute" : st ? "" : "none",
            p11.subgroupSize);
    }
    // RED / ATOM in vertex-pipeline stages (translate.c, shader.h maxwell_vertex_stores): only with
    // vertexPipelineStoresAndAtomics (enabled when supported, device.c); no Mali driver has it, there they fail by name.
    {
        VkPhysicalDeviceFeatures f;
        vkGetPhysicalDeviceFeatures(g_vk.phys, &f);
        maxwell_vertex_stores = f.vertexPipelineStoresAndAtomics;
    }
    // SUST.B (translate.c, shader.h maxwell_storage_images): storage images without a format qualifier
    // (shaderStorageImageWriteWithoutFormat, enabled when supported: src/device/vk_setup.c), bound by stage_set.
    {
        VkPhysicalDeviceFeatures f;
        vkGetPhysicalDeviceFeatures(g_vk.phys, &f);
        maxwell_storage_images = f.shaderStorageImageWriteWithoutFormat && f.fragmentStoresAndAtomics;
    }
    // Pool lookups (translate.c, shader.h maxwell_pool_textures; pool.c): Tier C bindless handles through the pool set.
    // GFXHOST_POOL_TEXTURES=1 and the descriptor-indexing features (src/device/vk_setup.c); off by default.
    maxwell_pool_textures = g_vk.pool_on;
    if (g_vk.pool_on) LOG("[vk] pool textures: on (Tier C bindless lookups through the pool set)\n");
    // Structured shaders (static branch stacks + goto elimination instead of the pc-loop, translate.c) by default where
    // they were measured: Mali (Arm's driver, Mesa's PanVK) and Adreno (Turnip). NXGLUE_DEBUG_FEATURE=static_stacks=1
    // NXGLUE_DEBUG_FEATURE=structure=1 turn them on elsewhere, =0 off anywhere.
    maxwell_glsl_structured = g_vk.dq.structured_default;
    const char *se = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:structure");
    LOG("[vk] structured shaders %s (%s)\n", (se ? atoi(se) != 0 : maxwell_glsl_structured) ? "on" : "off",
        se ? "NXGLUE_DEBUG_FEATURE:structure" : "default for this GPU");
    // c1 inlined and the hot constant buffer words as push constants by default on Mali and Adreno. Mesa's PanVK reads
    // constant buffers from memory every time. Turnip loads them into its constant file in a per-draw preamble, which
    // push constants shorten (the field's main lit pass on an Adreno 643: 7.52 -> 6.66 ms, preamble 386 -> 304
    // instructions). NXGLUE_DEBUG_FEATURE=inline_c1 / NXGLUE_DEBUG_FEATURE=push_cb =1 / =0 override.
    maxwell_glsl_push = g_vk.dq.push_cb_default;
    const char *pe = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:push_cb");
    LOG("[vk] constant-buffer push constants %s (%s)\n", (pe ? atoi(pe) != 0 : maxwell_glsl_push) ? "on" : "off",
        pe ? "NXGLUE_DEBUG_FEATURE:push_cb" : "default for this GPU");
    // fmin / fmax / saturate as the GPU's min / max / clamp (shader.h maxwell_glsl_fast_minmax): off by default except Turnip (device policy row);
    // the fork it comes from measured it on Adreno (Turnip and Qualcomm's driver: the lit pass 1717 -> 1637
    // instructions). NXGLUE_DEBUG_FEATURE=fast_minmax=1 turns it on.
    // Order (vk_device_policy_fact): the user's NXGLUE_DEBUG_FEATURE=fast_minmax, the device policy row (Turnip 1), the device fact
    // (Mesa ANV 1), the core default 0
    const char *fm_from = "NXGLUE_DEBUG_FEATURE:fast_minmax";
    const char *fm = vk_device_policy_fact("NXGLUE_DEBUG_FEATURE:fast_minmax", gfxhost__getenv("NXGLUE_DEBUG_FEATURE:fast_minmax"), "NXGLUE_DEBUG_FEATURE:fast_minmax",
                                           g_vk.dq.fast_minmax_default ? "1" : NULL, "Intel ANV device fact", &fm_from);
    maxwell_glsl_fast_minmax = fm && atoi(fm) != 0;
    LOG("[vk] fast min / max %s (%s)\n", maxwell_glsl_fast_minmax ? "on" : "off", fm_from);
    {   // 32-bit I2F rounded to nearest even by hand (shader.h maxwell_glsl_i2f_rne): the device fact (Turnip truncates);
        // GFXHOST_I2F_RNE=1 / =0 overrides. Shader text changes, so the content-keyed SPIR-V cache recompiles once
        const char *ie = gfxhost__getenv("GFXHOST_I2F_RNE");
        maxwell_glsl_i2f_rne = ie && *ie ? atoi(ie) != 0 : g_vk.dq.i2f_rne_default;
        LOG("[vk] int -> float rounded to nearest even by hand %s (%s)\n", maxwell_glsl_i2f_rne ? "on" : "off",
            ie && *ie ? "GFXHOST_I2F_RNE" : "device fact");
    }
    {   // a fragment depth output that only ever holds gl_FragCoord.z left out (shader.h maxwell_glsl_depth_fragz): the
        // fixed-function depth is the same value, and the driver keeps early depth tests / HiZ for the draw. Default
        // on (draws with depth bias or a multisampled target keep it: ShaderKey.depth_keep); NXGLUE_DEBUG_FEATURE=fs_depth_fragz=0 off.
        const char *dz = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:fs_depth_fragz");
        maxwell_glsl_depth_fragz = !(dz && *dz) || atoi(dz) != 0;
        LOG("[vk] fragment depth = gl_FragCoord.z left out %s (%s)\n", maxwell_glsl_depth_fragz ? "on" : "off", dz && *dz ? "NXGLUE_DEBUG_FEATURE:fs_depth_fragz" : "default");
    }
    {   // fragment quad xor shuffles through fine derivatives (shader.h maxwell_glsl_quad_deriv) where the driver has no
        // subgroup shuffles in fragment shaders: Turnip on Adreno 6xx lists subgroups for compute only, and the shaders'
        // subgroupShuffleXor hung an Adreno 650 (same approach as LAS Recomp 786d9e9). The device policy's
        // NXGLUE_DEBUG_FEATURE=quad_deriv (its feature floor); NXGLUE_DEBUG_FEATURE=quad_deriv=1 / =0 overrides.
        VkPhysicalDeviceSubgroupProperties sgp = VKI(PhysicalDeviceSubgroupProperties);
        VkPhysicalDeviceProperties2 p2 = VKI(PhysicalDeviceProperties2, .pNext = &sgp);
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
        const char *qe = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:quad_deriv"), *from = "NXGLUE_DEBUG_FEATURE:quad_deriv";
        const char *qv = qe ? qe : vk_device_policy("NXGLUE_DEBUG_FEATURE:quad_deriv", &from);
        maxwell_glsl_quad_deriv = qv && atoi(qv) != 0;
        LOG("[vk] fragment quad shuffles %s (%s; subgroup stages %#x, operations %#x)\n",
            maxwell_glsl_quad_deriv ? "through derivatives" : "as subgroup shuffles", from, sgp.supportedStages,
            sgp.supportedOperations);
        // S2R SR_LANEID (translate.c s2r_lane, shader.h maxwell_subgroup_lane_stages): the stages whose subgroups have
        // the basic operations; elsewhere (Mali: vertex) the invocation is lane 0 of its warp
        static const struct { VkShaderStageFlags vk; int stage; } lmap[] = {
            {VK_SHADER_STAGE_VERTEX_BIT, STAGE_VERTEX}, {VK_SHADER_STAGE_FRAGMENT_BIT, STAGE_FRAGMENT},
            {VK_SHADER_STAGE_GEOMETRY_BIT, STAGE_GEOMETRY}, {VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, STAGE_TESS_CTRL},
            {VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, STAGE_TESS_EVAL}, {VK_SHADER_STAGE_COMPUTE_BIT, STAGE_COMPUTE}};
        uint32_t ls = 0;
        if (sgp.supportedOperations & VK_SUBGROUP_FEATURE_BASIC_BIT)
            for (size_t i = 0; i < sizeof lmap / sizeof *lmap; i++)
                if (sgp.supportedStages & lmap[i].vk) ls |= 1u << lmap[i].stage;
        maxwell_subgroup_lane_stages = ls;
        // SHFL (translate.c shfl_segment, shader.h maxwell_subgroup_shuffle_stages): those stages, when they shuffle too
        maxwell_subgroup_shuffle_stages = (sgp.supportedOperations & VK_SUBGROUP_FEATURE_SHUFFLE_BIT) ? ls : 0u;
        LOG("[vk] warp lanes from the subgroup: %s%s%s (subgroup size %u; lane 0 elsewhere)\n",
            ls & (1u << STAGE_VERTEX) ? "vertex " : "", ls & (1u << STAGE_FRAGMENT) ? "fragment " : "",
            ls & (1u << STAGE_COMPUTE) ? "compute" : ls ? "" : "none", sgp.subgroupSize);
        // fragment quad xors as subgroup quad swaps (translate.c quad_swap_fn, shader.h maxwell_subgroup_quad_stages):
        // the shuffle stages whose subgroups have the quad operations too
        maxwell_subgroup_quad_stages = (sgp.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT) ? maxwell_subgroup_shuffle_stages : 0u;
        const char *qs = gfxhost__getenv("GFXHOST_QUAD_SWAP");
        bool qon = !(qs && *qs) || atoi(qs) != 0;
        LOG("[vk] fragment quad xor shuffles %s (%s)\n",
            maxwell_glsl_quad_deriv ? "through derivatives"
            : !(maxwell_subgroup_quad_stages & (1u << STAGE_FRAGMENT)) ? "as subgroup shuffles (no fragment quad operations)"
            : qon ? "as subgroup quad swaps" : "as subgroup shuffles",
            qs && *qs ? "GFXHOST_QUAD_SWAP" : "default");
    }
    {   // gathers + half a subtexel (shader.h maxwell_glsl_gather_nudge_bits): Maxwell rounds a gather coordinate to
        // 1/256 texel before it picks the 2x2 footprint; Adreno's hardware doesn't (tools/gather_edge: Turnip moves the
        // footprint at the texel centre, RADV, libmali and PanVK half a subtexel below it, as Maxwell). The bias is
        // Ryujinx's (TexturePass.cs InsertCoordGatherBias, MIT) at the device's subTexelPrecisionBits. The device
        // policy's NXGLUE_DEBUG_FEATURE=gather_nudge; NXGLUE_DEBUG_FEATURE=gather_nudge=1 / =0 overrides.
        const char *ge = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gather_nudge"), *from = "NXGLUE_DEBUG_FEATURE:gather_nudge";
        const char *gv = ge ? ge : vk_device_policy("NXGLUE_DEBUG_FEATURE:gather_nudge", &from);
        uint32_t bits = g_vk.props.limits.subTexelPrecisionBits;
        maxwell_glsl_gather_nudge_bits = gv && atoi(gv) != 0 ? (int)(bits ? bits : 8) : 0;
        LOG("[vk] gather coordinates %s (%s; subTexelPrecisionBits %u)\n",
            maxwell_glsl_gather_nudge_bits ? "+ half a subtexel" : "as they are", from, bits);
    }
    // The command buffers of every slot, from the pool, before the recorder thread exists: from then on the pool and
    // the buffers are the recorder's (begun, recorded, ended and submitted in packet order)
    for (int i = 0; i < SUBS; i++) {
        VkCommandBuffer cbs[2];
        VkCommandBufferAllocateInfo ai = VKI(CommandBufferAllocateInfo, .commandPool = g_vk.pool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 2);
        VK_CHECK(vkAllocateCommandBuffers(g_vk.dev, &ai, cbs));
        gfxhost__cbstat_add(GFXHOST__CBS_CBS, 2);
        subs[i].main = cbs[0];
        subs[i].upload = cbs[1];
    }
    rec_set_pipe_resolver(pipe_resolve);
    rec_init(prof != 0);
}

void renderer_texture_scale(NvnTexture *t, float *sx, float *sy);
void renderer_texture_fraction(NvnTexture *t, float *fx, float *fy);  // (textures.c: the part the contents occupy)
bool renderer_texture_presented(NvnTexture *t);
bool renderer_texture_first_write(NvnTexture *t);
bool renderer_texture_level_fresh(NvnTexture *t);
bool renderer_texture_frame_fresh(NvnTexture *t);
void renderer_texture_mark_presented(NvnTexture *t);
uint64_t renderer_present_count(void);
void renderer_save_texture_tex(TexBackend *b, const char *path);
float pass_sx = 1, pass_sy = 1;
float vp_sx = 1, vp_sy = 1, vp_ox = 0, vp_oy = 0;
float tex_sc[2][64][2];
float tex_fr[2][64][2];  // per bound texture slot: the part of the texture the contents occupy (Dynamic)
uint32_t tex_wh[2][64][2];

// ================================================================== feedback snapshots (renderer.m resolve_feedback)
// A draw that samples a texture it also renders into (a colour target or the depth buffer). What counts is the
// subresources: a sampled view whose levels or layers miss every attachment of the texture reads the texture itself
// - a bloom or blur chain draws into level N while it samples level N-1 or N+1, which is no feedback at all. A view
// that names an attached subresource reads a snapshot instead: a copy, taken before the draw, of the levels the view
// names (of its first layer), through a view with the same levels, so lod > 0 reads land on their own level. Each
// level's copy is kept until something writes that level of the texture (a draw into it) or may have written all of
// it (clears, copies, compute), and reused until then. A view of level 0 alone takes the old path: a one-level copy.
// NXGLUE_DEBUG_TEST=feedback_levels=0: the old handling for every such read (a level-0 copy, a one-level view).
// Either way a draw's write ends only the copy of the level it renders into (12-12, waste audit W5): with
// feedback_levels=0 every copy is of level 0, which a draw into level N > 0 leaves as it was, so the copy stays good.
// Before, such a draw ended every level's copy: one game's bloom chain (draws into levels 1-4 of a 960x540 target that
// sample it) took the same level-0 copy 7 times a frame instead of once.
Feedback feedback[4];
int nfeedback;
uint64_t g_cur_fs_hash;
static NvnTexture *snap_tex[8];
static uint32_t snap_ok[8];     // the levels whose copy still matches the texture (bit l: level l)
static uint32_t snap_layer[8];  // the layer those copies were taken from
static VkImage snap_img[8];     // the image they were taken from (a texture whose image is made again starts over)
static const char *snap_why[8];
const char *snap_reason = "?";
void snapshots_invalidate(NvnTexture *t) {
    for (int i = 0; i < 8; i++) if ((!t || snap_tex[i] == t) && snap_ok[i]) { snap_ok[i] = 0; snap_why[i] = snap_reason; }
}
// a draw wrote level lv of t: only that level's copy is stale (any layer of it)
void snapshots_invalidate_level(NvnTexture *t, uint32_t lv) {
    uint32_t bit = lv < 32 ? 1u << lv : ~0u;
    for (int i = 0; i < 8; i++) if (snap_tex[i] == t && (snap_ok[i] & bit)) { snap_ok[i] &= ~bit; snap_why[i] = snap_reason; }
}
// NXGLUE_DEBUG_TEST=feedback_levels=1: opt in to the level copies; default 0 on every driver (2026-11-10): on Arm's
// driver vkCmdCopyImage left black and saturated tiles over a bloom chain (35 of 71 frames on an RK3588 with g29p1),
// which feedback_blit below now avoids; elsewhere the difference is a subtle bloom glow
int feedback_levels(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:feedback_levels"), *from = e && *e ? "NXGLUE_DEBUG_TEST:feedback_levels" : "default";
        on = e && *e ? atoi(e) != 0 : 0;
        LOG("[vk] feedback levels: %s (%s)\n", on ? "a copy of the levels the view names" : "a level-0 copy, as before", from);
    }
    return on;
}
// a clear (or a discard's clear) wrote level lv of t (32: every level), as an attachment: the copies of that level
// end, for t and for any texture whose copy was taken from t's image (one image shared by two textures); t NULL: every
// copy. Before 12-12 (waste audit W5) every clear ended every copy: one game clears render targets that have no image
// yet (their first use) between its bloom chain's reads, which took the same unchanged level-0 copy of the chain's
// texture 4 more times a frame. A texture with no image has no copy and shares none (draws end only their own).
static void snapshots_invalidate_cleared(NvnTexture *t, uint32_t lv) {
    if (!t) { snapshots_invalidate(NULL); return; }
    const TexBackend *b = t->backend;
    VkImage im = b ? b->image : VK_NULL_HANDLE;
    uint32_t bit = lv < 32 ? 1u << lv : ~0u;
    for (int i = 0; i < 8; i++)
        if ((snap_tex[i] == t || (im && snap_img[i] == im)) && (snap_ok[i] & bit)) { snap_ok[i] &= ~bit; snap_why[i] = snap_reason; }
}
// NXGLUE_DEBUG_FEATURE=feedback_blit: the setting, else the device-policy row (core default 0, LIBMALI 1). =1: a snapshot of more
// than one level of a colour texture is taken with one vkCmdBlitImage (nearest, same size) per level instead of
// vkCmdCopyImage. On Arm's driver (RK3588, g29p1) the copies of levels past 0 of a 5-level RGBA16F bloom chain held
// garbage that the bloom spread into black and saturated tiles (one game page 2, 71-frame bursts with
// NXGLUE_DEBUG_TEST=feedback_levels=1: 23-35 bad frames with copies, 0 with blits). STORAGE or MUTABLE_FORMAT on the snapshot
// image, a copy per level with its own barriers and full instead of split barriers all left the tiles (23-31 bad);
// sampling the texture itself or clearing new multi-level targets also gave 0
static int feedback_blit(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:feedback_blit"), *from = "NXGLUE_DEBUG_FEATURE:feedback_blit";
        const char *v = e && *e ? e : vk_device_policy("NXGLUE_DEBUG_FEATURE:feedback_blit", &from);
        on = v ? atoi(v) != 0 : 0;
        if (feedback_levels()) LOG("[vk] feedback level snapshots: %s (%s)\n", on ? "blits" : "copies", from);
    }
    return on;
}
// a format both ends of a blit can use (optimal tiling); the last answer is kept
static bool blit_format(VkFormat f) {
    static VkFormat last = VK_FORMAT_UNDEFINED;
    static bool ok;
    if (f != last) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &fp);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        ok = (fp.optimalTilingFeatures & need) == need;
        last = f;
    }
    return ok;
}
// (statistics, per interval) feedback reads by kind, and what the snapshots copied
static uint64_t fb_reads_disjoint, fb_reads_disjoint_mip, fb_reads_level0, fb_reads_mip, fb_copy_levels, fb_copy_bytes;
// NXGLUE_DEBUG_FEATURE=feedback_skip: the setting, else the device-policy row (core default 0; LIBMALI, TURNIP 1). =1 (after
// Ryujinx's tiler path, an idea only): a draw that samples the one
// level of an attachment it renders into samples the attachment itself - no snapshot copy and no pass restart. The
// image stays in the GENERAL layout and nothing orders the read after the pass's earlier writes: a sampled read inside
// a dynamic render pass can't take a by-region barrier (VK_KHR_dynamic_rendering_local_read covers input-attachment
// and attachment reads only) and VK_EXT_attachment_feedback_loop_layout is missing on libmali, so neither is used. The
// result is undefined by the spec: on a tiler the read sees the image as last stored (the pass's own draws not yet),
// elsewhere whatever the caches hold. Views of several levels that include the rendered one keep the snapshot.
// On by policy on the two tilers where it was measured clean (one game, 2026-11-11/12: title and level frames
// with no damage, image comparisons within run-to-run spread): Arm's Mali driver (RK3588, level page GPU 13.3 ->
// 11.3 ms, title 11.7 -> 10.2) and Turnip (Adreno 643, level 12.6 -> 11.6 ms, 53 -> 57 fps). Off on PanVK: its title
// showed frames of coloured blocks with it (gate 5, 2 of 6 frames; none in 178 later frames, cause not found).
int fb_skip_v = -1;
static uint64_t fb_skipped;
static bool fb_skip(void) {
    if (fb_skip_v < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:feedback_skip"), *from = "NXGLUE_DEBUG_FEATURE:feedback_skip";
        const char *v = e && *e ? e : vk_device_policy("NXGLUE_DEBUG_FEATURE:feedback_skip", &from);
        fb_skip_v = v && atoi(v) != 0;
        if (fb_skip_v) LOG("[vk] feedback reads sample the attachment itself: no snapshot, no pass restart (%s)\n", from);
    }
    return fb_skip_v;
}

typedef struct { NvnTexture *key; TexBackend copy; uint64_t used, frame; } Snap;  // (frame: the frame of its last use)
static Snap snaps[16];
static int nsnaps;
static uint64_t snap_clock, fb_snap_images;  // (the slots' last use, for the choice below; images made in all, for the stats)

// ---- Deferred binds, array form (nvnCommandBuffer*Deferred, NVN 55): the game may fill its handle array after the
// call, before the GPU runs the commands. The record keeps the copy made at recording and the array's address (x[3],
// tagged DEFERRED_ARRAY_TAG in x[4]). GFXHOST_DEFERRED_BIND (a profile value): 1 = replay reads the game's array again;
// 0 = the copy at recording (as before). Either way the first records whose array changed since recording are logged.
static uint64_t db_records, db_changed, db_zero_then_set;
static const void *deferred_bind_src(const CmdRec *r, const void *x) {
    static int late = -1;
    if (late < 0) { const char *e = gfxhost__getenv("GFXHOST_DEFERRED_BIND"); late = e && atoi(e) == 1; LOG("[vk] deferred binds (array form): %s\n", late ? "read at replay" : "copy at recording"); }
    const void *g = (const void *)(uintptr_t)r->x[3];
    uint32_t n = r->x[2] > 32 ? 32 : (uint32_t)r->x[2];
    if (!g || !n) return x;
    db_records++;
    if (memcmp(g, x, n * 8)) {
        bool zero = true;
        for (uint32_t i = 0; i < n * 8; i++) if (((const uint8_t *)x)[i]) { zero = false; break; }
        db_changed++; if (zero) db_zero_then_set++;
        if (db_changed <= 8 || !(db_changed & (db_changed - 1)))
            LOG("[vk] deferred bind op %u stage %llu first %llu count %u: array changed since recording (%s; %llu of %llu records, %llu were all 0)\n",
                r->op, (unsigned long long)r->x[0], (unsigned long long)r->x[1], n, zero ? "was all 0" : "was set",
                (unsigned long long)db_changed, (unsigned long long)db_records, (unsigned long long)db_zero_then_set);
    }
    return late ? g : x;
}
// ---- a shader texture's handle. Bound (ShaderTexture.handle_offset): the 64-bit handle the game bound at that offset
// of the texture handle buffer (c[2], from offset 0x20). Bindless (ShaderTexture.bindless: TEX.B / TXQ.B / TMML.B /
// TLD4.B / TLD.B whose handle the translator traced to a uniform buffer): the 32-bit handle word at bindless_offset
// of hardware constant buffer bindless_cbuf (c[3 + k] = NVN uniform buffer k), read here, at draw record. Command
// order holds: CMD_UPDATE_UNIFORM_BUFFER writes guest memory when the replay reaches it, so every inline update
// earlier in the command buffer is in the word read and none after it is. A word that can't be read (no buffer bound
// there, past its end) is handle 0; texture_info gives a handle with no texture behind it the dummy view and the
// default sampler, and counts it (bindless_invalid: logged the first times, never fatal).
uint64_t bindless_reads, bindless_invalid;
uint64_t shader_texture_handle(int stage, const ShaderTexture *st_) {
    if (!st_->bindless) {
        int slot = ((int)st_->handle_offset - 0x20) / 8;  // 64-bit handles from offset 0x20
        return (slot >= 0 && slot < 32) ? st.tex[stage][slot] : 0;
    }
    bindless_reads++;
    int idx = (int)st_->bindless_cbuf - 3;
    Range r = (stage >= 0 && stage < 6 && idx >= 0 && idx < 18) ? st.ubuf[stage][idx] : (Range){0, 0};
    if (!r.addr || (r.size && (uint64_t)st_->bindless_offset + 4 > r.size)) return 0;
    uint32_t w;
    memcpy(&w, (const uint8_t *)(uintptr_t)r.addr + st_->bindless_offset, 4);
    return w;
}

// Stencil sampling: the texture slots (< 16) of si whose bound texture is a depth / stencil one read in NVN's stencil
// mode (nvn_ds_mode 1: the view's mode, else the texture's; a stencil-only texture always) - the ShaderKey stencil
// mask for the stage. draw_ asks only once nvn_stencil_mode_seen is set (objects.c). Shadow, pool (Tier C), image and
// buffer slots never: a pool slot keeps sampling depth (texture_info logs it once).
bool stencil_sample_on(void) {  // NXGLUE_DEBUG_FEATURE=stencil_sample=0: off (depth reads, as before)
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:stencil_sample"); on = !e || atoi(e) != 0; LOG("[vk] stencil sampling: %s\n", on ? "on" : "off (NXGLUE_DEBUG_FEATURE=stencil_sample=0)"); }
    return on;
}
uint32_t stencil_slots(int stage, ShaderInfo *si) {
    uint32_t m = 0;
    int n = si ? (si->ntex < 16 ? si->ntex : 16) : 0;
    for (int i = 0; i < n; i++) {
        ShaderTexture *t = &si->tex[i];
        if (t->pool || t->shadow || t->is_image || t->type == TEXTYPE_BUFFER) continue;
        NvnTexEntry *e = shader_texture_entry(stage, t);
        if (!e || !e->tex || !renderer_format_has_stencil(e->tex->format)) continue;
        if (e->tex->format == 0x31 || nvn_ds_mode(e->tex, &e->view, e->has_view) == 1) m |= 1u << i;
    }
    return m;
}
#include "frameskip_exec.h"  // (NXGLUE_DEBUG_TEST=frameskip: the tick graph and the skipped ticks draws)

static bool is_attachment(NvnTexture *t) {
    if (!t) return false;
    if (t == st.rt.depth) return true;
    for (int i = 0; i < st.rt.ncolor; i++) if (t == st.rt.color[i]) return true;
    return false;
}

// ------------------------------------------------------------------ tile census (NXGLUE_DEBUG_LOG=tile_census=1, log only)
// Mali and Adreno are tilers: each pass that loads its attachments reads them into tile memory and each store writes
// them back. This counts, per frame, what passes do with their attachments (logged with the stats, "[tiles]"), to
// find loads and stores that need not happen: empty passes, passes that reopen the targets the last one had, loads a
// full clear at the pass's start makes pointless, stores nothing reads before the next clear, and what the game's
// discards are followed by. It changes nothing. Attachments are tracked by image (TexBackend): a read of any level
// or layer counts as a read of the whole image. Reads it sees: draws' sampled textures, a pass's first draw (its
// attachments), copies, presents; compute dispatches are counted, not resolved.
enum { TC_SLOTS = 10, TC_DEPTH = 8, TC_STENCIL = 9 };
typedef struct {
    VkImageView v[TC_SLOTS];
    TexBackend *b[TC_SLOTS];
    uint8_t load[TC_SLOTS];  // VkAttachmentLoadOp + 1 (0: no attachment)
    uint32_t n, w, h;
} TcPass;
static TcPass tc_cur, tc_prev, tc_prev2;
static bool tc_prev_empty, tc_have_prev;
static int tc_prev_line;

static uint32_t tc_draws, tc_clears;  // in the open pass
static uint16_t tc_touched;           // attachments the open pass has resolved (a draw, a clear) since it began
static uint32_t tc_lines[16384];
__typeof__(tc) tc;
static bool tc_s_used;  // the open pass tests or clears stencil
static uint64_t tc_frame0;
// per image: 1 = stored and not read since, 2 = discarded (and how: 4 colour), 8 = the discard's draws-after log done
enum { TCS_STORED = 1, TCS_DISC = 2, TCS_DISC_COLOR = 4 };
#define TC_MAP 8192
// (sten: stencil tested or cleared at least once; wsub: the submission a pass last stored it in)
static struct { TexBackend *b; uint8_t s, sten; uint32_t disc_no; uint64_t wsub; } tc_map[TC_MAP];
static int tc_ndisc_logged, tc_nout_logged;
static uint32_t tc_last;  // (tc_state's entry)
static uint8_t *tc_state(TexBackend *b, uint32_t **no) {
    if (!b) return NULL;
    uint32_t h = (uint32_t)(((uintptr_t)b >> 4) * 2654435761u) & (TC_MAP - 1);
    for (int p = 0; p < 64; p++, h = (h + 1) & (TC_MAP - 1)) {
        if (tc_map[h].b == b || !tc_map[h].b) {
            tc_map[h].b = b;
            if (no) *no = &tc_map[h].disc_no;
            tc_last = h;
            return &tc_map[h].s;
        }
    }
    return NULL;
}
static void tc_outcome(TexBackend *b, uint32_t no, const char *what) {
    if (tc_nout_logged++ < 60)
        LOG("[tiles] discard #%u (%ux%u fmt %d) then %s, frame %llu\n", no, b->width, b->height, b->format, what,
            (unsigned long long)renderer_present_count());
}
void tc_read(TexBackend *b, const char *why) {
    uint32_t *no = NULL;
    uint8_t *s = tc_state(b, &no);
    if (!s) return;
    if (*s & TCS_STORED) tc.store_read++;
    if (*s & TCS_DISC) { tc.disc_read++; tc_outcome(b, *no, why); }
    *s = 0;
}
static void tc_over(TexBackend *b, const char *why) {
    uint32_t *no = NULL;
    uint8_t *s = tc_state(b, &no);
    if (!s) return;
    if (*s & TCS_STORED) tc.store_wasted++;
    if (*s & TCS_DISC) { tc.disc_over++; tc_outcome(b, *no, why); }
    *s = 0;
}
void vk_tc_read_backend(TexBackend *b, const char *why) { if (tc_on > 0) tc_read(b, why); }

void tc_begin(const VkRenderingAttachmentInfo *ca, uint32_t ncolor, bool placed, const VkRenderingAttachmentInfo *da,
                     const VkRenderingAttachmentInfo *sa, uint32_t w, uint32_t h) {
    memset(&tc_cur, 0, sizeof tc_cur);
    tc_cur.n = ncolor; tc_cur.w = w; tc_cur.h = h;
    for (uint32_t i = 0; i < ncolor && i < 8 && !placed; i++) {
        if (!ca[i].imageView) continue;
        tc_cur.v[i] = ca[i].imageView;
        tc_cur.b[i] = st.rt.color[i] ? st.rt.color[i]->backend : NULL;
        tc_cur.load[i] = (uint8_t)(ca[i].loadOp + 1);
    }
    TexBackend *db = st.rt.depth ? st.rt.depth->backend : NULL;
    if (da) tc_cur.v[TC_DEPTH] = da->imageView, tc_cur.b[TC_DEPTH] = db, tc_cur.load[TC_DEPTH] = (uint8_t)(da->loadOp + 1);
    if (sa) tc_cur.v[TC_STENCIL] = sa->imageView, tc_cur.b[TC_STENCIL] = db, tc_cur.load[TC_STENCIL] = (uint8_t)(sa->loadOp + 1);
    tc_draws = tc_clears = 0;
    tc_touched = 0;
    tc_s_used = false;
    tc.passes++;
    for (int i = 0; i < 8; i++)  // (one image bound twice: two colour slots, or colour and depth)
        for (int j = i + 1; j < TC_SLOTS - 1; j++)
            if (tc_cur.b[i] && tc_cur.b[i] == tc_cur.b[j]) { tc.dup_att++; i = j = TC_SLOTS; }
    for (int i = 0; i < TC_SLOTS; i++) {
        if (!tc_cur.load[i]) continue;
        if (i == TC_STENCIL && tc_cur.b[i] == tc_cur.b[TC_DEPTH] && tc_cur.load[TC_DEPTH]) continue;  // (one image)
        if (tc_cur.load[i] - 1 == VK_ATTACHMENT_LOAD_OP_LOAD) tc.loads++;
        else { tc_over(tc_cur.b[i], "a pass that clears it at load"); tc_touched |= 1u << i; }
    }
    bool same = tc_have_prev && !memcmp(tc_cur.v, tc_prev.v, sizeof tc_cur.v) && tc_cur.n == tc_prev.n &&
                tc_cur.w == tc_prev.w && tc_cur.h == tc_prev.h;
    if (same) {
        tc.same_prev++;
        if (tc_prev_line == tc_begin_line) tc.same_prev_direct++;
    }
    if (tc_have_prev && tc_prev_empty && !memcmp(tc_cur.v, tc_prev2.v, sizeof tc_cur.v) && tc_cur.w == tc_prev2.w &&
        tc_cur.h == tc_prev2.h)
        tc.aba++;
}
// the open pass's first use of attachment i: a draw reads it (blending, depth tests), a full clear overwrites it
static void tc_touch(int i, bool full_clear) {
    if (!tc_cur.load[i] || (tc_touched & (1u << i))) return;
    tc_touched |= 1u << i;
    if (tc_cur.load[i] - 1 != VK_ATTACHMENT_LOAD_OP_LOAD) return;
    if (i == TC_STENCIL && tc_cur.b[i] == tc_cur.b[TC_DEPTH] && tc_cur.load[TC_DEPTH]) return;
    if (full_clear) { tc.loads_cleared++; tc_over(tc_cur.b[i], "a full clear at a pass's start"); }
    else tc_read(tc_cur.b[i], "a pass that loads it and draws");
}
static void tc_sten_use(void) {
    if (tc_s_used || !tc_cur.load[TC_STENCIL] || !tc_cur.b[TC_STENCIL]) return;
    tc_s_used = true;
    if (tc_state(tc_cur.b[TC_STENCIL], NULL)) tc_map[tc_last].sten = 1;
}
void tc_draw(Prog *pr, bool sten) {
    if (tc_on <= 0) return;
    tc_draws++;
    if (sten) tc_sten_use();
    for (int i = 0; i < TC_SLOTS; i++) {
        uint32_t *no = NULL;
        uint8_t *s = tc_cur.b[i] && !(tc_touched & (1u << i)) ? tc_state(tc_cur.b[i], &no) : NULL;
        if (s && (*s & TCS_DISC)) {  // (a discard earlier in this pass, then a draw into it: drawn over a discarded target)
            tc.disc_then_draw++;
            tc_outcome(tc_cur.b[i], *no, i >= TC_DEPTH ? (st.ds[0] ? "a draw in the same pass (depth test on)"
                                                                    : "a draw in the same pass (depth test off)")
                                                       : "a draw in the same pass");
            *s &= (uint8_t)~(TCS_DISC | TCS_DISC_COLOR);
            tc_touched |= 1u << i;
            continue;
        }
        if (i >= TC_DEPTH && !st.ds[0] && !st.ds[3]) {
            // (no depth or stencil test: the draw doesn't read the attachment; writing without a test overwrites
            // what it covers, which the census can't measure, so the attachment stays unresolved)
            continue;
        }
        tc_touch(i, false);
    }
    ShaderInfo *infos[2] = {pr->vi, pr->fi};
    for (int sg = 0; sg < 2; sg++)
        for (int k = 0; k < infos[sg]->ntex; k++) {
            NvnTexture *t = shader_texture_object(sg, &infos[sg]->tex[k]);
            if (t && t->backend && tc_state(t->backend, NULL)) {  // (what lm3-recomp's Adreno 650 rule would copy)
                tc.samp++;
                if (tc_map[tc_last].wsub == submit_seq + 1) tc.samp_wsub++;
            }
            tc_read_tex(t, "a draw samples it");
            // (a feedback loop: the draw samples one of its own attachments - resolve_feedback's snapshots)
            if (t && t == st.rt.depth) { if (st.ds[0] && st.ds[1]) tc.fb_depth_w++; else tc.fb_depth_r++; }
            else if (t) for (int i = 0; i < st.rt.ncolor; i++) if (t == st.rt.color[i]) { tc.fb_color++; break; }
        }
}
void tc_clear(int index, bool depth, bool stencil, bool full) {
    tc_clears++;
    if (full) tc.clears_full++; else tc.clears_part++;
    if (index >= 0 && index < 8) tc_touch(index, full);
    if (depth) tc_touch(TC_DEPTH, full);
    if (stencil) tc_touch(TC_STENCIL, full), tc_sten_use();
    if (!full) tc.partial_loads++;
}
void tc_end(int line) {
    if (line >= 0 && line < 16384) tc_lines[line]++;
    bool empty = !tc_draws && !tc_clears;
    if (empty) {
        tc.empty++;
        bool clearop = false;
        for (int i = 0; i < TC_SLOTS; i++) clearop |= tc_cur.load[i] && tc_cur.load[i] - 1 != VK_ATTACHMENT_LOAD_OP_LOAD;
        if (clearop) tc.empty_clearop++;
        for (int i = 0; i < TC_SLOTS; i++)
            if (tc_cur.load[i] && !(tc_touched & (1u << i))) tc.loads_empty++;
    }
    if (tc_cur.load[TC_STENCIL] && tc_cur.b[TC_STENCIL]) {  // (passes that load / store a stencil nothing tests)
        tc.s_pass++;
        if (tc_s_used) tc.s_used++;
        else if (tc_state(tc_cur.b[TC_STENCIL], NULL) && !tc_map[tc_last].sten) tc.s_never++;
    }
    for (int i = 0; i < TC_SLOTS; i++) {
        if (!tc_cur.load[i] || !tc_cur.b[i]) continue;
        if (i == TC_STENCIL && tc_cur.b[i] == tc_cur.b[TC_DEPTH] && tc_cur.load[TC_DEPTH]) continue;
        tc.stores++;
        uint8_t *s = tc_state(tc_cur.b[i], NULL);
        if (s && !(empty && !(tc_touched & (1u << i)))) *s |= TCS_STORED, tc_map[tc_last].wsub = submit_seq + 1;
    }
    tc_prev2 = tc_prev;
    tc_prev = tc_cur;
    tc_prev_empty = empty;
    tc_prev_line = line;
    tc_have_prev = true;
}
// a discard of colour attachment `index` (-1: depth / stencil): where it falls in its pass, then (tc_read / tc_over /
// tc_draw) what follows it
static void tc_discard(int index) {
    if (tc_on <= 0) return;
    int slot = index >= 0 ? index : TC_DEPTH;
    TexBackend *b = index >= 0 ? (index < st.rt.ncolor && st.rt.color[index] ? st.rt.color[index]->backend : NULL)
                               : (st.rt.depth ? st.rt.depth->backend : NULL);
    if (index >= 0) tc.dc++; else tc.dds++;
    if (!b) return;
    bool open = in_pass && !st.rt_dirty && tc_cur.b[slot] == b;
    const char *where = !open ? "outside its pass" : !tc_draws && !tc_clears ? "at its pass's start" : "after the pass's draws";
    if (!open) tc.disc_end++; else if (!tc_draws && !tc_clears) tc.disc_start++; else tc.disc_mid++;
    uint32_t *no = NULL;
    uint8_t *s = tc_state(b, &no);
    if (!s) return;
    static uint32_t nd;
    *no = ++nd;
    *s |= TCS_DISC | (index >= 0 ? TCS_DISC_COLOR : 0);
    if (open) tc_touched &= (uint16_t)~(1u << slot);  // (the next draw in this pass counts as drawing over it)
    if (tc_ndisc_logged++ < 60)
        LOG("[tiles] discard #%u %s %d: %ux%u fmt %d, %s (%u draws, %u clears before), frame %llu\n", nd,
            index >= 0 ? "colour" : "depth/stencil", index, b->width, b->height, b->format, where, tc_draws, tc_clears,
            (unsigned long long)renderer_present_count());
}
static void tc_dispatch(void) {
    if (tc_on <= 0) return;
    tc.dispatches++;
    for (int i = 0; i < TC_MAP; i++) if (tc_map[i].b && (tc_map[i].s & TCS_DISC)) { tc.disc_dispatch++; break; }
}
static void tc_stats(void) {
    if (tc_on <= 0) return;
    uint64_t f = renderer_present_count(), nf = f - tc_frame0 ? f - tc_frame0 : 1;
    tc_frame0 = f;
    double d = (double)nf;
    LOG("[tiles] %llu frames, per frame: passes %.1f (empty %.1f, of them with a clear load %.1f; same attachments as the "
        "pass before %.1f, right after it %.1f; A-empty B-A %.1f) | loads %.1f (cleared whole at the start %.1f, in empty "
        "passes %.1f) | stores %.1f (read later %.1f, cleared / overwritten before any read %.1f) | clears whole %.1f partial %.1f"
        " | discards colour %.2f depth %.2f (at a pass start %.2f, after draws %.2f, outside the pass %.2f; then drawn over in "
        "the pass %.2f, read %.2f, cleared %.2f; dispatches while one is pending %.2f) | dispatches %.1f | passes with one image "
        "bound twice %.2f | draws sampling their own colour target %.1f, depth target (depth writes on) %.1f, (off) %.1f | lazy "
        "begin: clears folded into load ops %.1f, passes not recorded %.1f | texture clears held %.1f, as load ops %.1f, done "
        "%.1f (sampled %.1f, other view / size %.1f, copy %.1f, compute / images %.1f, present %.1f, full %.1f) | discards honoured %.2f, loads skipped %.2f | stencil DONT_CARE %.1f, passes begun again %.2f, stencils put back %.2f | passes with stencil %.1f (testing / clearing it "
        "%.1f, on an image never stencil-tested %.1f) | sampled targets %.1f (rendered in this submission %.1f) | ends:",
        (unsigned long long)nf, tc.passes / d, tc.empty / d, tc.empty_clearop / d, tc.same_prev / d, tc.same_prev_direct / d,
        tc.aba / d, tc.loads / d, tc.loads_cleared / d, tc.loads_empty / d, tc.stores / d, tc.store_read / d, tc.store_wasted / d,
        tc.clears_full / d, tc.clears_part / d, tc.dc / d, tc.dds / d, tc.disc_start / d, tc.disc_mid / d, tc.disc_end / d,
        tc.disc_then_draw / d, tc.disc_read / d, tc.disc_over / d, tc.disc_dispatch / d, tc.dispatches / d, tc.dup_att / d,
        tc.fb_color / d, tc.fb_depth_w / d, tc.fb_depth_r / d, stat_lazy_folded / d, stat_lazy_elided / d,
        stat_ctd_held / d, stat_ctd_folded / d, stat_ctd_done / d, stat_ctd_why[0] / d, stat_ctd_why[1] / d,
        stat_ctd_why[2] / d, stat_ctd_why[3] / d, stat_ctd_why[4] / d, stat_ctd_why[5] / d, stat_hd_marked / d, stat_hd_used / d, stat_sops_dc / d, stat_sops_reopen / d, stat_sops_restored / d, tc.s_pass / d, tc.s_used / d, tc.s_never / d,
        tc.samp / d, tc.samp_wsub / d);
    stat_hd_marked = stat_hd_used = 0;
    stat_sops_dc = stat_sops_reopen = stat_sops_restored = 0;
    stat_ctd_held = stat_ctd_folded = stat_ctd_done = 0;
    memset(stat_ctd_why, 0, sizeof stat_ctd_why);
    stat_lazy_folded = stat_lazy_elided = 0;
    for (int l = 0; l < 16384; l++) if (tc_lines[l]) LOG(" %d:%.1f", l, tc_lines[l] / d);
    LOG("\n");
    memset(&tc, 0, sizeof tc);
    memset(tc_lines, 0, sizeof tc_lines);
}

// true when one of this draw's attachments (colour targets, depth) is t at a level in lv0..lv0+nlv-1 and a layer in
// ly0..ly0+nly-1: the draw writes a subresource the sampled view names (3D: every slice counts as named)
static bool attachment_overlaps(NvnTexture *t, const TexBackend *b, uint32_t lv0, uint32_t nlv, uint32_t ly0, uint32_t nly) {
    bool slices = b->base_type == VK_IMAGE_VIEW_TYPE_3D;
    for (int i = -1; i < st.rt.ncolor; i++) {
        const NvnTextureView *v;
        if (i < 0) { if (st.rt.depth != t) continue; v = st.rt.has_dview ? &st.rt.dview : NULL; }
        else { if (st.rt.color[i] != t) continue; v = st.rt.has_cview[i] ? &st.rt.cview[i] : NULL; }
        uint32_t lv = v && (v->setmask & 1) ? v->base_level : 0, ly = v && (v->setmask & 2) ? v->min_layer : 0;
        if (lv >= b->levels) lv = b->levels - 1;
        if (lv >= lv0 && lv < lv0 + nlv && (slices || (ly >= ly0 && ly < ly0 + nly))) return true;
    }
    return false;
}

// Which slot a texture without one takes. The 16 slots used to go round in turn once all were taken, and a slot
// whose image had another shape made its image again: One game (page 2, x86 RADV) made ~11k snapshot images in
// 150 s that way, ~74 a second, nearly all on a shape change. Now, as DKRecomp keeps one snapshot per image shape
// (runtime/gfx/vk_draw.c, the feedback snapshot list; github.com/Duduzinhoextrem/DKRECOMP @ df6daff, MIT, Copyright (c)
// 2026 Eduardo Lima; the idea only, written here), a slot whose image already has the shape is taken first:
// a slot whose texture is gone (vk_alias_texture_destroyed), a slot never used, any slot whose texture is gone,
// the least recently used slot of that shape, the least recently used slot. The current draw's own snapshots are
// never taken. NXGLUE_DEBUG_SHOT=snapshot_shapes=0: the slots in turn, as before.
// Idle slots first (NXGLUE_DEBUG_SHOT=snapshot_idle, default on): after a freed slot of the shape and a never used one, a slot of
// the shape whose live texture has not used it for 2 frames or more; then, when no slot has the shape, the least
// recently used slot of any other shape, freed or live; a live slot of the shape in use (last 2 frames) comes last.
// One game's title on PanVK (the game's dynamic resolution at ~50 fps): 7 of the 16 slots held live targets of
// earlier resolution steps nobody read any more (idle 400+ frames), and short-lived targets made anew every ~13 frames
// while the last ones were still alive took the freed slots of the other shapes in turn (first found), so they
// remade images all the time (~330 in a 240 s run; libmali at 60 fps: 6). A live texture that loses its slot copies
// again on its next feedback read, as it does after any write.
static bool snap_fits(const TexBackend *d, const TexBackend *src, uint32_t nlevels) {
    return d->image && d->width == src->width && d->height == src->height && d->format == src->format &&
           d->samples == src->samples && d->levels >= nlevels;
}
// (NXGLUE_DEBUG_SHOT=snapshot_log=<n>) the first n snapshot images made, with why: "chosen" (snapshot_slot's choice for a
// texture without a slot: never used, a freed texture's slot of another shape, the least recently used slot of another
// shape) or "own slot" (the texture had the slot already and its shape changed), and the shape the slot's image had
static int snap_log_n(void) {
    static int n = -2;
    if (n == -2) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_SHOT:snapshot_log"); n = e ? atoi(e) : 0; }
    return n;
}
static int snap_rank_last;         // (snapshot_slot's last choice, for the log)
static uint64_t snap_why_n[2][7];  // (images made: [own slot][rank])
static Snap *snapshot_slot(const TexBackend *src, uint32_t nlevels) {
    static int shapes = -1, idle = -1;
    if (shapes < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_SHOT:snapshot_shapes"); shapes = !e || atoi(e) != 0; }
    if (idle < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_SHOT:snapshot_idle"); idle = !e || atoi(e) != 0; }
    uint64_t now = renderer_present_count();
    if (!shapes) {
        if (nsnaps < 16) return &snaps[nsnaps++];
        static int rr;
        return &snaps[rr++ & 15];
    }
    Snap *best = NULL;
    int rank = 7;  // (lower is better: 0 freed, shape; 1 never used; 2 idle 2+ frames, shape; 3 least recently used, other
                   // shape (idle on); 4 least recently used, shape; 5 least recently used live, other shape (idle off))
    for (int i = 0; i < 16; i++) {
        Snap *s = &snaps[i];
        if (i >= nsnaps) { if (rank > 1) best = s, rank = 1; break; }  // (never used: no image yet)
        bool mine = false;
        for (int k = 0; k < nfeedback; k++) mine |= s->key && feedback[k].tex == s->key;
        if (mine) continue;
        bool fits = snap_fits(&s->copy, src, nlevels);
        int r;
        if (idle) r = !fits ? 3 : !s->key ? 0 : now - s->frame >= 2 ? 2 : 4;
        else r = !s->key ? (fits ? 0 : 2) : fits ? 4 : 5;  // (as before: freed slots of other shapes first found)
        if (r < rank || (r == rank && r >= (idle ? 2 : 4) && s->used < best->used)) best = s, rank = r;
    }
    if (!best) { static int rr; best = &snaps[rr++ & 15]; rank = 6; }  // (every slot is this draw's: cannot happen with 4)
    if (best == &snaps[nsnaps]) nsnaps++;
    snap_rank_last = rank;
    return best;
}

// t's snapshot image, with at least nlevels levels (made or remade as needed). *fresh: no earlier copy is in it.
static TexBackend *snapshot_image(NvnTexture *t, TexBackend *src, uint32_t nlevels, bool *fresh) {
    Snap *s = NULL;
    *fresh = false;
    for (int i = 0; i < nsnaps; i++) if (snaps[i].key == t) s = &snaps[i];
    bool own = s != NULL;
    NvnTexture *was_key = NULL;
    if (!s) {
        snap_rank_last = 6;
        s = snapshot_slot(src, nlevels);
        was_key = s->key;
        s->key = t;
        *fresh = true;  // (an image left by another texture holds nothing of t's)
    }
    s->used = ++snap_clock;
    s->frame = renderer_present_count();
    TexBackend *d = &s->copy;
    uint32_t ow = d->image ? d->width : 0, oh = d->image ? d->height : 0, ofm = d->format, olv = d->levels;
    if (d->image && (d->width != src->width || d->height != src->height || d->format != src->format || d->levels < nlevels))
        vk_image_drop(d);  // (resolution change)
    if (!d->image) {
        *fresh = true;
        fb_snap_images++;
        int rk = own ? 0 : snap_rank_last == 1 || snap_rank_last == 6 ? snap_rank_last : was_key ? 5 : 2;
        snap_why_n[own][rk]++;
        if ((int)fb_snap_images <= snap_log_n())
            LOG("[vk] snapshot image %llu (frame %llu): tex %p %ux%u fmt %d levels %u, slot %d %s, its image was %ux%u fmt %d "
                "levels %u%s\n", (unsigned long long)fb_snap_images, (unsigned long long)renderer_present_count(), (void *)t,
                src->width, src->height, src->format, nlevels, (int)(s - snaps), own ? "own slot (shape changed)" : "chosen", ow,
                oh, ofm, olv, own ? "" : rk == 1 ? " (never used)" : rk == 2 ? " (a freed texture's)" :
                rk == 5 ? " (least recently used, texture live)" : " (none free)");
        if ((int)fb_snap_images <= snap_log_n() && fb_snap_images > 16) {  // (and the slots: shape, live / freed, frames idle)
            char line[1024];
            int n = 0;
            for (int i = 0; i < nsnaps && n < (int)sizeof line - 48; i++)
                n += snprintf(line + n, sizeof line - n, " %d:%ux%u/%d%s%llu", i, snaps[i].copy.width, snaps[i].copy.height,
                              snaps[i].copy.format, snaps[i].key ? "L" : "F",
                              (unsigned long long)(renderer_present_count() - snaps[i].frame));
            LOG("[vk]   slots (shape, L live / F freed, frames since use):%s\n", line);
        }
        if (nlevels > 1) nlevels = src->levels;  // (a level range past 0: the whole chain, so later ranges fit too)
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = src->format,
                                .extent = {src->width, src->height, 1}, .mipLevels = nlevels, .arrayLayers = 1,
                                .samples = (VkSampleCountFlagBits)src->samples, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL));
        if (d->mem) { VmaAllocationInfo mi_; vmaGetAllocationInfo(g_vk.vma, d->mem, &mi_); gfxhost__memtrace_note("image exec.c:2733", mi_.size, -2); }
        d->format = src->format; d->width = src->width; d->height = src->height; d->depth = 1; d->layers = 1; d->levels = nlevels;
        d->samples = src->samples; d->aspect = src->aspect; d->base_type = VK_IMAGE_VIEW_TYPE_2D;
        vk_image_init_layout(vk_cmd(), d->image, d->aspect);
    }
    return d;
}

// (debug frames) a depth image's depth values as a greyscale PGM, stretched over its own min..max
static void debug_save_depth(TexBackend *b, const char *path) {
    if (!b || !b->image || !(b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || b->format != VK_FORMAT_D32_SFLOAT_S8_UINT) return;
    uint64_t n = (uint64_t)b->width * b->height;
    VkSpan out = vk_readback(n * 4);
    VkCommandBuffer cb = vk_cmd();
    BAR_FULL(cb, B_D16);
    VkBufferImageCopy c = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
                           .imageExtent = {b->width, b->height, 1}};
    rec_CmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    renderer_flush();
    vk_readback_sync(n * 4);
    const float *d = out.ptr;
    float lo = 1e30f, hi = -1e30f;
    for (uint64_t i = 0; i < n; i++) { if (d[i] < lo) lo = d[i]; if (d[i] > hi) hi = d[i]; }
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P5 %u %u 255\n", b->width, b->height);
    for (uint64_t i = 0; i < n; i++) fputc(hi > lo ? (int)((d[i] - lo) / (hi - lo) * 255.0f) : 0, f);
    fclose(f);
    LOG("[vk] saved %s (%ux%u depth %.6f..%.6f)\n", path, b->width, b->height, lo, hi);
}

// (debug) NXGLUE_DEBUG_TRACE=copy_trace=<frame>: draws' attachments / sampled textures, copies and snapshots of that frame ("[ct]")
bool exec_ct_on(void) {
    static const char *e = (const char *)1;
    if (e == (const char *)1) e = gfxhost__getenv("NXGLUE_DEBUG_TRACE:copy_trace");
    if (!e) return false;
    static uint64_t memo_f = ~0ull;
    static bool memo;
    uint64_t f = renderer_present_count();
    if (f == memo_f) return memo;
    memo_f = f;
    memo = false;
    for (const char *p = e; *p;) {
        if ((uint64_t)strtoll(p, (char **)&p, 10) == f) { memo = true; break; }
        if (*p == ',') p++; else break;
    }
    if (memo) LOG("[ct] ===== frame %llu\n", (unsigned long long)f);
    return memo;
}
void exec_ct_draw(Prog *pr, const char *what) {
    static TexBackend *ct_post;  // (NXGLUE_DEBUG_TRACE=ct_dump_tex) a dumped draw's colour target 0, saved at the next draw: its result
    if (ct_post) {
        static int np;
        char path[160];
        snprintf(path, sizeof path, "build/ctd_%llu_post%03d.png", (unsigned long long)renderer_present_count(), np++);
        renderer_save_texture_tex(ct_post, path);
        ct_post = NULL;
    }
    LOG("[ct] %s fs %016llx rt", what, (unsigned long long)g_cur_fs_hash);
    for (int i = 0; i < st.rt.ncolor; i++) if (st.rt.color[i]) LOG(" c%d=%p/%#x", i, (void *)st.rt.color[i], st.rt.color[i]->format);
    if (st.rt.depth) LOG(" d=%p/%#x%s", (void *)st.rt.depth, st.rt.depth->format, st.ds[0] && st.ds[1] ? "W" : "");
    LOG(" cm %08x vp %.0f %.0f %.0f %.0f sc %d %d %d %d | tex", st.channel_mask, st.viewport[0][0], st.viewport[0][1], st.viewport[0][2],
        st.viewport[0][3], st.scissor[0][0], st.scissor[0][1], st.scissor[0][2], st.scissor[0][3]);
    ShaderInfo *infos[2] = {pr->vi, pr->fi};
    for (int sg = 0; sg < 2; sg++)
        for (int i = 0; i < (infos[sg] ? infos[sg]->ntex : 0); i++) {
            NvnTexture *t = shader_texture_object(sg, &infos[sg]->tex[i]);
            if (t) LOG(" %s%p/%#x", sg ? "" : "v:", (void *)t, t->format);
        }
    LOG("\n");
    // (debug) NXGLUE_DEBUG_TRACE=ct_dump=<fs hash>[,...]: those draws also log their code addresses, blend / depth state, their
    // textures (size, levels, view) and the constant buffer words the shaders read
    static const char *dump = (const char *)1;
    if (dump == (const char *)1) dump = gfxhost__getenv("NXGLUE_DEBUG_TRACE:ct_dump");
    if (!dump) return;
    char hx[20];
    snprintf(hx, sizeof hx, "%016llx", (unsigned long long)g_cur_fs_hash);
    if (!strstr(dump, hx)) return;
    if (st.rt.ncolor && st.rt.color[0] && gfxhost__env_on("NXGLUE_DEBUG_TRACE:ct_dump_tex", 0)) ct_post = st.rt.color[0]->backend;
    LOG("[ctd] vs %llx fs %llx cs0 %02x ds %02x %02x %02x %02x %02x blend0", (unsigned long long)st.program->stages[0].code_addr,
        (unsigned long long)st.program->stages[1].code_addr, st.color_state[0], st.ds[0], st.ds[1], st.ds[2], st.ds[3], st.ds[4]);
    for (int b = 0; b < 8; b++) LOG(" %02x", st.blend[0][b]);
    LOG(" bc %g %g %g %g\n", st.blend_color[0], st.blend_color[1], st.blend_color[2], st.blend_color[3]);
    for (int sg = 0; sg < 2; sg++) {
        ShaderInfo *si = infos[sg];
        if (!si) continue;
        for (int i = 0; i < si->ntex; i++) {
            NvnTexEntry *e = shader_texture_entry(sg, &si->tex[i]);
            NvnTexture *t = e ? e->tex : NULL;
            uint64_t h = shader_texture_handle(sg, &si->tex[i]);
            LOG("[ctd] %s tex%d h %#llx t %p", sg ? "fs" : "vs", i, (unsigned long long)h, (void *)t);
            if (t) {
                TexBackend *b = t->backend;
                LOG(" %ux%u fmt %#x lv %u img %p view %d", t->width, t->height, t->format, b ? b->levels : 0, b ? (void *)b->image : NULL, e->has_view);
                if (b) LOG(" be %ux%u%s s %.3f %.3f a %.3f %.3f", b->width, b->height, b->scalable ? " scalable" : "", b->sx, b->sy, b->ax, b->ay);
                if (b && t->width >= 640 && gfxhost__env_on("NXGLUE_DEBUG_TRACE:ct_dump_tex", 0)) {  // (the big ones: render targets, as PNGs)
                    static int nd;
                    char path[160];
                    snprintf(path, sizeof path, "build/ctd_%llu_%03d_%s%d.png", (unsigned long long)renderer_present_count(), nd++, sg ? "fs" : "vs", i);
                    renderer_save_texture_tex(b, path);
                }
            }
            LOG("\n");
        }
        for (int c = 0; c < 18; c++) {
            if (!(si->cbuf_mask & (1u << c)) || c < 3) continue;
            Range r = st.ubuf[sg][c - 3];
            uint32_t n = si->cbuf_dynamic & (1u << c) ? (uint32_t)r.size : si->cbuf_used[c];
            if (n > 1024) n = 1024;
            if (r.size && n > r.size) n = (uint32_t)r.size;
            LOG("[ctd] %s c%d addr %#llx size %llu used %u:", sg ? "fs" : "vs", c, (unsigned long long)r.addr, (unsigned long long)r.size, n);
            for (uint32_t o = 0; r.addr && o + 4 <= n; o += 4) {
                float f;
                memcpy(&f, (const uint8_t *)(uintptr_t)r.addr + o, 4);
                LOG("%s%g", o % 16 ? "," : " |", f);
            }
            LOG("\n");
        }
    }
}

// ================================================================== copy elision (depth copies)
// The game copies its main depth buffer whole, every frame, into textures that are then only sampled while the
// source keeps its depth (the water / transparency depth input), or that get their depth cleared right away
// (stencil kept). At 3x internal resolution each such copy is ~0.15 ms of pure bandwidth. Instead of copying, the
// destination becomes an alias: sampling it (and copying from it) reads the source's image. The alias ends before
// anything changes either side:
//   - the source is about to be overwritten whole (both aspects cleared): the two images swap - the destination
//     keeps the contents without a copy, the source is cleared in the destination's old image;
//   - the destination is about to be overwritten in some aspects (its depth cleared): only the other aspects are
//     copied (stencil, a quarter of the bytes);
//   - anything else (a draw writing depth / stencil, a partial clear, a copy or upload into either, the
//     destination bound as an attachment, a texture freed or reallocated): the real copy is made first.
// Only same-size, same-format, single-level, single-sample depth/stencil images, whole-image copies.
// NXGLUE_DEBUG_FEATURE=copy_opt=0: always copy (the old behaviour).
typedef struct { NvnTexture *src, *dst; VkImage simg, dimg; } CopyAlias;
extern uint32_t vk_view_gen;
static CopyAlias aliases[8];
int naliases;
static uint64_t stat_alias_made, stat_alias_renamed, stat_alias_partial, stat_alias_copied;

int exec_copy_opt(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:copy_opt"); on = e && *e ? atoi(e) : 1; }
    return on;
}

// still valid: both textures keep the images the alias was made with (a resolution change reallocates them)
static bool alias_valid(const CopyAlias *a) {
    const TexBackend *s = a->src->backend, *d = a->dst->backend;
    return s && d && s->image == a->simg && d->image == a->dimg;
}

static void alias_drop(int i) {
    aliases[i] = aliases[--naliases];
    vk_view_gen++;  // (exec.c's per-frame view memo: the destination's views change)
}

// the real copy of the aspects asked for, into the destination's own image
static void alias_copy(CopyAlias *a, VkImageAspectFlags aspects, const char *why) {
    TexBackend *s = a->src->backend, *d = a->dst->backend;
    aspects &= d->aspect;
    if (!aspects) return;
    if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT) sten_restore(s), sten_keep(d);
    vk_end_pass();
    st.rt_dirty = true;
    VkCommandBuffer cb = vk_cmd();
    BAR_FULL(cb, B_D4A);
    gp_mark(cb, "copy texture (deferred, %s%s) %ux%u", why, aspects == d->aspect ? "" : ", stencil only", a->dst->width, a->dst->height);
    VkImageCopy c = {.srcSubresource = {aspects, 0, 0, 1}, .dstSubresource = {aspects, 0, 0, 1}, .extent = {d->width, d->height, 1}};
    rec_CmdCopyImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    if (aspects == d->aspect) stat_alias_copied++; else stat_alias_partial++;
    if (exec_ct_on()) LOG("[ct] alias copy %p -> %p aspects %#x (%s)\n", (void *)a->src, (void *)a->dst, aspects, why);
}

// t is about to be written; full: the aspects of it the write overwrites whole (0: unknown / partial)
void alias_before_write(NvnTexture *t, VkImageAspectFlags full, const char *why) {
    if (!naliases || !t) return;
    for (int i = naliases - 1; i >= 0; i--) {
        CopyAlias *a = &aliases[i];
        if (!alias_valid(a)) { alias_drop(i); continue; }
        if (a->dst != t) continue;
        // (NXGLUE_DEBUG_FEATURE=copy_opt=2: all aspects even then - for comparing the stencil-only copy's cost)
        alias_copy(a, ((TexBackend *)t->backend)->aspect & (exec_copy_opt() == 2 ? ~0u : ~full), why);
        alias_drop(i);
    }
    NvnTexture *heir = NULL;  // t overwritten whole: one destination can take its image instead of a copy
    if (t->backend && (((TexBackend *)t->backend)->aspect & ~full) == 0)
        for (int i = 0; i < naliases && !heir; i++) if (aliases[i].src == t) heir = aliases[i].dst;
    for (int i = naliases - 1; i >= 0; i--) {
        CopyAlias *a = &aliases[i];
        if (a->src != t || a->dst == heir) continue;
        alias_copy(a, ((TexBackend *)a->dst->backend)->aspect, why);
        alias_drop(i);
    }
    int rename = -1;
    for (int i = 0; i < naliases; i++) if (heir && aliases[i].src == t && aliases[i].dst == heir) rename = i;
    if (rename >= 0) {
        CopyAlias *a = &aliases[rename];
        TexBackend *s = a->src->backend, *d = a->dst->backend;
        vk_end_pass();
        st.rt_dirty = true;
        VkImage im = s->image; s->image = d->image; d->image = im;
        VmaAllocation m = s->mem; s->mem = d->mem; d->mem = m;
        vk_views_forget(s);
        vk_views_forget(d);
        stat_alias_renamed++;
        if (exec_ct_on()) LOG("[ct] alias rename %p -> %p (%s)\n", (void *)a->src, (void *)a->dst, why);
        alias_drop(rename);
    }
}

// the texture whose image holds t's contents (t itself unless it is an alias)
NvnTexture *alias_read(NvnTexture *t) {
    for (int i = 0; i < naliases; i++)
        if (aliases[i].dst == t) {
            if (alias_valid(&aliases[i])) return aliases[i].src;
            alias_drop(i);
            return t;
        }
    return t;
}

// copy_texture: a whole-image copy that can be an alias instead (true: done)
bool alias_make(NvnTexture *src, NvnTexture *dst, TexBackend *s, TexBackend *d) {
    if (!exec_copy_opt() || src == dst) return false;
    if (!(s->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))) return false;
    if (s->format != d->format || s->width != d->width || s->height != d->height || s->aspect != d->aspect || s->levels != 1 ||
        d->levels != 1 || s->layers != 1 || d->layers != 1 || s->depth != 1 || d->depth != 1 || s->samples != 1 || d->samples != 1 ||
        s->base_type != d->base_type || s->presented || d->presented || !s->image || !d->image || !s->gpu_owned || !d->gpu_owned)
        return false;
    // the destination's previous contents (or alias) are replaced whole; a destination that is itself the source of
    // aliases gets those resolved first
    sten_restore(s);
    sten_mark(dst);
    alias_before_write(dst, d->aspect, "copy dst");
    src = alias_read(src);  // (a copy of an alias: of its source)
    s = src->backend;
    if (src == dst) return true;  // (copied back onto itself)
    if (naliases == (int)(sizeof aliases / sizeof aliases[0])) return false;
    aliases[naliases++] = (CopyAlias){src, dst, s->image, d->image};
    vk_view_gen++;
    stat_alias_made++;
    return true;
}

// textures.c: t is being freed - an alias source hands its contents over first
void vk_alias_texture_destroyed(NvnTexture *t) {
    if (naliases) alias_before_write(t, 0, "freed");
    const char *r = snap_reason;
    snap_reason = "freed";
    snapshots_invalidate(t);  // (a later texture at the same address must not find these copies)
    snap_reason = r;
    for (int i = 0; i < nsnaps; i++) if (snaps[i].key == t) snaps[i].key = NULL;  // (its slot is free: snapshot_slot)
}
void vk_alias_reset(void) { naliases = 0; }  // (reboot: every texture goes)

// (renderer_stats, once per stats interval) copies made aliases / renamed / partly or fully copied later
void vk_alias_stats(void) {
    static int n;
    if (!stat_alias_made || (n++ > 5 && n % 30)) return;
    LOG("[vk] copy alias: %llu made, %llu renamed, %llu stencil-only, %llu copied later (live %d)\n",
        (unsigned long long)stat_alias_made, (unsigned long long)stat_alias_renamed, (unsigned long long)stat_alias_partial,
        (unsigned long long)stat_alias_copied, naliases);
    stat_alias_made = stat_alias_renamed = stat_alias_partial = stat_alias_copied = 0;
}


// draws: attachments written (or a destination bound at all) end the aliases involved
void alias_draw_check(void) {
    if (!naliases) return;
    for (int i = 0; i < st.rt.ncolor; i++)
        if (st.rt.color[i]) alias_before_write(st.rt.color[i], 0, "color target");
    NvnTexture *d = st.rt.depth;
    if (!d) return;
    bool writes = (st.ds[0] && st.ds[1]) || (st.ds[3] && ((st.stencil_mask[0] | st.stencil_mask[1]) & 0xFF));
    bool is_dst = false;
    for (int i = 0; i < naliases; i++) is_dst |= aliases[i].dst == d;
    if (writes || is_dst) alias_before_write(d, 0, writes ? "depth write" : "dst bound");
}

// NXGLUE_DEBUG_TUNE=feedback_skip_wiped: a read in place of an attachment the open pass has changed ends the pass and begins it
// again first (pass_wiped). Default 2: changed by a load op, a clear or a draw; =1: by a load op or a clear only;
// =0: off, as before (the read sees the memory as it was before the pass).
int fb_wiped_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:feedback_skip_wiped"); on = e ? atoi(e) : 2; }
    return on;
}
static uint16_t attachment_bits(const NvnTexture *t) {
    uint16_t m = t == st.rt.depth ? 1u << 8 : 0;
    for (int i = 0; i < st.rt.ncolor && i < 8; i++) if (t == st.rt.color[i]) m |= (uint16_t)(1u << i);
    return m;
}
static uint64_t stat_feedback_stale;  // (stale snapshot copies taken again: resolve_feedback)
void resolve_feedback(Prog *pr) {
    nfeedback = 0;
    fb_inplace = 0;
    static int off = -1;
    if (off < 0) off = gfxhost__env_on("NXGLUE_DEBUG_TEST:no_feedback", 0);
    if (off) return;
    bool levels = feedback_levels();
    ShaderInfo *infos[2] = {pr->vi, pr->fi};
    for (int sg = 0; sg < 2; sg++)
        for (int i = 0; i < infos[sg]->ntex; i++) {
            NvnTexEntry *e = shader_texture_entry(sg, &infos[sg]->tex[i]);
            NvnTexture *t = e ? e->tex : NULL;
            if (!is_attachment(t)) continue;
            TexBackend *src = vk_tex(t, true);
            uint32_t lv0 = 0, nlv = 1, ly0 = 0, nly = 1;
            if (levels) {
                vk_view_range(src, e->has_view ? &e->view : NULL, &lv0, &nlv, &ly0, &nly);
                if (!attachment_overlaps(t, src, lv0, nlv, ly0, nly)) {  // (other levels / layers: the texture itself)
                    fb_reads_disjoint++;
                    if (lv0 || nlv > 1) fb_reads_disjoint_mip++;
                    continue;
                }
                if (nlv > 32) nlv = 32;  // (the level masks)
            }
            if (lv0 == 0 && nlv == 1) fb_reads_level0++; else fb_reads_mip++;
            if (nlv == 1 && fb_skip()) { fb_skipped++; fb_inplace |= attachment_bits(t); continue; }  // (the attachment itself, see fb_skip)
            bool have = false;
            for (int k = 0; k < nfeedback; k++)
                have |= feedback[k].tex == t && feedback[k].lv0 == lv0 && feedback[k].nlv == nlv && feedback[k].ly0 == ly0;
            if (have || nfeedback == 4) continue;
            static int nosnap = -1;
            if (nosnap < 0) nosnap = gfxhost__env_on("NXGLUE_DEBUG_SHOT:no_snapshot_reuse", 0);
            int si = -1;
            for (int k = 0; k < 8; k++) if (snap_tex[k] == t) si = k;
            bool self_write = t == st.rt.depth && st.ds[0] && st.ds[1];
            Snap *existing = NULL;
            for (int k = 0; k < nsnaps; k++) if (snaps[k].key == t && snaps[k].copy.image) existing = &snaps[k];
            VkImageAspectFlags sa = src->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : src->aspect;
            static const VkComponentMapping id = {0};
            uint32_t need = (nlv >= 32 ? ~0u : (1u << nlv) - 1) << lv0;
            bool same = si >= 0 && existing && snap_layer[si] == ly0 && snap_img[si] == src->image && existing->copy.levels >= lv0 + nlv;
            // A snapshot is reused only while its copy still has the texture's size, format and aspect. A texture object
            // the game sets up again in place gets a new image, and the source image's handle alone may not show it: a
            // driver may give the new image the handle of the freed one. The views below are made with the texture's
            // current format and aspect, so a depth / stencil view of a colour copy (or one of another size) would read
            // memory the copy has not. A copy that no longer fits is taken again (snapshot_image makes it for the
            // texture as it is now). Idea after shkankin/EoWRecomp 6ba840dd59 (MIT), reimplemented.
            bool fits = existing && existing->copy.width == src->width && existing->copy.height == src->height &&
                        existing->copy.format == src->format && existing->copy.aspect == src->aspect;
            if (same && !fits) {
                same = false;
                stat_feedback_stale++;
                static int nlog;
                if (nlog++ < 8)
                    LOG("[vk] feedback snapshot of %p is stale (%ux%u fmt %d aspect %#x, texture now %ux%u fmt %d aspect %#x): "
                        "copied again (%llu so far)\n", (void *)t, existing->copy.width, existing->copy.height, existing->copy.format,
                        existing->copy.aspect, src->width, src->height, src->format, src->aspect, (unsigned long long)stat_feedback_stale);
            }
            uint32_t ok = same ? snap_ok[si] : 0;
            if (!nosnap && same && ((ok & need) == need || self_write)) {
                existing->used = ++snap_clock;
                existing->frame = renderer_present_count();
                feedback[nfeedback++] = (Feedback){t, lv0, nlv, ly0,
                    vk_image_view(&existing->copy, VK_IMAGE_VIEW_TYPE_2D, src->format, lv0, nlv, 0, 1, id, sa)};
                continue;
            }
            if (nosnap) ok = 0;
            stat_feedback_copies++;
            if (exec_ct_on()) LOG("[ct] snapshot %p %ux%u levels %u+%u layer %u (was %s, si %d)\n", (void *)t, src->width, src->height, lv0, nlv,
                             ly0, si >= 0 ? snap_why[si] : "new", si);
            vk_end_pass();
            bool fresh;
            TexBackend *dst = snapshot_image(t, src, lv0 + nlv, &fresh);
            if (fresh) ok = 0;
            VkCommandBuffer cb = vk_cmd();
            BAR_FULL(cb, B_D4B);
            gp_mark(cb, "feedback snapshot %ux%u fmt %d levels %u+%u", src->width, src->height, src->format, lv0, nlv);
            VkImageCopy rg[32];
            uint32_t nrg = 0;
            for (uint32_t l = lv0; l < lv0 + nlv; l++) {
                if (ok & (1u << l)) continue;  // (still matches)
                uint32_t w = src->width >> l, h = src->height >> l;
                if (!w) w = 1;
                if (!h) h = 1;
                rg[nrg++] = (VkImageCopy){.srcSubresource = {src->aspect, l, ly0, 1}, .dstSubresource = {src->aspect, l, 0, 1},
                                          .extent = {w, h, 1}};
                fb_copy_bytes += (uint64_t)w * h * vk_texel_bytes(src->format);
            }
            fb_copy_levels += nrg;
            if (nlv > 1 && src->aspect == VK_IMAGE_ASPECT_COLOR_BIT && src->samples <= 1 && feedback_blit() && blit_format(src->format))
                for (uint32_t k = 0; k < nrg; k++) {  // (Arm's driver: see feedback_blit)
                    VkOffset3D e = {(int32_t)rg[k].extent.width, (int32_t)rg[k].extent.height, 1};
                    VkImageBlit bl = {.srcSubresource = rg[k].srcSubresource, .srcOffsets = {{0, 0, 0}, e},
                                      .dstSubresource = rg[k].dstSubresource, .dstOffsets = {{0, 0, 0}, e}};
                    rec_CmdBlitImage(cb, src->image, VK_IMAGE_LAYOUT_GENERAL, dst->image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_NEAREST);
                }
            else
                rec_CmdCopyImage(cb, src->image, VK_IMAGE_LAYOUT_GENERAL, dst->image, VK_IMAGE_LAYOUT_GENERAL, nrg, rg);
            if (g_debug_frame && (src->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) {
                static int nd;
                char path[128];
                snprintf(path, sizeof path, "build/fbdepth_%03d_src.pgm", nd);
                debug_save_depth(src, path);
                snprintf(path, sizeof path, "build/fbdepth_%03d_snap.pgm", nd++);
                debug_save_depth(dst, path);
                cb = vk_cmd();
            }
            feedback[nfeedback++] = (Feedback){t, lv0, nlv, ly0, vk_image_view(dst, VK_IMAGE_VIEW_TYPE_2D, src->format, lv0, nlv, 0, 1, id, sa)};
            if (si < 0) { static int rr; si = rr++ & 7; snap_tex[si] = t; ok = 0; }
            snap_ok[si] = (snap_layer[si] == ly0 && snap_img[si] == src->image ? ok : 0) | need;
            snap_layer[si] = ly0;
            snap_img[si] = src->image;
            st.rt_dirty = true;
        }
}

// (renderer_stats) feedback reads and snapshot copies of the interval, when there were any
static void feedback_stats(void) {
    static int n;
    uint64_t reads = fb_reads_disjoint + fb_reads_level0 + fb_reads_mip;
    if (reads && (n++ < 5 || n % 30 == 0))
        LOG("[vk] feedback reads: %llu level 0, %llu more levels, %llu other levels than the target (%llu past level 0: no copy); "
            "copies %llu levels %lluKB, %llu read in place (NXGLUE_DEBUG_FEATURE=feedback_skip; %llu passes begun again first, %llu of them for a draw's write); "
            "snapshot images made so far %llu\n",
            (unsigned long long)fb_reads_level0, (unsigned long long)fb_reads_mip,
            (unsigned long long)fb_reads_disjoint, (unsigned long long)fb_reads_disjoint_mip, (unsigned long long)fb_copy_levels,
            (unsigned long long)(fb_copy_bytes >> 10), (unsigned long long)fb_skipped, (unsigned long long)fb_restarted, (unsigned long long)fb_restarted_drawn,
            (unsigned long long)fb_snap_images);
    if (reads && snap_log_n() && fb_snap_images)
        LOG("[vk] snapshot images by cause: own slot, shape changed %llu; new slot: never used %llu, freed other shape %llu, "
            "a live texture's of another shape %llu, none free %llu\n", (unsigned long long)snap_why_n[1][0],
            (unsigned long long)snap_why_n[0][1], (unsigned long long)snap_why_n[0][2],
            (unsigned long long)snap_why_n[0][5], (unsigned long long)snap_why_n[0][6]);
    fb_skipped = fb_restarted = fb_restarted_drawn = 0;
    fb_reads_disjoint = fb_reads_disjoint_mip = fb_reads_level0 = fb_reads_mip = fb_copy_levels = fb_copy_bytes = 0;
}

// ================================================================== shader preparation (shader_prep.h)
// Each record: translated here (one thread, the translator isn't re-entrant), compiled and built on the worker
// threads (run_job), kept in the prep_* tables for the game.
// Each job carries its record's key (shader_guard.h: the in-flight slot while it builds, its time for the heavy list).
typedef struct { void (*fn)(void *); void *arg; uint64_t key; } PrepJob;
static _Atomic uint64_t prep_worker_ns;  // (the worker time the preparation's jobs took: shader_prep's timing line)
static __thread uint64_t prep_wait_ns;   // (prep_pipeline: the time it waited for its program's compile, not its build)
static void prep_job_run(void *a) {
    PrepJob *j = a;
    int gs = shader_guard_begin(j->key);
    prep_wait_ns = 0;
    uint64_t t0 = gfxhost__now_ns();
    j->fn(j->arg);
    uint64_t dt = gfxhost__now_ns() - t0;
    shader_guard_end(gs);
    atomic_fetch_add(&prep_worker_ns, dt);
    shader_guard_build_ms(j->key, (uint32_t)((dt - (prep_wait_ns < dt ? prep_wait_ns : dt)) / 1000000u));
    free(j);
    prep_pending--;
}
uint64_t renderer_prepare_worker_ns(void) { return atomic_load(&prep_worker_ns); }
// The flags a record of a draw made now would carry (rec_from_state, without the mirrored composite)
uint8_t renderer_record_flags(void) {
    return (uint8_t)((nvn_window_origin() == 0 ? SR_FLIP_Y : 0) | (nvn_depth_mode() == 0 ? SR_DEPTH_MINUS_ONE : 0));
}
static void prep_job(void (*fn)(void *), void *arg, const void *obj) {  // (obj: what it builds, for pool_urge)
    PrepJob *j = malloc(sizeof *j);
    j->fn = fn, j->arg = arg, j->key = shader_guard_cur;
    prep_pending++;
    run_job_lane(prep_job_run, j, obj, LANE_BG);
}

static _Atomic int prep_pipe_dups;  // records whose pipeline another record already made
bool renderer_prepare_begin(void) { return g_vk.dev != VK_NULL_HANDLE; }
void renderer_prepare_save(void) { vk_pipeline_cache_save(); }
bool vk_pipeline_cache_tag_text(char *out, size_t n);  // (device.c)
uint64_t vk_pipeline_cache_bytes(void);
bool renderer_driver_key(char *out, size_t n) { return vk_pipeline_cache_tag_text(out, n); }
uint64_t renderer_cache_bytes(void) { return vk_pipeline_cache_bytes(); }
int renderer_prepare_builders(bool on, int want) { return gfxhost__exec_install_workers(on, want); }
int renderer_prepare_pending(void) { return prep_pending; }
static void gpl_probe(void);
static void gpl_probe_note(Pipe *pp);
void renderer_prepare_end(void) {
    vk_pipeline_cache_save();  // (otherwise only kept at exit)
    static bool logged;        // (the counts: once per process, the background preparation runs once)
    if (!logged) {
        logged = true;
        pthread_mutex_lock(&prep_lock);
        size_t n = prep_pipes_n;
        pthread_mutex_unlock(&prep_lock);
        LOG("[vk] prepared %zu pipelines (%d records shared one, vertex input %s)\n", n, atomic_load(&prep_pipe_dups),
            g_vk.vids ? "dynamic" : "in each pipeline");
        if (g_vk.gpl_probe) gpl_probe();
    }
}

typedef struct { Pipe *pp; ShaderRec r; } PrepPipe;
static void prep_pipeline(void *arg) {
    PrepPipe *a = arg;
    Prog *pr = a->pp->k.prog;
    // its program's compile was queued before (the queue is first in, first out): wait for it to finish
    // (quitting: that compile, if still queued, never runs - gfxhost__exec_quit - so this gives up)
    uint64_t tw = gfxhost__now_ns();
    while (atomic_load(&pr->state) == 0 && !pq_quitting(&jobs_quit)) { struct timespec ts = {0, 1000000}; nanosleep(&ts, NULL); }
    prep_wait_ns = gfxhost__now_ns() - tw;
    if (atomic_load(&pr->state) != 1) { atomic_store(&a->pp->state, 2); free(a); return; }
    const ShaderRec *r = &a->r;
    // the pass's attachment formats as begin_pass makes them for these targets
    VkFormat color[8] = {0}, depth = VK_FORMAT_UNDEFINED, stencil = VK_FORMAT_UNDEFINED;
    uint32_t ncolor = r->ncolor;
    for (uint32_t i = 0; i < ncolor && i < 8; i++) {
        if (!r->color[i]) continue;
        VkFormat b = vk_image_format(r->color[i], NULL);
        color[i] = r->cview[i] && vk_format(r->color[i]) == b ? vk_format(r->cview[i]) : b;
    }
    while (ncolor && !r->color[ncolor - 1]) ncolor--;
    if (r->depth && renderer_format_is_depth(r->depth)) {
        VkImageAspectFlags asp;
        VkFormat b = vk_image_format(r->depth, &asp);
        if (asp & VK_IMAGE_ASPECT_DEPTH_BIT) depth = b;
        if (asp & VK_IMAGE_ASPECT_STENCIL_BIT) stencil = b;
    }
    const PipeIn in = {r->attrib, r->nattrib, r->stream, r->nstream, r->color, r->channel_mask, r->blend_on, r->blend,
                       r->a2c, r->topo, r->poly_fill};
    pipe_key_fill(&a->pp->k, pr, &in, color, ncolor, depth, stencil, r->samples ? r->samples : 1, NULL);
    uint64_t ph = hash_words(0xcbf29ce484222325ull, &a->pp->k, sizeof a->pp->k);
    if (!ph) ph = 1;
    // Another record makes the same pipeline (with dynamic vertex input: every record differing only in its vertex
    // layout): built once. Claimed before the build, so records on other worker threads at the same time see it too
    // (the game skips a draw whose prepared pipeline is still building or failed, as with one it builds itself).
    pthread_mutex_lock(&prep_lock);
    bool dup = prep_get(prep_pipes, prep_pipes_cap, ph) != NULL;
    if (!dup) prep_put(&prep_pipes, &prep_pipes_cap, &prep_pipes_n, ph, a->pp);
    pthread_mutex_unlock(&prep_lock);
    if (dup) { atomic_fetch_add(&prep_pipe_dups, 1); free(a->pp); free(a); return; }
    build_pipeline(a->pp);
    if (g_vk.gpl_probe) gpl_probe_note(a->pp);
    free(a);
}

bool renderer_prepare(const ShaderRec *r, const ShaderBlob *vsb, const ShaderBlob *fsb) {
    return renderer_prepare_ex(r, vsb, fsb, true);
}

bool renderer_prepare_ex(const ShaderRec *r, const ShaderBlob *vsb, const ShaderBlob *fsb, bool pipeline) {
    if (r->kind == 'C') {
        uint64_t ck = cs_content_key(r->vs, r->local);
        if (PREP_GET(prep_cs, ck)) return true;
        CsProg *cp = calloc(1, sizeof *cp);
        cp->code = r->vs;  // (prepared: its content hash, for the build logs)
        memcpy(cp->local, r->local, sizeof cp->local);
        if (!translate_compute(cp, vsb->code, vsb->const_offset ? vsb->const_offset : 0x10000, 0, 0)) return false;
        PREP_PUT(prep_cs, ck, cp);
        prep_job(build_compute, cp, cp);
        return true;
    }
    // the keys the draw path makes for this state (draw_)
    ShaderKey vkey = {0}, fkey = {0};
    vkey.glsl = fkey.glsl = 1;
    vkey.flip_y = fkey.flip_y = (r->flags & SR_FLIP_Y) != 0;
    vkey.depth_minus_one = (r->flags & SR_DEPTH_MINUS_ONE) != 0;
    vkey.flip_x = fkey.flip_x = (r->flags & SR_FLIP_X) != 0;
    vkey.point_size = r->topo == 0;  // (as draw_: point lists)
    for (int i = 0; i < r->nattrib; i++) vkey.attr_kind[i] = (uint8_t)attr_kind(r->attrib[i] & 0xFF);
    for (int i = 0; i < r->ncolor && i < 8; i++) if (r->color[i]) fkey.rt_kind[i] = (uint8_t)rt_kind_key(r->color[i]);
    uint64_t ck = prog_content_key(r->vs, r->fs, &vkey, &fkey);
    Prog *p = PREP_GET(prep_progs, ck);
    if (!p) {
        p = calloc(1, sizeof *p);
        p->code[0] = (uintptr_t)vsb->code;
        p->code[1] = (uintptr_t)fsb->code;
        p->cmax[0] = vsb->const_offset ? vsb->const_offset : 0x10000;
        p->cmax[1] = fsb->const_offset ? fsb->const_offset : 0x10000;
        p->csize[0] = vsb->const_size, p->csize[1] = fsb->const_size;
        p->vkey = vkey;
        p->fkey = fkey;
        p->prep_vh = r->vs, p->prep_fh = r->fs;
        p->fs_rt_hash = hmix(1469598103934665603ull, (const void *)(uintptr_t)(p->code[1] + 0x30), 0x200);
        bool ok = translate_program_now(p);
        if (ok) {  // (NXGLUE_DEBUG_TRACE=save_msl: named by the profile's fragment hash, prepared programs having no addresses)
            save_glsl(p->vi->msl, p->fs_rt_hash, "pvs");
            save_glsl(p->fi->msl, p->fs_rt_hash, "pfs");
        }
        p->code[0] = p->code[1] = 0;  // (the game files' copies are gone after this call)
        PREP_PUT(prep_progs, ck, p);  // (failed ones too: the game then skips them as it would its own)
        if (!ok) return false;
        prep_job(compile_program, p, p);
    }
    if (atomic_load(&p->state) == 2) return false;
    if (!pipeline) return true;  // (the program alone: its pipeline is left to the seen list or the draw)
    PrepPipe *a = calloc(1, sizeof *a);
    a->pp = calloc(1, sizeof *a->pp);
    a->pp->k.prog = p;
    a->r = *r;
    prep_job(prep_pipeline, a, a->pp);
    return true;
}

// ================================================================== graphics pipeline library probe (measurement only)
// NXGLUE_DEBUG_TEST=gpl_probe=1 (or =<N>): after shader preparation, the first N prepared pipelines (20; in the order the
// list's records built them) are built again three ways and timed, on the preparing thread, one at a time:
//   full:      one vkCreateGraphicsPipelines, as the game builds them;
//   libraries: the four VK_EXT_graphics_pipeline_library parts (vertex input, pre-rasterization with the vertex shader,
//              fragment shader, fragment output) plus a fast link (no link-time optimization);
//   optimized: the same parts linked again with link-time optimization (what would replace a fast-linked pipeline).
// Every build is cold: no pipeline cache, and a specialization constant no shader reads (a new value per build and
// run) makes each one new to the driver's own caches. The results are destroyed; only [gpl] log lines remain.
// Nothing else uses the extension: the device enables it only with this variable set (device.c).
#ifdef VK_EXT_graphics_pipeline_library
#define GPL_PROBE_MAX 256
static Pipe *gpl_sample[GPL_PROBE_MAX];
static int gpl_nsample;
static void gpl_probe_note(Pipe *pp) {
    if (atomic_load(&pp->state) != 1) return;
    pthread_mutex_lock(&prep_lock);
    if (gpl_nsample < GPL_PROBE_MAX) gpl_sample[gpl_nsample++] = pp;
    pthread_mutex_unlock(&prep_lock);
}

static double gpl_ms_since(uint64_t t0) { return (double)(gfxhost__now_ns() - t0) / 1e6; }

// One pipeline: [0] full, [1] vertex input, [2] pre-rasterization, [3] fragment shader, [4] fragment output, [5] fast
// link, [6] optimized link (ms). false: a build failed (logged).
static bool gpl_probe_one(const PipeKey *k, uint32_t nonce, double t[7]) {
    PipeCI c;
    pipe_ci_fill(&c, k);
    VkSpecializationMapEntry me = {0x7fff, 0, 4};  // (no shader declares this id: it only makes the build unique)
    VkSpecializationInfo spec = {1, &me, 4, &nonce};
    c.stages[0].pSpecializationInfo = c.stages[1].pSpecializationInfo = &spec;
    VkPipeline full = VK_NULL_HANDLE, lib[4] = {0}, fast = VK_NULL_HANDLE, opt = VK_NULL_HANDLE;
    const char *fail = NULL;
    VkResult r;
    uint64_t t0 = gfxhost__now_ns();
    r = vkCreateGraphicsPipelines(g_vk.dev, VK_NULL_HANDLE, 1, &c.pi, NULL, &full);
    t[0] = gpl_ms_since(t0);
    if (r != VK_SUCCESS) { fail = "full"; goto out; }
    nonce ^= 0x80000000u;  // (the libraries: new to the caches too, not the full pipeline's shaders again)
    static const VkGraphicsPipelineLibraryFlagsEXT part[4] = {
        VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT,
        VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT};
    static const char *part_name[4] = {"vertex input", "pre-rasterization", "fragment shader", "fragment output"};
    for (int i = 0; i < 4; i++) {
        VkGraphicsPipelineLibraryCreateInfoEXT li = VKI(GraphicsPipelineLibraryCreateInfoEXT,
                                                     .pNext = &c.ri, .flags = part[i]);
        VkGraphicsPipelineCreateInfo pi = VKI(GraphicsPipelineCreateInfo, .pNext = &li,
            .flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT,
            .pDynamicState = &c.dy, .layout = c.pi.layout);
        switch (i) {
        case 0: pi.pVertexInputState = c.pi.pVertexInputState; pi.pInputAssemblyState = &c.ia; break;
        case 1: pi.stageCount = 1; pi.pStages = &c.stages[0]; pi.pViewportState = &c.vs; pi.pRasterizationState = &c.rs; break;
        case 2: pi.stageCount = 1; pi.pStages = &c.stages[1]; pi.pDepthStencilState = &c.ds; pi.pMultisampleState = &c.ms; break;
        case 3: pi.pColorBlendState = &c.cb; pi.pMultisampleState = &c.ms; break;
        }
        t0 = gfxhost__now_ns();
        r = vkCreateGraphicsPipelines(g_vk.dev, VK_NULL_HANDLE, 1, &pi, NULL, &lib[i]);
        t[1 + i] = gpl_ms_since(t0);
        if (r != VK_SUCCESS) { fail = part_name[i]; goto out; }
    }
    for (int o = 0; o < 2; o++) {
        VkPipelineLibraryCreateInfoKHR li = VKI(PipelineLibraryCreateInfoKHR, .libraryCount = 4,
                                             .pLibraries = lib);
        VkGraphicsPipelineCreateInfo pi = VKI(GraphicsPipelineCreateInfo, .pNext = &li,
            .flags = o ? VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT : 0, .layout = c.pi.layout);
        t0 = gfxhost__now_ns();
        r = vkCreateGraphicsPipelines(g_vk.dev, VK_NULL_HANDLE, 1, &pi, NULL, o ? &opt : &fast);
        t[5 + o] = gpl_ms_since(t0);
        if (r != VK_SUCCESS) { fail = o ? "optimized link" : "fast link"; goto out; }
    }
out:
    if (fail) LOG("[gpl] probe: %s build failed (%d)\n", fail, r);
    VkPipeline all[7] = {full, lib[0], lib[1], lib[2], lib[3], fast, opt};
    for (int i = 0; i < 7; i++) if (all[i]) vkDestroyPipeline(g_vk.dev, all[i], NULL);
    return !fail;
}

static void gpl_probe(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:gpl_probe");
    int want = e && atoi(e) > 1 ? atoi(e) : 20;
    if (want > GPL_PROBE_MAX) want = GPL_PROBE_MAX;
    pthread_mutex_lock(&prep_lock);
    int n = gpl_nsample < want ? gpl_nsample : want;
    pthread_mutex_unlock(&prep_lock);
    if (!n) { LOG("[gpl] probe: no prepared pipelines to measure\n"); return; }
    LOG("[gpl] probe: building %d prepared pipelines three ways (cold, one at a time; vertex input %s)\n", n,
        g_vk.vids ? "dynamic" : "in each pipeline");
    double sum[7] = {0}, mx[7] = {0};
    int ok = 0;
    uint32_t nonce = (uint32_t)gfxhost__now_ns() & 0x7fffffffu;
    uint64_t t0 = gfxhost__now_ns();
    for (int i = 0; i < n; i++) {
        const PipeKey *k = &gpl_sample[i]->k;
        double t[7] = {0};
        if (!gpl_probe_one(k, nonce + (uint32_t)i, t)) continue;
        ok++;
        for (int j = 0; j < 7; j++) { sum[j] += t[j]; if (t[j] > mx[j]) mx[j] = t[j]; }
        LOG("[gpl] %2d vs/fs %016llx %016llx: full %.1f ms; libraries %.1f + %.1f + %.1f + %.1f ms, fast link %.2f ms; "
            "optimized link %.1f ms\n", i, (unsigned long long)k->prog->prep_vh, (unsigned long long)k->prog->prep_fh,
            t[0], t[1], t[2], t[3], t[4], t[5], t[6]);
    }
    if (!ok) { LOG("[gpl] probe: every build failed\n"); return; }
    double libs = sum[1] + sum[2] + sum[3] + sum[4];
    LOG("[gpl] probe summary, %d pipelines (%.0f ms in all): full %.0f ms (avg %.1f, max %.1f); "
        "libraries %.0f ms (vertex input %.1f, pre-rasterization %.0f, fragment shader %.0f, fragment output %.1f) "
        "+ fast link %.1f ms (avg %.2f, max %.2f); optimized link %.0f ms (avg %.1f, max %.1f)\n",
        ok, gpl_ms_since(t0), sum[0], sum[0] / ok, mx[0], libs, sum[1], sum[2], sum[3], sum[4], sum[5], sum[5] / ok, mx[5],
        sum[6], sum[6] / ok, mx[6]);
}
#else
static void gpl_probe_note(Pipe *pp) { (void)pp; }
static void gpl_probe(void) {}
#endif

// a colour clear of attachment `index` (CMD_CLEAR_COLOR; a DiscardColor's clear to zero)
static void clear_color_cmd(int index, int kind, const void *x, uint32_t mask) {
    NvnTexture *ct_ = index >= 0 && index < st.rt.ncolor ? st.rt.color[index] : NULL;
    snap_reason = "clear-color"; snapshots_invalidate_cleared(ct_, ct_ ? written_level(ct_, index) : 32);
    if (gfxhost__env_on("NXGLUE_DEBUG_LOG:log_clears", 0) && index < st.rt.ncolor && st.rt.color[index])
        LOG("[cclear] frame %llu idx %d %ux%u f%#x mask %#x\n", (unsigned long long)renderer_present_count(), index,
            st.rt.color[index]->width, st.rt.color[index]->height, st.rt.color[index]->format, mask);
    if (exec_ct_on() && index < st.rt.ncolor && st.rt.color[index])
        LOG("[ct] clear-color %p mask %#x sc %d %d %d %d\n", (void *)st.rt.color[index], mask, st.scissor[0][0], st.scissor[0][1],
            st.scissor[0][2], st.scissor[0][3]);
    if (index < st.rt.ncolor && st.rt.color[index]) alias_before_write(st.rt.color[index], 0, "clear");
    if (index < st.rt.ncolor && st.rt.color[index]) clear(index, kind, x, mask, false, 0, false, 0, 0);
}

// ClearTexture as its own pass: the texture alone as the target, the region as the scissor (CMD_CLEAR_TEXTURE)
static void clear_texture_now(NvnTexture *t, const NvnTextureView *view, bool has_view, const int32_t *rg, const float *color,
                              int kind, uint32_t mask) {
    RtState saved = st.rt;
    int32_t sc[4];
    memcpy(sc, st.scissor[0], sizeof sc);
    vk_end_pass();
    memset(&st.rt, 0, sizeof st.rt);
    st.rt.ncolor = 1;
    st.rt.color[0] = t;
    if (has_view) { st.rt.cview[0] = *view; st.rt.has_cview[0] = 1; }
    st.rt_dirty = true;
    if (rg[3] > 0 && rg[4] > 0) { st.scissor[0][0] = rg[0]; st.scissor[0][1] = rg[1]; st.scissor[0][2] = rg[3]; st.scissor[0][3] = rg[4]; }
    else { st.scissor[0][0] = st.scissor[0][1] = 0; st.scissor[0][2] = st.scissor[0][3] = 16384; }
    clear(0, kind, color, mask, false, 0, false, 0, 0);
    vk_end_pass();
    st.rt = saved;
    memcpy(st.scissor[0], sc, sizeof sc);
    st.rt_dirty = true;
}

__typeof__(ctd) ctd;
static int ctd_on_ = -1;
static bool ctd_flushing;
static bool ctd_on(void) {
    if (ctd_on_ < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:clear_defer");
        ctd_on_ = !e || atoi(e) != 0;
        LOG("[vk] deferred texture clears: %s (NXGLUE_DEBUG_FEATURE=clear_defer)\n", ctd_on_ ? "on" : "off");
    }
    return ctd_on_;
}
static void ctd_flush_one(int i) {
    __typeof__(ctd[0]) c = ctd[i];
    ctd_drop(i);
    stat_ctd_done++;
    stat_ctd_why[ctd_why]++;
    clear_texture_now(c.t, &c.view, c.has_view, c.rg, c.color, c.kind, c.mask);
}
void ctd_flush_tex(NvnTexture *t) {
    if (hd_n && t) hd_forget(t);  // (a read: a discard mark ends too)
    if (!ctd_n || !t || ctd_flushing) return;
    int i = ctd_find(t);
    if (i < 0) return;
    ctd_flushing = true;
    ctd_flush_one(i);
    ctd_flushing = false;
}
static void ctd_flush_all(void) {
    hd_n = 0;
    if (!ctd_n || ctd_flushing) return;
    ctd_flushing = true;
    while (ctd_n) ctd_flush_one(ctd_n - 1);
    ctd_flushing = false;
}
void vk_ctd_flush_all(void) { ctd_why = 4; ctd_flush_all(); }  // (device.c: the present)
void vk_ctd_texture_destroyed(NvnTexture *t) {     // (textures.c)
    if (hd_n) hd_forget(t);
    if (t->backend && ((TexBackend *)t->backend)->sten_state == 1) sten_keep(t->backend);  // (off the state-1 list)
    int i;
    while ((i = ctd_find(t)) >= 0) ctd_drop(i);
}
// the subresource and format a 2D colour view of `t` renders (vk_view: a view's level, first layer and format, when set)
static void ctd_view_key(const NvnTexture *t, const NvnTextureView *v, bool has, uint32_t k[3]) {
    k[0] = has && (v->setmask & 1) ? v->base_level : 0;
    k[1] = has && (v->setmask & 2) ? v->min_layer : 0;
    k[2] = has && (v->setmask & 4) ? v->format : t->format;
}
static bool ctd_same_view(const NvnTexture *t, const NvnTextureView *a, bool ha, const NvnTextureView *b, bool hb) {
    uint32_t ka[3], kb[3];
    ctd_view_key(t, a, ha, ka);
    ctd_view_key(t, b, hb, kb);
    return !memcmp(ka, kb, sizeof ka);
}
// true: the clear is held (ctd[])
static bool ctd_defer(NvnTexture *t, const NvnTextureView *view, bool has_view, const int32_t *rg, const float *color, int kind,
                      uint32_t mask) {
    if (!ctd_on() || ctd_flushing || (mask & 0xF) != 0xF || renderer_format_is_depth(t->format) || t->samples > 1) return false;
    if (in_pass)  // (a texture the open pass draws into: cleared at its place in the pass's order, as before)
        for (int i = 0; i < 9; i++) if (open_tex[i] == t) return false;
    uint32_t nly = t->target == 4 || t->target == 6 || t->target == 8 || t->target == 9 ? t->depth : 1;
    if (has_view && (view->setmask & 2) && view->num_layers != 1 && nly > 1) return false;  // (several layers: one 2D target view can't take it)
    if (!has_view && nly > 1) return false;
    uint32_t lv = has_view && (view->setmask & 1) ? view->base_level : 0;
    uint32_t ew = t->width >> lv, eh = t->height >> lv;
    if (!ew) ew = 1;
    if (!eh) eh = 1;
    if (rg[3] > 0 && rg[4] > 0 && (rg[0] > 0 || rg[1] > 0 || (uint32_t)(rg[0] + rg[3]) < ew || (uint32_t)(rg[1] + rg[4]) < eh)) return false;
    int i = ctd_find(t);
    if (i < 0) {
        if (ctd_n == CTD_MAX) { ctd_why = 5; ctd_flush_tex(ctd[0].t); }
        i = ctd_n++;
    }
    ctd[i].t = t;
    ctd[i].view = *view;
    ctd[i].has_view = has_view;
    memcpy(ctd[i].rg, rg, sizeof ctd[i].rg);
    memcpy(ctd[i].color, color, sizeof ctd[i].color);
    ctd[i].kind = kind;
    ctd[i].mask = mask;
    stat_ctd_held++;
    return true;
}
// (begin_pass, before it ends the open pass) held clears of the new targets that can't be the load op: done now
void ctd_before_pass(void) {
    if (!ctd_n || ctd_flushing) return;
    uint32_t minw = UINT32_MAX, minh = UINT32_MAX;
    for (int i = 0; i <= st.rt.ncolor && i <= 8; i++) {
        NvnTexture *x = i < st.rt.ncolor ? st.rt.color[i] : st.rt.depth;
        if (!x) continue;
        bool hv = i < st.rt.ncolor ? st.rt.has_cview[i] : st.rt.has_dview;
        const NvnTextureView *v = i < st.rt.ncolor ? &st.rt.cview[i] : &st.rt.dview;
        uint32_t lv = hv && (v->setmask & 1) ? v->base_level : 0;
        uint32_t w = x->width >> lv, h = x->height >> lv;
        if (w < minw) minw = w ? w : 1;
        if (h < minh) minh = h ? h : 1;
    }
    for (int i = 0; i < st.rt.ncolor; i++) {
        NvnTexture *x = st.rt.color[i];
        int k = x ? ctd_find(x) : -1;
        if (k < 0) continue;
        uint32_t lv = ctd[k].has_view && (ctd[k].view.setmask & 1) ? ctd[k].view.base_level : 0;
        uint32_t w = x->width >> lv ? x->width >> lv : 1, h = x->height >> lv ? x->height >> lv : 1;
        bool same = ctd_same_view(x, &ctd[k].view, ctd[k].has_view, &st.rt.cview[i], st.rt.has_cview[i]);
        for (int j = 0; j < st.rt.ncolor && same; j++) if (j != i && st.rt.color[j] == x) same = false;  // (bound twice)
        if (!same || w != minw || h != minh) {
            static int nlog;
            if (tc_on > 0 && nlog++ < 20) {
                uint32_t ka[3], kb[3];
                ctd_view_key(x, &ctd[k].view, ctd[k].has_view, ka);
                ctd_view_key(x, &st.rt.cview[i], st.rt.has_cview[i], kb);
                LOG("[tiles] held clear of %ux%u fmt %#x done: slot %d, clear view lv %u ly %u fmt %#x, target view lv %u ly %u fmt %#x, "
                    "texture %ux%u at that level, render area %ux%u\n", x->width, x->height, x->format, i, ka[0], ka[1], ka[2], kb[0],
                    kb[1], kb[2], w, h, minw, minh);
            }
            ctd_why = 1;
            ctd_flush_tex(x);
        }
    }
    if (st.rt.depth) { ctd_why = 1; ctd_flush_tex(st.rt.depth); }
}
// (draw_, before its pass and snapshots) the held clears of the textures the draw reads
// the textures a draw samples: any stencil in state 1 is put back first
void sten_before_draw(Prog *pr) {
    if (!sten1_n) return;
    ShaderInfo *infos[2] = {pr->vi, pr->fi};
    for (int sg = 0; sg < 2 && sten1_n; sg++)
        for (int k = 0; k < infos[sg]->ntex && sten1_n; k++) {
            ShaderTexture *stx = &infos[sg]->tex[k];
            NvnTexture *t = stx->is_image ? NULL : shader_texture_object(sg, stx);
            if (!t && (stx->is_image || stx->bindless)) { sten_restore_all(); return; }
            if (t && t->backend) sten_restore(t->backend);
        }
}
void ctd_before_draw(Prog *pr) {
    if (!ctd_n) return;
    ShaderInfo *infos[2] = {pr->vi, pr->fi};
    for (int sg = 0; sg < 2 && ctd_n; sg++)
        for (int k = 0; k < infos[sg]->ntex && ctd_n; k++) {
            ShaderTexture *stx = &infos[sg]->tex[k];
            NvnTexture *t = stx->is_image ? NULL : shader_texture_object(sg, stx);
            if (!t && (stx->is_image || stx->bindless)) { ctd_why = 3; ctd_flush_all(); return; }
            ctd_why = 0;
            ctd_flush_tex(t);
        }
}

// (NXGLUE_DEBUG_TEST=honor_discards) target `t` (colour slot `idx`, -1: depth / stencil) discarded: its next load is DONT_CARE
static void discard_mark(NvnTexture *t, int idx) {
    stat_hd_marked++;
    if (pass_pending && in_pass && !st.rt_dirty) {  // (the open pass has recorded nothing: its own load op)
        if (idx >= 0 && (uint32_t)idx < pend_ri.colorAttachmentCount && pend_ca[idx].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) {
            pend_ca[idx].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            stat_hd_used++;
            return;
        }
        if (idx < 0 && (pend_ri.pDepthAttachment || pend_ri.pStencilAttachment)) {
            if (pend_da.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) pend_da.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            if (pend_sa.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) pend_sa.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            stat_hd_used++;
            return;
        }
    }
    for (int i = 0; i < hd_n; i++) if (hd_tex[i] == t) return;
    if (hd_n == 16) hd_n--;
    hd_tex[hd_n++] = t;
}




// ================================================================== executor (renderer.m exec_list)
static void exec_list(uint64_t handle, int depth) {
    uint64_t p = (uint64_t)(uintptr_t)gfxhost__cmd_list(handle);   // (the handle itself, or its host records: cmdbuf.c)
    uint32_t prev_op = ~0u;
    for (int guard = 0; guard < 10000000; guard++) {
        if (!p) {   // a null list or jump target (a call of a list the game never recorded): skipped, logged
            static _Atomic int warned;
            if (warned++ < 16)
                LOG("[nvn] exec: null command list (handle %llx, depth %d, record %d, after op %u): skipped\n",
                    (unsigned long long)handle, depth, guard, prev_op);
            return;
        }
        CmdRec *r = (CmdRec *)(uintptr_t)p;
        prev_op = r->op;
        void *x = r->extra;
        if (r->op < CMD_COUNT) op_counts[r->op]++;
        switch (r->op) {
        case CMD_END: return;
        case CMD_JUMP: p = r->x[0]; continue;
        case CMD_OWNER_MARKER:   // (D27: recorded only by an owned core; replayed on every execution of the list)
            if (gfxhost__core_on_marker) gfxhost__core_on_marker(x, (uint32_t)r->x[0]);
            break;
        case CMD_CALL: {
            const uint64_t *h = x;
            for (uint64_t i = 0; i < r->x[0] && depth < 8; i++) exec_list(h[i], depth + 1);
            break;
        }
        case CMD_BIND_PROGRAM: bind_program((NvnProgram *)(uintptr_t)r->x[0], (uint32_t)r->x[1]); break;
        case CMD_BIND_BLEND: { uint8_t *b = x; memcpy(st.blend[b[0] & 7], b, 8); break; }
        case CMD_BIND_CHANNEL_MASK: memcpy(&st.channel_mask, x, 4); break;
        case CMD_BIND_COLOR: memcpy(st.color_state, x, 4); break;
        case CMD_BIND_DEPTH_STENCIL: memcpy(st.ds, x, 8); break;
        case CMD_BIND_MULTISAMPLE: memcpy(st.ms, x, 0x18); break;
        case CMD_BIND_POLYGON: memcpy(st.poly, x, 4); break;
        case CMD_BIND_VERTEX_ATTRIB:
            st.nattrib = (int)r->x[0] > 16 ? 16 : (int)r->x[0];
            memcpy(st.attrib, x, st.nattrib * 4);
            break;
        case CMD_BIND_VERTEX_STREAM:
            st.nstream = (int)r->x[0] > 16 ? 16 : (int)r->x[0];
            memcpy(st.stream, x, st.nstream * 8);
            break;
        case CMD_BIND_VERTEX_BUFFERS:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(&st.vbuf[r->x[0] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_BIND_UNIFORM_BUFFERS:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 18 && r->x[0] < 6; i++)
                memcpy(&st.ubuf[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_BIND_STORAGE_BUFFERS:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 16 && r->x[0] < 6; i++)
                memcpy(&st.sbuf[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_BIND_TEXTURES:
            if (r->x[4] == DEFERRED_ARRAY_TAG) x = (void *)deferred_bind_src(r, x);
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 32 && r->x[0] < 6; i++)
                memcpy(&st.tex[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 8, 8);
            break;
        case CMD_BIND_SEPARATE_TEXTURES:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 128 && r->x[0] < 6; i++)
                memcpy(&st.sep_tex[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 8, 8);
            break;
        case CMD_BIND_SEPARATE_SAMPLERS:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 32 && r->x[0] < 6; i++)
                memcpy(&st.sep_smp[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 8, 8);
            break;
        case CMD_BIND_IMAGES:
            if (r->x[4] == DEFERRED_ARRAY_TAG) x = (void *)deferred_bind_src(r, x);
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 8 && r->x[0] < 6; i++)
                memcpy(&st.img[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 8, 8);
            break;
        case CMD_SET_TEXTURE_POOL: st.tpool = (NvnDescPool *)(uintptr_t)r->x[0]; break;
        case CMD_SET_SAMPLER_POOL: st.spool = (NvnDescPool *)(uintptr_t)r->x[0]; break;
        case CMD_SET_RENDER_TARGETS: {
            const struct { uint64_t tex[8]; NvnTextureView views[8]; uint8_t has_view[8]; uint64_t depth;
                           NvnTextureView dview; uint8_t has_dview; } *rt = x;
            RtState prev = st.rt;  // the same targets again: keep the pass (a restart = full barrier + reload)
            memset(&st.rt, 0, sizeof st.rt);
            st.rt.ncolor = (int)r->x[0] > 8 ? 8 : (int)r->x[0];
            for (int i = 0; i < st.rt.ncolor; i++) {
                st.rt.color[i] = (NvnTexture *)(uintptr_t)rt->tex[i];
                st.rt.cview[i] = rt->views[i];
                st.rt.has_cview[i] = rt->has_view[i];
            }
            st.rt.depth = (NvnTexture *)(uintptr_t)rt->depth;
            st.rt.dview = rt->dview;
            st.rt.has_dview = rt->has_dview;
            static int always = -1;
            if (always < 0) always = gfxhost__env_on("NXGLUE_DEBUG_TEST:pass_restart", 0);
            if (always || memcmp(&prev, &st.rt, sizeof prev)) st.rt_dirty = true;
            break;
        }
        case CMD_SET_VIEWPORTS:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(st.viewport[r->x[0] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_SET_SCISSORS:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(st.scissor[r->x[0] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_SET_DEPTH_RANGES:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(st.depth_range[r->x[0] + i], (uint8_t *)x + i * 8, 8);
            break;
        case CMD_SET_BLEND_COLOR: memcpy(st.blend_color, x, 16); break;
        case CMD_SET_STENCIL: {
            int face = (int)r->x[0];
            for (int f = 0; f < 2; f++) {
                if (!(face & (1 << f))) continue;
                if (r->x[6] == 0) st.stencil_ref[f] = (uint32_t)r->x[1];
                else if (r->x[6] == 1) st.stencil_mask[f] = (uint32_t)r->x[1];
                else st.stencil_vmask[f] = (uint32_t)r->x[1];
            }
            break;
        }
        case CMD_SET_POLYGON_OFFSET: memcpy(st.poly_offset, r->f, sizeof st.poly_offset); break;
        case CMD_SET_PRIMITIVE_RESTART: st.prim_restart = r->x[0] != 0; st.restart_index = (uint32_t)r->x[1]; break;
        case CMD_SET_DEPTH_CLAMP:
            if ((r->x[0] != 0) != st.depth_clamp) { static int n; if (n++ < 4) LOG("[nvn] depth clamp %s\n", r->x[0] ? "on" : "off"); }
            st.depth_clamp = r->x[0] != 0; break;
        case CMD_SET_ALPHA_REF: st.alpha_ref = r->f[0]; break;
        case CMD_SET_POINT_SIZE: st.point_size = r->f[0]; break;
        case CMD_SET_COPY_STRIDES: st.copy_row_stride = r->x[0]; st.copy_image_stride = r->x[1]; break;
        case CMD_CLEAR_COLOR:
            if ((int)r->x[0] >= 0 && (int)r->x[0] < st.rt.ncolor && fs_clear(st.rt.color[(int)r->x[0]], "clear")) break;
            clear_color_cmd((int)r->x[0], (int)r->x[5], x, (uint32_t)r->x[2]); break;
        case CMD_DISCARD_COLOR: {
            // (cmdbuf.c: DiscardColor) a clear to (0,0,0,0) unless NXGLUE_DEBUG_FEATURE=keep_discard=1 (see there)
            static int keep = -1;
            if (keep < 0) keep = gfxhost__env_on("NXGLUE_DEBUG_FEATURE:keep_discard", 0);
            static const float zero[4];
            tc_discard((int)r->x[0]);
            int idx = (int)r->x[0];
            if (idx >= 0 && idx < st.rt.ncolor && fs_clear(st.rt.color[idx], "discard")) break;
            if ((honor_discards() & HD_COLOR) && idx >= 0 && idx < st.rt.ncolor && st.rt.color[idx]) {
                discard_mark(st.rt.color[idx], idx);
                break;
            }
            if (!keep) clear_color_cmd((int)r->x[0], 0, zero, 0xF);
            break;
        }
        case CMD_DISCARD_DEPTH_STENCIL:  // (contents kept unless NXGLUE_DEBUG_TEST=honor_discards: see cmdbuf.c)
            tc_discard(-1);
            if ((honor_discards() & HD_DEPTH) && st.rt.depth) discard_mark(st.rt.depth, -1);
            break;
        case CMD_CLEAR_TEXTURE: {
            // ClearTexture(cmd, texture, view, region, color, mask): a render-target clear of the texture alone (renderer.m)
            const struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; float color[4]; } *ct = x;
            NvnTexture *t = (NvnTexture *)(uintptr_t)ct->tex;
            if (!t) break;
            if (fs_clear(t, "clear-texture")) break;
            uint32_t clv = ct->has_view && (ct->view.setmask & 1) ? ct->view.base_level : 0;  // (the level clear_texture_now renders into)
            const TexBackend *ctb = t->backend;
            clv = !ctb || !ctb->levels ? 32 : clv < ctb->levels ? clv : ctb->levels - 1;
            snap_reason = "clear-texture"; snapshots_invalidate_cleared(t, clv);
            sten_mark(t);
            alias_before_write(t, 0, "clear");
            uint32_t mask = (uint32_t)r->x[4] ? (uint32_t)r->x[4] : 0xF;
            if (ctd_defer(t, &ct->view, ct->has_view, ct->region, ct->color, (int)r->x[6], mask)) break;
            clear_texture_now(t, &ct->view, ct->has_view, ct->region, ct->color, (int)r->x[6], mask);
            break;
        }
        case CMD_CLEAR_DEPTH_STENCIL:
            if (fs_clear(st.rt.depth, "clear-depth")) break;
            snap_reason = "clear-depth"; snapshots_invalidate_cleared(st.rt.depth, st.rt.depth ? written_level(st.rt.depth, -1) : 32);
            if (exec_ct_on() && st.rt.depth)
                LOG("[ct] clear-depth %p d%d s%d sc %d %d %d %d\n", (void *)st.rt.depth, r->x[0] != 0, r->x[2] != 0, st.scissor[0][0],
                    st.scissor[0][1], st.scissor[0][2], st.scissor[0][3]);
            if (st.rt.depth && naliases) {  // (copy aliases: which aspects of the depth target this clear replaces whole)
                NvnTexture *d = st.rt.depth;
                bool whole = st.scissor[0][0] <= 0 && st.scissor[0][1] <= 0 && (int64_t)st.scissor[0][0] + st.scissor[0][2] >= (int64_t)d->width &&
                             (int64_t)st.scissor[0][1] + st.scissor[0][3] >= (int64_t)d->height &&
                             !(st.rt.has_dview && (((st.rt.dview.setmask & 1) && st.rt.dview.base_level) ||
                                                   ((st.rt.dview.setmask & 2) && st.rt.dview.min_layer)));
                for (int i = 0; i < st.rt.ncolor; i++)  // (the clear covers the smallest attachment only)
                    if (st.rt.color[i] && (st.rt.color[i]->width < d->width || st.rt.color[i]->height < d->height)) whole = false;
                VkImageAspectFlags full = 0;
                if (whole && r->x[0] != 0) full |= VK_IMAGE_ASPECT_DEPTH_BIT;
                if (whole && renderer_format_has_stencil(d->format) && (r->x[2] & 0xFF) == 0xFF) full |= VK_IMAGE_ASPECT_STENCIL_BIT;
                if (!renderer_format_has_stencil(d->format)) full |= VK_IMAGE_ASPECT_STENCIL_BIT;
                if (exec_ct_on())
                    LOG("[ct] alias clear %p full %#x (whole %d, x0 %llu x1 %#llx x2 %#llx, dview %d/%#x, ncolor %d)\n", (void *)d, full, whole,
                        (unsigned long long)r->x[0], (unsigned long long)r->x[1], (unsigned long long)r->x[2], st.rt.has_dview,
                        st.rt.dview.setmask, st.rt.ncolor);
                alias_before_write(d, full, "clear");
            }
            if (st.rt.depth) {
                bool has_stencil = renderer_format_has_stencil(st.rt.depth->format);
                clear(-1, 0, NULL, 0, r->x[0] != 0, r->f[0], has_stencil && r->x[2] != 0, (uint32_t)r->x[1], (uint32_t)r->x[2]);
            }
            break;
        case CMD_DISPATCH:
            tc_dispatch();
            ctd_why = 3;
            ctd_flush_all();
            sten_restore_all();  // (NXGLUE_DEBUG_TUNE=stencil_ops: what compute reads isn't followed)
            dispatch_compute((uint32_t)r->x[0], (uint32_t)r->x[1], (uint32_t)r->x[2]);
            break;
        case CMD_DRAW_ARRAYS: exec_draw(r, false); break;
        case CMD_DRAW_ELEMENTS: exec_draw(r, true); break;
        // (indirect: ind_draw. Records: arrays mode, indirect; elements mode, type, index, indirect; the Count forms
        // add the count buffer, the most draws and the stride)
        case CMD_DRAW_ARRAYS_INDIRECT: ind_draw(r, false, r->x[1], 0, 1, 0); break;
        case CMD_DRAW_ELEMENTS_INDIRECT: ind_draw(r, true, r->x[3], 0, 1, 0); break;
        case CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT: ind_draw(r, false, r->x[1], r->x[2], (uint32_t)r->x[3], (uint32_t)r->x[4]); break;
        case CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT: ind_draw(r, true, r->x[3], r->x[4], (uint32_t)r->x[5], (uint32_t)r->x[6]); break;
        case CMD_DISPATCH_INDIRECT:
            tc_dispatch();
            ctd_why = 3;
            ctd_flush_all();
            sten_restore_all();
            ind_dispatch(r->x[0]);
            break;
        case CMD_CLEAR_BUFFER:
            ind_clear(r->x[0], (uint32_t)r->x[1], (uint32_t)r->x[2]);
            break;
        case CMD_UPDATE_UNIFORM_BUFFER:
            // (a uniform buffer read in place in this submission may be the target: its earlier draws run - and finish:
            //  the GPU reads the buffer in place when it runs, so the write waits for it - first)
            if (dmap_ubo_seq == vk_pending_seq() && vk_dmap_overlaps(r->x[0] + r->x[2], r->x[3])) {
                uint64_t q = vk_pending_seq();
                vk_dmap_inline_flush();
                renderer_flush();
                wait_why = "inline uniform update into a pool on a dma-buf";
                vk_wait_seq(q);
            }
            memcpy((void *)(uintptr_t)(r->x[0] + r->x[2]), x, r->x[3]);
            guest_copy_flush();  // (cbuf copies shared within the submission are stale now)
            break;
        case CMD_FENCE_SYNC: {
            static int fence_flush = -1;
            if (fence_flush < 0) fence_flush = gfxhost__env_on("NXGLUE_DEBUG_TEST:fence_flush", 0);
            if (fence_flush) renderer_flush();
            extern void nvn_sync_set_seq(uint64_t guest, uint64_t seq);
            if (r->x[1]) nvn_sync_set_seq(r->x[1], renderer_fence_seq());
            break;
        }
        case CMD_XFB_BIND: xfb_cmd_bind(r, x); break;
        case CMD_XFB_BEGIN: case CMD_XFB_END: case CMD_XFB_PAUSE: case CMD_XFB_RESUME: xfb_cmd(r->op, r->x[0]); break;
        case CMD_RESET_COUNTER:
            if ((uint32_t)r->x[0] == 1) occ_reports = 0;  // (SAMPLES_PASSED)
            break;
        case CMD_REPORT_COUNTER: {
            // The game times its GPU work with these (two per frame) and drops to 30 fps when that looks slow: the
            // host clock now, replaced by the GPU's time at this point once the submission is done (cq_resolve).
            uint64_t *out = (uint64_t *)(uintptr_t)r->x[1];
            uint32_t type = (uint32_t)r->x[0];
            static uint32_t seen;
            if (type < 32 && !(seen & (1u << type))) { seen |= 1u << type; LOG("[nvn] ReportCounter type %u\n", type); }
            int mode = vk_counter_mode();
            static uint64_t frame_seen = ~0ull, frame_ts;
            extern uint64_t vk_frame_counter(void);
            if (mode == 1 && vk_frame_counter() != frame_seen) { frame_seen = vk_frame_counter(); frame_ts = ns_to_gpu_ticks(gfxhost__now_ns()); }
            if (!out) break;
            out[0] = type == 1 ? occlusion_value() : 0;  // (1: SAMPLES_PASSED, see occlusion_value; other counters 0)
            out[1] = gpu_clock(mode == 1 ? frame_ts : mode == 3 ? gfxhost__now_ns() : ns_to_gpu_ticks(gfxhost__now_ns()));  // (3 legacy: ns, the old bug)
            static uint64_t *prev_out;  // (frame pacing: the pair's start)
            // (overlap) the game reads this pair before its GPU work is done: the end counter reports the latest
            // completed pair's GPU span after this pair's start (the frame before, as a frame-late measurement)
            if (mode == 2 && overlap_on() && prev_out && out - prev_out == 2) out[1] = prev_out[1] + atomic_load(&g_last_gpu_frame_ticks);
            prev_out = out;
            {   // (test) NXGLUE_DEBUG_TEST=test_counter_delay_ms=<ms>: stall the host after a frame's first counter - a slow CPU
                static double delay = -1;
                static uint64_t delayed_frame = ~0ull;
                if (delay < 0) delay = gfxhost__getenv("NXGLUE_DEBUG_TEST:test_counter_delay_ms") ? atof(gfxhost__getenv("NXGLUE_DEBUG_TEST:test_counter_delay_ms")) : 0;
                if (delay > 0 && vk_frame_counter() != delayed_frame) {
                    delayed_frame = vk_frame_counter();
                    gfxhost__sleep_rel_ns((uint64_t)(delay * 1e6));
                }
            }
            if (mode == 2 && type == 0) {  // (type 0: timestamp)
                VkCommandBuffer cb = vk_cmd();  // (first: may begin the buffer, which resets the slot's queries)
                CounterQ *q = &cq[cur_sub];
                pthread_mutex_lock(&cq_lock);
                if (q->pool && q->n < CQ_MAX) {
                    rec_CmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, q->pool, q->n);
                    q->out[q->n++] = out;
                } else if (q->pool) gfxhost__lim_hit(GFXHOST_LIM_CQ, "counter queries (CQ_MAX 64 per submission): a timestamp report not written");
                pthread_mutex_unlock(&cq_lock);
            }
            break;
        }
        case CMD_SIGNAL_EVENT:
            ev_note(r->x[0], (uint32_t)r->x[1], (uint32_t)r->x[4]);  // (event, mode, location, flags, value)
            break;
        case CMD_COPY_TEXTURE_TO_TEXTURE: { const TexRefRec *t = x; fs_copy((NvnTexture *)(uintptr_t)t[0].tex, (NvnTexture *)(uintptr_t)t[1].tex); copy_texture(&t[0], &t[1], r->x[6]); break; }
        case CMD_DOWNSAMPLE: { const TexRefRec *t = x; fs_copy((NvnTexture *)(uintptr_t)t[0].tex, (NvnTexture *)(uintptr_t)t[1].tex); copy_texture(&t[0], &t[1], 1); break; }
        case CMD_COPY_BUFFER_TO_TEXTURE: ctd_why = 2; ctd_flush_tex((NvnTexture *)(uintptr_t)((const TexRefRec *)x)->tex); fs_write_tex((NvnTexture *)(uintptr_t)((const TexRefRec *)x)->tex); copy_buffer_to_texture(r->x[0], x); break;
        case CMD_COPY_TEXTURE_TO_BUFFER: fs_read_tex((NvnTexture *)(uintptr_t)((const TexRefRec *)x)->tex, "a copy to a buffer"); copy_texture_to_buffer(x, r->x[3]); break;
        case CMD_COPY_BUFFER_TO_BUFFER:
            wait_why = "buffer -> buffer copy";
            renderer_flush();
            memmove((void *)(uintptr_t)r->x[1], (void *)(uintptr_t)r->x[0], r->x[2]);
            vk_chg_mark(r->x[1], r->x[2]);
            break;
        default: break;
        }
        p += r->size;
    }
}


void backend_execute(uint64_t handle) {
    PROF_T0();
    exec_list(handle, 0);
    PROF_ADD(prof_exec);
    if (prof) cum_exec += gfxhost__now_ns() - prof_t0_;
    static int sync_submit = -1;
    if (sync_submit < 0) sync_submit = gfxhost__env_on("NXGLUE_DEBUG_TEST:sync_submit", 0);
    if (sync_submit) renderer_flush();
    else renderer_submit();
}
