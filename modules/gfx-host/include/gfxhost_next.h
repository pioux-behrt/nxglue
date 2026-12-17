// gfx-host: the Switch's NVN graphics API on Vulkan, for static recompilations that replace NVN at the API level.
// SPDX-License-Identifier: MIT
//
// DRAFT of the target API (2026-11-06). Nothing here is implemented: src/ still builds
// against include/gfxhost.h (stage A). This file exists so the ABI rules can be
// checked against compilable code now: `make abi-check` builds tests/abi/ as C11 and C++17 with -Werror and pins
// the layout of the structs below with static asserts.
//
// Rules this header follows (ABI rules 1-10):
//  - C only; fixed-width types; no bool, bitfields, enum-typed fields or size_t in structs; constants are
//    uint32_t macros; unknown flag bits and the unknown tail of a larger struct are ignored, while an unknown
//    value in a selector argument (a policy, mode, stage, kind) is refused with the code its call lists
//    (CONTRACTS §0);
//  - every struct starts with uint32_t size (the caller fills it with sizeof); fields are only appended;
//  - no embedded structs that may grow (pointers to size-prefixed structs instead);
//  - every call takes the instance first; every callback takes its context first;
//  - whoever allocates frees; everything passed in is copied at the call unless the comment says otherwise;
//  - every string, in and out, is UTF-8 and NUL-terminated (paths, setting keys and values, names, log and error
//    text); the library converts at the OS boundary where the OS wants another encoding (UTF-16 on Windows, with
//    long-path prefixes). Paths the library returns use the OS's native separator; paths it takes accept '/' on
//    every OS (and '\\' too on Windows);
//  - OS-neutral: no POSIX or Windows type, constant or value crosses (protections are GFXHOST_PROT_*, fault kinds
//    GFXHOST_GUEST_FAULT_*, thread placement GFXHOST_CPU_* / GFXHOST_PRIO_CLASS_*); where a field is an OS's own value
//    (an exact CPU mask or priority, os_tid) its comment says so per OS;
// - backend-neutral (Option C): no Vulkan type, handle or header here. Everything Vulkan-specific
//    (the instance handshake, the surface, raw handles for the port's own renderer) is in include/gfxhost_vulkan.h,
//    reached from the config through GfxhostConfig.vk and from present_record through gfxhost_vk_present_target.
//    `make abi-check` compiles this header with Vulkan's include guard checked (tests/abi/no_vulkan.c).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "gfxhost_ilp32.h"  // (ILP32 guests: GfxhostHostInitEx)
#include "nxglue_abi.h"     // NXGLUE_ABI, the one library version (GfxhostConfig.host_abi)

#ifdef __cplusplus
extern "C" {
#endif

// Static linking is the default everywhere (the normal case: ports link libgfxhost.a), so on
// Windows nothing needs defining for it. A DLL is opt-in: GFXHOST_SHARED for a port using gfxhost.dll (dllimport), and
// GFXHOST_SHARED with GFXHOST_BUILD while compiling the DLL itself (dllexport). GFXHOST_STATIC is accepted and changes
// nothing.
#if defined(_WIN32) && defined(GFXHOST_SHARED) && defined(GFXHOST_BUILD)
#  define GFXHOST_API __declspec(dllexport)
#elif defined(_WIN32) && defined(GFXHOST_SHARED)
#  define GFXHOST_API __declspec(dllimport)
#elif defined(_WIN32)
#  define GFXHOST_API
#else
#  define GFXHOST_API __attribute__((visibility("default")))
#endif

// Arrays of size-prefixed structs (rules, settings, placements, markers, snippets, ...) have a stride of sizeof()
// of this header's struct; their .size must equal it. Both sides build from the same source (source compatibility,
// "Binary interface"), and GFXHOST_PLUGIN_ABI / the library version NXGLUE_ABI must match.

// Reader-side check before touching a field of a struct that may be older than this header (ABI rule 3).
#define GFXHOST_HAS(s, T, field) ((s)->size >= offsetof(T, field) + sizeof((s)->field))

// ---- versions. Each changes only when its own format or contract changes.
// The library version: NXGLUE_ABI (nxglue_abi.h, lib-rename S2L F2), passed in GfxhostConfig.host_abi and checked at
// gfxhost_create. The former GFXHOST_HOST_ABI and its OLDEST floor are deleted (no bridge).
// Kept apart: the plug-in ABI, the plug-in GLSL ABI and the on-disk formats.
#define GFXHOST_PLUGIN_ABI       3u   // GfxhostPlugin, the lane contexts, services, hook In / Out structs
                                    // (2, CONTRACTS r12: GfxhostShaderRule.note, GfxhostTargetRule.rule_flags)
                                    // (3, M1b /Q27/Q29: GFXHOST_HASH_CODE512, GFXHOST_PLUGIN_DRAW_FILTERED,
                                    // GfxhostShaderEdit.epilogue / draw_hook, GfxhostDraw.target_scale)
// GFXHOST_GLSL_ABI 1: plugin GLSL (snippets, replacement stages) is written against one fixed language; the library
// lowers it per device. Allowed: the core language of #version 450 (the text has no #version or #extension
// lines); GL_EXT_shader_explicit_arithmetic_types_float16 types (lowered to fp32 where the device has no fp16);
// GL_EXT_control_flow_attributes; the builtins gfxhost_out(vec4, int), GFXHOST_CB(slot, byte_offset) (uint: a word
// of a bound constant buffer), the plugin constant block gfxhost_pcb[4] (uvec4) and GFXHOST_VARIANT_<n> defines.
// Anything else (other extensions, subgroup ops, images, doubles, int64, a #version / #extension line) is
// rejected (GFXHOST_E_GLSL_ABI): at gfxhost_create for declared snippets and config rules, at gfxhost_add_shader_rules
// for rules added later. A whole-stage replacement (GfxhostShaderRule.replace) also uses the v1 stage interface
// inputs and outputs by location as the original stage numbers them (generic attribute / varying
// k = location k, FS colour target k = location k), constant buffers only through GFXHOST_CB(), textures only
// through GFXHOST_TEX(slot) / GFXHOST_SAMPLER(slot) on the original's texture slots, no descriptor set, binding or
// push-constant declarations of its own (the library's push block is reserved; gfxhost_pcb is the plugin's). It
// must write every output location the original writes and read only locations the original reads; a mismatch
// found when the original is first seen disables the rule for that shader (gfxhost_rule_state: REPLACE_MISMATCH).
#define GFXHOST_GLSL_ABI         1u
#define GFXHOST_CACHE_FORMAT     1u   // on-disk cache layout: <cache root>/v<N>/
#define GFXHOST_HASH_V1          1u   // shader hash: FNV-1a 64 over the stage's code, const_offset + const_size bytes
// (PLUGIN_ABI 3) the draw-time hash: FNV-1a 64 over the 512 bytes after the stage's 0x30-byte NVN
// header (what the core already hashes per draw). For rules whose quirks are draw-time only (SKIP, HOOK for on_draw):
// they are matched against the bound fragment shader at each draw, never at translation. GFXHOST_ABI_HASH stays V1.
#define GFXHOST_HASH_CODE512     2u
// texture stable key: XXH3-64 over a 40-byte layout header (format, size, level, layer or slice,
// block-linear GOB height / depth) and the subresource's guest bytes as stored (swizzled); computed only when a
// plugin wants textures or a pack is open; 0 is mapped to 1, and 0 means "unkeyed"
#define GFXHOST_TEXKEY_V1        1u
#define GFXHOST_VARIANTS_FMT_V1  1u   // the G / C variant record text (shader_prep.c)
#define GFXHOST_RULES_FMT_V1     1u   // the rules text form (parsed by gfxhost_util, not by the core)
#define GFXHOST_PACK_FORMAT_V1   1u   // prepared packs
#define GFXHOST_DRIVER_ENV_V1    1u   // the library's list of compile-affecting driver environment variables



typedef struct GfxhostInstance GfxhostInstance;

// The library release this header belongs to (a release is tagged vMAJOR.MINOR.PATCH; make release-check). The
// stage-A header gfxhost.h keeps its own frozen GFXHOST_VERSION_* (0.0.0): these are the library's.
#define GFXHOST_LIB_VERSION_MAJOR 0
#define GFXHOST_LIB_VERSION_MINOR 2
#define GFXHOST_LIB_VERSION_PATCH 3
#define GFXHOST_LIB_VERSION ((GFXHOST_LIB_VERSION_MAJOR << 16) | (GFXHOST_LIB_VERSION_MINOR << 8) | GFXHOST_LIB_VERSION_PATCH)

GFXHOST_API uint32_t gfxhost_version(void);              // (major << 16) | (minor << 8) | patch of the built library
// The build: "0.2.3" at the release tag, "0.2.3-dev.N+gHASH" N commits after it, ".dirty" with uncommitted changes,
// "0.2.3+gHASH" from a source archive, "0.2.3+unknown" without either (tools/build_id.sh). Static storage, never NULL.
GFXHOST_API const char *gfxhost_version_string(void);
// The quit sequence's backend step (r47, HOST_ABI 18, CONTRACTS 1.24): render thread stopped, recorder idle, GPU idle,
// pipeline cache saved - before exit(). Any thread, idempotent, inst may be NULL.
GFXHOST_API void gfxhost_quit(struct GfxhostInstance *inst);

#ifndef GFXHOST_DEVICE_MEMORY_DEFINED   // (the same struct is in gfxhost_entry.h; either may come first)
#define GFXHOST_DEVICE_MEMORY_DEFINED
typedef struct GfxhostDeviceMemory {
    uint32_t size;                       // sizeof(GfxhostDeviceMemory) (the caller fills it; fields past it are not written)
    uint32_t discrete;                   // 1: a discrete GPU (VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU), else 0
    uint32_t integrated;                 // 1: an integrated GPU (the heap below is then shared system RAM), else 0
    uint32_t reserved0;
    uint64_t device_local_bytes;         // the largest device-local memory heap (Vulkan: VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
} GfxhostDeviceMemory;
#endif
// The device-memory facts, for a port that sizes quality choices (render size) from them (HOST_ABI 23, CONTRACTS r55,
// 1.28). Any thread. Returns 1 and fills `out` once the device exists (gfxhost_device_created / the host event has
// fired or is about to); returns 0 and leaves `out` zeroed before that, and in a library whose backend has no such fact.
// Needs out->size >= offsetof(GfxhostDeviceMemory, device_local_bytes) + 8. inst may be NULL (the backend is
// process-wide in the stage-A core). On integrated GPUs the heap is system RAM: use `discrete` as a required condition
// of any VRAM threshold.
GFXHOST_API uint32_t gfxhost_device_memory(struct GfxhostInstance *inst, GfxhostDeviceMemory *out);

// ---- results and errors
typedef uint32_t GfxhostResult;
#define GFXHOST_OK                0u
#define GFXHOST_PENDING           1u      // not an error: the work finishes later (a ticket)
#define GFXHOST_FROZEN            2u      // success, from gfxhost_prep_add: code accepted for translation, but the
                                        // fallback game id is frozen and did not change
// Ranges: 0x00-0x0F GfxhostResult success codes; 0x10-0xFF reserved (never an GfxhostResult; on_texture's own
// GFXHOST_TEX_* return values live at 0x10-0x1F); 0x100 and up errors. Test with these, never with == GFXHOST_OK:
#define GFXHOST_SUCCEEDED(r)  ((GfxhostResult)(r) < 0x100u)
#define GFXHOST_FAILED(r)     ((GfxhostResult)(r) >= 0x100u)
#define GFXHOST_E_INVALID         0x100u  // bad argument, NULL where not allowed, struct size too small
#define GFXHOST_E_ABI             0x101u  // host_abi / plugin abi mismatch
#define GFXHOST_E_UNSUPPORTED     0x102u
#define GFXHOST_E_NO_MEMORY       0x103u
#define GFXHOST_E_DEVICE          0x104u  // no usable device (Vulkan: no 1.3 device with graphics + compute)
#define GFXHOST_E_DEVICE_LOST     0x105u
#define GFXHOST_E_CONFLICT        0x106u  // two plugins claim one exclusive edit
#define GFXHOST_E_STALE           0x107u  // ticket from an earlier generation, cancelled, or already supplied
#define GFXHOST_E_NOT_FOUND       0x108u
#define GFXHOST_E_HASH_VERSION    0x109u  // a hash version this library does not know
#define GFXHOST_E_MODULE_VERSION  0x10Au  // a plugin requires a newer effect-module API than the one linked
#define GFXHOST_E_BUSY            0x10Bu  // a second instance (one at a time for now)
#define GFXHOST_E_TIMEOUT         0x10Cu  // FAST destroy hit its time limit; what was dropped is logged
#define GFXHOST_E_WRONG_LANE      0x10Du  // a public call from a thread state that may not make it: inside a lane
                                        // callback, or a non-allowed call inside present_record (fatal under
                                        // GFXHOST_VALIDATE)
#define GFXHOST_E_HASH_ZERO       0x10Eu  // a rule for hash 0 (no code: never a valid hash)
#define GFXHOST_E_GLSL_ABI        0x10Fu  // plugin GLSL uses something outside GFXHOST_GLSL_ABI
#define GFXHOST_E_BUDGET          0x110u  // an inline service asked for more than its bound (vs_sim cost, cb_scan
                                        // bytes); nothing was done
#define GFXHOST_E_NO_PRESENT      0x111u  // the device can't present to this surface (hybrid laptops): destroy and
                                        // create again with the surface in the config (GfxhostVkConfig.surface)
#define GFXHOST_E_NOT_RECORDING   0x112u  // GFXHOST_CMDBUF_CURRENT from a thread that is not recording
#define GFXHOST_E_LIMIT           0x113u  // a documented count or size limit (GFXHOST_MAX_*, CONTRACTS §6) exceeded
#define GFXHOST_E_IO              0x114u  // a cache or pack file could not be read or written (the call still did
                                        // what it could; what was lost is logged)

// ---- limits (CONTRACTS §6). Exceeding one returns GFXHOST_E_LIMIT unless the comment says otherwise. Values are
// part of the contract: raising one is allowed in a minor release, lowering one is an ABI break.
#define GFXHOST_MAX_PLUGINS            16u      // plugins + effect modules in one config
#define GFXHOST_MAX_RULES          262144u      // shader rules per instance (config + added)
#define GFXHOST_MAX_TARGET_RULES     1024u      // per plugin
#define GFXHOST_MAX_DISPLAY_TICKS    8u         // GfxhostPacing.display_ticks (r12)
#define GFXHOST_MAX_POOL_REGION_BYTES (2ull << 30)  // one GPU region (a game memory pool) with NXGLUE_DEBUG_TEST=whole_heap off (r15)
#define GFXHOST_MAX_TEXTURE_RULES   65536u      // per plugin
#define GFXHOST_MAX_SNIPPETS          256u      // per plugin
#define GFXHOST_MAX_SNIPPET_BYTES   65536u      // one snippet or one replacement stage
#define GFXHOST_MAX_RULE_NOTE_BYTES   512u      // GfxhostShaderRule.note, without its NUL (r12)
#define GFXHOST_MAX_GLSL_BYTES  (64u << 20)    // all snippets and replacements of an instance together; more:
                                              // E_LIMIT at create / add_shader_rules (all or nothing)
#define GFXHOST_MAX_INSERTS            64u      // GfxhostShaderEdit.insert_count
#define GFXHOST_MAX_PASSES             16u      // per plugin
#define GFXHOST_MAX_SPLITS             16u      // GfxhostDrawEdit.split_count
#define GFXHOST_MAX_TEX_SUBST          32u      // GfxhostDrawEdit.tex_subst_count
#define GFXHOST_MAX_CB_COPY         65536u      // GfxhostDrawEdit.cb_copy_len (one Maxwell constant buffer)
#define GFXHOST_MAX_MARKERS_PER_DRAW   64u      // a plugin's markers between two of its draws; more: E_LIMIT at
                                              // gfxhost_cmd_marker, the marker is not recorded
#define GFXHOST_MIN_SCRATCH         65536u      // GfxhostInlineCtx.scratch_len is at least this
#define GFXHOST_MAX_REGIONS            16u
#define GFXHOST_MAX_SETTINGS         1024u
#define GFXHOST_MAX_SETTING_KEY        64u      // bytes, without the NUL
#define GFXHOST_MAX_SETTING_VALUE    4096u
#define GFXHOST_MAX_THREAD_PLACEMENTS  GFXHOST_THREAD_ROLE_COUNT   // one per role; more: GFXHOST_E_LIMIT
#define GFXHOST_MAX_EVENT_QUEUES        8u
#define GFXHOST_MAX_EVENT_DEPTH      4096u      // gfxhost_events_open depth: 1..this
#define GFXHOST_MAX_TICKETS          4096u      // outstanding (WAITING or DONE, not yet taken) per instance
#define GFXHOST_MAX_READBACKS           4u      // in flight
#define GFXHOST_MAX_PACKS              16u      // open at once
#define GFXHOST_MAX_BLOB_BYTES   (4u << 20)     // one GfxhostShaderBlob: const_offset + const_size
#define GFXHOST_MAX_PREP_BATCH      65536u      // blobs per gfxhost_prep_add call
#define GFXHOST_MAX_VARIANT_TEXT (64u << 20)    // gfxhost_add_variants / GfxhostPlugin.variants bytes
#define GFXHOST_STATS_HISTORY          64u      // frames gfxhost_stats keeps; older: GFXHOST_E_NOT_FOUND
#define GFXHOST_CACHE_CAP_DEFAULT_MB 2048u      // GFXHOST_CACHE_MAX_MB default (the size cap per cache root)
#define GFXHOST_CACHE_ID_NAME_MAX      72u      // GfxhostCacheState.id_name: "id-" + 64 hex + NUL, rounded up
#define GFXHOST_CACHE_PATH_MAX       1024u      // GfxhostCacheState paths, NUL included
#define GFXHOST_MAX_CACHE_ROOT_BYTES  512u      // strlen(cache_root); more: GFXHOST_E_LIMIT at create
#define GFXHOST_MAX_INSTANCES           1u      // more: GFXHOST_E_BUSY
#define GFXHOST_MAX_GAME_ID            32u      // GfxhostConfig.game_id_len; more: GFXHOST_E_INVALID
#define GFXHOST_MAX_LOG_LINES         256u      // inline log lines queued per frame; more are dropped and counted
#define GFXHOST_TICKET_RETIRE_PRESENTS 64u      // a final texture ticket stays readable this many recorded presents
#define GFXHOST_VISIBLE_FRAMES          3u      // "sampled in the last frames" for GFXHOST_JOB_VISIBLE
#define GFXHOST_AGE_UP_NS      1000000000ull    // a BACKGROUND job waiting this long moves up to VISIBLE
#define GFXHOST_AGE_VISIBLE_NS  250000000ull    // a VISIBLE job waiting this long moves up to CRITICAL
// Inline budgets (provisional: measured in M1b, then fixed here). An overrun is counted (gfxhost_hook_stats) and
// logged, never an error: the callback's result still applies.
#define GFXHOST_BUDGET_ON_DRAW_NS         20000u
#define GFXHOST_BUDGET_ON_TEXTURE_NS      50000u
#define GFXHOST_BUDGET_ON_TARGET_NS       50000u
#define GFXHOST_BUDGET_PASS_ENABLED_NS     5000u
#define GFXHOST_BUDGET_PASS_RECORD_NS    200000u

// The last error on the calling thread, as text, for the call that just failed. inst may be NULL after a failed
// gfxhost_create. Returns the full length (may exceed n; the text is truncated and NUL-terminated).
GFXHOST_API uint32_t gfxhost_last_error(GfxhostInstance *inst, char *buf, uint32_t n);
GFXHOST_API const char *gfxhost_result_name(GfxhostResult r);      // static string, never NULL

// ---- backends. Vulkan is the only one; the tag exists so that backend-specific data is reached
// through a typed accessor in that backend's header, never through a raw handle in a core struct (Option C).
#define GFXHOST_BACKEND_VULKAN  1u         // include/gfxhost_vulkan.h

// ---- what crosses as callbacks (Result: four, plus the optional platform table)
// The final image of a frame, for port drawing (menus) in present_record. Backend-neutral: the command buffer,
// image, view and format are behind `native`, read with the backend's accessor (gfxhost_vk_present_target for
// GFXHOST_BACKEND_VULKAN). Valid only during the present_record call.
struct GfxhostPresentNative;               // opaque, owned by the library
typedef struct GfxhostPresentTarget {
    uint32_t size;
    uint32_t backend;                    // GFXHOST_BACKEND_*: which accessor reads native
    uint32_t width, height;
    uint32_t frame_slot, frame_slots;    // for the port's own per-frame buffers
    uint32_t format_generation;          // bumps when the format or the swapchain changes (replaces
                                         // on_present_format); the format itself is in the backend's view
    uint32_t reserved0;
    const struct GfxhostPresentNative *native;
} GfxhostPresentTarget;

typedef struct GfxhostPlatform {           // optional override of the library's platform layer
    uint32_t size;
    uint32_t reserved0;
    void *ctx;
    uint64_t (*now_ns)(void *ctx);                       // monotonic
    void (*sleep_until_ns)(void *ctx, uint64_t t);       // precise absolute wait
} GfxhostPlatform;

#define GFXHOST_LOG_ERROR 0u
#define GFXHOST_LOG_WARN  1u
#define GFXHOST_LOG_INFO  2u
#define GFXHOST_LOG_DEBUG 3u

typedef struct GfxhostHost {
    uint32_t size;
    uint32_t reserved0;
    void *host_ctx;                      // first argument of every callback
    // run guest code at addr on the calling guest thread (NVN callbacks), as a nested AAPCS64 call from inside the
    // NVN call: the port loads args[0..n) into x0..x(n-1) of guest_ctx's registers and returns x0; nothing else about
    // the register file is promised either way (callee-saved registers may be stale there). The library saves and
    // restores its own GfxhostArgs view (x0-x8, v0-v7) around it (CONTRACTS §1.9, r20). Called on a guest thread only.
    uint64_t (*call_guest)(void *host_ctx, void *guest_ctx, uint64_t addr, const uint64_t *args, uint32_t n);
    void (*log)(void *host_ctx, uint32_t level, const char *msg);   // any thread; must not block for long
    // Report and end the process; must not return. If it fires while gfxhost_destroy runs on another thread, the
    // library calls it anyway: the port must not wait on its own destroy call from inside fatal.
    void (*fatal)(void *host_ctx, const char *msg);
    // each frame on the render thread, after the game image is composed, before the present barrier; may be NULL.
    // The present lane: from inside it the port may call only the read-only queries (gfxhost_stats*, hook / queue /
    // cache / rule / ticket / device state, gfxhost_threads, gfxhost_plugin_rule_id, gfxhost_last_setter_seq; from
    // gfxhost_vulkan.h gfxhost_vk_instance, gfxhost_vk_handles, gfxhost_vk_present_target), gfxhost_readback_request /
    // _take, gfxhost_events_poll and the plain
    // setters (present_set, pacing_set, set_render_scale, set_guest_clock, rule_enable): lane R in CONTRACTS §1.
    // Any other call returns GFXHOST_E_WRONG_LANE. It must not block for long: it is on
    // the render thread's critical path. A plain setter from here applies at the next recorded present.
    void (*present_record)(void *host_ctx, const GfxhostPresentTarget *t);
    const GfxhostPlatform *platform;       // optional, copied; NULL = the library's own for this OS
} GfxhostHost;

// ---- guest memory: the port reserves, the library backs
#define GFXHOST_MEM_HEAP    1u
#define GFXHOST_MEM_CODE    2u
#define GFXHOST_MEM_DATA    3u
#define GFXHOST_MEM_MAPPED  4u
#define GFXHOST_MEM_OTHER   5u
#define GFXHOST_MEM_GROWS        (1u << 0)
#define GFXHOST_MEM_GPU          (1u << 1)   // pools may live here: GPU-shareable backing
#define GFXHOST_MEM_CPU_HOT      (1u << 2)   // the guest's CPU works in it: must be CPU-cached
#define GFXHOST_MEM_PORT_BACKED  (1u << 3)   // opt-out: the port commits as before; the library imports or shadows

// How host_base was reserved. Some OSes fix at reservation time what the library can do with the range later
// (Windows: MEM_WRITE_WATCH for write tracking, MEM_RESERVE_PLACEHOLDER for mapping a shared section into it), so a
// port that wants library-owned memory everywhere reserves through gfxhost_guest_reserve.
#define GFXHOST_RESERVE_PORT     0u        // the port reserved it its own way: inaccessible address space and nothing
                                         // more; the library backs what that OS allows on such a range
#define GFXHOST_RESERVE_LIBRARY  1u        // made by gfxhost_guest_reserve, with the options this OS needs

typedef struct GfxhostGuestRegion {
    uint32_t size, id, kind, flags;
    uint64_t guest_base, reserved_len;
    void *host_base;                     // the reservation: inaccessible address space, aligned to the host page and
                                         // 2 MB (POSIX mmap PROT_NONE, Windows MEM_RESERVE, Apple mach_vm_allocate +
                                         // protect; or gfxhost_guest_reserve)
    uint32_t page;                       // the guest's protection page (4096); the host page may be larger
    uint32_t reserve_kind;               // GFXHOST_RESERVE_*; any other value: GFXHOST_E_INVALID at create
    // OS-specific data of a LIBRARY reservation (e.g. a section handle or a memory-entry port), written by
    // gfxhost_guest_reserve; the port copies it unchanged. With GFXHOST_RESERVE_PORT it must be 0 (GFXHOST_E_INVALID).
    uint64_t os_reserved[2];
} GfxhostGuestRegion;

// Reserves address space for a region the way this OS needs for library-owned memory. Callable without an
// instance, before create; thread-safe. In: r->size, r->reserved_len (a nonzero multiple of 2 MB), r->host_base
// (NULL: anywhere, 2 MB-aligned; else exactly there, 2 MB-aligned, and an existing mapping is never replaced). On
// GFXHOST_OK it sets host_base, reserve_kind = GFXHOST_RESERVE_LIBRARY and os_reserved, and nothing else. flags: none
// yet (ignored). GFXHOST_E_INVALID: r NULL, r->size too small, a bad length or alignment. GFXHOST_E_NO_MEMORY: no
// address space there (last_error names the range). GFXHOST_E_UNSUPPORTED: this OS isn't implemented in this
// release (Windows today). Sets and clears the last error like every call that can fail.
GFXHOST_API GfxhostResult gfxhost_guest_reserve(GfxhostGuestRegion *r, uint32_t flags);
// Gives a LIBRARY reservation back, after gfxhost_destroy returned (or after a failed create); r is then
// GFXHOST_RESERVE_PORT with host_base NULL. GFXHOST_E_INVALID: r NULL, or not a reservation gfxhost_guest_reserve made.
GFXHOST_API GfxhostResult gfxhost_guest_release(GfxhostGuestRegion *r);

// Guest page protections for gfxhost_guest_commit / gfxhost_guest_protect: the library's own values, mapped per OS
// (mprotect on POSIX, VirtualProtect on Windows, mach_vm_protect on Apple). The valid values are NONE, READ and
// READ | WRITE; WRITE without READ and any other bit are GFXHOST_E_INVALID (no OS offers write-only pages). There is
// no EXEC: a recompiled game never executes guest memory, and Apple's W^X rules would make it a trap. Ports never
// pass POSIX PROT_* or Windows PAGE_* values (they happen to equal PROT_READ / PROT_WRITE on Linux; don't rely on it).
#define GFXHOST_PROT_NONE   0u
#define GFXHOST_PROT_READ   (1u << 0)
#define GFXHOST_PROT_WRITE  (1u << 1)
// Commit means the guest may access the pages with prot and they read 0, not that they are physically backed:
// when and how memory gets behind them is the library's choice (on Windows it backs lazily from gfxhost_handle_fault
// rather than charge the commit limit for the whole heap; CONTRACTS §1.3).
GFXHOST_API GfxhostResult gfxhost_guest_commit(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len, uint32_t prot);
GFXHOST_API GfxhostResult gfxhost_guest_decommit(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len);
GFXHOST_API GfxhostResult gfxhost_guest_protect(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len, uint32_t prot);
GFXHOST_API GfxhostResult gfxhost_guest_alias(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len, uint64_t alias_guest_addr);
GFXHOST_API GfxhostResult gfxhost_guest_zero(GfxhostInstance *inst, uint32_t id);   // in-place reboot, guest threads stopped
// Guest memory faults (lane H, CONTRACTS §1.3). The port owns the OS's fault mechanism and calls gfxhost_handle_fault
// first from it, for every access fault, and handles or chains the fault itself only when it returns 0:
//  - POSIX (Linux, Android, macOS signals): the SIGSEGV and the SIGBUS handler (sigaction, SA_SIGINFO). On Android
//    the handler is reached through ART's sigchain, so the port registers it the way sigchain wants;
//  - Windows: a vectored exception handler (AddVectoredExceptionHandler(1, ...)), for EXCEPTION_ACCESS_VIOLATION and
//    EXCEPTION_IN_PAGE_ERROR; 1 = EXCEPTION_CONTINUE_EXECUTION, 0 = EXCEPTION_CONTINUE_SEARCH;
//  - macOS Mach exceptions (EXC_BAD_ACCESS on an exception port): the handler thread calls it while the faulting
//    thread is suspended, and resumes that thread on 1.
// kind says what the OS reported; the library decides from addr and its own state, so the kind is a hint and a port
// that can't tell passes GFXHOST_GUEST_FAULT_ACCESS. is_write: 1 for a write, 0 for a read, 1 when the port can't
// tell (a read then only marks a page dirty that wasn't). An unknown kind returns 0.
// The call is safe in all three places: it takes no lock, allocates nothing, never blocks, uses no thread-local
// state (so it may run on a thread other than the faulting one), and never touches the last error. On POSIX that
// makes it async-signal-safe.
#define GFXHOST_GUEST_FAULT_ACCESS      1u  // no permission for the access: SIGSEGV; SIGBUS for a protection fault
                                          // on macOS; EXCEPTION_ACCESS_VIOLATION; EXC_BAD_ACCESS
#define GFXHOST_GUEST_FAULT_NO_BACKING  2u  // the page's backing is gone or failed: Linux SIGBUS (BUS_ADRERR on a
                                          // memfd / udmabuf / placed map); EXCEPTION_IN_PAGE_ERROR
GFXHOST_API uint32_t gfxhost_handle_fault(GfxhostInstance *inst, void *addr, uint32_t is_write, uint32_t kind);
GFXHOST_API void gfxhost_os_write_begin(GfxhostInstance *inst, void *p, uint64_t n);
GFXHOST_API void gfxhost_os_write_end(GfxhostInstance *inst);

// ---- settings snapshot. The library reads no setting from the environment: the port may copy environ in
// here. One documented exception: the driver-env cache key reads the GFXHOST_DRIVER_ENV_V1 variables from the real
// process environment (read only, used only for keying, never for behaviour), once, inside gfxhost_create (getenv
// races with setenv on other threads, so the port must not change the environment during create).
// Who chose a snapshot value (r12). A port's tested default is a port-origin value; create refuses
// one for a key the library knows as a knob (GFXHOST_E_INVALID: knobs are device policy), so a port's
// defaults can only be for its own settings. gfxhost_util_settings_merge tags both kinds.
#define GFXHOST_SETTING_ORIGIN_USER  0u  // the player's or a bench's choice: environment, menu, command line
#define GFXHOST_SETTING_ORIGIN_PORT  1u  // the port's tested default
typedef struct GfxhostSetting {
    uint32_t size;
    uint32_t origin;                     // GFXHOST_SETTING_ORIGIN_* (r12; reserved0 before); another value: E_INVALID
    const char *key;                     // GFXHOST_* name (the port maps its old names)
    const char *value;
} GfxhostSetting;

// The effective value of a setting after the lookup order snapshot -> device policy -> default, as
// text, and where it came from. Read-only; the snapshot is fixed at create. GFXHOST_OK: buf has the value,
// NUL-terminated, *source one of GFXHOST_SETTING_FROM_*. GFXHOST_E_NOT_FOUND: neither a knob the library knows nor a key
// in the snapshot. GFXHOST_E_LIMIT: n too small for the value and its NUL (buf gets ""; GFXHOST_MAX_SETTING_VALUE + 1
// always fits). source may be NULL. CONTRACTS §1.2.
#define GFXHOST_SETTING_FROM_SNAPSHOT  1u  // GfxhostConfig.settings, a user-origin entry
#define GFXHOST_SETTING_FROM_POLICY    2u  // the device-policy row (GfxhostTestConfig.force_device_class in tests)
#define GFXHOST_SETTING_FROM_DEFAULT   3u  // the core default
#define GFXHOST_SETTING_FROM_PORT      4u  // (r12) GfxhostConfig.settings, a port-origin entry (never a library knob)
GFXHOST_API GfxhostResult gfxhost_setting_get(GfxhostInstance *inst, const char *key, char *buf, uint32_t n,
                                        uint32_t *source);

// ---- thread placement: data, applied by the library to its own threads when they start
#define GFXHOST_ROLE_RENDER           1u
#define GFXHOST_ROLE_VSYNC            2u   // signals guest-visible vsync events: give it the guest's priority
#define GFXHOST_ROLE_SHADER_WORKER    3u
#define GFXHOST_ROLE_PIPELINE_WORKER  4u
#define GFXHOST_ROLE_IO               5u   // cache saves, pack reads
#define GFXHOST_ROLE_ENCODE           6u   // (later: the separate encoding thread)
#define GFXHOST_THREAD_ROLE_COUNT     6u   // the roles above; grows (with GFXHOST_MAX_THREAD_PLACEMENTS) as roles are added
#define GFXHOST_PRIO_INHERIT          0x7fffffff
// Neutral placement (2026-11-07): what kind of CPU and how urgent, mapped by the library per OS:
// Linux / Android: the CPUs of that capacity class (big.LITTLE), nice values; Windows: CPU sets by efficiency class,
// thread priorities (LATENCY: TIME_CRITICAL, power throttling off); Apple: QoS classes (PERF / LATENCY:
// USER_INTERACTIVE, BACKGROUND: QOS_CLASS_BACKGROUND; LATENCY on the vsync role also the time-constraint policy).
#define GFXHOST_CPU_ANY               0u   // no preference (the creating thread's CPUs)
#define GFXHOST_CPU_PERF              1u   // the fastest cores (all cores where they are all alike)
#define GFXHOST_CPU_EFFICIENT         2u   // the efficiency cores (all cores where there are none)
#define GFXHOST_PRIO_CLASS_INHERIT    0u   // unchanged
#define GFXHOST_PRIO_CLASS_BACKGROUND 1u
#define GFXHOST_PRIO_CLASS_NORMAL     2u
#define GFXHOST_PRIO_CLASS_HIGH       3u
#define GFXHOST_PRIO_CLASS_LATENCY    4u   // frame-critical (render, vsync)

// Placement is best effort: a part the OS refuses or doesn't have (affinity on macOS, a cpuset that excludes the
// mask on Android, a priority the process may not raise) is skipped, logged once (GFXHOST_LOG_WARN) and reported in
// GfxhostThreadInfo.placement; create never fails for it. cpu_mask and priority are exact overrides in the OS's own
// terms and win over cpu_kind / prio_class where the OS has them; the zero struct with priority =
// GFXHOST_PRIO_INHERIT changes nothing.
typedef struct GfxhostThreadPlacement {
    uint32_t size;
    uint32_t role;                       // GFXHOST_ROLE_*
    uint64_t cpu_mask[4];                // exact: the OS's logical CPU indices 0..255 (Windows: group * 64 + number);
                                         // all zero = use cpu_kind. No affinity on Apple: reported, not applied
    int32_t priority;                    // exact: the OS's native value (Linux / Android: per-thread nice; Windows:
                                         // THREAD_PRIORITY_*; Apple: none, reported); GFXHOST_PRIO_INHERIT = use
                                         // prio_class
    uint32_t max_threads;                // workers: cap (0 = the library picks from the CPUs it places them on)
    uint32_t cpu_kind;                   // GFXHOST_CPU_*; another value: GFXHOST_E_INVALID at create
    uint32_t prio_class;                 // GFXHOST_PRIO_CLASS_*; another value: GFXHOST_E_INVALID at create
} GfxhostThreadPlacement;

// GfxhostThreadInfo.placement: what of the thread's placement didn't take effect (0 = all of it, or nothing asked)
#define GFXHOST_PLACED_CPU_FAILED   (1u << 0)   // the CPU part (mask or kind) was refused or isn't available here
#define GFXHOST_PLACED_PRIO_FAILED  (1u << 1)   // the priority part (priority or class) was refused or isn't here
typedef struct GfxhostThreadInfo {         // diagnostics only (gfxhost_threads)
    uint32_t size;
    uint32_t role;
    uint64_t os_tid;                     // Linux / Android gettid(), Windows GetCurrentThreadId(), Apple
                                         // pthread_threadid_np()
    uint32_t index;                      // within the role
    uint32_t placement;                  // GFXHOST_PLACED_* (was reserved0)
    char name[16];                       // UTF-8, NUL-terminated, cut to fit (Linux allows 15 bytes)
} GfxhostThreadInfo;
// Returns the total. 0 is a valid answer when the library runs no thread of its own (B2; SYNC_WORKERS with
// GFXHOST_TEST_MANUAL_RENDER): failure is 0 with gfxhost_last_error set, success clears it (CONTRACTS §0).
GFXHOST_API uint32_t gfxhost_threads(GfxhostInstance *inst, GfxhostThreadInfo *out, uint32_t max);

// ---- tickets: library-issued; generation in bits 48..63, slot in 0..47; 0 = none
typedef uint64_t GfxhostTicket;

// ---- lanes. A lane context carries no instance pointer and nothing that
// reaches the device: the only calls a callback can make are its lane's handle (svc). Every public gfxhost_* entry
// point also checks a thread-local lane marker and returns GFXHOST_E_WRONG_LANE when it is called from inside a
// lane callback (fatal under GFXHOST_VALIDATE). A plugin's own threads get only the supplier handle; the marker can't
// recognise them (the library never saw them start), so a plugin thread that calls gfxhost_* with an instance it
// got some other way is not caught. That case is excluded by the contract, not detected.
typedef struct GfxhostInlineCtx GfxhostInlineCtx;
typedef struct GfxhostWorkerCtx GfxhostWorkerCtx;
typedef struct GfxhostSupplier GfxhostSupplier;   // per plugin; valid from create until destroy returns
typedef struct GfxhostRec GfxhostRec;        // L2 recording interface (opaque; its table comes with M1b step 4)
typedef struct GfxhostPresentState GfxhostPresentState;
typedef struct GfxhostReadbackDesc GfxhostReadbackDesc;
typedef struct GfxhostReadbackInfo GfxhostReadbackInfo;
typedef struct GfxhostTexEdit GfxhostTexEdit;

#define GFXHOST_TIER_LOW 1u // the only device fact a plugin sees; known only after create,
#define GFXHOST_TIER_MID   2u              // so feature defaults that depend on it are applied at run time
#define GFXHOST_TIER_HIGH  3u
// Inline vs_sim bound by cost: (vertex-shader instructions) x count must be <= GFXHOST_VS_SIM_BUDGET_OPS, else
// GFXHOST_E_BUDGET and nothing is computed. The cap is derived: half of on_draw's budget at the interpreter's cost
// per instruction (GFXHOST_VS_SIM_NS_PER_OP, provisional: measured on the RK3588's A76 in M1b, then both are fixed).
// The time counts against on_draw's budget.
#define GFXHOST_VS_SIM_NS_PER_OP   2u
#define GFXHOST_VS_SIM_BUDGET_OPS  (GFXHOST_BUDGET_ON_DRAW_NS / 2u / GFXHOST_VS_SIM_NS_PER_OP)   // 5000
#define GFXHOST_CB_SCAN_MAX_BYTES   4096u  // cb_scan searches at most this many bytes per call
#define GFXHOST_CB_SCAN_MAX_PATTERN  256u  // cb_scan pattern length; more: GFXHOST_E_INVALID

typedef struct GfxhostTexInfo {
    uint32_t size;
    uint32_t key_version;
    uint64_t key;
    uint32_t nvn_format, width, height, depth;
    uint32_t mips, reserved0;
    uint64_t tag;                        // this plugin's tag on it, 0 = none
} GfxhostTexInfo;

typedef struct GfxhostInlineServices {     // the inline lane's handle: never blocks
    uint32_t size;
    uint32_t reserved0;
    GfxhostResult (*cb_read)(GfxhostInlineCtx *c, uint32_t stage, uint32_t slot, uint32_t off, void *dst, uint32_t len);
    // first offset >= *off of pattern in a bound constant buffer of the current draw, searching
    // [*off, *off + GFXHOST_CB_SCAN_MAX_BYTES): GFXHOST_OK and *off set; GFXHOST_E_NOT_FOUND when the window reached the
    // buffer's end; GFXHOST_E_BUDGET when it did not (*off is advanced to the window's end: call again next draw)
    GfxhostResult (*cb_scan)(GfxhostInlineCtx *c, uint32_t stage, uint32_t slot, const void *pattern, uint32_t len,
                           uint32_t *off);
    GfxhostResult (*vtx_read)(GfxhostInlineCtx *c, uint32_t stream, uint32_t first, uint32_t count, void *dst, uint32_t cap);
    // clip positions (4 floats each) of the current draw's vertices [first, first+count); bounded by cost
    // (GFXHOST_VS_SIM_BUDGET_OPS, GFXHOST_E_BUDGET above it)
    GfxhostResult (*vs_sim)(GfxhostInlineCtx *c, uint32_t first, uint32_t count, float *clip, uint32_t cap_vertices);
    GfxhostResult (*format_info)(GfxhostInlineCtx *c, uint32_t nvn_format, uint32_t *bytes_per_block, uint32_t *block_wh);
    GfxhostResult (*tex_lookup)(GfxhostInlineCtx *c, uint64_t key, uint32_t key_version, GfxhostTexInfo *out);
    // this plugin's rules only; plain-form timing. Inline setters run when the render thread executes the draw,
    // which is one or two frames after the game recorded it, so the "next recorded present" they apply at is one
    // or two frames after this draw; for an effect on this draw use on_draw's return value and edit instead.
    GfxhostResult (*rule_enable)(GfxhostInlineCtx *c, uint32_t rule_id, uint32_t on);
    GfxhostResult (*present_set)(GfxhostInlineCtx *c, const GfxhostPresentState *s);
    GfxhostResult (*readback_request)(GfxhostInlineCtx *c, const GfxhostReadbackDesc *d, uint64_t user, GfxhostTicket *out);
    void (*log)(GfxhostInlineCtx *c, uint32_t level, const char *msg);   // enqueued, written later
} GfxhostInlineServices;

typedef struct GfxhostWorkerServices {     // the worker lane's handle: may block or be slow
    uint32_t size;
    uint32_t reserved0;
    GfxhostResult (*astc_decode)(GfxhostWorkerCtx *c, const void *src, uint64_t len, uint32_t w, uint32_t h,
                               uint32_t block, void *dst, uint64_t cap);
    GfxhostResult (*bc_decode)(GfxhostWorkerCtx *c, const void *src, uint64_t len, uint32_t w, uint32_t h,
                             uint32_t bc, void *dst, uint64_t cap);
    void (*log)(GfxhostWorkerCtx *c, uint32_t level, const char *msg);
} GfxhostWorkerServices;

struct GfxhostInlineCtx {
    uint32_t size;
    uint32_t plugin_id;
    void *plugin_ctx;
    const GfxhostInlineServices *svc;
    void *scratch;                       // valid for the call
    uint32_t scratch_len;
    uint32_t perf_tier;                  // GFXHOST_TIER_*
    GfxhostSupplier *supplier;             // hand to the plugin's own threads (PENDING work)
};

struct GfxhostWorkerCtx {
    uint32_t size;
    uint32_t plugin_id;
    void *plugin_ctx;
    const GfxhostWorkerServices *svc;
    uint32_t perf_tier;
    uint32_t worker_index;
    GfxhostSupplier *supplier;
};

// The plugin's own threads may call only these, with the supplier from a lane context. After gfxhost_destroy
// returns, the supplier is freed: the plugin joins its threads in its own shutdown, before the port destroys.
GFXHOST_API GfxhostResult gfxhost_supply_texture(GfxhostSupplier *s, GfxhostTicket t, const GfxhostTexEdit *e);   // E_STALE
GFXHOST_API GfxhostResult gfxhost_supply_ticket_state(GfxhostSupplier *s, GfxhostTicket t, uint32_t *state, uint64_t *user);
GFXHOST_API GfxhostResult gfxhost_supply_readback_take(GfxhostSupplier *s, GfxhostTicket t, void *dst, uint64_t cap,
                                                 GfxhostReadbackInfo *info);
#define GFXHOST_TICKET_NONE       0ull    // a ticket value: no ticket (never issued)
// ticket states (*state from gfxhost_ticket_state / gfxhost_supply_ticket_state); 0 is never a state
#define GFXHOST_TICKET_WAITING    1u
#define GFXHOST_TICKET_DONE       2u
#define GFXHOST_TICKET_CANCELLED  3u      // reset, destroy, or the texture / target went away
#define GFXHOST_TICKET_UNKNOWN    4u      // never issued, already released (taken / supplied and retired), or a slot
                                        // reused by a newer generation; the call returns GFXHOST_OK with this state

// ---- hook In / Out structs (L1). Valid only during the call (ABI rule 7).
typedef struct GfxhostMarker {
    uint32_t size;
    uint32_t plugin_id;
    uint64_t value;
} GfxhostMarker;

typedef struct GfxhostDraw {
    uint32_t size;
    uint32_t vs_rule_id;                 // this plugin's HOOK rule on the vertex shader that matched, 0 = none
    uint64_t frame;                      // guest frame recorded
    uint64_t vs_hash, fs_hash;           // GFXHOST_HASH_V1
    uint32_t program_id, pass_index, draw_index, primitive;
    uint32_t vertex_count, index_count, instance_count, target_id;
    uint32_t target_class, target_w, target_h, target_format;
    float viewport[6];                   // x, y, w, h, near, far
    uint32_t scissor[4];
    const uint64_t *tex_keys;            // stable keys of the bound textures (0: unkeyed, e.g. a render target)
    uint32_t tex_count;
    uint32_t marker_count;
    const GfxhostMarker *markers;          // this plugin's markers recorded since its previous draw
    uint64_t tex_tags_or;                // OR of the plugin's own tags on the bound textures
    uint32_t fs_rule_id;                 // ... on the fragment shader, 0 = none (other stages: later fields)
    uint32_t reserved0;
    float target_scale;                  // (PLUGIN_ABI 3) colour target 0's allocation scale (1 = the guest's size)
    uint32_t reserved1;
} GfxhostDraw;

#define GFXHOST_CLASS_SCENE      1u        // on_draw return values
#define GFXHOST_CLASS_COMPOSITE  2u
#define GFXHOST_CLASS_HUD        3u
#define GFXHOST_CLASS_UI         4u
#define GFXHOST_CLASS_SKIP       5u
#define GFXHOST_EDIT_VIEWPORT    (1u << 0)  // GfxhostDrawEdit.set bits
#define GFXHOST_EDIT_SCISSOR     (1u << 1)
#define GFXHOST_EDIT_CB          (1u << 2)
#define GFXHOST_EDIT_VARIANT     (1u << 3)
#define GFXHOST_EDIT_STENCIL     (1u << 4)
#define GFXHOST_EDIT_TAG         (1u << 5)
#define GFXHOST_EDIT_DEPTH_SLACK (1u << 6)
#define GFXHOST_EDIT_CB_COPY     (1u << 7)
#define GFXHOST_EDIT_TEX_SUBST   (1u << 8)
#define GFXHOST_EDIT_SPLIT       (1u << 9)
#define GFXHOST_EDIT_POLYGON     (1u << 10)
#define GFXHOST_EDIT_BLEND       (1u << 11)
#define GFXHOST_POLY_FILL        1u
#define GFXHOST_POLY_LINE        2u        // a barycentric FS variant where fillModeNonSolid is missing
#define GFXHOST_BLEND_KEEP       0u
#define GFXHOST_BLEND_ADDITIVE   1u        // overdraw view
#define GFXHOST_SUBST_TEXTURE    1u        // GfxhostTexSubst.kind: by stable key
#define GFXHOST_SUBST_TARGET     2u        // by render-target id

typedef struct GfxhostTexSubst {
    uint32_t size;
    uint32_t slot;
    uint32_t kind;                       // GFXHOST_SUBST_*
    uint32_t reserved0;
    uint64_t key_or_target;
} GfxhostTexSubst;

typedef struct GfxhostDrawEdit GfxhostDrawEdit;
typedef struct GfxhostDrawSplit {
    uint32_t size;
    uint32_t first, count;               // index (or vertex) range
    uint32_t instance_first, instance_count;
    uint32_t reserved0;
    const GfxhostDrawEdit *edit;           // this sub-draw's own edit (no nested split), NULL = none
} GfxhostDrawSplit;

typedef struct GfxhostDrawEdit {
    uint32_t size;
    uint32_t set;                        // GFXHOST_EDIT_*
    float viewport[6];
    uint32_t scissor[4];
    uint32_t variant_bits;
    uint32_t stencil_ref, stencil_write_mask, stencil_pass_op;
    float depth_slack;
    uint32_t reserved0;
    uint64_t object_tag;
    uint8_t cb[64];                      // GFXHOST_PLUGIN_CB block for this draw
    // copy-on-write of a bound guest constant buffer: the draw sees the buffer with [offset, offset+len) replaced
    // by cb_copy_data; the guest's memory is not touched
    uint32_t cb_copy_stage, cb_copy_slot, cb_copy_offset, cb_copy_len;
    const void *cb_copy_data;
    const GfxhostTexSubst *tex_subst;
    uint32_t tex_subst_count;
    uint32_t split_count;
    const GfxhostDrawSplit *splits;
    uint32_t polygon_mode;               // GFXHOST_POLY_*
    uint32_t blend;                      // GFXHOST_BLEND_*
} GfxhostDrawEdit;                         // everything pointed to is copied before on_draw returns

typedef struct GfxhostTexEvent {
    uint32_t size;
    uint32_t kind;                       // 1 upload, 2 re-identification (generation bumped)
    uint64_t key;                        // stable key of this subresource, version key_version (never 0 here:
                                         // on_texture is called only for keyed subresources)
    uint32_t key_version;                // GFXHOST_TEXKEY_V1
    uint32_t nvn_format;
    uint32_t width, height, depth, mips;
    GfxhostTicket ticket;                  // issued for this call; used if the hook returns GFXHOST_PENDING or
                                         // GFXHOST_TEX_WANT_DATA
} GfxhostTexEvent;

// on_texture return values (inline lane: it sees the description, never the texels)
// (a namespace of their own, 0x10-0x1F, so none equals an GfxhostResult success code except the shared two below)
#define GFXHOST_TEX_KEEP       0u          // nothing to do (= GFXHOST_OK)
                                         // GFXHOST_PENDING (1): the plugin's own thread supplies the ticket
#define GFXHOST_TEX_EDITED     0x10u       // the edit (a tag) applies now
#define GFXHOST_TEX_WANT_DATA  0x11u       // the library deswizzles on a worker and calls on_texture_data there

// Texels for on_texture_data (worker lane), prepared by the library: deswizzled, in the guest's format.
typedef struct GfxhostTexData {
    uint32_t size;
    uint32_t nvn_format;
    uint64_t key;
    uint32_t key_version;
    uint32_t width, height, depth, mips;
    uint32_t reserved0;
    const void *texels;                  // all mips, tightly packed; valid during the call
    uint64_t len;
    GfxhostTicket ticket;
} GfxhostTexData;

// A replacement is given in any source format the library supports (any NVN format it can decode: BC1-7, ASTC,
// ETC2, uncompressed). At run time the library only decodes: a format the device samples natively is uploaded as
// is, anything else is decoded to RGBA8 (or another natively supported uncompressed format), 4 bytes per texel
// (a 2048x2048 BC7 replacement, 4 MB, becomes 16 MB, plus mips). Re-encoding (BC7 to ASTC and the like) happens
// only in the prepare step and in packs. Plugins never see or pick a device format. An unsupported
// source format returns GFXHOST_E_UNSUPPORTED.
struct GfxhostTexEdit {
    uint32_t size;
    uint32_t set;                        // 1 data, 2 tag
    uint64_t tag;
    const void *data;                    // replacement texels, copied before the call returns
    uint64_t data_len;
    uint32_t src_format, width, height, mips;   // src_format: an NVN format
    uint64_t user;                       // the plugin's own value, returned by gfxhost_supply_ticket_state
};

typedef struct GfxhostTargetDesc {
    uint32_t size;
    uint32_t nvn_format;
    uint32_t width, height, flags, usage_seen;
    uint32_t window_w, window_h;
} GfxhostTargetDesc;

typedef struct GfxhostTargetPolicy {
    uint32_t size;
    uint32_t set;
    uint32_t scale_group;
    uint32_t nvn_format_override;        // an NVN format; the library picks the device format for it
    float width_mul;
    uint32_t clear_policy, cpu_readable, target_class;
    uint64_t tag;
} GfxhostTargetPolicy;

typedef struct GfxhostShaderInfo {
    uint32_t size;
    uint32_t stage;                      // GFXHOST_STAGE_*
    uint64_t hash;
    uint32_t hash_version;
    uint32_t rule_id;                    // this plugin's rule for the shader, 0 = none
    const uint32_t *code;                // Maxwell words, read only (code_words = const_offset / 4 of the blob)
    uint32_t code_words;
    uint32_t reserved0;
} GfxhostShaderInfo;

#define GFXHOST_AFTER  1u
#define GFXHOST_BEFORE 2u
// Plugin GLSL is declared up front in GfxhostPlugin.snippets, checked against GFXHOST_GLSL_ABI at create; on_shader
// refers to snippets by id (index + 1), so it never returns GLSL text.
#define GFXHOST_SNIP_VS_PROLOGUE   1u
#define GFXHOST_SNIP_VS_EPILOGUE   2u
#define GFXHOST_SNIP_FS_EPILOGUE   3u
#define GFXHOST_SNIP_OUT_TRANSFORM 4u      // vec4 gfxhost_out(vec4 c, int rt)
#define GFXHOST_SNIP_INSERT        5u      // statements inserted at a pc; may use GFXHOST_CB(slot, byte_offset)
#define GFXHOST_SNIP_PATCH         6u      // replacement text for a patch (last resort)
typedef struct GfxhostSnippet {
    uint32_t size;
    uint32_t kind;                       // GFXHOST_SNIP_*
    const char *glsl;                    // copied at create
    uint32_t len;
    uint32_t reserved0;
} GfxhostSnippet;

typedef struct GfxhostShaderInsert {
    uint32_t size;
    uint32_t pc;
    uint32_t where;                      // GFXHOST_AFTER / GFXHOST_BEFORE
    uint32_t snippet;                    // id of an GFXHOST_SNIP_INSERT snippet
} GfxhostShaderInsert;

// Everything here is hashed into the translated-shader key (M7); an untouched edit adds nothing. Edits are
// cached with the translation: on_shader runs once per shader and key, not on every start, which is why it must be
// deterministic (or set GFXHOST_PLUGIN_NONDETERMINISTIC).
typedef struct GfxhostShaderEdit {
    uint32_t size;
    uint32_t set;
    uint32_t variant_snippet[8];         // snippet id per variant bit, 0 = none
    uint32_t out_transform;              // snippet id, 0 = none
    uint32_t insert_count;
    const GfxhostShaderInsert *inserts;
    uint32_t build_policy;               // GFXHOST_Q_ASYNC_ONLY / GFXHOST_Q_BLOCKING / 0
    uint32_t patch_snippet;              // GFXHOST_SNIP_PATCH id replacing patch_search, 0 = none
    const char *patch_search;            // text in the translator's output (before device lowering), named shaders only
    // (PLUGIN_ABI 3) a fragment epilogue: id of an GFXHOST_SNIP_FS_EPILOGUE snippet, emitted right
    // after the colour outputs are written (0 = none); and draw_hook: nonzero = call this plugin's on_draw for every
    // draw that uses this shader (a shader found by its code rather than by a rule's hash)
    uint32_t epilogue;
    uint32_t draw_hook;
} GfxhostShaderEdit;

// ---- L2 passes
#define GFXHOST_AT_AFTER_SCENE_COMPOSITE  1u
#define GFXHOST_AT_BEFORE_FIRST_BLENDED   2u   // when_arg: target class
#define GFXHOST_AT_AFTER_PASS             3u   // when_arg: plugin tag
#define GFXHOST_AT_BEFORE_PRESENT         4u
#define GFXHOST_AT_FRAME_END              5u

typedef struct GfxhostFrameInfo {
    uint32_t size;
    uint32_t width, height;
    float render_scale;
    uint64_t frame;
} GfxhostFrameInfo;

typedef struct GfxhostPassCtx {
    uint32_t size;
    uint32_t color, depth, stencil;      // sampled-view ids for GfxhostRec
    uint32_t width, height;
    float scale_x, scale_y;
} GfxhostPassCtx;

typedef struct GfxhostPassDesc {
    uint32_t size;
    uint32_t when;                       // GFXHOST_AT_* (uint32_t, not an enum: ABI rule 2)
    const char *name;
    uint32_t reads, writes;
    uint32_t (*enabled)(GfxhostInlineCtx *c, const GfxhostFrameInfo *fi);              // inline lane, cheap
    void (*record)(GfxhostInlineCtx *c, GfxhostRec *r, const GfxhostPassCtx *p);          // inline lane
    uint32_t when_arg;
    uint32_t reserved0;
} GfxhostPassDesc;

// ---- shader rules: device-independent facts about the game's shaders
#define GFXHOST_STAGE_VS   1u
#define GFXHOST_STAGE_TCS  2u
#define GFXHOST_STAGE_TES  3u
#define GFXHOST_STAGE_GS   4u
#define GFXHOST_STAGE_FS   5u
#define GFXHOST_STAGE_CS   6u
#define GFXHOST_STAGE_ANY  0xffu
#define GFXHOST_Q_SKIP        (1u << 0)
#define GFXHOST_Q_HOOK        (1u << 1)
#define GFXHOST_Q_NO_OPT      (1u << 2)
#define GFXHOST_Q_ASYNC_ONLY  (1u << 3)
#define GFXHOST_Q_BLOCKING    (1u << 4)
#define GFXHOST_Q_PRECISE     (1u << 5)

typedef struct GfxhostShaderRule {
    uint32_t size;
    uint32_t stage;                      // GFXHOST_STAGE_*
    uint64_t hash;                       // in the list's hash_version; 0 is refused (GFXHOST_E_HASH_ZERO)
    uint32_t quirks;                     // GFXHOST_Q_*: their meaning per device is device policy
    uint32_t variant;                    // plugin variant bits on by default for this shader
    const char *replace;                 // optional replacement stage, GLSL under GFXHOST_GLSL_ABI (not a path), copied
    uint32_t replace_len;
    uint32_t enabled;                    // initial state (gfxhost_rule_enable changes it)
    // (r12, PLUGIN_ABI 2) optional: why the rule exists, for people and logs. UTF-8, NUL-terminated, at most
    // GFXHOST_MAX_RULE_NOTE_BYTES (more: GFXHOST_E_LIMIT); copied. Carried into the rule's log lines; never matched
    // or keyed on. gfxhost_util_rules_parse fills it from the rule's # comment.
    const char *note;
} GfxhostShaderRule;

typedef struct GfxhostTargetRule {
    uint32_t size;
    uint32_t nvn_format;                 // 0 = any
    uint32_t min_w, max_w, min_h, max_h;
    float min_aspect, max_aspect;
    uint32_t flags_mask, flags_value;
    uint32_t scale_group, target_class;
    uint32_t rule_flags;                 // GFXHOST_TARGET_RULE_* (r12, PLUGIN_ABI 2)
    uint32_t reserved0;
} GfxhostTargetRule;
// A matching target is a readback surface (CONTRACTS §1.7 r12): created CPU-readable, as if
// on_target_create had set cpu_readable, so gfxhost_readback_request on it never needs a staging re-create. Requests
// still come from code (gfxhost_readback_request, GfxhostInlineApi.readback_request); the flag only declares the surface.
#define GFXHOST_TARGET_RULE_READBACK (1u << 0)

typedef struct GfxhostTextureRule {
    uint32_t size;
    uint32_t key_version;                // GFXHOST_TEXKEY_V1
    uint64_t key;
    uint64_t tag;                        // returned to on_draw in GfxhostDraw.tex_tags_or
} GfxhostTextureRule;

// ---- plugins and effect modules (part of the config: no registration after create)
// Worker-lane serialisation: by default one call at a time per (plugin, callback), so a plugin's
// on_shader and on_texture_data may run at the same time on different workers.
#define GFXHOST_PLUGIN_CONCURRENT_OK     (1u << 0)  // a callback may also run in parallel with itself
#define GFXHOST_PLUGIN_NONDETERMINISTIC  (1u << 1)  // on_shader may differ for equal input: version salts the key
#define GFXHOST_PLUGIN_WANT_FILTERED     (1u << 2)  // on_draw / on_shader only for this plugin's HOOK rules
#define GFXHOST_PLUGIN_SERIALIZE_ALL     (1u << 3)  // one worker-lane call at a time for the whole plugin (r2 rule)
// (PLUGIN_ABI 3) on_draw only for draws this plugin's HOOK rules or its on_shader draw_hook route
// to it; on_shader for every shader (WANT_FILTERED filters both)
#define GFXHOST_PLUGIN_DRAW_FILTERED     (1u << 4)
#define GFXHOST_WANT_DRAW        (1ull << 0)
#define GFXHOST_WANT_TEXTURE     (1ull << 1)
#define GFXHOST_WANT_TARGET      (1ull << 2)
#define GFXHOST_WANT_SHADER      (1ull << 3)
#define GFXHOST_EXCL_VIEWPORT    (1ull << 0)
#define GFXHOST_EXCL_SCISSOR     (1ull << 1)
#define GFXHOST_EXCL_CLASS       (1ull << 2)
#define GFXHOST_EXCL_SPLIT       (1ull << 3)
#define GFXHOST_EXCL_TEX_SUBST   (1ull << 4)
#define GFXHOST_EXCL_TARGET      (1ull << 5)

typedef struct GfxhostModuleReq {          // an effect-module API version this plugin needs
    uint32_t size;
    uint32_t min_api;
    const char *module;                  // e.g. "interp"
} GfxhostModuleReq;

typedef struct GfxhostPlugin {
    uint32_t size, abi;                  // GFXHOST_PLUGIN_ABI
    const char *name;
    uint32_t version;                    // diagnostics; a key salt only with GFXHOST_PLUGIN_NONDETERMINISTIC
    uint32_t flags;                      // GFXHOST_PLUGIN_*
    uint64_t interest;                   // GFXHOST_WANT_*
    uint64_t exclusive;                  // GFXHOST_EXCL_*
    void *plugin_ctx;
    // inline lane: the render thread, one call at a time, never blocks, timed against a budget
    uint32_t (*on_draw)(GfxhostInlineCtx *c, const GfxhostDraw *d, GfxhostDrawEdit *e);
    void (*on_target_create)(GfxhostInlineCtx *c, const GfxhostTargetDesc *t, GfxhostTargetPolicy *p);
    uint32_t (*on_texture)(GfxhostInlineCtx *c, const GfxhostTexEvent *t, GfxhostTexEdit *e);   // GFXHOST_TEX_* / PENDING
    // worker lane: never the render thread, may block; scheduled by the library's worker scheduler,
    // CRITICAL when a draw waits on it, BACKGROUND for prewarm and prep
    void (*on_shader)(GfxhostWorkerCtx *c, const GfxhostShaderInfo *s, GfxhostShaderEdit *e);
    const GfxhostPassDesc *passes;
    uint32_t pass_count;
    uint32_t hash_version;               // of rules[] (GFXHOST_HASH_V1)
    const GfxhostShaderRule *rules;        // owned by this plugin; ids are returned by gfxhost_plugin_rule_id
    uint32_t rule_count;
    uint32_t target_rule_count;
    const GfxhostTargetRule *target_rules;
    const GfxhostTextureRule *texture_rules;
    uint32_t texture_rule_count;
    uint32_t variants_format;            // GFXHOST_VARIANTS_FMT_V1
    const char *variants;                // optional seed: G / C records as text, copied
    uint64_t variants_len;
    const GfxhostModuleReq *needs;          // effect-module API versions required
    uint32_t need_count;
    uint32_t snippet_count;
    const GfxhostSnippet *snippets;        // all GLSL this plugin may use, checked at create (GFXHOST_GLSL_ABI)
    // worker lane: texels for a texture on_texture answered with GFXHOST_TEX_WANT_DATA; the original is used until
    // it returns. It may block on file I/O (reading a mod's replacement): such jobs run on at most N-1 workers, so
    // one worker is always free for CRITICAL shader jobs. VISIBLE when the texture was sampled in the last
    // frames, else BACKGROUND.
    void (*on_texture_data)(GfxhostWorkerCtx *c, const GfxhostTexData *t, GfxhostTexEdit *e);
} GfxhostPlugin;

// An effect module is a plugin built from effects/ with its own API version. Its settings are the module's own
// config call, declared in its header (e.g. effects/interp/gfxhost_interp.h:
// GfxhostResult gfxhost_interp_configure(GfxhostInstance *, const GfxhostInterpConfig *)), never a core struct.
typedef struct GfxhostEffectModule {
    uint32_t size;
    uint32_t api;                        // the module's API version, checked against GfxhostModuleReq
    const char *name;
    const GfxhostPlugin *plugin;
} GfxhostEffectModule;

typedef struct GfxhostFormatOverride {     // SDK-version format table (one game)
    uint32_t size;
    uint32_t nvn_format;                 // the game's NVN format value
    uint32_t backend_format;             // what it means on `backend`: a VkFormat value for GFXHOST_BACKEND_VULKAN
    uint32_t backend;                    // GFXHOST_BACKEND_*; entries for another backend are ignored
} GfxhostFormatOverride;

// ---- config, then create. The config is inert data; gfxhost_create copies all of it and either returns a
// working instance or nothing. Plugins are part of the config, so nothing is translated, prewarmed or started
// before every plugin is known.
#define GFXHOST_CFG_HEADLESS_TOOL  (1u << 0)   // tools: no guest regions, no present
#define GFXHOST_CFG_NO_PREWARM     (1u << 1)
// Tests: no worker threads; worker jobs run on the calling thread inside gfxhost_run_jobs, in the scheduler's order
// so every async path is deterministic. Real presents are still allowed.
#define GFXHOST_CFG_SYNC_WORKERS   (1u << 2)
// The guest is ILP32 (AArch32): pointers stored in guest memory are 32 bits wide. GfxhostArgs stays the AAPCS64-shaped
// view; the port fills it from AAPCS32 registers by the a32 classes (tools/gen_a32_thunks.py). A library without the
// support ignores the bit (unknown bits are ignored).
#define GFXHOST_CFG_GUEST_ILP32    (1u << 3)
// Reserved for the post-1.0 device-recreate extension (option (b)): set in 1.0 it fails create
// with GFXHOST_E_UNSUPPORTED. With it, GFXHOST_EV_DEVICE_LOST would be followed by gfxhost_device_recreate(inst), keeping
// library-owned guest memory for the backings that survive (shadow, import, udmabuf).
#define GFXHOST_CFG_RESERVED_DEVICE_RECREATE  (1u << 31)

typedef struct GfxhostConfig {
    uint32_t size;
    uint32_t host_abi;                   // NXGLUE_ABI (nxglue_abi.h)
    const GfxhostHost *host;
    const GfxhostGuestRegion *regions;
    uint32_t region_count;
    uint32_t game_id_len;                // 0..32; 0 = no content id: the per-game cache layers are off
    uint8_t game_id[32];                 // content id, e.g. the main NSO's module id (never a path or port version)
    const GfxhostPlugin *const *plugins;   // plugin_id = index + 1
    uint32_t plugin_count;
    uint32_t effect_count;
    const GfxhostEffectModule *const *effects;
    const GfxhostSetting *settings;
    uint32_t setting_count;
    uint32_t thread_count;
    const GfxhostThreadPlacement *threads;
    const char *cache_root;              // required: the cache folder (gfxhost_util_default_cache_root gives the
                                         // platform default); NULL: GFXHOST_E_INVALID. The core reads no
                                         // environment for it
    uint32_t nvn_api;                    // (major << 16) | minor the game expects; 0 = 53.207
    uint32_t flags;                      // GFXHOST_CFG_*
    const GfxhostFormatOverride *formats;
    uint32_t format_count;
    uint32_t frames_in_flight;           // 0 = device policy
    uint64_t cache_salt;                 // optional manual reset
    float equal_depth_tolerance;         // EQUAL-depth slack (§3.3); 0 = the device policy default
    uint32_t device_recreate_reserved;   // reserved for the device-recreate extension: must be 0
    // Optional Vulkan handshake (include/gfxhost_vulkan.h): the port's instance extensions, loader, VkInstance and
    // surface. NULL = the library makes its own instance with the system loader and starts headless.
    const struct GfxhostVkConfig *vk;
    // Test seams (include/gfxhost_testing.h): NULL in normal use. Non-NULL in a library built without GFXHOST_TESTING
    // fails create with GFXHOST_E_UNSUPPORTED.
    const struct GfxhostTestConfig *testing;
    // Usage manifest (CONTRACTS §3 r12): a file path, written at gfxhost_destroy (temp file, then
    // rename) with the names and counts of what the run reached; NULL = none. The core reads no environment for it.
    const char *usage_manifest;
} GfxhostConfig;
#define GFXHOST_USAGE_FORMAT 1u         // the "format GFXHOST_USAGE <n>" line of a usage manifest

GFXHOST_API GfxhostResult gfxhost_create(const GfxhostConfig *cfg, GfxhostInstance **out);
GFXHOST_API uint32_t gfxhost_plugin_rule_id(GfxhostInstance *inst, uint32_t plugin_id, uint32_t rule_index);

#define GFXHOST_DESTROY_FAST     (1u << 0)  // process exit: no GPU teardown; saves bounded by time_limit_ms
#define GFXHOST_DESTROY_NO_SAVE  (1u << 1)  // skip cache merge-saves entirely
// The one teardown. Cancels outstanding tickets, waits for in-flight supply / pack reads, stops the library's
// threads, merge-saves caches (within time_limit_ms with FAST; 0 = no limit), closes every child handle still open
// (event queues, packs, suppliers) and frees the instance. Every handle from this instance is invalid afterwards.
// GFXHOST_E_TIMEOUT: done, but some saves were dropped (logged: which caches, how many entries).
GFXHOST_API GfxhostResult gfxhost_destroy(GfxhostInstance *inst, uint32_t flags, uint32_t time_limit_ms);
GFXHOST_API void gfxhost_reset(GfxhostInstance *inst);         // in-place reboot: guest threads stopped; tickets cancelled
GFXHOST_API void gfxhost_cancel_waits(GfxhostInstance *inst);  // before the port unwinds guest threads

// ---- runtime calls after create: the surface and the raw handles are backend calls (gfxhost_vulkan.h)

// Shader code as the GPU would see it, from wherever the port found it. len is the bytes readable at code and must
// be >= const_offset + const_size (else GFXHOST_E_INVALID); the hash (V1) and the translation use exactly the first
// const_offset + const_size bytes, and anything past them is ignored.
typedef struct GfxhostShaderBlob {
    uint32_t size;
    uint32_t stage;                      // GFXHOST_STAGE_VS..CS, or 0 = unknown (the library decodes the header);
                                         // any other value (ANY included) is GFXHOST_E_INVALID
    const void *code;                    // copied by gfxhost_prep_add
    uint64_t len;
    uint64_t const_offset, const_size;
} GfxhostShaderBlob;
// Fallback game id (no GfxhostConfig.game_id): XXH3-128 over the sorted set of distinct GFXHOST_HASH_V1 values passed
// (games/fb-<hex>; a config id is games/id-<hex>, so the two never collide). It freezes on the first of
// - a call with GFXHOST_PREP_LAST (the port's final batch; required for ports that scan files on a background
//   thread, since the subset passed before the first present differs between runs), or
// - the first recorded present, for ports that never set the flag.
// After the freeze, blobs are still added for translation but no longer change the id: the call returns
// GFXHOST_FROZEN (a success code) when the id is frozen and some blob was new to it. Duplicates (same hash) are
// accepted once and add nothing. All or nothing: one invalid blob rejects the batch (GFXHOST_E_INVALID). Before the
// freeze nothing is written to a per-game layer; pipelines built then go to the _noid pipeline cache.
// B2 implemented only n = 0 with GFXHOST_PREP_LAST; B3 implements the whole call.
#define GFXHOST_PREP_LAST  (1u << 0)
GFXHOST_API GfxhostResult gfxhost_prep_add(GfxhostInstance *inst, const GfxhostShaderBlob *blobs, uint32_t n, uint32_t flags);
GFXHOST_API GfxhostResult gfxhost_add_variants(GfxhostInstance *inst, uint32_t plugin_id, const char *text, uint64_t len,
                                         uint32_t format_version);
// All or nothing; replacements are checked against GFXHOST_GLSL_ABI here (GFXHOST_E_GLSL_ABI). Rules apply to every
// matching shader, including translated ones: draw-time quirks at the next recorded present, translation quirks
// when the re-translation is ready (GFXHOST_EV_RETRANSLATED, gfxhost_rule_state).
GFXHOST_API GfxhostResult gfxhost_add_shader_rules(GfxhostInstance *inst, uint32_t plugin_id, const GfxhostShaderRule *rules,
                                             uint32_t n, uint32_t hash_version, uint32_t *first_id_out);

// Rule and re-translation state. Lossless: GFXHOST_EV_RETRANSLATED says it changed.
#define GFXHOST_RULE_DRAW_TIME    (1u << 0)   // has draw-time quirks (SKIP, ASYNC_ONLY, BLOCKING, HOOK for on_draw)
#define GFXHOST_RULE_TRANSLATION  (1u << 1)   // has translation quirks (replace, NO_OPT, PRECISE, variant, HOOK for
                                            // on_shader): toggled only by the plain forms. HOOK sets both bits,
                                            // so a HOOK rule is a translation rule (CONTRACTS §1.5)
#define GFXHOST_RULE_REPLACE_MISMATCH (1u << 2)  // its replacement didn't match an original's interface (disabled
                                               // for those shaders)
typedef struct GfxhostRuleState {
    uint32_t size;
    uint32_t kind;                       // GFXHOST_RULE_* bits
    uint32_t enabled;                    // the requested state
    uint32_t pending;                    // re-translations requested for this rule and not yet swapped in
    uint64_t generation;                 // bumps on every enable change; the applied generation catches up
    uint64_t applied_generation;         // the generation all of its shaders are built for (== generation: done)
    uint64_t applied_serial;             // present serial (GfxhostFrameRecord.serial) at which it was last applied
} GfxhostRuleState;
GFXHOST_API GfxhostResult gfxhost_rule_state(GfxhostInstance *inst, uint32_t rule_id, GfxhostRuleState *out);

// Setters. Thread-safe, never block. The plain form takes effect at the first present recorded, by any
// thread, after the call returns (the game thread's frame, not the render thread's); the _at form at its place in
// the command stream of the given NVN command buffer (its guest address, or GFXHOST_CMDBUF_CURRENT). Every setter
// that depends on guest state has both. A marker carries the value captured when it was recorded: a command
// buffer submitted again replays the same values, as NVN would; a port that wants the latest value on every
// submit uses the plain form instead. The marker forms of rule_enable cover draw-time quirks only: on a rule with
// translation quirks rule_enable_at returns GFXHOST_E_UNSUPPORTED, since a translation swaps in when the build is
// ready, not at a stream position; ports split a rule with both kinds into two rules. Setter sequence: every
// successful plain setter takes the next value of one instance-wide counter, under the same lock that orders
// recorded presents, so "seq <= n" and "returned before present n's recording" are the same order. Markers take
// no number (they carry a stream position instead). The counter starts at 1 and is never reset, not even by
// gfxhost_reset. GfxhostFrameRecord.setter_seq_applied = n means every plain setter with seq <= n is in that frame
// and none above.
#define GFXHOST_CMDBUF_CURRENT  0xffffffffffffffffull   // the buffer the calling guest thread is recording
// Present state. rotation is the rotation of the content (the game's picture) on the output; the library composes
// it with the surface's currentTransform (Android pre-rotation) when it sets up the swapchain, so ports never
// handle pre-rotation themselves. An unknown rotation or filter: GFXHOST_E_INVALID. flip is reserved so it needs no
// ABI break later: any bit set is GFXHOST_E_UNSUPPORTED in 1.0.
#define GFXHOST_PRESENT_CROP      (1u << 0)   // GfxhostPresentState.set: which fields apply
#define GFXHOST_PRESENT_BARS      (1u << 1)
#define GFXHOST_PRESENT_ROTATION  (1u << 2)
#define GFXHOST_PRESENT_FILTER    (1u << 3)
#define GFXHOST_PRESENT_FLIP      (1u << 4)
#define GFXHOST_ROTATE_0     0u
#define GFXHOST_ROTATE_90    1u                // clockwise
#define GFXHOST_ROTATE_180   2u
#define GFXHOST_ROTATE_270   3u
#define GFXHOST_FLIP_H       (1u << 0)        // reserved: GFXHOST_E_UNSUPPORTED in 1.0
#define GFXHOST_FLIP_V       (1u << 1)
struct GfxhostPresentState {
    uint32_t size;
    uint32_t set;                        // GFXHOST_PRESENT_*
    float crop[4];                       // x, y, w, h in [0,1]
    uint32_t bars_rgba;
    uint32_t rotation;                   // GFXHOST_ROTATE_* (content rotation, composed with currentTransform)
    uint32_t filter;                     // GFXHOST_FILTER_*
    uint32_t flip;                       // GFXHOST_FLIP_* bits (reserved: nonzero is GFXHOST_E_UNSUPPORTED)
};
typedef struct GfxhostScene {
    uint32_t size;
    uint32_t cut;                        // nonzero: no history across this frame
    float view[16], proj[16];
    float jitter[2], near_z, far_z;
} GfxhostScene;
#define GFXHOST_PACE_TRUTHFUL  1u          // default: real times, game's own interval
#define GFXHOST_PACE_HOLD      2u          // hold a lower rate when frames don't fit (a 30 fps hold, generic)
#define GFXHOST_PACE_FIXED     3u          // a fixed interval or display-tick count; ignores the game's interval, never holds
#define GFXHOST_PACE_SKIP      4u          // reserved (frame skipping, after 1.0): E_UNSUPPORTED in 1.0
typedef struct GfxhostPacing {
    uint32_t size;
    uint32_t policy;                     // GFXHOST_PACE_*
    uint64_t target_interval_ns;
    uint64_t hold_threshold_ns;          // HOLD: report at least this GPU time while holding (e.g. 20 ms)
    uint64_t hold_recover_ns;            // HOLD: headroom time before returning to real times (e.g. 2 s)
    int64_t counter_adjust_ns;           // added to what the game reads from GPU counters
    uint32_t display_ticks;              // FIXED (r12): present every n-th display refresh; 0 = use target_interval_ns
    uint32_t reserved0;
} GfxhostPacing;
typedef struct GfxhostRenderScale {
    uint32_t size;
    uint32_t mode;                       // GFXHOST_SCALE_MATCH / FIXED / FACTOR
    uint32_t width, height;
    float factor;
    uint32_t reserved0;
} GfxhostRenderScale;
#define GFXHOST_FILTER_LINEAR   1u
#define GFXHOST_FILTER_NEAREST  2u
#define GFXHOST_SCALE_MATCH     1u   // render at the output size
#define GFXHOST_SCALE_FIXED     2u   // width x height
#define GFXHOST_SCALE_FACTOR    3u   // factor x the game's size
#define GFXHOST_SIG_FORCE_CUT      1u
#define GFXHOST_SIG_LEVEL_CHANGED  2u
#define GFXHOST_SIG_SET_PHASE      3u

GFXHOST_API GfxhostResult gfxhost_present_set(GfxhostInstance *inst, const GfxhostPresentState *s);
GFXHOST_API GfxhostResult gfxhost_present_set_at(GfxhostInstance *inst, uint64_t nvn_cmdbuf, const GfxhostPresentState *s);
GFXHOST_API GfxhostResult gfxhost_scene_set(GfxhostInstance *inst, uint64_t nvn_cmdbuf, const GfxhostScene *s);  // marker only
GFXHOST_API GfxhostResult gfxhost_rule_enable(GfxhostInstance *inst, uint32_t rule_id, uint32_t on);
GFXHOST_API GfxhostResult gfxhost_rule_enable_at(GfxhostInstance *inst, uint64_t nvn_cmdbuf, uint32_t rule_id, uint32_t on);
GFXHOST_API GfxhostResult gfxhost_cmd_marker(GfxhostInstance *inst, uint64_t nvn_cmdbuf, uint32_t plugin_id, uint64_t value);
GFXHOST_API GfxhostResult gfxhost_signal(GfxhostInstance *inst, uint64_t nvn_cmdbuf, uint32_t sig, uint32_t arg);
GFXHOST_API GfxhostResult gfxhost_pacing_set(GfxhostInstance *inst, const GfxhostPacing *p);        // not guest-state: no _at
GFXHOST_API GfxhostResult gfxhost_set_render_scale(GfxhostInstance *inst, const GfxhostRenderScale *s);
// The guest-visible clock: guest = host * num / den + offset_ns, for counters and timers the game reads.
GFXHOST_API GfxhostResult gfxhost_set_guest_clock(GfxhostInstance *inst, uint32_t num, uint32_t den, int64_t offset_ns);
GFXHOST_API uint64_t gfxhost_blocked_ns(GfxhostInstance *inst, void *guest_ctx);
// The sequence number of the calling thread's last successful plain setter (0 = none yet on this thread). The
// number comes from the instance-wide counter; only the "last on this thread" is per thread.
GFXHOST_API uint64_t gfxhost_last_setter_seq(GfxhostInstance *inst);

// Tickets: cancelled by texture destruction / pool rewrite, gfxhost_reset and gfxhost_destroy; supplying a
// cancelled, already supplied or older-generation ticket returns GFXHOST_E_STALE. gfxhost_destroy waits for supply
// calls already inside the library. Port side; plugins use the supplier calls above.
GFXHOST_API GfxhostResult gfxhost_ticket_state(GfxhostInstance *inst, GfxhostTicket t, uint32_t *state, uint64_t *user);
struct GfxhostReadbackDesc {
    uint32_t size;
    uint32_t what;                       // 1 the presented image, 2 a target id
    uint32_t target_id;
    uint32_t reserved0;
};
struct GfxhostReadbackInfo {
    uint32_t size;
    uint32_t nvn_format;                 // the layout of the pixels in dst, as an NVN format (RGBA8, BGRA8, ...)
    uint32_t width, height, row_pitch;
    uint32_t reserved0;
    uint64_t frame;
};
GFXHOST_API GfxhostResult gfxhost_readback_request(GfxhostInstance *inst, const GfxhostReadbackDesc *d, uint64_t user,
                                             GfxhostTicket *out);
// Copies the pixels and releases the ticket. GFXHOST_PENDING while the GPU has not finished.
GFXHOST_API GfxhostResult gfxhost_readback_take(GfxhostInstance *inst, GfxhostTicket t, void *dst, uint64_t cap,
                                          GfxhostReadbackInfo *info);

// ---- events: one queue per subscriber
#define GFXHOST_EV_FRAME        (1ull << 0)   // lossy: coalesced to the newest; read the record with gfxhost_stats
#define GFXHOST_EV_TEXTURE_ID   (1ull << 1)   // lossy
#define GFXHOST_EV_TICKET       (1ull << 2)   // lossless: state in gfxhost_ticket_state
#define GFXHOST_EV_THREAD       (1ull << 3)   // lossless: state in gfxhost_threads
#define GFXHOST_EV_DEVICE_LOST  (1ull << 4)   // lossless and terminal in 1.0: the port destroys, the game restarts
#define GFXHOST_EV_RESERVED_DEVICE_RECREATED (1ull << 5)   // reserved for the device-recreate extension
#define GFXHOST_EV_RETRANSLATED (1ull << 6)   // lossless: a rule's re-translation swapped in; a = rule id, state in
                                            // gfxhost_rule_state
#define GFXHOST_EV_CACHE        (1ull << 7)   // lossless: the game id froze or prewarm finished; gfxhost_cache_state
// GFXHOST_EV_FRAME: frame = the guest frame, a = the present serial, b = GFXHOST_FRAME_* flags
#define GFXHOST_FRAME_SKIPPED   (1u << 0)     // reserved (frame skipping, after 1.0): never set in 1.0
typedef struct GfxhostEvent {
    uint32_t size;
    uint32_t kind;                       // one GFXHOST_EV_* bit index (0..63)
    uint64_t frame;
    uint64_t dropped;                    // lossy: events of this kind coalesced since the last one delivered;
                                         // lossless: nonzero = notifications were merged, re-read the state
    uint64_t a, b;                       // kind-specific (ticket and user, thread index, ...)
} GfxhostEvent;
typedef struct GfxhostEventQueue GfxhostEventQueue;
#define GFXHOST_STATS_FRAME      (1u << 0)
#define GFXHOST_STATS_PASSES     (1u << 1)
#define GFXHOST_STATS_GPU_PASSES (1u << 2)
#define GFXHOST_STATS_DRAWS      (1u << 3)
// depth 1..GFXHOST_MAX_EVENT_DEPTH (0: GFXHOST_E_INVALID); mask 0 or unknown bits only: GFXHOST_E_INVALID.
GFXHOST_API GfxhostResult gfxhost_events_open(GfxhostInstance *inst, uint64_t mask, uint32_t depth, uint32_t stats_level,
                                        GfxhostEventQueue **out);
GFXHOST_API uint32_t gfxhost_events_poll(GfxhostEventQueue *q, GfxhostEvent *out, uint32_t max);   // one thread per queue
GFXHOST_API void gfxhost_events_close(GfxhostEventQueue *q);     // before destroy; destroy closes those left open
#define GFXHOST_DEVICE_OK    1u
#define GFXHOST_DEVICE_LOST  2u            // terminal (1.0): every later call returns GFXHOST_E_DEVICE_LOST
GFXHOST_API uint32_t gfxhost_device_state(GfxhostInstance *inst);

// ---- stats
typedef struct GfxhostFrameRecord {
    uint32_t size;
    uint32_t hitch;
    uint64_t frame;
    uint64_t game_ns, render_ns, submit_ns, wait_ns;
    uint64_t gpu_ns;
    uint64_t present_interval_ns, presented_ns;
    uint32_t draws, dispatches, passes, uploads;
    uint32_t pipeline_builds, program_builds, cache_hits, draws_skipped_building;
    uint64_t pipeline_build_ns, upload_bytes;
    uint64_t gpu_mem_bytes, host_mem_bytes;
    uint64_t serial;                     // present serial: 1 for the first recorded present, +1 per recorded
                                         // present (skipped frames included), never reset. .frame is the guest
                                         // frame: the same count, but restarting at 1 after gfxhost_reset
    uint32_t flags;                      // GFXHOST_FRAME_*
    uint32_t hook_overruns;              // inline-hook budget overruns in this frame (all plugins)
    uint64_t setter_seq_applied;         // every plain setter with seq <= this is in this frame, none above
    uint32_t queue_depth[3];             // worker jobs waiting per class (GFXHOST_JOB_*-1) at the frame's end
    uint32_t retranslations_pending;
    uint64_t queue_wait_max_ns[3];       // longest wait of a job started in this frame, per class
} GfxhostFrameRecord;
typedef struct GfxhostPassRecord {
    uint32_t size, index, draws, target_id;
    uint32_t target_class, w, h, format;
    uint64_t gpu_ns;
} GfxhostPassRecord;
// By present serial (not guest frame, which restarts after a reset); 0 = the last finished frame.
GFXHOST_API GfxhostResult gfxhost_stats(GfxhostInstance *inst, uint64_t serial, GfxhostFrameRecord *out);
GFXHOST_API uint32_t gfxhost_stats_passes(GfxhostInstance *inst, uint64_t serial, GfxhostPassRecord *out, uint32_t max);

// Per-hook cost and budget overruns since create. One record per (plugin, hook).
#define GFXHOST_HOOK_ON_DRAW          1u
#define GFXHOST_HOOK_ON_TEXTURE       2u
#define GFXHOST_HOOK_ON_TARGET        3u
#define GFXHOST_HOOK_ON_SHADER        4u
#define GFXHOST_HOOK_ON_TEXTURE_DATA  5u
#define GFXHOST_HOOK_PASS_ENABLED     6u
#define GFXHOST_HOOK_PASS_RECORD      7u
typedef struct GfxhostHookStats {
    uint32_t size;
    uint32_t plugin_id;
    uint32_t hook;                       // GFXHOST_HOOK_*
    uint32_t budget_ns;                  // 0 = worker lane, no budget
    uint64_t calls, total_ns, max_ns;
    uint64_t overruns;                   // calls over budget_ns
    uint64_t budget_errors;              // inline services that returned GFXHOST_E_BUDGET in this hook
} GfxhostHookStats;
GFXHOST_API uint32_t gfxhost_hook_stats(GfxhostInstance *inst, GfxhostHookStats *out, uint32_t max);   // returns the total

// Worker scheduler
#define GFXHOST_JOB_CRITICAL    1u         // a draw is skipped or drawn with a stand-in until this job is done
#define GFXHOST_JOB_VISIBLE     2u         // texture data sampled in the last frames; re-translation
#define GFXHOST_JOB_BACKGROUND  3u         // prewarm, the seed, prep, packs, textures not on screen
typedef struct GfxhostQueueStats {
    uint32_t size;
    uint32_t job_class;                  // GFXHOST_JOB_*
    uint32_t depth;                      // waiting now
    uint32_t running;
    uint64_t started, coalesced, dropped_stale, aged_up;
    uint64_t wait_total_ns, wait_max_ns;
} GfxhostQueueStats;
GFXHOST_API uint32_t gfxhost_queue_stats(GfxhostInstance *inst, GfxhostQueueStats *out, uint32_t max);  // one per class

// Fallback id and prewarm state (lossless; GFXHOST_EV_CACHE when it changes)
#define GFXHOST_ID_NONE        0u          // never reported by a live instance (a create without an id starts OPEN)
#define GFXHOST_ID_CONFIG      1u
#define GFXHOST_ID_OPEN        2u          // fallback: summing prep_add code
#define GFXHOST_ID_FROZEN      3u          // fallback: frozen
#define GFXHOST_ID_OFF         4u          // fallback: froze with no code; the per-game layers are off for the run
#define GFXHOST_PREWARM_OFF       0u
#define GFXHOST_PREWARM_WAITING   1u       // waiting for the id
#define GFXHOST_PREWARM_RUNNING   2u
#define GFXHOST_PREWARM_DONE      3u
#define GFXHOST_CACHE_F_GAME_DIR_FAILED (1u << 0)  // the per-game folder couldn't be made at the freeze: per-game
                                                // caching is off for the run (EV_CACHE; the game continues)
// Hex text: the library always writes lowercase (folder names, id_name, logs, vectors) and accepts either case
// wherever it parses hex, normalising at once, so a case-insensitive filesystem never sees two spellings.
typedef struct GfxhostCacheState {
    uint32_t size;
    uint32_t id_state;                   // GFXHOST_ID_*
    uint64_t id_frozen_serial;           // present serial of the freeze (0: not frozen, or froze before any)
    uint32_t id_frozen_by;               // 1 GFXHOST_PREP_LAST, 2 the first present
    uint32_t prewarm_state;              // GFXHOST_PREWARM_*
    uint32_t prewarm_done, prewarm_total;
    uint32_t io_errors;                  // cache reads / writes that failed (logged)
    uint32_t reserved0;
    // The per-game id and paths in use (CONTRACTS §2.5, §3). NUL-terminated; "" where there is none.
    char id_name[GFXHOST_CACHE_ID_NAME_MAX];   // "id-<hex>" (CONFIG: two lowercase digits per byte, in byte order),
                                             // "fb-<32 lowercase hex>" (FROZEN), else ""
    char game_dir[GFXHOST_CACHE_PATH_MAX];     // the per-game folder: exists from the moment it is set (CONFIG: at
                                             // create; FROZEN: at the freeze); "" while OPEN or OFF
    char pipeline_file[GFXHOST_CACHE_PATH_MAX];// the pipeline cache file this run loads and saves (…-_noid.bin
                                             // until the freeze); written at save, so it may not exist yet
    uint32_t flags;                          // GFXHOST_CACHE_F_*
    uint32_t reserved1;
} GfxhostCacheState;
GFXHOST_API GfxhostResult gfxhost_cache_state(GfxhostInstance *inst, GfxhostCacheState *out);

// GFXHOST_CFG_SYNC_WORKERS only: run queued worker jobs on the calling thread, in scheduler order, until the queue
// is empty or max_jobs have run (0 = no limit); returns the number run. Without the flag: GFXHOST_E_UNSUPPORTED via
// gfxhost_last_error and 0.
GFXHOST_API uint32_t gfxhost_run_jobs(GfxhostInstance *inst, uint32_t max_jobs);

// ---- caps: port-only, for the port's menu and logs (decisions are device policy). From inside a lane it returns
// GFXHOST_E_WRONG_LANE; lane contexts and the supplier have no way to reach it.
#define GFXHOST_CAP_BC           (1u << 0)
#define GFXHOST_CAP_ASTC         (1u << 1)
#define GFXHOST_CAP_PLACED_MAPS  (1u << 2)
#define GFXHOST_CAP_HOST_IMPORT  (1u << 3)
#define GFXHOST_CAP_TIMESTAMPS   (1u << 4)
#define GFXHOST_DEVCLASS_DESKTOP 1u // GfxhostCaps.device_class: the device-policy row
#define GFXHOST_DEVCLASS_LIBMALI     2u    // Arm's proprietary driver (G610, G57)
#define GFXHOST_DEVCLASS_PANVK       3u
#define GFXHOST_DEVCLASS_TURNIP      4u
#define GFXHOST_DEVCLASS_APPLE       5u    // MoltenVK / KosmicKrisp
#define GFXHOST_DEVCLASS_SOFTWARE    6u    // lavapipe, SwiftShader (CI)
#define GFXHOST_DEVCLASS_QCOM        7u    // Qualcomm's proprietary Adreno driver (Android)
typedef struct GfxhostCaps {
    uint32_t size;
    uint32_t device_class;
    uint32_t perf_tier;
    uint32_t driver_id;                  // the backend's driver id (Vulkan: a VkDriverId value); its name: driver_name
    uint32_t vendor_id, device_id;
    uint32_t flags;                      // GFXHOST_CAP_*
    uint32_t reserved0;
    char device_name[64];
    char driver_info[64];
    char driver_name[64];                // (HOST_ABI 4) the driver's name, UTF-8, NUL-terminated, truncated to 63
                                         // bytes (Vulkan: VkPhysicalDeviceDriverProperties.driverName); "" if the
                                         // backend reports none. For menus and logs: behaviour keys on device_class
} GfxhostCaps;
GFXHOST_API GfxhostResult gfxhost_caps(GfxhostInstance *inst, GfxhostCaps *out);

// ---- prepared packs. The port owns the file; the library reads items from the memory in place.
// mem must stay valid and unchanged until gfxhost_pack_close returns (mapping the port's file is the intended use);
// GFXHOST_PACK_COPY copies it instead. Packs hold data derived from the player's game files: they stay on the
// player's device and are never redistributed or committed.
typedef struct GfxhostPack GfxhostPack;
#define GFXHOST_PACK_COPY  (1u << 0)
GFXHOST_API GfxhostResult gfxhost_pack_open(GfxhostInstance *inst, const void *mem, uint64_t len, uint32_t flags,
                                      GfxhostPack **out);
GFXHOST_API void gfxhost_pack_close(GfxhostInstance *inst, GfxhostPack *p);   // waits for in-flight reads of the pack

// ---- NVN entry points, unchanged from gfxhost.h
typedef struct GfxhostArgs {
    uint32_t size;
    uint32_t reserved;
    uint64_t *x;
    void *v;
    const uint8_t *stack;
    uint64_t lr, fp;
    void *guest_ctx;
    GfxhostInstance *inst;
} GfxhostArgs;
typedef void (*GfxhostProc)(GfxhostArgs *args);
GFXHOST_API GfxhostProc gfxhost_proc(GfxhostInstance *inst, const char *nvn_name);
GFXHOST_API uint32_t gfxhost_proc_count(GfxhostInstance *inst);
GFXHOST_API const char *gfxhost_proc_name(GfxhostInstance *inst, uint32_t i);

// ---- the game render size (CONTRACTS §1.29, HOST_ABI 24). The port declares its game sizes as profile values
// (GFXHOST_GAME_SIZES, GFXHOST_GAME_SIZE_APPLY, GFXHOST_UI_LINES, ...); the player's one Resolution choice (the [video]
// resolution item) names the scene lines, and the library splits them into a game size and its own scale. The port's
// hooks on the game's size writers call pick with the size the game asked for (its console size, or a smaller one for
// a heavy scene) and store *w x *h instead. Returns 1: picked; 0: no ladder (the port keeps the request: *w / *h =
// the request). Any thread (the guest thread at the size writers); no Vulkan, no locks held across the call.
GFXHOST_API uint32_t gfxhost_game_size_pick(uint32_t req_w, uint32_t req_h, uint32_t *w, uint32_t *h);
// Changes whenever the picked game size changes (a Resolution change, a window change that moves it). Ports of apply
// class live re-run their size writers when it differs from the value they last saw (from frame_end). Any thread.
GFXHOST_API uint32_t gfxhost_game_size_gen(void);

#ifdef __cplusplus
}


#endif
