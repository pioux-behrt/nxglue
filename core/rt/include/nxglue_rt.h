// nxglue runtime core (core/rt): the loader and the small Horizon kernel every port carried as its own copy.
// One archive, libnxglue_rt.a; it includes system headers, pthread and core/include only: no module header and no
// lifter header. The CPU is reached through NxrtCpuOps and the SVC register view, the host through NxrtHost.
// Contracts: core/rt/CONTRACTS.md (r1; the ABI is not frozen until v0.3.0: ports pin a commit).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "nxglue_abi.h"   // NXGLUE_ABI: the one library version (S2L F2) in every abi field of this header's structs
#define NXGLUE_RT_VERSION_STRING "0.3.0-rc.1"   // the framework version (top-level VERSION; tools/version_sync.sh)

// ---- results of the host-side API (not guest results)
typedef enum NxrtErr {
    NXRT_OK = 0,
    NXRT_E_ARG = 1,          // NULL, a wrong size, an abi that is not NXGLUE_ABI
    NXRT_E_STATE = 2,        // not initialised, initialised twice, called at the wrong time
    NXRT_E_UNSUPPORTED = 3,  // not built yet (32-bit modules), not on this host, or off in the profile (fibers)
    NXRT_E_NOMEM = 4,
    NXRT_E_IO = 5,           // a file is missing or unreadable
    NXRT_E_FORMAT = 6,       // a file is not what its name says
    NXRT_E_NOT_FOUND = 7,
} NxrtErr;

// ---- guest results (Horizon result codes, as the SVCs return them in x0)
#define NXRT_R_OK              0u
#define NXRT_R_OUT_OF_RESOURCE 0xD001u
#define NXRT_R_INVALID_ADDRESS 0xCC01u
#define NXRT_R_INVALID_HANDLE  0xE401u
#define NXRT_R_TIMEOUT         0xEA01u
#define NXRT_R_CANCELLED       0xEC01u
#define NXRT_R_INVALID_ENUM    0xF001u
#define NXRT_R_NOT_FOUND       0xF201u
#define NXRT_R_INVALID_STATE   0xFA01u

typedef struct NxrtThread NxrtThread;
typedef struct NxrtEvent NxrtEvent;
typedef struct NxrtShmem NxrtShmem;
typedef struct NxrtFiber NxrtFiber;

// ---- the guest address layout. Guest addresses are host addresses (identity map); the host reserves the window
// [guest_lo, guest_hi) before nxrt_init and hands over commit / reset_guest (NxrtHost).
typedef struct NxrtLayout {
    uint64_t guest_lo, guest_hi;
    uint64_t hle_base, hle_size;            // fake addresses of host-implemented functions (the host's dispatcher owns them)
    uint64_t tls_base, tls_size;            // 0x200 bytes per guest thread
    uint64_t hle_heap, hle_heap_size;       // guest-visible memory owned by host code (nxrt_hle_alloc)
    uint64_t alias_base, alias_size;        // MapMemory targets
    uint64_t stack_base, stack_size;
    uint64_t heap_base, heap_max;           // SetHeapSize
    uint32_t addr_bits, reserved0;          // the address space QueryMemory reports (39 or 32)
} NxrtLayout;
#define NXRT_LAYOUT_A64 { 0x7000000000ull, 0x7320000000ull, 0x7080000000ull, 0x0000100000ull, 0x7090000000ull, 0x0000100000ull, \
                          0x7092000000ull, 0x000E000000ull, 0x7100000000ull, 0x0100000000ull, 0x7200000000ull, 0x0040000000ull, \
                          0x7240000000ull, 0x00D0000000ull, 39, 0 }
#define NXRT_LAYOUT_A32 { 0x00200000ull, 0x100000000ull, 0x08000000ull, 0x00100000ull, 0x08200000ull, 0x00100000ull, \
                          0x08400000ull, 0x07C00000ull, 0xE0000000ull, 0x10000000ull, 0xF0000000ull, 0x0FF00000ull, \
                          0x10000000ull, 0xD0000000ull, 32, 0 }

// ---- profile: everything that differs between games is data here; the library holds no title id and no game name.
#define NXRT_BUILD_DEV 1u            // a version that does not run yet: known only with the DEV_VERSIONS knob
typedef struct NxrtBuildId {
    uint8_t id[8];                   // the first 8 bytes of main's build id (NSO header + 0x40)
    const char *version;             // "1.2.0"; what ports ask instead of a game enum
    uint32_t flags, tag;             // NXRT_BUILD_*; tag: the port's own number for this build
} NxrtBuildId;

#define NXRT_MODSPEC_OPTIONAL        1u   // not loaded when the file is missing
#define NXRT_MODSPEC_ONLY_IF_LIFTED  2u   // not loaded when the game code library has no such module (its imports bind to the host)
typedef struct NxrtModuleSpec { const char *name; uint64_t base; uint32_t flags, reserved0; } NxrtModuleSpec;

#define NXRT_F_CORE_GATES       0x01u   // one running thread per guest core, in priority order (the CORE_GATES knob can turn it off)
#define NXRT_F_FIBERS           0x02u   // host fibers (nxrt_fiber_*; off: they answer NXRT_E_UNSUPPORTED)
#define NXRT_F_RTLD_INTERPOSE   0x04u   // a module's own defined global names bind through the global lookup
#define NXRT_F_THREAD_REAP_OFF  0x08u   // debug: finished threads are not joined
#define NXRT_F_NO_PREEMPT_WORD  0x10u   // the CPU has no function-entry preemption: gates preempt at SVCs only

typedef struct NxrtGame {
    uint32_t size, abi;
    uint64_t title_id;                               // GetInfo 18, the mods folder name
    const NxrtBuildId *builds; uint32_t nbuilds;
    uint32_t guest_bits;                             // 64 | 32
    NxrtLayout layout;
    const NxrtModuleSpec *modules; uint32_t nmodules;   // load and lookup order (at most NXRT_MAX_MODULES)
    uint32_t entry_nargs;                            // 4 or 5 (the main thread's argument count)
    const char *entry_symbol;                        // NULL: the default names (nxrt_boot)
    uint32_t flags;                                  // NXRT_F_*
    uint32_t gate_cores, gate_give_up_ms;            // 0: 4, 250
    uint64_t host_stack_bytes, fiber_host_stack_bytes;   // 0: 256 MB, 1 MB (reserve, not commit; a fiber gets a guard page below)
    const char *gamelib_name, *gamelib_entry, *gamelib_id;
    uint64_t app_memory_bytes;                       // GetInfo 6 / 21; 0: 0xCD500000 (3.2 GB, as on hardware)
    const char *thread_name_prefix, *main_thread_name;   // host thread names; NULL: "g" (g<id>p<prio>c<core>), "g-main"
} NxrtGame;

// ---- the CPU boundary (CONTRACTS 2). The kernel never sees a CPU struct: SVCs get the register view, the rest goes
// through this table, filled by the port's binder. None of these is on a per-SVC path.
typedef struct NxrtThreadStart {
    uint64_t entry, sp, tls;
    uint64_t args[5];                // x0.. (r0.. for 32-bit guests)
    uint32_t nargs, reserved0;
} NxrtThreadStart;
typedef struct NxrtCtxInfo { uint64_t pc, lr, sp, fp; } NxrtCtxInfo;
// (r7) a guest context's registers as svcGetThreadContext3 reports them (AArch64 view; an A32 lifter fills x[0..15])
typedef struct NxrtCtxRegs {
    uint64_t x[31], sp, pc, tpidr;
    uint32_t pstate, fpcr, fpsr, reserved0;
    uint64_t v[64];                                                // v0-v31, low then high half
} NxrtCtxRegs;
typedef struct NxrtCpuOps {
    uint32_t size, abi;
    uint32_t ctx_size, ctx_align;                                  // bytes of one guest context
    void (*ctx_init)(void *ctx, const NxrtThreadStart *s, NxrtThread *owner);   // registers, sp, TLS; monitor cleared
    void (*ctx_run)(void *ctx, uint64_t entry);                    // returns when the guest function returns
    void (*ctx_inherit)(void *to, const void *from);               // fibers: the thread's state (TLS, owner, FP mode) into `to`
    // These two may be called with the kernel lock held (dumps) and must not call the library:
    void (*ctx_describe)(const void *ctx, NxrtCtxInfo *out);
    void (*ctx_print_chain)(const void *ctx);
    void (*thread_enter)(void);                                    // per host thread, before ctx_run
    void (*thread_leave)(void);
    uint64_t (*ctx_result)(const void *ctx);                       // (r3) x0 / r0 after ctx_run returned (fibers; NULL: 0)
    void (*preempt_changed)(void);                                 // (r6) after the kernel changed *preempt_word; may be called with
                                                                   // a kernel lock held: must not call the library (NULL: none)
    void (*ctx_regs)(const void *ctx, NxrtCtxRegs *out);           // (r7) the registers of a context stopped at a safe point
                                                                   // (GetThreadContext3); kernel lock held, must not call the
                                                                   // library (NULL: pc/lr/sp/fp from ctx_describe, the rest 0)
} NxrtCpuOps;

// ---- the host table. Every pointer may be NULL (the default is given). No library lock is held across any of
// them, except log (may be called with a lock held: it must not call the library).
typedef struct NxrtHost {
    uint32_t size, abi;
    void *ctx;
    void (*log)(void *ctx, const char *text);                      // one or more whole lines; default: stderr
    void (*fatal)(void *ctx, const char *text);                    // must not return; default: stderr + abort
    const char *(*env)(void *ctx, const char *suffix);             // a debug knob by its suffix ("NXGLUE_DEBUG_TEST:core_gates"); read at nxrt_init
    uint64_t (*now_ns)(void *ctx);                                 // monotonic; default: CLOCK_MONOTONIC
    void (*commit)(void *ctx, uint64_t addr, uint64_t size);       // make guest pages usable (zero-filled); default: nothing
    bool (*reset_guest)(void *ctx, uint64_t lo, uint64_t hi);      // wipe the guest window (reboot); default: true
    void (*thread_name)(void *ctx, const char *name);              // name the calling host thread
    void (*thread_class)(void *ctx, int prio);                     // a guest thread starts (big-core pinning)
    void (*quit)(void *ctx, const char *why);                      // end the process in order (the library never calls exit)
    bool (*quitting)(void *ctx);                                   // a quit sequence has started
    // loader: import binding (CONTRACTS 4). host_symbol: the fake address of a host implementation of `name`, 0 if none.
    // stub_symbol: make a logging stub for `name` and return its address.
    uint64_t (*host_symbol)(void *ctx, const char *name);
    uint64_t (*stub_symbol)(void *ctx, const char *name);
    bool (*module_lifted)(void *ctx, const char *name);            // default: the loaded game code library's module list
    bool (*resource_path)(void *ctx, const char *name, char *out, size_t cap);   // a file next to the executable
    // boot: the main thread's arguments (the port registers its start-up callbacks and writes their addresses)
    void (*entry_args)(void *ctx, uint32_t thread_handle, uint32_t nargs, uint64_t args[5]);
    void (*on_boot)(void *ctx, int stage);                         // NXRT_BOOT_*
    void (*on_thread_start)(void *ctx, NxrtThread *t);             // on the new host thread, before guest code
    // mods: which mods the user switched off (the port's settings file)
    bool (*mod_off)(void *ctx, const char *id);
    void (*mod_set_off)(void *ctx, const char *id, bool off);
    // guest memory for host code (nxrt_hle_alloc): a port whose lifter runtime already allocates from the HLE heap
    // gives its allocator here, so one allocator owns the region (zeroed, 16-aligned, given back by a reset only).
    // NULL: the library's own bump allocator over layout.hle_heap.
    void *(*hle_alloc)(void *ctx, uint64_t size);
} NxrtHost;
enum { NXRT_BOOT_BEFORE_LOAD = 1, NXRT_BOOT_LOADED = 2, NXRT_BOOT_KERNEL_READY = 3, NXRT_BOOT_MAIN_STARTED = 4 };

// ---- extension tables (CONTRACTS 9)
typedef void (*NxrtResetFn)(void);
typedef struct NxrtSvcOverride { uint32_t imm, reserved0; bool (*fn)(uint64_t *x, uint64_t pc); } NxrtSvcOverride;
// ---- IPC (CONTRACTS 7). The request and response keep the field order of the ports' IpcReq / IpcResp and of
// sys-host's SyshostReq / SyshostResp, with a size prefix, so a bridge copies them field by field.
#define NXRT_IPC_MAX_BUFS     8      // per descriptor kind (x, a, b, c)
#define NXRT_IPC_MAX_HANDLES  8      // copy and move handles, each
#define NXRT_IPC_MAX_OBJECTS  8      // new objects per response
#define NXRT_IPC_MAX_DATA     0x200  // response payload bytes
#define NXRT_IPC_DOMAIN_SLOTS 256    // object ids 1..255
typedef struct NxrtIpcBuf { uint64_t addr, size; } NxrtIpcBuf;
typedef struct NxrtIpcReq {
    uint32_t size, type, cmd;        // type: 4 request, 5 control, 2 close, 6 / 7 with context, 16+ TIPC (cmd = type - 16)
    const uint8_t *data;             // the payload after the SFCI header (TIPC: the raw words)
    uint32_t data_size;
    uint64_t pid;
    uint32_t copy_handles[NXRT_IPC_MAX_HANDLES], move_handles[NXRT_IPC_MAX_HANDLES];
    int ncopy, nmove;
    NxrtIpcBuf x[NXRT_IPC_MAX_BUFS], a[NXRT_IPC_MAX_BUFS], b[NXRT_IPC_MAX_BUFS], c[NXRT_IPC_MAX_BUFS];
    int nx, na, nb, nc;
    uint32_t domain_obj;             // 0: not a domain message
    uint32_t domain_in_objs[NXRT_IPC_MAX_OBJECTS];
    int ndomain_in;
} NxrtIpcReq;
typedef struct NxrtService NxrtService;
typedef struct NxrtIpcResp {
    uint32_t size, result;
    uint8_t data[NXRT_IPC_MAX_DATA];
    uint32_t data_size;
    uint32_t copy_handles[NXRT_IPC_MAX_HANDLES], move_handles[NXRT_IPC_MAX_HANDLES];
    int ncopy, nmove;
    NxrtService *objects[NXRT_IPC_MAX_OBJECTS];   // new objects (a move handle, or a domain object id)
    int nobjects;
} NxrtIpcResp;
typedef void (*NxrtServiceFn)(NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp);
typedef struct NxrtProvider NxrtProvider;
// One service object. The library allocates it (nxrt_service_new) and owns refs; the port owns state and on_close.
struct NxrtService {
    const char *name;
    NxrtServiceFn handler;
    void *state;
    int refs;                                 // sessions + domain slots holding it (library)
    void (*on_close)(NxrtService *s);         // the last of them closed: stop threads, free state (no library lock held)
    const NxrtProvider *provider;             // provider objects: who serves it, and its id there
    uint32_t object;
    uint32_t flags;                           // (library: who frees it)
};
typedef struct NxrtServiceDef { const char *name; NxrtServiceFn handler; } NxrtServiceDef;
// A source of service objects that is not a port table (the sys-host bridge). open: the provider's object id for a
// service name (0: not served here). request: answer one request on object s->object (new objects come back through
// nxrt_provider_object + nxrt_ipc_return_object). release: the last session or domain slot of an object closed.
// reset: a teardown, after the port's reset hooks (every object of the boot is gone). No library lock is held.
struct NxrtProvider {
    uint32_t size, abi;
    void *ctx;
    const char *name;                                             // the log tag
    uint32_t (*open)(void *ctx, const char *service);
    void (*request)(void *ctx, NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp);
    void (*release)(void *ctx, uint32_t object);
    void (*reset)(void *ctx);
};

typedef struct NxrtConfig {
    uint32_t size, abi;                              // NXGLUE_ABI the port was built against
    const NxrtGame *profile;
    const NxrtCpuOps *cpu;
    const NxrtHost *host;
    const char *data_root;                           // the game folder (exefs/, romfs/); nxrt_main boots from it
    volatile int *preempt_word;                      // bit 1 is set while a higher-priority thread waits for a core, or a stop is on; NULL: none
    const NxrtResetFn *resets; uint32_t nresets, reserved0;
    const NxrtSvcOverride *svc_overrides; uint32_t nsvc_overrides, reserved1;
    const NxrtServiceDef *services; uint32_t nservices, reserved2;
    void (*idle)(void);                              // called while a teardown waits for guest threads; NULL: nxglue_idle_pump (nxrt_main)
} NxrtConfig;

// ---- life cycle
const char *nxrt_version_string(void);
// TRANSITIONAL (lib-rename S2L F10): nxrt_init / nxrt_boot / nxrt_teardown are the older entry; core/port calls them
// for a port. Frozen (fixes only, no new callers); private after the last port wave. New port code uses core/port.
NxrtErr nxrt_init(const NxrtConfig *cfg);            // once; the tables are copied (strings and arrays must stay)
void nxrt_shutdown(void);                            // tests: no guest thread may be running
const NxrtGame *nxrt_game(void);
NxrtErr nxrt_boot(const char *root);                 // game code library, modules, kernel, main thread (returns at once)
void nxrt_teardown(void (*idle)(void));              // stop every guest thread, reset hooks, kernel reset, guest wipe
int nxrt_main(const NxrtConfig *cfg);                // for (;;) { boot; nxglue_run(); teardown; }: returns through quit only

// ---- loader (CONTRACTS 4)
#define NXRT_MAX_MODULES 8
typedef struct NxrtModule {
    uint32_t size, reserved0;
    const char *name;
    uint8_t build_id[8];
    uint64_t base, bytes;
    uint64_t text_off, text_size, ro_off, ro_size, data_off, data_size;
    uint64_t dynamic, init, fini, init_array, init_array_sz, fini_array, fini_array_sz;
    uint64_t symtab, strtab, nsyms;
} NxrtModule;
NxrtErr nxrt_load(const char *exefs_dir);
const NxrtModule *nxrt_modules(uint32_t *count);
const NxrtModule *nxrt_module(const char *name);     // NULL if that module is not loaded
uint64_t nxrt_symbol(const char *name);              // 0 if no loaded module defines it
const char *nxrt_symbol_at(uint64_t addr, uint64_t *offset);   // the function symbol at or before addr (NULL: none)
const NxrtBuildId *nxrt_peek_build(const char *nso_path);      // from the file's header alone (NULL: unknown)
const NxrtBuildId *nxrt_build(void);                 // the loaded main's (NULL: unknown)

// game code library (the generated shared library)
#define NXRT_GAMELIB_ABI 2
#define NXRT_GAMELIB_ABI_A32 3   // (guest_bits 32: addrs and count are uint32_t arrays; the struct layout is the same)
#define NXRT_GAMELIB_MAX_MODULES 4
typedef struct NxrtGamelibModule { const char *name; const uint64_t *addrs; const void *fns; const uint64_t *count; } NxrtGamelibModule;
typedef struct NxrtGamelibTables { uint32_t abi; const char *id; uint32_t nmodules; NxrtGamelibModule modules[NXRT_GAMELIB_MAX_MODULES]; } NxrtGamelibTables;
bool nxrt_gamelib_load(const char *game_dir, char *why, size_t why_size);
const NxrtGamelibTables *nxrt_gamelib_tables(void);
bool nxrt_gamelib_present(const char *game_dir);

// ---- SDK API rows (CONTRACTS 9, NXGLUE_RT_ABI 2): the -host libraries' rows for SDK functions they implement
// (their NxSdkRow tables, converted by the port's binder or core/rt/bridge: core sees no module header). A row is
// found by the FNV-1a 64 hash of its mangled name. The game code library's bind plan (written by tools/sdkbind into
// the generated thunks; exported as NXRT_SDK_PLAN_SYMBOL) names the rows it was generated with; nxrt_load binds each
// plan entry to its registered row and refuses to start when one is missing or its tier / sig differ. No plan
// (sdk_bind = off) = nothing changes.
typedef void (*NxrtSdkFn)(void);
typedef struct NxrtSdkRow {
    uint64_t name_hash;                // nxrt_sdk_hash(mangled name)
    const char *name;                  // the mangled name (logs only; may be NULL)
    const char *family;                // "util", "os.mutex" ...
    uint32_t tier, flags;              // 0 L0, 1 L1, 2 L2; flags: none yet
    const char *sig;                   // the row's sig string (nx_sdk_row.h grammar)
    NxrtSdkFn fn;
} NxrtSdkRow;
uint64_t nxrt_sdk_hash(const char *s);   // FNV-1a 64 of the bytes up to the NUL
// rows and env are kept (not copied): static storage. env is passed to every row's function (an NxSdkEnv *).
// At most 8 tables and 8192 rows in all; a name registered twice keeps the first (logged).
NxrtErr nxrt_sdk_register(const NxrtSdkRow *rows, uint32_t n, const void *env);
const NxrtSdkRow *nxrt_sdk_find(uint64_t name_hash, const void **env);   // NULL: no such row
void nxrt_sdk_clear(void);               // tests: forget every table and the bound plan

#define NXRT_SDK_PLAN_ABI 1
#define NXRT_SDK_PLAN_SYMBOL "nxglue_sdk_plan"
#define NXRT_SDK_DIFF 0x40000000       // NxrtSdkSlot.skip flag: mode F (low 16 bits: compare every Nth call; bits 16-29: synthetic inputs)
typedef struct NxrtSdkSlot {           // filled by nxrt_load; the generated thunk calls fn(env, args...)
    NxrtSdkFn fn;
    const void *env;
    int32_t skip;                      // 0: the row. 1: SDKBIND_SKIP=<family,...|all> (dual builds): the thunk runs the lifted body.
                                       // NXRT_SDK_DIFF | fuzz << 16 | every: SDKDIFF (mode F, dual builds): both sides, compared
    uint32_t twin;                     // 1: the generated thunk has the lifted twin (a dual build, sdkbind --keep); 0: a player build, SDKBIND_SKIP cannot skip it
} NxrtSdkSlot;
typedef struct NxrtSdkPlanEntry {
    uint64_t name_hash, sig_hash;      // nxrt_sdk_hash of the mangled name and of the sig
    uint32_t tier, variant;            // variant: the L2 layout variant index the plan chose (0 otherwise)
    const char *family;
} NxrtSdkPlanEntry;
typedef struct NxrtSdkPlan {
    uint32_t abi, n;                   // NXRT_SDK_PLAN_ABI; entries and slots have n elements
    const NxrtSdkPlanEntry *entries;
    NxrtSdkSlot *slots;
    const char *generator;             // "sdkbind <version>" (logs)
} NxrtSdkPlan;
// The bound plan (NULL: none), and the binding itself (nxrt_load calls it; public for tests and loaders).
const NxrtSdkPlan *nxrt_sdk_plan(void);
NxrtErr nxrt_sdk_bind(const NxrtSdkPlan *plan, char *why, size_t why_size);

// mods (folders in mods/ of the working directory; the title id comes from the profile)
#define NXRT_MODS_DIR "mods"   // (relative to the working directory)
typedef struct NxrtModInfo {
    char id[512];
    char name[256];
    bool on, romfs, code, applied;
    int files, replaced, added, shadowed, skipped;
} NxrtModInfo;
typedef struct NxrtModFile { char *rel, *host; uint64_t size; int mod; bool used; } NxrtModFile;
enum { NXRT_MOD_REPLACED, NXRT_MOD_ADDED, NXRT_MOD_SKIPPED };
int nxrt_mods_count(void);
const NxrtModInfo *nxrt_mods_get(int i);
void nxrt_mods_set_on(int i, bool on);
bool nxrt_mods_changed(void);
int nxrt_mods_applied(void);
bool nxrt_mods_dir_url(char *out, size_t cap);
int nxrt_mods_files(NxrtModFile **out);
NxrtModFile *nxrt_mods_find(NxrtModFile *v, int n, const char *rel);
void nxrt_mods_tally(int mod, int what);
void nxrt_mods_files_free(NxrtModFile *v, int n);

// ---- IPC calls for service code (any thread; CONTRACTS 7)
NxrtService *nxrt_service_new(const char *name, NxrtServiceFn fn, void *state);   // name is copied
NxrtService *nxrt_service_lookup(const char *name);  // the registry: the port's tables, the providers, the logging stub
void nxrt_ipc_return_object(NxrtIpcResp *resp, NxrtService *s);   // at most NXRT_IPC_MAX_OBJECTS (more: logged, dropped)
uint32_t nxrt_session_new(NxrtService *s);           // a session handle on s (0: the handle table is full)
NxrtErr nxrt_ipc_add_provider(const NxrtProvider *p);   // copied; kept for the process (at most 4)
NxrtService *nxrt_provider_object(const NxrtService *parent, uint32_t object, const char *name);   // a new object of parent's provider
static inline void nxrt_resp_size(NxrtIpcResp *resp, uint32_t n) { if (n > resp->data_size) resp->data_size = n; }
// Buffers may come as a pair (auto-select): whichever one is non-empty.
static inline NxrtIpcBuf *nxrt_ipc_out_buf(NxrtIpcReq *req, int i) {
    if (i < req->nb && req->b[i].size) return &req->b[i];
    if (i < req->nc && req->c[i].size) return &req->c[i];
    return i < req->nb ? &req->b[i] : i < req->nc ? &req->c[i] : NULL;
}
static inline NxrtIpcBuf *nxrt_ipc_in_buf(NxrtIpcReq *req, int i) {
    if (i < req->na && req->a[i].size) return &req->a[i];
    if (i < req->nx && req->x[i].size) return &req->x[i];
    return i < req->na ? &req->a[i] : i < req->nx ? &req->x[i] : NULL;
}
// The linker-section form of the port table (ELF): NXRT_SERVICE("name", fn) { ... } in any port file.
#if defined(__linux__) || defined(__FreeBSD__)
#define NXRT_SERVICE_SECTION "nxrt_services"
#elif defined(__APPLE__)
#define NXRT_SERVICE_SECTION "__DATA,__nxrt_svcs"
#else
#define NXRT_SERVICE_SECTION ".nxsvc$m"
#endif
// NX_SECTION_RETAIN_: clang (zig cc) links with --gc-sections and drops a section only __start_/__stop_ name; retain
// (SHF_GNU_RETAIN) keeps it. GCC + GNU ld never dropped them, and old binutils warn on retain: clang only.
#ifndef NX_SECTION_RETAIN_
#if defined(__clang__) && defined(__has_attribute)
#if __has_attribute(retain) && !defined(_WIN32)
#define NX_SECTION_RETAIN_ retain,
#endif
#endif
#ifndef NX_SECTION_RETAIN_
#define NX_SECTION_RETAIN_
#endif
#endif
#define NXRT_CAT2_(a, b) a##b
#define NXRT_CAT_(a, b) NXRT_CAT2_(a, b)
#define NXRT_SERVICE(sname, fn)                                                                     \
    static void fn(NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp);                             \
    __attribute__((used, NX_SECTION_RETAIN_ section(NXRT_SERVICE_SECTION))) static const NxrtServiceDef                \
        NXRT_CAT_(nxrt_svc_def_, __LINE__) = {sname, fn};                                           \
    static void fn(NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp)

// ---- host services for libraries built on the runtime (the bridge): the port's host table, through the library
void nxrt_host_log(const char *text);                // one or more whole lines
void nxrt_host_fatal(const char *text) __attribute__((noreturn));
void nxrt_host_thread_name(const char *name);        // name the calling host thread

// ---- kernel (CONTRACTS 5)
// The SVC entry: x[0..7] are the argument and result registers (64-bit Horizon ABI), read and written in place.
void nxrt_svc(uint64_t *x, uint32_t imm, uint64_t pc);
uint64_t nxrt_ticks(void);                           // the 19.2 MHz system tick
extern volatile int nxrt_unwind_flag;                // set while guest threads are being stopped
void nxrt_unwind_now(void);                          // a guest thread at a safe point while the flag is set: ends it
static inline void nxrt_unwind_point(void) { if (__builtin_expect(__atomic_load_n(&nxrt_unwind_flag, __ATOMIC_RELAXED), 0)) nxrt_unwind_now(); }
extern int nxrt_gates_on;                            // core gates in use (set by nxrt_init)
void nxrt_gate_reenter(void);                        // back in guest code after a host wait
void nxrt_preempt_point(void);                       // a function entry, loop back edge or SVC while the preempt word's bit 1 is set (a safe point)
void nxrt_block_begin(void);                         // a guest thread about to wait in host code (vsync, GPU, audio)
void nxrt_block_end(void);                           // (= nxrt_gate_reenter)
uint64_t nxrt_blocked_ns(void);                      // time the calling thread spent blocked in the kernel (frame pacing)
void nxrt_blocked_add(uint64_t ns);

NxrtThread *nxrt_thread_current(void);               // NULL on a thread that is not a guest thread
void *nxrt_current_ctx(void);                        // its CPU context (NULL likewise)
uint32_t nxrt_thread_handle(const NxrtThread *t);
uint64_t nxrt_thread_id(const NxrtThread *t);
uint64_t nxrt_thread_tls(const NxrtThread *t);
NxrtThread *nxrt_thread_by_arg(uint64_t arg0);       // the live thread created with this argument (NULL: none)
NxrtThread *nxrt_thread_by_tls_word(uint32_t off, uint64_t value);   // ... whose TLS block holds value at off
void nxrt_thread_set_name(NxrtThread *t, const char *name);   // the guest's own name for it (also the host thread's)
NxrtThread *nxrt_main_thread_create(uint64_t entry, uint64_t stack_size, int prio);
NxrtErr nxrt_main_thread_run(NxrtThread *t, const uint64_t *args, uint32_t nargs);

// Events, shared and transfer memory for host code. All lock inside; a pointer stays valid until its release call,
// also across a reboot (after which signal / clear do nothing: the object is dead).
NxrtEvent *nxrt_event_create(uint32_t *writable, uint32_t *readable);   // (either may be NULL: no handle of that kind)
void nxrt_event_signal(NxrtEvent *e);
void nxrt_event_clear(NxrtEvent *e);
bool nxrt_event_is_signaled(NxrtEvent *e);
void nxrt_event_release(NxrtEvent *e);
NxrtShmem *nxrt_shmem_create(uint64_t size, void (*on_map)(void *user, uint64_t guest_addr, uint64_t size), void *user, uint32_t *handle);
uint64_t nxrt_shmem_addr(NxrtShmem *s);              // where the guest mapped it (0: not mapped, or dead)
void nxrt_shmem_release(NxrtShmem *s);
bool nxrt_tmem_resolve(uint32_t handle, uint64_t *addr, uint64_t *size);
uint32_t nxrt_handle_close(uint32_t handle);         // a guest result

// memory
static inline void *nxrt_g2h(uint64_t guest_addr) { return (void *)(uintptr_t)guest_addr; }
void *nxrt_hle_alloc(uint64_t size);                 // zeroed guest-visible memory, 16-aligned; given back by a reset only
uint64_t nxrt_heap_size(void);                       // bytes from heap_base set by SetHeapSize
int nxrt_data_regions(uint64_t *addr, uint64_t *size, int max);   // writable guest data regions (memory scans)
void nxrt_set_system_resource_size(uint64_t bytes);  // GetInfo 16 (nxrt_boot reads it from main.npdm)

// reboot (nxrt_teardown does these in order)
bool nxrt_stop_threads(void (*idle)(void));          // false: a quit started meanwhile, the threads may still run
void nxrt_reset(void);                               // threads stopped: a fresh kernel
void nxrt_dump_threads(void);                        // every thread's wait state and call chain into the log

// fibers (CONTRACTS 10; profile flag NXRT_F_FIBERS, else every call answers NXRT_E_UNSUPPORTED / NULL). A fiber runs
// entry(arg) on the guest stack ending at stack_top and a host stack of its own; when entry returns, its result (x0)
// names the fiber to switch to by key (0: the thread's own context). key: the guest object (FiberType address).
NxrtErr nxrt_fiber_init(uint64_t key, uint64_t entry, uint64_t arg, uint64_t stack_top, NxrtFiber **out);   // (r3) again on a key: starts over
NxrtErr nxrt_fiber_create(uint64_t entry, uint64_t arg, uint64_t stack_top, NxrtFiber **out);   // nxrt_fiber_init with key 0
NxrtErr nxrt_fiber_switch(NxrtFiber *to);            // from a guest thread; NULL: back to the thread's own context
NxrtErr nxrt_fiber_destroy(NxrtFiber *f);            // not while it runs (NXRT_E_STATE)
NxrtFiber *nxrt_fiber_current(void);                 // NULL: the thread's own context (or no guest thread)
NxrtFiber *nxrt_fiber_find(uint64_t key);            // (r3) NULL: none (key 0 never matches)
uint64_t nxrt_fiber_key(const NxrtFiber *f);         // (r3)
bool nxrt_fiber_fault_note(uint64_t fault_addr);     // (r3) for the host's SIGSEGV/SIGBUS handler, async-signal-safe: an address in the running fiber's guard page writes "[fiber] host stack overflow ..." to stderr and answers true

// ---- the neutral kernel (CONTRACTS 15, NXGLUE_RT_ABI 8): what a second kernel personality (another console's SVC set,
// in its own library) builds on: its own handle-table objects, wait-N, guest threads from a start context, its own SVC
// table and gate values. The NX SVC table and every NX path are unchanged; nothing here runs unless a library calls it.
// Guest results are the NXRT_R_* codes (the personality maps them to its own).
//
// Object kinds. A library registers a kind once per process (kept across reboots; nxrt_shutdown forgets them) and makes
// objects of it: a zeroed payload of its own size behind a kernel object header, in the handle table like any NX
// object (references: handles + nxrt_kobj_get; CloseHandle, nxrt_handle_close and the reboot close handles). Every
// hook runs with the kernel lock held and must not call the library; obj is the payload.
//   ready(obj, t):   may t take obj now? NULL: the object's signaled flag. (A mutex its owner may take again.)
//   acquire(obj, t): a wait of t was satisfied by obj (wait-any: the object chosen; wait-all: each one); returns the
//                    new signaled flag (an auto-reset event: false; a semaphore: count left > 0). NULL: unchanged.
//   destroy(obj):    the last reference went: free what obj owns (not obj itself). Runs once. NULL: nothing.
#define NXRT_KOBJ_MAX_KINDS 16
typedef struct NxrtKobjKind {
    uint32_t size, abi;              // sizeof(NxrtKobjKind), NXGLUE_ABI
    const char *name;                // dumps and logs (kept, not copied)
    bool (*ready)(void *obj, NxrtThread *t);
    bool (*acquire)(void *obj, NxrtThread *t);
    void (*destroy)(void *obj);
} NxrtKobjKind;
NxrtErr nxrt_kobj_kind_register(const NxrtKobjKind *kind, uint32_t *id);   // copied; ids from 1; E_NOMEM: all 16 taken
void *nxrt_kobj_create(uint32_t kind, uint64_t bytes, uint32_t *handle);    // a new object with one handle (NULL: unknown
                                                                            // kind, no memory, the handle table is full)
NxrtErr nxrt_kobj_handle_new(void *obj, uint32_t *handle);                 // one more handle on it (DuplicateHandle, IPC)
void *nxrt_kobj_get(uint32_t handle, uint32_t kind);  // a referenced payload (NULL: not an object of that kind; 0: any kind)
void nxrt_kobj_put(void *obj);                        // ... given back (the last reference: destroy, then the free)
uint32_t nxrt_kobj_kind_of(uint32_t handle);          // the kind of a handle's object (0: none or not a library kind)
// fn(obj, arg) under the kernel lock (it must not call the library); its result is the new signaled flag, and true
// wakes the waiters. Answers that flag. (Signal, clear, release-n, an owner change: one atomic step against waits.)
bool nxrt_kobj_update(void *obj, bool (*fn)(void *obj, void *arg), void *arg);
void nxrt_kobj_signal(void *obj);                     // signaled = true, waiters woken
void nxrt_kobj_clear(void *obj);                      // signaled = false

// Wait-N on a guest thread (from inside an SVC handler: nxrt_svc takes the core gate back on its way out; elsewhere call
// nxrt_gate_reenter after it). Any handle: library kinds, threads (signaled when they end), NX events, sessions.
// Wait-any: OK with *index = the lowest ready one, acquired. NXRT_WAIT_ALL: OK once all are ready at the same time,
// each acquired in one step under the kernel lock (*index = -1). Timeouts and the zero-timeout poll back-off are the
// WaitSynchronization rules (CONTRACTS 5): timeout_ns 0 polls, < 0 waits for ever. TIMEOUT, CANCELLED
// (CancelSynchronization, or a stop), INVALID_HANDLE (*index = the bad one), OUT_OF_RESOURCE; INVALID_STATE: not a
// guest thread. count 0: wait-all answers OK at once, wait-any waits out the timeout.
#define NXRT_WAIT_ALL 1u
uint32_t nxrt_wait_handles(const uint32_t *handles, int32_t count, uint32_t flags, int64_t timeout_ns, int32_t *index);

// Guest threads from a start context (no NX register layout). core: 0..gate_cores-1 pins it to that core's gate, -2 the
// process's core (0), -1 none. The thread is created with one handle and starts on nxrt_guest_thread_start; it ends
// when its entry returns or it calls nxrt_guest_thread_exit; its object is signaled then. Lifetime as CreateThread's.
typedef struct NxrtThreadSpec {
    uint32_t size, reserved0;        // sizeof(NxrtThreadSpec)
    uint64_t entry, stack_top;       // the stack pointer is stack_top rounded down to 16
    uint64_t args[5];                // x0.. / r0..
    uint32_t nargs;                  // at most 5
    int32_t prio, core;
    uint32_t reserved1;
} NxrtThreadSpec;
typedef struct NxrtThreadInfo {
    uint32_t size, reserved0;
    uint64_t id, tls;
    int32_t prio, core;
    bool started, finished;
} NxrtThreadInfo;
NxrtErr nxrt_guest_thread_create(const NxrtThreadSpec *spec, uint32_t *handle);   // E_NOMEM: no TLS slot / handle / memory
uint32_t nxrt_guest_thread_start(uint32_t handle);    // a guest result (INVALID_STATE: started already)
void nxrt_guest_thread_exit(void) __attribute__((noreturn));   // on a guest thread
NxrtErr nxrt_guest_thread_info(uint32_t handle, NxrtThreadInfo *out);   // E_NOT_FOUND: not a thread handle
NxrtErr nxrt_guest_thread_set_prio(uint32_t handle, int32_t prio);      // (the gate order uses it from the next wait)
void nxrt_guest_sleep(int64_t ns);                    // SleepThread's rules: <= 0 yields; hands the core gate on

// The personality: its SVC table and its gate values, set once after nxrt_init and before the first guest thread
// (core/port: NxgluePort.kernel). fns[imm] gets the register view of nxrt_svc unchanged (x[0..7] in and out; a 32-bit
// guest's r0..r7); the kernel's own entry and exit duties (stop point, preemption, core gate) stay around it, and the
// port's NxrtConfig.svc_overrides are still consulted first. A NULL entry or imm >= nfns goes to unknown (NULL: fatal).
// gate_cores / gate_give_up_ms: 0 keeps the profile's (NxrtGame); gate_cores 1 = one gate (the appcore only), at most 8.
typedef void (*NxrtSvcFn)(uint64_t *x, uint32_t imm, uint64_t pc);
typedef struct NxrtPersonality {
    uint32_t size, abi;              // sizeof(NxrtPersonality), NXGLUE_ABI
    const char *name;                // log tag ("[kernel] personality <name>"; kept)
    const NxrtSvcFn *fns;            // the SVC table (kept, not copied)
    uint32_t nfns;                   // at most 256
    uint32_t gate_cores;
    NxrtSvcFn unknown;
    uint32_t gate_give_up_ms, reserved0;
} NxrtPersonality;
NxrtErr nxrt_personality_set(const NxrtPersonality *p);   // copied. E_STATE: not initialised, or a guest thread exists
const char *nxrt_personality_name(void);              // NULL: the NX kernel
typedef struct NxrtGateInfo { uint32_t size, cores, give_up_ms; bool on; } NxrtGateInfo;
void nxrt_gate_info(NxrtGateInfo *out);               // the values in force (profile, then personality)

typedef struct NxrtStats {
    uint32_t size, reserved0;
    uint64_t svcs;
    uint64_t threads_created, threads_reaped, threads_freed, threads_live;
    uint64_t gate_give_ups;          // a thread ran without its core gate after gate_give_up_ms (a smoke fails on > 0)
    uint64_t handles_live, regions, tls_slots_live, hle_heap_bytes;
    uint64_t perm_ignored;           // SetMemoryPermission calls on part of a region (accepted, not recorded)
    uint64_t dead_signals;           // signals on events that outlived their boot (ignored)
    uint64_t boots;
    uint64_t ipc_requests;           // SendSyncRequest(WithUserBuffer) calls
    uint64_t sessions_live;          // session objects (handles or clones)
    uint64_t ipc_stubbed;            // services answered by the logging stub (no implementation)
    uint64_t ipc_limit_errors;       // messages over a limit (descriptor or handle counts, domain full, response too large)
    uint64_t fibers_live;            // (r3) fibers made and not destroyed (a reboot frees them all)

} NxrtStats;
void nxrt_stats(NxrtStats *out);

#ifdef __cplusplus
}
#endif
