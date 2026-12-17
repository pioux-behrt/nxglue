// core/rt private declarations (kernel, loader, boot). Not installed; nothing here is ABI.
// Lock order (CONTRACTS 5): the kernel lock, then one gate lock; never the reverse. No host or CPU hook is called
// with either held, except log and the two dump ops (ctx_describe, ctx_print_chain).
// SPDX-License-Identifier: MIT
#pragma once
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include "nxplat_thread.h"   // (shared/plat: the OS primitives)
#include "nxplat_time.h"
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nxglue_rt.h"

// The jump back to thread_main's start point (reboot, ExitThread: thread.c, fiber.c). It must not unwind the frames
// it drops: they are lifted code (musttail chains) and host functions, and mingw-w64's longjmp walks them through the
// SEH unwind tables (plan 2.3). Windows therefore sets the point with no frame (_setjmp(buf, NULL)), which makes the
// CRT's longjmp restore the registers directly, with no unwind. (Not __builtin_setjmp: on Win64 the frame it gives
// back reads wrong locals; probe 12-15 under Wine.) POSIX: setjmp / longjmp.
#ifdef _WIN32
typedef jmp_buf nxrt_jmp_buf;
#define NXRT_SETJMP(b) _setjmp((b), NULL)
#define NXRT_LONGJMP(b) longjmp((b), 1)
#else
typedef jmp_buf nxrt_jmp_buf;
#define NXRT_SETJMP(b) setjmp(b)
#define NXRT_LONGJMP(b) longjmp((b), 1)
#endif

// The callee-saved host registers a stopped thread records (suspend.c CAPTURE): the general ones (10 slots), and on
// Win64 also xmm6-xmm15 (two words each), which that ABI keeps across calls too.
#if defined(_WIN32) && defined(__x86_64__)
#define NXRT_SAFE_REGS 28
#else
#define NXRT_SAFE_REGS 10
#endif

#define PSEUDO_THREAD  0xFFFF8000u
#define PSEUDO_PROCESS 0xFFFF8001u
#define WAITERS_BIT    0x40000000u
#define TLS_SLOT       0x200u
#define MAX_GATES      8

enum { KOBJ_THREAD = 1, KOBJ_EVENT, KOBJ_SESSION, KOBJ_SHMEM, KOBJ_TMEM, KOBJ_LIB };   // KOBJ_LIB: a library kind (kobj.c)
typedef enum { WAIT_NONE = 0, WAIT_MUTEX, WAIT_CONDVAR, WAIT_ARBITER } WaitKind;

// Every kernel object. refs = handles + host references + (threads) the thread list; freed at zero.
typedef struct KObject KObject;
struct KObject {
    uint32_t type;
    int32_t refs;
    bool signaled;
    bool dead;                       // host-owned and its boot is over: signals are ignored
    bool host_owned;                 // made by host code (nxrt_event_create, nxrt_shmem_create): on the host list
    bool hooked;                     // a library kind with a ready or acquire hook (kobj.c): waits ask it
    void (*destroy)(KObject *o);     // before the free (sessions; kernel lock held)
    KObject *hnext;
};
struct NxrtEvent { KObject obj; };
struct NxrtShmem {
    KObject obj;
    uint64_t size, guest_addr;
    void (*on_map)(void *user, uint64_t guest_addr, uint64_t size);
    void *user;
};
typedef struct { KObject obj; uint64_t addr, size; } KTransferMem;

typedef struct NxrtThread KThread;
struct NxrtThread {
    KObject obj;                     // signaled when the thread exits
    void *ctx;                       // the CPU context (NxrtCpuOps.ctx_size bytes)
    pthread_t host;                  // written by the thread itself under the kernel lock, before `finished` can be set
    bool host_valid;
    uint64_t entry, arg0, tlr, id, stack_top;
    uint32_t handle;
    int prio, core;
    uint64_t core_mask;              // (SetThreadCoreMask; 0: not set, all cores)
    bool cancel, in_sync_wait;
    uint32_t zpoll_n;                // consecutive zero-timeout waits that found nothing (this thread only; waitsync.c)
    uint64_t zpoll_ns;               // when the last of them returned
    // wait state (kernel lock)
    WaitKind wait_kind;
    uint64_t wait_addr, wait_mutex;
    uint32_t wait_tag, wait_result;
    uint64_t wait_seq;               // when it became a waiter of its current object (oldest first among equal priorities)
    KThread *wnext, *snext;
    const uint32_t *sync_handles; int32_t sync_count;
    pthread_cond_t cond;             // each thread sleeps on its own condition
    nxrt_jmp_buf unwind;             // thread_main's NXRT_SETJMP point (reboot, ExitThread)
    bool started, finished, joined, is_main;
    KThread *anext;                  // every thread of this boot (kernel lock)
    // core gate: the core this thread is pinned to (-1: any), the one it moves to at its next gate change
    int gate, gate_want;
    bool gate_held, gate_queued;
    uint64_t gate_ticket;
    KThread *gnext;
    bool named;                      // the guest gave it a name (kept over the default scheme)
    char name[32];
    // fibers (fiber.c; only this host thread writes these, except run_ctx which dumps read)
    void *run_ctx;                   // the context running now: ctx, or the fiber's (nxrt_current_ctx, dumps)
    NxrtFiber *fiber;                // the fiber this thread runs (NULL: its own context)
    void *fiber_base_sp;             // the thread's own host stack pointer while a fiber runs
    NxrtFiber *fiber_release;        // the fiber just left: marked not running once its registers are saved
    bool fiber_unwind;               // a fiber asked the thread's own context to unwind (ExitThread, reboot)
    bool fiber_from_base;            // (sanitizers) the switch that resumed us came from the thread's own context
    const void *fiber_base_lo;       // (ASan) the thread's own stack, learnt at its first switch away
    size_t fiber_base_len;
    void *fiber_base_tsan;           // (TSan) the thread's own fiber object
#ifdef _WIN32
    void *fiber_base_win;            // (Windows) the thread's own Win32 fiber, made at its first switch away
    bool fiber_base_ours;            // (Windows) ConvertThreadToFiber made it: undone when the thread ends
#endif
    // thread suspension (suspend.c): SetThreadActivity / GetThreadContext3 for stop-the-world collectors
    int suspend_req;                 // (atomic) paused by SetThreadActivity: stops at its next safe point
    int safe;                        // (atomic) stopped where a collector may read it: parked, or blocked in the kernel
    uintptr_t host_top;              // thread_main's frame: the top of this thread's host stack
    uintptr_t safe_sp;               // the host stack pointer when it became safe (the frames above it stay as they are)
    uint64_t safe_regs[NXRT_SAFE_REGS];   // the host's callee-saved registers then
    uint64_t harvest_at, harvest_n;  // guest words written for the collector (cleared at resume)
};

typedef struct NxrtKnobs {
    double tick_scale;
    bool no_reap, trace_svc, log_cores, dev_versions, ipc_strict;
    const char *thread_dump;
} NxrtKnobs;

typedef struct NxrtKernel {
    bool inited;
    NxrtConfig cfg;
    NxrtGame prof;
    NxrtCpuOps cpu;
    NxrtHost host;
    NxrtKnobs knob;
    volatile int *preempt_word;
    uint64_t system_resource_size;
    // counters (atomics: read by nxrt_stats without the lock)
    uint64_t n_svcs, n_created, n_reaped, n_freed, n_give_ups, n_perm_ignored, n_dead_signals, n_boots;
    uint64_t n_ipc, n_ipc_stubbed, n_ipc_limit;
    // the personality (kobj.c, nxrt_personality_set; CONTRACTS 15): pers_on = its SVC table replaces the NX one
    bool pers_on;
    NxrtPersonality pers;
} NxrtKernel;
extern NxrtKernel nxrt_k;
// The preempt word's bit 1 on or off (sequentially consistent), then NxrtCpuOps.preempt_changed if the word changed
// (CONTRACTS 2, r6: a lifter that keeps per-thread copies of the word refreshes them; any kernel lock may be held)
static inline void nxrt_preempt_bit(int on) {
    int old = on ? __atomic_fetch_or(nxrt_k.preempt_word, 2, __ATOMIC_SEQ_CST) : __atomic_fetch_and(nxrt_k.preempt_word, ~2, __ATOMIC_SEQ_CST);
    if (((old & 2) != 0) != (on != 0) && nxrt_k.cpu.preempt_changed) nxrt_k.cpu.preempt_changed();
}
#define LAY (nxrt_k.prof.layout)
#define COUNT(field) __atomic_add_fetch(&nxrt_k.field, 1, __ATOMIC_RELAXED)

// ---- rt.c
void nxrt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void nxrt_fatal(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));
uint64_t nxrt_now(void);
const char *nxrt_env(const char *suffix);
#define LOG(...) nxrt_log(__VA_ARGS__)
void nxrt_ident_log(void);   // src/ident.c: the run-ident line (once, at the first boot)
#define FATAL(...) nxrt_fatal(__VA_ARGS__)
#define U(v) ((unsigned long long)(v))

// ---- the kernel lock (handle.c). klock_depth: debug builds assert the lock order with it.
extern pthread_mutex_t nxrt_klock;
extern __thread int nxrt_klock_depth;
static inline void klock(void) { pthread_mutex_lock(&nxrt_klock); nxrt_klock_depth++; }
static inline void kunlock(void) { nxrt_klock_depth--; pthread_mutex_unlock(&nxrt_klock); }
#ifdef NXRT_DEBUG
#define KASSERT(c) do { if (!(c)) nxrt_fatal("core/rt assert: %s (%s:%d)\n", #c, __FILE__, __LINE__); } while (0)
#else
#define KASSERT(c) ((void)0)
#endif
extern __thread KThread *nxrt_cur;   // the calling guest thread (NULL on any other thread)

// ---- handle.c (all *_locked: the caller holds the kernel lock)
#define MAX_HANDLES 4096
uint32_t nxrt_handle_new_locked(KObject *o);          // 0: table full
KObject *nxrt_handle_get_locked(uint32_t h);          // NULL: not a handle
KObject *nxrt_handle_get_type_locked(uint32_t h, uint32_t type);
uint32_t nxrt_handle_close_locked(uint32_t h);
void nxrt_obj_ref_locked(KObject *o);
void nxrt_obj_unref_locked(KObject *o);
void nxrt_signal_locked(KObject *o);
void nxrt_handle_reset_locked(void);                  // reboot: close every handle, mark host objects dead
uint64_t nxrt_handles_live(void);
extern KThread *nxrt_syncwaiters;                     // threads in WaitSynchronization

// ---- time.c
void nxrt_cond_init(pthread_cond_t *cv);              // on the monotonic clock
void nxrt_deadline(struct timespec *ts, int64_t timeout_ns);
bool nxrt_kwait(int64_t timeout_ns, const struct timespec *ts);   // false on timeout; kernel lock held
extern __thread uint64_t nxrt_blocked;
extern pthread_cond_t nxrt_nothread_cond;
void nxrt_time_init(void);
static inline void nxrt_wake(KThread *t) { pthread_cond_signal(&t->cond); }

// ---- mem.c
void nxrt_region_add(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm);
void nxrt_region_remove(uint64_t addr);
void nxrt_query_memory(uint64_t addr, uint64_t out);
uint32_t nxrt_set_heap_size(uint64_t size);
uint32_t nxrt_set_memory_permission(uint64_t addr, uint64_t size, uint32_t perm);
void nxrt_map_physical(uint64_t addr, uint64_t size);
void nxrt_unmap_physical(uint64_t addr, uint64_t size);
uint64_t nxrt_tls_alloc_locked(void);                 // 0: the TLS region is full
void nxrt_tls_free_locked(uint64_t tlr);
void nxrt_mem_reset_locked(void);
uint64_t nxrt_mem_exc_page(void);
uint64_t nxrt_mem_regions(void), nxrt_mem_tls_live(void), nxrt_mem_hle_bytes(void);
extern pthread_mutex_t nxrt_memlock;                  // the region list (leaf lock: nothing is called under it)

// ---- thread.c
extern KThread *nxrt_threads;                         // every thread of this boot (kernel lock)
extern KThread *nxrt_waitlist;                        // threads blocked on a mutex, condvar key or arbiter address
extern uint64_t nxrt_wait_seq;                        // the last wait_seq handed out (sync.c, kernel lock)
// Wake order of every waiter set (mutex, condvar key, arbiter address), as on the console: the higher priority
// (lower number) first, then the thread that has waited longest (smaller wait_seq). True if a goes before b.
// Test variant NEWEST_FIRST (tests/variants.sh): priority only; the newest-first list scan then picks the most recent
// waiter of a tie, the order before 12-01.
static inline bool nxrt_wait_before(const KThread *a, const KThread *b) {
#ifdef NXRT_TEST_VARIANT_NEWEST_FIRST
    return a->prio < b->prio;
#else
    return a->prio < b->prio || (a->prio == b->prio && a->wait_seq < b->wait_seq);
#endif
}
KThread *nxrt_thread_new(uint64_t entry, const uint64_t *args, uint32_t nargs, uint64_t stack_top, int prio, int core);
uint32_t nxrt_thread_start(KThread *t);               // a guest result
void nxrt_thread_exit(void) __attribute__((noreturn));
void nxrt_threads_reap(void);
void nxrt_thread_maybe_free_locked(KThread *t);
void nxrt_thread_reset_locked(void);
void nxrt_thread_default_name(KThread *t);
bool nxrt_thread_listed_locked(const KThread *t);

// ---- fiber.c (CONTRACTS 10)
void nxrt_fiber_unwind_thread(void) __attribute__((noreturn));   // on a fiber: back to the thread's own stack, then unwind
void nxrt_fiber_reset_locked(void);                   // reboot (kernel lock held, threads stopped): every fiber goes
uint64_t nxrt_fibers_live(void);
#ifdef _WIN32
void nxrt_fiber_thread_end(KThread *t);               // thread_main's end (on its own stack): the thread stops being a fiber
uint64_t nxrt_os_stack_reserve(void);                 // winos.c: the calling thread's host stack reserve, bytes
#else
static inline void nxrt_fiber_thread_end(KThread *t) { (void)t; }
#endif

// ---- sched_gate.c

void nxrt_gate_init(void);
int nxrt_gate_for_core(int core);
void nxrt_gate_enter(KThread *t);
void nxrt_gate_leave(KThread *t);
uint32_t nxrt_zpoll_timeout(KThread *t);   // a zero-timeout wait found nothing: back off a polling loop, return TIMEOUT
void nxrt_zpoll_reset(KThread *t);
void nxrt_gate_sync(KThread *t);
void nxrt_gate_update_all(void);   // recompute the preempt bit (sched_gate.c)

// ---- suspend.c: thread suspension (SetThreadActivity, GetThreadContext3)
extern int nxrt_suspend_pending;                      // threads paused and not resumed (kernel lock): keeps bit 1 on
void nxrt_safe_enter(KThread *t);                     // about to block: record the host stack and registers (no lock taken)
void nxrt_safe_leave(KThread *t);                     // back from the block (no lock held): parks if paused meanwhile
void nxrt_safe_leave_locked(KThread *t);              // (kernel lock held)
void nxrt_suspend_point(KThread *t);                  // a safe point in guest code with suspend_req set (no lock held)
uint32_t nxrt_svc_set_thread_activity(uint32_t handle, uint32_t activity);
uint32_t nxrt_svc_get_thread_context3(uint64_t out, uint32_t handle);
void nxrt_suspend_counters(uint64_t out[3]);          // (tests) words harvested, words dropped, slow pauses
bool nxrt_region_of(uint64_t addr, uint32_t type, uint64_t *base, uint64_t *size);   // mem.c

// ---- sync.c, arbiter.c, waitsync.c
uint32_t nxrt_block_current(int64_t timeout_ns);      // kernel lock held
uint32_t nxrt_svc_arbitrate_lock(uint32_t owner, uint64_t addr, uint32_t tag);
uint32_t nxrt_svc_arbitrate_unlock(uint64_t addr);
uint32_t nxrt_svc_wait_process_wide_key(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout);
void nxrt_svc_signal_process_wide_key(uint64_t key, int32_t count);
uint32_t nxrt_svc_wait_for_address(uint64_t addr, uint32_t type, int32_t value, int64_t timeout);
uint32_t nxrt_svc_signal_to_address(uint64_t addr, uint32_t type, int32_t value, int32_t count);
uint32_t nxrt_svc_wait_synchronization(uint64_t handles_ptr, int32_t count, int64_t timeout, int32_t *index);
// the one wait loop (waitsync.c): WaitSynchronization (the guest's handle array, wait-any) and nxrt_wait_handles
uint32_t nxrt_wait_objects(const uint32_t *hs, int32_t count, bool wait_all, int64_t timeout, int32_t *index);
void nxrt_sleep_current(int64_t ns);                  // SleepThread (svc.c)

// ---- kobj.c: library kinds and the personality (CONTRACTS 15)
bool nxrt_kobj_ready_locked(KObject *o, KThread *t);  // a hooked object: its kind's ready (NULL: signaled)
void nxrt_kobj_acquire_locked(KObject *o, KThread *t);   // a wait took a hooked object: its kind's acquire
void nxrt_kobj_shutdown(void);                        // nxrt_shutdown: the kinds and the personality go
void nxrt_personality_svc(uint64_t *x, uint32_t imm, uint64_t pc);   // pers_on: the personality's table
static inline uint32_t *nxrt_u32p(uint64_t a) { return (uint32_t *)(uintptr_t)a; }

// ---- ipc (src/ipc). The kernel calls these with no kernel lock held and the core gate left (SendSyncRequest).
uint32_t nxrt_ipc_connect_named_port(const char *name);        // a handle, 0: no such port
uint32_t nxrt_ipc_handle_request(uint64_t msg_addr, uint64_t msg_size, uint32_t handle);   // a guest result
void nxrt_ipc_reset_locked(void);                              // reboot (kernel lock held): no hook is called
void nxrt_ipc_reset_done_locked(void);                         // (after the handle table reset)
void nxrt_ipc_drain(void);                                     // run the service releases queued under the lock
void nxrt_ipc_providers_reset(void);                           // teardown, after the reset hooks (no lock)
void nxrt_ipc_init(void);                                      // nxrt_init (knobs)
void nxrt_ipc_shutdown(void);                                  // nxrt_shutdown: the providers go
uint64_t nxrt_ipc_sessions_live(void);
extern volatile int nxrt_ipc_pending;                          // releases queued (a cheap test before nxrt_ipc_drain)

// ---- loader/gamelib.c, loader/sdk.c: the game code library's SDK bind plan (NULL: none, or no library)
const NxrtSdkPlan *nxrt_gamelib_sdk_plan(void);

// ---- trace.c: the SVC / IPC record (TRACE_SVC knob; CONTRACTS 11)
extern int nxrt_trace_on;                                      // a record file is open
void nxrt_trace_open(const char *path);
void nxrt_trace_close(void);
void nxrt_trace_svc(uint32_t imm, uint64_t pc, const uint64_t in[8], const uint64_t out[8]);
extern int nxrt_trace_sdk_records;                             // version-2 file: SDK records (S2 sets it from SDKREC)
void nxrt_trace_sdk(uint64_t name_hash, const char *sig, const uint64_t x[8], const uint64_t v[8], uint64_t result,
                    const void *in, uint32_t in_len, const void *out, uint32_t out_len);
void nxrt_trace_ipc(uint32_t handle, const char *name, uint32_t result, const void *req, uint32_t req_len, const void *resp, uint32_t resp_len);

// ---- dump.c
void nxrt_dump_start(void);

// ---- loader
void nxrt_loader_reset(void);                         // reboot: the modules were wiped
void nxrt_loader_shutdown(void);
void nxrt_gamelib_shutdown(void);
void nxrt_mods_shutdown(void);
NxrtModule *nxrt_loader_modules(uint32_t *count);     // (writable)
// One loaded image, whatever container it came from (nso.c today; an NRO reader would fill the same struct).
typedef struct NxrtImage {
    uint8_t *raw; size_t len;                         // the file
    uint32_t seg_file[3], seg_mem[3], seg_size[3], seg_csize[3];
    bool seg_lz4[3];
    uint32_t bss;
    uint8_t build_id[8];
} NxrtImage;
NxrtErr nxrt_nso_open(const char *path, NxrtImage *img);       // header only is checked; raw is malloc'ed
NxrtErr nxrt_image_place(const NxrtImage *img, const char *name, uint64_t base, NxrtModule *m);   // segments + MOD0 + dynamic
NxrtErr nxrt_elf64_scan(NxrtModule *m);               // the dynamic table: symtab, strtab, nsyms, init / fini
NxrtErr nxrt_elf64_relocate(NxrtModule *m);
NxrtErr nxrt_elf32_scan(NxrtModule *m);
NxrtErr nxrt_elf32_relocate(NxrtModule *m);
// shared by elf64.c and elf32.c (elf64.c): the binding order of one relocation's symbol, the counts, the log lines
typedef struct NxrtRelocState { bool symbolic; int interposed, stubs, nbound; int bound[NXRT_MAX_MODULES]; } NxrtRelocState;
uint64_t nxrt_elf_bind(const NxrtModule *m, const char *name, bool defined, unsigned bind, unsigned vis, uint64_t own, NxrtRelocState *st);
void nxrt_elf_bound(uint64_t s, bool defined, NxrtRelocState *st);
void nxrt_elf_reloc_report(const NxrtModule *m, const NxrtRelocState *st);
// symbol i of a loaded module (0 if undefined): the module's ELF class follows the profile's guest_bits
uint64_t nxrt_elf64_sym(const NxrtModule *m, uint64_t i, const char **name, bool *is_func);
uint64_t nxrt_elf32_sym(const NxrtModule *m, uint64_t i, const char **name, bool *is_func);
void nxrt_symbols_build(void);
void nxrt_symbols_free(void);
