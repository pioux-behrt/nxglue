// nxmod: the mod runtime surface (NXMOD_API 1). PROPOSED, modding API M0 (prop/nxmod/m0-header, 2026-11-19);
// M2b (prop/core-rt/nxmod-mem, 2026-12-01): bridge/nxmod.c implements the list, built-in mods, log, options,
// toasts, HUD lines, address expressions, guest memory read / write and polled watches. Hooks stay M4
// (nxmod_hook answers NXMOD_E_UNSUPPORTED). Design: docs/MODDING.md.
//
// Part of the bridge (layer rt-bridge, libnxglue_rt_bridge.a): it needs sys-host's mod list (syshost_mods.h) and the
// runtime's guest memory, modules and threads. gfx-host is reached only through NxmodHost, which the port's binder
// fills (toasts through the shared HostNoticeSink, HUD text, the menu page), so no module names another.
//
// Rules:
//  - a mod is data: RomFS files, aliases, options, and declared watches / HUD lines / hooks whose actions are
//    ours (a closed set). No native code from a mod. C callbacks come only from in-process code (the port, a
//    library, a built-in feature), registered through nxmod_register_builtin;
//  - the `mods` tier (profile [hos] mods = off | data | full, default data) and per-mod grants decide what runs:
//    mem_write, hooks and hook_override need tier full and the player's grant (default denied);
//  - nothing a mod does aborts the game: a failing mod is switched off for the session (one toast, one log line);
//  - guest memory is checked against the runtime's region list before every access: these calls never fault;
//    code regions are never written (code patches stay shelved, 11-15).
// Threads: nxmod_init / nxmod_frame / registration on the port's main thread; memory, option, toast and HUD calls
// from any thread; hook callbacks run on the guest thread that made the call (see NxmodHookFn).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- versions. NXMOD_API: what a mod manifest's `api = N` is checked against (a newer N refuses the mod with
// status API_TOO_NEW) and what in-process callers build against. A minor step only adds calls, statuses, actions or
// fields at a struct's end (read by size); anything else is NXMOD_API 2.
#define NXMOD_API        1u
#define NXMOD_API_OLDEST 1u

// ---- results
#define NXMOD_OK              0
#define NXMOD_E_ARG          -1   // NULL, a wrong size, a bad expression or key
#define NXMOD_E_PERM         -2   // tier too low or permission not granted
#define NXMOD_E_RANGE        -3   // not inside one mapped guest region (or not writable, or a code region, for writes)
#define NXMOD_E_STATE        -4   // before nxmod_init, after shutdown, or from inside a hook where not allowed
#define NXMOD_E_FULL         -5   // a limit below was reached
#define NXMOD_E_REGEN        -6   // the hook address is not in the lifted hook table (rebuild the game code)
#define NXMOD_E_BUILD        -7   // the mod's build id is not the running main's
#define NXMOD_E_UNSUPPORTED  -8   // a reserved slot (texture, shader) or not on this host

// ---- limits (CONTRACTS core/rt 12)
#define NXMOD_WATCHES       64u
#define NXMOD_WATCH_BYTES   65536u   // all watches together
#define NXMOD_HUD_LINES     8u       // on the mod HUD layer
#define NXMOD_HOOKS         256u     // registered hooks in all
#define NXMOD_HOOK_DEPTH    8u       // nested hooked calls on one thread; deeper calls run unhooked (counted)
#define NXMOD_EXPR_STEPS    4u       // pointer steps in an address expression

// ---- tiers and permissions
#define NXMOD_TIER_OFF   0u
#define NXMOD_TIER_DATA  1u
#define NXMOD_TIER_FULL  2u
#define NXMOD_PERM_MEM_WRITE     0x1u
#define NXMOD_PERM_HOOKS         0x2u
#define NXMOD_PERM_HOOK_OVERRIDE 0x4u

// ---- mod status (closed set; the same values as SYSHOST_MOD_ST_*)
#define NXMOD_ST_OK            0u
#define NXMOD_ST_OFF           1u
#define NXMOD_ST_OTHER_GAME    2u
#define NXMOD_ST_WRONG_BUILD   3u
#define NXMOD_ST_API_TOO_NEW   4u
#define NXMOD_ST_BAD_MANIFEST  5u
#define NXMOD_ST_MISSING_DEP   6u
#define NXMOD_ST_MOD_CONFLICT  7u
#define NXMOD_ST_NEEDS_TIER    8u
#define NXMOD_ST_NEEDS_GRANT   9u   // the data parts load; the rest waits for the grant
#define NXMOD_ST_NEEDS_REGEN  10u   // hooks outside the lifted set; the rest loads
#define NXMOD_ST_CODE_ONLY    11u
#define NXMOD_ST_TOO_BIG      12u
#define NXMOD_ST_UNSAFE_PATH  13u
#define NXMOD_ST_FAILED       14u   // switched off at run time this session (why says why)

typedef struct NxmodMod NxmodMod;     // one mod: from the scan, or built in
typedef struct NxmodCall NxmodCall;   // a guest call in progress (hook callbacks only)

typedef struct NxmodInfo {
    uint32_t size;                    // sizeof(NxmodInfo)
    uint32_t status;                  // NXMOD_ST_*
    const char *id, *name, *version, *authors, *description;  // authors: comma-joined
    const char *why;                  // status detail ("mod.toml line 7: bad value for build"); "" when OK
    uint32_t perms_wanted, perms_granted;   // NXMOD_PERM_*
    uint32_t builtin;                 // 1: registered by in-process code
    uint32_t files, replaced, added, shadowed, aliases;   // this start's RomFS counts (sys-host)
    uint32_t watches, hud_lines, hooks, reserved0;
    const void *reserved[4];          // 0.3.x (texture, shader counts)
} NxmodInfo;

// ---- what the port's binder hands in (gfx-host through the port, never linked by the bridge)
typedef struct NxmodHost {
    uint32_t size, abi;               // sizeof(NxmodHost), NXMOD_API
    void *ctx;
    // a toast (key "mod.<id>", at most 47 bytes; text at most 56 shown; ms 0: the sink's default). The binder posts
    // it to gfx-host's HostNoticeSink (host_notice.h v1, HOSTNOTICE_INFO; the sink rate-limits per key) and returns
    // 0 shown / queued, 1 suppressed. Any thread, never blocks. NULL: toasts go to the log only.
    int (*toast)(void *ctx, const char *key, const char *text, uint32_t ms);
    // a text line on the mod HUD layer (line < NXMOD_HUD_LINES; text NULL clears it). NULL: HUD lines are logged once.
    int (*hud_text)(void *ctx, uint32_t line, const char *text, uint32_t anchor);
    void (*log)(void *ctx, const char *line);   // NULL: stderr
    const void *reserved[4];          // 0.3.x: texture / shader services
} NxmodHost;

typedef struct NxmodConfig {
    uint32_t size, abi;               // sizeof(NxmodConfig), NXMOD_API
    const NxmodHost *host;
    struct SyshostMods *mods;         // syshost_mods_scan's list (kept, not copied); NULL: no data mods
    const char *hook_manifest_hash;   // the hash the lifted game code was built with (NULL: no hook table)
    uint32_t features;                // NXMOD_F_*: what the port's profile switched on, OR-ed with sys-host's reading
                                      // of the same profile values (syshost_mods_features) when mods is set
    uint32_t reserved0;
} NxmodConfig;
// Profile values, all OFF by default (framework CONTRACTS s5):
#define NXMOD_F_MEM_WATCH 0x1u        // [hos] mod_mem_watch: watches and HUD values (polled in nxmod_frame). Off:
                                      // nxmod_mem_watch answers NXMOD_E_UNSUPPORTED, [[watch]] / [[hud]] are skipped
                                      // (one log line per mod) and nxmod_frame returns at once.
#define NXMOD_F_HOOKS     0x2u        // [hos] mod_hooks: the hook registry (M4; until then hooks are unsupported)

// After nxrt_load (modules placed, build ids known): binds each mod's build id, address expressions and hooks.
// Returns NXMOD_OK even when mods fail (their status says why); NXMOD_E_ARG / NXMOD_E_STATE otherwise.
int  nxmod_init(const NxmodConfig *cfg);
void nxmod_shutdown(void);
// Once a frame from the port's loop (main thread): polls the watches, refreshes HUD lines, runs deferred
// registrations. Cost: a compare of at most NXMOD_WATCH_BYTES.
void nxmod_frame(void);
uint32_t nxmod_api(void);             // NXMOD_API of the built library
uint32_t nxmod_tier(void);            // NXMOD_TIER_* in effect

// ---- the list (load order: index 0 wins RomFS conflicts)
uint32_t nxmod_count(void);
NxmodMod *nxmod_at(uint32_t i);
NxmodMod *nxmod_find(const char *id);
int nxmod_info(const NxmodMod *m, NxmodInfo *out);   // out->size set by the caller

// ---- built-in mods: in-process features that want the mod namespace, permissions and Mods page row
typedef struct NxmodBuiltin {
    uint32_t size;                    // sizeof(NxmodBuiltin)
    uint32_t perms;                   // NXMOD_PERM_* it uses (trusted: granted, but the player may turn it off)
    const char *id, *name, *version, *description;
    const char *build;                // main build id prefix it was written for (NULL: no addresses used)
} NxmodBuiltin;
NxmodMod *nxmod_register_builtin(const NxmodBuiltin *b);   // NULL: bad spec, id taken, or turned off by the player
int nxmod_enabled(const NxmodMod *m);                       // 1 on, 0 off or failed

// ---- log, options (mod.<id>.<key>), notices
void nxmod_log(NxmodMod *m, const char *fmt, ...);          // "[mod <id>] ..." one line
void nxmod_logv(NxmodMod *m, const char *fmt, va_list ap);
int  nxmod_option_get(NxmodMod *m, const char *key, char *buf, size_t n);   // NXMOD_E_ARG: no such option
int  nxmod_option_set(NxmodMod *m, const char *key, const char *value);     // saved in the state file
int  nxmod_toast(NxmodMod *m, const char *text, uint32_t ms);              // HOSTNOTICE_INFO, key "mod.<id>"
int  nxmod_hud_text(NxmodMod *m, uint32_t line, const char *text, uint32_t anchor);   // anchor: GFXHOST_HUD_ANCHOR_*

// ---- guest memory (identity map; every range checked against the runtime's region list)
// "<module>+0x<hex>" with module main | rtld | subsdk0..9 | sdk, then up to NXMOD_EXPR_STEPS "->+0x<hex>" steps
// (read a guest pointer, 8 bytes on A64 guests and 4 on A32 / ILP32, then add). Absolute numbers are refused.
int nxmod_addr(NxmodMod *m, const char *expr, uint64_t *addr);
int nxmod_mem_read(NxmodMod *m, uint64_t addr, void *dst, size_t n);
int nxmod_mem_write(NxmodMod *m, uint64_t addr, const void *src, size_t n);   // NXMOD_PERM_MEM_WRITE; never code
// Poll-based: fn runs from nxmod_frame on the main thread when the n bytes at addr differ from the last poll
// (old and now are the two copies). A range that unmaps drops the watch (one log line).
typedef void (*NxmodWatchFn)(NxmodMod *m, uint64_t addr, const void *old, const void *now, uint32_t n, void *ctx);
int nxmod_mem_watch(NxmodMod *m, uint64_t addr, uint32_t n, NxmodWatchFn fn, void *ctx, uint32_t *id);
int nxmod_mem_unwatch(NxmodMod *m, uint32_t id);

// ---- hooks (narrow; dispatch lands at M4). Only functions in the lifted hook table can be hooked: the per-user
// hook manifest (profile [lifter] mod_hooks) lists them and the lifter gives each an entry/exit stub that is one
// byte load when nothing is armed. Anything else: NXMOD_E_REGEN.
#define NXMOD_HOOK_BEFORE    1u
#define NXMOD_HOOK_AFTER     2u
#define NXMOD_HOOK_F_OVERRIDE 0x1u    // a before hook may skip the function (NXMOD_PERM_HOOK_OVERRIDE)
#define NXMOD_HOOK_CONTINUE  0u
#define NXMOD_HOOK_SKIP      1u       // before hooks with F_OVERRIDE only: skip the body; set the return first
// Runs on the guest thread inside the hooked function's stub: no blocking, no guest calls, no (un)registration
// (queued to the next nxmod_frame). Before hooks: high priority first, then load order; the first SKIP stops the
// other before hooks. After hooks run always (also after a skip, seeing the forced return value).
typedef uint32_t (*NxmodHookFn)(NxmodMod *m, NxmodCall *call, void *ctx);
typedef struct NxmodHookSpec {
    uint32_t size;                    // sizeof(NxmodHookSpec)
    uint32_t when;                    // NXMOD_HOOK_BEFORE | NXMOD_HOOK_AFTER
    const char *at;                   // address expression of the function entry (no pointer steps)
    int32_t priority;
    uint32_t flags;                   // NXMOD_HOOK_F_*
    NxmodHookFn fn;
    void *ctx;
} NxmodHookSpec;
// M2b: both answer NXMOD_E_UNSUPPORTED (the registry lands with the M4 pilot: hook slot table + lifter manifest)
int nxmod_hook(NxmodMod *m, const NxmodHookSpec *s, uint32_t *id);   // NXMOD_PERM_HOOKS
int nxmod_unhook(NxmodMod *m, uint32_t id);
// The call's registers as the guest ABI has them (A64: x0..x7, return x0; A32: r0..r3, return r0).
uint64_t nxmod_call_arg(const NxmodCall *c, uint32_t i);
void     nxmod_call_set_arg(NxmodCall *c, uint32_t i, uint64_t v);   // before hooks with F_OVERRIDE only
uint64_t nxmod_call_ret(const NxmodCall *c);                         // after hooks
void     nxmod_call_set_ret(NxmodCall *c, uint64_t v);               // F_OVERRIDE only
uint64_t nxmod_call_return_address(const NxmodCall *c);
uint32_t nxmod_call_thread(const NxmodCall *c);                      // the guest thread id

// ---- reserved for 0.3.x (declared so they exist at NXMOD_API 1; return NXMOD_E_UNSUPPORTED until then)
int nxmod_texture_reserved(NxmodMod *m, const void *spec);   // M5: dump / replace by census key
int nxmod_shader_reserved(NxmodMod *m, const void *spec);    // M6: override by guest shader hash

#ifdef __cplusplus
}
#endif
