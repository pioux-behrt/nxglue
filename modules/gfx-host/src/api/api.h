// gfx-host internal: the B2 implementation of include/gfxhost_next.h (CONTRACTS §1.12). Built from src/api/ and
// src/device/ only: it does not link the stage-A core (src/nvn/), which still needs LASRecomp until M1b.
// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gfxhost_next.h"
#include "gfxhost_vulkan.h"
#ifdef GFXHOST_TESTING
#  include "gfxhost_testing.h"
#else
typedef struct GfxhostFault GfxhostFault;   // the fault seam exists only in a testing build
#endif
#include "../device/device.h"
#include "gmem.h"
#include "jobsched.h"   // (not "sched.h": -Isrc/api would shadow <sched.h>)

// What GfxhostPresentTarget.native points at (opaque in the public headers; gfxhost_vk_present_target reads it).
// backend repeats the target's tag so a target copied by value or with a stale native pointer is caught.
struct GfxhostPresentNative {
    uint32_t backend;                    // GFXHOST_BACKEND_VULKAN
    uint32_t format;                     // VkFormat
    VkCommandBuffer cb;
    VkImage image;
    VkImageView view;
};

#define GFXHOST__VERSION ((uint32_t)GFXHOST_LIB_VERSION)   // include/gfxhost_next.h
#define GFXHOST__NVN_API_DEFAULT ((53u << 16) | 207u)    // GfxhostConfig.nvn_api 0
#define GFXHOST__FAULT_POINTS 10u
#define GFXHOST__FAULT_DEVICE_LOST 1u                    // GFXHOST_FAULT_DEVICE_LOST
#define GFXHOST__FAULT_ALLOC 2u                          // GFXHOST_FAULT_ALLOC (gfxhost_testing.h; a release build has none)
#define GFXHOST__FAULT_LOCK_BUSY 7u                      // GFXHOST_FAULT_LOCK_BUSY
#define GFXHOST__FAULT_CACHE_WRITE 4u                    // GFXHOST_FAULT_CACHE_WRITE
#define GFXHOST__FAULT_DISK_FULL 5u                      // GFXHOST_FAULT_DISK_FULL
#define GFXHOST__FAULT_CACHE_CORRUPT 6u                  // GFXHOST_FAULT_CACHE_CORRUPT
#define GFXHOST__FAULT_KILL 8u                           // GFXHOST_FAULT_KILL
#define GFXHOST__KILL_AFTER_TEMP_WRITE 1u                // GFXHOST_KILL_* (gfxhost_testing.h)
#define GFXHOST__KILL_AFTER_RENAME 2u
#define GFXHOST__KILL_MID_MERGE 3u
#define GFXHOST__KILL_MID_SEEN_FLUSH 4u
#define GFXHOST__KILL_IN_DESTROY 5u
#define GFXHOST__KILL_POINTS 6u
#define GFXHOST__TEST_MANUAL_RENDER (1u << 0)                // GFXHOST_TEST_MANUAL_RENDER (inst->test_flags is 0 in a release build)
#define GFXHOST__EV_LOST_KIND 4u                         // the bit index of GFXHOST_EV_DEVICE_LOST
#define GFXHOST__EV_FRAME_KIND 0u                        // the bit index of GFXHOST_EV_FRAME
#define GFXHOST__FRAMES_PENDING 64u                      // recorded presents waiting to run (frames.c)
#define GFXHOST__PT_SLOTS_MAX 3u                         // present target slots: frames in flight (CONTRACTS §6: <= 3)
#define GFXHOST__SC_MAX 8u                               // swapchain images (surface.c)
#define GFXHOST__GW_CTX_MAX 64u                          // guest contexts whose blocked time is kept (D28)
#define GFXHOST__EV_TICKET_KIND 2u                       // the bit index of GFXHOST_EV_TICKET
// tickets (tickets.c, C5, D29): a slot of the table; state 0 = free, else GFXHOST_TICKET_*; rb: its readback slot + 1
typedef struct GfxhostTicketSlot {
    uint16_t gen;
    uint8_t state, rb;
    uint64_t user;
} GfxhostTicketSlot;
// a readback slot (GFXHOST_MAX_READBACKS): the ticket holding it (0: free), its copy (assigned: recorded for a frame;
// inflight: its fence not yet seen signalled), the host-visible buffer and an RGBA8 image for converting blits
typedef struct GfxhostRb {
    uint64_t t;
    int assigned, inflight;
    VkCommandBuffer cb;
    VkFence fence;
    VkBuffer buf;
    VkDeviceMemory mem;
    void *map;
    int noncoh;   // map is host-cached but not coherent: invalidate before reading
    uint64_t cap;
    VkImage tmp;
    VkDeviceMemory tmp_mem;
    uint32_t tmp_w, tmp_h;
    uint32_t w, h, nvn_format;
    uint64_t frame;
} GfxhostRb;
#define GFXHOST__ROT_JUNK 4u    // views a frame's rotation draws make (rotate.c, D25)
#define GFXHOST__MK_COUNTS 32u  // (D27) cmd_marker's per (command buffer, plugin) counts kept
#define GFXHOST__MK_KINDS 6u    // (D27) marker kinds: 1 present, 2 scene, 3 rule, 4 cmd, 5 signal
#define GFXHOST__ROT_PIPES 4u   // rotation pipelines, one per output format
// One frame slot of the library's present target (present.c, D18): a command buffer, its fence, and the image
// present_record draws on (made at the presented texture's size and remade when it changes)
typedef struct GfxhostPtSlot {
    VkCommandBuffer cb;
    VkFence fence;
    VkSemaphore acq;                     // the swapchain image's acquire (D22)
    int busy;                            // submitted, the fence not yet waited
    VkImage image;
    VkDeviceMemory mem;
    VkImageView view;
    uint32_t w, h, format;
    VkDescriptorPool dpool;              // (D25) the rotation draws' sets this frame, reset when the slot comes round
    VkImageView junk[GFXHOST__ROT_JUNK]; // and the views made for them (the frame image's, the swapchain image's)
    uint32_t njunk;
} GfxhostPtSlot;
// What the plain setters set (D20), as one recorded present sees it: written under inst->lock with the setter's number,
// copied into each recorded present, read when that frame executes
typedef struct GfxhostOut {
    float crop[4];                       // GfxhostPresentState fields (CONTRACTS §1.6), merged by its `set` mask
    uint32_t bars_rgba, rotation, filter;
    GfxhostPacing pacing;                // policy TRUTHFUL until pacing_set
    GfxhostRenderScale scale;            // mode MATCH until set_render_scale
} GfxhostOut;
#define GFXHOST__NOMINAL_REFRESH_NS 16666667ull   // no display (no surface): display ticks at a nominal 60 Hz (D20)
typedef struct GfxhostFramePending {
    uint64_t serial, frame, setter_seq, recorded_ns;
    GfxhostOut out;
    int paced;                           // its pacing wait is done (frames.c gfxhost__frame_pace)
} GfxhostFramePending;
#define GFXHOST__EV_RETRANS_KIND 6u                      // the bit index of GFXHOST_EV_RETRANSLATED
#define GFXHOST__EV_CACHE_KIND 7u                        // the bit index of GFXHOST_EV_CACHE (GfxhostEvent.kind)
#define GFXHOST__EV_KINDS 8u                             // the 1.0 kinds are bits 0..7
_Static_assert(GFXHOST_EV_CACHE == 1ull << GFXHOST__EV_CACHE_KIND, "GFXHOST__EV_CACHE_KIND");
_Static_assert(GFXHOST_EV_FRAME == 1ull << GFXHOST__EV_FRAME_KIND, "GFXHOST__EV_FRAME_KIND");
_Static_assert(GFXHOST_EV_DEVICE_LOST == 1ull << GFXHOST__EV_LOST_KIND, "GFXHOST__EV_LOST_KIND");
#ifdef GFXHOST_TESTING
_Static_assert(GFXHOST_FAULT_DEVICE_LOST == GFXHOST__FAULT_DEVICE_LOST, "GFXHOST__FAULT_DEVICE_LOST");
_Static_assert(GFXHOST_FAULT_ALLOC == GFXHOST__FAULT_ALLOC, "GFXHOST__FAULT_ALLOC");
_Static_assert(GFXHOST_FAULT_LOCK_BUSY == GFXHOST__FAULT_LOCK_BUSY, "GFXHOST__FAULT_LOCK_BUSY");
_Static_assert(GFXHOST_FAULT_CACHE_WRITE == GFXHOST__FAULT_CACHE_WRITE && GFXHOST_FAULT_DISK_FULL == GFXHOST__FAULT_DISK_FULL &&
               GFXHOST_FAULT_CACHE_CORRUPT == GFXHOST__FAULT_CACHE_CORRUPT && GFXHOST_FAULT_KILL == GFXHOST__FAULT_KILL,
               "the cache fault points");
_Static_assert(GFXHOST_KILL_AFTER_TEMP_WRITE == GFXHOST__KILL_AFTER_TEMP_WRITE && GFXHOST_KILL_AFTER_RENAME == GFXHOST__KILL_AFTER_RENAME &&
               GFXHOST_KILL_MID_MERGE == GFXHOST__KILL_MID_MERGE && GFXHOST_KILL_MID_SEEN_FLUSH == GFXHOST__KILL_MID_SEEN_FLUSH &&
               GFXHOST_KILL_IN_DESTROY == GFXHOST__KILL_IN_DESTROY, "the kill points");
_Static_assert(GFXHOST_TEST_MANUAL_RENDER == GFXHOST__TEST_MANUAL_RENDER, "GFXHOST__TEST_MANUAL_RENDER");
#endif

// ---- fault points (gfxhost_testing.h): counted in every build, a fault fires only in a testing build
typedef struct GfxhostFaults {
    const GfxhostFault *table;
    uint32_t count;
    uint64_t reached[GFXHOST__FAULT_POINTS], fired[GFXHOST__FAULT_POINTS];
} GfxhostFaults;
// counts one reach of point; 1 when a fault of the table fires there
int gfxhost__fault(GfxhostFaults *f, uint32_t point);
int gfxhost__fault_arg(GfxhostFaults *f, uint32_t point, uint64_t *arg);   // as gfxhost__fault, with the entry's arg
// calloc(n, size) / realloc(p, size), each one reach of GFXHOST_FAULT_ALLOC (f NULL: not counted); gfxhost__free
// releases the result (a testing build counts the live ones for gfxhost_test_live, so every result goes back through
// gfxhost__free, never free). Callers serialise on f: create holds gfxhost__inst_lock, later calls inst->lock.
void *gfxhost__calloc(GfxhostFaults *f, size_t n, size_t size);
void *gfxhost__realloc(GfxhostFaults *f, void *p, size_t size);
void gfxhost__free(void *p);
// as gfxhost__calloc, but not counted live: for the arrays src/device/vk_setup.c (shared with the stage-A core)
// allocates through its callback and releases with free()
void *gfxhost__calloc_untracked(GfxhostFaults *f, size_t n, size_t size);
#ifdef GFXHOST_TESTING
#include <stdatomic.h>
extern atomic_int_fast64_t gfxhost__live_queues;   // open event queues (events.c), for gfxhost_test_live
void gfxhost__test_next_serial(uint64_t next);      // create.c: the next instance serial (tests/b2lib t_lib_wrap)
#endif

// ---- errors (errors.c): the calling thread's last error, "<call>: <GFXHOST_E_ name>: <detail>" (CONTRACTS §0 r5)
GfxhostResult gfxhost__fail(GfxhostResult r, const char *call, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
GfxhostResult gfxhost__ok(GfxhostResult r);   // clears the last error, returns r
void gfxhost__clear_error(void);

// ---- lanes (CONTRACTS §0): what the calling thread is running. P (0) outside every library callback;
// the library sets R / I / W around each callback it calls (gfxhost__lane_enter / _leave), so a public call from
// inside one sees it. Every public call that can fail checks it first (C2 comes before C1, §0 precedence); the void
// calls log and ignore a wrong-lane call; gfxhost_version, _abi, _result_name, _last_error and the calls that reach
// no instance (guest_reserve / _release, vk_instance_extensions, test_live) and lane H (handle_fault) don't check.
#define GFXHOST__LANE_P 0u
#define GFXHOST__LANE_R 1u
#define GFXHOST__LANE_I 2u
#define GFXHOST__LANE_W 3u
#define GFXHOST__ON_P   (1u << GFXHOST__LANE_P)
#define GFXHOST__ON_PR  (GFXHOST__ON_P | 1u << GFXHOST__LANE_R)
extern _Thread_local uint32_t gfxhost__lane;
// fails with E_WRONG_LANE naming the lane (fatal under GFXHOST_VALIDATE); returns the code
GfxhostResult gfxhost__wrong_lane(const char *call);
void gfxhost__wrong_lane_void(const char *call);   // the void calls: logged (to the live instance) and ignored
#define GFXHOST__LANE_OK(allowed) ((((allowed) >> gfxhost__lane) & 1u) != 0)
#define GFXHOST__LANE(call, allowed) do { if (!GFXHOST__LANE_OK(allowed)) return gfxhost__wrong_lane(call); } while (0)
#define GFXHOST__LANE_OR(call, allowed, fail) \
    do { if (!GFXHOST__LANE_OK(allowed)) return (void)gfxhost__wrong_lane(call), (fail); } while (0)
#define GFXHOST__LANE_VOID(call, allowed) do { if (!GFXHOST__LANE_OK(allowed)) { gfxhost__wrong_lane_void(call); return; } } while (0)
static inline uint32_t gfxhost__lane_enter(uint32_t lane) { uint32_t was = gfxhost__lane; gfxhost__lane = lane; return was; }
static inline void gfxhost__lane_leave(uint32_t was) { gfxhost__lane = was; }

// ---- rules
typedef struct GfxhostRule {
    uint32_t plugin_id;
    uint32_t stage, quirks, variant;
    uint32_t enabled, kind;
    uint64_t hash;
    uint64_t generation, applied_generation;
    uint64_t applied_serial;             // (D27) the present at which applied_generation was reached; 0: none yet
    uint32_t plain_pending;              // (D27) a draw-time rule's plain enable, applied at the next recorded present
    char *replace;
    uint32_t replace_len;
    char *note;                          // GfxhostShaderRule.note, copied (r12), or NULL
    uint32_t pending;                    // (D39) re-translations queued for this generation and not finished
    uint32_t xlat_unsent;                // (D39) APPLIED at a present: EV_RETRANSLATED and its log line to send
} GfxhostRule;

typedef struct GfxhostHookCount {         // gfxhost_hook_stats, per (plugin, hook); under inst->lock
    uint64_t calls, total_ns, max_ns, overruns, budget_errors;
} GfxhostHookCount;

typedef struct GfxhostPlug {
    char *name;
    uint32_t flags;                      // GFXHOST_PLUGIN_*
    void *ctx;                           // GfxhostPlugin.plugin_ctx
    void (*on_shader)(GfxhostWorkerCtx *c, const GfxhostShaderInfo *s, GfxhostShaderEdit *e);
    pthread_mutex_t shader_mu;           // one on_shader at a time unless GFXHOST_PLUGIN_CONCURRENT_OK
    GfxhostHookCount hk[GFXHOST_HOOK_PASS_RECORD + 1];
    uint32_t hooks;                      // bit GFXHOST_HOOK_* set when the plugin has that hook
    uint32_t first_rule, rule_count;     // its config rules: ids first_rule .. first_rule + rule_count - 1
    char *variants;                      // seed text (config) and added text, concatenated
    uint64_t variants_len;               // bytes held (with a newline put between two texts where one lacked it)
    uint64_t variants_given;             // bytes the port gave: at most GFXHOST_MAX_VARIANT_TEXT in all
    uint32_t snip_count;                 // (X1, D36) its snippets: kind and XXH3-64 of kind + text, by id - 1 (the
    uint32_t *snip_kind;                 // edit hash names snippets by their text; the text itself is copied when
    uint64_t *snip_hash;                 // edits are applied, M1b)
} GfxhostPlug;

// ---- shaders given to gfxhost_prep_add (prep.c): one per distinct HASH_V1, owned by the instance's table
// QUEUED -> READY (translated, its SPIR-V in the store or built) or FAILED (not decodable, not translatable, or not
// compiled: logged, counted), X1 (D36)
enum { GFXHOST__SH_QUEUED = 1, GFXHOST__SH_READY, GFXHOST__SH_FAILED };
typedef struct GfxhostShader {
    uint64_t hash;
    uint32_t stage;                      // the blob's (0: from the header when the job runs)
    uint32_t state;                      // GFXHOST__SH_*
    uint8_t *code;                       // the hashed bytes: const_offset + const_size
    uint64_t len, const_offset;
    // (X1) after the job: the SPIR-V entry's key, the interface and the translator features (GFXHOST__XF_* bits)
    uint8_t key[16];
    uint32_t attr_mask, out_mask, features;
    uint32_t rstage;                     // the stage it resolved to (0 until its first build)
} GfxhostShader;

// ---- the translator (xlat.c)
enum { GFXHOST__XF_GMEM_LOAD, GFXHOST__XF_GMEM_STORE, GFXHOST__XF_TEXTURE, GFXHOST__XF_IMAGE, GFXHOST__XF_BINDLESS,
       GFXHOST__XF_CBUF_INDEXED, GFXHOST__XF_DISCARD, GFXHOST__XF_DEPTH_OUT, GFXHOST__XF_POINT_SIZE,
       GFXHOST__XF_LOCAL_MEM, GFXHOST__XF_PUSH, GFXHOST__XF_RSCALE, GFXHOST__XF_COUNT };
typedef struct GfxhostXlatOut {
    uint8_t key[16];                     // the SPIR-V entry's key
    uint32_t attr_mask, out_mask;        // the translator's interface (vertex inputs / fragment varyings; outputs)
    uint32_t features;                   // GFXHOST__XF_* bits
    uint32_t insts;                      // instructions translated
    int cached;                          // the entry was in the store (not compiled)
    uint32_t mismatch;                   // (D39) bit i: replacement i doesn't match the original's interface
    char error[256];                     // why it failed
} GfxhostXlatOut;
extern const char gfxhost__translator_id[];
const char *gfxhost__xlat_feature_name(uint32_t i);   // GFXHOST__XF_* -> its manifest name
// the hash of plugin_id's edit (0: an empty edit, no part in the key); -1: it names a snippet the plugin doesn't
// have or of the wrong kind (the edit is rejected for this shader)
int gfxhost__xlat_edit_hash(GfxhostInstance *inst, uint32_t plugin_id, const GfxhostShaderEdit *e, uint64_t *out);
// translates s (stage resolved) with the edits' hashes in plugin order, and makes sure its SPIR-V entry exists:
// 0 built or found, -1 failed (out->error); no lock held by the caller
// (D39) the translation rules' part: xflags GFXHOST__XB_*, and the enabled replacements (their text hash and the
// interface they declare): one that doesn't match the translation's interface is left out of the key (out->mismatch)
#define GFXHOST__XB_NO_OPT  1u   // GFXHOST_Q_NO_OPT: no SPIR-V optimisation
#define GFXHOST__XB_PRECISE 2u   // GFXHOST_Q_PRECISE: NoContraction on every stage
typedef struct GfxhostXlatRep { uint64_t text_hash; uint32_t in, out; } GfxhostXlatRep;
#define GFXHOST__XLAT_MAX_PARTS (GFXHOST_MAX_PLUGINS + 16u)
int gfxhost__xlat_build(GfxhostInstance *inst, const GfxhostShader *s, uint32_t stage, uint64_t variant,
                        const uint64_t *edits, uint32_t nedit, const GfxhostXlatRep *reps, uint32_t nrep,
                        uint32_t xflags, GfxhostXlatOut *out);
// (pica-shader G2) GLSL text from a guest-GPU front end other than the Maxwell translator (src/pica/sh_glsl.c) to
// SPIR-V through the same compile settings, and its entry in the shared store: the key is XXH3-128 over the stage, the
// text's hash and length, GFXHOST_GLSL_ABI, the SPIR-V target and the translator id. 0 built or found (out->key;
// out->cached when it was in the store), -1 failed (out->error); stage VS, FS or CS; xflags GFXHOST__XB_*
int gfxhost__xlat_glsl(GfxhostInstance *inst, const char *glsl, uint32_t stage, uint32_t xflags, GfxhostXlatOut *out);

// ---- the seen list (store.c, CONTRACTS §2.5 r7): this game's records, read at create (CONFIG) or the freeze
typedef struct GfxhostSeen {
    uint32_t stage;                        // GFXHOST_STAGE_*
    uint64_t hash, variant;
    uint8_t key[16];                       // the SPIR-V entry's key, in text order
} GfxhostSeen;

// ---- the guest clock (clock.c): a sequence lock over the mapping; floor = the latest value any read returned
typedef struct GfxhostGuestClock {
    atomic_uint_fast64_t seq;
    atomic_uint_fast64_t a_base_host, a_base_guest;
    atomic_uint a_num, a_den;
    atomic_int_fast64_t a_offset;
    atomic_uint_fast64_t floor;
    pthread_mutex_t writer;
    // a snapshot's plain copy (snapshot() fills these)
    uint64_t base_host, base_guest;
    uint32_t num, den;
    int64_t offset;
} GfxhostGuestClock;

// ---- library threads (threads.c): the worker pools, planned at create and started at its end
#define GFXHOST__MAX_CPUS 256u                 // GfxhostThreadPlacement.cpu_mask
typedef struct GfxhostThr {
    GfxhostInstance *inst;
    pthread_t th;
    uint32_t role, index, worker;          // GFXHOST_ROLE_*, index within the role, scheduler worker index
    uint32_t placement;                    // GFXHOST_PLACED_*, set by the thread at start
    uint64_t os_tid;
    char name[16];
    int started, joinable;
    int set_cpu, set_nice;                 // what the thread applies at start
    int32_t nice;
    uint64_t cpus[GFXHOST__MAX_CPUS / 64];
} GfxhostThr;

// ---- the usage manifest (usage.c, CONTRACTS §3 r12): mechanism counters, written at destroy
enum {
    GFXHOST__U_PACE_TRUTHFUL, GFXHOST__U_PACE_HOLD, GFXHOST__U_PACE_FIXED, GFXHOST__U_PACE_TICKS,
    GFXHOST__U_SCALE_MATCH, GFXHOST__U_SCALE_FIXED, GFXHOST__U_SCALE_FACTOR, GFXHOST__U_PRESENT_SET,
    GFXHOST__U_RULES_ADD, GFXHOST__U_RULES_ENABLE, GFXHOST__U_VARIANTS_ADD, GFXHOST__U_EVENTS_OPEN,
    GFXHOST__U_PREP_FREEZE, GFXHOST__U_COUNT
};

typedef struct GfxhostSet {
    char *key, *value;
    uint32_t origin;                     // GFXHOST_SETTING_ORIGIN_*
} GfxhostSet;

struct GfxhostEventQueue {
    GfxhostInstance *inst;
    uint64_t mask;
    uint32_t depth, head, count, stats_level;
    GfxhostEvent *ring;
    // kinds that found the ring full with no entry of their kind waiting: one merged entry per kind, held until
    // poll frees a slot (then moved to the ring's end). Non-zero only while the ring is full.
    uint64_t overflow;
    GfxhostEvent over[GFXHOST__EV_KINDS];
    uint32_t hw;            // (ring counters) the most entries waiting at once
    uint64_t full_merges;   // events that found the ring full and merged (logged at close)
};

struct GfxhostInstance {
    uint64_t serial;                     // unique per create (per-thread setter state is keyed by it)
    GfxhostHost host;
    GfxhostPlatform platform;
    int has_platform;
    uint32_t flags, test_flags;
    uint32_t nvn_api;
    // device
    VkInstance vki;
    int vki_port;                        // vki is the port's (GfxhostVkConfig.instance): never destroyed by the library
    VkPhysicalDeviceProperties vk_props;
    uint32_t ts_bits;
    GfxhostVkDev vk;
    int core_attached;                   // the C0 bridge's core runs on this device (bridge.c; testing builds)
    GfxhostGuestRegion regions[GFXHOST_MAX_REGIONS];   // the config's, copied (the bridge gives the core its heap)
    uint32_t region_count;
    // (H10, gmem.c) library-owned guest memory per region (same index), and the aliases (published lock-free)
    GfxhostGmem gmem[GFXHOST_MAX_REGIONS];
    GfxhostGmemAlias gm_alias[GFXHOST__MAX_ALIASES];
    _Atomic uint32_t gm_nalias;
    pthread_mutex_t gm_alias_mu;
    int gm_alias_inited;
    uint32_t gm_layout;                  // (D50) GFXHOST__GL_*: the GPU regions' layout, fixed at create
    GfxhostGmemSparseQ gm_sq;            // (D51) the sparse layout's bind queue
    GfxhostDevInfo dev;
    GfxhostDevFeat feat;                 // what the device-policy rows' mechanisms need (src/device/policy.c)
    uint32_t device_class, perf_tier;
    // config copies
    GfxhostSet *settings;
    uint32_t setting_count;
    GfxhostThreadPlacement placements[GFXHOST_THREAD_ROLE_COUNT];
    uint32_t placement_count;
    GfxhostPlug *plugs;
    uint32_t plug_count;
    GfxhostRule *rules;                    // id = index + 1
    uint32_t rule_count, rule_cap;
    uint64_t glsl_bytes;                 // snippets and replacements held (GFXHOST_MAX_GLSL_BYTES)
    // events
    pthread_mutex_t lock;                // events, rules, the setter counter
    GfxhostEventQueue *queues[GFXHOST_MAX_EVENT_QUEUES];
    // cache
    GfxhostCacheState cache;
    char root[GFXHOST_MAX_CACHE_ROOT_BYTES + 1];
    char driver_dir[GFXHOST_CACHE_PATH_MAX];  // <root>/v<N>/driver/<uuid>-<env>
    // the pipeline cache (pcache_store.c, D32): the instance's one VkPipelineCache, the hash and length of what is on
    // disk (loaded or last saved), and the saves done
    VkPipelineCache pcache;
    uint64_t pc_saved, pc_saved_len, pc_saves;
    atomic_uint_fast64_t cache_added;      // bytes this run wrote under the root, not yet in the size index (prune.c)
    // the I/O thread (io.c, D34), under io_mu: started on demand, ends when idle
    GfxhostThr io_thr;
    int io_on;                             // a thread may start (not SYNC_WORKERS); else the work runs inline
    pthread_mutex_t io_mu;
    pthread_cond_t io_cv;                  // (CLOCK_MONOTONIC)
    uint32_t io_pending;                   // GFXHOST__IO_* queued
    int io_running, io_ended, io_stop;
    uint64_t io_starts;
    atomic_int io_housekept;               // the run's housekeeping queued
    atomic_uint_fast64_t io_last_pc_ns;    // the last periodic pipeline save queued (monotonic)
#ifdef GFXHOST_TESTING
    int pct_on;                            // the test codec (pcache_store.c): this run's data is pct, not the driver's
    uint8_t *pct;
    size_t pct_len;
#endif
    // shaders (prep.c), under lock: open addressing by hash, at most half full
    GfxhostShader **shaders;
    uint32_t shader_cap, shader_count, shaders_failed;
    uint32_t shaders_ready, spirv_built, spirv_cached;   // (X1) translated; of those, compiled / found in the store
    int xlat_opts_warned;                // (xlat.c) this instance's translator options differ from the process's
    uint32_t *rule_ix;                     // rule ids by hash (open addressing), rebuilt when rule_count changes
    uint32_t rule_ix_cap, rule_ix_n;
    // the seen list (store.c), under lock once threads run
    GfxhostSeen *seen;
    uint32_t seen_count;
    // (seen.c, X1, D37) records waiting for a flush, and the set of records the list holds or will hold
    GfxhostSeen *seen_pend;
    uint32_t seen_pend_n, seen_pend_cap;
    uint64_t *seen_set;
    uint32_t seen_set_n, seen_set_cap;
    uint32_t *seen_hix, seen_hix_cap;   // (D38) seen records by hash (index + 1)
    atomic_int seen_dirty;                 // a record was noted since the last flush was queued
    // setters
    atomic_uint_fast64_t setter_seq;     // the last number handed out
    uint64_t guest_frame;
    // frames (frames.c, D16), under lock: recorded presents waiting to run, the finished records
    uint64_t present_serial;               // the last recorded present's serial (0: none yet)
    GfxhostFramePending fr_pend[GFXHOST__FRAMES_PENDING];
    uint32_t fr_pend_head, fr_pend_n, fr_pend_warned;
    uint64_t fr_done, fr_last_ns;          // the last finished serial; when it finished
    uint64_t fr_last_tick;                 // (D24) the display clock's tick when it finished (0: no clock)
    // the display clock (vsync.c, D24): the VSYNC thread's ticks, under vs_mu; the refresh period it ticks at
    pthread_mutex_t vs_mu;
    pthread_cond_t vs_cv;                  // (CLOCK_MONOTONIC) broadcast at every tick and when the thread leaves
    uint64_t vs_ticks;
    int vs_running, vs_leave;
    _Atomic uint64_t refresh_ns;           // the swapchain's refresh while one exists (when known), else nominal
    GfxhostFrameRecord fr_hist[GFXHOST_STATS_HISTORY];
    // the present target (present.c, D18): touched only by the thread executing a frame (one at a time, D16) and by
    // destroy once frames have stopped
    GfxhostOut out;                        // (D20) under lock: the plain setters' state now
    uint32_t frames_in_flight;             // the config's, 0 = device policy (2)
    VkCommandPool pt_pool;
    GfxhostPtSlot pt[GFXHOST__PT_SLOTS_MAX];
    uint32_t pt_slots, pt_next, pt_gen, pt_format, pt_warned, pt_failed;
    // the surface and swapchain (surface.c, D22), under pt_mu, which the frame's end (present.c) holds too
    pthread_mutex_t pt_mu;
    VkSurfaceKHR sc_surface;               // the port's, attached (§2.6 ATTACHED); NULL: NONE
    VkSwapchainKHR sc;
    uint32_t sc_w, sc_h, sc_format, sc_count, sc_req_w, sc_req_h;
    VkImage sc_img[GFXHOST__SC_MAX];
    VkSemaphore sc_done[GFXHOST__SC_MAX];  // per image: the frame's copy done, the present waits on it
    int sc_stale, sc_lost;                 // remake at the next frame; lost: present nothing until vk_surface_set
    uint32_t sc_mode, sc_knob_warned;      // (D24) the swapchain's VkPresentModeKHR; a bad knob value logged once
    uint32_t sc_turns;                     // (D25) the swapchain's preTransform in clockwise quarter turns
    uint32_t scale_warned;                 // (D26) a clamped render scale logged once
    // markers (setters.c, D27), under lock: plain draw-time enables waiting for a present; cmd_marker's count per
    // (command buffer, plugin) since that buffer's last draw; executed markers by kind (white-box)
    uint32_t rules_plain_pending;
    uint32_t rules_xlat_pending;           // (D39) a translation rule is PENDING (re-translations, or the next present)
    uint32_t rules_xlat_unsent;            // (D39) a rule was APPLIED at a present: its event and log line to send
    struct { uint64_t cb, draws; uint32_t plugin, n; } mk_count[GFXHOST__MK_COUNTS];
    uint32_t mk_count_next;
    uint64_t mk_exec[GFXHOST__MK_KINDS];
    // the rotation draw (rotate.c, D25), made at the first odd quarter turn, under pt_mu
    VkShaderModule rot_vs, rot_fs;
    VkDescriptorSetLayout rot_dsl;
    VkPipelineLayout rot_pl;
    VkSampler rot_smp[2];                  // NEAREST, LINEAR
    struct { uint32_t format; VkPipeline p; } rot_pipe[GFXHOST__ROT_PIPES];
    uint32_t rot_npipe, rot_failed;
#ifdef GFXHOST_TESTING
    uint32_t test_force_turns;             // (white-box) 1 + the quarter turns sc_make takes as currentTransform's
#endif
    uint32_t sc_frame_w, sc_frame_h;       // the last presented texture's size: the extent when neither the surface
                                           // nor the port gives one (create's vk->surface, D23)
    // test seams
#ifdef GFXHOST_TESTING
    GfxhostFault faults[GFXHOST_MAX_FAULTS];
#endif
    GfxhostFaults fs;                      // .table = faults in a testing build, else NULL
    // the worker scheduler (sched.c): buckets = plugins + 1
    GfxhostSched sched;
    GfxhostGuestClock gclock;              // clock.c
    // library threads (threads.c): fixed after create; thr_ready / started under lock
    GfxhostThr *thr;
    uint32_t thr_count, thr_ready;
    uint32_t thr_workers;                  // thr[0 .. thr_workers) are the scheduler's workers; the RENDER thread after
    // the RENDER thread (D19), under lock: the loop it is handed (the core's, through the bridge), and the leave flag
    void *(*rt_fn)(void *);
    int rt_taken, rt_leave;
    pthread_cond_t thr_cv;
    atomic_uint thr_warned;                // placement warnings already logged, a bit per (role, part)
    pthread_mutex_t submit_mu;             // the VkQueue (externally synchronised): gfxhost__queue_submit
    atomic_uint dev_state;                 // GFXHOST_DEVICE_OK, or GFXHOST_DEVICE_LOST (terminal; lost.c)
    // guest waits (C4, D28): cancel_waits' count (the pacer's and the display clock's waits end when it moves), and
    // the ns each guest context spent blocked in the core's guest waits (gfxhost_blocked_ns), under gw_mu
    atomic_uint_fast64_t cancel_gen;
    pthread_mutex_t gw_mu;
    struct { void *ctx; uint64_t ns; } gw_blocked[GFXHOST__GW_CTX_MAX];
    uint32_t gw_n;
    int gw_full_logged;
    // tickets and readbacks (tickets.c, C5, D29), under tk_mu: the table (allocated at the first ticket), the
    // outstanding count, the next slot to try; the readback slots and their command pool
    uint64_t kill_reached[GFXHOST__KILL_POINTS];   // (faults.c, under lock) each kill point's reaches
    pthread_mutex_t tk_mu;
    GfxhostTicketSlot *tk;
    uint32_t tk_live, tk_hint;
    GfxhostRb rb[GFXHOST_MAX_READBACKS];
    VkCommandPool rb_pool;
    // usage manifest (r12)
    char *usage_path;                      // GfxhostConfig.usage_manifest, copied; NULL = none
    atomic_uint_fast64_t usage[GFXHOST__U_COUNT];
};

void gfxhost__use(GfxhostInstance *inst, uint32_t mech);   // counts one use of GFXHOST__U_*
GfxhostResult gfxhost__usage_write(GfxhostInstance *inst);  // OK, or E_IO with last_error (no file: OK)
// the settings lookup (snapshot -> device policy -> default) and the library's knobs, for setting_get and usage.c
const char *gfxhost__setting_lookup(GfxhostInstance *inst, const char *key, uint32_t *source);
uint32_t gfxhost__knob_total(void);
const char *gfxhost__knob_key(uint32_t i);

// ---- the one instance (GFXHOST_MAX_INSTANCES 1)
extern pthread_mutex_t gfxhost__inst_lock;
extern GfxhostInstance *gfxhost__live;

void gfxhost__log(GfxhostInstance *inst, uint32_t level, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

// ---- validation helpers (glsl_abi.c, variants.c)
// 0: inside GFXHOST_GLSL_ABI; else what was found (static text, for last_error)
const char *gfxhost__glsl_abi_violation(const char *text, uint32_t len);
// the locations a replacement declares as in / out (bits; D39)
void gfxhost__glsl_interface(const char *text, uint32_t len, uint32_t *in, uint32_t *out);
// 0: the text is well-formed; else the 1-based number of the first bad line
uint64_t gfxhost__variants_bad_line(const char *text, uint64_t len);

// ---- rules (rules.c)
// checks one batch of rules (C1, stage, hash, GLSL ABI, limits); call is the public call's name for last_error
GfxhostResult gfxhost__rules_check(const char *call, const char *owner, const GfxhostShaderRule *r, uint32_t n,
                               uint32_t hash_version, uint32_t room, uint64_t glsl_room);
uint64_t gfxhost__rules_glsl_bytes(const GfxhostShaderRule *r, uint32_t n);   // replacement bytes in a batch
uint32_t gfxhost__rule_kind(const GfxhostShaderRule *r);
const char *gfxhost__stage_name(uint32_t stage);   // "vs" .. "cs", "any"

// markers in the guest's command stream (D27; bridge.c: the core's command buffers, none in a release build)
int gfxhost__mk_find(GfxhostInstance *inst, uint64_t cb, int *recording);   // 1: a live guest command buffer
uint64_t gfxhost__mk_current(GfxhostInstance *inst);                        // the calling thread's, else 0
int gfxhost__mk_record(GfxhostInstance *inst, uint64_t cb, const void *p, uint32_t len);   // 0, -1, -2 (no room)
uint64_t gfxhost__mk_draws(GfxhostInstance *inst, uint64_t cb);
void gfxhost__marker_exec(GfxhostInstance *inst, const void *p, uint32_t len);
enum { GFXHOST__MK_PRESENT = 1, GFXHOST__MK_SCENE, GFXHOST__MK_RULE, GFXHOST__MK_CMD, GFXHOST__MK_SIGNAL };
typedef struct GfxhostMk {   // a marker's payload in the guest's command stream (at most GFXHOST__BRIDGE_MARKER_MAX)
    uint32_t kind, a;        // a: the rule id (RULE), plugin id (CMD), sig (SIGNAL)
    uint64_t b;              // b: the generation the marker makes (RULE), value (CMD), arg (SIGNAL)
    union { GfxhostPresentState ps; GfxhostScene scene; } u;
} GfxhostMk;
_Static_assert(sizeof(GfxhostMk) <= 256, "a marker fits GFXHOST__BRIDGE_MARKER_MAX");
GfxhostResult gfxhost__mk_cb(GfxhostInstance *inst, const char *call, uint64_t *cb);   // CURRENT resolved; §0 order
GfxhostResult gfxhost__mk_put(GfxhostInstance *inst, const char *call, uint64_t cb, const GfxhostMk *m, uint32_t len);   // (setters.c) the executor reached one
void gfxhost__rules_at_present(GfxhostInstance *inst, uint64_t serial);   // (rules.c, under lock) plain enables applied

// ---- the C0 core bridge (bridge.c, testing builds only). The stage-A core as a process
// singleton: attached at the first gfxhost_proc that finds an entry point, on that instance's device, never torn
// down. Without GFXHOST_TESTING none of this exists and the proc calls answer as B2 did.
#ifdef GFXHOST_TESTING
// 0, or the result proc fails with (an instance other than the one the core was attached to)
GfxhostResult gfxhost__bridge_need(GfxhostInstance *inst, const char *call);
GfxhostProc gfxhost__bridge_lookup(const char *nvn_name);
// after loss (Q4, D31): the entry point's no-op (the counting thunk when inst holds the core, else a plain no-op with
// the same answer); NULL for an unknown name. Never attaches the core.
GfxhostProc gfxhost__bridge_lookup_lost(GfxhostInstance *inst, const char *nvn_name);
uint32_t gfxhost__bridge_count(void);
const char *gfxhost__bridge_name(uint32_t i);
// the usage manifest (usage.c): entry point i's calls through gfxhost_proc, its name and capture subsystem
// (NULL: none); 0 when inst isn't the one the core is attached to, or i is past the table
int gfxhost__bridge_usage(GfxhostInstance *inst, uint32_t i, uint64_t *calls, const char **name, const char **subsystem);
// the core's pairs renumbered and kept by a bail-out; 0 (both 0) when inst isn't the attached one
int gfxhost__bridge_varying_counts(GfxhostInstance *inst, uint64_t *renumbered, uint64_t *kept);
// destroy, under gfxhost__inst_lock: an attached instance gives its VkDevice and VkInstance to the core
void gfxhost__bridge_release(GfxhostInstance *inst);
void gfxhost__bridge_stop(GfxhostInstance *inst);
uint32_t gfxhost__bridge_run_frames(GfxhostInstance *inst, uint32_t n);   // (MANUAL_RENDER) frames run
// gfxhost_test_live: 1 once the core holds a VkInstance and a VkDevice that a destroyed instance made
uint64_t gfxhost__bridge_held_vk(void);
// C4 (D28): the attached instance's device is lost (every NVN call a no-op from now on); cancel_waits for the core
void gfxhost__bridge_lost(void);
void gfxhost__bridge_cancel_waits(void);
#endif

// ---- settings (create.c): 1 when key is a knob of this library (a device-policy row or a core knob)
int gfxhost__is_knob(const char *key);

// ---- driver environment key (src/nvn/vulkan/driver_env.c, the one file that reads the environment)
uint64_t gfxhost__driver_env_hash(void);

// ---- events (events.c)
void gfxhost__event_post(GfxhostInstance *inst, uint32_t kind, uint64_t a, uint64_t b);
void gfxhost__event_post_frame(GfxhostInstance *inst, uint32_t kind, uint64_t frame, uint64_t a, uint64_t b);
// frames.c (D16): a recorded present (the guest's thread); a frame's work submitted (draws: its draw count); stats
void gfxhost__frame_recorded(GfxhostInstance *inst);
void gfxhost__frame_executed(GfxhostInstance *inst, uint64_t draws);
// (the executing thread, before the frame's target is submitted) the oldest pending frame's pacing wait, once (D20);
// *out gets that frame's setter state (defaults when nothing is pending); 0: no frame pending
int gfxhost__frame_pace(GfxhostInstance *inst, GfxhostOut *out);
void gfxhost__out_init(GfxhostOut *o);
// (D26) the executing frame's render scale for the next frames' targets: the oldest pending frame's GfxhostRenderScale
// against the presented texture's guest size gw x gh and the output; *sx, *sy unchanged when nothing is pending
void gfxhost__render_scale_of(GfxhostInstance *inst, uint32_t gw, uint32_t gh, float *sx, float *sy);
int gfxhost__scale_compute(const GfxhostRenderScale *s, uint32_t gw, uint32_t gh, uint32_t ow, uint32_t oh,
                           float *sx, float *sy);   // pure; 1 = clamped
void gfxhost__sleep_until(GfxhostInstance *inst, uint64_t t);   // the platform clock's ns (the port's sleep if given)
// vsync.c (D24): the display clock. init / fini with the instance; run is the VSYNC thread's loop until leave
void gfxhost__vsync_init(GfxhostInstance *inst);
void gfxhost__vsync_fini(GfxhostInstance *inst);
void gfxhost__vsync_run(GfxhostInstance *inst);
void gfxhost__vsync_leave(GfxhostInstance *inst);
int gfxhost__vsync_tick(GfxhostInstance *inst, uint64_t *tick);   // 1: the clock runs (*tick = its count)
// 1 once the clock has reached tick; 0: no clock, it is leaving, or timeout_ns passed first
int gfxhost__vsync_wait(GfxhostInstance *inst, uint64_t tick, uint64_t timeout_ns);
uint64_t gfxhost__refresh_ns(GfxhostInstance *inst);
int gfxhost__refresh_set(GfxhostInstance *inst, uint64_t ns);   // 0 = nominal; 0 returned: ns out of range (nominal)
uint32_t gfxhost__present_mode_pick(const char *knob, const uint32_t *modes, uint32_t n, int *known);
GfxhostResult gfxhost__frame_stats(GfxhostInstance *inst, uint64_t serial, GfxhostFrameRecord *out, const char *call);
// present.c (C2b, D18): an executed frame's presented image (layout GENERAL) copied into the library's present
// target, GfxhostHost.present_record called on it (lane R), the target submitted; nothing without a present_record.
// The caller owns the VkQueue until it returns (the core's recorder is drained and idle)
void gfxhost__present_frame(GfxhostInstance *inst, VkImage src, uint32_t format, uint32_t w, uint32_t h);
void gfxhost__present_fini(GfxhostInstance *inst);   // destroy (frames stopped): the target's objects waited, freed
// surface.c (C3, D22), under pt_mu: 1 and *img when attached and an image was acquired (acq signalled at it)
int gfxhost__sc_acquire(GfxhostInstance *inst, VkSemaphore acq, uint32_t *img);
void gfxhost__sc_present(GfxhostInstance *inst, uint32_t img);   // after the frame's submit: vkQueuePresentKHR
void gfxhost__sc_stale(GfxhostInstance *inst);                   // an acquired image not presented: remake
void gfxhost__sc_release(GfxhostInstance *inst);                 // slots waited, the swapchain destroyed, NONE
GfxhostResult gfxhost__sc_attach(GfxhostInstance *inst, VkSurfaceKHR s, uint32_t w, uint32_t h, const char *call);
void gfxhost__sc_record(GfxhostInstance *inst, GfxhostPtSlot *s, VkCommandBuffer cb, uint32_t img);   // present.c
// rotate.c (D25): quarter turns on the present path
uint32_t gfxhost__turns_of_transform(uint32_t t);   // a pure VkSurfaceTransformFlagBitsKHR rotation -> 0..3
void gfxhost__rot_fini(GfxhostInstance *inst);
void gfxhost__rot_slot_reset(GfxhostInstance *inst, GfxhostPtSlot *s);
void gfxhost__rot_slot_free(GfxhostInstance *inst, GfxhostPtSlot *s);
VkImageView gfxhost__rot_view(GfxhostInstance *inst, GfxhostPtSlot *s, VkImage img, uint32_t format);
int gfxhost__rot_draw(GfxhostInstance *inst, GfxhostPtSlot *s, VkCommandBuffer cb, VkImageView srcv, VkImageLayout srcl,
                      uint32_t sw, uint32_t sh, const int32_t sr[4], VkImageView dstv, uint32_t dfmt,
                      const int32_t dr[4], uint32_t q, VkFilter filter);
int gfxhost__blit_ok(GfxhostInstance *inst, uint32_t src, uint32_t dst, VkFilter *filter);          // present.c
void gfxhost__events_close_all(GfxhostInstance *inst);

// ---- guest reservations (reserve.c): os_reserved[0] of a GFXHOST_RESERVE_LIBRARY region is this tag | the OS
#define GFXHOST__RESERVE_TAG 0x4e564e564b520000ull   // "GFXHOSTR"
uint64_t gfxhost__reserve_tag(void);

// ---- prep_add (prep.c)
uint64_t gfxhost__hash_v1(const void *p, uint64_t n);          // CONTRACTS §5.2 GFXHOST_HASH_V1
GfxhostShader *gfxhost__shader_find(GfxhostInstance *inst, uint64_t hash);   // under inst->lock
void gfxhost__shaders_free(GfxhostInstance *inst);
// with inst->lock held: the prewarm job (allocated before a call commits: C4), the id freeze (by 1 PREP_LAST, 2 the
// first present; scratch >= shader_count u64) and prewarm's start; the last two take the job and return what to
// push (gfxhost__sched_push) after the unlock, or NULL
GfxhostJob *gfxhost__prewarm_job(GfxhostInstance *inst);
GfxhostJob *gfxhost__id_freeze(GfxhostInstance *inst, uint32_t by, uint64_t serial, uint64_t *scratch, GfxhostJob *pw);
GfxhostJob *gfxhost__prewarm_start(GfxhostInstance *inst, GfxhostJob *pw);
void gfxhost__layers_after_freeze(GfxhostInstance *inst);
// (D39) a translation rule's re-translation queued (without inst->lock): its matching built shader, if any
void gfxhost__retranslate(GfxhostInstance *inst, uint32_t rule_id);
// (D39, frames.c after a recorded present, without the lock) EV_RETRANSLATED and the log line of rules applied
void gfxhost__rules_after_present(GfxhostInstance *inst);
// (H10, gmem.c) guest memory: set up after the regions are copied (E_NO_MEMORY), torn down by free_instance;
// the dirty pages taken (the upload path, M1b; tests); NVN pools registered over guest memory (GPU backing)
GfxhostResult gfxhost__gmem_init(GfxhostInstance *inst);
void gfxhost__gmem_fini(GfxhostInstance *inst);
int64_t gfxhost__gmem_take(GfxhostInstance *inst, uint32_t id, uint64_t *bits, uint64_t nbits);
int gfxhost__gmem_hot(GfxhostInstance *inst, uint32_t id, uint64_t *hot, uint64_t *heated, uint64_t *cooled);
// (gmem_gpu.c, D44, D45) the GPU side of guest regions for the core's upload and readback paths (M1b)
int64_t gfxhost__gmem_for_gpu(GfxhostInstance *inst, uint32_t id, uint64_t *bits, uint64_t nbits);
int gfxhost__gmem_from_gpu(GfxhostInstance *inst, uint64_t guest, uint64_t len);
int gfxhost__gmem_buffer(GfxhostInstance *inst, uint64_t guest, uint64_t len, VkBuffer *buf, uint64_t *buf_off, uint32_t *kind);
int gfxhost__gmem_pool_add(GfxhostInstance *inst, uint64_t guest, uint64_t len);
int gfxhost__whole_heap_on(GfxhostInstance *inst);   // NXGLUE_DEBUG_TEST=whole_heap=1 in the settings (user only, CONTRACTS §1.14)
void gfxhost__gmem_pool_remove(GfxhostInstance *inst, uint64_t guest, uint64_t len);
int gfxhost__gmem_touch(GfxhostInstance *inst, uint64_t guest, uint64_t len);   // the seen list and CACHE_RESET, without inst->lock
int gfxhost__mkdir_p(const char *path);   // mode 0700; 0, or -1 with errno

// ---- the cache store (store.c)
// At create (CONFIG) or after the freeze (FROZEN, game_dir set), without inst->lock: the seen list read for
// prewarm (-1: an allocation failed), then GFXHOST_CACHE_RESET's clear. I/O errors are logged and counted in
// cache.io_errors.
int gfxhost__seen_load(GfxhostInstance *inst);
// the seen list's records (seen.c, X1, D37): the set after a load (with inst->lock; -1 no memory), a built
// shader noted (without the lock), the waiting records appended (0, -2 FAST limit: dropped, -1 failed), freed
int gfxhost__seen_index(GfxhostInstance *inst);
void gfxhost__seen_note(GfxhostInstance *inst, uint32_t stage, uint64_t hash, uint64_t variant, const uint8_t key[16]);
int gfxhost__seen_flush(GfxhostInstance *inst, uint64_t deadline);
// flock(fd, op) with a deadline (0: block): 0 taken, -1 failed (errno), -2 the deadline passed (pcache_store.c)
int gfxhost__flock_until(int fd, int op, uint64_t deadline);
uint32_t gfxhost__seen_variants(GfxhostInstance *inst, uint64_t hash, uint64_t *out, uint32_t max);   // (lock held)
void gfxhost__seen_fini(GfxhostInstance *inst);
void gfxhost__cache_reset_if_set(GfxhostInstance *inst);
// <root>/.lock held shared while writing (CONTRACTS §2.5 "Locks"): the fd, or -1 (logged; the write goes ahead)
int gfxhost__root_lock_shared(GfxhostInstance *inst);
// the same with a deadline (monotonic ns, 0: none): the fd, -1 as above, -2 the deadline passed (not taken)
int gfxhost__root_lock_shared_until(GfxhostInstance *inst, uint64_t deadline_ns);
void gfxhost__root_unlock(int fd);
// the atomic write of a cache file (spirv_store.c; the caller holds the locks): 0 or an errno
int gfxhost__cache_write(GfxhostInstance *inst, const char *path, const void *hdr, size_t hl, const void *data, uint64_t len);
// the pipeline cache per (driver, game id) (pcache_store.c, D32): opened at create, merge-saved under its lock
// (OK, E_TIMEOUT dropped at deadline, E_IO; last_error set for call), closed before the device
void gfxhost__pcache_open(GfxhostInstance *inst);
void gfxhost__pcache_close(GfxhostInstance *inst);
GfxhostResult gfxhost__pcache_save(GfxhostInstance *inst, uint64_t deadline_ns, const char *call);
int gfxhost__pcache_lock_path(const GfxhostInstance *inst, char *out, size_t n);
// the size cap (prune.c, D33): GFXHOST_CACHE_MAX_MB in bytes; bytes written; a use (mtime bumped at most daily); the
// prune scan (the total kept, UINT64_MAX: none); this run's writes into the size index, a prune when over the cap
// the I/O thread (io.c, D34): work bits; queue (inline without a thread); destroy's stop; its gfxhost_threads record
#define GFXHOST__IO_HOUSEKEEP 1u            // the prune scan (stale temps, the index, the cap), once a run
#define GFXHOST__IO_PCACHE 2u               // the pipeline cache merge-saved
#define GFXHOST__IO_SEEN 4u                 // the seen list's waiting records appended (X1, D37)
#define GFXHOST__EV_THREAD_KIND 3u          // the bit index of GFXHOST_EV_THREAD
void gfxhost__io_init(GfxhostInstance *inst);
void gfxhost__io_fini(GfxhostInstance *inst);
void gfxhost__io_kick(GfxhostInstance *inst, uint32_t bits);
void gfxhost__io_stop(GfxhostInstance *inst);
int gfxhost__io_info(GfxhostInstance *inst, GfxhostThreadInfo *out);
void gfxhost__io_housekeep(GfxhostInstance *inst);    // the run's housekeeping, the first time only
void gfxhost__io_frame(GfxhostInstance *inst);        // at an executed frame: housekeeping, the periodic save
uint32_t gfxhost__thread_place(GfxhostThr *t, uint64_t *tid_out);   // (threads.c) in a new thread
uint64_t gfxhost__cache_cap_bytes(GfxhostInstance *inst);
void gfxhost__cache_added(GfxhostInstance *inst, uint64_t bytes);
void gfxhost__cache_touch(const char *path);
uint64_t gfxhost__cache_prune(GfxhostInstance *inst, uint64_t deadline_ns);
int gfxhost__cache_account(GfxhostInstance *inst, uint64_t deadline_ns);
// a pipeline file's payload verified (malloc'd: free): 0, 1 absent, -1 damaged or no memory, -2 deadline passed
int gfxhost__pcache_read(GfxhostInstance *inst, const char *path, void **out, size_t *len, uint64_t deadline_ns);

// ---- the guest clock (clock.c): guest = host * num / den + offset, monotonic; the core reads it here
void gfxhost__guest_clock_init(GfxhostInstance *inst);
uint64_t gfxhost__guest_now_ns(GfxhostInstance *inst);
uint64_t gfxhost__guest_now_ticks(GfxhostInstance *inst);   // 614.4 MHz GPU timer ticks of the guest clock

// ---- threads (threads.c)
// create: the table (E_NO_MEMORY): the worker pools unless SYNC_WORKERS, the RENDER thread unless MANUAL_RENDER
GfxhostResult gfxhost__threads_plan(GfxhostInstance *inst);
GfxhostResult gfxhost__threads_start(GfxhostInstance *inst);   // create's last step; E_NO_MEMORY (all joined)
void gfxhost__threads_join(GfxhostInstance *inst);             // stops the scheduler, joins every library thread
// (the C0 bridge, D19) hands fn to the RENDER thread, which runs fn(NULL) once; 0 and *th = that thread, or -1 (no
// RENDER thread, or it has a loop already, or it is leaving)
int gfxhost__render_host(GfxhostInstance *inst, void *(*fn)(void *), pthread_t *th);
uint32_t gfxhost__threads_list(GfxhostInstance *inst, GfxhostThreadInfo *out, uint32_t max);

static inline int gfxhost__is_live(GfxhostInstance *inst) { return inst != NULL && inst == gfxhost__live; }

// ---- device loss (lost.c, CONTRACTS C3): a state, entered once and never left
static inline int gfxhost__is_lost(GfxhostInstance *inst) {
    return atomic_load_explicit(&inst->dev_state, memory_order_acquire) == GFXHOST_DEVICE_LOST;
}
// enters LOST (once: later calls do nothing): logs why at ERROR and posts GFXHOST_EV_DEVICE_LOST. Without inst->lock.
void gfxhost__device_lost(GfxhostInstance *inst, const char *why);
// the library's one queue submit: GFXHOST_FAULT_DEVICE_LOST fires here, and VK_ERROR_DEVICE_LOST from the driver
// enters LOST. A lost device submits nothing and returns VK_ERROR_DEVICE_LOST. Without inst->lock.
VkResult gfxhost__queue_submit(GfxhostInstance *inst, uint32_t n, const VkSubmitInfo *submits, VkFence fence);
VkResult gfxhost__queue_present(GfxhostInstance *inst, const VkPresentInfoKHR *pi);   // (the same queue lock; loss)
// the same for the core's vkQueueSubmit2 (C4, D28: the C0 bridge routes every core submission here)
VkResult gfxhost__queue_submit2(GfxhostInstance *inst, const VkSubmitInfo2 *si, VkFence fence);
// tickets (tickets.c, C5, D29): the executing frame's presented image for the waiting readbacks (its thread, before
// the present target); reset and destroy cancel the WAITING tickets; destroy frees them (fast: GPU objects left)
void gfxhost__readback_frame(GfxhostInstance *inst, VkImage src, uint32_t format, uint32_t w, uint32_t h);
void gfxhost__tickets_cancel(GfxhostInstance *inst);
void gfxhost__tickets_fini(GfxhostInstance *inst, int fast);
// the shared cache's SPIR-V entries (spirv_store.c, H7, D30): put 0 written or there, -1 failed (logged); get 0
// found and verified (*out: gfxhost__free), 1 absent, -1 damaged (removed) or no memory; path -1: too long
int gfxhost__spirv_path(GfxhostInstance *inst, const uint8_t key[16], char *path, char *dir);
int gfxhost__spirv_put(GfxhostInstance *inst, const uint8_t key[16], const void *data, uint64_t len);
int gfxhost__spirv_get(GfxhostInstance *inst, const uint8_t key[16], void **out, uint64_t *len);
// a kill point (testing builds, GFXHOST_FAULT_KILL with arg = which): _exit(GFXHOST_KILL_EXIT_CODE) when it fires
void gfxhost__kill_point(GfxhostInstance *inst, uint32_t which);
// guest waits (C4, D28): a guest wait of guest_ctx took ns (the core's, through the bridge); cancel_waits' generation
void gfxhost__guest_blocked_add(GfxhostInstance *inst, void *guest_ctx, uint64_t ns);
static inline uint64_t gfxhost__cancel_gen(GfxhostInstance *inst) { return atomic_load(&inst->cancel_gen); }
// C3, placed after a call's lane (C2), live and C1 checks (§0 precedence): every call not marked "survives loss"
#define GFXHOST__ALIVE(call) \
    do { if (gfxhost__is_lost(inst)) return gfxhost__fail(GFXHOST_E_DEVICE_LOST, call, "the device is lost (terminal: destroy the instance)"); } while (0)
#define GFXHOST__ALIVE_OR(call, fail) \
    do { if (gfxhost__is_lost(inst)) return (void)gfxhost__fail(GFXHOST_E_DEVICE_LOST, call, "the device is lost (terminal: destroy the instance)"), fail; } while (0)
