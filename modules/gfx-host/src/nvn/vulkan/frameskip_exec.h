// Render skip (the [video] item render_skip = off | safe | fast, NXGLUE_RENDER_SKIP; a port default may set it, the
// library default is off): the game keeps its tick rate while only one tick in n is drawn and presented, n =
// floor(60 / the present cap: fps_target's fixed rate where the library does not pace) (30 -> 2, 20 -> 3, 15 -> 4; no cap or a cap above 30: nothing skipped). For games
// that step once per presented frame (one game): a frame rate cap slows such a game down; this keeps it at full
// speed. safe = strict (every input of a history target runs each tick, NXGLUE_DEBUG_TEST=frameskip_lag_px 0); fast = small
// history targets (<= 4096 px: exposure, statistics) may read the last drawn tick's scene. Refused (one log line)
// while frame interpolation is on. Read at each present (live). Debug overrides, not in the menu:
// NXGLUE_DEBUG_TEST=frameskip=<n> (2..4, 0 off: n fixed, cap and item ignored) and NXGLUE_DEBUG_TEST=frameskip_lag_px=<px>.
// Included by exec.c only (it reads exec.c's state); runs on the exec thread (the render thread when it is on).
//
// Each tick (one game present) the draws, copies, clears and dispatches are followed as a graph of render targets: a
// draw's written targets (colour with a channel mask, depth / stencil when written or tested) depend on what it
// samples. At the present, from the presented image backwards:
//   visual   reached from the present only: its draws are skippable on a skipped tick
//   must-run anything else: sampled before it is written in the tick or first drawn with a partial viewport (history,
//            caches), read by a must-run op (a dispatch, a texture copy, a copy to a buffer, a draw that stores to
//            memory or images, a draw with no target), not consumed toward the present (unclear), or feeding one of those.
// A target counts as skippable after FS_STREAK ticks in a row classed visual. On a skipped tick a draw is dropped when
// it has no side effects and every target it writes is skippable; everything else runs: dispatches, copies, clears,
// uploads, the game's fences and counters (its waits return as before: the work is still submitted, lighter). The
// window image is not acquired, drawn or presented. Guard: a running op on a skipped tick that reads a target whose
// draws were dropped in that tick marks the target never skippable again (logged: "[frameskip] guard").
// NXGLUE_DEBUG_LOG=log_frameskip=1: the classification of each target every stats interval.
#define FS_NODES 256
#define FS_KEEP 2048
#define FS_STREAK 4
#include "../menu.h"
typedef struct {
    TexBackend *b;
    uint8_t wrote, carried, root, partial, skipped, reachp, r, lag, dead;
    uint16_t ndraw, nskip;
    uint64_t src[FS_NODES / 64];
} FsNode;
typedef struct { TexBackend *b; uint32_t w, h, fmt; uint32_t streak; uint8_t bad, why, unread, read_later, seen; uint64_t bad_until; } FsKeep;
static int fs_n = 0;             // in effect this tick (0: off); set at the tick boundary (fs_update)
static long fs_lag_px = 4096;
static int fs_dbg = 0;          // NXGLUE_DEBUG_LOG=log_frameskip
static uint64_t fs_tr0 = 0, fs_tr1 = 0;  // NXGLUE_DEBUG_TRACE=frameskip_trace=<from>,<to>: ticks traced at level 3
bool fs_peek(TexBackend *b, float v[8]);  // exec.c: texel 0 and the mean of a small RGBA32F target (debug; waits for the GPU)       // NXGLUE_DEBUG_TEST=frameskip_lag_px (opt-in, default 0 = strict): history targets this small may read the last drawn tick's inputs
// a texture's image (objects the game made again get theirs here, as begin_pass / the draw's binding would)
TexBackend *vk_tex(NvnTexture *t, bool for_render);
static TexBackend *fs_tb(NvnTexture *t, bool render) { return !t ? NULL : t->backend ? t->backend : vk_tex(t, render); }
static bool fs_small(const TexBackend *b) { return (long)b->width * (long)b->height <= fs_lag_px; }
static bool fs_skip, fs_last_skipped;
static uint64_t fs_tick;
static bool fs_tr(void) { return fs_dbg >= 3 && fs_tick >= fs_tr0 && fs_tick < fs_tr1; }
static FsNode fs_node[FS_NODES];
static bool fs_overflow;

static int fs_on(void) { return fs_n; }
#define FS_LAG_FAST 4096
static FsKeep fs_keep[FS_KEEP];
static struct { uint64_t ticks, shown, draws, dskip, cskip, nodes, visual, guards, copies, disp; uint64_t t0; } fs_st;
static int16_t fs_hash[1024];
static int fs_nn;
// the n and history size wanted now: the debug overrides, else render_skip and the frame rate cap; 0 with frame
// interpolation on. Once per present (an atomic load each, one plugin call); logs only when the result changes.
static void fs_update(void) {
    static int force = -2;   // force: NXGLUE_DEBUG_TEST=frameskip (-1 unset)
    static long lag_force = -1;
    static int last_mode = -1, last_cap = -1;
    if (force == -2) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:frameskip");
        const char *dl = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_frameskip");
        fs_dbg = dl ? atoi(dl) : 0;
        int v = e ? atoi(e) : 0;
        // (1 with NXGLUE_DEBUG_LOG=log_frameskip=3: the graph is followed and traced, no tick is skipped: the reference run)
        force = !e ? -1 : v >= 2 ? (v > 4 ? 4 : v) : v == 1 && fs_dbg >= 3 ? 1 : 0;
        const char *tr = gfxhost__getenv("NXGLUE_DEBUG_TRACE:frameskip_trace");
        if (tr) { fs_tr0 = strtoull(tr, (char **)&tr, 10); fs_tr1 = *tr == ',' ? strtoull(tr + 1, NULL, 10) : fs_tr0 + 8; }
        const char *l = gfxhost__getenv("NXGLUE_DEBUG_TEST:frameskip_lag_px");
        if (l) lag_force = atol(l);
        if (force >= 0) LOG("[frameskip] NXGLUE_DEBUG_TEST=frameskip=%d (debug override: render_skip and the frame rate cap are not read)\n", force);
    }
    int mode = gfxhost__sv_render_skip(), cap = gfxhost__sv_fps_cap(), n;
    if (force >= 0) n = force;
    else if (!mode || cap <= 0) n = 0;
    else n = gfxhost__render_skip_ratio(cap);
    long lag = lag_force >= 0 ? lag_force : mode == 1 ? 0 : FS_LAG_FAST;
    if (force < 0 && (mode != last_mode || cap != last_cap)) {
        if (mode && !n) LOG("[frameskip] render_skip %s: the frame rate cap is %s: nothing skipped (a cap of 30 fps or less is needed)\n",
                            mode == 1 ? "safe" : "fast", cap > 0 ? "45 fps or more" : "off");
        last_mode = mode, last_cap = cap;
    }
    if (n != fs_n || (n && lag != fs_lag_px)) {
        if (n && !fs_n) {   // (on: a fresh graph and fresh streaks; the first FS_STREAK ticks are all drawn)
            memset(fs_hash, 0xff, sizeof fs_hash), fs_nn = 0;
            memset(fs_keep, 0, sizeof fs_keep), memset(&fs_st, 0, sizeof fs_st);
        }
        if (n) LOG("[frameskip] on: 1 tick in %d drawn and presented, the game keeps its tick rate (%s, small history: %ld px)\n",
                   n, force >= 0 ? "debug override" : mode == 1 ? "render_skip safe" : "render_skip fast", lag);
        else if (fs_n) LOG("[frameskip] off\n");
        fs_n = n, fs_lag_px = lag;
    }
}
static unsigned fs_h(const void *p, unsigned bits) { return (unsigned)(((uintptr_t)p >> 4) * 0x9E3779B97F4A7C15ull >> (64 - bits)); }
static FsNode *fs_of(TexBackend *b) {
    if (!b) return NULL;
    unsigned h = fs_h(b, 10);
    for (unsigned i = 0; i < 1024; i++, h = (h + 1) & 1023) {
        int16_t k = fs_hash[h];
        if (k < 0) {
            if (fs_nn >= FS_NODES) { fs_overflow = true; return NULL; }
            fs_hash[h] = (int16_t)fs_nn;
            FsNode *n = &fs_node[fs_nn++];
            memset(n, 0, sizeof *n);
            n->b = b;
            return n;
        }
        if (fs_node[k].b == b) return &fs_node[k];
    }
    fs_overflow = true;
    return NULL;
}
static FsKeep *fs_keep_of(TexBackend *b) {
    unsigned h = fs_h(b, 11);
    FsKeep *free_ = NULL;
    for (unsigned i = 0; i < 64; i++, h = (h + 1) & (FS_KEEP - 1)) {
        FsKeep *k = &fs_keep[h];
        if (k->b == b) {
            if (k->w != b->width || k->h != b->height || k->fmt != (uint32_t)b->format)  // (another image at that address)
                k->w = b->width, k->h = b->height, k->fmt = (uint32_t)b->format, k->streak = 0, k->bad = 0, k->bad_until = 0;
            return k;
        }
        if (!k->b && !free_) free_ = k;
    }
    if (!free_) free_ = &fs_keep[fs_h(b, 11)];  // (full: evict; the newcomer starts with no streak)
    memset(free_, 0, sizeof *free_);
    free_->b = b, free_->w = b->width, free_->h = b->height, free_->fmt = (uint32_t)b->format;
    return free_;
}
static bool fs_skippable(TexBackend *b) {
    FsKeep *k = fs_keep_of(b);
    if (k->bad && fs_tick >= k->bad_until) k->bad = 0, k->streak = 0;  // (a guard's hold is over: learnt again)
    return k->streak >= FS_STREAK && !k->bad;
}
static void fs_guard(FsNode *n, const char *by) {
    FsKeep *k = fs_keep_of(n->b);
    if (k->bad) return;
    k->bad = 1, k->bad_until = fs_tick + 1800, k->streak = 0;
    fs_st.guards++;
    static int nlog;
    if (nlog++ < 40)
        LOG("[frameskip] guard: tick %llu: %s reads target %ux%u fmt %d whose draws were dropped in this tick: not skipped for 1800 ticks\n",
            (unsigned long long)fs_tick, by, n->b->width, n->b->height, n->b->format);
}
// a read of b: by a must-run op (root), or by a draw writing other targets (the caller adds the edges)
static FsNode *fs_read(TexBackend *b, bool root, bool runs, const char *by) {
    FsNode *n = fs_of(b);
    if (!n) return NULL;
    if (!n->wrote && !n->carried) {
        n->carried = 1;
        FsKeep *k = fs_keep_of(b);
        if (k->unread) k->read_later = 1, k->unread = 0;
    }
    if (root) n->root = 1;
    if (runs && fs_skip && n->skipped) fs_guard(n, by);
    return n;
}
static void fs_first_write(FsNode *n) { if (!n->wrote && !n->carried) fs_keep_of(n->b)->unread = 0; }  // (written again first)
static void fs_write(TexBackend *b) { FsNode *n = fs_of(b); if (n) fs_first_write(n), n->wrote = 1; }
static void fs_write_tex(NvnTexture *t) { if (fs_on() && t) fs_write(fs_tb(t, true)); }
// a clear or discard of t: true to drop it. On a skipped tick a target whose draws are dropped keeps the last drawn
// tick's contents rather than the clear: a running reader (exposure, other history) then reads a duplicate of the last
// drawn frame, not an empty target. Counted as a write either way (the graph is the same on drawn and skipped ticks).
static bool fs_clear(NvnTexture *t, const char *what) {
    if (!fs_on() || !t) return false;
    TexBackend *b = fs_tb(t, true);
    if (!b) return false;
    fs_write(b);
    bool drop = fs_skip && fs_skippable(b) && fs_dbg != 4;  // (=4: traced as 3, clears kept: the old behaviour, to compare)
    if (fs_tr()) LOG("[fstrace] tick %llu %s %ux%u fmt %d (%p)%s\n", (unsigned long long)fs_tick, what, b->width, b->height, b->format, (void *)b, drop ? " dropped" : "");
    if (drop) fs_st.cskip++;
    return drop;
}
static void fs_read_tex(NvnTexture *t, const char *by) { if (fs_on() && t) fs_read(fs_tb(t, false), true, true, by); }
static void fs_copy(NvnTexture *src, NvnTexture *dst) {
    if (!fs_on()) return;
    fs_st.copies++;
    fs_read_tex(src, "a texture copy");
    fs_write_tex(dst);
}
void fs_dispatch(ShaderInfo *si) {
    if (!fs_on() || !si) return;
    fs_st.disp++;
    for (int i = 0; i < si->ntex; i++) {
        TexBackend *b = fs_tb(shader_texture_object(5, &si->tex[i]), false);
        if (!b) continue;
        fs_read(b, true, true, "a dispatch");
        if (si->tex[i].is_image) fs_write(b);
    }
}
static bool fs_vp_whole(const NvnTexture *t) {
    return st.viewport[0][0] <= 0 && st.viewport[0][1] <= 0 && st.viewport[0][0] + st.viewport[0][2] >= (float)t->width &&
           st.viewport[0][1] + st.viewport[0][3] >= (float)t->height;
}
// a draw: true to drop it (a skipped tick, no side effects, every target it writes skippable)
bool fs_draw(Prog *pr) {
    if (!fs_on()) return false;
    fs_st.draws++;
    ShaderInfo *infos[2] = {pr->vi, pr->fi};
    bool side = false;
    for (int sg = 0; sg < 2; sg++) {
        if (infos[sg]->uses_gmem_store) side = true;
        for (int k = 0; k < infos[sg]->ntex; k++) if (infos[sg]->tex[k].is_image) side = true;
    }
    NvnTexture *wt[9];
    TexBackend *wb[9];
    int nw = 0;
    for (int i = 0; i < st.rt.ncolor && i < 8; i++)
        if (st.rt.color[i] && ((st.channel_mask >> (i * 4)) & 0xF) && (wb[nw] = fs_tb(st.rt.color[i], true))) wt[nw++] = st.rt.color[i];
    NvnTexture *d = st.rt.depth;
    TexBackend *db = d ? fs_tb(d, true) : NULL;
    bool dwrite = db && ((st.ds[0] && st.ds[1]) || st.ds[3]);  // (stencil tested: may write it; counted as written)
    if (dwrite) wt[nw] = d, wb[nw++] = db;
    bool skip = fs_skip && !side && nw > 0, small = nw > 0;
    for (int i = 0; i < nw && skip; i++) skip = fs_skippable(wb[i]);
    for (int i = 0; i < nw; i++) small = small && fs_small(wb[i]);
    // (a running draw's stale input harms only a target that outlives the tick: must-run or not classified yet. One
    // that only feeds the present - classed visual, its streak still short - is drawn again on the next drawn tick)
    bool harm = nw == 0 || side;
    for (int i = 0; i < nw && !harm && fs_skip; i++) { FsKeep *k = fs_keep_of(wb[i]); harm = !k->seen || (k->why && k->why != 7); }
    bool root = side || nw == 0;
    static int dbg = -1;
    if (dbg < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_frameskip"); dbg = e ? atoi(e) : 0; }
    if (dbg >= 2 && root) {  // (which draws make their inputs must-run)
        static uint64_t seen[64];
        static int nseen;
        uint64_t key = st.program->stages[0].code_addr ^ st.program->stages[1].code_addr * 31;
        bool known = false;
        for (int i = 0; i < nseen; i++) known |= seen[i] == key;
        if (!known && nseen < 64) {
            seen[nseen++] = key;
            LOG("[frameskip] must-run draw vs %llx fs %llx: %s%s%s, writes %d, samples %d, rt %d colour mask %08x depth %d ds %d%d%d\n",
                (unsigned long long)st.program->stages[0].code_addr, (unsigned long long)st.program->stages[1].code_addr,
                infos[0]->uses_gmem_store || infos[1]->uses_gmem_store ? "stores memory " : "", side && !(infos[0]->uses_gmem_store || infos[1]->uses_gmem_store) ? "image store " : "",
                nw == 0 ? "no target" : "", nw, infos[0]->ntex + infos[1]->ntex, st.rt.ncolor, st.channel_mask, d != NULL, st.ds[0], st.ds[1], st.ds[3]);
        }
    }
    // reads: sampled textures, and a depth test without writes
    TexBackend *rd[130];
    int nr = 0;
    for (int sg = 0; sg < 2; sg++)
        for (int k = 0; k < infos[sg]->ntex; k++) {
            if (infos[sg]->tex[k].is_image) continue;
            TexBackend *b = fs_tb(shader_texture_object(sg, &infos[sg]->tex[k]), false);
            if (b && nr < 128) rd[nr++] = b;
        }
    if (db && !dwrite && st.ds[0]) rd[nr++] = db;
    FsNode *rn[130];
    // (a draw into small targets only - statistics, exposure - may read what the skipped draws left: no guard)
    char by[64];
    snprintf(by, sizeof by, "a draw into %ux%u that runs", nw ? wb[0]->width : 0, nw ? wb[0]->height : 0);
    for (int i = 0; i < nr; i++) rn[i] = fs_read(rd[i], root, !skip && harm && !(small && fs_lag_px > 0), by);
    for (int i = 0; i < nw; i++) {
        FsNode *n = fs_of(wb[i]);
        if (!n) continue;
        if (!n->wrote && !fs_vp_whole(wt[i])) n->carried = 1, n->partial = 1;  // (first drawn in part: kept content)
        fs_first_write(n);
        n->wrote = 1;
        n->ndraw++;
        if (skip) n->skipped = 1, n->nskip++;
        if (side) n->root = 1;  // (a target a side-effect draw writes: its other draws are kept with it)
        for (int j = 0; j < nr; j++)
            if (rn[j] && rn[j] != n) { int s = (int)(rn[j] - fs_node); n->src[s >> 6] |= 1ull << (s & 63); }
    }
    if (skip) fs_st.dskip++;
    if (fs_tr() && nw && (long)wb[0]->width * wb[0]->height <= 4096) {
        char rs[256];
        int o = 0;
        rs[0] = 0;
        for (int i = 0; i < nr && o < 220; i++) o += snprintf(rs + o, sizeof rs - o, " %ux%u/%d(%p)", rd[i]->width, rd[i]->height, rd[i]->format, (void *)rd[i]);
        LOG("[fstrace] tick %llu draw into %ux%u fmt %d (%p)%s, samples:%s\n", (unsigned long long)fs_tick, wb[0]->width, wb[0]->height,
            wb[0]->format, (void *)wb[0], skip ? " dropped" : "", rs);
    }
    return skip;
}
static const char *const fs_why[] = {"visual", "history (read before written)", "kept content (first drawn in part)",
                                     "read by a must-run op", "not consumed toward the present", "feeds a must-run target",
                                     "guard", "dead (written again before any read)"};
// the present of a tick: classify its targets; true when this tick is skipped (no window image, no present)
bool gfxhost__fs_present(TexBackend *pb, bool repeat) {
    if (!fs_n) {   // (off: the setting read again at each tick; on from the next tick, its graph from its start)
        if (!repeat) fs_update();
        if (fs_n) fs_tick = 0, fs_skip = fs_last_skipped = false, fs_overflow = false;
        return false;
    }
    if (repeat) return fs_last_skipped;  // (a represent: not a tick)
    bool skipped = fs_skip;
    FsNode *p = pb ? fs_of(pb) : NULL;
    if (p) p->reachp = 1;
    for (bool ch = true; ch;) {  // reached from the present
        ch = false;
        for (int i = 0; i < fs_nn; i++) {
            if (!fs_node[i].reachp) continue;
            for (int s = 0; s < fs_nn; s++)
                if ((fs_node[i].src[s >> 6] >> (s & 63) & 1) && !fs_node[s].reachp) fs_node[s].reachp = 1, ch = true;
        }
    }
    for (int i = 0; i < fs_nn; i++) {
        FsNode *n = &fs_node[i];
        n->dead = n->wrote && !n->reachp && !n->carried && !n->root && !fs_keep_of(n->b)->read_later;
        n->r = n->carried || n->root || (n->wrote && !n->reachp && !n->dead);
        n->lag = fs_lag_px > 0 && n->carried && !n->root && fs_small(n->b);
    }
    for (bool ch = true; ch;) {  // feeding a must-run target
        ch = false;
        for (int i = 0; i < fs_nn; i++) {
            if (!fs_node[i].r) continue;
            if (fs_node[i].lag) continue;  // (a small history target: its inputs may be one drawn tick old)
            for (int s = 0; s < fs_nn; s++)
                if ((fs_node[i].src[s >> 6] >> (s & 63) & 1) && !fs_node[s].r) fs_node[s].r = 2, ch = true;
        }
    }
    static int log_cls = -1;
    if (log_cls < 0) log_cls = gfxhost__env_on("NXGLUE_DEBUG_LOG:log_frameskip", 0);
    bool dump = log_cls && fs_st.ticks % 600 >= 598;
    for (int i = 0; i < fs_nn; i++) {
        FsNode *n = &fs_node[i];
        if (!n->wrote) continue;
        FsKeep *k = fs_keep_of(n->b);
        uint8_t why = n->r == 2 ? 5 : n->carried ? (n->partial ? 2 : 1) : n->root ? 3 : n->r ? 4 : 0;
        k->unread = n->wrote && !n->reachp;  // (not consumed in this tick: is its first use in a later tick a read?)
        if (!why && n->dead) why = 7;
        if (fs_overflow) why = 4;
        if (why && why != 7) k->streak = 0; else if (k->streak < 1000000) k->streak++;
        k->why = k->bad ? 6 : why;
        k->seen = 1;
        fs_st.nodes++;
        if ((!why || why == 7) && !k->bad) fs_st.visual++;
        if (dump) {
            char srcs[512];
            int o = 0;
            srcs[0] = 0;
            for (int s = 0; s < fs_nn && o < 480; s++)
                if (n->src[s >> 6] >> (s & 63) & 1)
                    o += snprintf(srcs + o, sizeof srcs - o, " %ux%u/%d#%d", fs_node[s].b->width, fs_node[s].b->height, fs_node[s].b->format,
                                  (int)(fs_keep_of(fs_node[s].b) - fs_keep));
            LOG("[frameskip]     (target #%d %ux%u fmt %d tick %llu samples:%s)\n", (int)(k - fs_keep), n->b->width, n->b->height, n->b->format,
                (unsigned long long)fs_tick, srcs);
        }
        if (dump)
            LOG("[frameskip]   target %ux%u fmt %d%s: %u draws (%u dropped), %s, streak %u\n", n->b->width, n->b->height,
                n->b->format, n == p ? " (presented)" : "", n->ndraw, n->nskip, fs_why[k->why], k->streak);
    }
    if (fs_tr())
        for (int i = 0; i < fs_nn; i++) {
            float v[8];
            FsNode *n = &fs_node[i];
            if ((long)n->b->width * n->b->height > 4096 || !fs_peek(n->b, v)) continue;
            LOG("[fstrace] tick %llu frame %llu%s: %ux%u fmt %d (%p)%s%s texel0 %.6g %.6g %.6g %.6g mean %.6g %.6g %.6g %.6g\n",
                (unsigned long long)fs_tick, (unsigned long long)renderer_present_count(), skipped ? " skipped" : " drawn", n->b->width,
                n->b->height, n->b->format, (void *)n->b, n->wrote ? " written" : "", n->carried ? " read-first" : "", v[0], v[1], v[2], v[3],
                v[4], v[5], v[6], v[7]);
        }
    fs_st.ticks++;
    if (!skipped) fs_st.shown++;
    uint64_t now = gfxhost__now_ns();
    if (!fs_st.t0) fs_st.t0 = now;
    if (fs_st.ticks % 600 == 0) {
        double s = (now - fs_st.t0) / 1e9, t = (double)fs_st.ticks;
        LOG("[frameskip] %llu ticks in %.2f s = %.1f ticks/s, %llu presented = %.1f fps | per tick: draws %.1f, dropped %.1f "
            "(%.0f%%), clears dropped %.1f, copies %.1f, dispatches %.1f, targets %.1f (visual %.1f) | guards %llu%s\n",
            (unsigned long long)fs_st.ticks, s, t / s, (unsigned long long)fs_st.shown, fs_st.shown / s, fs_st.draws / t,
            fs_st.dskip / t, fs_st.draws ? 100.0 * fs_st.dskip / fs_st.draws : 0.0, fs_st.cskip / t, fs_st.copies / t, fs_st.disp / t,
            fs_st.nodes / t, fs_st.visual / t, (unsigned long long)fs_st.guards, fs_overflow ? " (target table overflow)" : "");
        memset(&fs_st, 0, sizeof fs_st);
        fs_st.t0 = now;
    }
    memset(fs_hash, 0xff, sizeof fs_hash);  // (the next tick's graph)
    fs_nn = 0;
    fs_overflow = false;
    fs_tick++;
    fs_update();   // (render_skip, the cap or frame interpolation changed: from this tick)
    fs_skip = fs_n && fs_tick % (uint64_t)fs_n != 0;
    fs_last_skipped = skipped;
    return skipped;
}
