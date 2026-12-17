// gfx-host: the Switch's NVN graphics API on Vulkan, for static recompilations that replace NVN at the API level.
// SPDX-License-Identifier: MIT
//
// The core entry (option A; CONTRACTS r59 section 1.30): how a port creates the core and hands it the
// guest. Every port renders through it: gfxhost_create / destroy / reset, gfxhost_guest_map / resize / unmap,
// gfxhost_proc*, GfxhostHost, GFXHOST_OPT_*, plus the window, frame-rate, present-interval, Vulkan-version and
// option-value names in gfxhost_entry.h (HOST_ABI 25). The B2 API (gfxhost_next.h, libgfxhost_b2) is the test
// harness and defines clashing names: a port includes this header, not that one. The core includes no LAS Recomp header.
// Backend-neutral like gfxhost_next.h (Option C): no Vulkan type here; tests/abi/no_vulkan.c checks it.
//
// History: this was the "stage A" interface of M1 (frozen 2026-11-07); "stage A" retires (r58) and this header is
// what stays. It is not OS-neutral (int and bool returns, size_t in hang_hooks, an enum-typed GfxhostDeviceCaps
// field, "exit status 0"). `make abi-check` pins its declarations and gfxhost_entry.h's (comments aside) to
// tests/abi/core_entry.sha256: a change is a HOST_ABI step (additive only: fields at a struct's end, new calls) with a
// CONTRACTS revision and the new checksums recorded there.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "gfxhost_entry.h"

#define GFXHOST_VERSION_MAJOR 0
#define GFXHOST_VERSION_MINOR 0
#define GFXHOST_VERSION_PATCH 0

#ifdef __cplusplus
extern "C" {
#endif

// What the port provides. Every entry may be NULL: the library keeps its standalone
// default for it (host.c: real time, getenv, no write tracking, no guest calls). Fields are only ever added at the
// end; `size` = sizeof(GfxhostHost) as the port saw it. Guest memory is CPU access only: the GPU never maps guest memory
// wholesale, so g2h need not return importable memory.
typedef struct GfxhostDeviceInfo {
    uint32_t size;
    uint32_t integrated;                                    // VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
    uint32_t vendor_id, device_id;
} GfxhostDeviceInfo;

enum {  // GfxhostHost.thread_hint kinds
    GFXHOST_THREAD_PERF_CORE = 1,      // arg: GFXHOST_ROLE_*: put the calling thread on the cores for that role
    GFXHOST_THREAD_DEFAULT_CORE = 2,   // the calling thread back to the default cores (worker threads)
    GFXHOST_THREAD_GUEST_PRIO = 3,     // arg: a Switch thread priority: schedule the calling thread as that guest thread
};
enum { GFXHOST_ROLE_GAME = 0, GFXHOST_ROLE_RENDER = 1, GFXHOST_ROLE_VSYNC = 2 };

enum {  // GfxhostHost.option ids: live values the port's settings own (read each frame)
    GFXHOST_OPT_RES_MODE = 1,          // internal resolution mode (output_scale.c)
    GFXHOST_OPT_UPSCALER = 2,
    GFXHOST_OPT_ANTIALIAS = 3,
    GFXHOST_OPT_SCREEN_FILTER = 4,     // (LAS Recomp's; moves to its plugin in stage C)
};

// Guest memory as regions. Today the library uses exactly one GFXHOST_MEM_HEAP region (LAS Recomp: the guest heap) and logs
// any other as not used yet; the per-region form is there so later ports (pools in code / mapped memory, finer or
// coarser tracking pages, non-linear mappings) need no ABI change. Write-tracking calls take a region id and an
// offset inside the region.
enum {  // GfxhostGuestRegion.kind
    GFXHOST_MEM_HEAP = 1,              // the guest heap (SetHeapSize)
    GFXHOST_MEM_CODE = 2,              // executable segments (.text / .rodata)
    GFXHOST_MEM_DATA = 3,              // .data / .bss
    GFXHOST_MEM_MAPPED = 4,            // transfer / shared memory the game mapped
    GFXHOST_MEM_OTHER = 5,
};
enum {  // GfxhostGuestRegion.flags
    GFXHOST_MEM_GROWS = 1u << 0,           // committed_len changes (gfxhost_guest_resize)
    GFXHOST_MEM_GPU_IMPORTABLE = 1u << 1,  // host memory the driver may import (host pointer / userptr)
    GFXHOST_MEM_WRITES_TRACKED = 1u << 2,  // written_pages() works for it
    GFXHOST_MEM_READ_ONLY = 1u << 3,
};
typedef struct GfxhostGuestRegion {
    uint32_t size;
    uint32_t id;                                            // the port's id, used in the calls below
    uint32_t kind, flags;                                   // GFXHOST_MEM_*
    uint64_t guest_base;
    uint64_t reserved_len;                                  // the most it can ever cover (address space held)
    uint64_t committed_len;                                 // backed now
    void *host_base;                                        // linear: host = host_base + (guest - guest_base); NULL: g2h
    uint32_t track_page;                                    // write-tracking granularity in bytes, 0 = untracked
    uint32_t import_align;                                  // host alignment guaranteed, for GPU import
} GfxhostGuestRegion;

// Values fixed for the whole run, given to gfxhost_create.
// The guest regions so far; the cache and RomFS folders, the build id and the CPU count move here in B2/B3, when
// the port calls gfxhost_create after its own startup (some are only known after its main() has run).
typedef struct GfxhostHostInit {
    uint32_t size;
    uint32_t region_count;
    const GfxhostGuestRegion *regions;                        // copied
} GfxhostHostInit;


typedef struct GfxhostHost {
    uint32_t size;
    void *host_ctx;                                        // the port's own state: first argument of every callback
    void *(*g2h)(void *host_ctx, uint64_t guest_addr);                    // guest address -> host pointer (NULL if unmapped)
    // time and threads
    uint64_t (*now_ns)(void *host_ctx);                              // monotonic clock
    void (*sleep_until_ns)(void *host_ctx, uint64_t t);                    // precise wait until now_ns() >= t
    void (*delay_ns)(void *host_ctx, uint64_t ns);                         // ordinary sleep (idle waits, polling)
    void (*delay_precise_ns)(void *host_ctx, uint64_t ns);                 // short precise wait (the frame pacer)
    uint64_t (*thread_cpu_ns)(void *host_ctx);                       // the calling thread's CPU time
    int (*cpu_count)(void *host_ctx);                                // logical cores the process may use; 0 unknown
    void (*thread_hint)(void *host_ctx, uint32_t kind, int32_t arg);       // GFXHOST_THREAD_*
    uint64_t (*current_thread_id)(void *host_ctx);                   // the port's id of the calling (guest) thread
    int (*unwinding)(void *host_ctx);                                // nonzero while guest threads are being stopped (reboot)
    void (*add_blocked_ns)(void *host_ctx, uint64_t ns);                   // the presenting thread's idle time, for pacing (TLS)
    uint64_t (*blocked_ns)(void *host_ctx);
    // guest memory
    // (offsets are inside the region; pages[] from written_pages are guest addresses)
    uint64_t (*heap_size)(void *host_ctx);                           // bytes of guest heap in use (stage B: gfxhost_guest_resize)
    void (*commit)(void *host_ctx, uint32_t region, uint64_t off, uint64_t len);      // back the range before a driver import
    int (*reset_guest)(void *host_ctx, uint32_t region, uint64_t off, uint64_t len);  // pages back to zero, kept; 0 on failure
    int (*written_pages)(void *host_ctx, uint32_t region, uint64_t off, uint64_t len, uint64_t *pages, int max, uint64_t *page);
                                                           // -1: no tracking
    void (*soft_write_tracking)(void *host_ctx, uint32_t region, uint64_t off, uint64_t len);
    void (*write_tracking_off)(void *host_ctx, uint32_t region, const char *why);
    void (*os_write_begin)(void *host_ctx, uint32_t region, uint64_t off, uint64_t len);  // a driver will pin the range for writing
    void (*os_write_end)(void *host_ctx, uint32_t region);
    // run guest code at addr on the calling guest thread (NVN callbacks: command memory, debug), as a nested AAPCS64
    // call from inside the NVN call: the port loads args[0..n) into x0..x(n-1) of guest_ctx's registers and returns
    // x0. Nothing else about the register file is promised either way: the callee may clobber caller-saved registers,
    // and callee-saved ones may be stale in it (a port that keeps them elsewhere). The library saves and restores
    // its own GfxhostArgs view around the call (CONTRACTS §1.9, r20)
    uint64_t (*call_guest)(void *host_ctx, void *guest_ctx, uint64_t addr, const uint64_t *args, uint32_t n);
    // process, settings, logging
    void (*terminate)(void *host_ctx);                               // end the process now (no teardown); default: exit()'s status on glibc, else 0
    int32_t (*option)(void *host_ctx, uint32_t id);                        // GFXHOST_OPT_*
    const char *(*setting)(void *host_ctx, const char *key);               // environment-style lookup; NULL = unset
    const char *(*build_id)(void *host_ctx);                         // the port's version, part of the shader cache tag
    const char *(*romfs_dir)(void *host_ctx);                        // the game's RomFS folder (shader archives); NULL = none
    void (*log)(void *host_ctx, int level, const char *msg);               // 0 error, 1 warning, 2 info, 3 debug
    void (*fatal)(void *host_ctx, const char *msg);                        // report and end the process; must not return
    // events
    void (*device_created)(void *host_ctx, const GfxhostDeviceInfo *info);   // once the Vulkan device exists (the port's defaults)
    void (*frame_end)(void *host_ctx, uint64_t frame);                     // after each presented frame (profilers)
    int (*debug_frame_request)(void *host_ctx);                      // nonzero once: capture the next frame (debug)
    void (*hang_hooks)(void *host_ctx, bool (*check)(uint64_t limit_ns, char *why, size_t n), void (*state)(const char *prefix));
    // window (stage B moves the window to the port: these are not called yet). The surface comes from the port
    // through the Vulkan header in stage B (GfxhostVkConfig.surface, gfxhost_vk_surface_set); this slot keeps the layout.
    void (*reserved_create_surface)(void);
    void (*window_size)(void *host_ctx, int *w, int *h);
} GfxhostHost;


// ---- instance
// One instance at a time for now (a second gfxhost_create returns NULL). Host entries left NULL keep the library's
// defaults; fields past host->size are taken as NULL. Both structs are copied.
typedef struct GfxhostInstance GfxhostInstance;
GfxhostInstance *gfxhost_create(const GfxhostHost *host, const GfxhostHostInit *init);
void gfxhost_destroy(GfxhostInstance *inst);    // (M1a: forgets the instance; the Vulkan device is not torn down yet)
void gfxhost_reset(GfxhostInstance *inst);      // in-place reboot: every guest thread stopped, guest memory about to be wiped

// Guest memory changes, from the port (stage B2: resize replaces the heap_size() callback)
void gfxhost_guest_map(GfxhostInstance *inst, const GfxhostGuestRegion *region);
void gfxhost_guest_resize(GfxhostInstance *inst, uint32_t id, uint64_t committed_len);
void gfxhost_guest_unmap(GfxhostInstance *inst, uint32_t id);

// ---- NVN entry points
// A view of the calling guest thread's registers per AAPCS64 (the Switch's calling convention). The port fills it
// from its own register file for each NVN call; nothing is copied. Results go back through x[0] / v[0]. An NVN call is
// an AAPCS64 call: the port needs x0-x8, v0-v7, sp and x29 current there, as at any call site (callee-saved
// registers may be stale). The view's x0-x8 / v0-v7 read the same after a call_guest from inside the call.
typedef struct GfxhostArgs {
    uint32_t size;
    uint32_t reserved;
    uint64_t *x;                 // x0..x8 at least (x8: indirect result), read / write
    void *v;                     // v0..v7, 16 bytes each, read / write
    const uint8_t *stack;        // arguments past the registers (NULL if the port has none)
    uint64_t lr, fp;             // the caller's return address and frame pointer (diagnostics only)
    void *guest_ctx;             // the port's register file / thread: handed back in GfxhostHost.call_guest
    GfxhostInstance *inst;
} GfxhostArgs;
typedef void (*GfxhostProc)(GfxhostArgs *args);
GfxhostProc gfxhost_proc(GfxhostInstance *inst, const char *nvn_name);   // NULL: not implemented
uint32_t gfxhost_proc_count(GfxhostInstance *inst);
const char *gfxhost_proc_name(GfxhostInstance *inst, uint32_t i);      // sorted by name

typedef struct GfxhostProfile GfxhostProfile;                  // engine + game profile (profiles/), opaque here

// Device capabilities and the device class picked from them.
typedef enum { GFXHOST_DEV_DESKTOP, GFXHOST_DEV_LIBMALI, GFXHOST_DEV_PANVK, GFXHOST_DEV_TURNIP } GfxhostDeviceClass;
typedef struct GfxhostDeviceCaps {
    GfxhostDeviceClass cls;
    uint32_t driver;                                        // a VkDriverId value
    uint32_t max_push_constants;
    int placed_maps, host_import, descriptor_buffer, gpl_fast_link, eds3, conditional_rendering, depth_clip_control,
        bc, astc_ldr;
} GfxhostDeviceCaps;

// (B2: gfxhost_caps(inst) with an ABI-clean GfxhostDeviceCaps, and the stats record API)

#ifdef __cplusplus
}
#endif
