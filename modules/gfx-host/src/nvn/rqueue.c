// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/rqueue.c (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// The render thread: see rqueue.h.
//
// The game's GPU thread records command lists and submits them; translating them into Metal / Vulkan work took
// milliseconds of that thread's frame. Now nvnQueueSubmitCommands queues the list and returns, and this thread
// translates and submits it. Everything the translation reads (command memory, constant and vertex buffers,
// textures, descriptor pools) is memory the Switch GPU would read while executing the list, which the game keeps
// intact until the fence after it signals: a fence here means "translated and submitted" (rq_wait_item) and then
// "executed" (the backend's own wait on the submission that item ended with), so the game's memory discipline
// holds as it did. The present, the texture destruction (recorded lists hold host NvnTexture pointers) and movie
// frame uploads are queued too, so they keep their order against the lists.
//
// Back-pressure: a present waits until the previous present is done (the thread then always holds about a frame
// of work; latency stays one frame), and the queue has a fixed size. Waits by guest threads give up while the
// kernel stops them for a reboot (gfxhost__unwinding()), as kernel waits do.
//
// Hang dump: part of runtime/kernel.c's "[hang]" watch (the port's HANG_DUMP=<seconds>, default 30, 0 = off; this side
// armed at the game's GPU device setup, render thread on or off): when no frame was presented twice that long after
// the device setup, presenting stops for that long, or a wait noted with rq_watch() lasts that long, the dump adds
// the queue (counts, the last items, the one running and for how long) and what each noted thread waits on to the
// guest threads' kernel waits - so a hang explains itself.
#include "rqueue.h"
#include "ring_stats.h"

#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "host.h"  // (gfx-host host services)
#include "hud_sys.h"

__thread uint64_t g_rq_wait_ns;
__thread uint64_t g_rq_lock_ns;
__thread uint64_t g_present_ns, g_hooks_ns;  // (the backends' backend_present)

enum { IT_EXEC, IT_PRESENT, IT_DESTROY, IT_UPLOAD, IT_FLUSH };
static const char *const kind_name[] = {"exec", "present", "destroy", "upload", "flush"};
typedef struct {
    int kind;
    uint64_t handle;  // EXEC
    NvnTexture *tex;  // PRESENT / DESTROY / UPLOAD
    uint64_t frame;   // PRESENT
    bool advance;     // PRESENT: a new frame (false: the last one again, backend_represent)
    int up_kind;      // UPLOAD
    void *data;
    uint32_t w, h, stride, uv_off;
} Item;

// Items queued at most: NXGLUE_DEBUG_TUNE=rq_items (a profile value; a power of two, 64 .. RQ_HIST, default 1024), set once at
// the start; a size other than the default is allocated then (never resized). At most RQ_HIST: a fence finds its
// item's submission in gpu_seq_of while the item is among the last RQ_HIST.
#define RQ_ITEMS_DEFAULT 1024
#define RQ_HIST 4096
static Item items_default[RQ_ITEMS_DEFAULT];
static Item *items = items_default;
static uint64_t rq_cap = RQ_ITEMS_DEFAULT, rq_mask = RQ_ITEMS_DEFAULT - 1;
static uint64_t gpu_seq_of[RQ_HIST];  // per item number: the backend submission it ended with
static uint8_t kind_of[RQ_HIST];      // (hang dump) per item number: its kind
static uint64_t enq_ns[RQ_HIST], done_ns[RQ_HIST];  // (NXGLUE_DEBUG_LOG=log_pace fence stats) per item: queued, translated
static uint64_t q_enq, q_done, q_cur;  // items queued / finished / in progress (0: none)
static int presents_pending;
static uint64_t last_present_q;  // (NXGLUE_DEBUG_LOG=log_pace fence stats) the latest present's item
extern __thread uint64_t rq_fence_q;
uint64_t rq_trace_t0;  // (debug: NXGLUE_DEBUG_TRACE=rq_trace's time base)
static uint64_t exec_frame;  // (the render thread) the frame whose lists it runs now: see rq_frame
static _Atomic uint64_t presents_done, cur_since;  // (hang dump) presents the thread finished; when q_cur started
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv_work = PTHREAD_COND_INITIALIZER, cv_done = PTHREAD_COND_INITIALIZER;
static pthread_t thread;
static _Atomic bool started;
static _Atomic int on = -1;
static _Atomic bool stopping, parked;  // (quitting: rq_stop) the thread is to stop / has stopped between items
static bool leave;                     // (gfxhost__rq_join, an owned core only: under lock) the parked thread returns
static bool hosted, returned;          // (an owner's thread runs run(), D19) under lock: run() has returned
int (*gfxhost__core_render_host)(void *(*fn)(void *), pthread_t *th);
// Manual frames (an owned core under GFXHOST_TEST_MANUAL_RENDER, gfxhost__core_manual_render): the
// queue is on but no thread runs it. gfxhost__rq_run_frames runs items on the calling thread up to the n-th present;
// a wait that needs a queued item runs everything up to it inline (CONTRACTS §4: no deadlock in manual mode), a
// present behind it included. One runner at a time (manual_mu); in_manual marks the runner's thread.
bool gfxhost__core_manual_render;
static bool manual;
static pthread_mutex_t manual_mu = PTHREAD_MUTEX_INITIALIZER;
static __thread bool in_manual;
static uint32_t manual_run(uint64_t upto, uint32_t max_presents);

static void *run(void *arg);
static void exec_item(uint64_t q, Item it);
static _Atomic uint64_t render_cpu_ns;
uint64_t rq_render_cpu_ns(void) { return atomic_load_explicit(&render_cpu_ns, memory_order_relaxed); }

// Started once, by whichever thread asks first: the game's threads get here concurrently at boot (the GPU thread's
// first submit or fence, a loader thread's texture finalize, the movie thread's frame), and two callers each starting
// a render thread had two threads running the same items at the same time.
static pthread_once_t once = PTHREAD_ONCE_INIT;
static void size_items(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:rq_items");
    long n = e ? atol(e) : 0;
    if (n <= 0 || n == RQ_ITEMS_DEFAULT) return;
    uint64_t cap = 64;
    while (cap < (uint64_t)n && cap < RQ_HIST) cap <<= 1;  // (rounded up to a power of two, RQ_HIST at most)
    Item *p = cap == RQ_ITEMS_DEFAULT ? items_default : calloc(cap, sizeof *p);
    if (!p) { LOG("[rq] NXGLUE_DEBUG_TUNE=rq_items=%ld: no memory, %d items\n", n, RQ_ITEMS_DEFAULT); return; }
    items = p, rq_cap = cap, rq_mask = cap - 1;
    LOG("[rq] queue: %llu items (NXGLUE_DEBUG_TUNE=rq_items)\n", (unsigned long long)cap);
}
static void start(void) {
    uint64_t asker = gfxhost__current_thread_id();
    size_items();  // (before any item is queued: every enqueue comes after rq_on's start)
    gfxhost__ring_cap(GFXHOST_RING_RQ, rq_cap);
    if (gfxhost__getenv("NXGLUE_DEBUG_TEST:rq_start_delay_ms")) usleep((unsigned)atoi(gfxhost__getenv("NXGLUE_DEBUG_TEST:rq_start_delay_ms")) * 1000u);  // (test: the race)
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:render_thread");
    int want = !e || atoi(e) != 0;
    if (gfxhost__core_owned && gfxhost__core_manual_render) manual = true, want = 1;  // (D16: queued, no thread)
    if (want && !manual && gfxhost__core_owned && gfxhost__core_render_host && gfxhost__core_render_host(run, &thread) == 0) {
        hosted = true;  // (D19: the owner's RENDER thread runs the loop; it was placed by the owner)
        atomic_store(&started, true);
    } else if (want && !manual) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 16 << 20);
        rq_watch("starting the render thread", 0);
        int r = pthread_create(&thread, &attr, run, NULL);
        rq_watch(NULL, 0);
        if (r != 0) {
            LOG("[rq] cannot start the render thread: running on the game thread\n");
            want = 0;
        } else {
            atomic_store(&started, true);
        }
        pthread_attr_destroy(&attr);
    }
    LOG("[rq] render thread %s (first asked by guest thread %llu)\n", manual ? "manual (frames run by the test)" : hosted ? "on (the owner's)" : want ? "on" : "off",
        (unsigned long long)asker);
    atomic_store(&on, want);
    rq_hang_watch_start();
}
bool rq_on(void) {
    int v = atomic_load_explicit(&on, memory_order_acquire);
    if (__builtin_expect(v < 0, 0)) {
        static _Atomic int askers;
        int n = atomic_fetch_add(&askers, 1);
        pthread_once(&once, start);
        if (n == 1)
            LOG("[rq] guest thread %llu asked too while the render thread was being started (started once)\n",
                (unsigned long long)gfxhost__current_thread_id());
        v = atomic_load(&on);
    }
    return v > 0;
}

// ---- what threads wait on (the hang dump's view)
#define NWATCH 48
typedef struct {
    _Atomic(const char *) what;  // NULL: not waiting
    _Atomic uint64_t since, arg;
    char name[24];
} Watch;
static Watch watches[NWATCH];
static _Atomic int nwatch;
static __thread Watch *my_watch;
static __thread bool my_watch_full, is_render;

static Watch *watch_self(void) {
    if (my_watch || my_watch_full) return my_watch;
    int i = atomic_fetch_add(&nwatch, 1);
    if (i >= NWATCH) { my_watch_full = true; return NULL; }
    Watch *w = &watches[i];
    uint64_t kt = gfxhost__current_thread_id();
    if (is_render) snprintf(w->name, sizeof w->name, "render thread");
    else if (kt) snprintf(w->name, sizeof w->name, "guest thread %llu", (unsigned long long)kt);
    else snprintf(w->name, sizeof w->name, "host thread #%d", i);
    my_watch = w;
    return w;
}

static _Atomic(const char *) r_longest_what;  // the render thread's longest watched wait since the last ask (slowframe.c)
static _Atomic uint64_t r_longest_ns;
uint64_t rq_render_longest(const char **what) {
    *what = atomic_exchange(&r_longest_what, NULL);
    return atomic_exchange(&r_longest_ns, 0);
}
void rq_watch(const char *what, uint64_t arg) {
    Watch *w = watch_self();
    if (!w) return;
    if (!what && is_render) {  // (a section ends: the longest one is what a slow frame reports)
        const char *was = atomic_load_explicit(&w->what, memory_order_relaxed);
        uint64_t dur = gfxhost__now_ns() - atomic_load_explicit(&w->since, memory_order_relaxed);
        if (was && dur > atomic_load_explicit(&r_longest_ns, memory_order_relaxed)) {
            atomic_store_explicit(&r_longest_ns, dur, memory_order_relaxed);
            atomic_store_explicit(&r_longest_what, was, memory_order_relaxed);
        }
    }
    if (what) {
        atomic_store_explicit(&w->arg, arg, memory_order_relaxed);
        atomic_store_explicit(&w->since, gfxhost__now_ns(), memory_order_relaxed);
    }
    atomic_store_explicit(&w->what, what, memory_order_release);
}

// ---- the queue

// Guest waits: an owned core opens one around the guest's nvnSyncWait and nvnQueueFinish
// (objects.c); a wait below gives up when gfxhost__core_cancel_waits is called after it opened, or at its deadline
// (NVN's timeout). Stage A opens none, so its waits are unchanged.
static __thread struct { int active, stopped; uint64_t gen0, deadline; } gw;
static _Atomic uint64_t cancel_gen;
void gfxhost__gw_open(uint64_t timeout_ns) {
    uint64_t now = gfxhost__now_ns();
    gw.active = 1, gw.stopped = 0, gw.gen0 = atomic_load(&cancel_gen);
    gw.deadline = timeout_ns > UINT64_MAX - now ? UINT64_MAX : now + timeout_ns;
}
bool gfxhost__gw_stop(void) {  // (checked while a wait isn't satisfied: true from the first give-up on)
    if (!gw.active) return false;
    if (!gw.stopped && (atomic_load(&cancel_gen) != gw.gen0 || (gw.deadline != UINT64_MAX && gfxhost__now_ns() >= gw.deadline)))
        gw.stopped = 1;
    return gw.stopped != 0;
}
bool gfxhost__gw_stopped(void) { return gw.active && gw.stopped; }
void gfxhost__gw_close(void) { gw.active = 0, gw.stopped = 0; }

// Wait on cv while !ready(arg); guest: give up while the kernel stops the threads. Caller holds the lock. A wait of
// 2 s and more is logged with the queue's state (a stuck render thread shows up instead of a silent hang).
static _Atomic int game_waiting;  // game threads waiting on the render thread (cv_done): rq_game_waiting
static void wait_until(pthread_cond_t *cv, bool (*ready)(uint64_t), uint64_t arg, bool guest, const char *what) {
    uint64_t t0 = 0;
    bool warned = false;
    bool noted = what && !ready(arg);
    if (noted) rq_watch(what, arg);
    bool counted = cv == &cv_done && !ready(arg);
    if (counted) atomic_fetch_add(&game_waiting, 1);
    while (!ready(arg)) {
        if (guest && gfxhost__unwinding()) break;
        if (gfxhost__gw_stop()) break;  // (an owner's guest wait: cancelled or timed out)
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += gw.active ? 2000000 : 50000000;  // (a guest wait's deadline is checked every 2 ms)
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(cv, &lock, &ts);
        if (!what) continue;
        uint64_t now = gfxhost__now_ns();
        if (!t0) t0 = now;
        else if (!warned && now - t0 > 2000000000ull) {
            warned = true;
            static int n;
            if (n++ < 20)
                LOG("[rq] %s: waiting %llu ms (queued %llu, done %llu, running %llu, presents pending %d)\n", what,
                    (unsigned long long)((now - t0) / 1000000), (unsigned long long)q_enq, (unsigned long long)q_done,
                    (unsigned long long)q_cur, presents_pending);
        }
    }
    if (counted) atomic_fetch_sub(&game_waiting, 1);
    if (noted) rq_watch(NULL, 0);
}
bool rq_game_waiting(void) { return atomic_load(&game_waiting) > 0; }

// ---- ring counters (ring_stats.h): defined here, logged once at the end of the run (backend_quit)
GfxhostRingStat gfxhost__rings[GFXHOST_RING_N];
void gfxhost__rings_log(void) {
    static atomic_flag once = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&once)) return;
    static const struct { const char *name, *unit; uint64_t div; } d[GFXHOST_RING_N] = {
        [GFXHOST_RING_RQ] = {"rq", "items", 1},          [GFXHOST_RING_REC] = {"rec", "KB", 1024},
        [GFXHOST_RING_TRANSIENT] = {"transient", "chunks", 1}, [GFXHOST_RING_SNAP] = {"snap", "KB/half", 1024},
        [GFXHOST_RING_GMIR] = {"gmir", "entries", 1}};
    char line[640];
    int n = snprintf(line, sizeof line, "[rings]");
    for (int r = 0; r < GFXHOST_RING_N && n < (int)sizeof line; r++) {
        const GfxhostRingStat *s = &gfxhost__rings[r];
        uint64_t cap = atomic_load(&s->cap), hw = atomic_load(&s->hw);
        if (!cap && !hw) continue;  // (not used this run)
        n += snprintf(line + n, sizeof line - n, " %s hw %llu/%llu %s full %llux %.1f ms grow %llux %.1f ms nofit %llu;", d[r].name,
                      (unsigned long long)(hw / d[r].div), (unsigned long long)(cap / d[r].div), d[r].unit,
                      (unsigned long long)atomic_load(&s->full_n), atomic_load(&s->full_ns) / 1e6,
                      (unsigned long long)atomic_load(&s->grow_n), atomic_load(&s->grow_ns) / 1e6,
                      (unsigned long long)atomic_load(&s->nofit_n));
    }
    LOG("%s\n", line);
}

static bool has_room(uint64_t a) { (void)a; return q_enq - q_done < rq_cap; }
static bool no_present(uint64_t a) { (void)a; return presents_pending == 0; }
static bool all_done(uint64_t a) { (void)a; return q_done == q_enq; }
// (each waiter its own item: with one shared target, a waiter for a later item let one for an earlier item go on
// before its list was translated, and the other way round)
static bool item_done(uint64_t q) { return q_done >= q; }
static bool has_work(uint64_t a) { (void)a; return q_done < q_enq || atomic_load(&stopping); }

static void lock_timed(void) {  // (NXGLUE_DEBUG_LOG=log_pace: the game thread's time waiting for this lock)
    if (pthread_mutex_trylock(&lock) == 0) return;
    uint64_t t0 = gfxhost__now_ns();
    pthread_mutex_lock(&lock);
    g_rq_lock_ns += gfxhost__now_ns() - t0;
}

// Queue an item. A list's fences (prescan) get its number in the same step, under the lock: no other thread's item
// (a texture destruction, a movie frame, a present) can take the number they were given.
static uint64_t enqueue(const Item *it, const uint64_t *fences, int nfences) {
    lock_timed();
    uint64_t t0 = 0;
    // (room and, for a present, no present pending must hold in the same lock hold: each wait drops the lock, and
    //  another thread's item may take the last slot while a present waits for the previous one - review F2, 11-21)
    for (;;) {
        while (manual && !has_room(0)) {  // (manual frames: the oldest items run here to make room)
            uint64_t next = q_done + 1;
            pthread_mutex_unlock(&lock);
            manual_run(next, 0);
            lock_timed();
        }
        if (!has_room(0)) {
            if (!t0) t0 = gfxhost__now_ns();
            uint64_t f0 = gfxhost__now_ns();
            wait_until(&cv_done, has_room, 0, false, "queue full");
            gfxhost__ring_full(GFXHOST_RING_RQ, gfxhost__now_ns() - f0);
        }
        if (it->kind != IT_PRESENT || manual || no_present(0)) break;
        if (!t0) t0 = gfxhost__now_ns();
        wait_until(&cv_done, no_present, 0, true, "present (the previous one to finish)");
        if (has_room(0)) break;   // (both hold now)
    }
    if (it->kind == IT_PRESENT) {
        if (!t0) t0 = gfxhost__now_ns();
        presents_pending++;
        last_present_q = q_enq + 1;
    }
    if (t0) gfxhost__add_blocked_ns(gfxhost__now_ns() - t0);  // (the pacer: as nextDrawable's wait was)
    uint64_t q = ++q_enq;
    items[q & rq_mask] = *it;
    gfxhost__ring_use(GFXHOST_RING_RQ, q_enq - q_done);  // (under the lock)
    kind_of[q % RQ_HIST] = (uint8_t)it->kind;
    enq_ns[q % RQ_HIST] = gfxhost__now_ns();
    if (nfences) {
        extern void nvn_sync_set_seq(uint64_t guest, uint64_t seq);
        for (int i = 0; i < nfences; i++) nvn_sync_set_seq(fences[i], q);
    }
    pthread_cond_signal(&cv_work);
    pthread_mutex_unlock(&lock);
    return q;
}

static void *run(void *arg) {
    gfxhost__thread_name("nvnh-translate");
    (void)arg;
    gfxhost__thread_hint(GFXHOST_THREAD_GUEST_PRIO, 44);  // (the game's GPU thread's class: performance cores on a Mac)
    gfxhost__thread_hint(GFXHOST_THREAD_PERF_CORE, GFXHOST_ROLE_RENDER);
    is_render = true;
    rq_watch(NULL, 0);  // (registers this thread for the hang dump)
    for (;;) {
        pthread_mutex_lock(&lock);
        wait_until(&cv_work, has_work, 0, false, NULL);
        if (atomic_load(&stopping)) {  // quitting (rq_stop): no more GPU work from here on, nothing queued runs
            atomic_store(&parked, true);
            pthread_cond_broadcast(&cv_done);
            while (!leave) pthread_cond_wait(&cv_work, &lock);  // (stage A: parked until the process ends)
            returned = true;  // (an owner's thread: gfxhost__rq_join waits for this, D19)
            pthread_cond_broadcast(&cv_done);
            pthread_mutex_unlock(&lock);
            return NULL;
        }
        uint64_t q = q_done + 1;
        Item it = items[q & rq_mask];
        q_cur = q;
        atomic_store_explicit(&cur_since, gfxhost__now_ns(), memory_order_relaxed);
        pthread_mutex_unlock(&lock);
        exec_item(q, it);
    }
    return NULL;
}

// One item, taken by the render thread (or the manual runner): run, then marked done under the lock
static void exec_item(uint64_t q, Item it) {
    {
        static long stall_at = -1;  // (test) NXGLUE_DEBUG_TEST=rq_stall_at=<item>: the thread stops there for 60 s (hang dump test)
        if (stall_at < 0) stall_at = gfxhost__getenv("NXGLUE_DEBUG_TEST:rq_stall_at") ? atol(gfxhost__getenv("NXGLUE_DEBUG_TEST:rq_stall_at")) : 0;
        if (stall_at && q == (uint64_t)stall_at) { rq_watch("NXGLUE_DEBUG_TEST=rq_stall_at (test)", q); sleep(60); rq_watch(NULL, 0); }
        static int stats = -1;  // (NXGLUE_DEBUG_LOG=log_pace) the thread's wall vs CPU time per item kind
        if (stats < 0) stats = gfxhost__env_on("NXGLUE_DEBUG_LOG:log_pace", 0);
        uint64_t c0 = stats ? gfxhost__thread_cpu_ns() : 0, w0 = stats ? gfxhost__now_ns() : 0;
        void *pool = backend_pool_push();
        switch (it.kind) {
        case IT_EXEC: backend_execute(it.handle); break;
        case IT_PRESENT: backend_present_now(it.tex, it.frame); break;
        case IT_DESTROY: { extern void nvn_texture_destroy(NvnTexture *t); nvn_texture_destroy(it.tex); break; }
        case IT_UPLOAD: backend_upload_now(it.tex, it.up_kind, it.data, it.w, it.h, it.stride, it.uv_off); break;
        case IT_FLUSH: renderer_flush(); break;
        }
        backend_pool_pop(pool);
        uint64_t gs = renderer_issued_seq(), c1 = gfxhost__thread_cpu_ns();  // (its last submission; renderer_wait_seq waits for it)
        atomic_store_explicit(&render_cpu_ns, c1, memory_order_relaxed);  // (NXGLUE_DEBUG_LOG=log_pace: pace.c)
        if (stats) {
            static uint64_t n[5], wall[5], cpu[5], items;
            int k = it.kind % 5;
            n[k]++, wall[k] += gfxhost__now_ns() - w0, cpu[k] += c1 - c0;
            if (++items % 1200 == 0) {
                for (int i = 0; i < 5; i++)
                    if (n[i]) LOG("[rq] render thread %s items: %llu, avg %.3f ms wall, %.3f ms CPU\n", kind_name[i],
                                  (unsigned long long)n[i], wall[i] / 1e6 / n[i], cpu[i] / 1e6 / n[i]);
                memset(n, 0, sizeof n), memset(wall, 0, sizeof wall), memset(cpu, 0, sizeof cpu);
            }
        }
        {   // (debug) NXGLUE_DEBUG_TRACE=rq_trace=<frame>: that frame's and the next 2 frames' items, times in ms from its first
            static long tr_at = -1;
            static uint64_t tr_t0;
            if (tr_at < 0) tr_at = gfxhost__getenv("NXGLUE_DEBUG_TRACE:rq_trace") ? atol(gfxhost__getenv("NXGLUE_DEBUG_TRACE:rq_trace")) : 0;
            if (tr_at && exec_frame >= (uint64_t)tr_at && exec_frame < (uint64_t)tr_at + 3) {
                uint64_t now = gfxhost__now_ns(), e = enq_ns[q % RQ_HIST];
                if (!tr_t0) tr_t0 = e / 1000000000ull * 1000000000ull;
                LOG("[rq-trace] frame %llu item %llu %s: queued %.3f started %.3f done %.3f (gpu submission %llu)\n",
                    (unsigned long long)exec_frame, (unsigned long long)q, kind_name[it.kind], (e - tr_t0) / 1e6,
                    (atomic_load(&cur_since) - tr_t0) / 1e6, (now - tr_t0) / 1e6, (unsigned long long)gs);
                rq_trace_t0 = tr_t0;
            }
        }
        pthread_mutex_lock(&lock);
        gpu_seq_of[q % RQ_HIST] = gs;
        done_ns[q % RQ_HIST] = gfxhost__now_ns();
        if (it.kind == IT_PRESENT) {
            presents_pending--;
            atomic_fetch_add(&presents_done, 1);
            exec_frame = it.frame + (it.advance ? 1 : 0);
        }
        q_cur = 0;
        q_done = q;
        pthread_cond_broadcast(&cv_done);
        pthread_mutex_unlock(&lock);
    }
}

static uint32_t manual_run(uint64_t upto, uint32_t max_presents) {  // (manual frames, D16) presents run
    if (!manual || in_manual) return 0;  // (a wait from inside an item: what it needs is before it)
    pthread_mutex_lock(&manual_mu);
    in_manual = true;
    uint32_t presents = 0;
    for (;;) {
        pthread_mutex_lock(&lock);
        if (q_done >= q_enq || q_done >= upto || (max_presents && presents >= max_presents) || atomic_load(&stopping)) {
            pthread_mutex_unlock(&lock);
            break;
        }
        uint64_t q = q_done + 1;
        Item it = items[q & rq_mask];
        q_cur = q;
        atomic_store_explicit(&cur_since, gfxhost__now_ns(), memory_order_relaxed);
        pthread_mutex_unlock(&lock);
        exec_item(q, it);
        if (it.kind == IT_PRESENT) presents++;
    }
    in_manual = false;
    pthread_mutex_unlock(&manual_mu);
    return presents;
}
uint32_t gfxhost__rq_run_frames(uint32_t n) {
    if (!manual) return 0;
    return manual_run(UINT64_MAX, n ? n : UINT32_MAX);
}

// ---- items

// The sync objects a list's fences signal (CMD_FENCE_SYNC records, also in the lists it calls): numbered when it's
// queued, as the game may wait on one before the thread reaches the list.
typedef struct { uint64_t v[32], *p; int n, cap; } Fences;
static void fences_add(Fences *f, uint64_t guest) {
    if (f->n == f->cap) {
        int nc = f->cap * 2;
        uint64_t *np = malloc(sizeof *np * (size_t)nc);
        memcpy(np, f->p, sizeof *np * (size_t)f->n);
        if (f->p != f->v) free(f->p);
        f->p = np, f->cap = nc;
    }
    f->p[f->n++] = guest;
}
// GFXHOST_PRESCAN_WALK=1: every record walked, the sync chains not used (the A/B arm). GFXHOST_PRESCAN_CHECK=1 (debug,
// tests): both at each submit, FATAL when they differ.
static int prescan_mode(void) {
    static int m = -1;
    if (m < 0) m = gfxhost__getenv("GFXHOST_PRESCAN_WALK") && atoi(gfxhost__getenv("GFXHOST_PRESCAN_WALK")) ? 1
                 : gfxhost__getenv("GFXHOST_PRESCAN_CHECK") && atoi(gfxhost__getenv("GFXHOST_PRESCAN_CHECK")) ? 2 : 0;
    return m;
}
static void prescan(uint64_t handle, Fences *f, int depth, bool walk);
static void prescan_one(const CmdRec *r, Fences *f, int depth, bool walk) {
    if (r->op == CMD_CALL) {
        const uint64_t *h = (const uint64_t *)r->extra;
        for (uint64_t i = 0; i < r->x[0] && depth < 8; i++) prescan(h[i], f, depth + 1, walk);
    } else if (r->op == CMD_FENCE_SYNC && r->x[1]) fences_add(f, r->x[1]);
}
// walk: every record (as before the chains); else the list's sync chain (cmdbuf.c rec: its CMD_FENCE_SYNC and
// CMD_CALL records in record order) when its first record has one: a list recorded before, or still being recorded,
// has none and is walked.
static void prescan(uint64_t handle, Fences *f, int depth, bool walk) {
    const CmdRec *b = gfxhost__cmd_list(handle);
    if (!b) return;   // (a null list: exec_list skips and logs it)
    if (!walk && b->op == CMD_BARRIER && b->x[5] == NVN_SYNC_CHAIN_MAGIC) {
        int guard = 0;
        for (const CmdRec *r = (const CmdRec *)(uintptr_t)b->x[NVN_SYNC_LINK]; r && guard < 10000000;
             r = (const CmdRec *)(uintptr_t)r->x[NVN_SYNC_LINK], guard++)
            prescan_one(r, f, depth, walk);
        return;
    }
    uint64_t p = (uint64_t)(uintptr_t)b;
    for (int guard = 0; guard < 10000000; guard++) {
        if (!p) return;
        const CmdRec *r = (const CmdRec *)(uintptr_t)p;
        switch (r->op) {
        case CMD_END: return;
        case CMD_JUMP: p = r->x[0]; continue;
        case CMD_CALL: case CMD_FENCE_SYNC: prescan_one(r, f, depth, walk); break;
        default: break;
        }
        p += r->size;
    }
}
static void prescan_check(uint64_t handle, const Fences *f) {
    Fences w = {.n = 0, .cap = 32};
    w.p = w.v;
    prescan(handle, &w, 0, true);
    if (w.n != f->n || memcmp(w.p, f->p, sizeof *w.p * (size_t)w.n))
        FATAL("[rqueue] GFXHOST_PRESCAN_CHECK: list %llx: the sync chains found %d fence(s), the walk %d\n",
              (unsigned long long)handle, f->n, w.n);
    if (w.p != w.v) free(w.p);
    static _Atomic long nchk;
    if (!(nchk++ & 1023)) LOG("[rqueue] GFXHOST_PRESCAN_CHECK: %ld submits checked, chains = walk\n", (long)nchk);
}

uint64_t rq_submit(uint64_t handle) {
    Fences f = {.n = 0, .cap = 32};
    f.p = f.v;
    prescan(handle, &f, 0, prescan_mode() == 1);
    if (prescan_mode() == 2) prescan_check(handle, &f);
    Item it = {.kind = IT_EXEC, .handle = handle};
    uint64_t q = enqueue(&it, f.p, f.n);
    if (f.p != f.v) free(f.p);
    return q;
}

void rq_present(NvnTexture *t, uint64_t frame, bool advance) {
    Item it = {.kind = IT_PRESENT, .tex = t, .frame = frame, .advance = advance};
    enqueue(&it, NULL, 0);
}

void rq_destroy_texture(NvnTexture *t) {
    Item it = {.kind = IT_DESTROY, .tex = t};
    enqueue(&it, NULL, 0);
}

void rq_upload(NvnTexture *t, int kind, void *data, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off) {
    Item it = {.kind = IT_UPLOAD, .tex = t, .up_kind = kind, .data = data, .w = w, .h = h, .stride = stride, .uv_off = uv_off};
    enqueue(&it, NULL, 0);
}

// ---- waiting

uint64_t rq_wait_item(uint64_t q) {
    uint64_t t0 = gfxhost__now_ns(), gs;
    if (manual) manual_run(q, 0);  // (manual frames: what the wait needs runs here)
    lock_timed();
    if (q > q_enq) q = q_enq;
    wait_until(&cv_done, item_done, q, true, "fence (its list not translated yet)");
    gs = q_done >= q ? gpu_seq_of[q % RQ_HIST] : renderer_issued_seq();  // (gave up: whatever is queued)
    pthread_mutex_unlock(&lock);
    uint64_t t1 = gfxhost__now_ns();
    g_rq_wait_ns += t1 - t0;
    return gs;
}

// (NXGLUE_DEBUG_LOG=log_pace) a fence's item: how many items were queued after it, and whether it's in the frame being
// recorded (after the latest present) or an earlier one.
bool rq_fence_info(uint64_t q, uint64_t *behind, bool *untranslated) {
    lock_timed();
    rq_fence_q = q;
    *behind = q_enq > q ? q_enq - q : 0;
    *untranslated = q_done < q;
    bool cur = q > last_present_q;
    pthread_mutex_unlock(&lock);
    return cur;
}

// (NXGLUE_DEBUG_LOG=log_pace) after rq_fence_info + the waits: the item's translation time (queued to done) and how long
// before the wait began it was done (its GPU head start; 0 when the wait had to wait for it)
__thread uint64_t rq_fence_q;
void rq_fence_times(uint64_t wait_start, uint64_t *translate_ns, uint64_t *head_ns) {
    uint64_t q = rq_fence_q;
    lock_timed();
    uint64_t e = enq_ns[q % RQ_HIST], d = done_ns[q % RQ_HIST];
    pthread_mutex_unlock(&lock);
    *translate_ns = d > e ? d - e : 0;
    *head_ns = wait_start > d ? wait_start - d : 0;
}

uint64_t rq_fence_seq(void) {
    lock_timed();
    uint64_t q = q_enq;
    pthread_mutex_unlock(&lock);
    return q;
}

uint64_t rq_frame(void) { return exec_frame; }

bool rq_present_is_repeat(void) {  // (the render thread, in a present) backend_represent's: the last frame again
    if (in_manual) return items[q_cur & rq_mask].kind == IT_PRESENT && !items[q_cur & rq_mask].advance;
    if (!atomic_load(&started) || !pthread_equal(pthread_self(), thread)) return false;
    const Item *it = &items[q_cur & rq_mask];
    return it->kind == IT_PRESENT && !it->advance;
}

uint64_t rq_current_item(void) {
    if (in_manual) return q_cur;
    if (!atomic_load(&started) || !pthread_equal(pthread_self(), thread)) return 0;
    return q_cur;
}

void rq_drain(void) {
    if (manual) { manual_run(UINT64_MAX, 0); return; }
    if (atomic_load(&on) <= 0 || !atomic_load(&started)) return;
    if (rq_current_item()) return;  // (the thread itself: a flush from inside an item)
    uint64_t t0 = gfxhost__now_ns();
    lock_timed();
    wait_until(&cv_done, all_done, 0, false, "drain (every queued item)");
    pthread_mutex_unlock(&lock);
    g_rq_wait_ns += gfxhost__now_ns() - t0;
}

// Quitting: the thread finishes the item it runs and stops there (what is still queued never runs), so nothing
// presents or submits while the process ends - exit()'s handlers and the libraries' destructors (Vulkan layers such
// as the Steam overlay, #40) tear down under it otherwise. Waits up to 3 s for a thread stuck in the driver.
bool rq_stopping(void) { return atomic_load_explicit(&stopping, memory_order_relaxed); }
void rq_stop(void) {
    atomic_store(&stopping, true);
    if (atomic_load(&on) <= 0 || !atomic_load(&started) || pthread_equal(pthread_self(), thread)) return;
    pthread_mutex_lock(&lock);
    pthread_cond_broadcast(&cv_work);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 3;
    while (!atomic_load(&parked))
        if (pthread_cond_timedwait(&cv_done, &lock, &ts) != 0 && !atomic_load(&parked)) {
            LOG("[rq] quit: the render thread did not stop in 3 s (running item %llu)\n", (unsigned long long)q_cur);
            break;
        }
    pthread_mutex_unlock(&lock);
}

void gfxhost__rq_join(void) {
    if (!atomic_load(&started) || pthread_equal(pthread_self(), thread)) return;
    atomic_store(&stopping, true);
    pthread_mutex_lock(&lock);
    leave = true;
    pthread_cond_broadcast(&cv_work);
    if (hosted) {
        while (!returned) pthread_cond_wait(&cv_done, &lock);  // (the owner joins its own thread, D19)
        pthread_mutex_unlock(&lock);
    } else {
        pthread_mutex_unlock(&lock);
        pthread_join(thread, NULL);
    }
    atomic_store(&started, false);
}

void rq_flush(void) {
    Item it = {.kind = IT_FLUSH};
    enqueue(&it, NULL, 0);
    rq_drain();
}

// (C4) every open guest wait gives up now; later ones wait as usual
void gfxhost__core_cancel_waits(void) {
    atomic_fetch_add(&cancel_gen, 1);
    pthread_mutex_lock(&lock);
    pthread_cond_broadcast(&cv_done);
    pthread_mutex_unlock(&lock);
}
bool gfxhost__rq_item_done(uint64_t q) {
    lock_timed();
    bool d = q_done >= q;
    pthread_mutex_unlock(&lock);
    return d;
}

// ---- the hang dump's renderer side (runtime/kernel.c's hang watch: one "[hang]" facility, the port's HANG_DUMP)

static void hang_state(const char *pfx) {
    uint64_t now = gfxhost__now_ns();
    bool locked = false;
    for (int i = 0; i < 100 && !(locked = pthread_mutex_trylock(&lock) == 0); i++) usleep(1000);
    uint64_t enq = q_enq, done = q_done, cur = q_cur, cs = atomic_load(&cur_since);
    int pp = presents_pending;
    if (locked) pthread_mutex_unlock(&lock);
    LOG("%s render thread %s; queued %llu, done %llu, running %llu%s%s (for %llu ms), presents pending %d, "
        "presents done %llu, game frames %llu, backend submissions %llu%s\n", pfx,
        atomic_load(&on) > 0 ? "on" : "off", (unsigned long long)enq, (unsigned long long)done, (unsigned long long)cur,
        cur ? " " : "", cur ? kind_name[kind_of[cur % RQ_HIST] % 5] : "",
        cur && cs < now ? (unsigned long long)((now - cs) / 1000000) : 0ull, pp,
        (unsigned long long)atomic_load(&presents_done), (unsigned long long)renderer_present_count(),
        (unsigned long long)renderer_submit_seq(), locked ? "" : " (queue lock held 100+ ms: read without it)");
    if (enq) {
        char b[600];
        int n = 0;
        uint64_t from = enq > 24 ? enq - 23 : 1;
        for (uint64_t q = from; q <= enq && n < (int)sizeof b - 32; q++)
            n += snprintf(b + n, sizeof b - (size_t)n, " %llu:%s", (unsigned long long)q, kind_name[kind_of[q % RQ_HIST] % 5]);
        LOG("%s render queue, last items:%s\n", pfx, b);
    }
    int nw = atomic_load(&nwatch);
    if (nw > NWATCH) nw = NWATCH;
    for (int i = 0; i < nw; i++) {
        const char *w = atomic_load(&watches[i].what);
        uint64_t since = atomic_load(&watches[i].since);
        if (w) LOG("%s %s: waiting on %s (%llu) for %llu ms\n", pfx, watches[i].name, w,
                   (unsigned long long)atomic_load(&watches[i].arg),
                   (unsigned long long)(since < now ? (now - since) / 1000000 : 0));
        else LOG("%s %s: no noted wait\n", pfx, watches[i].name);
    }
}

static _Atomic uint64_t hang_t_start;  // the GPU device setup (rq_hang_watch_start)
static bool hang_check(uint64_t limit, char *why, size_t nwhy) {
    static uint64_t last_frames, frames_at;
    static bool reported_first, reported_stall;
    static uint64_t reported_since[NWATCH];
    uint64_t t_start = atomic_load(&hang_t_start);
    if (!t_start) return false;
    uint64_t now = gfxhost__now_ns();
    if (!frames_at) frames_at = now;
    uint64_t f = renderer_present_count() + atomic_load(&presents_done);
    if (f != last_frames || gfxhost__unwinding()) last_frames = f, frames_at = now, reported_stall = false;
    bool hit = false;  // (one reason per check: the dump shows every wait anyway)
    if (!f && !reported_first && now - t_start > 2 * limit) {  // (the first frame: twice the time, loading)
        reported_first = hit = true;
        snprintf(why, nwhy, "no frame presented since the GPU device was set up");
    } else if (f && !reported_stall && now - frames_at > limit) {
        reported_stall = hit = true;
        snprintf(why, nwhy, "presenting stopped");
    }
    int nw = atomic_load(&nwatch);
    if (nw > NWATCH) nw = NWATCH;
    now = gfxhost__now_ns();  // (after the loads below can't see a newer start: since <= now)
    for (int i = 0; i < nw; i++) {
        const char *w = atomic_load(&watches[i].what);
        uint64_t since = atomic_load(&watches[i].since);
        // (a wait that started after `now` was read, or a slot rewritten between the two loads: not stale)
        if (w && since < now && now - since > limit && reported_since[i] != since) {
            reported_since[i] = since;
            if (hit) continue;
            hit = true;
            snprintf(why, nwhy, "%s: one wait for %llu s (%s)", watches[i].name,
                     (unsigned long long)((now - since) / 1000000000ull), w);
        }
    }
    return hit;
}

static pthread_once_t wd_once = PTHREAD_ONCE_INIT;
static void watchdog_start_once(void) {
    atomic_store(&hang_t_start, gfxhost__now_ns());
    gfxhost__host.hang_hooks(gfxhost__host.host_ctx, hang_check, hang_state);
}
void rq_hang_watch_start(void) { pthread_once(&wd_once, watchdog_start_once); }
