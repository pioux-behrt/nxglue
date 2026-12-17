// gfx-host Vulkan executor: resource binding (constant buffers, storage snapshots, textures, images, stage_set).
// Split out of exec.c (research/optimization-study-20261125.md row S1); shared state in exec_int.h.
#include "exec_int.h"
#include "../limit_stats.h"

static bool cbuf_lean(void);

// ================================================================== resource binding
static VkDescriptorBufferInfo ubo_span(VkSpan s, uint64_t size) {
    uint64_t max = g_vk.props.limits.maxUniformBufferRange;
    return (VkDescriptorBufferInfo){s.buf, s.off, size > max ? max : size};
}

// Lean constant blocks: the scale table (66 rows, 1 KB) and the driver constants (up to 2 KB) were zero-filled in
// full and compared in full per stage and draw, although only a few rows / entries carry anything. These build and
// compare only those (the scale table's rows 0..ntex and 65; the driver constants' storage buffer entries below the
// size the shader reads) and write the same bytes as before. NXGLUE_DEBUG_FEATURE=-cbuf_lean: the full blocks, as before.
int cbuf_lean_v = -1;
// The scale table of a graphics stage: rows 0..nt and 65 of rs are set, the rows between are zero (not read from rs).
static VkSpan rscale_dedupe(int sg, const float rs[66][4], int nt) {
    static struct { uint64_t seq; int nt; float r[66][4]; VkSpan span; } last[2];
    uint64_t seq = vk_pending_seq();
    size_t used = (size_t)(nt + 1) * 16;
    if (last[sg].seq == seq && last[sg].nt == nt && !memcmp(last[sg].r, rs, used) && !memcmp(last[sg].r[65], rs[65], 16)) {
        prof_cb_reused++;
        return last[sg].span;
    }
    VkSpan s = vk_transient(66 * 16, 256);
    memcpy(s.ptr, rs, used);
    if (nt < 64) memset((uint8_t *)s.ptr + used, 0, (size_t)(64 - nt) * 16);
    memcpy((uint8_t *)s.ptr + 65 * 16, rs[65], 16);
    last[sg].seq = seq; last[sg].nt = nt; memcpy(last[sg].r, rs, used); memcpy(last[sg].r[65], rs[65], 16); last[sg].span = s;
    prof_cb_copied++;
    return s;
}
// ---- storage buffers the game rewrites one frame ahead (overlap; renderer.m snap_storage)
// The game's tiled light / exposure lists: each frame its CPU memcpys the list for the frame after this one into the
// buffer the frame being drawn reads (7281e33500+32640 and 7281e3bd00+2040, alternating by frame), which the Switch's
// fence made safe. With the fence deferred that copy lands while the GPU still reads the list: screen-aligned tiles
// without shadow, a dark saturated picture when the exposure program (72a8da6000) reads it - worse the slower the GPU.
// Other storage data (the skinning program 72a8da0000's outputs, read in place by the exposure program and by draws
// binding them as vertex data from an offset into the pool: BowWow's body) is only ever written by the GPU and must
// stay where the game put it.
// Which is which is decided per memory range, with no wait and no probe of the programs (renderer.m 660bead). A range
// a draw reads as storage is shader-consumed game data (the lists): COPY for good - every binder of it, the compute
// dispatches that read or modify it too, works on a copy taken at translation, refreshed whenever its data changes
// (hash) and otherwise kept, so the GPU's own modifications stay. The CPU's rewrite can't be told from the data:
// standing still it rewrites the same bytes, and the boxes come from the GPU reading the list while it is rewritten
// (an M6 at 4x in the woods), so no hash decides this case - and on the title screen a probe would have settled the
// lists in place for good. A range only compute slots bind gets a one-frame PROBE on its first use in a level (all
// binders on the copy, the GPU can't touch the original) and its next use looks at the original: changed, the CPU
// rewrites it - COPY; unchanged, a GPU output or static (the skinning outputs, which draws then bind as vertex data
// from an offset into the pool) - IN PLACE for good, probed again when the level changes or after 10 s unused. With
// the write watch below (the default where the heap import allows it) a compute-only range starts in place and is
// copied from the first CPU store into it instead - the probe is the fallback; a copied range is never demoted. Each
// range's decision is logged once ("[snap] ...", the small per-object ranges capped). ~100 KB copied and hashed per
// frame in the field.
// Where the copies live: shaders address storage by guest address through the heap import (one buffer, lazy chunks,
// gfast's copy of the bound ranges), which covers only the heap the game set up (gmem_heap_size; Metal has the whole
// range in one buffer and uses its top). So the ring sits right after the game's heap and gmem_heap_size includes it:
// the one-buffer import takes it in, lazy mode imports its chunk when a copy is first bound (gmem_chunk_bind touches
// the effective addresses), gfast copies from it. Windows commits it (a userptr import needs committed pages).
// The ring is two halves: copies fill one; when it is full the submission pending then is noted for it and the other
// half is taken, after waiting for the submission noted when that half was left - so its freed slots are idle. Live
// copies stay where they are across switches (the allocator walks past them; rs_copy_make), so the GPU's own writes
// into a copy survive; a copy unused for 10 s is released. At ~100 KB a frame that wait is long satisfied; a half
// filling within one submission (not a real case) binds the original for that draw.
// NXGLUE_DEBUG_FEATURE=overlap_snap=0: off (everything in place, as before: shows the race).
enum { RS_PROBE, RS_COPY, RS_PLACE };
typedef struct { uint64_t addr, size, copy, pristine, hash, frame, wrun, seg_hash[3]; uint32_t gen, level, wgen, looks; uint8_t mode, gpu_parts, wclass, rewrites; bool cs_bound, draw_bound; } RangeState;  // (wgen, seg_hash, looks, gpu_parts, wclass: watch_check; pristine: rs_copy_make; rewrites: watch_cpu_in_allocation; wrun: snap_storage)
static RangeState rs_tab[512];
static uint64_t rs_store_frame[512];  // (watch: the frame of the previous CPU write seen on a range's own pages)
static int nrs;
static int snap_state = -1;        // -1 not decided (the heap not set up yet), 0 off, 1 on
uint64_t snap_base;         // heap offset of the ring (on)
static uint64_t snap_off;          // used bytes of the current half
uint64_t snap_half_bytes = SNAP_HALF_DEFAULT;  // (SNAP_HALF)
static int snap_half;              // the half being filled
static uint64_t snap_half_seq[2];  // the submission pending when each half was last left (its copies may be in use until then)
static uint32_t snap_gen = 1;      // (bumped at a half switch: older copies are never bound again)
static const uint32_t rs_level_gen = 1;   // (one level: the library does not know the game's scenes)
Range sb_eff[6][16];        // the current draw's / dispatch's storage table with the copies' addresses (snap_apply)
bool sb_eff_on;

// ---- A heap import the CPU caches without coherency (Mali-G610 with Arm's driver: a host-pointer import can only be
// memory type 1, HOST_VISIBLE | HOST_CACHED without HOST_COHERENT). What the CPU just wrote may still sit in its
// caches when the GPU reads the heap - the overlap's snapshot copies are written right before the draws that read
// them, so the GPU saw a slot's previous contents: grass and shadows flashing, objects vanishing for a frame (#526) -
// and the CPU may keep stale lines of what the GPU wrote. There, every range the GPU reads from the heap is written
// back first (DC CVAC: snapshot copies, bound storage ranges, vertex / index data read in place, the GPU's copies out
// of the heap), and the ranges a storing shader binds are written back and invalidated (DC CIVAC) when it is
// recorded - no dirty CPU line can land on its results later - and again once its submission is done (the game's
// fence wait, each render pass start). Elsewhere (coherent imports: desktop GPUs) nothing changes.
// NXGLUE_DEBUG_FEATURE=cache_clean=0 / 1: off / on whatever the memory type.
int heap_cc = -1;  // -1 not known yet (no import), 0 coherent, 1 not
void heap_note_type(uint32_t type) {  // (each heap import: the memory type it took)
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
    int nc = type < mp.memoryTypeCount && !(mp.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:cache_clean");
    if (e) nc = atoi(e) != 0;
    if (heap_cc != nc) LOG("[vk] guest heap import: memory type %u, %s%s\n", type, nc ? "not coherent: CPU caches written back / invalidated around the GPU's use" : "coherent",
                           e ? " (NXGLUE_DEBUG_FEATURE=cache_clean)" : "");
    heap_cc = nc;
}
bool heap_noncoherent(void) { return heap_cc > 0; }

static uint64_t range_hash(uint64_t addr, uint64_t size) {
    const uint64_t *w = (const uint64_t *)(uintptr_t)addr;
    uint64_t h = 1469598103934665603ull, n = size / 8;
    for (uint64_t i = 0; i < n; i++) h = (h ^ w[i]) * 1099511628211ull;
    return h;
}
void snap_ring_import_tail(void);  // (with the lazy chunks below)
// Decided once the game's heap is set up (SetHeapSize), which is before anything is drawn: the ring follows the heap.
static bool snap_on(void) {
    if (snap_state >= 0) return snap_state;
    uint64_t heap = gfxhost__heap_size();
    if (!heap) return false;  // (not decided yet)
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:overlap_snap");
    snap_state = (!e || atoi(e) != 0) && overlap_on();
    if (snap_state && (ovs_flags() & OVS_NO_SNAP) && gmir_on()) {
        snap_state = 0;
        LOG("[vk] storage snapshots off: storage goes through the gmem copies here (overlap safety)\n");
    }
    if (snap_state) {
        const char *hm = gfxhost__getenv("NXGLUE_DEBUG_TUNE:snap_half_mb");
        int mb = hm ? atoi(hm) : 0;
        if (mb > 0) snap_half_bytes = (uint64_t)(mb > 256 ? 256 : mb) << 20;
        gfxhost__ring_cap(GFXHOST_RING_SNAP, SNAP_HALF);
        snap_base = (heap + 0xFFFF) & ~0xFFFFull;  // (minImportedHostPointerAlignment: 64 KB at most)
        if (snap_base + SNAP_RING > HEAP_MAX) {
            snap_state = 0;
            LOG("[vk] storage snapshots off: the game's heap fills the range\n");
        } else {
            gfxhost__commit(HEAP_BASE + snap_base, SNAP_RING);  // (Windows: backed before the import pins it)
            LOG("[vk] storage buffers the CPU rewrites: copies at %llx (%llu MB ring after the game's heap)\n",
                (unsigned long long)(HEAP_BASE + snap_base), (unsigned long long)(SNAP_RING >> 20));
            snap_ring_import_tail();  // (lazy chunks: one imported short of the ring already is imported again over it)
        }
    }
    return snap_state;
}
uint64_t snap_ring_end(void) { return snap_on() ? snap_base + SNAP_RING : 0; }  // (heap offset; 0: no ring)
static void snap_reset(void) {  // (vk_exec_reset: a reboot - the heap is set up again, its pages replaced)
    snap_state = -1;
    snap_base = snap_off = 0;
    snap_half = 0;
    snap_half_seq[0] = snap_half_seq[1] = 0;
    snap_gen++;
    nrs = 0;
    sb_eff_on = false;
}
static void rs_log(RangeState *e, const char *what, bool cs_slot, uint64_t f) {  // (rare: a new range, a decision)
    static int n;
    bool out = (e->wclass & 1) && strncmp(what, "new", 3);  // (a GPU output's decision - BowWow's 1552-byte teeth / eyes: rare, always shown)
    if (e->size >= 2040 || out ? n < 100000 : n++ < 200)  // (the small per-object ranges are many: capped)
        LOG("[snap] %llx+%llu %s (%s bind, frame %llu)\n", (unsigned long long)e->addr, (unsigned long long)e->size, what, cs_slot ? "compute" : "draw", (unsigned long long)f);
}
// A copy lives until its entry remakes it (the original changed) or releases it (unused for 10 s): a half switch no
// longer remakes every copy from its original, which lost the GPU's own writes into a copy - the exposure program's
// into the lists - for a frame (renderer.m 1ea4b16). The allocator moves forward through the current half and walks
// past live copies; a slot freed by a remake (the GPU may still read it) is reused only after the half is left and
// taken again, which waits for the submission pending when it was left - the same guarantee as before.
// The offset in the current half where `need` bytes fit from `at` on, skipping live copies (with their pristine
// images); ~0 when none
static uint64_t rs_ring_fit(uint64_t at, uint64_t need) {
    uint64_t half_lo = HEAP_BASE + snap_base + (uint64_t)snap_half * SNAP_HALF;
    for (bool moved = true; moved && at + need <= SNAP_HALF;) {
        moved = false;
        for (int i = 0; i < nrs; i++) {
            const RangeState *o = &rs_tab[i];
            if (!o->copy || o->copy < half_lo || o->copy >= half_lo + SNAP_HALF) continue;
            uint64_t olo = o->copy - half_lo, ohi = (olo + o->size * (o->pristine ? 2 : 1) + 255) & ~255ull;
            if (at < ohi && at + need > olo) { at = ohi; moved = true; }
        }
    }
    return at + need <= SNAP_HALF ? at : ~0ull;
}
// `need` bytes (256-aligned) of the ring past the live copies: their guest address, or 0 when none can be taken now
// (see the half switch above). A copy being remade is skipped too: the merge in rs_copy_make reads it.
static uint64_t ring_take(uint64_t need) {
    uint64_t at = rs_ring_fit((snap_off + 255) & ~255ull, need);
    if (at == ~0ull) {  // this half is full: the other one, once the GPU is done with what it held
        int other = snap_half ^ 1;
        uint64_t seq = snap_half_seq[other], done = vk_completed_seq();
        if (seq > done) {
            if (seq > renderer_issued_seq()) { gfxhost__ring_nofit(GFXHOST_RING_SNAP); return 0; }  // (still being recorded: can't be waited for - in place this once)
            wait_why = "storage snapshot ring";
            uint64_t w0 = gfxhost__now_ns();
            vk_wait_seq(seq);
            gfxhost__ring_full(GFXHOST_RING_SNAP, gfxhost__now_ns() - w0);
        }
        snap_half_seq[snap_half] = vk_pending_seq();
        snap_half = other;
        snap_off = 0;
        at = rs_ring_fit(0, need);
        if (at == ~0ull) {  // (the half is all live copies: not in practice - 512 entries, most far smaller)
            static int warned;
            if (warned++ < 3) LOG("[snap] copy ring full: %llu bytes in place\n", (unsigned long long)need);
            gfxhost__ring_nofit(GFXHOST_RING_SNAP);
            return 0;
        }
    }
    snap_off = at + need;
    gfxhost__ring_use(GFXHOST_RING_SNAP, snap_off);
    return HEAP_BASE + snap_base + (uint64_t)snap_half * SNAP_HALF + at;
}
// A copy a compute dispatch binds carries the GPU's own writes into it (the exposure program 72a8da6000 keeps its
// adaptation state in the 2040-byte exposure list it reads and writes; the lists' tile data beside it is the CPU's).
// When the CPU changes the original the copy is remade from it - and the GPU's state went back to whatever the
// original held when the copy was first taken: the screen at half brightness for one frame (the path by the Face
// Shrine; two frames three apart, one per list buffer; renderer.m 69a3524). So such a copy keeps a pristine image of
// what it was copied from right behind it, and a remake merges: a byte the GPU changed (copy != pristine) that the
// CPU didn't (original == pristine) keeps the GPU's value; everything else is the original's, the CPU's write winning
// where both changed (its write is the later one, as in place). Draw-only copies have no GPU state and no image.
// A copy of e's range in the ring: its guest address, or 0 when none can be made now
static uint64_t rs_copy_make(RangeState *e, uint64_t h) {
    bool keep = e->cs_bound;
    uint64_t old = e->copy, old_p = e->pristine;
    uint64_t at = ring_take((e->size * (keep ? 2 : 1) + 255) & ~255ull);
    if (!at) return 0;
    uint8_t *dst = (uint8_t *)(uintptr_t)at;
    const uint8_t *src = (const uint8_t *)(uintptr_t)e->addr;
    memcpy(dst, src, e->size);
    if (keep && old && old_p) {
        const uint8_t *oc = (const uint8_t *)(uintptr_t)old, *op = (const uint8_t *)(uintptr_t)old_p;
        uint64_t kept = 0;
        for (uint64_t i = 0; i < e->size; i++) if (oc[i] != op[i] && src[i] == op[i]) { dst[i] = oc[i]; kept++; }
        if (kept) {
            static int n;
            extern uint64_t renderer_exec_frame(void);
            if (n++ < 20 || gfxhost__env_on("NXGLUE_DEBUG_LOG:log_binds", 0))
                LOG("[snap] %llx+%llu remade: %llu bytes of the GPU's kept (frame %llu)\n", (unsigned long long)e->addr,
                    (unsigned long long)e->size, (unsigned long long)kept, (unsigned long long)renderer_exec_frame());
        }
    }
    heap_clean(at, e->size);  // (with the GPU's kept bytes in)
    e->copy = at;
    if (keep) { e->pristine = at + e->size; memcpy((void *)(uintptr_t)e->pristine, src, e->size); }
    else e->pristine = 0;
    e->hash = h, e->gen = snap_gen;
    stat_snap_bytes += e->size;
    stat_snap_copies++;
    return e->copy;
}
static void rs_release_unused(uint64_t f) {  // (every 600 frames) copies of entries unbound for 10 s go back to the ring
    static uint64_t last;
    if (f - last < 600) return;
    last = f;
    for (int i = 0; i < nrs; i++) if (rs_tab[i].copy && f - rs_tab[i].frame > 600) rs_tab[i].copy = rs_tab[i].pristine = 0;
}
// Write watch (compute-only ranges; renderer.m cf98fff / c3580a8). The CPU's rewrite of a range can't be seen in its
// bytes (the light lists are rewritten with the same bytes while the view stands still, and the race is the GPU reading
// them mid-rewrite), so a range bound only by compute slots starts in place and the OS's page write tracking tells,
// at its first bind of each frame, whether the CPU wrote any of its pages since the last look: then it is copied from
// then on. The tracking is the vertex cache's and the texture upload checks' (gfxhost__written_pages, the shared page
// generations vc_page_gen): Windows GetWriteWatch over the guest window reserved with MEM_WRITE_WATCH, Linux the
// userfaultfd asynchronous write-protect bits read with PAGEMAP_SCAN. Neither changes a page's protection, and
// neither sees the GPU's own writes (DMA sets no dirty bit): a GPU output stays in place. The Metal backend
// write-protects the pages and catches the store in the fault handler instead; on Windows that (VirtualProtect on
// pages imported with VK_EXT_external_memory_host, NVIDIA) left the GPU reading wrong data - the picture at half
// brightness, grass and HUD digits missing - so the Vulkan backend never changes the protection of imported memory.
// Where the OS gives no tracking (Linux over a userptr or dma-buf heap: the tracking is off there, a kernel without
// PAGEMAP_SCAN, a Windows window reserved without write watch) the one-frame hash probe is the fallback, logged.
// Page granularity (4 KB; 16 KB and 64 KB kernels on arm64 Linux as the kernel reports): a store into a neighbour on
// the same page marks the range too (the lists share a page) - copied, the safe side - except a page shared with a
// small parameter block (watch_check), and a single write (an initialisation) doesn't copy (snap_storage).
// NXGLUE_DEBUG_FEATURE=overlap_watch=0: off (compute-only ranges get the one-frame hash probe, as before).
bool heap_is_userptr(void);  // (with the heap import below)
int pages_cpu_written(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now);  // (the page tables below)
#define WATCH_PAGE 4096ull  // (the page tables' page, VC_PAGE below)
static bool watch_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:overlap_watch");
        uint32_t g;
        on = !e || atoi(e) != 0;
        if (on && pages_cpu_written(TRACK_PROBE_PAGE, 4096, 0, &g) < 0) {
            on = 0;
            LOG("[vk] storage write watch off: no page write tracking%s (the hash probe instead)\n", heap_is_userptr() ? " over a userptr heap import" : "");
        } else LOG("[vk] storage write watch %s (compute-bound ranges copied once the OS's page write tracking sees a CPU write; no page protection)\n",
                   on ? "on" : "off (NXGLUE_DEBUG_FEATURE=overlap_watch=0)");
    }
    return on;
}
// Did the CPU write any page of the range since the range last looked (e->wgen)? The look stamps the pages (every
// look resets the OS bits, so the generation table carries what other lookers saw). 1 written, 0 not, -1 no tracking.
// A page dirty bit can't tell which range on the page was stored to. A store into a small parameter block (the
// skinning dispatch's 12-byte slot 5, rewritten every frame) says nothing about the buffers beside it: counted as
// theirs, it copied BowWow's skinning output - a GPU output the CPU reads back every frame (his chain) - so the
// dispatch wrote the copy, the CPU read the frozen original, and his body came apart as a companion indoors (Metal
// 1ea4b16). So a range of 256 bytes or more counts only its dirty pages that no watched range under 256 bytes shares;
// the light / exposure lists (32640 / 2040 bytes, one allocation the CPU memcpys) share pages only with each other
// and keep their coverage. A small range counts every dirty page of its own.
// Nor does a store beside a GPU output on a page it shares with other memory (#355, Linux: BowWow's outputs next to
// per-frame constants and CPU-written draw buffers - wherever the heap put them - were copied and his body came
// apart in the Witch's hut and in Sale's house). Metal's fault handler sees the store's address; the page bits
// don't, so the watch learns which parts of a range the GPU writes (renderer.m c50a999 learns it per program, with a
// GPU wait; the translator can't say which storage slot a store goes to - its pointers are formed once and reused
// across loops and indirect branches, some loaded from memory): while a range is in place, a part of it whose pages
// the CPU didn't touch since the last look - asked again after the hash, so a store landing between the look and
// the hash isn't taken for the GPU's - but whose bytes changed was written by the GPU (DMA sets no dirty bit).
// Parts: the range's bytes on its first page, on its pages wholly inside it, on its last page (gpu_parts bits 0-2;
// the first 4 KB of each are hashed). A store on a page wholly its own always counts. A store on its first or last
// page (shared with other memory) doesn't when that part, or its inner part (an output is written whole: BowWow's
// 22048-byte ones, whose first page a CPU-rewritten draw buffer shares, so it is never clean), or - for a range
// without an inner part - its other edge part is GPU-written. The light / exposure lists, which a program writes
// too, are rewritten by the CPU every frame - their pages are never clean - so they never look written by the GPU.
// A store on a shared page counts from a range's third look on, so the GPU's first writes (two frames at most with
// the overlap) are seen first. Learning starts again when a range is bound after more than 8 frames without or on a
// new level (snap_storage: the heap may hold something else there now) and stops after 600 looks.
// Which storage slots each compute program stores into, as the GPU reports it (#355): the GLSL compute path looks up
// every store's address in the dispatch's table of bound ranges (gfast, translate.c gfindw) and stamps the range it
// lands in; gfast_flags reads the stamps back once the dispatch is done and notes them here, per program code address
// (a program's slots keep their roles). A slot is written once a dispatch was seen storing into it, read once 8
// dispatches covering it stored nothing there; a program without stores (no STG) writes none. Until then: unknown,
// and the page heuristic in watch_check decides. The translator alone can't tell (store pointers are formed once and
// reused across loops and indirect branches, some loaded from memory).
#define CSW_MAX 128
typedef struct { uint64_t code; uint16_t written; uint8_t seen[16]; } CsWrites;
static CsWrites csw_tab[CSW_MAX];
static int ncsw;
static CsWrites *csw_of(uint64_t code, bool add) {
    if (!code) return NULL;
    for (int i = 0; i < ncsw; i++) if (csw_tab[i].code == code) return &csw_tab[i];
    if (!add) return NULL;
    if (ncsw == CSW_MAX) { gfxhost__lim_hit(GFXHOST_LIM_CSW, "compute write table (CSW_MAX 128): a program's stores not tracked"); return NULL; }
    CsWrites *w = &csw_tab[ncsw++];
    memset(w, 0, sizeof *w);
    w->code = code;
    return w;
}
// One dispatch's report: the slots its table covered and the ones it stored into
void csw_note(uint64_t code, uint16_t covered, uint16_t written) {
    CsWrites *w = csw_of(code, true);
    if (!w) return;
    uint16_t fresh = written & ~w->written;
    w->written |= written;
    for (int i = 0; i < 16; i++) if ((covered >> i & 1) && w->seen[i] < 255) w->seen[i]++;
    if (fresh) {
        static int logged;
        if (logged++ < 64) LOG("[snap] compute %llx stores into storage slots %#x (the GPU's report)\n", (unsigned long long)code, w->written);
    }
}
// 1: the program stores into the slot, 0: it doesn't, -1: not known yet
static int cs_slot_class(uint64_t code, bool stores, int slot) {
    if (!stores) return 0;
    const CsWrites *w = csw_of(code, false);
    if (!w) return -1;
    if (w->written >> slot & 1) return 1;
    return w->seen[slot] >= 8 ? 0 : -1;
}
static int snap_slot_class = -1;  // (snap_apply: the class of the compute slot being bound; -1 unknown)
bool st_cs_stores;         // (the dispatch being recorded: its program stores - STG - at all)
// wclass bits of a range: 1 bound in a slot its program stores into, 2 in a slot it doesn't, 4 in a slot not known yet
static uint8_t wclass_bit(int cls) { return cls == 1 ? 1 : cls == 0 ? 2 : 4; }

// A watched range under 256 bytes (a parameter block) on the page at plo, other than e (watch_check)
static bool watch_small_mate(const RangeState *e, uint64_t plo) {
    for (int k = 0; k < nrs; k++) {
        const RangeState *o = &rs_tab[k];
        if (o != e && o->size < 256 && o->cs_bound && o->addr < plo + WATCH_PAGE && plo < o->addr + o->size) return true;
    }
    return false;
}
// A range a program stores into (the GPU's report; wclass 1) is the GPU's output: a store on a page it shares with other
// memory is a neighbour's - BowWow's outputs, eyes included, beside per-frame CPU data (#355). It is the CPU's when it
// lands on a page wholly inside the range or inside its allocation - the watched ranges of 256 bytes or more around it,
// less than 256 bytes apart, compute-bound: the light / exposure lists, one allocation the CPU memcpys (its two big
// lists' pages) while the exposure program stores into the small ones, which share their pages with each other.
// Another range's pages count only once that range was copied for writes on pages wholly its own (rewrites): BowWow's
// skinning outputs (22048 / 3104 bytes, 66144 for the small BowWows) lie back to back, under 256 bytes apart, and his
// spawn makes one initialisation store into each - counted for every neighbour, two spawns' worth within 8 frames
// copied one, the dispatch wrote the copy while the CPU read the frozen original, and his body came apart after an
// area load (#463; Metal ebe19c7). The big light lists are rewritten every frame: copied for their own writes a frame
// or two before the small ones follow.
// 1: a CPU write since `since`, 0: none seen.
static const char *watch_why;  // (the evidence watch_check's last 1 rests on: the copy decision's log)
static int watch_cpu_in_allocation(const RangeState *e, uint32_t since) {
    uint64_t lo = e->addr, hi = e->addr + e->size;
    for (bool grew = true; grew;) {
        grew = false;
        for (int k = 0; k < nrs; k++) {
            const RangeState *o = &rs_tab[k];
            if (o->size < 256 || !o->cs_bound || o->addr >= hi + 256 || o->addr + o->size + 256 <= lo) continue;
            if (o->addr < lo) lo = o->addr, grew = true;
            if (o->addr + o->size > hi) hi = o->addr + o->size, grew = true;
        }
    }
    for (int k = -1; k < nrs; k++) {  // (e itself, then the allocation's other ranges: a page wholly inside one of them)
        const RangeState *o = k < 0 ? e : &rs_tab[k];
        if (k >= 0 && (o == e || !o->rewrites || o->size < 256 || !o->cs_bound || o->addr < lo || o->addr + o->size > hi)) continue;
        uint64_t p1 = (o->addr + WATCH_PAGE - 1) & ~(WATCH_PAGE - 1), pe = (o->addr + o->size) & ~(WATCH_PAGE - 1);
        uint32_t g;
        if (p1 < pe && pages_cpu_written(p1, pe - p1, since, &g) == 1) { watch_why = k < 0 ? "a page wholly its own" : "a page of a rewritten range beside it"; return 1; }
    }
    return 0;
}
int pages_seen_written(uint64_t addr, uint64_t size, uint32_t since);  // (the page tables below: no OS query)
static int watch_check(RangeState *e) {
    uint32_t since = e->wgen, now = e->wgen;
    int w = pages_cpu_written(e->addr, e->size, since, &now);  // (stamps every page of the range: the parts below read the stamps)
    e->wgen = now;
    if (w < 0) return w;
    if (e->wclass & 1) return w == 1 ? watch_cpu_in_allocation(e, since) : 0;  // (a program stores into it: the GPU said so)
    watch_why = "a page of a small range";
    if (e->size < 256) return w;
    watch_why = "a page of an input";
    if (e->wclass == 2) {  // (only ever bound where its programs don't store: an input - every dirty page counts, e69a0df)
        if (w != 1) return 0;
        for (uint64_t plo = e->addr & ~(WATCH_PAGE - 1); plo < e->addr + e->size; plo += WATCH_PAGE)
            if (!watch_small_mate(e, plo) && pages_seen_written(plo, WATCH_PAGE, since) == 1) return 1;
        return 0;
    }
    uint64_t end = e->addr + e->size, p1 = (e->addr + WATCH_PAGE - 1) & ~(WATCH_PAGE - 1), pe = end & ~(WATCH_PAGE - 1);
    uint64_t lo[3] = {e->addr, p1, pe >= p1 ? pe : end}, hi[3] = {p1 < end ? p1 : end, p1 < pe ? pe : p1, end};  // first page, inner pages, last page
    if (e->gpu_parts != 7 && e->looks < 600) {
        for (int i = 0; i < 3; i++) {
            if (lo[i] >= hi[i] || (e->gpu_parts >> i & 1)) continue;
            uint64_t n = hi[i] - lo[i] < WATCH_PAGE ? hi[i] - lo[i] : WATCH_PAGE;  // (a page of each part: an output is rewritten whole)
            uint64_t h = range_hash(lo[i], n);
            uint32_t g2;  // (asked again after the hash: a CPU store between the look and the hash is the CPU's; its stamp
                          //  stays newer than e->wgen, so the next look counts it)
            if (e->looks && h != e->seg_hash[i] && pages_seen_written(lo[i], n, since) == 0 && pages_cpu_written(lo[i], n, now, &g2) == 0) {
                e->gpu_parts |= (uint8_t)(1u << i);
                static int logged;
                if (logged++ < 200) LOG("[snap] %llx+%llu GPU-written (%s: its bytes changed with no CPU write)\n", (unsigned long long)e->addr,
                                        (unsigned long long)e->size, i == 0 ? "first page" : i == 1 ? "inner pages" : "last page");
            }
            e->seg_hash[i] = h;
        }
    }
    e->looks++;
    if (w != 1) return 0;
    watch_why = "a page wholly its own";
    if (lo[1] < hi[1] && pages_seen_written(lo[1], hi[1] - lo[1], since) == 1) return 1;  // (a page wholly its own)
    watch_why = "its first / last page, shared";
    if (e->looks < 3) return 0;  // (a new range: the GPU's first writes first)
    for (int i = 0; i < 3; i += 2) {  // its first and last page, shared with other memory
        if (lo[i] >= hi[i]) continue;
        bool inner = lo[1] < hi[1];
        if ((e->gpu_parts >> i & 1) || (e->gpu_parts & 2) || (!inner && (e->gpu_parts >> (2 - i) & 1))) continue;  // (the GPU's: a store there is a neighbour's)
        uint64_t plo = lo[i] & ~(WATCH_PAGE - 1);
        if (!watch_small_mate(e, plo) && pages_seen_written(plo, WATCH_PAGE, since) == 1) return 1;
    }
    return 0;  // (only pages shared with small parameter blocks, or GPU-written parts' neighbours, were written)
}

// The address a binder of [addr, addr+size) uses: the original or its copy (cs_slot: bound by a compute dispatch)
static uint64_t snap_storage(uint64_t addr, uint64_t size, bool cs_slot) {
    if (!snap_on() || !addr || !size || addr < HEAP_BASE || addr - HEAP_BASE + size > snap_base) return addr;
    if (size > SNAP_HALF / 2) {  // (the tile lists grow with the render resolution: ~1.2 MB at 7680x4320; a half holds two of these)
        static int logged;
        if (logged++ < 4) LOG("[vk] storage range %llx+%llu too large for a snapshot: read in place\n", (unsigned long long)addr, (unsigned long long)size);
        return addr;
    }
    if (gfxhost__heap_size() > snap_base) {  // (the game grew its heap into the ring: off from now on)
        static bool logged;
        if (!logged) { logged = true; LOG("[vk] storage snapshots off: the game's heap grew into the ring\n"); }
        snap_state = 0;
        return addr;
    }
    extern int nvn_pool_flags_at(uint64_t addr);
    int pf = nvn_pool_flags_at(addr);
    if (pf < 0 || (pf & 1)) return addr;  // (CPU_NO_ACCESS: static data, nothing to race with)
    extern uint64_t renderer_exec_frame(void);
    uint64_t f = renderer_exec_frame();
    rs_release_unused(f);
    // A draw's storage read from the game's per-frame pools (CPU_UNCACHED | GPU_UNCACHED, 0x12: the 64-byte per-object
    // blocks at changing addresses, hundreds a frame) is copied without an entry: a fresh range every frame filled the
    // table in a few minutes, and the table starting over remade every copy from its original - the exposure list's
    // GPU state with it (one dark frame per list buffer, see rs_copy_make). Its slot is free again at once: reused only
    // after the half is left and taken again (the wait in ring_take), as a remade copy's old slot.
    if (!cs_slot && (pf & 0x13) == 0x12 && size <= 65536) {
        uint64_t at = ring_take((size + 255) & ~255ull);
        if (!at) return addr;
        memcpy((void *)(uintptr_t)at, (const void *)(uintptr_t)addr, size);
        heap_clean(at, size);
        stat_snap_bytes += size;
        stat_snap_copies++;
        return at;
    }
    RangeState *e = NULL;
    for (int i = 0; i < nrs; i++) if (rs_tab[i].addr == addr && rs_tab[i].size == size) { e = &rs_tab[i]; break; }
    uint64_t c;
    if (!e) {
        int k = nrs;
        if (nrs == 512) {  // table full: the entry bound longest ago makes room (never the whole table at once)
            k = 0;
            for (int i = 1; i < nrs; i++) if (rs_tab[i].frame < rs_tab[k].frame) k = i;
            rs_log(&rs_tab[k], "evicted (table full, bound longest ago)", cs_slot, f);
        } else nrs++;
        e = &rs_tab[k];
        memset(e, 0, sizeof *e);
        rs_store_frame[e - rs_tab] = 0;
        e->addr = addr, e->size = size, e->mode = RS_PROBE, e->level = rs_level_gen, e->frame = f;
        e->cs_bound = cs_slot;
        if (cs_slot) e->wclass = wclass_bit(snap_slot_class);
        if (!cs_slot) e->mode = RS_COPY, e->draw_bound = true;  // a draw's storage read: copied for good (see above)
        else if (watch_on()) {  // a compute-only range: in place; the first CPU write its pages' tracking shows makes it a copy
            e->mode = RS_PLACE;
            watch_check(e);  // (from now: the look stamps its pages)
            rs_log(e, "new: in place, CPU writes tracked", cs_slot, f);
            return addr;
        }
        // the probe frame (or the first copy): every binder this frame takes this copy (frame == f below); a probe's
        // decision is at the next frame's use, when a CPU rewrite can have happened
        c = rs_copy_make(e, range_hash(addr, size));
        if (!c) {  // (no copy possible now: the entry is dropped - not probed yet - and the range is created again next time)
            rs_log(e, "no copy now (the ring's other half is still in flight): in place this once", cs_slot, f);
            if (k != --nrs) { rs_tab[k] = rs_tab[nrs]; rs_store_frame[k] = rs_store_frame[nrs]; }  // (an evicted slot: the last entry moves in)
            return addr;
        }
        rs_log(e, cs_slot ? "new: probe" : "new: copy (a draw's storage read)", cs_slot, f);
        return c;
    }
    if (cs_slot) e->cs_bound = true; else e->draw_bound = true;
    if (e->frame == f) {  // (bound again this frame)
        if (cs_slot) e->wclass |= wclass_bit(snap_slot_class);
        if (e->mode == RS_PLACE && cs_slot) return addr;
        if (!cs_slot && e->mode != RS_COPY) {  // (a draw's storage read of a range probed / settled in place this frame: copied for good)
            e->mode = RS_COPY;
            rs_log(e, "-> copy (a draw's storage read)", cs_slot, f);
            c = rs_copy_make(e, range_hash(addr, size));
            return c ? c : addr;
        }
        if (e->copy) return e->copy;
        c = rs_copy_make(e, e->hash);
        return c ? c : addr;
    }
    // probe again on a new level or after 10 s unused - only the hash fallback's in-place ranges: a copied range stays
    // copied (a draw's storage read, a CPU store seen), a watched one just gets its pages armed again
    bool again = !watch_on() && e->mode == RS_PLACE && (e->level != rs_level_gen || f - e->frame > 600);
    if (e->mode == RS_PLACE && (e->level != rs_level_gen || f - e->frame > 8))  // (the watch's learning, again: the heap there may be reused)
        e->gpu_parts = 0, e->looks = 0, e->wclass = 0;
    if (cs_slot) e->wclass |= wclass_bit(snap_slot_class);  // (how its program uses the slot: the GPU's report)
    e->level = rs_level_gen;
    e->frame = f;
    if (!cs_slot && e->mode != RS_COPY) {  // a draw reads it as storage: copied for good (see above)
        e->mode = RS_COPY;
        rs_log(e, "-> copy (a draw's storage read)", cs_slot, f);
        c = rs_copy_make(e, range_hash(addr, size));
        return c ? c : addr;
    }
    if (e->mode == RS_PLACE && e->cs_bound && watch_on()) {  // (tracked: the OS's dirty bits decide, no hash)
        uint32_t since = e->wgen;
        if (watch_check(e) != 1) return addr;
        // A write once (an initialisation: BowWow's skinning buffers at his spawn) stays in place; writes that keep
        // coming (within 8 frames of the previous one) are the CPU rewriting it: copied from now on (renderer.m 1ea4b16)
        int k = (int)(e - rs_tab);
        if (!rs_store_frame[k] || f - rs_store_frame[k] > 8) { rs_store_frame[k] = f; e->wrun = f; return addr; }
        // Unless it is not a known input (wclass 2): a GPU output - or a range whose use isn't known yet - is copied
        // only once the writes kept coming for 30 frames (#555). Its copy is where the dispatch writes, but the draws
        // read the original through shader global memory, and the CPU reads it back (his chain): BowWow's skinning
        // outputs (22048 bytes; 1552, his teeth and eyes) drew the frozen pose of the moment the copy was made - teeth
        // gone, parts and chain misplaced, stray triangles - until a reload made new entries. His setup writes come in
        // bursts: a few frames apart at a level load, or squeezed into consecutive frames where that load stalls the
        // renderer (8.7 s on lavapipe, 4 frames: everything of his copied); first entering his room in the Moblins'
        // cave (Windows / AMD). The light / exposure lists the CPU rewrites every frame are copied 30 frames after
        // their first write (on the logo screens).
        if (e->wclass != 2 && f - e->wrun < 30) { rs_store_frame[k] = f; return addr; }
        e->mode = RS_COPY;
        {   // (written on a page wholly its own: the CPU rewrites the range itself - its allocation's other ranges count its pages now)
            uint64_t p1 = (addr + WATCH_PAGE - 1) & ~(WATCH_PAGE - 1), pe = (addr + size) & ~(WATCH_PAGE - 1);
            e->rewrites = p1 < pe && pages_seen_written(p1, pe - p1, since) == 1;
        }
        {
            char why[160];
            snprintf(why, sizeof why, "-> copy (CPU writes keep coming on its own pages: %s; %s)", watch_why,  // (wclass: is it a GPU output?)
                     e->wclass & 1 ? "a program stores into it" : e->wclass == 2 ? "an input" : "use not known yet");
            rs_log(e, why, cs_slot, f);
        }
        c = rs_copy_make(e, range_hash(addr, size));
        return c ? c : addr;
    }
    if (e->mode == RS_PLACE && !again && e->cs_bound) return addr;
    uint64_t h = range_hash(addr, size);
    if (again && !e->draw_bound) {  // (a draw-read range stays a copy across levels)
        e->mode = RS_PROBE;
        rs_log(e, "probe again (level / unused)", cs_slot, f);
        c = rs_copy_make(e, h);
        return c ? c : addr;
    }
    switch (e->mode) {
    case RS_PLACE:  // (never a compute slot's: a change can only be the CPU's)
        if (h == e->hash) return addr;
        e->mode = RS_COPY;
        rs_log(e, "in place -> copy (changed later)", cs_slot, f);
        break;
    case RS_PROBE:  // the use after the probe: did the CPU touch the original meanwhile?
        if (h == e->hash) { e->mode = RS_PLACE; e->copy = e->pristine = 0; rs_log(e, "probe -> in place (unchanged)", cs_slot, f); return addr; }
        e->mode = RS_COPY;
        rs_log(e, "probe -> copy (the CPU rewrote it)", cs_slot, f);
        break;
    default:  // RS_COPY
        if (h == e->hash && e->copy) return e->copy;  // unchanged: the copy (maybe GPU-written: its state) is current
        break;
    }
    c = rs_copy_make(e, h);
    return c ? c : addr;
}

// (debug) NXGLUE_DEBUG_LOG=log_binds=1: guest memory the GPU reads in place, per frame (bytes bound; distinct ranges once),
// and the ranges of the previous frame whose contents the game rewrote by the time this frame is translated: with
// the frame fence deferred (overlap) the GPU may still read them - the racing data. kind: 0 vertex, 1 index,
// 2 storage (a draw's read), 3 compute slot.
void bind_note(int kind, uint64_t addr, uint64_t size) {
    static int on = -1;
    if (on < 0) on = gfxhost__env_on("NXGLUE_DEBUG_LOG:log_binds", 0);
    if (!on || addr < HEAP_BASE || addr - HEAP_BASE + size > HEAP_MAX || size < 8) return;
    extern int nvn_pool_flags_at(uint64_t addr);
    enum { REC = 8192 };
    static struct { uint64_t addr, size, hash; uint8_t kind; } rec[REC];
    static int nrec;
    static uint64_t frame, all[4], uniq[4], wr[4];
    static uint32_t n[4];
    extern uint64_t renderer_exec_frame(void);
    uint64_t f = renderer_exec_frame();
    if (f != frame) {
        // the previous frame's ranges, rewritten since?
        uint64_t chg[4] = {0}, chgn[4] = {0};
        int shown = 0;
        for (int i = 0; i < nrec; i++) {
            if (range_hash(rec[i].addr, rec[i].size) == rec[i].hash) continue;
            chg[rec[i].kind] += rec[i].size; chgn[rec[i].kind]++;
            if (frame % 120 == 0 && shown++ < 12)
                LOG("[race] frame %llu %s %llx+%llu pool flags %#x\n", (unsigned long long)frame,
                    rec[i].kind == 0 ? "vertex" : rec[i].kind == 1 ? "index" : rec[i].kind == 2 ? "storage" : "compute",
                    (unsigned long long)rec[i].addr, (unsigned long long)rec[i].size, nvn_pool_flags_at(rec[i].addr));
        }
        if (frame % 120 == 0 || chgn[0] + chgn[1] + chgn[2] + chgn[3])
            LOG("[binds] frame %llu: vertex %llu KB (%llu KB distinct, %u binds), index %llu KB (%llu), storage %llu KB (%llu, %u), compute %llu KB (%llu) | in CPU-writable pools: %llu/%llu/%llu/%llu KB | rewritten since: vertex %llu KB/%llu, index %llu KB/%llu, storage %llu KB/%llu, compute %llu KB/%llu\n",
                (unsigned long long)frame, (unsigned long long)(all[0] >> 10), (unsigned long long)(uniq[0] >> 10), n[0], (unsigned long long)(all[1] >> 10), (unsigned long long)(uniq[1] >> 10),
                (unsigned long long)(all[2] >> 10), (unsigned long long)(uniq[2] >> 10), n[2], (unsigned long long)(all[3] >> 10), (unsigned long long)(uniq[3] >> 10),
                (unsigned long long)(wr[0] >> 10), (unsigned long long)(wr[1] >> 10), (unsigned long long)(wr[2] >> 10), (unsigned long long)(wr[3] >> 10),
                (unsigned long long)(chg[0] >> 10), (unsigned long long)chgn[0], (unsigned long long)(chg[1] >> 10), (unsigned long long)chgn[1],
                (unsigned long long)(chg[2] >> 10), (unsigned long long)chgn[2], (unsigned long long)(chg[3] >> 10), (unsigned long long)chgn[3]);
        nrec = 0; memset(all, 0, sizeof all); memset(uniq, 0, sizeof uniq); memset(n, 0, sizeof n); memset(wr, 0, sizeof wr);
        frame = f;
    }
    all[kind] += size; n[kind]++;
    for (int i = 0; i < nrec; i++) if (rec[i].addr == addr && rec[i].size == size) return;
    if (nrec == REC) return;
    rec[nrec].addr = addr; rec[nrec].size = size; rec[nrec].kind = (uint8_t)kind;
    rec[nrec].hash = range_hash(addr, size);
    nrec++;
    uniq[kind] += size;
    int pf = nvn_pool_flags_at(addr);
    if (pf < 0 || !(pf & 1)) wr[kind] += size;  // (distinct bytes in pools the CPU can write: what a snapshot would copy)
}

// Before a draw (stages 0 and 1: the slots the shader reads addresses of, si->ssbo_read) or a dispatch (stage 5: every
// bound slot): the stage's effective storage table, with the copies' addresses where a range is snapshotted. Every
// reader of the table in the draw / dispatch (drv_dedupe, cbuf_info, gmem_direct_pick, gmem_chunk_bind, gfast_prepare,
// vc_mark_sbufs) takes sbufs(stage); st.sbuf itself keeps the game's bindings (rehashed next frame).
void snap_apply(int stage, uint32_t read_mask) {
    bool on = snap_on();
    for (int i = 0; i < 16; i++)
        if (st.sbuf[stage][i].addr && ((read_mask >> i) & 1)) bind_note(stage == 5 ? 3 : 2, st.sbuf[stage][i].addr, st.sbuf[stage][i].size);
    if (!on) {
        sb_eff_on = false;
        if (heap_noncoherent())  // (the ranges read in place)
            for (int i = 0; i < 16; i++) if ((read_mask >> i) & 1) heap_clean(st.sbuf[stage][i].addr, st.sbuf[stage][i].size);
        return;
    }
    sb_eff_on = true;
    memcpy(sb_eff[stage], st.sbuf[stage], sizeof sb_eff[stage]);
    for (int i = 0; i < 16; i++) {
        Range *r = &sb_eff[stage][i];
        if (!r->addr || !((read_mask >> i) & 1)) continue;
        snap_slot_class = stage == 5 ? cs_slot_class(st.program->stages[5].code_addr, st_cs_stores, i) : -1;
        r->addr = snap_storage(r->addr, r->size, stage == 5);
        snap_slot_class = -1;
        heap_clean(r->addr, r->size);  // (the copy or the original, whichever the stage reads)
    }
}

// The driver constants of a graphics stage (cbuf 0, size bytes): zero but for the stage's storage buffer table at
// base (16 bytes an entry: address low, high, size). Compared by the entries within size.
static uint32_t gss_bias[2][16];  // (NXGLUE_DEBUG_FEATURE=gmem_ssbo) the driver constants' fourth word of each entry (gss_prepare)
static VkSpan drv_dedupe(int stage, uint64_t size) {
    static struct { uint64_t seq, size; int stage; Range sb[16]; uint32_t bias[16]; VkSpan span; } last[2];
    int slot = stage == 1;
    uint32_t base = 0x110 + 0x100 * (stage == 1 ? 4 : 0);
    int ne = size > base ? (int)((size - base + 15) / 16) : 0;
    if (ne > 16) ne = 16;
    uint64_t seq = vk_pending_seq();
    const Range *sb = sbufs(stage);  // (overlap: a snapshotted range's copy)
    if (last[slot].seq == seq && last[slot].size == size && last[slot].stage == stage &&
        !memcmp(last[slot].sb, sb, (size_t)ne * sizeof(Range)) && !memcmp(last[slot].bias, gss_bias[slot], sizeof gss_bias[slot])) {
        prof_cb_reused++;
        return last[slot].span;
    }
    uint32_t drv[0x800 / 4];
    memset(drv, 0, size);
    for (int i = 0; i < ne; i++) {  // (an entry may run past size: drv is 0x800 bytes, only size of them are copied)
        uint32_t *e = &drv[(base + 16 * i) / 4];
        e[0] = (uint32_t)sb[i].addr;
        e[1] = (uint32_t)(sb[i].addr >> 32);
        e[2] = (uint32_t)sb[i].size;
        e[3] = gss_bias[slot][i];
    }
    drv_set_point_size(drv, size, g_vk.props.limits.pointSizeRange[1]);  // (c[0x0][0x610]: drvconst.h)
    VkSpan s = vk_transient_copy(drv, size, 256);
    last[slot].seq = seq; last[slot].size = size; last[slot].stage = stage; last[slot].span = s;
    memcpy(last[slot].sb, sb, (size_t)ne * sizeof(Range));
    memcpy(last[slot].bias, gss_bias[slot], sizeof gss_bias[slot]);
    prof_cb_copied++;
    return s;
}

// Uniform reads past the size the game bound read 0 on Maxwell. Vulkan's basic robustBufferAccess doesn't promise
// zeros there (any value inside the buffer may come back), robustBufferAccess2 is missing on Arm's driver and on PanVK
// before v11, and the core doesn't enable it where it exists. So a slot bound shorter than its shader's reads reach is
// copied with zeros up to that reach: the end of the last vec4 read at a fixed offset (ShaderInfo.cbuf_used), or the
// whole 64 KB slot for a register-indexed slot (declared as 4096 vec4, the index clamped there).
// NXGLUE_DEBUG_FEATURE=cbuf_zero_pad: 0 none (as before), 1 fixed-offset slots only (default: in one game's level ~300 binds a
// second, a few KB of zeros), 2 also register-indexed slots (the same scene: ~55 MB a second more uploads, 7x).
int cbuf_pad_mode(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:cbuf_zero_pad");
        mode = e ? atoi(e) : 1;
        if (mode < 0 || mode > 2) mode = 1;
        LOG("[vk] uniform buffers bound short: %s (NXGLUE_DEBUG_FEATURE=cbuf_zero_pad=%d)\n",
            mode == 0 ? "as bound (reads past the end are the driver's)" : mode == 1 ? "fixed-offset reads past the end read 0"
                                                                                    : "every read past the end reads 0", mode);
    }
    return mode;
}

IndSrc g_ind, g_ind_cs;
VkDescriptorBufferInfo g_ind_cs_drv;  // (an indirect dispatch's own copy of its driver constants: the group counts go there)
bool g_ind_cs_drv_set;
static VkDescriptorBufferInfo cbuf_info(int stage, ShaderInfo *si, int k, uint32_t gx, uint32_t gy, uint32_t gz) {
    static const uint8_t zeros[0x10000];
    if (k == 0) {
        if (stage != 5 && cbuf_lean()) {  // (the size as below)
            uint64_t size = si->cbuf_size[0] > 0x800 ? 0x800 : (si->cbuf_size[0] ? si->cbuf_size[0] : 256);
            return ubo_span(drv_dedupe(stage, size), size);
        }
        uint32_t drv[0x800 / 4] = {0};
        const Range *sb = sbufs(stage);  // (overlap: a snapshotted range's copy)
        if (stage == 5) {
            drv[0x200 / 4] = gx; drv[0x204 / 4] = gy; drv[0x208 / 4] = gz;
            for (int i = 0; i < 16; i++) {
                uint32_t *u = &drv[(0x210 + 16 * i) / 4];
                u[0] = (uint32_t)st.ubuf[5][i].addr; u[1] = (uint32_t)(st.ubuf[5][i].addr >> 32); u[2] = (uint32_t)st.ubuf[5][i].size;
                uint32_t *e = &drv[(0x310 + 16 * i) / 4];
                e[0] = (uint32_t)sb[i].addr; e[1] = (uint32_t)(sb[i].addr >> 32); e[2] = (uint32_t)sb[i].size;
            }
        } else {
            uint32_t base = 0x110 + 0x100 * (stage == 1 ? 4 : 0);
            for (int i = 0; i < 16; i++) {
                uint32_t *e = &drv[(base + 16 * i) / 4];
                e[0] = (uint32_t)sb[i].addr;
                e[1] = (uint32_t)(sb[i].addr >> 32);
                e[2] = (uint32_t)sb[i].size;
                e[3] = gss_bias[stage == 1][i];
            }
        }
        uint64_t size = si->cbuf_size[0] > sizeof drv ? sizeof drv : (si->cbuf_size[0] ? si->cbuf_size[0] : 256);
        if (size < 0x500 && stage == 5) size = 0x500;
        if (stage != 5) drv_set_point_size(drv, size, g_vk.props.limits.pointSizeRange[1]);
        if (stage == 5 && g_ind_cs.on) {  // (not shared with another dispatch: the GPU copies the group counts into it)
            g_ind_cs_drv = ubo_span(vk_transient_copy(drv, size, 256), size);
            g_ind_cs_drv_set = true;
            return g_ind_cs_drv;
        }
        return ubo_span(copy_dedupe(stage == 5 ? DEDUPE_DRV_C : stage == 1 ? DEDUPE_DRV_F : DEDUPE_DRV_V, drv, size, 256), size);
    }
    if (k == 1) {  // compiler constants stored after the shader code
        NvnShaderStage *ss = &st.program->stages[stage];
        uint64_t size = ss->const_size ? ss->const_size : 16;
        if (size < si->cbuf_size[1]) size = si->cbuf_size[1];
        return ubo_span(guest_copy(ss->code_addr + ss->const_offset, size), size);  // (constant: shared per submission)
    }
    if (k == 2 && maxwell_pool_textures) {
        // c[2], the texture handle buffer, as the hardware has it: the bound textures' handles from 0x20, the bound
        // images' from IMG_SLOT_BASE, the separate textures' / samplers' from SEP_TEX_BASE / SEP_SMP_BASE. Read as
        // data only by pool lookups (L1b: a handle register loaded from c[2] on one path and from memory on another, so
        // no bound slot of its own; separate handles: two words ORed, Tier C); bound lookups never read it. With pool
        // lookups off it stays zeros, as before.
        uint64_t hb[0x800 / 8] = {0};
        memcpy(&hb[0x20 / 8], st.tex[stage], sizeof st.tex[stage]);
        memcpy(&hb[IMG_SLOT_BASE / 8], st.img[stage], sizeof st.img[stage]);
        memcpy(&hb[SEP_TEX_BASE / 8], st.sep_tex[stage], sizeof st.sep_tex[stage]);   // (separate textures / samplers: a
        memcpy(&hb[SEP_SMP_BASE / 8], st.sep_smp[stage], sizeof st.sep_smp[stage]);   // shader ORs the two words, shader.h)
        uint64_t size = si->cbuf_size[2] ? si->cbuf_size[2] : 256;
        if (size > sizeof hb) {  // (register-indexed: zeros past the handles)
            VkSpan sp = vk_transient(size, 256);
            memset(sp.ptr, 0, size);
            memcpy(sp.ptr, hb, sizeof hb);
            return ubo_span(sp, size);
        }
        return ubo_span(copy_dedupe(stage == 5 ? DEDUPE_HB_C : stage == 1 ? DEDUPE_HB_F : DEDUPE_HB_V, hb, size, 256), size);
    }
    int idx = k - 3;  // cbuf_base
    Range r = (idx >= 0 && idx < 18) ? st.ubuf[stage][idx] : (Range){0, 0};
    uint64_t size = si->cbuf_size[k] ? si->cbuf_size[k] : 256;  // (the shader's reach: 0x10000 when register-indexed)
    if (!r.addr) return ubo_span(vk_transient_copy(zeros, size, 256), size);
    bool dyn = si->cbuf_dynamic & (1u << k);
    if (dyn && size > 0x10000) size = 0x10000;
    uint64_t have = size;  // (the game's bytes copied; size: the range bound)
    if (r.size && size > r.size) {
        have = r.size;
        // the reach: a fixed-offset slot's last vec4 read (cbuf_used), a register-indexed one's 64 KB
        uint64_t reach = !dyn && si->cbuf_used[k] && si->cbuf_used[k] < size ? si->cbuf_used[k] : size;
        int pad = cbuf_pad_mode();
        if (reach > have && (pad == 2 || (pad == 1 && !dyn))) {  // (zeros from the bound end to the reach: cbuf_pad_mode)
            size = reach;
            prof_cbpad_n[dyn]++;
        } else size = have;
    }
    if (size < 16) size = 16;
    if (size == 16 && have < 16) have = 16;  // (not padded: as many bytes as bound, as before)
    if (vk_dmap_census()) vk_dmap_ubo_seen(r.addr, have);  // (dma-heap census: a pool a uniform buffer is bound from is copied for good)
    // snapshot: later CPU writes must not leak in. Shared by the draws of one submission binding the same range:
    // within a command list nothing writes guest memory (no inline UpdateUniformBuffer: that writes through below
    // and drops the shared copies).
    // (lazy heap chunks) pointers in it import their chunks: scanned once per shared copy (NXGLUE_DEBUG_FEATURE=-scan_once:
    // at every draw, as before)
    static int scan_once = -1;
    if (scan_once < 0) scan_once = gfxhost__env_on("NXGLUE_DEBUG_FEATURE:scan_once", 1);
    // (NXGLUE_DEBUG_TUNE=pool_dmaheap_ubo: a uniform buffer in a pool on a dma-buf is read in place - not padded, aligned; an inline UpdateUniformBuffer into such a pool later in the submission flushes first)
    if (size == have && !gc_lazy && vk_dmap_ubo() && !(ovs_flags() & OVS_NO_INPLACE) && ipg_dmap_ok() &&
        !(r.addr & (g_vk.props.limits.minUniformBufferOffsetAlignment - 1))) {
        VkSpan s = {0};
        if (vk_dmap_direct(r.addr, size, true, &s.buf, &s.off)) {
            dmap_ubo_seq = vk_pending_seq();
            if (ovv_n) ovv_note(2, r.addr, size, s.buf, s.off, 2, 1);  // (NXGLUE_DEBUG_TEST=overlap_verify: sampled too; off: one compare)
            return ubo_span(s, size);
        }
    }
    if (gc_lazy && si->uses_gmem && scan_once) return ubo_span(guest_copy_pad(r.addr, have, size, true, dyn), size);
    if (gc_lazy && si->uses_gmem) gc_scan_pointers((const uint32_t *)(uintptr_t)r.addr, have);
    return ubo_span(guest_copy_pad(r.addr, have, size, false, dyn), size);
}
VkDescriptorBufferInfo mv_cur_cbuf(const ShaderInfo *vi, int k) { return cbuf_info(0, (ShaderInfo *)vi, k, 0, 0, 0); }



// In-place reboot (device.c backend_reset; GPU idle): drop what is keyed by guest addresses - programs by code
// address (the old Prog / Pipe objects are leaked, so pipeline keys holding their pointers can't collide), compute
// programs, shared copies - and the heap import: its pages are replaced (re-imported on first use).
void vk_exec_reset(void) {
    kt_clear(&prog_kt);
    kt_clear(&prog_alias_kt);
    kt_clear(&pipe_kt);
    key_gen++;  // (the key memo: the tables' answers are gone)
    ds_gen++;   // (set reuse: the heap import below is destroyed at once)
    kt_clear(&cs_kt);
    kt_clear(&cs_alias_kt);
    gcopy_gen++;
    gmir_reset();
    vk_lrt_reset();
    region_imports_reset();
    vk_dmap_reset();
    mirror_reset();
    if (gmem_buf) {
#ifdef __linux__
        bool placed = gmem_placed;
        heap_unmap_placed();
#endif
        vkDestroyBuffer(g_vk.dev, gmem_buf, NULL);
        vkFreeMemory(g_vk.dev, gmem_mem, NULL);
        gmem_buf = VK_NULL_HANDLE;
        gmem_mem = VK_NULL_HANDLE;
#ifdef __linux__
        if (placed && !gfxhost__reset_guest(HEAP_BASE, HEAP_BASE + HEAP_MAX)) FATAL("cannot restore the guest heap mapping\n");
        gmem_dmabuf = false;  // (the next boot decides again)
#endif
    }
    gmem_size = gmem_tried = 0;
    for (int k = 0; k < gc_n; k++) {  // (lazy chunks: their pages are replaced too)
        if (gc[k].buf) { vkDestroyBuffer(g_vk.dev, gc[k].buf, NULL); vkFreeMemory(g_vk.dev, gc[k].mem, NULL); }
        memset(&gc[k], 0, sizeof gc[k]);
    }
    gc_imported = 0; gc_scanned = 0; gc_imported_bytes = 0; gc_gen++;  // (gc_remembered stays: the same heap layout next boot)
    gc_remembered_heap = 0;  // (imported again at the next boot's first chunk set)
    if (gc_miss) { memset(gc_miss, 0, sizeof(uint32_t) * GC_MAX); memset(gc_miss + GC_MAX, 0xFF, sizeof(uint32_t) * GC_MAX); }
    for (uint32_t i = 0; vc_tab && i < vc_cap; i++)  // (the vertex cache: copies of the old pages)
        if (vc_tab[i].buf) vmaDestroyBuffer(g_vk.vma, vc_tab[i].buf, vc_tab[i].mem);
    if (vc_tab) memset(vc_tab, 0, vc_cap * sizeof *vc_tab);
    vc_npend = 0;
    vc_free_dead(true);
    vc_bytes = 0;
    if (vc_page_gpu) memset(vc_page_gpu, 0, HEAP_MAX / VC_PAGE);
    vc_epoch++;
    snap_reset();  // (overlap: the storage copies' ring follows the heap, decided again once it is set up)
    st_defaults();
}

// Shadow (sampler*Shadow) slots need a depth view whose format can be compared (VUID-vkCmdDrawIndexed-None-06479):
// the colour dummy or a colour texture there is replaced by a 1x1 depth dummy at 1.0 (lit, textures.c) - an R16 / R32F
// colour texture by its depth twin instead (textures.c vk_depth_twin_view). Each cause is
// logged once (NXGLUE_DEBUG_LOG=shadow_slot_log=1: every change of cause / handle, up to 200 lines), with the texture's
// address, size and format, so a run shows why the slot had nothing usable.
static void shadow_slot_check(int stage, const ShaderTexture *st_, int i, uint64_t h, uint32_t tic, const NvnTexEntry *e,
                              NvnTexture *t, VkImageView *view) {
    VkImageView dummy = vk_dummy_view(st_->type);
    if (*view && *view != dummy && t && vk_tex_depth_compare(t)) return;
    enum { HANDLE0, NO_ENTRY, FINALIZED, UNREGISTERED, MULTISAMPLE, FEEDBACK_ARRAY, VIEW_FAILED, TYPE_MISMATCH,
           DEPTH_NO_COMPARE, COLOUR, NCAUSE };
    static const char *names[NCAUSE] = {"handle 0 (nothing bound)", "handle past the texture pool", "texture finalized",
                                        "pool slot not registered", "multisample texture", "feedback snapshot as array",
                                        "view creation failed", "type mismatch", "depth format without compare support",
                                        "colour format"};
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    int why;
    if (!h) why = HANDLE0;
    else if (!e) why = NO_ENTRY;
    else if (!t) why = e->dead_format ? FINALIZED : UNREGISTERED;
    else if (*view == dummy || !*view) {
        bool fb = false;
        for (int k = 0; k < nfeedback; k++) fb |= feedback[k].tex == e->tex;
        why = b && b->samples > 1 ? MULTISAMPLE : fb && st_->type == TEXTYPE_2D_ARRAY ? FEEDBACK_ARRAY : !*view ? VIEW_FAILED : TYPE_MISMATCH;
    } else why = b && (b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? DEPTH_NO_COMPARE : COLOUR;
    if (why == COLOUR) {   // (a colour image the console compares like depth: its depth twin, textures.c)
        VkImageView tv = vk_depth_twin_view(b, st_->type);
        if (tv) { *view = tv; return; }
    }
    static int verbose = -1, nverbose;
    static bool logged[NCAUSE];
    static int last_why = -1;
    static uint64_t last_h;
    if (verbose < 0) verbose = gfxhost__env_on("NXGLUE_DEBUG_LOG:shadow_slot_log", 0);
    bool log = !logged[why] || (verbose && nverbose < 200 && (why != last_why || h != last_h));
    if (log) {
        logged[why] = true;
        if (verbose) nverbose++;
        last_why = why; last_h = h;
        if (t)
            LOG("[vk] shadow slot t%d (stage %d, type %d) f%llu fs %016llx: %s - handle %#llx tic %u, texture %#llx %ux%ux%u "
                "target %u nvn fmt %#x vk fmt %d aspect %#x samples %u: 1x1 depth dummy instead%s\n",
                i, stage, st_->type, (unsigned long long)vk_frame_counter(), (unsigned long long)g_cur_fs_hash, names[why],
                (unsigned long long)h, tic, (unsigned long long)t->addr, t->width, t->height, t->depth, t->target, t->format,
                b ? b->format : 0, b ? b->aspect : 0, b ? b->samples : 0, verbose ? "" : " (once per cause)");
        else
            LOG("[vk] shadow slot t%d (stage %d, type %d) f%llu fs %016llx: %s - handle %#llx tic %u (finalized nvn fmt %#x): "
                "1x1 depth dummy instead%s\n", i, stage, st_->type, (unsigned long long)vk_frame_counter(),
                (unsigned long long)g_cur_fs_hash, names[why], (unsigned long long)h, tic, e && e->dead_format ? e->dead_format - 1 : 0,
                verbose ? "" : " (once per cause)");
    }
    *view = vk_dummy_depth_view(st_->type);
}

void texture_info(int stage, ShaderInfo *si, int i, VkDescriptorImageInfo *out, float sc[2], uint32_t wh[2], float fr[2]) {
    ShaderTexture *st_ = &si->tex[i];
    if (st_->pool) {  // (a pool lookup: no binding of its own, the pool set's - pool.c)
        sc[0] = sc[1] = fr[0] = fr[1] = 1;
        wh[0] = wh[1] = 0;
        *out = (VkDescriptorImageInfo){vk_default_sampler(true), vk_dummy_view(st_->type), VK_IMAGE_LAYOUT_GENERAL};
        return;
    }
    uint64_t h = shader_texture_handle(stage, st_);  // (bindless: the uniform buffer's word, now)
    VkImageView view = VK_NULL_HANDLE;
    VkSampler smp = VK_NULL_HANDLE;
    uint32_t tic = h & 0xFFFFF, tsc = (uint32_t)(h >> 20) & 0xFFF;
    sc[0] = sc[1] = 1;
    wh[0] = wh[1] = 0;
    fr[0] = fr[1] = 1;
    NvnTexEntry *ent = NULL;  // (shadow slots: what the view came from)
    if (h && st.tpool && tic < (uint32_t)st.tpool->count) {
        NvnTexEntry *e = ent = &((NvnTexEntry *)st.tpool->entries)[tic];
        if (!e->tex && e->dead_format) { extern bool nvn_slot_revive(NvnTexEntry *); nvn_slot_revive(e); }
        if (e->tex) {
            // Per-frame memo: ~2400 lookups per overworld frame recomputed the view (format / range math, cache
            // probe). The first lookup of a frame still runs vk_view (upload check); a view that may have been
            // destroyed (eviction, image re-created) bumps vk_view_gen. NXGLUE_DEBUG_FEATURE=-tex_memo disables.
            extern uint32_t vk_view_gen;
            extern uint64_t vk_frame_counter(void);
            static int nomemo = -1;
            if (nomemo < 0) nomemo = !gfxhost__env_on("NXGLUE_DEBUG_FEATURE:tex_memo", 1);
            static struct { NvnTexture *tex; uint64_t vh, frame; uint32_t gen; uint8_t type, has_view, stencil; VkImageView view; } memo[1024];
            uint64_t vh = e->has_view ? hash_words(0, &e->view, sizeof e->view) : 0, frame = vk_frame_counter();
            uint32_t ms = (uint32_t)((((uintptr_t)e->tex >> 4) ^ vh ^ (uint64_t)st_->type * 0x9E3779B97F4A7C15ull) & 1023);
            if (!nomemo && memo[ms].tex == e->tex && memo[ms].vh == vh && memo[ms].frame == frame && memo[ms].gen == vk_view_gen &&
                memo[ms].type == st_->type && memo[ms].has_view == e->has_view && memo[ms].stencil == st_->stencil) {
                view = memo[ms].view;
            } else {
                view = vk_view_aspect(naliases ? alias_read(e->tex) : e->tex, &e->view, e->has_view, false, st_->type, st_->stencil);
                memo[ms].tex = e->tex; memo[ms].vh = vh; memo[ms].frame = frame; memo[ms].gen = vk_view_gen;
                memo[ms].type = (uint8_t)st_->type; memo[ms].has_view = e->has_view; memo[ms].stencil = st_->stencil; memo[ms].view = view;
            }
            if (!st_->stencil && __atomic_load_n(&nvn_stencil_mode_seen, __ATOMIC_RELAXED) && renderer_format_has_stencil(e->tex->format) &&
                nvn_ds_mode(e->tex, &e->view, e->has_view) == 1) {
                static int nlog;  // (compute, a slot past 15, a shadow tap or a variant still building: the depth view)
                if (nlog++ < 4)
                    LOG("[vk] stencil-mode texture %ux%u fmt %#x in a stage %d slot %d that isn't a stencil slot: depth read\n",
                        e->tex->width, e->tex->height, e->tex->format, stage, i);
            }
            renderer_texture_scale(e->tex, &sc[0], &sc[1]);
            renderer_texture_fraction(e->tex, &fr[0], &fr[1]);
            wh[0] = e->tex->width; wh[1] = e->tex->height;
            for (int k = 0; k < nfeedback; k++)
                if (e->tex == feedback[k].tex && (st_->type == TEXTYPE_2D || st_->type == TEXTYPE_2D_ARRAY) && !st_->stencil) {
                    if (feedback_levels() && e->tex->backend) {  // (this view's levels: a view that misses the target keeps its own)
                        uint32_t lv0, nlv, ly0, nly;
                        vk_view_range(e->tex->backend, e->has_view ? &e->view : NULL, &lv0, &nlv, &ly0, &nly);
                        if (nlv > 32) nlv = 32;
                        if (lv0 != feedback[k].lv0 || nlv != feedback[k].nlv || ly0 != feedback[k].ly0) continue;
                    }
                    view = feedback[k].view;
                    if (st_->type == TEXTYPE_2D_ARRAY) view = vk_dummy_view(TEXTYPE_2D_ARRAY);  // (2D snapshot as array: rare)
                    break;
                }
            if (__builtin_expect(g_upin.tex != NULL, 0) && e->tex == g_upin.tex && stage == 1 && st_->type == TEXTYPE_2D && !st_->stencil) {
                view = g_upin.view;   // (pass_upin: the matched draw's scene input, upscaled to its target's size)
                sc[0] = g_upin.sc[0], sc[1] = g_upin.sc[1];
                fr[0] = fr[1] = 1;
            }
        } else if (e->dead_format) {
            nvn_dead_slot_sampled(e, tic);
        }
    }
    if (h && st.spool && tsc < (uint32_t)st.spool->count) {
        NvnSamplerDesc *sd = &((NvnSamplerDesc *)st.spool->entries)[tsc];
        smp = st_->stencil ? vk_sampler_stencil(sd) : st_->shadow && !sd->compare_mode ? vk_sampler_shadow(sd) : vk_sampler(sd);
    }
    if (!smp && st_->stencil) smp = vk_sampler_stencil(NULL);
    if (st_->shadow)
        shadow_slot_check(stage, st_, i, h, tic, ent, ent && ent->tex ? (naliases ? alias_read(ent->tex) : ent->tex) : NULL, &view);
    if (st_->bindless && (!ent || !ent->tex))
        bindless_bad(stage, st_, h, !h ? "no handle (no uniform buffer there, or a zero word)" : st.tpool && tic < (uint32_t)st.tpool->count ? "no texture at the handle" : "handle past the texture pool");
    if (!view) view = vk_dummy_view(st_->type);
    if (!smp) smp = vk_default_sampler(true);
    *out = (VkDescriptorImageInfo){smp, view, VK_IMAGE_LAYOUT_GENERAL};
}

// ---- a storage image's descriptor (SUST.B: ShaderInfo.img[k] at binding IMG_BINDING + k). Its handle is read as a
// bindless texture's (shader_texture_handle: the uniform buffer word, now) or, for c[2] from IMG_SLOT_BASE, the bound
// image slot's (st.img: nvnCommandBufferBindImage; the first ones logged); the texture at the handle's texture pool
// index, the view textures.c vk_storage_view gives (one level, GENERAL layout). Anything it can't bind - no texture,
// an integer / sRGB / depth one, a resolution-scaled one in a graphics stage (compute: its side image, storage_side.h),
// a type mismatch - gets a 1x1 dummy (the stores go nowhere) and is counted and logged the first times (never fatal).
static uint64_t image_binds, image_bad;
static float img_row[IMG_MAX][4];  // (image_info) the bound images' rscale rows (IMG_RSCALE_ROW), for stage_set
static VkDescriptorImageInfo image_info(int stage, const ShaderImage *im, int k) {
    ShaderTexture q = {.type = im->type, .bindless = true, .bindless_cbuf = im->bindless_cbuf, .bindless_offset = im->bindless_offset};
    uint64_t h;
    if (im->bindless_cbuf == 2) {  // bound image slot (translate.c emit_sust)
        int slot = ((int)im->bindless_offset - IMG_SLOT_BASE) / 8;
        h = stage >= 0 && stage < 6 && slot >= 0 && slot < IMG_SLOTS ? st.img[stage][slot] : 0;
        static int nlog;
        if (nlog < 16) {
            nlog++;
            LOG("[vk] storage image: bound slot %d (stage %d, c[2][%#x]) holds handle %#llx%s\n", slot, stage, im->bindless_offset,
                (unsigned long long)h, nlog == 16 ? " (further ones not logged)" : "");
        }
    } else {
        h = shader_texture_handle(stage, &q);
    }
    uint32_t tic = h & 0xFFFFF;
    const char *why = NULL;
    VkImageView view = VK_NULL_HANDLE;
    NvnTexture *t = NULL;
    img_row[k][0] = img_row[k][1] = 1, img_row[k][2] = img_row[k][3] = 0;
    image_binds++;
    if (!h) why = "no handle (no uniform buffer there, or a zero word)";
    else if (!st.tpool || tic >= (uint32_t)st.tpool->count) why = "handle past the texture pool";
    else {
        NvnTexEntry *e = &((NvnTexEntry *)st.tpool->entries)[tic];
        if (!(t = e->tex)) why = "no texture at the handle";
        else view = vk_storage_view(t, &e->view, e->has_view, im->type, stage == 5, &why,  // (5: compute, outside any pass)
                                   im->scaled ? img_row[k] : NULL);
    }
    if (!view) {
        uint64_t n = ++image_bad;
        if (n <= 8 || (n & (n - 1)) == 0)
            LOG("[vk] storage image: %s (stage %d, c[%u][%#x], handle %#llx, texture fmt %#x %ux%u flags %#x): dummy image "
                "(%llu of %llu storage image binds)\n", why ? why : "?", stage, im->bindless_cbuf, im->bindless_offset,
                (unsigned long long)h, t ? t->format : 0, t ? t->width : 0, t ? t->height : 0, t ? t->flags : 0,
                (unsigned long long)n, (unsigned long long)image_binds);
        view = vk_dummy_storage_view(im->type);
    }
    return (VkDescriptorImageInfo){VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
}

// ---- storage slots as their own buffers (NXGLUE_DEBUG_FEATURE=gmem_ssbo; shader.h maxwell_gmem_ssbo, translate.c gss_plan)
// A vertex / fragment shader's loads traced to storage slot k's descriptor read binding GSS_BINDING + k: here the
// slot's range - out of the heap import or the driver-memory heap (buffer + offset), or with the copies' table
// (gmir_on: no heap here) a copy of just that range (gmir_place_locked: the GPU's own copy where a storing dispatch
// made one) - bound from an offset the device allows (minStorageBufferOffsetAlignment); the driver constants' fourth
// word of the entry (gss_bias, drv_dedupe) says where the slot's address sits in the binding. Loads only: stores and
// untraced accesses keep the heap / the table. A slot that can't be bound gets 16 zero bytes (its loads read 0).
static VkDescriptorBufferInfo gss_info[2][16];
// NXGLUE_DEBUG_FEATURE=gmem_ssbo_outside=0: a slot outside the heap reads 0 (16 zero bytes), as before; default: a copy of its range.
// The copy is at most gss_copy_max() bytes (the loads past it read 0, counted and logged: limit_stats.h). It was a fixed
// 16 MB (GSS_COPY_MAX, NXGLUE_DEBUG_TUNE=gmem_ssbo_outside_mb=16); now, once at the first such slot: what one storage binding
// may span (maxStorageBufferRange) and the transient ring can stage (a copy past its 64 MB chunks gets a chunk of its
// own: a quarter of the budget of the ring's memory heap), at least 16 MB. No allocation: the ring's chunks.
#define GSS_COPY_MAX (16ull << 20)
static uint64_t gss_copies;
static uint64_t gss_copy_max(void) {
    static uint64_t m;
    if (m) return m;
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:gmem_ssbo_outside_mb");
    if (e && atoi(e) > 0) m = (uint64_t)atoi(e) << 20;
    else {
        m = g_vk.props.limits.maxStorageBufferRange;
        if (!m) m = 1ull << 27;
        VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = 1 << 20, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        uint32_t type;
        if (vmaFindMemoryTypeIndexForBufferInfo(g_vk.vma, &bi, &ai, &type) == VK_SUCCESS) {
            const VkPhysicalDeviceMemoryProperties *mp;
            vmaGetMemoryProperties(g_vk.vma, &mp);
            VmaBudget bud[VK_MAX_MEMORY_HEAPS];
            vmaGetHeapBudgets(g_vk.vma, bud);
            uint64_t q = bud[mp->memoryTypes[type].heapIndex].budget / 4;
            if (q && q < m) m = q;
        }
        if (m < GSS_COPY_MAX) m = GSS_COPY_MAX;
    }
    m &= ~3ull;
    LOG("[vk] storage slots outside the heap: copies up to %llu MB%s\n", (unsigned long long)(m >> 20),
        e && atoi(e) > 0 ? " (NXGLUE_DEBUG_TUNE=gmem_ssbo_outside_mb)" : " (device: binding range, ring budget)");
    return m;
}
static bool gss_copy_outside(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gmem_ssbo_outside");
        on = !e || atoi(e) != 0;
    }
    return on;
}
static void gss_prepare(int stage, const ShaderInfo *si) {
    memset(gss_bias[stage], 0, sizeof gss_bias[stage]);
    if (!si->gss_mask) return;
    const Range *sb = sbufs(stage);  // (overlap: a snapshotted range's copy, as the driver constants have it)
    uint64_t align = g_vk.props.limits.minStorageBufferOffsetAlignment, lim = g_vk.props.limits.maxStorageBufferRange;
    if (align < 4) align = 4;
    if (!lim) lim = 1ull << 27;
    uint64_t pending = vk_pending_seq();
    for (int k = 0; k < 16; k++) {
        if (!(si->gss_mask & (1u << k))) continue;
        Range r = sb[k];
        bool ok = false;
        uint64_t at = 0, range = 0, bias = 0;
        VkBuffer buf = VK_NULL_HANDLE;
        if (r.addr && r.size && r.addr >= HEAP_BASE && r.addr + r.size <= HEAP_BASE + HEAP_MAX) {
            if (gmir_on()) {
                uint64_t lo = r.addr & ~3ull, hi = (r.addr + r.size + 3) & ~3ull;
                gmir_init();
                pthread_mutex_lock(&gmir_lock);
                uint64_t off = gmir_place_locked(stage, lo, hi, false, true, NULL, pending);
                pthread_mutex_unlock(&gmir_lock);
                if (off != ~0ull) {
                    at = off & ~(align - 1), range = off - at + (hi - lo), bias = off - at + (r.addr - lo);
                    buf = gmir_buf, ok = true;
                }
            } else if (!gc_shift) {
                VkDescriptorBufferInfo h = gmem_info();
                uint64_t o = r.addr - HEAP_BASE;
                if (gmem_buf && h.buffer == gmem_buf && o + r.size <= h.range) {
                    at = o & ~(align - 1), range = o - at + r.size, bias = o - at;
                    buf = gmem_buf, ok = true;
                }
            }
        }
        if (ok && range > lim) {  // (the slot's start is inside: the loads past the limit read 0)
            range = lim & ~3ull;
            uint64_t nr = gfxhost__lim_count(GFXHOST_LIM_GSS_RANGE);
            if (!(nr & (nr - 1)))
                LOG("[vk] limit hit (%llu so far): storage slot cut to maxStorageBufferRange %llu MB (stage %d slot %d, %#llx+%#llx): loads past it read 0\n",
                    (unsigned long long)nr, (unsigned long long)(lim >> 20), stage, k, (unsigned long long)r.addr, (unsigned long long)r.size);
        }
        if (!ok && r.addr && r.size && gss_copy_outside()) {
            // a range outside the heap (memory the port maps elsewhere, e.g. physical memory in the alias region):
            // loads only, so a copy of the range, shared per submission as uniform buffers are (up to gss_copy_max();
            // loads past it read 0). The game bound it, so it is mapped, as a uniform buffer's range is.
            uint64_t lo = r.addr & ~3ull, hi = (r.addr + r.size + 3) & ~3ull;
            uint64_t cap = gss_copy_max();
            if (hi - lo > cap) {
                uint64_t n = gfxhost__lim_count(GFXHOST_LIM_GSS_CUT);
                if (!(n & (n - 1)))
                    LOG("[vk] limit hit (%llu so far): storage slot outside the heap cut to %llu MB (stage %d slot %d, %#llx+%#llx): loads past %#llx read 0\n",
                        (unsigned long long)n, (unsigned long long)(cap >> 20), stage, k, (unsigned long long)r.addr,
                        (unsigned long long)r.size, (unsigned long long)(lo + cap));
                hi = lo + cap;
            }
            VkSpan cp = guest_copy(lo, hi - lo);
            if (!(cp.off & (align - 1))) {
                buf = cp.buf, at = cp.off, range = hi - lo, bias = r.addr - lo, ok = true;
                if (!gss_copies++) LOG("[vk] storage slot outside the heap (stage %d slot %d, %#llx+%#llx): bound as a copy of its range (NXGLUE_DEBUG_FEATURE=gmem_ssbo_outside)\n", stage, k, (unsigned long long)r.addr, (unsigned long long)r.size);
            }
        }
        if (!ok) {
            static const uint32_t zero[4];
            VkSpan z = vk_transient_copy(zero, sizeof zero, 256);
            buf = z.buf, at = z.off, range = sizeof zero, bias = 0;
        }
        gss_info[stage][k] = (VkDescriptorBufferInfo){buf, at, range};
        gss_bias[stage][k] = (uint32_t)bias;
    }
}

// Writes the descriptor set of one stage. gx..gz: compute group counts (driver constants).
// pre_ii: texture descriptors already resolved by the caller (draw: fragment textures, needed earlier for the
// viewport decision), or NULL.
float g_alpha_ref;    // the draw's alpha test reference (ARef, binding AREF_BINDING: alpha_test_func)
float g_point_size;   // the draw's point size (PSize, binding PSIZE_BINDING: point_size_now)


// dyn / ndyn: the set's dynamic offsets are appended at dyn[*ndyn] (binding order, as vkCmdBindDescriptorSets takes
// them); NULL for programs without dynamic buffers (compute).
VkDescriptorSet stage_set(Prog *p, VkDescriptorSetLayout layout, uint32_t set, int stage, ShaderInfo *si, const float *rscale_row0, uint32_t gx, uint32_t gy, uint32_t gz, const VkDescriptorImageInfo *pre_ii,
                                 uint32_t *dyn, uint32_t *ndyn) {
    VkWriteDescriptorSet w[MAX_BIND];
    VkDescriptorBufferInfo bi[MAX_BIND];
    VkDescriptorImageInfo ii[MAX_BIND];
    uint32_t dbind[MAX_BIND], doff[MAX_BIND];
    int n = 0, nd = 0;
    int sg = stage == 1 ? 1 : 0;
    bool lean = cbuf_lean();
    float rs[66][4];  // ([65]: mirror mode, renderer.m) (lean: only rows 0, 1..ntex and 65 are set and read)
    if (!lean) memset(rs, 0, sizeof rs);
    rs[0][0] = rs[0][1] = 1; rs[0][2] = rs[0][3] = 0;
    if (rscale_row0) memcpy(rs[0], rscale_row0, 16);
    rs[65][0] = rs[65][1] = rs[65][2] = rs[65][3] = 0;  // (mirror mode's row: unused)
    if (stage < 2) gss_prepare(stage, si);  // (before the driver constants: their entries' fourth words)
    for (int i = 0; i < p->nbinds; i++) {
        VkBindingInfo *b = &p->binds[i];
        if (b->set != set) continue;
        w[n] = VKI(WriteDescriptorSet, .dstBinding = b->binding,
                                      .descriptorCount = 1, .descriptorType = b->type);
        if (b->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && b->binding >= 32) {
            int ti = (int)b->binding - 32;
            float sc[2], fr[2]; uint32_t wh[2];
            if (ti < si->ntex && pre_ii && ti < 64) {
                ii[n] = pre_ii[ti]; sc[0] = tex_sc[sg][ti][0]; sc[1] = tex_sc[sg][ti][1]; wh[0] = tex_wh[sg][ti][0]; wh[1] = tex_wh[sg][ti][1];
                fr[0] = tex_fr[sg][ti][0]; fr[1] = tex_fr[sg][ti][1];
            }
            else if (ti < si->ntex) texture_info(stage, si, ti, &ii[n], sc, wh, fr);
            else { ii[n] = (VkDescriptorImageInfo){vk_default_sampler(true), vk_dummy_view(TEXTYPE_2D), VK_IMAGE_LAYOUT_GENERAL}; sc[0] = sc[1] = 1; wh[0] = wh[1] = 0; fr[0] = fr[1] = 1; }
            if (ti < 64) {
                tex_sc[sg][ti][0] = sc[0]; tex_sc[sg][ti][1] = sc[1];
                tex_wh[sg][ti][0] = wh[0]; tex_wh[sg][ti][1] = wh[1];
                tex_fr[sg][ti][0] = fr[0]; tex_fr[sg][ti][1] = fr[1];
            }
            w[n].pImageInfo = &ii[n];
        } else if (b->type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && b->binding >= IMG_BINDING && b->binding < IMG_BINDING + IMG_MAX) {
            int k = (int)b->binding - IMG_BINDING;  // (SUST.B: image_info)
            ii[n] = k < si->nimg ? image_info(stage, &si->img[k], k)
                                 : (VkDescriptorImageInfo){VK_NULL_HANDLE, vk_dummy_storage_view(TEXTYPE_2D), VK_IMAGE_LAYOUT_GENERAL};
            w[n].pImageInfo = &ii[n];
        } else if (is_ubo(b->type) && b->binding < 17) {
            bi[n] = cbuf_info(stage, si, (int)b->binding, gx, gy, gz);
            w[n].pBufferInfo = &bi[n];
        } else if (is_ubo(b->type) && stage == 0 && b->binding >= PCB_BINDING && b->binding < PCB_BINDING + 18) {
            // (the velocity variant, exec_mv.c) last frame's block k; this frame's where the draw has none
            if (!mv_prev_info((int)b->binding - PCB_BINDING, &bi[n])) bi[n] = cbuf_info(stage, si, (int)b->binding - PCB_BINDING, gx, gy, gz);
            w[n].pBufferInfo = &bi[n];
        } else if (is_ubo(b->type) && stage == 0 && b->binding == NHT_BINDING) {
            mv_nht_info(&bi[n]);
            w[n].pBufferInfo = &bi[n];
        } else if (b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && b->binding >= GSS_BINDING && b->binding < GSS_BINDING + 16 && stage < 2) {
            bi[n] = gss_info[stage][b->binding - GSS_BINDING];
            w[n].pBufferInfo = &bi[n];
        } else if (b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && stage == 0 && b->binding == RTC_BINDING) {
            bi[n] = rt_cap_info();   // (exec_rt.c: the capture variant's positions buffer)
            w[n].pBufferInfo = &bi[n];
        } else if (b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            bi[n] = b->binding != GFAST_BUFFER_INDEX ? gmem_info()
                    : gmir_on() ? (gmir_init(), (VkDescriptorBufferInfo){gmir_buf, 0, GMIR_SIZE}) : gfast_info();
            w[n].pBufferInfo = &bi[n];
        } else {
            continue;  // rscale: written below, once the textures (and their scales) are known
        }
        n++;
    }
    for (int i = 0; i < p->nbinds; i++) {
        VkBindingInfo *b = &p->binds[i];
        if (b->set != set || !is_ubo(b->type) ||
            (b->binding != 18 && b->binding != GMAP_BUFFER_INDEX && b->binding != AREF_BINDING &&
             b->binding != PSIZE_BINDING && !(b->binding == RTD_BINDING && stage == 0))) continue;
        w[n] = VKI(WriteDescriptorSet, .dstBinding = b->binding,
                                      .descriptorCount = 1, .descriptorType = b->type);
        if (b->binding == GMAP_BUFFER_INDEX) {  // (compute) this dispatch's fast-copy table: gfast_prepare
            uint32_t mt[(GMAP_MAX + 1) * 4];      // (copies: every stage; a dispatch's was made before, gmir_table)
            if (gmir_on() && stage != 5) gmir_table(stage, false, NULL, mt);
            bi[n] = ubo_span(vk_transient_copy(gmir_on() && stage != 5 ? mt : gmap_tab, sizeof gmap_tab, 256), sizeof gmap_tab);
        } else if (b->binding == AREF_BINDING) {
            float a[4] = {g_alpha_ref, 0, 0, 0};
            bi[n] = ubo_span(copy_dedupe(DEDUPE_AREF, a, sizeof a, 256), sizeof a);
        } else if (b->binding == RTD_BINDING) {   // (exec_rt.c) the capture variant's slot block for this draw
            bi[n] = ubo_span(vk_transient_copy(g_rt_rd, sizeof g_rt_rd, 256), sizeof g_rt_rd);
        } else if (b->binding == PSIZE_BINDING) {
            float a[4] = {g_point_size, 0, 0, 0};
            bi[n] = ubo_span(copy_dedupe(DEDUPE_PSIZE, a, sizeof a, 256), sizeof a);
        } else {   // (18)
            for (int t = 0; t < si->ntex && t < 64; t++) {  // scale x, y, content part x, y
                rs[1 + t][0] = tex_sc[sg][t][0]; rs[1 + t][1] = tex_sc[sg][t][1]; rs[1 + t][2] = tex_fr[sg][t][0]; rs[1 + t][3] = tex_fr[sg][t][1];
            }
            int nrow = si->ntex < 64 ? si->ntex : 64;
            for (int k = 0; k < si->nimg; k++)  // (scaled image stores: their rows from the top, translate.c emit_sust)
                if (si->img[k].scaled) { memcpy(rs[IMG_RSCALE_ROW(k)], img_row[k], 16); nrow = 64; }
            if (lean) bi[n] = ubo_span(rscale_dedupe(sg, (const float (*)[4])rs, nrow), sizeof rs);
            else bi[n] = ubo_span(copy_dedupe(sg ? DEDUPE_RSCALE_F : DEDUPE_RSCALE_V, rs, sizeof rs, 256), sizeof rs);
        }
        w[n].pBufferInfo = &bi[n];
        n++;
    }
    // dynamic buffers: the offset moves to the bind (the descriptor keeps buffer and range)
    for (int i = 0; i < n; i++)
        if (w[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) {
            int j = nd++;  // (insertion by binding: the order vkCmdBindDescriptorSets takes the offsets in)
            while (j > 0 && dbind[j - 1] > w[i].dstBinding) { dbind[j] = dbind[j - 1]; doff[j] = doff[j - 1]; j--; }
            dbind[j] = w[i].dstBinding;
            doff[j] = (uint32_t)bi[i].offset;
            bi[i].offset = 0;
        }
    if (nd) {
        if (!dyn || !ndyn) FATAL("stage_set: dynamic buffers without an offset array\n");
        memcpy(dyn + *ndyn, doff, (size_t)nd * sizeof doff[0]);
        *ndyn += (uint32_t)nd;
    }
    extern uint32_t vk_view_gen;
    SetCache *c = NULL;
    SetEnt e[MAX_BIND];
    if (p->reuse && set < 2) {  // the same contents as this program's last set of this index: bind that one again
        if (!p->scache[set]) p->scache[set] = calloc(1, sizeof *p->scache[set]);
        c = p->scache[set];
        memset(e, 0, (size_t)n * sizeof e[0]);  // (padding: compared with memcmp)
        for (int i = 0; i < n; i++) {
            e[i].binding = w[i].dstBinding;
            e[i].type = (uint32_t)w[i].descriptorType;
            if (w[i].pImageInfo) {
                e[i].a = (uint64_t)(uintptr_t)ii[i].sampler; e[i].b = (uint64_t)(uintptr_t)ii[i].imageView; e[i].c = (uint64_t)ii[i].imageLayout;
            } else {
                e[i].a = (uint64_t)(uintptr_t)bi[i].buffer; e[i].b = bi[i].offset; e[i].c = bi[i].range;
            }
        }
        if (c->set && c->seq == vk_pending_seq() && c->view_gen == vk_view_gen && c->ds_gen == ds_gen && c->n == n &&
            !memcmp(c->e, e, (size_t)n * sizeof e[0])) {
            prof_sets_reused++;
            return c->set;
        }
    }
    VkDescriptorSet ds = vk_alloc_set(layout);
    for (int i = 0; i < n; i++) w[i].dstSet = ds;
    if (n) rec_UpdateDescriptorSets((uint32_t)n, w);
    prof_sets_new++;
    if (c) {
        c->set = ds; c->seq = vk_pending_seq(); c->view_gen = vk_view_gen; c->ds_gen = ds_gen; c->n = n;
        memcpy(c->e, e, (size_t)n * sizeof e[0]);
    }
    return ds;
}

