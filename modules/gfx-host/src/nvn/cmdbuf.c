// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/cmdbuf.c (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// NVN command buffers: commands are recorded into the guest-provided command memory as CmdRec
// records, so the game's own memory management and out-of-memory callbacks work as designed.
// A command handle is the guest address of a list's first record.
#include <pthread.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <stdlib.h>
#include <string.h>

#include "nvn.h"
#include "rqueue.h"
#include "guest_mem_log.h"
#include "regions.h"
#include "vulkan/memtrace.h"

#define JUMP_RESERVE (sizeof(CmdRec) + 8)

static NvnCmdBuf *cb_of(uint64_t guest) { return HOST(NvnCmdBuf, guest); }

// ---- host arenas (GFXHOST_CMD_ARENA=1; a port default, off in the core)
// The game hands NVN command memory sized for the real driver's compact GPU commands; a CmdRec is several times bigger.
// Recorded in place, the records run past what the game believes it used: One game records display
// lists into a fixed scratch buffer and hands out memory overlapping display lists it keeps calling, so records
// overwrote live lists (a CALL of a garbage handle at the first stage start, frame ~1930: exec_list SIGSEGV). With
// arenas the records live in host memory (an arena per chunk of command memory the game adds) and the game's memory is
// only counted: a record costs guest_cost() of it, about what the driver would use. The game's sizes, its Used / Free
// queries and its out-of-memory callbacks work as designed. A command handle is the guest address a list was begun
// at; gfxhost__cmd_list finds its records. A list ends once records count over the address it began at (not when its
// memory is merely given to a command buffer again: One game does that with display lists it keeps calling), and an
// arena with no list alive, no buffer recording into it and no earlier arena whose list goes on in it is freed once
// the render queue is past every item queued until then. Design and most of the code from PowerMoonRecomp's
// runtime/nvn/cmdbuf.c (MIT, Peiikai / Power Moon Recomp contributors), adapted to gfx-host's render queue.
#define GUEST_RESERVE 16  // (kept free at the end of the game's memory, as the driver keeps room for its jump)
static int arena_mode = -1;
static bool arena_on(void) {
    if (arena_mode < 0) { const char *e = ENV("GFXHOST_CMD_ARENA"); arena_mode = e && atoi(e) != 0; }
    return arena_mode;
}
static uint32_t guest_cost(uint32_t extra) { return 8 + ((extra + 7) & ~7u); }
typedef struct ArenaBlock { struct ArenaBlock *next; size_t cap, used; _Alignas(16) uint8_t data[]; } ArenaBlock;
typedef struct CmdArena {
    ArenaBlock *blocks, *cur;  // (a block that fills up jumps to the next)
    int live;                  // lists begun in it still alive, +1 if an arena's list goes on in it (g_list_lock)
    bool open;                 // a command buffer records into it
    bool doomed;               // (reset: collected once)
    // The arena a list recorded here went on in (AddCommandMemory while recording: the list jumps there). It holds one
    // live count on it: a list begun in an earlier arena of the chain keeps every later one alive, whose own count
    // only has the lists begun there (a world list over 3+ chunks read a freed middle arena: SIGSEGV in prescan).
    struct CmdArena *cont;
} CmdArena;
typedef struct { uint64_t handle; CmdRec *rec; CmdArena *arena; } ListStart;   // every alive list, sorted by handle
static pthread_mutex_t g_list_lock = PTHREAD_MUTEX_INITIALIZER;
static ListStart *g_lists;
static int g_nlists, g_lists_cap;
static _Atomic uint64_t g_list_gen;   // changes with every list begun or ended (command buffers re-check next_list)
static _Atomic uint64_t g_arena_bytes, g_arena_noted;
static ArenaBlock *block_new(size_t cap) {
    ArenaBlock *b = malloc(sizeof *b + cap);
    if (!b) FATAL("nvn: out of host memory for command records\n");
    b->next = NULL, b->cap = cap, b->used = 0;
    uint64_t now = atomic_fetch_add(&g_arena_bytes, cap) + cap;
    if (now >= atomic_load(&g_arena_noted) + (64u << 20)) {   // (the trace: each further 64 MB of live records)
        atomic_store(&g_arena_noted, now);
        gfxhost__memtrace_note("cmd arenas live", now, -1);
    }
    return b;
}
static void arena_free(CmdArena *a) {
    for (ArenaBlock *b = a->blocks, *n; b; b = n) n = b->next, atomic_fetch_sub(&g_arena_bytes, b->cap), free(b);
    free(a);
}
// An arena nothing reaches any more may still be read by queued items (the render thread): freed once the queue is
// past the last item queued when it was let go.
typedef struct { CmdArena *a; uint64_t q; } Grave;
static Grave *graves;
static int ngraves, cap_graves;
static void graves_sweep_locked(void) {
    int k = 0;
    for (int i = 0; i < ngraves; i++)
        if (!graves[i].q || !rq_on() || gfxhost__rq_item_done(graves[i].q)) arena_free(graves[i].a);
        else graves[k++] = graves[i];
    ngraves = k;
}
// (an arena let go lets go of its continuation too, at the same or a later queue point)
static void arena_release(CmdArena *a) {   // (g_list_lock)
    while (a && !a->live && !a->open) {
        CmdArena *next = a->cont;
        a->cont = NULL;
        if (!rq_on()) arena_free(a);
        else {
            if (ngraves == cap_graves) {
                Grave *n = realloc(graves, sizeof *graves * (size_t)(cap_graves ? cap_graves * 2 : 64));
                if (!n) FATAL("nvn: out of host memory for command arenas\n");
                graves = n, cap_graves = cap_graves ? cap_graves * 2 : 64;
            }
            graves[ngraves++] = (Grave){a, rq_fence_seq()};
        }
        if ((a = next)) a->live--;
    }
}
static int list_lower_bound(uint64_t handle) {   // (g_list_lock)
    int lo = 0, hi = g_nlists;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (g_lists[mid].handle < handle) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}
static CmdRec *arena_rec(CmdArena *a, uint32_t op, uint32_t size) {   // room for a record (each block keeps room for its jump)
    ArenaBlock *b = a->cur;
    if (b->used + size + sizeof(CmdRec) > b->cap) {
        size_t cap = b->cap * 2;
        if (cap > (8u << 20)) cap = 8u << 20;
        if (cap < size + sizeof(CmdRec)) cap = size + sizeof(CmdRec);
        ArenaBlock *n = block_new(cap);
        CmdRec *j = (CmdRec *)(void *)(b->data + b->used);
        memset(j, 0, sizeof *j);
        j->op = CMD_JUMP, j->size = sizeof(CmdRec), j->x[0] = (uint64_t)(uintptr_t)n->data;
        b->used += sizeof(CmdRec);
        b->next = n;
        a->cur = b = n;
    }
    CmdRec *r = (CmdRec *)(void *)(b->data + b->used);
    memset(r, 0, sizeof *r);
    r->op = op, r->size = size;
    b->used += size;
    return r;
}
static CmdArena *arena_new(uint64_t size) {
    CmdArena *a = calloc(1, sizeof *a);
    if (!a) FATAL("nvn: out of host memory for command arenas\n");
    uint64_t cap = size * 8 > 4096 ? size * 8 : 4096;
    if (cap > (8u << 20)) cap = 8u << 20;
    a->blocks = a->cur = block_new(cap);
    a->open = true;
    return a;
}
// Records about to count at [at, end) of cb's memory: lists begun there are overwritten now, they end.
static void lists_overwritten(NvnCmdBuf *cb, uint64_t at, uint64_t end) {
    if (cb->list_gen == atomic_load(&g_list_gen) && (!cb->next_list || cb->next_list >= end)) return;
    pthread_mutex_lock(&g_list_lock);
    int i = list_lower_bound(at), j = i;
    while (j < g_nlists && g_lists[j].handle < end) {
        CmdArena *la = g_lists[j++].arena;
        la->live--;
        arena_release(la);   // (an arena still recorded into stays)
    }
    if (j > i) {
        memmove(&g_lists[i], &g_lists[j], (size_t)(g_nlists - j) * sizeof *g_lists);
        g_nlists -= j - i;
        atomic_fetch_add(&g_list_gen, 1);
    }
    cb->next_list = i < g_nlists && g_lists[i].handle < cb->mem + cb->size ? g_lists[i].handle : 0;
    cb->list_gen = atomic_load(&g_list_gen);
    pthread_mutex_unlock(&g_list_lock);
}
const CmdRec *gfxhost__cmd_list(uint64_t handle) {
    if (!arena_on()) return (const CmdRec *)(uintptr_t)handle;
    CmdRec *r = NULL;
    pthread_mutex_lock(&g_list_lock);
    int i = list_lower_bound(handle);
    if (i < g_nlists && g_lists[i].handle == handle) r = g_lists[i].rec;
    pthread_mutex_unlock(&g_list_lock);
    if (!r) {
        static _Atomic int warned;
        if (warned++ < 10) LOG("[nvn] command handle %llx: no list recorded there (skipped)\n", (unsigned long long)handle);
    }
    return r;
}
// (reset: every list and arena goes; the render queue is idle then)
GFXHOST_ON_RESET(cmd_arenas) {
    pthread_mutex_lock(&g_list_lock);
    CmdArena **all = NULL;   // every arena a list begins in or goes on in, once (chains share their tails)
    int nall = 0, capall = 0;
    for (int i = 0; i < g_nlists; i++)
        for (CmdArena *a = g_lists[i].arena; a && !a->doomed; a = a->cont) {
            if (nall == capall) {
                CmdArena **n = realloc(all, sizeof *all * (size_t)(capall = capall ? capall * 2 : 64));
                if (!n) FATAL("nvn: out of host memory for command arenas\n");
                all = n;
            }
            a->doomed = true, all[nall++] = a;
        }
    for (int i = 0; i < nall; i++) {
        CmdArena *a = all[i];
        a->live = 0, a->cont = NULL, a->doomed = false;
        if (!a->open) arena_free(a);   // (an arena a live command buffer still records into stays with it)
    }
    free(all);
    g_nlists = 0;
    for (int i = 0; i < ngraves; i++) arena_free(graves[i].a);
    ngraves = 0;
    atomic_fetch_add(&g_list_gen, 1);
    pthread_mutex_unlock(&g_list_lock);
}

// ---- an owner's registry of live command buffers (D27; empty in stage A: only an owned core fills it). Open
// addressing on the guest address, tombstones on finalize; the owner's marker calls look buffers up here rather than
// read an address that may not be guest memory at all.
#include <pthread.h>
#include <stdatomic.h>
#define REG_TOMB ((NvnCmdBuf *)(uintptr_t)1)
static pthread_mutex_t reg_mu = PTHREAD_MUTEX_INITIALIZER;
static NvnCmdBuf **reg;
static uint32_t reg_cap, reg_used;   // (used counts tombstones too: the table grows past half full)
static _Thread_local uint64_t t_recording;   // the buffer this thread began recording and hasn't ended
static uint32_t reg_slot(uint64_t g) { return (uint32_t)((g >> 3) * 0x9E3779B97F4A7C15ull >> 32); }
static void reg_put_locked(NvnCmdBuf *cb) {
    if ((reg_used + 1) * 2 > reg_cap) {
        uint32_t ncap = reg_cap ? reg_cap * 2 : 64;
        NvnCmdBuf **n = calloc(ncap, sizeof *n), **old = reg;
        if (!n) return;   // (out of memory: the buffer stays unknown to the owner's markers)
        uint32_t oc = reg_cap;
        reg = n, reg_cap = ncap, reg_used = 0;
        for (uint32_t i = 0; i < oc; i++)
            if (old[i] && old[i] != REG_TOMB) reg_put_locked(old[i]);
        free(old);
    }
    for (uint32_t i = reg_slot(cb->guest) & (reg_cap - 1);; i = (i + 1) & (reg_cap - 1))
        if (!reg[i] || reg[i] == REG_TOMB) {
            if (!reg[i]) reg_used++;
            reg[i] = cb;
            return;
        }
}
static NvnCmdBuf *reg_find_locked(uint64_t g, uint32_t *at) {
    if (!reg_cap) return NULL;
    for (uint32_t i = reg_slot(g) & (reg_cap - 1), n = 0; reg[i] && n < reg_cap; i = (i + 1) & (reg_cap - 1), n++)
        if (reg[i] != REG_TOMB && reg[i]->guest == g) {
            if (at) *at = i;
            return reg[i];
        }
    return NULL;
}

NVN(nvnCommandBufferInitialize) {  // a32: pp
    NvnCmdBuf *cb = calloc(1, sizeof *cb);
    cb->guest = A(0);
    SET_HOST(A(0), cb);
    if (gfxhost__core_owned) {
        pthread_mutex_lock(&reg_mu);
        reg_put_locked(cb);
        pthread_mutex_unlock(&reg_mu);
    }
    RET(1);
}
NVN(nvnCommandBufferFinalize) {
    NvnCmdBuf *cb = cb_of(A(0));
    if (gfxhost__core_owned && cb) {
        pthread_mutex_lock(&reg_mu);
        uint32_t at;
        if (reg_find_locked(cb->guest, &at)) reg[at] = REG_TOMB;
        pthread_mutex_unlock(&reg_mu);
        if (t_recording == cb->guest) t_recording = 0;
    }
    if (cb && cb->arena) {   // (its lists stay: they live as long as their memory)
        pthread_mutex_lock(&g_list_lock);
        cb->arena->open = false;
        arena_release(cb->arena);
        pthread_mutex_unlock(&g_list_lock);
    }
    free(cb);
    SET_HOST(A(0), 0);
}
NVN(nvnCommandBufferSetDebugLabel) { (void)c; }

static CmdRec *raw_rec(uint64_t at, uint32_t op, uint32_t size) {
    CmdRec *r = (CmdRec *)(uintptr_t)at;
    memset(r, 0, sizeof *r);
    r->op = op;
    r->size = size;
    return r;
}

// ---- overflow chunks: host memory a list goes on in when the game's command memory runs out and it has no callback
// (rec). Each belongs to the game's memory the list was recorded in (its origin): when the game adds that memory
// again, the lists in it are over (NVN's rule), and so are the chunks they went on in - freed once the render queue
// has run every item queued until then (lists already queued still read them).
typedef struct Ovf { uint8_t *p; uint64_t n, lo, hi, dead_q; bool dead; struct Ovf *next; } Ovf;
static pthread_mutex_t ovf_mu = PTHREAD_MUTEX_INITIALIZER;
static Ovf *ovf_list;
static uint64_t ovf_bytes, ovf_peak;
static void ovf_sweep_locked(void) {
    for (Ovf **o = &ovf_list; *o;) {
        Ovf *x = *o;
        if (x->dead && (!x->dead_q || !rq_on() || gfxhost__rq_item_done(x->dead_q))) {
            *o = x->next;
            munmap(x->p, x->n + 4096);
            ovf_bytes -= x->n;
            free(x);
        } else o = &x->next;
    }
}
static void ovf_retire(uint64_t lo, uint64_t hi) {   // the game's memory [lo, hi) given again
    pthread_mutex_lock(&ovf_mu);
    uint64_t q = rq_on() ? rq_fence_seq() : 0;
    for (Ovf *x = ovf_list; x; x = x->next)
        if (!x->dead && x->lo < hi && lo < x->hi) x->dead = true, x->dead_q = q;
    ovf_sweep_locked();
    pthread_mutex_unlock(&ovf_mu);
}
static uint8_t *ovf_new(uint64_t n, uint64_t lo, uint64_t hi) {
    uint8_t *p = mmap(NULL, n + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);   // (a guard page after)
    if (p == MAP_FAILED) return NULL;
    mprotect(p + n, 4096, PROT_NONE);
    Ovf *x = calloc(1, sizeof *x);
    x->p = p, x->n = n, x->lo = lo, x->hi = hi;
    pthread_mutex_lock(&ovf_mu);
    ovf_sweep_locked();
    x->next = ovf_list, ovf_list = x;
    ovf_bytes += n;
    static uint64_t noted;  // (the trace: each further 16 MB of live overflow chunks)
    if (ovf_bytes >= noted + (16u << 20)) { noted = ovf_bytes; gfxhost__memtrace_note("cmd overflow live", ovf_bytes, -1); }
    if (ovf_bytes > ovf_peak + (16u << 20) || (ovf_peak == 0)) {
        ovf_peak = ovf_bytes;
        LOG("[nvn] command memory overflow: %llu KB of host chunks live (no callback: lists go on there)\n",
            (unsigned long long)(ovf_bytes >> 10));
    }
    pthread_mutex_unlock(&ovf_mu);
    return p;
}

static void arena_add_memory(NvnCmdBuf *cb, uint64_t mem, uint64_t size) {
    CmdArena *a = arena_new(size), *old = cb->arena;
    pthread_mutex_lock(&g_list_lock);
    graves_sweep_locked();
    int i = list_lower_bound(mem);   // (lists begun in this memory end once records count over them: lists_overwritten)
    cb->next_list = i < g_nlists && g_lists[i].handle < mem + size ? g_lists[i].handle : 0;
    cb->list_gen = atomic_load(&g_list_gen);
    if (old) {
        if (cb->recording) {   // the list being recorded goes on in the new arena
            CmdRec *jr = arena_rec(old, CMD_JUMP, sizeof(CmdRec));
            jr->x[0] = (uint64_t)(uintptr_t)a->cur->data;
            old->cont = a, a->live++;   // (old's lists may run on into a: it keeps a)
        }
        old->open = false;
        arena_release(old);
    }
    pthread_mutex_unlock(&g_list_lock);
    cb->arena = a;
    cb->mem = mem;
    cb->size = size;
    cb->used = 0;
}
// AddCommandMemory with no memory pool (one game, on its worker threads' command buffers: pool 0, offset 0, 0x200
// bytes, before its memory callback gives real memory). Address 0 would take the records (and, with arenas, every
// such buffer's list handles would be the same addresses), so the buffer gets its own host memory of that size,
// reused each time as the game reuses "pool 0". A bigger request gets a new block; the old one is kept (lists
// recorded there may still be queued), as is the block when the buffer is finalized.
static uint64_t cb_nopool_mem(NvnCmdBuf *cb, uint64_t size) {
    uint64_t n = (size + 4095) & ~4095ull;
    if (!n) n = 4096;
    if (!cb->nopool || cb->nopool_n < n) {
        uint8_t *p = aligned_alloc(4096, n);
        if (!p) FATAL("nvn: out of host memory for command memory without a pool\n");
        memset(p, 0, n);
        cb->nopool = p, cb->nopool_n = n;
        static _Atomic int logged;
        if (logged++ < 4) LOG("[nvn] command buffer %llx: AddCommandMemory without a memory pool (%llu bytes): host memory\n",
                              (unsigned long long)cb->guest, (unsigned long long)size);
    }
    return (uint64_t)(uintptr_t)cb->nopool;
}
NVN(nvnCommandBufferAddCommandMemory) {  // a32: ppsw
    NvnCmdBuf *cb = cb_of(A(0));
    uint64_t size = A(3), mem = A(1) ? HOST(NvnPool, A(1))->storage + AS(2) : cb_nopool_mem(cb, size);
    if (arena_on()) { arena_add_memory(cb, mem, size); return; }
    ovf_retire(mem, mem + size);
    cb->origin_lo = mem, cb->origin_hi = mem + size;
    if (cb->recording && cb->mem) {
        // chain the list being recorded into the new chunk
        CmdRec *j = raw_rec(cb->mem + cb->used, CMD_JUMP, sizeof(CmdRec));
        j->x[0] = mem;
    }
    cb->mem = mem;
    cb->size = size;
    cb->used = 0;
}
NVN(nvnCommandBufferAddControlMemory) { (void)c; }
NVN(nvnCommandBufferGetCommandMemorySize) { RET(cb_of(A(0))->size); }
NVN(nvnCommandBufferGetCommandMemoryUsed) { RET(cb_of(A(0))->used); }
NVN(nvnCommandBufferGetCommandMemoryFree) {
    NvnCmdBuf *cb = cb_of(A(0));
    if (arena_on()) { RET(cb->size > cb->used + GUEST_RESERVE ? cb->size - cb->used - GUEST_RESERVE : 0); return; }
    RET(cb->size > cb->used + JUMP_RESERVE ? cb->size - cb->used - JUMP_RESERVE : 0);
}
NVN(nvnCommandBufferGetControlMemorySize) { RET(0x10000); }
NVN(nvnCommandBufferGetControlMemoryUsed) { RET(0); }
NVN(nvnCommandBufferGetControlMemoryFree) { RET(0x10000); }
NVN(nvnCommandBufferSetMemoryCallback) { cb_of(A(0))->callback = A(1); }  // a32: pp
NVN(nvnCommandBufferGetMemoryCallback) { RET(cb_of(A(0))->callback); }
NVN(nvnCommandBufferSetMemoryCallbackData) { cb_of(A(0))->callback_data = A(1); }  // a32: pp
NVN(nvnCommandBufferGetMemoryCallbackData) { RET(cb_of(A(0))->callback_data); }
NVN(nvnCommandBufferSetCommandMemoryCallbackEnabled) { (void)c; }

// Reserve a record. May call back into the guest for more memory; c's argument registers are the same after it
// (gfxhost__call_guest), but what the callback changes in guest memory is not (callers snapshot what they read there).
static CmdRec *arena_rec_counted(GfxhostArgs *c, NvnCmdBuf *cb, uint32_t op, uint32_t extra) {
    uint32_t size = (uint32_t)((sizeof(CmdRec) + extra + 7) & ~7u), cost = guest_cost(extra);
    for (int tries = 0; !cb->arena || cb->used + cost + GUEST_RESERVE > cb->size; tries++) {
        if (!cb->callback || tries == 2) {
            if (!cb->arena) FATAL("nvn: out of command memory (need %u)\n", cost);
            // (no callback, or it gave none: the records are host memory, so the list just goes on and the game's
            // memory reads as full; nothing is written past it)
            static _Atomic int warned;
            if (warned++ < 4) LOG("[nvn] command buffer %llx: past its command memory by %llu bytes (no callback)\n",
                                  (unsigned long long)cb->guest, (unsigned long long)(cb->used + cost + GUEST_RESERVE - cb->size));
            break;
        }
        // (cmdbuf, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY, bytes wanted, callback data)
        const uint64_t args[4] = {cb->guest, 0, cost + GUEST_RESERVE, cb->callback_data};
        gfxhost__call_guest(c, cb->callback, args, 4);
    }
    lists_overwritten(cb, cb->mem + cb->used, cb->mem + cb->used + cost);
    CmdRec *r = arena_rec(cb->arena, op, size);
    cb->at = cb->mem + cb->used;
    cb->used += cost;
    if ((op >= CMD_DRAW_ARRAYS && op <= CMD_DRAW_ELEMENTS_INDIRECT) || op == CMD_DRAW_TEXTURE || op == CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT ||
        op == CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT) cb->draws++;
    return r;
}
static CmdRec *rec_place(GfxhostArgs *c, NvnCmdBuf *cb, uint32_t op, uint32_t extra) {
    if (arena_on()) return arena_rec_counted(c, cb, op, extra);
    uint32_t size = (uint32_t)((sizeof(CmdRec) + extra + 7) & ~7u);
    for (int tries = 0; !cb->mem || cb->used + size + JUMP_RESERVE > cb->size; tries++) {
        if (!cb->callback || tries == 2) {
            // The records are bigger than the driver's commands (a CmdRec per call, in the game's own memory), so a
            // list the game sized for the driver can run out with no callback to ask (one game:
            // al::MeshDrawer::createDisplayList). An overflow chunk of host memory, chained as AddCommandMemory
            // chains, freed with the game's memory it continues (ovf_retire). gfx-host work item: records in host
            // arenas and the game's memory only counted, as PowerMoonRecomp's cmdbuf.c does.
            if (!cb->mem || !nxglue_env_bool(ENV("NXGLUE_DEBUG_FEATURE:cmd_overflow"), 1)) FATAL("nvn: out of command memory (need %u)\n", size);
            uint64_t n = size + JUMP_RESERVE > 0x10000 ? size + JUMP_RESERVE : 0x10000;
            n = (n + 4095) & ~4095ull;
            uint8_t *chunk = ovf_new(n, cb->origin_lo, cb->origin_hi);
            if (!chunk) FATAL("nvn: out of host memory for a command overflow chunk\n");
            CmdRec *j = raw_rec(cb->mem + cb->used, CMD_JUMP, sizeof(CmdRec));
            j->x[0] = (uint64_t)(uintptr_t)chunk;
            cb->mem = (uint64_t)(uintptr_t)chunk;
            cb->size = n;
            cb->used = 0;
            break;
        }
        // (cmdbuf, the out-of-command-memory event, bytes wanted, callback data)
        const uint64_t args[4] = {cb->guest, 0, size + JUMP_RESERVE, cb->callback_data};
        gfxhost__call_guest(c, cb->callback, args, 4);
    }
    CmdRec *r = raw_rec(cb->mem + cb->used, op, size);
    cb->used += size;
    if ((op >= CMD_DRAW_ARRAYS && op <= CMD_DRAW_ELEMENTS_INDIRECT) || op == CMD_DRAW_TEXTURE || op == CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT ||
        op == CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT) cb->draws++;
    return r;
}

// Every record of a list is made here: a CMD_FENCE_SYNC / CMD_CALL one goes on the list's sync chain (NvnCmdBuf
// first_sync). The previous one's link is set now, after its caller filled it in (a copied record brings its source's
// link); the last one's is cleared at EndRecording.
static CmdRec *rec(GfxhostArgs *c, NvnCmdBuf *cb, uint32_t op, uint32_t extra) {
    CmdRec *r = rec_place(c, cb, op, extra);
    if (op == CMD_FENCE_SYNC || op == CMD_CALL) {
        if (cb->last_sync) ((CmdRec *)cb->last_sync)->x[NVN_SYNC_LINK] = (uint64_t)(uintptr_t)r;
        else cb->first_sync = r;
        cb->last_sync = r;
    }
    return r;
}

static void arena_begin(GfxhostArgs *c, NvnCmdBuf *cb) {
    CmdRec *r = rec(c, cb, CMD_BARRIER, 0);   // makes sure memory exists; the list starts here
    cb->start = cb->at;
    cb->begin_rec = r;
    pthread_mutex_lock(&g_list_lock);
    int i = list_lower_bound(cb->start);
    if (i < g_nlists && g_lists[i].handle == cb->start) {   // (begun there before without new memory: replaced)
        CmdArena *was = g_lists[i].arena;
        was->live--;
        g_lists[i] = (ListStart){cb->start, r, cb->arena};
        if (was != cb->arena) arena_release(was);
    } else {
        if (g_nlists == g_lists_cap) {
            int ncap = g_lists_cap ? g_lists_cap * 2 : 1024;
            ListStart *n = realloc(g_lists, (size_t)ncap * sizeof *g_lists);
            if (!n) FATAL("nvn: out of host memory for command lists\n");
            g_lists = n, g_lists_cap = ncap;
        }
        memmove(&g_lists[i + 1], &g_lists[i], (size_t)(g_nlists - i) * sizeof *g_lists);
        g_lists[i] = (ListStart){cb->start, r, cb->arena};
        g_nlists++;
    }
    atomic_fetch_add(&g_list_gen, 1);
    cb->arena->live++;
    pthread_mutex_unlock(&g_list_lock);
}
bool nvn_ct_on(void);
double nvn_ct_t(void);
unsigned long long nvn_ct_frame(void);
NVN(nvnCommandBufferBeginRecording) {  // a32: p
    NvnCmdBuf *cb = cb_of(A(0));
    if (nvn_ct_on()) LOG("[call] f%llu %.3f BeginRecording cb=%llx lr=%llx\n", nvn_ct_frame(), nvn_ct_t(), (unsigned long long)A(0), (unsigned long long)c->lr);
    cb->recording = true;
    cb->first_sync = cb->last_sync = NULL;
    if (arena_on()) { arena_begin(c, cb); if (gfxhost__core_owned) t_recording = cb->guest; return; }
    cb->begin_rec = rec(c, cb, CMD_BARRIER, 0);  // makes sure memory exists; the list starts here
    cb->start = cb->mem + cb->used - sizeof(CmdRec);
    if (gfxhost__core_owned) t_recording = cb->guest;
}
bool nvn_ct_on(void);  // (objects.c, NXGLUE_DEBUG_TRACE=call_trace)
double nvn_ct_t(void);
unsigned long long nvn_ct_frame(void);
NVN(nvnCommandBufferEndRecording) {  // a32: p
    NvnCmdBuf *cb = cb_of(A(0));
    rec(c, cb, CMD_END, 0);
    if (cb->begin_rec) {   // (the sync chain: closed, its head in the first record)
        if (cb->last_sync) ((CmdRec *)cb->last_sync)->x[NVN_SYNC_LINK] = 0;
        CmdRec *b = cb->begin_rec;
        b->x[NVN_SYNC_LINK] = (uint64_t)(uintptr_t)cb->first_sync;
        b->x[5] = NVN_SYNC_CHAIN_MAGIC;
    }
    cb->begin_rec = cb->first_sync = cb->last_sync = NULL;
    cb->recording = false;
    if (t_recording == cb->guest) t_recording = 0;
    if (nvn_ct_on()) LOG("[call] f%llu %.3f EndRecording cb=%llx handle=%llx lr=%llx\n", nvn_ct_frame(), nvn_ct_t(),
                         (unsigned long long)A(0), (unsigned long long)cb->start, (unsigned long long)c->lr);
    RET(cb->start);
}

// ---- an owner's markers (D27)
int gfxhost__core_cmdbuf_find(uint64_t guest, int *recording) {
    pthread_mutex_lock(&reg_mu);
    NvnCmdBuf *cb = reg_find_locked(guest, NULL);
    if (cb && recording) *recording = cb->recording;
    pthread_mutex_unlock(&reg_mu);
    return cb != NULL;
}
uint64_t gfxhost__core_cmdbuf_current(void) { return t_recording; }
uint64_t gfxhost__core_cmdbuf_draws(uint64_t guest) {
    pthread_mutex_lock(&reg_mu);
    NvnCmdBuf *cb = reg_find_locked(guest, NULL);
    uint64_t d = cb ? cb->draws : 0;
    pthread_mutex_unlock(&reg_mu);
    return d;
}
// (the caller keeps NVN's rule: one thread records into a buffer at a time, the owner's marker call included)
int gfxhost__core_cmdbuf_marker(uint64_t guest, const void *payload, uint32_t len) {
    if (len > GFXHOST__CORE_MARKER_MAX) return -1;
    pthread_mutex_lock(&reg_mu);
    NvnCmdBuf *cb = reg_find_locked(guest, NULL);
    pthread_mutex_unlock(&reg_mu);
    if (!cb || !cb->recording) return -1;
    uint32_t size = (uint32_t)((sizeof(CmdRec) + len + 7) & ~7u);
    CmdRec *r;
    if (arena_on()) {
        uint32_t cost = guest_cost(len);
        if (!cb->arena || cb->used + cost + GUEST_RESERVE > cb->size) return -2;   // (no guest call from the owner's thread)
        lists_overwritten(cb, cb->mem + cb->used, cb->mem + cb->used + cost);
        r = arena_rec(cb->arena, CMD_OWNER_MARKER, size);
        cb->at = cb->mem + cb->used;
        cb->used += cost;
    } else {
        if (!cb->mem || cb->used + size + JUMP_RESERVE > cb->size) return -2;   // (no guest call from the owner's thread)
        r = raw_rec(cb->mem + cb->used, CMD_OWNER_MARKER, size);
        cb->used += size;
    }
    r->x[0] = len;
    memcpy(r->extra, payload, len);
    return 0;
}
NVN(nvnCommandBufferIsRecording) { RET(cb_of(A(0))->recording); }

// ---- generic recorders
typedef struct { uint64_t x[8]; float f[4]; } Snap;
static Snap snap(GfxhostArgs *c) {
    Snap s;
    memcpy(s.x, c->x, sizeof s.x);
    for (int i = 0; i < 4; i++) s.f[i] = *(float *)GFXHOST__V(c, i);
    return s;
}
static CmdRec *record(GfxhostArgs *c, uint32_t op, uint32_t extra, Snap *s) {
    CmdRec *r = rec(c, cb_of(s->x[0]), op, extra);
    memcpy(r->x, s->x + 1, sizeof r->x);
    memcpy(r->f, s->f, sizeof r->f);
    return r;
}
// record with a copy of `len` bytes from the guest pointer in argument `arg`
static CmdRec *record_copy(GfxhostArgs *c, uint32_t op, int arg, uint32_t len) {
    Snap s = snap(c);
    CmdRec *r = record(c, op, len, &s);
    if (s.x[arg] && len) memcpy(r->extra, (void *)(uintptr_t)s.x[arg], len);
    return r;
}
#define PLAIN(name, op) NVN(name) { Snap s = snap(c); record(c, op, 0, &s); }

// ---- state binding
NVN(nvnCommandBufferBindProgram) {  // a32: ppw
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_PROGRAM, 0, &s);
    r->x[0] = s.x[1] ? (uint64_t)(uintptr_t)HOST(NvnProgram, s.x[1]) : 0;  // host program (NULL: unbind its stages)
}
NVN(nvnCommandBufferBindBlendState) { record_copy(c, CMD_BIND_BLEND, 1, 8); }  // a32: pp
NVN(nvnCommandBufferBindChannelMaskState) { record_copy(c, CMD_BIND_CHANNEL_MASK, 1, 4); }  // a32: pp
NVN(nvnCommandBufferBindColorState) { record_copy(c, CMD_BIND_COLOR, 1, 4); }  // a32: pp
NVN(nvnCommandBufferBindDepthStencilState) { record_copy(c, CMD_BIND_DEPTH_STENCIL, 1, 8); }  // a32: pp
NVN(nvnCommandBufferBindMultisampleState) { record_copy(c, CMD_BIND_MULTISAMPLE, 1, 0x18); }  // a32: pp
NVN(nvnCommandBufferBindPolygonState) { record_copy(c, CMD_BIND_POLYGON, 1, 4); }  // a32: pp
NVN(nvnCommandBufferBindVertexAttribState) { record_copy(c, CMD_BIND_VERTEX_ATTRIB, 2, (uint32_t)A(1) * 4); }  // a32: pwp
NVN(nvnCommandBufferBindVertexStreamState) { record_copy(c, CMD_BIND_VERTEX_STREAM, 2, (uint32_t)A(1) * 8); }  // a32: pwp

// (cmd, first, count, const NVNbufferRange*) and the single-binding forms
NVN(nvnCommandBufferBindVertexBuffers) {  // a32: pwwp
    gfxhost__region_use_ranges((const void *)(uintptr_t)A(3), A(2), RGN_USE_VERTEX);
    if (gfxhost__gml()) gfxhost__gml_ranges(GML_VERTEX, (const void *)(uintptr_t)A(3), A(2));
    record_copy(c, CMD_BIND_VERTEX_BUFFERS, 3, (uint32_t)A(2) * 16);
}
NVN(nvnCommandBufferBindVertexBuffer) {  // a32: pwDw
    gfxhost__region_use(AD(2), RGN_USE_VERTEX);
    if (gfxhost__gml()) gfxhost__gml_range(GML_VERTEX, AD(2), A(3));
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_VERTEX_BUFFERS, 16, &s);
    r->x[0] = s.x[1]; r->x[1] = 1;
    memcpy(r->extra, &s.x[2], 16);
}
// (cmd, stage, first, count, const NVNbufferRange*)
NVN(nvnCommandBufferBindUniformBuffers) {  // a32: pwwwp
    gfxhost__region_use_ranges((const void *)(uintptr_t)A(4), A(3), RGN_USE_UNIFORM);
    if (gfxhost__gml()) gfxhost__gml_ranges(GML_UNIFORM, (const void *)(uintptr_t)A(4), A(3));
    record_copy(c, CMD_BIND_UNIFORM_BUFFERS, 4, (uint32_t)A(3) * 16);
}
NVN(nvnCommandBufferBindUniformBuffer) {  // a32: pwwDw
    gfxhost__region_use(AD(3), RGN_USE_UNIFORM);
    if (gfxhost__gml()) gfxhost__gml_range(GML_UNIFORM, AD(3), A(4));
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_UNIFORM_BUFFERS, 16, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 16);
}
NVN(nvnCommandBufferBindStorageBuffers) {  // a32: pwwwp
    gfxhost__region_use_ranges((const void *)(uintptr_t)A(4), A(3), RGN_USE_STORAGE);
    if (gfxhost__gml()) gfxhost__gml_ranges(GML_STORAGE, (const void *)(uintptr_t)A(4), A(3));
    record_copy(c, CMD_BIND_STORAGE_BUFFERS, 4, (uint32_t)A(3) * 16);
}
NVN(nvnCommandBufferBindStorageBuffer) {  // a32: pwwDw
    gfxhost__region_use(AD(3), RGN_USE_STORAGE);
    if (gfxhost__gml()) gfxhost__gml_range(GML_STORAGE, AD(3), A(4));
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_STORAGE_BUFFERS, 16, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 16);
}
// (cmd, stage, first, count, const handle*)
NVN(nvnCommandBufferBindTextures) { record_copy(c, CMD_BIND_TEXTURES, 4, (uint32_t)A(3) * 8); }  // a32: pwwwp
NVN(nvnCommandBufferBindTexture) {  // a32: pwwD
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_TEXTURES, 8, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 8);
}
NVN(nvnCommandBufferBindImages) { record_copy(c, CMD_BIND_IMAGES, 4, (uint32_t)A(3) * 8); }  // a32: pwwwp
NVN(nvnCommandBufferBindImage) {  // a32: pwwD
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_IMAGES, 8, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 8);
}
NVN(nvnCommandBufferBindSeparateTextures) { record_copy(c, CMD_BIND_SEPARATE_TEXTURES, 4, (uint32_t)A(3) * 8); }  // a32: pwwwp
NVN(nvnCommandBufferBindSeparateTexture) {  // a32: pwwD
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_SEPARATE_TEXTURES, 8, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 8);
}
NVN(nvnCommandBufferBindSeparateSamplers) { record_copy(c, CMD_BIND_SEPARATE_SAMPLERS, 4, (uint32_t)A(3) * 8); }  // a32: pwwwp
// The Deferred forms (NVN 55) come in two calling forms.
// - The array form: the game passes its handles (or NVNbufferRanges) in the last argument, as for the plain binds.
//   The driver reads the array when the commands are submitted; here it is read at recording, like the forms above.
//   SuperMarioWonderRecomp (BelmanteGu, MIT; runtime/src/nvn/nvn_binds.cpp) tried reading one game's at submit and replay
//   and kept reading at recording: the submit read fixed nothing it could see and multiplied the render passes.
// - The returned-buffer form (newer SDKs; nxrt, fedebuonco, Unlicense: runtime/nvn/cmdbuf.c record_deferred, seen on
//   Tomodachi Life): the game passes no array (below the first 64 KB: no guest pointer is there) and takes x0 back as a
//   buffer it fills after the call, before it submits; its writer puts one byte at the buffer's start and the elements
//   from buffer + 1 on. Without this form x0 came back unchanged (the command buffer object) and the game wrote its
//   handles over that. Here the bind's record carries the room (the elements plus slack, zeroed) and x0 is the record's
//   data minus one byte, so the elements land where the executor reads the record's data when it translates the list
//   (a record lives until the game's memory for it is given again, after the fence the queue contract ties to it). The
//   byte in front is the top byte of the record's last float argument, which no bind reads. The buffer-range forms do
//   not mark their ranges' regions at recording in this form (the plain forms' region / gml use): not written yet.
#define DEFERRED_RET_SLACK 0x100u   // (nxrt: 0x100 + count * element; a writer whose cursor starts past 1 stays inside)
static void deferred_form_note(unsigned id, const char *name, bool ret_form) {
    static _Atomic unsigned seen;   // bit 2 * id + form: each form of each entry point logged once
    unsigned bit = 1u << (2 * id + (ret_form ? 1 : 0));
    if (atomic_fetch_or(&seen, bit) & bit) return;
    LOG("[nvn] nvnCommandBufferBind%sDeferred: %s form\n", name, ret_form ? "returned-buffer" : "array");
}
// (cmd, [stage,] first, count, src): the count in argument count_arg, the array in the next; elem bytes per element.
// binds = false: recorded as a bind of no slots (no caller since separate samplers bind, 12-01)
static void bind_deferred(GfxhostArgs *c, unsigned id, const char *name, uint32_t op, int count_arg, uint32_t elem,
                          bool binds, void (*plain)(GfxhostArgs *)) {
    if (A(count_arg + 1) >= 0x10000) {
        deferred_form_note(id, name, false);
        if (binds && elem == 8 && count_arg == 3 && (op == CMD_BIND_TEXTURES || op == CMD_BIND_IMAGES)) {
            CmdRec *r = record_copy(c, op, 4, (uint32_t)A(3) * 8);   // (as the plain form: the copy at recording)
            r->x[4] = DEFERRED_ARRAY_TAG;
            return;
        }
        if (plain) plain(c);
        return;
    }
    deferred_form_note(id, name, true);
    uint32_t n = (uint32_t)A(count_arg);
    if (n > 0x1000) n = 0x1000;   // (more than any stage has; keeps the record size in range)
    uint32_t len = n * elem + DEFERRED_RET_SLACK;
    Snap s = snap(c);
    CmdRec *r = record(c, op, len, &s);
    memset(r->extra, 0, len);
    if (!binds) r->x[count_arg - 1] = 0;
    uint64_t buf = (uint64_t)(uintptr_t)r->extra - 1;
    if (gfxhost__guest_ilp32 && (buf >> 32)) {   // (a 32-bit guest cannot reach the record: no buffer, nothing bound)
        static _Atomic int warned;
        if (!warned++) LOG("[nvn] nvnCommandBufferBind%sDeferred: returned-buffer form, record above 4 GB on a 32-bit guest (0 returned)\n", name);
        r->x[count_arg - 1] = 0;
        RET(0);
        return;
    }
    RET(buf);
}
NVN(nvnCommandBufferBindTexturesDeferred) {  // a32: pwwwp
    bind_deferred(c, 0, "Textures", CMD_BIND_TEXTURES, 3, 8, true, gfxhost__p_nvnCommandBufferBindTextures);
}
NVN(nvnCommandBufferBindImagesDeferred) {  // a32: pwwwp
    bind_deferred(c, 1, "Images", CMD_BIND_IMAGES, 3, 8, true, gfxhost__p_nvnCommandBufferBindImages);
}
NVN(nvnCommandBufferBindUniformBuffersDeferred) {  // a32: pwwwp
    bind_deferred(c, 2, "UniformBuffers", CMD_BIND_UNIFORM_BUFFERS, 3, 16, true, gfxhost__p_nvnCommandBufferBindUniformBuffers);
}
NVN(nvnCommandBufferBindStorageBuffersDeferred) {  // a32: pwwwp
    bind_deferred(c, 3, "StorageBuffers", CMD_BIND_STORAGE_BUFFERS, 3, 16, true, gfxhost__p_nvnCommandBufferBindStorageBuffers);
}
NVN(nvnCommandBufferBindSeparateTexturesDeferred) {  // a32: pwwwp
    bind_deferred(c, 4, "SeparateTextures", CMD_BIND_SEPARATE_TEXTURES, 3, 8, true, gfxhost__p_nvnCommandBufferBindSeparateTextures);
}
NVN(nvnCommandBufferBindSeparateSamplersDeferred) {  // a32: pwwwp
    bind_deferred(c, 5, "SeparateSamplers", CMD_BIND_SEPARATE_SAMPLERS, 3, 8, true, gfxhost__p_nvnCommandBufferBindSeparateSamplers);
}
// (cmd, first, count, const NVNbufferRange*): named by none of our ports' games (string census of their main modules,
// 11-17); nxrt binds Tomodachi Life's vertex buffers through it
NVN(nvnCommandBufferBindVertexBuffersDeferred) {  // a32: pwwp
    bind_deferred(c, 6, "VertexBuffers", CMD_BIND_VERTEX_BUFFERS, 2, 16, true, gfxhost__p_nvnCommandBufferBindVertexBuffers);
}
NVN(nvnCommandBufferBindSeparateSampler) {  // a32: pwwD
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_SEPARATE_SAMPLERS, 8, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 8);
}
// Transform feedback (exec.c xfb_*). BindTransformFeedbackBuffers(cmd, first, count, const NVNbufferRange *ranges):
// ranges = {u64 address, u64 size}[count]; BindTransformFeedbackBuffer(cmd, index, address, size): one of them.
NVN(nvnCommandBufferBindTransformFeedbackBuffers) {  // a32: pwwp
    uint32_t n = (uint32_t)A(2) > 4 ? 4 : (uint32_t)A(2);
    CmdRec *r = record_copy(c, CMD_XFB_BIND, 3, n * 16);
    r->x[1] = n;
}
NVN(nvnCommandBufferBindTransformFeedbackBuffer) {  // a32: pwDD
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_XFB_BIND, 16, &s);
    uint64_t range[2] = {s.x[2], s.x[3]};
    r->x[1] = 1;
    memcpy(r->extra, range, sizeof range);
}
NVN(nvnCommandBufferBindCoverageModulationTable) { (void)c; }

NVN(nvnCommandBufferSetTexturePool) {  // a32: pp
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_SET_TEXTURE_POOL, 0, &s);
    r->x[0] = (uint64_t)(uintptr_t)HOST(NvnDescPool, s.x[1]);
}
NVN(nvnCommandBufferSetSamplerPool) {  // a32: pp
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_SET_SAMPLER_POOL, 0, &s);
    r->x[0] = (uint64_t)(uintptr_t)HOST(NvnDescPool, s.x[1]);
}

// SetRenderTargets(cmd, n, colors[], colorViews[], depth, depthView)
// extra: { u64 tex[8]; NvnTextureView views[8]; u8 has_view[8]; u64 depth; NvnTextureView dview; u8 has_dview }
typedef struct {
    uint64_t tex[8];
    NvnTextureView views[8];
    uint8_t has_view[8];
    uint64_t depth;
    NvnTextureView dview;
    uint8_t has_dview;
} RtRec;
NVN(nvnCommandBufferSetRenderTargets) {  // a32: pwpppp
    Snap s = snap(c);
    int n = (int)s.x[1];
    if (n > 8) n = 8;
    RtRec rt = {0};
    const void *colors = (const void *)(uintptr_t)s.x[2], *views = (const void *)(uintptr_t)s.x[3];
    for (int i = 0; i < n; i++) {
        uint64_t color = colors ? gfxhost__guest_ptr_at(colors, (uint32_t)i) : 0;
        uint64_t view = views ? gfxhost__guest_ptr_at(views, (uint32_t)i) : 0;
        rt.tex[i] = color ? (uint64_t)(uintptr_t)nvn_tex_of(color) : 0;
        if (view) {
            rt.has_view[i] = 1;
            nvn_view_load(&rt.views[i], (const void *)(uintptr_t)view);
            nvn_texture_note_view((NvnTexture *)(uintptr_t)rt.tex[i], &rt.views[i]);
        }
    }
    rt.depth = s.x[4] ? (uint64_t)(uintptr_t)nvn_tex_of(s.x[4]) : 0;
    if (s.x[5]) {
        rt.has_dview = 1;
        nvn_view_load(&rt.dview, (const void *)(uintptr_t)s.x[5]);
        nvn_texture_note_view((NvnTexture *)(uintptr_t)rt.depth, &rt.dview);
    }
    for (int i = 0; i < n; i++)
        if (rt.tex[i]) gfxhost__region_use(((NvnTexture *)(uintptr_t)rt.tex[i])->addr, RGN_USE_RT);
    {   // (the 3D texture log: a 3D texture bound as a colour target, and which slice its view names)
        extern void vk_tex3d_log(const NvnTexture *, const char *, const void *, uint64_t);
        for (int i = 0; i < n; i++)
            if (rt.tex[i] && ((NvnTexture *)(uintptr_t)rt.tex[i])->target == 2) {
                char w[96];
                snprintf(w, sizeof w, "colour target %d of %d (view %d: layer %u+%u)", i, n, rt.has_view[i],
                         rt.views[i].min_layer, rt.views[i].num_layers);
                vk_tex3d_log((NvnTexture *)(uintptr_t)rt.tex[i], w, NULL, 0);
            }
    }
    if (rt.depth) gfxhost__region_use(((NvnTexture *)(uintptr_t)rt.depth)->addr, RGN_USE_RT);
    CmdRec *r = record(c, CMD_SET_RENDER_TARGETS, sizeof rt, &s);
    r->x[0] = (uint64_t)n;
    memcpy(r->extra, &rt, sizeof rt);
}

// viewports/scissors/depth ranges
NVN(nvnCommandBufferSetViewports) { record_copy(c, CMD_SET_VIEWPORTS, 3, (uint32_t)A(2) * 16); }  // a32: pwwp
NVN(nvnCommandBufferSetViewport) {  // a32: pwwww
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_SET_VIEWPORTS, 16, &s);
    float v[4] = {(float)(int32_t)s.x[1], (float)(int32_t)s.x[2], (float)(int32_t)s.x[3], (float)(int32_t)s.x[4]};
    r->x[0] = 0; r->x[1] = 1;
    memcpy(r->extra, v, 16);
}
NVN(nvnCommandBufferSetScissors) { record_copy(c, CMD_SET_SCISSORS, 3, (uint32_t)A(2) * 16); }  // a32: pwwp
NVN(nvnCommandBufferSetScissor) {  // a32: pwwww
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_SET_SCISSORS, 16, &s);
    int32_t v[4] = {(int32_t)s.x[1], (int32_t)s.x[2], (int32_t)s.x[3], (int32_t)s.x[4]};
    r->x[0] = 0; r->x[1] = 1;
    memcpy(r->extra, v, 16);
}
NVN(nvnCommandBufferSetDepthRanges) { record_copy(c, CMD_SET_DEPTH_RANGES, 3, (uint32_t)A(2) * 8); }  // a32: pwwp
NVN(nvnCommandBufferSetDepthRange) {  // a32: p
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_SET_DEPTH_RANGES, 8, &s);
    r->x[0] = 0; r->x[1] = 1;
    memcpy(r->extra, s.f, 8);
}
NVN(nvnCommandBufferSetBlendColor) { record_copy(c, CMD_SET_BLEND_COLOR, 1, 16); }  // a32: pp
NVN(nvnCommandBufferSetStencilRef) { Snap s = snap(c); CmdRec *r = record(c, CMD_SET_STENCIL, 0, &s); r->x[6] = 0; }  // a32: pww
NVN(nvnCommandBufferSetStencilMask) { Snap s = snap(c); CmdRec *r = record(c, CMD_SET_STENCIL, 0, &s); r->x[6] = 1; }  // a32: pww
NVN(nvnCommandBufferSetStencilValueMask) { Snap s = snap(c); CmdRec *r = record(c, CMD_SET_STENCIL, 0, &s); r->x[6] = 2; }  // a32: pww
PLAIN(nvnCommandBufferSetPrimitiveRestart, CMD_SET_PRIMITIVE_RESTART)  // a32: pww
PLAIN(nvnCommandBufferSetAlphaRef, CMD_SET_ALPHA_REF)  // a32: p
PLAIN(nvnCommandBufferSetDepthBounds, CMD_SET_DEPTH_BOUNDS)  // a32: pw
PLAIN(nvnCommandBufferSetPolygonOffsetClamp, CMD_SET_POLYGON_OFFSET)  // a32: p
PLAIN(nvnCommandBufferSetLineWidth, CMD_SET_LINE_WIDTH)  // a32: p
PLAIN(nvnCommandBufferSetPointSize, CMD_SET_POINT_SIZE)  // a32: p
PLAIN(nvnCommandBufferSetSampleMask, CMD_SET_SAMPLE_MASK)  // a32: pw
PLAIN(nvnCommandBufferSetRenderEnable, CMD_SET_RENDER_ENABLE)  // a32: pw
NVN(nvnCommandBufferSetRenderEnableConditional) { (void)c; }
PLAIN(nvnCommandBufferSetDepthClamp, CMD_SET_DEPTH_CLAMP)  // a32: pw
NVN(nvnCommandBufferSetRasterizerDiscard) { (void)c; }
NVN(nvnCommandBufferSetConservativeRasterEnable) { (void)c; }
NVN(nvnCommandBufferSetConservativeRasterDilate) { (void)c; }
NVN(nvnCommandBufferSetSubpixelPrecisionBias) { (void)c; }
NVN(nvnCommandBufferSetViewportSwizzles) { (void)c; }
NVN(nvnCommandBufferSetStencilCullCriteria) { (void)c; }
NVN(nvnCommandBufferSetColorReductionEnable) { (void)c; }
NVN(nvnCommandBufferSetColorReductionThresholds) { (void)c; }
NVN(nvnCommandBufferSetTiledCacheAction) { (void)c; }
NVN(nvnCommandBufferSetTiledCacheTileSize) { (void)c; }
NVN(nvnCommandBufferSetShaderScratchMemory) { (void)c; }
NVN(nvnCommandBufferSetPatchSize) { (void)c; }
NVN(nvnCommandBufferSetInnerTessellationLevels) { (void)c; }
NVN(nvnCommandBufferSetOuterTessellationLevels) { (void)c; }
NVN(nvnCommandBufferSetProgramSubroutines) { (void)c; }
NVN(nvnCommandBufferSaveZCullData) { (void)c; }
NVN(nvnCommandBufferRestoreZCullData) { (void)c; }
NVN(nvnCommandBufferSetZCullZF32CompressionEnable) { (void)c; }  // (ZCull: none here, as Save / RestoreZCullData)
NVN(nvnCommandBufferInsertCheckpointStatic) { (void)c; }  // (debug checkpoints: none here)
NVN(nvnCommandBufferOverrideSubtileSize) { (void)c; }     // (tiled-cache subtiles: none here; nvnProgramGetSubtileSize)
// The provoking vertex of flat varyings. Not applied: pipelines keep Vulkan's first-vertex convention (choosing it per
// pipeline needs VK_EXT_provoking_vertex, which the device does not enable). Logged once per mode the game asks for.
NVN(nvnCommandBufferSetProvokingVertexMode) {  // a32: pw
    static uint32_t said;
    uint32_t m = (uint32_t)A(1);
    if (m < 32 && !(said & 1u << m)) said |= 1u << m, LOG("[nvn] SetProvokingVertexMode %u: not applied (Vulkan's first vertex; logged once)\n", m);
}

static uint64_t copy_row_stride, copy_image_stride;
GFXHOST_ON_RESET(cmdbuf_reset) { copy_row_stride = copy_image_stride = 0; }
NVN(nvnCommandBufferSetCopyRowStride) {  // a32: ps
    Snap s = snap(c);
    copy_row_stride = s.x[1];
    CmdRec *r = record(c, CMD_SET_COPY_STRIDES, 0, &s);
    r->x[0] = copy_row_stride; r->x[1] = copy_image_stride;
}
NVN(nvnCommandBufferSetCopyImageStride) {  // a32: ps
    Snap s = snap(c);
    copy_image_stride = s.x[1];
    CmdRec *r = record(c, CMD_SET_COPY_STRIDES, 0, &s);
    r->x[0] = copy_row_stride; r->x[1] = copy_image_stride;
}
NVN(nvnCommandBufferGetCopyRowStride) { RET(copy_row_stride); }
NVN(nvnCommandBufferGetCopyImageStride) { RET(copy_image_stride); }

// ---- clears
NVN(nvnCommandBufferClearColor) { CmdRec *r = record_copy(c, CMD_CLEAR_COLOR, 2, 16); r->x[5] = 0; }  // a32: pwpw; (kind 0 = float; x[5] would otherwise hold the guest's stale x6 and split the clear_pipeline key)
NVN(nvnCommandBufferClearColori) { CmdRec *r = record_copy(c, CMD_CLEAR_COLOR, 2, 16); r->x[5] = 1; }  // a32: pwpw
NVN(nvnCommandBufferClearColorui) { CmdRec *r = record_copy(c, CMD_CLEAR_COLOR, 2, 16); r->x[5] = 2; }  // a32: pwpw
PLAIN(nvnCommandBufferClearDepthStencil, CMD_CLEAR_DEPTH_STENCIL)  // a32: pwww
// ClearTexture(cmd, texture, view, region, color, mask)
typedef struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; float color[4]; } ClearTexRec;
static void clear_texture(GfxhostArgs *c, int kind) {
    Snap s = snap(c);
    ClearTexRec ct = {0};
    ct.tex = (uint64_t)(uintptr_t)nvn_tex_of(s.x[1]);
    if (s.x[2]) { ct.has_view = 1; nvn_view_load(&ct.view, (const void *)(uintptr_t)s.x[2]); nvn_texture_note_view((NvnTexture *)(uintptr_t)ct.tex, &ct.view); }
    if (s.x[3]) memcpy(ct.region, (void *)(uintptr_t)s.x[3], sizeof ct.region);
    if (s.x[4]) memcpy(ct.color, (void *)(uintptr_t)s.x[4], 16);
    CmdRec *r = record(c, CMD_CLEAR_TEXTURE, sizeof ct, &s);
    r->x[6] = (uint64_t)kind;
    memcpy(r->extra, &ct, sizeof ct);
}
NVN(nvnCommandBufferClearTexture) { clear_texture(c, 0); }  // a32: pppppw
NVN(nvnCommandBufferClearTexturei) { clear_texture(c, 1); }  // a32: pppppw
NVN(nvnCommandBufferClearTextureui) { clear_texture(c, 2); }  // a32: pppppw
PLAIN(nvnCommandBufferClearBuffer, CMD_CLEAR_BUFFER)  // a32: pDww
// DiscardColor(cmdbuf, index): the target's contents become undefined. On the Switch a discarded (compressed)
// target reads back cleared; areas the game then leaves undrawn (e.g. a pit after a floor tile falls away) stay
// black there. Executed as a clear to (0,0,0,0) (exec.c CMD_DISCARD_COLOR; NXGLUE_DEBUG_FEATURE=keep_discard=1: old no-op
// behaviour).
NVN(nvnCommandBufferDiscardColor) {  // a32: pw
    static int keep = -1, logged;
    if (keep < 0) keep = gfxhost__env_on("NXGLUE_DEBUG_FEATURE:keep_discard", 0);
    if (logged < 5) { logged++; LOG("[nvn] DiscardColor index %llu%s\n", (unsigned long long)c->x[1], keep ? " (kept)" : " -> clear"); }
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_DISCARD_COLOR, 0, &s);
    (void)r;  // (x[0]: the index)
}
// DiscardDepthStencil(cmdbuf): the depth / stencil target's contents become undefined. Kept (exec.c
// CMD_DISCARD_DEPTH_STENCIL: the tile census counts it)
NVN(nvnCommandBufferDiscardDepthStencil) { Snap s = snap(c); record(c, CMD_DISCARD_DEPTH_STENCIL, 0, &s); }  // a32: p

// ---- draws (all integer arguments fit in x1..x7)
// Diagnostic only (NXGLUE_DEBUG_TEST=diag_skip_draws=1, measurement, never a default): every draw entry returns at once, before
// the snapshot and the record, so no draw is translated, recorded or run; clears, copies and dispatches are untouched.
// Read once; one cached branch per draw. It gives the fps ceiling of all draw-path work.
static int diag_skip_draws(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:diag_skip_draws");
        on = e ? atoi(e) != 0 : 0;
        if (on) LOG("[nvn] NXGLUE_DEBUG_TEST=diag_skip_draws=1: every draw is skipped (diagnostic, the image is not rendered)\n");
    }
    return on;
}
#define SKIP_DRAW() do { if (diag_skip_draws()) return; } while (0)
NVN(nvnCommandBufferDrawArrays) { SKIP_DRAW(); Snap s = snap(c); CmdRec *r = record(c, CMD_DRAW_ARRAYS, 0, &s); r->x[3] = 0; r->x[4] = 1; }  // a32: pwww
NVN(nvnCommandBufferDrawArraysInstanced) { SKIP_DRAW(); Snap s = snap(c); record(c, CMD_DRAW_ARRAYS, 0, &s); }  // a32: pwwwww
// Debug: NXGLUE_DEBUG_LOG=trace_count=<n> logs the guest call chain of indexed draws with n indices.
static void trace_draw(GfxhostArgs *c, uint64_t count) {
    static long want = -2;
    if (want == -2) want = gfxhost__getenv("NXGLUE_DEBUG_LOG:trace_count") ? atol(gfxhost__getenv("NXGLUE_DEBUG_LOG:trace_count")) : -1;
    if (want < 0 || (long)count != want) return;
    static int n;
    if (n++ > 40) return;
    LOG("[trace] draw count %llu lr %llx chain:", (unsigned long long)count, (unsigned long long)c->lr);
    uint64_t fp = c->fp;
    // (the frames are read where the port's guest regions are: a port that wants the walk gives its whole guest window,
    // stack included, as a region; M1b, item 8)
    // (a frame record is {fp, lr}: two pointers, 4 bytes each for an ILP32 guest)
    const uint64_t align = gfxhost__guest_ilp32 ? 3 : 7;
    for (int i = 0; i < 14 && gfxhost__core_in_regions(fp) && gfxhost__core_in_regions(fp + 15) && (fp & align) == 0; i++) {
        const void *rec = (const void *)(uintptr_t)fp;
        uint64_t next = gfxhost__guest_ptr_at(rec, 0), lr = gfxhost__guest_ptr_at(rec, 1);
        LOG(" %llx", (unsigned long long)lr);
        if (next <= fp) break;
        fp = next;
    }
    LOG("\n");
}

NVN(nvnCommandBufferDrawElements) {  // a32: pwwwD
    SKIP_DRAW();
    gfxhost__region_use(AD(4), RGN_USE_INDEX); if (gfxhost__gml()) gfxhost__gml_range(GML_INDEX, AD(4), 0);
    trace_draw(c, c->x[3]);
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_DRAW_ELEMENTS, 0, &s);
    r->x[4] = 0; r->x[5] = 0; r->x[6] = 1;  // base vertex, base instance, instances
}
NVN(nvnCommandBufferDrawElementsBaseVertex) {  // a32: pwwwDw
    SKIP_DRAW();
    gfxhost__region_use(AD(4), RGN_USE_INDEX); if (gfxhost__gml()) gfxhost__gml_range(GML_INDEX, AD(4), 0);
    trace_draw(c, c->x[3]);
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_DRAW_ELEMENTS, 0, &s);
    r->x[5] = 0; r->x[6] = 1;
}
NVN(nvnCommandBufferDrawElementsInstanced) { SKIP_DRAW(); gfxhost__region_use(AD(4), RGN_USE_INDEX); if (gfxhost__gml()) gfxhost__gml_range(GML_INDEX, AD(4), 0); trace_draw(c, c->x[3]); Snap s = snap(c); record(c, CMD_DRAW_ELEMENTS, 0, &s); }  // a32: pwwwDwww
NVN(nvnCommandBufferDrawArraysIndirect) { SKIP_DRAW(); Snap s = snap(c); record(c, CMD_DRAW_ARRAYS_INDIRECT, 0, &s); }  // a32: pwD
NVN(nvnCommandBufferDrawElementsIndirect) { SKIP_DRAW(); gfxhost__region_use(AD(3), RGN_USE_INDEX); Snap s = snap(c); record(c, CMD_DRAW_ELEMENTS_INDIRECT, 0, &s); }  // a32: pwwDD
// (cmd, mode, indirect, count buffer, most draws, stride) / (cmd, mode, index type, index buffer, indirect, count buffer,
// most draws, stride): exec.c ind_draw
NVN(nvnCommandBufferMultiDrawArraysIndirectCount) { SKIP_DRAW(); Snap s = snap(c); record(c, CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT, 0, &s); }  // a32: pwDDww
NVN(nvnCommandBufferMultiDrawElementsIndirectCount) { SKIP_DRAW(); gfxhost__region_use(AD(3), RGN_USE_INDEX); Snap s = snap(c); record(c, CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT, 0, &s); }  // a32: pwwDDDww
NVN(nvnCommandBufferDrawTransformFeedback) { (void)c; }
NVN(nvnCommandBufferDrawTexture) { (void)c; }
PLAIN(nvnCommandBufferDispatchCompute, CMD_DISPATCH)  // a32: pwww
PLAIN(nvnCommandBufferDispatchComputeIndirect, CMD_DISPATCH_INDIRECT)  // a32: pD
// (cmd, control buffer address): the buffer the driver keeps the capture's progress in (exec.c xfb_*)
PLAIN(nvnCommandBufferBeginTransformFeedback, CMD_XFB_BEGIN)  // a32: pD
PLAIN(nvnCommandBufferEndTransformFeedback, CMD_XFB_END)  // a32: pD
PLAIN(nvnCommandBufferPauseTransformFeedback, CMD_XFB_PAUSE)  // a32: pD
PLAIN(nvnCommandBufferResumeTransformFeedback, CMD_XFB_RESUME)  // a32: pD

// ---- copies
typedef struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; } TexRef;
static void tex_ref(TexRef *t, uint64_t tex, uint64_t view, uint64_t region) {
    t->tex = tex ? (uint64_t)(uintptr_t)nvn_tex_of(tex) : 0;
    if (view) { t->has_view = 1; nvn_view_load(&t->view, (const void *)(uintptr_t)view); nvn_texture_note_view((NvnTexture *)(uintptr_t)t->tex, &t->view); }
    if (region) memcpy(t->region, (void *)(uintptr_t)region, sizeof t->region);
}
NVN(nvnCommandBufferCopyBufferToTexture) {  // a32: pDpppw; (cmd, src, dst, dstView, dstRegion, flags)
    Snap s = snap(c);
    TexRef t = {0};
    tex_ref(&t, s.x[2], s.x[3], s.x[4]);
    gfxhost__region_use(s.x[1], RGN_USE_COPY_SRC);
    if (t.tex) gfxhost__region_use(((NvnTexture *)(uintptr_t)t.tex)->addr, RGN_USE_COPY_DST);
    CmdRec *r = record(c, CMD_COPY_BUFFER_TO_TEXTURE, sizeof t, &s);
    memcpy(r->extra, &t, sizeof t);
}
NVN(nvnCommandBufferCopyTextureToBuffer) {  // a32: ppppDw; (cmd, src, srcView, srcRegion, dst, flags)
    Snap s = snap(c);
    TexRef t = {0};
    tex_ref(&t, s.x[1], s.x[2], s.x[3]);
    gfxhost__region_use(s.x[4], RGN_USE_COPY_DST);
    CmdRec *r = record(c, CMD_COPY_TEXTURE_TO_BUFFER, sizeof t, &s);
    memcpy(r->extra, &t, sizeof t);
}
NVN(nvnCommandBufferCopyTextureToTexture) {  // a32: pppppppw; (cmd, src, srcView, srcRegion, dst, dstView, dstRegion, flags)
    Snap s = snap(c);
    TexRef t[2] = {{0}};
    tex_ref(&t[0], s.x[1], s.x[2], s.x[3]);
    tex_ref(&t[1], s.x[4], s.x[5], s.x[6]);
    CmdRec *r = record(c, CMD_COPY_TEXTURE_TO_TEXTURE, sizeof t, &s);
    memcpy(r->extra, t, sizeof t);
}
NVN(nvnCommandBufferCopyBufferToBuffer) {  // a32: pDDww; (cmd, src, dst, size, flags)
    Snap s = snap(c);
    gfxhost__region_use(s.x[1], RGN_USE_COPY_SRC);
    gfxhost__region_use(s.x[2], RGN_USE_COPY_DST);
    record(c, CMD_COPY_BUFFER_TO_BUFFER, 0, &s);
}
NVN(nvnCommandBufferDownsample) {  // a32: ppp
    Snap s = snap(c);
    TexRef t[2] = {{0}};
    tex_ref(&t[0], s.x[1], 0, 0);
    tex_ref(&t[1], s.x[2], 0, 0);
    CmdRec *r = record(c, CMD_DOWNSAMPLE, sizeof t, &s);
    memcpy(r->extra, t, sizeof t);
}
NVN(nvnCommandBufferDownsampleTextureView) {  // a32: ppppp
    Snap s = snap(c);
    TexRef t[2] = {{0}};
    tex_ref(&t[0], s.x[1], s.x[2], 0);
    tex_ref(&t[1], s.x[3], s.x[4], 0);
    CmdRec *r = record(c, CMD_DOWNSAMPLE, sizeof t, &s);
    memcpy(r->extra, t, sizeof t);
}
NVN(nvnCommandBufferTiledDownsample) { (void)c; }
NVN(nvnCommandBufferTiledDownsampleTextureView) { (void)c; }
NVN(nvnCommandBufferResolveDepthBuffer) { (void)c; }
// UpdateUniformBuffer(cmd, buffer, size, offset, dataSize, data)
NVN(nvnCommandBufferUpdateUniformBuffer) { record_copy(c, CMD_UPDATE_UNIFORM_BUFFER, 5, (uint32_t)A(4)); }  // a32: pDwswp

// ---- synchronization and misc
NVN(nvnCommandBufferFenceSync) {  // a32: ppww
    // work executes at submit time, so the sync is satisfied once this list has run
    Snap s = snap(c);
    record(c, CMD_FENCE_SYNC, 0, &s);
}
PLAIN(nvnCommandBufferWaitSync, CMD_WAIT_SYNC)  // a32: pp
PLAIN(nvnCommandBufferBarrier, CMD_BARRIER)  // a32: pw
PLAIN(nvnCommandBufferSignalEvent, CMD_SIGNAL_EVENT)  // a32: ppwwww
PLAIN(nvnCommandBufferWaitEvent, CMD_WAIT_EVENT)  // a32: ppww
PLAIN(nvnCommandBufferReportCounter, CMD_REPORT_COUNTER)  // a32: pwD
NVN(nvnCommandBufferReportValue) { (void)c; }
PLAIN(nvnCommandBufferResetCounter, CMD_RESET_COUNTER)  // a32: pw; (only SAMPLES_PASSED's report count uses it: exec.c)
NVN(nvnCommandBufferCallCommands) {  // a32: pwp
    CmdRec *r = record_copy(c, CMD_CALL, 2, (uint32_t)A(1) * 8);
    const uint64_t *h = (const uint64_t *)r->extra;
    for (uint64_t i = 0; i < r->x[0]; i++)
        if (!h[i]) {   // (the executor skips a null list: exec_list)
            static _Atomic int warned;
            if (warned++ < 16) LOG("[nvn] CallCommands: handle %llu of %llu is null (lr %llx)\n", (unsigned long long)i,
                                   (unsigned long long)r->x[0], (unsigned long long)c->lr);
        }
}
// CopyCommands(cmd, count, const handles*): the lists' commands themselves, copied in, as the driver copies them. The
// source lists' memory may be reused as soon as this returns (one game rewrites it within a frame or
// two), so a call record (what CallCommands records) would run whatever was recorded there next, or a list since
// freed (a null record: exec_list SIGSEGV). Same approach as PowerMoonRecomp's cmdbuf.c (MIT). NXGLUE_DEBUG_TEST=copy_cmds_call=1:
// the old behaviour (a call record).
NVN(nvnCommandBufferCopyCommands) {  // a32: pwp
    if (nxglue_env_bool(ENV("NXGLUE_DEBUG_TEST:copy_cmds_call"), 0)) { record_copy(c, CMD_CALL, 2, (uint32_t)A(1) * 8); return; }
    NvnCmdBuf *cb = cb_of(A(0));
    uint64_t n = (uint32_t)A(1), hv[16], *handles = n <= 16 ? hv : malloc(n * 8);
    if (!handles) FATAL("nvn: CopyCommands: out of host memory\n");
    if (n) memcpy(handles, AP(2), n * 8);   // (snapshot: rec() below may call the guest for memory)
    for (uint64_t i = 0; i < n; i++)
        for (const CmdRec *r = gfxhost__cmd_list(handles[i]); r && r->op != CMD_END;) {
            if (r->op == CMD_JUMP) { r = (const CmdRec *)(uintptr_t)r->x[0]; continue; }
            CmdRec *d = rec(c, cb, r->op, r->size - (uint32_t)sizeof(CmdRec));
            memcpy(d, r, r->size);
            if (d->op == CMD_BARRIER && d->x[5] == NVN_SYNC_CHAIN_MAGIC) d->x[5] = 0;   // (a source list's head: not one here)
            r = (const CmdRec *)((const uint8_t *)r + r->size);
        }
    if (handles != hv) free(handles);
}
NVN(nvnCommandBufferInsertDebugMarker) { (void)c; }
NVN(nvnCommandBufferInsertDebugMarkerDynamic) { (void)c; }
NVN(nvnCommandBufferInsertDebugMarkerStatic) { (void)c; }
NVN(nvnCommandBufferPushDebugGroup) { (void)c; }
NVN(nvnCommandBufferPushDebugGroupDynamic) { (void)c; }
NVN(nvnCommandBufferPushDebugGroupStatic) { (void)c; }
NVN(nvnCommandBufferPopDebugGroup) { (void)c; }
NVN(nvnCommandBufferPopDebugGroupId) { (void)c; }
