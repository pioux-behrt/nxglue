// gfx-host Vulkan executor: draws (draw_, the port passes on the scene, bakes, the debug draw).
// Split out of exec.c (research/optimization-study-20261125.md row S2); shared state in exec_int.h.
#include "exec_int.h"
#include "../aspect_layout.h"   // (aspect_draw_composite)

// ================================================================== draws
static void debug_draw(Prog *pr, CmdRec *r, bool indexed);
uint64_t ind_index_reach(uint64_t iaddr, uint32_t isz, uint32_t hint);

// Quads / fans / polygons as a 32-bit triangle index list.
static uint32_t *expand_indices(uint32_t mode, uint32_t count, const void *indices, int itype, uint32_t first, uint32_t *out_count) {
    uint32_t tris = mode == 7 ? count / 4 * 2 : count >= 3 ? count - 2 : 0;
    uint32_t *out = malloc(tris * 3 * 4 + 4);
    uint32_t n = 0;
#define IDX(i) (indices ? (itype == 0 ? ((const uint8_t *)indices)[i] : itype == 1 ? ((const uint16_t *)indices)[i] : ((const uint32_t *)indices)[i]) : first + (i))
    if (mode == 7) {
        for (uint32_t q = 0; q + 3 < count; q += 4) {
            out[n++] = IDX(q); out[n++] = IDX(q + 1); out[n++] = IDX(q + 2);
            out[n++] = IDX(q); out[n++] = IDX(q + 2); out[n++] = IDX(q + 3);
        }
    } else {
        for (uint32_t i = 1; i + 1 < count; i++) { out[n++] = IDX(0); out[n++] = IDX(i); out[n++] = IDX(i + 1); }
    }
#undef IDX
    *out_count = n;
    return out;
}

bool exec_topology(uint32_t mode, VkPrimitiveTopology *t, uint8_t *cls) {
    switch (mode) {
    case 0: *t = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; *cls = 0; return true;
    case 1: *t = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; *cls = 1; return true;
    case 3: *t = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; *cls = 1; return true;
    case 4: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; *cls = 2; return true;
    case 5: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; *cls = 2; return true;
    default: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; *cls = 2; return false;
    }
}

// Stage i's code hash (shader_stage_hash) for the draw's program pr. draw_ got pr from get_program, which checked pr's
// fingerprint (shader_prep.h: length + sampled words) against the code under the stage's address for this draw: the
// same check that decides which compiled program is drawn. The fingerprint's hash (taken once, when the program met
// the code) is then the hash of the code the draw runs, so it is reused instead of hashing the whole code again
// (FNV-1a byte by byte over code + constants: up to tens of KB, on every fragment shader change). Hashes again when
// the fingerprint is off or pr is not the program of the stage's address.
// The one validity test of the draw-time hashes kept in a program (this one and fs_window_hash below): pr's stage i
// fingerprint is taken and pr is the program of the code at addr.
static inline bool prog_fp_on(const Prog *pr, int i, uint64_t addr) {
    return pr && addr && pr->fp[i].state == 1 && pr->code[i] == addr;
}
uint64_t prof_stage_memo;  // (NXGLUE_DEBUG_LOG=prof) stage hashes answered from the program's fingerprint
static uint64_t prog_stage_hash(const Prog *pr, int i) {
    const NvnShaderStage *s = &st.program->stages[i];
    if (prog_fp_on(pr, i, s->code_addr) && pr->fp[i].hash) {
        prof_stage_memo++;
        return pr->fp[i].hash;
    }
    return shader_stage_hash(s);
}

// The draw's state as a variant record (shader_prep.h; as renderer.m: both backends record the same lines)
static void rec_from_state(ShaderRec *r, const Prog *pr, bool flip_x, uint32_t mode) {
    memset(r, 0, sizeof *r);
    r->kind = 'G';
    r->vs = prog_stage_hash(pr, 0);
    r->fs = prog_stage_hash(pr, 1);
    r->flags = (nvn_window_origin() == 0 ? SR_FLIP_Y : 0) | (nvn_depth_mode() == 0 ? SR_DEPTH_MINUS_ONE : 0) | (flip_x ? SR_FLIP_X : 0);
    r->nattrib = (uint8_t)(st.nattrib < 16 ? st.nattrib : 16);
    memcpy(r->attrib, st.attrib, sizeof r->attrib[0] * r->nattrib);
    r->nstream = (uint8_t)(st.nstream < 16 ? st.nstream : 16);
    memcpy(r->stream, st.stream, sizeof r->stream[0] * r->nstream);
    r->ncolor = (uint8_t)(st.rt.ncolor < 8 ? st.rt.ncolor : 8);
    r->samples = 1;
    for (int i = 0; i < r->ncolor; i++) {
        NvnTexture *t = st.rt.color[i];
        if (!t) continue;
        r->color[i] = t->format;
        if (st.rt.has_cview[i] && (st.rt.cview[i].setmask & 4)) r->cview[i] = st.rt.cview[i].format;
        if (t->samples > 1) r->samples = t->samples;
        r->channel_mask |= st.channel_mask & (0xFu << (i * 4));
        if (((st.color_state[0] >> i) & 1) && !rt_kind(t->format)) {
            r->blend_on |= (uint8_t)(1u << i);
            memcpy(r->blend[i], st.blend[i], 8);
        }
    }
    if (st.rt.depth) {
        r->depth = st.rt.depth->format;
        if (!r->ncolor && st.rt.depth->samples > 1) r->samples = st.rt.depth->samples;
    }
    r->a2c = st.ms[0xC] != 0;
    r->topo = shader_topo_class(mode);
    r->poly_fill = (uint8_t)((st.poly[2] != 1) | (st.depth_clamp ? 2 : 0));
}

// NXGLUE_DEBUG_TEST=prep_check=1 (diagnostics): a pipeline the game builds although its shaders were prepared - logs the
// fields its key differs in from the closest prepared pipeline of the same shaders (and the draw's variant record)
static bool prep_check_on(void) {
    static int v = -1;
    if (v < 0) v = gfxhost__getenv("NXGLUE_DEBUG_TEST:prep_check") && atoi(gfxhost__getenv("NXGLUE_DEBUG_TEST:prep_check"));
    return v;
}

// Fields of two pipeline keys that differ: their number, and (out) "field: prepared / draw" for each
static int pk_diff(const PipeKey *a, const PipeKey *b, char *out, size_t n) {
    int d = 0;
    size_t o = 0;
    if (out && n) out[0] = 0;
#define PKD(cond, ...) do { if (cond) { d++; if (out && o < n) o += (size_t)snprintf(out + o, n - o, __VA_ARGS__); } } while (0)
    PKD(a->prog != b->prog, " program %p/%p (ready %d/%d);", (void *)a->prog, (void *)b->prog, a->prog ? (int)a->prog->state : -1,
        b->prog ? (int)b->prog->state : -1);
    PKD(a->ncolor != b->ncolor, " ncolor %u/%u;", a->ncolor, b->ncolor);
    for (int i = 0; i < 8; i++) PKD(a->color[i] != b->color[i], " color%d %d/%d;", i, a->color[i], b->color[i]);
    PKD(a->depth != b->depth, " depth %d/%d;", a->depth, b->depth);
    PKD(a->stencil != b->stencil, " stencil %d/%d;", a->stencil, b->stencil);
    PKD(a->samples != b->samples, " samples %u/%u;", a->samples, b->samples);
    PKD(a->attr_mask != b->attr_mask, " attr_mask %#x/%#x;", a->attr_mask, b->attr_mask);
    for (int i = 0; i < 32; i++) {
        PKD(a->attr_fmt[i] != b->attr_fmt[i], " attr%d fmt %u/%u;", i, a->attr_fmt[i], b->attr_fmt[i]);
        PKD(a->attr_off[i] != b->attr_off[i], " attr%d off %u/%u;", i, a->attr_off[i], b->attr_off[i]);
        PKD(a->attr_bind[i] != b->attr_bind[i], " attr%d bind %u/%u;", i, a->attr_bind[i], b->attr_bind[i]);
    }
    PKD(a->used_streams != b->used_streams, " streams %#x/%#x;", a->used_streams, b->used_streams);
    for (int s = 0; s < 17; s++) {
        PKD(a->stride[s] != b->stride[s], " stride%d %u/%u;", s, a->stride[s], b->stride[s]);
        PKD(a->divisor[s] != b->divisor[s], " divisor%d %u/%u;", s, a->divisor[s], b->divisor[s]);
    }
    for (int i = 0; i < 8; i++) {
        PKD(memcmp(a->blend[i], b->blend[i], 8), " blend%d differs;", i);
        PKD(a->write_mask[i] != b->write_mask[i], " write_mask%d %#x/%#x;", i, a->write_mask[i], b->write_mask[i]);
    }
    PKD(a->blend_on != b->blend_on, " blend_on %#x/%#x;", a->blend_on, b->blend_on);
    PKD(a->a2c != b->a2c, " a2c %u/%u;", a->a2c, b->a2c);
    PKD(a->topo_class != b->topo_class, " topo %u/%u;", a->topo_class, b->topo_class);
    PKD(a->poly_fill != b->poly_fill, " fill %u/%u;", a->poly_fill, b->poly_fill);
    if (!d && memcmp(a, b, sizeof *a)) {  // (no field differs: other bytes - padding)
        const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
        for (size_t i = 0; i < sizeof *a; i++) PKD(x[i] != y[i], " byte %zu %02x/%02x;", i, x[i], y[i]);
    }
#undef PKD
    return d;
}

static void prep_check(const PipeKey *k, uint64_t vh, uint64_t fh, const ShaderRec *rec) {
    char line[2048], diff[2048] = "";
    shader_rec_format(rec, line, sizeof line);
    int nprep = 0, best_d = 1 << 30, progs = 0;
    pthread_mutex_lock(&prep_lock);
    for (size_t i = 0; i < prep_progs_cap; i++) {
        Prog *q = prep_progs[i].obj;
        if (prep_progs[i].key && q && q->prep_vh == vh && q->prep_fh == fh) progs++;
    }
    const Pipe *best = NULL;
    for (size_t i = 0; i < prep_pipes_cap; i++) {
        const Pipe *p = prep_pipes[i].obj;
        if (!prep_pipes[i].key || !p || p->k.prog->prep_vh != vh || p->k.prog->prep_fh != fh) continue;
        nprep++;
        int d = pk_diff(&p->k, k, NULL, 0);
        if (d < best_d) best_d = d, best = p;
    }
    if (best) pk_diff(&best->k, k, diff, sizeof diff);
    pthread_mutex_unlock(&prep_lock);
    LOG("[prepcheck] %016llx %016llx: program %s (%d prepared with these shaders), %d prepared pipelines, closest "
        "differs (prepared/draw) in:%s\n[prepcheck]   draw: %s\n", (unsigned long long)vh, (unsigned long long)fh,
        k->prog->prep_vh ? "prepared" : "not prepared", progs, nprep, best ? diff : " (none)", line);
}

// A draw the game makes once must not be skipped while its shaders build: it never comes again, and what it was to
// fill stays empty for the whole scene. One game bakes its colour correction map (a 3D texture) at a stage start,
// then every frame's tone mapping samples it (a black picture when skipped). One game bakes its lighting
// at each scene start - cube map faces (128x128), small tables (64x64 to 512x512) and depth-only passes, in the very
// frames in which that scene's programs are first seen and still build. Skipped, the scene stays dim; with the GPU
// running closer behind the game (submission chunks, the GPU overlap) the bake frames pass sooner and more of them
// are lost: the ground, the sky and all shading black on Turnip in about half the runs (2026-11-13).
// Such draws wait for their program / pipeline instead (the wait falls in
// the scene's loading frames). A draw is taken for a bake by its targets: a 3D texture or a cube map, no colour
// target at all, or colour targets of at most 512x512 each. Larger targets bake too when a colour target was not
// one in the frame before this one (new, or idle since): One game's load-in title card draws its text once into a
// layout capture texture and then only shows that texture. Skipped while the text shader built, the card showed its
// underline and no name for the whole card (Turnip, 7 runs in 8 on one save, 2026-11-15).
// Targets drawn every frame (the scene, its buffers) are still skipped
// while they build. Only targets that are not frame-shaped (renderer_texture_frame_shaped: 16:9 or a DRS size, the
// frame and its fractions) count as new: on a cold Dragon Q6A start the first scene frame after a load made 182 waits on new
// 1600x900 / 800x450 targets (9.3 s of waits, +3 s on the load's worst frame), targets redrawn in every frame after it,
// while the card's own targets are 1280x128 and 640x64 (2026-11-16, proposals/gfx-host/20261115-<port>-once-target-wait.md).
// NXGLUE_DEBUG_FEATURE=bake_wait=0: off; =2: every draw waits (debug); =3: the size rule only (before 11-15, A/B); =4: new targets of
// any shape wait (11-15 a8e9550, A/B).
static bool draw_bakes(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:bake_wait"); on = e ? atoi(e) : 1; }
    if (!on) return false;
    if (on == 2) return true;
    bool small = true, once = false;
    int n = 0;
    extern uint64_t renderer_exec_frame(void);
    extern bool renderer_texture_frame_shaped(const NvnTexture *t);
    uint64_t f = on == 1 || on == 4 ? renderer_exec_frame() : 0;
    for (int i = 0; i < st.rt.ncolor; i++) {
        const NvnTexture *t = st.rt.color[i];
        if (!t) continue;
        n++;
        if (t->target == 2 || t->target == 8 || t->target == 9) return true;  // (3D, cube map, cube map array)
        if (t->width > 512 || t->height > 512) small = false;
        if (on == 1 || on == 4) {  // (the last frame before this one in which it was a colour target: none, or before f - 1)
            if (on == 1 && renderer_texture_frame_shaped(t)) continue;  // (redrawn every frame: skipped while it builds)
            const TexBackend *b = t->backend;
            uint64_t last = !b ? 0 : b->dbg_rt_frame == f ? b->rt_prev_frame : b->dbg_rt_frame;
            if (!b || last + 1 < f) once = true;
        }
    }
    if (once && n && !small) {
        static int nlog;
        if (nlog++ < 16) LOG("[vk] bake draw: colour target %ux%u was not one in the previous frame (frame %llu)\n",
                             st.rt.color[0] ? st.rt.color[0]->width : 0, st.rt.color[0] ? st.rt.color[0]->height : 0,
                             (unsigned long long)f);
    }
    return n == 0 || small || once;
}
// (render thread) wait up to 10 s while *state is 0 (building); true when it got there
static bool bake_wait(_Atomic int *state, const char *what) {
    uint64_t t0 = gfxhost__now_ns();
    while (atomic_load(state) == 0 && gfxhost__now_ns() - t0 < 10000000000ull) { struct timespec ts = {0, 500000}; nanosleep(&ts, NULL); }
    static int nlog;
    if (nlog++ < 8) LOG("[vk] bake draw: waited %.1f ms for its %s (state %d)\n", (gfxhost__now_ns() - t0) / 1e6, what,
                        atomic_load(state));
    return atomic_load(state) != 0;
}

// The largest index of an index buffer, restart indices left out (0 when there is none): it bounds the vertex range a
// copied stream needs. Branch-free (a restart index reads as 0), so the compiler vectorizes it: the old form (compare,
// then a branch per index) ran one index a step (both checked with -Rpass=loop-vectorize, aarch64 and x86_64) and took 13 % of the translator thread on one port on an A76 (lib-pgo
// profiles 12-02). Same result as before.
uint64_t prof_iscan_cp, prof_iscan_cp_run;  // (NXGLUE_DEBUG_LOG=prof) mirrored / copied index buffers whose max scan was deferred / then run
static uint32_t index_max16(const void *p, uint32_t n, uint16_t restart) {
    const uint16_t *s = p;
    uint32_t m = 0;   // (a 32-bit max: with a 16-bit one clang does not see the reduction and leaves the loop scalar)
    for (uint32_t i = 0; i < n; i++) { uint32_t v = s[i]; v = v == restart ? 0 : v; m = v > m ? v : m; }
    return m;
}
static uint32_t index_max32(const void *p, uint32_t n, uint32_t restart) {
    const uint32_t *s = p;
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; i++) { uint32_t v = s[i]; v = v == restart ? 0 : v; m = v > m ? v : m; }
    return m;
}
static void draw_(CmdRec *r, bool indexed);
// The fragment shader's window hash (0x200 code bytes after +0x30, FNV-1a byte by byte: the hash skip lists, pass rules
// and the [fshash] log use) for the draw's program pr, whose fragment code is at fs. draw_ asks on every change of the
// fragment shader address, and games switch between a few shaders all frame: hashing again each time took 3-4 % of
// the translator thread (lib-pgo profiles 12-02, two ports, x86 and A76). Kept in pr once taken, when the window lies
// inside the code pr's fingerprint covers (shader_prep.h: get_program checked it against the code at fs for this draw,
// the check that decides which compiled program is drawn) and pr is the program of that address; otherwise (a short
// shader whose window runs into the next one in memory, no fingerprint) hashed every time, as before. Same values.
uint64_t prof_fswin_hash, prof_fswin_memo;  // (NXGLUE_DEBUG_LOG=prof) fragment window hashes taken / answered from the program
static uint64_t fs_window_hash(Prog *pr, uint64_t fs) {
    const uint8_t *w = (const uint8_t *)(uintptr_t)(fs + 0x30);
    if (!prog_fp_on(pr, 1, fs) || pr->fp[1].len < 0x230) return prof_fswin_hash++, hmix(1469598103934665603ull, w, 0x200);
    if (pr->fswin_code != fs) pr->fswin_hash = hmix(1469598103934665603ull, w, 0x200), pr->fswin_code = fs, prof_fswin_hash++;
    else prof_fswin_memo++;
    return pr->fswin_hash;
}
// Vertices past the end of a vertex buffer read as zeros on the console, so a draw that asks for more vertices than
// its buffers hold draws the extra primitives with no area. Here the streams are bound inside guest memory with no end
// and the GPU reads on into whatever follows. OdysseyRecomp's notes (triangle-vertex-overrun) describe the game's
// Cascade mist composite drawing 9 vertices from a 3-vertex buffer (one full-screen triangle), the 6 after it read
// from the next mesh: a wedge drawn twice (not yet reproduced here). A
// non-indexed draw is cut to the vertices its per-vertex streams of known size hold, in whole primitives. The same fix
// in OdysseyRecomp (rwwo8/OdysseyRecomp, MIT, runtime/nvn/vulkan/exec.c draw_), re-implemented here from its
// description. NXGLUE_DEBUG_FEATURE=-draw_clamp (set): every vertex is drawn (the old behaviour).
static uint32_t draw_vertex_clamp(const VtxLayout *vl, uint32_t mode, uint32_t first, uint32_t count) {
    static int off = -1;
    if (off < 0) off = !gfxhost__env_on("NXGLUE_DEBUG_FEATURE:draw_clamp", 1);
    if (off || !count) return count;
    uint64_t maxv = UINT64_MAX;
    int at = -1;
    for (int s = 0; s < 16; s++) {  // (stream 16 = ZERO_BINDING)
        if (!(vl->used_streams >> s & 1) || vl->divisor[s] || !vl->stride[s]) continue;
        Range v = st.vbuf[s];
        if (!v.addr || !v.size) continue;
        uint64_t ext = 0;  // the stream's last attribute start + 1: a vertex counts if its attributes start in the buffer
        for (int a = 0; a < 32; a++)
            if ((vl->attr_mask >> a & 1) && vl->attr_bind[a] == (uint32_t)s && vl->attr_off[a] + 1 > ext) ext = vl->attr_off[a] + 1;
        if (!ext) continue;
        uint64_t n = v.size >= ext ? (v.size - ext) / vl->stride[s] + 1 : 0;
        if (n < maxv) maxv = n, at = s;
    }
    if (maxv >= (uint64_t)first + count) return count;
    uint32_t c = maxv > first ? (uint32_t)(maxv - first) : 0;
    if (mode == 4) c -= c % 3;
    else if (mode == 1) c -= c % 2;
    else if (mode == 5 && c < 3) c = 0;
    else if (mode == 3 && c < 2) c = 0;
    static uint64_t ncut;  // (the first 16 cuts are logged, then every 1024th, with the running count)
    if (ncut++ < 16 || !(ncut & 1023))
        LOG("[vk] draw clamp #%llu frame %llu %s vs %llx fs %llx: a draw of %u vertices from %u (mode %u) runs past its "
            "vertex buffer (stream %d, %llu bytes, stride %u): drawn %u (NXGLUE_DEBUG_FEATURE=-draw_clamp: all)\n",
            (unsigned long long)ncut, (unsigned long long)renderer_present_count(), "",
            st.program ? (unsigned long long)st.program->stages[0].code_addr : 0ULL,
            st.program ? (unsigned long long)st.program->stages[1].code_addr : 0ULL, count, first, mode, at,
            (unsigned long long)st.vbuf[at].size, vl->stride[at], c);
    return c;
}

void exec_draw(CmdRec *r, bool indexed) {
    PROF_T0();
    draw_(r, indexed);
    PROF_ADD(prof_draw);
}
// NVN's alpha test (ColorState alpha func + nvnCommandBufferSetAlphaRef), which Vulkan has no fixed function for: the
// fragment shader gets a variant that discards what fails it (ShaderKey.alpha_func, translate.c glsl_alpha_test), the
// reference in a small uniform block (stage_set, AREF_BINDING). ui2d's alpha-compare animations need it: Captain
// One game's title intro (2026-11-11): its two dot-wipe panes (GREATER against a reference falling from 1 to 0 at each
// beat) were drawn whole while the test was ignored, so the checker "shock wave" never showed and, before the first
// beat, they covered the title picture (the character and the logo) behind them. NXGLUE_DEBUG_TEST=alpha_test=0: off (the test ignored,
// as before). Returns the key's func: 0 for none (ALWAYS, or the state's zero default).
static uint8_t alpha_test_func(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:alpha_test"); on = e ? atoi(e) != 0 : 1; }
    uint8_t f = st.color_state[2];
    if (!on || f < 1 || f > 7) return 0;
    static int logged;  // (the first few programs that test: what and against which reference)
    static uint64_t last_fs;
    if (logged < 8 && st.program && st.program->stages[1].code_addr != last_fs) {
        logged++;
        last_fs = st.program->stages[1].code_addr;
        LOG("[vk] alpha test: func %u ref %g, vs/fs %llx %llx\n", f, st.alpha_ref,
            (unsigned long long)st.program->stages[0].code_addr, (unsigned long long)st.program->stages[1].code_addr);
    }
    return f;
}

// NVN's point size (nvnCommandBufferSetPointSize) for point list draws, which Vulkan takes from the vertex shader
// only: a point draw's vertex shader gets a variant (ShaderKey.point_size, translate.c) that writes the size from a
// small uniform block (stage_set, PSIZE_BINDING) unless it writes its own. Without it the size was undefined
// (validation: VUID-vkCmdDraw*-primitiveTopology-10748, VUID-VkGraphicsPipelineCreateInfo-topology-08773; the
// drivers drew 1.0). One variant per program for points, not one per size (a push constant can't carry it: a stage
// has one push range, and the promoted words may fill it). The size is clamped to the device's pointSizeRange, and
// is 1 without largePoints. Never set: NVN's default, 1.
static float point_size_now(void) {
    static float lo = 1, hi = 1;
    static int init;
    if (!init) {
        VkPhysicalDeviceFeatures f;
        vkGetPhysicalDeviceFeatures(g_vk.phys, &f);  // (vk_setup.c enables largePoints where the device has it)
        if (f.largePoints) lo = g_vk.props.limits.pointSizeRange[0], hi = g_vk.props.limits.pointSizeRange[1];
        init = 1;
        LOG("[vk] point size: range %g..%g (largePoints %d)\n", lo, hi, (int)f.largePoints);
    }
    float v = st.point_size > 0 ? st.point_size : 1;
    return v < lo ? lo : v > hi ? hi : v;
}

// Pass skip by shader (a port's quality preset, e.g. potato; profile only, no menu row): NXGLUE_DEBUG_TEST=pass_skip_file =
// <path> of a local text file the port keeps out of its repository (the hashes are per game), one line per
// fragment shader: <hash> drop | copy (16 hex digits: the hash NXGLUE_DEBUG_LOG=skip_fshash and the [fshash] log of
// NXGLUE_DEBUG_LOG=log_fshash use, 0x200 code bytes; # starts a comment; at most 64 lines). drop: the draw is not made (an
// effect added onto the scene: bloom or god-ray composites, fog layers). copy: instead of the draw, its input colour
// texture (the first fragment texture of the target's size, else the first; depth textures are skipped) is copied
// into its colour target 0 over the draw's viewport (a linear blit when the sizes or formats differ), so a post pass
// that reads the image and writes a filtered one (blur, depth of field, colour grading) passes its input on
// unchanged. A copy draw without such a texture or without a colour target is dropped. Unset: nothing is read and
// no draw changes (the per-draw cost is one test of the cached action, made when the fragment shader changes).
// [pass-skip begin] (tests/core/test_quality_knobs.py)
enum { PS_DROP = 1, PS_COPY = 2, PS_UP = 3, PS_AO = 4, PS_UPIN = 5, PS_UPIN_NOAA = 6, PS_UP_NOAA = 7, PS_ZERO = 8, PS_ONE = 9, PS_MAX = 64 };   // (ZERO / ONE: pass rules only)
static struct { uint64_t hash; int act; } ps_tab[PS_MAX];
static int ps_n = -1;
uint64_t ps_drops, ps_copies, ps_copy_dropped, ps_ups, ps_upins;
static void ps_load(void) {
    ps_n = 0;
    const char *f = gfxhost__getenv("NXGLUE_DEBUG_TEST:pass_skip_file");
    if (!f || !*f) return;
    FILE *fp = fopen(f, "r");
    if (!fp) { LOG("[vk] NXGLUE_DEBUG_TEST=pass_skip_file=%s: cannot read it - no pass skipped\n", f); return; }
    char line[256];
    int bad = 0;
    while (fgets(line, sizeof line, fp)) {
        char *p = line, *q;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || *p == '\r' || !*p) continue;
        uint64_t h = strtoull(p, &q, 16);
        while (*q == ' ' || *q == '\t') q++;
        int act = !strncmp(q, "copy", 4) ? PS_COPY : !strncmp(q, "drop", 4) ? PS_DROP : !strncmp(q, "upin:noaa", 9) ? PS_UPIN_NOAA
                : !strncmp(q, "upin", 4) ? PS_UPIN
                : !strncmp(q, "up:noaa", 7) ? PS_UP_NOAA : !strncmp(q, "up", 2) ? PS_UP : 0;
        if (q == p || !h || !act || ps_n >= PS_MAX) { bad++; continue; }
        ps_tab[ps_n].hash = h, ps_tab[ps_n++].act = act;
    }
    fclose(fp);
    LOG("[vk] pass skip: %d fragment shaders from %s%s\n", ps_n, f, bad ? " (some lines not understood or past 64: ignored)" : "");
}
static int ps_action(uint64_t h) {
    if (ps_n < 0) ps_load();
    for (int i = 0; i < ps_n; i++) if (ps_tab[i].hash == h) return ps_tab[i].act;
    return 0;
}
// [pass-skip end]
void pass_skip_copy(Prog *pr);   // (after copy_texture)
// (GFXHOST_PASS_RULES actions zero / one, r84) instead of the draw, its colour target 0 over the draw's scissor gets 0 (an
// effect a later pass adds: bloom bright pass, lens flare, god-ray mask) or 1 (a factor a later pass multiplies by: AO)
static void pass_skip_fill(bool one) {
    static const float z[4] = {0, 0, 0, 0}, o[4] = {1, 1, 1, 1};
    NvnTexture *t = st.rt.ncolor ? st.rt.color[0] : NULL;
    if (!t) { ps_count(&ps_drops); return; }
    snap_reason = "pass-fill"; snapshots_invalidate(NULL);
    alias_before_write(t, 0, "pass-fill");
    clear(0, 0, one ? o : z, 0xF, false, 0, false, 0, 0);
    ps_count(&ps_drops);
}
// (GFXHOST_PASS_RULES, pass_rules.c) the named rules' action for a fragment shader, asked when it changes or a menu
// row toggles: the draw it is seen in, for signature rules (colour target 0 against the largest colour target so far)
static uint32_t pr_main_w, pr_main_h;
static int pass_rules_action(uint64_t h, const CmdRec *r, const Prog *pr) {
    NvnTexture *t = st.rt.ncolor ? st.rt.color[0] : NULL;
    if (t && (uint64_t)t->width * t->height > (uint64_t)pr_main_w * pr_main_h) pr_main_w = t->width, pr_main_h = t->height;
    if (gfxhost__pass_rules_none()) return 0;   // (no rules file: no PassDraw, no texture lookups)
    uint8_t dstf = st.blend[0][2];
    PassDraw d = {.rt_w = t ? t->width : 0, .rt_h = t ? t->height : 0, .main_w = pr_main_w, .main_h = pr_main_h,
                  .fmt = t ? t->format : 0, .ntex = (uint32_t)pr->fi->ntex, .vcount = (uint32_t)r->x[2],
                  .blend = !(st.color_state[0] & 1) ? 0 : dstf == 2 ? 1 : dstf == 6 ? 2 : 3,
                  .full = t && st.viewport[0][0] <= 0 && st.viewport[0][1] <= 0 && st.viewport[0][2] >= t->width && st.viewport[0][3] >= t->height,
                  .present = t && renderer_texture_presented(t)};
    for (int i = 0; i < 4 && i < pr->fi->ntex; i++) {
        NvnTexture *x = shader_texture_object(1, &pr->fi->tex[i]);
        if (x) d.tex_w[i] = x->width, d.tex_h[i] = x->height;
    }
    int a = gfxhost__pass_action(h, &d);
    if (!a) {   // (AGL and bfsha archive names map the full code hash: the 0x200 window after +0x30 runs into the next shader in memory, which an archive does not hold)
        uint64_t fh = prog_stage_hash(pr, 1);
        if (fh) a = gfxhost__pass_action(fh, &d);
    }
    return a == PR_COPY ? PS_COPY : a == PR_DROP ? PS_DROP : a == PR_UP ? PS_UP : a == PR_AO ? PS_AO : a == PR_UPIN ? PS_UPIN : a == PR_UPIN_NOAA ? PS_UPIN_NOAA
         : a == PR_UP_NOAA ? PS_UP_NOAA : a == PR_ZERO ? PS_ZERO : a == PR_ONE ? PS_ONE : 0;
}

// ShaderKey.depth_keep for this draw: its fragment stage declares a depth output (SPH omap depth, +0x30 + 0x4C bit 1)
// and the draw has depth bias on (as the bias below sets it) or a multisampled pass. There a gl_FragCoord.z output
// may differ from the fixed-function depth (the bias in it or not, per driver; one value per pixel, not per sample),
// so it stays as gl_FragDepth. Other stages: 0, their keys as before.
static uint8_t depth_keep_now(void) {
    if (!maxwell_glsl_depth_fragz || !st.program || !(st.program->stage_mask & 2) || !st.program->stages[1].code_addr) return 0;
    const uint8_t *sph = (const uint8_t *)(uintptr_t)st.program->stages[1].code_addr + 0x30;
    uint32_t w;
    memcpy(&w, sph + 0x4C, 4);
    if (!((w >> 1) & 1)) return 0;
    static int nobias = -1;
    if (nobias < 0) nobias = gfxhost__getenv("NXGLUE_DEBUG_TEST:no_depth_bias") != NULL;
    return ((st.poly[3] & 4) && !nobias) || pass_samples > 1;
}

static uint64_t prof_tp_;
// The draw history (drawhist.h, NXGLUE_DEBUG_TRACE=drawhist; off by default): the draw's identity and the bytes of the vertex
// stage's constant buffers its shader reads (fixed-offset reach, or the bound range when register-indexed).
static int dh_record(const CmdRec *r, bool indexed, const Prog *pr) {
    static uint64_t last_vs, last_hash;
    GfxhostDhDraw d = {0};
    d.vs = st.program->stages[0].code_addr;
    if (d.vs != last_vs) last_vs = d.vs, last_hash = d.vs ? hmix(1469598103934665603ull, (const void *)(uintptr_t)(d.vs + 0x30), 0x200) : 0;
    d.vs_hash = last_hash;
    d.vbuf = st.vbuf[0].addr, d.vbuf_size = st.vbuf[0].size;
    d.args[0] = (uint32_t)r->x[0], d.args[1] = (uint32_t)r->x[1], d.args[2] = (uint32_t)r->x[2];
    if (indexed) d.index = r->x[3], d.args[3] = (uint32_t)r->x[4], d.args[4] = (uint32_t)r->x[5], d.args[5] = (uint32_t)r->x[6];
    else d.args[4] = (uint32_t)r->x[3], d.args[5] = (uint32_t)r->x[4];
    NvnTexture *kt = st.rt.ncolor ? st.rt.color[0] : NULL;
    d.target = kt ? (uint32_t)kt->format << 8 | (kt->height ? kt->width * 16 / kt->height : 0) : 0;
    d.scene = kt && st.rt.depth;
    GfxhostDhBlock b[18];
    int nb = 0;
    const ShaderInfo *si = pr->vi;
    for (int k = 3; k < 18; k++) {
        if (!(si->cbuf_mask >> k & 1)) continue;
        Range u = st.ubuf[0][k - 3];
        if (!u.addr) continue;
        uint64_t len = (si->cbuf_dynamic >> k & 1) ? (u.size ? u.size : 0x10000) : (si->cbuf_used[k] ? si->cbuf_used[k] : si->cbuf_size[k]);
        if (u.size && len > u.size) len = u.size;
        if (len > 0x10000) len = 0x10000;
        if (len) b[nb++] = (GfxhostDhBlock){(uint32_t)k, (uint32_t)len, (const void *)(uintptr_t)u.addr};
    }
    return gfxhost__dh_draw(&d, b, nb);
}
static void draw_(CmdRec *r, bool indexed) {
    if (prof) prof_tp_ = gfxhost__now_ns();
    if (!st.program) { SKIP(SK_NO_PROGRAM); return; }
    ShaderKey vkey = {0}, fkey = {0};
    vkey.glsl = fkey.glsl = 1;
    vkey.flip_y = fkey.flip_y = nvn_window_origin() == 0;
    vkey.depth_minus_one = nvn_depth_mode() == 0;
    for (int i = 0; i < st.nattrib; i++) vkey.attr_kind[i] = (uint8_t)attr_kind(st.attrib[i] & 0xFF);
    for (int i = 0; i < st.rt.ncolor; i++) if (st.rt.color[i]) fkey.rt_kind[i] = (uint8_t)rt_kind_key(st.rt.color[i]->format);
    fkey.alpha_func = alpha_test_func();
    g_alpha_ref = st.alpha_ref;
    fkey.depth_keep = depth_keep_now();
    if ((uint32_t)r->x[0] == 0) { vkey.point_size = 1; g_point_size = point_size_now(); }  // (draw mode 0: points)
    int mvi = -1;   // (NXGLUE_DEBUG_FEATURE=temporal_mv, exec_mv.c) a velocity pass draw: the velocity variant, the vectors at mvi
    if (__builtin_expect(mv_on(), 0)) {
        mv_draw_done();
        mv_tally();
        if ((mvi = mv_pass_index()) >= 0) vkey.velocity = 1, fkey.velocity = (uint8_t)(1 + mvi);
    }
    vkey.xfb = st.program->has_xfb && g_vk.xfb;  // (no VK_EXT_transform_feedback: as before, xfb_log_missing)
    if (st.program->has_xfb && !g_vk.xfb) xfb_log_missing();
    // (NXGLUE_RT, exec_rt.c) a scene draw ray tracing captures: the capture variant, once it is built (until then the
    // plain program: the draw is made, not captured)
    if (__builtin_expect(g_rt_on > 0, 0) && rt_draw_wanted(r, indexed)) vkey.rt_cap = 1;
    Prog *pr = get_program(st.program, &vkey, &fkey);
    if (__builtin_expect(vkey.rt_cap, 0) && (!pr || atomic_load(&pr->state) != 1)) vkey.rt_cap = 0, pr = get_program(st.program, &vkey, &fkey);
    if (pr && atomic_load(&pr->state) == 0) {
        bool bake = draw_bakes();
        pool_urge(&pr->urged, pr, bake);
        if (bake) bake_wait(&pr->state, "program");
    }
    if (!pr || atomic_load(&pr->state) != 1) { SKIP(!pr ? SK_NO_STAGES : atomic_load(&pr->state) == 2 ? SK_PROG_FAILED : SK_PROG_BUILDING); return; }
    if (__atomic_load_n(&nvn_stencil_mode_seen, __ATOMIC_RELAXED) && stencil_sample_on()) {  // (stencil_slots; never otherwise)
        uint32_t vm = stencil_slots(0, pr->vi), fm = stencil_slots(1, pr->fi);
        if (vm || fm) {  // the program's variant with those slots as usamplers on stencil views
            vkey.stencil_lo = (uint8_t)vm, vkey.stencil_hi = (uint8_t)(vm >> 8);
            fkey.stencil_lo = (uint8_t)fm, fkey.stencil_hi = (uint8_t)(fm >> 8);
            pr = get_program(st.program, &vkey, &fkey);
            if (pr && atomic_load(&pr->state) == 0) {
                bool bake = draw_bakes();
                pool_urge(&pr->urged, pr, bake);
                if (bake) bake_wait(&pr->state, "program");
            }
            if (!pr || atomic_load(&pr->state) != 1) { SKIP(!pr ? SK_NO_STAGES : atomic_load(&pr->state) == 2 ? SK_PROG_FAILED : SK_PROG_BUILDING); return; }
            static int nlog;
            if (nlog++ < 8)
                LOG("[vk] stencil slots: vs %#x fs %#x (vs/fs %llx %llx)\n", vm, fm, (unsigned long long)st.program->stages[0].code_addr,
                    (unsigned long long)st.program->stages[1].code_addr);
            prof_stencil_draws++;
        }
    }
    snap_apply(0, pr->vi->ssbo_read);  // (overlap) the storage slots the shaders read: a copy where the CPU rewrites the range
    snap_apply(1, pr->fi->ssbo_read);
    {   // fragment-shader hash: interior backdrop detection (widescreen), skip lists, item twinkle (renderer.m)
        static uint64_t last_fs, last_hash;
        static int last_ps;          // (NXGLUE_DEBUG_TEST=pass_skip_file, else GFXHOST_PASS_RULES) its action: 0 none, PS_DROP, PS_COPY
        static uint32_t last_gen;    // (pass_rules.c: a menu row toggled - ask again)
        uint64_t fs = st.program->stages[1].code_addr;
        uint32_t pgen = gfxhost__pass_gen();
        if (fs != last_fs || pgen != last_gen) {
            if (fs != last_fs) {
                last_fs = fs;
                last_hash = fs ? fs_window_hash(pr, fs) : 0;
            }
            last_gen = pgen;
            last_ps = ps_action(last_hash);
            if (!last_ps && last_hash) last_ps = pass_rules_action(last_hash, r, pr);   // (PR_DROP / PR_COPY = PS_*)
            if ((last_ps == PS_UP || last_ps == PS_UP_NOAA) && !renderer_ui_group_on()) last_ps = 0;   // (no UI images at this game size: the game's own pass)
        }
        g_upin.tex = NULL;   // (pass_upin: the matched draw's input image, for this draw only)
        if (last_ps == PS_AO) pass_ao(pr);   // (an added pass: our AO into the scene image, then the draw as usual)
        else if (last_ps == PS_UPIN || last_ps == PS_UPIN_NOAA) {   // (the draw is made: its scene input upscaled first)
            pass_upin(pr, last_ps == PS_UPIN_NOAA);
            if (g_debug_frame) {
                const char *lb = gfxhost__pass_label(last_hash);
                LOG("[draw] pass upin%s: fs hash %016llx%s%s\n", g_upin.tex ? "" : " (nothing to upscale: drawn as is)",
                    (unsigned long long)last_hash, lb ? " rule " : "", lb ? lb : "");
            }
        } else if (last_ps) {   // (NXGLUE_DEBUG_TEST=pass_skip_file: the port's quality preset drops this pass, or passes its input on)
            if (last_ps == PS_COPY) pass_skip_copy(pr);
            else if (last_ps == PS_UP || last_ps == PS_UP_NOAA) pass_skip_up(pr, last_ps == PS_UP);
            else if (last_ps == PS_ZERO || last_ps == PS_ONE) pass_skip_fill(last_ps == PS_ONE);
            else ps_count(&ps_drops);
            if (g_debug_frame) {
                const char *lb = gfxhost__pass_label(last_hash);
                LOG("[draw] pass skip %s: fs hash %016llx%s%s\n", last_ps == PS_COPY ? "copy" : last_ps == PS_UP ? "up" : last_ps == PS_UP_NOAA ? "up:noaa" : last_ps == PS_ZERO ? "zero" : last_ps == PS_ONE ? "one" : "drop", (unsigned long long)last_hash,
                    lb ? " rule " : "", lb ? lb : "");
            }
            SKIP(SK_DEBUG_SKIP);
            return;
        }
        static uint64_t skip[16];
        static int nskip = -1;
        if (nskip < 0) {
            nskip = 0;
            for (const char *p = gfxhost__getenv("NXGLUE_DEBUG_LOG:skip_fshash"); p && *p && nskip < 16;) {
                skip[nskip++] = strtoull(p, (char **)&p, 16);
                while (*p == ',') p++;
            }
        }
        for (int i = 0; i < nskip; i++) if (last_hash == skip[i]) { SKIP(SK_DEBUG_SKIP); return; }
        if (g_debug_frame && gfxhost__getenv("NXGLUE_DEBUG_LOG:log_fshash")) LOG("[fshash] fs=%llx hash %016llx\n", (unsigned long long)fs, (unsigned long long)last_hash);
        g_cur_fs_hash = last_hash;
    }
    if (g_debug_frame) debug_draw(pr, r, indexed);
    if (exec_ct_on()) exec_ct_draw(pr, "draw");
    alias_draw_check();
    if (fs_draw(pr)) return;  // (NXGLUE_DEBUG_TEST=frameskip: a skipped tick drops the draws only the present needs)
    ctd_before_draw(pr);  // (held texture clears of what this draw reads: done first)
    sten_before_draw(pr);  // (NXGLUE_DEBUG_TUNE=stencil_ops: cleared stencils it samples, put back first)
    resolve_feedback(pr);
    // (the copies of the level each attachment renders into end; the other levels' copies stay good, whatever
    // feedback_levels says: see the feedback snapshots notes in exec.c. Waste audit W5, 12-12)
    snap_reason = "draw-depthwrite";
    // (a stencil write changes the depth-stencil snapshot too: a draw that stencils without writing depth, then a later
    // draw that samples that stencil, must not get a copy taken before it - the same test alias_draw_check uses. Idea
    // after shkankin/EoWRecomp ae46b3de31, MIT, reimplemented)
    bool sten_write = st.ds[3] && ((st.stencil_mask[0] | st.stencil_mask[1]) & 0xFF);
    if (st.rt.depth && ((st.ds[0] && st.ds[1]) || sten_write)) snapshots_invalidate_level(st.rt.depth, written_level(st.rt.depth, -1));
    snap_reason = "draw-colorwrite";
    for (int i = 0; i < st.rt.ncolor; i++)
        if (st.rt.color[i] && ((st.channel_mask >> (i * 4)) & 0xF)) snapshots_invalidate_level(st.rt.color[i], written_level(st.rt.color[i], i));
    VkDescriptorSet pset = VK_NULL_HANDLE;  // (pool lookups: pool.c; before the pass begins - the open command buffer may be submitted)
    if (pr->pool_need) {
        pset = vk_pool_set(st.tpool, st.spool, pr->pool_need & ~(3u << 30));
        if (!pset) { SKIP(SK_NO_POOL); return; }
    }
    begin_pass();
    if (fb_inplace && fb_wiped_on()) {  // (a read in place of what this pass changed: stored first, see pass_wiped)
        uint16_t ch = pass_wiped | (fb_wiped_on() >= 2 ? pass_drawn : 0);
        if (fb_inplace & ch) {
            fb_restarted++;
            if (!(fb_inplace & pass_wiped)) fb_restarted_drawn++;
            vk_end_pass();
            st.rt_dirty = true;
            begin_pass();
        }
    }
    if (fb_skip_v > 0) {  // (what this draw writes, for the next read in place)
        for (int i = 0; i < st.rt.ncolor && i < 8; i++)
            if (st.rt.color[i] && ((st.channel_mask >> (i * 4)) & 0xF)) pass_drawn |= (uint16_t)(1u << i);
        if (st.rt.depth && st.ds[0] && st.ds[1]) pass_drawn |= 1u << 8;
    }
    if (st.ds[3] && pass_stencil) stencil_use();
    tc_draw(pr, st.ds[3] && pass_stencil);
    if (hd_n) hd_open_written();
    VkCommandBuffer cb = vk_cmd();

    uint32_t mode = (uint32_t)r->x[0];
    VkPrimitiveTopology topo;
    uint8_t cls;
    bool native = exec_topology(mode, &topo, &cls);
    if (!native && mode != 6 && mode != 7 && mode != 9) { SKIP(SK_TOPOLOGY); return; }
    // (NXGLUE_DEBUG_LOG=split_log / ASPECT_CROP, exec_split.c: the draw's class; the aspect crop's composite test below)
    char split_kind = __builtin_expect(split_on(), 0) ? split_draw(pr) : 0;

    uint64_t prof_tk_ = prof ? gfxhost__now_ns() : 0;
    if (prof) prof_pre += prof_tk_ - prof_tp_;
    // ---- pipeline
    uint32_t rt_fmt[8] = {0};
    for (int i = 0; i < st.rt.ncolor && i < 8; i++) rt_fmt[i] = st.rt.color[i] ? st.rt.color[i]->format : 0;
    uint8_t mvm = 0;   // (exec_mv.c) the motion-vector attachment's writes: opaque with depth writes, blended, none
    if (__builtin_expect(mvi >= 0, 0)) {
        if (pass_mv != mvi) mvi = -1;
        else if (pr->fi->vel != 1) mvm = 3, mv_fs_off();
        else mvm = (st.color_state[0] & 1) ? 2 : (st.ds[0] && st.ds[1] && pass_depth) ? 1 : 3;
    }
    const PipeIn in = {st.attrib, st.nattrib, (const uint32_t (*)[2])st.stream, st.nstream, rt_fmt, st.channel_mask,
                       st.color_state[0], (const uint8_t (*)[8])st.blend, st.ms[0xC] != 0, cls, (uint8_t)((st.poly[2] != 1) | (st.depth_clamp ? 2 : 0)),
                       mvm, (uint8_t)(mvi >= 0 ? mvi : 0)};
    bool memo_on = key_memo_on();
    if (memo_on && !pr->pmemo) pr->pmemo = calloc(1, sizeof *pr->pmemo);
    struct PipeMemo *pm = memo_on ? pr->pmemo : NULL;
    int nat = st.nattrib < 0 ? 0 : st.nattrib > 16 ? 16 : st.nattrib, nst = st.nstream < 0 ? 0 : st.nstream > 16 ? 16 : st.nstream;
    uint32_t npc = pass_ncolor < 8 ? pass_ncolor : 8;
    prof_key_draws++;
    PipeKey k;
    VtxLayout vl;  // the draw's vertex layout (on a memo hit: the memo's, made from the same inputs)
    Pipe *pp;
    if (pm && pm->pp && pm->gen == key_gen && pm->ncolor == pass_ncolor && pm->samples == pass_samples && pm->depth == pass_depth &&
        pm->stencil == pass_stencil && pm->nattrib == st.nattrib && pm->nstream == st.nstream && pm->channel_mask == in.channel_mask &&
        pm->blend_on == in.blend_on && pm->a2c == in.a2c && pm->cls == in.topo_class && pm->poly_fill == in.poly_fill && pm->mv_mode == in.mv_mode &&
        !memcmp(pm->color, pass_color, npc * sizeof pass_color[0]) && !memcmp(pm->rt_fmt, rt_fmt, sizeof rt_fmt) &&
        !memcmp(pm->attrib, st.attrib, (size_t)nat * 4) && !memcmp(pm->stream, st.stream, (size_t)nst * 8) &&
        !memcmp(pm->blend, st.blend, sizeof pm->blend)) {
        prof_pipe_memo++;
        pp = pm->pp;
        vl = pm->vl;  // (the key leaves the layout out with dynamic vertex input: kept with the memo)
    } else {
        pipe_key_fill(&k, pr, &in, pass_color, pass_ncolor, pass_depth, pass_stencil, pass_samples, &vl);
        uint64_t ph = hash_words(0xcbf29ce484222325ull, &k, sizeof k);
        if (!ph) ph = 1;
        pp = kt_get(&pipe_kt, ph);
        if (!pp) {
            if (shader_rec_recording() && (st.program->stage_mask & 2)) {  // (capture-only programs have no fragment stage: the null fragment shader)
                ShaderRec rec;
                rec_from_state(&rec, pr, vkey.flip_x, mode);
                shader_rec_note(&rec);
            }
            pp = prep_pipes_n ? PREP_GET(prep_pipes, ph) : NULL;  // prepared before the game
            if (pp && memcmp(&pp->k, &k, sizeof k)) pp = NULL;
            if (!pp) {
                uint64_t vh = prog_stage_hash(pr, 0), fh = prog_stage_hash(pr, 1);
                shader_first_visit("pipeline", vh, fh, ph);
                if (prep_check_on() && fh) {
                    ShaderRec rec;
                    rec_from_state(&rec, pr, vkey.flip_x, mode);
                    prep_check(&k, vh, fh, &rec);
                }
                pp = calloc(1, sizeof *pp);
                pp->k = k;
                run_job(build_pipeline, pp);
            }
            kt_note(&pipe_kt, kt_put(&pipe_kt, ph, pp));
        }
        if (pm) {
            pm->gen = key_gen; pm->ncolor = pass_ncolor; pm->samples = pass_samples; pm->depth = pass_depth; pm->stencil = pass_stencil;
            pm->nattrib = st.nattrib; pm->nstream = st.nstream; pm->channel_mask = in.channel_mask; pm->blend_on = in.blend_on;
            pm->a2c = in.a2c; pm->cls = in.topo_class; pm->poly_fill = in.poly_fill; pm->mv_mode = in.mv_mode;
            memcpy(pm->color, pass_color, sizeof pm->color); memcpy(pm->rt_fmt, rt_fmt, sizeof pm->rt_fmt);
            memcpy(pm->attrib, st.attrib, sizeof pm->attrib); memcpy(pm->stream, st.stream, sizeof pm->stream);
            memcpy(pm->blend, st.blend, sizeof pm->blend);
            pm->pp = pp;
            pm->vl = vl;
        }
    }
    {   // a pipeline still building: the draw is skipped (as on Metal), unless the recorder waits for it at the bind
        // (NXGLUE_DEBUG_FEATURE=recorder_wait_pipes=1, record.c: pipe_resolve); one that failed is always skipped
        int ps = atomic_load(&pp->state);
        if (ps == 0) {
            bool bake = draw_bakes();
            pool_urge(&pp->urged, pp, bake);
            if (bake && bake_wait(&pp->state, "pipeline")) ps = atomic_load(&pp->state);
        }
        if (ps == 2) { SKIP(SK_PIPE_FAILED); return; }
        if (ps != 1 && !rec_wait_pipes()) { SKIP(SK_PIPE_BUILDING); return; }
    }
    ss_enabled();
    bool pipe_new = ss_need(SS_PIPE, ss.pipe == pp);
    if (pipe_new) { ss.pipe = pp; rec_CmdBindPipelineObj(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pp); }
    bool vb_order_new = vb_new_order();  // (the vertex input is set after the vertex buffers: see vb_new_order)
    if (!vb_order_new && g_vk.vids && ss_need(SS_VI, !memcmp(&ss.vi, &vl, sizeof vl))) {
        ss.vi = vl;
        set_vertex_input(cb, &vl);
        vbm_set_vi(cb, &vl);
    }
    uint64_t prof_td_ = prof ? gfxhost__now_ns() : 0;
    if (prof) prof_key += prof_td_ - prof_tk_;

    // ---- depth / stencil (dynamic)
    static int nodt = -1;
    if (nodt < 0) nodt = gfxhost__getenv("NXGLUE_DEBUG_TEST:no_depth_test") != NULL;
    bool dt = st.ds[0] && !nodt && pass_depth;
    if (ss_need(SS_DT, ss.dt == (VkBool32)dt)) { ss.dt = dt; rec_CmdSetDepthTestEnable(cb, dt); }
    VkBool32 dw = dt && st.ds[1];
    if (ss_need(SS_DW, ss.dw == dw)) { ss.dw = dw; rec_CmdSetDepthWriteEnable(cb, dw); }
    VkCompareOp dop = dt ? vk_compare_op(st.ds[2]) : VK_COMPARE_OP_ALWAYS;
    // EQUAL against a depth pre-pass written by a different vertex shader (foliage, trees) needs both shaders to land
    // on identical depths. They do since the translator stopped using unpackHalf2x16 (NVIDIA ran the half math after
    // it in fp16, differently per shader: black slashes in foliage). NXGLUE_DEBUG_TEST=equal_tol=1 brings back the old
    // workaround: LESS_OR_EQUAL with a few ulps of bias towards the camera, which also let walls paint over the
    // plants stuck flat on them (beach) - so it is off.
    static int tol = -1;
    if (tol < 0) tol = gfxhost__getenv("NXGLUE_DEBUG_TEST:equal_tol") != NULL;
    bool equal_tol = dop == VK_COMPARE_OP_EQUAL && tol;
    if (equal_tol) dop = VK_COMPARE_OP_LESS_OR_EQUAL;
    if (ss_need(SS_DOP, ss.dop == dop)) { ss.dop = dop; rec_CmdSetDepthCompareOp(cb, dop); }
    bool sten = st.ds[3] && pass_stencil;
    if (ss_need(SS_STEN, ss.sten == (VkBool32)sten)) { ss.sten = sten; rec_CmdSetStencilTestEnable(cb, sten); }
    if (sten) {
        uint32_t ops = st.ds[5] | st.ds[6] << 8 | st.ds[7] << 16;
        for (int f = 0; f < 2; f++) {
            uint32_t o = f ? ops >> 12 : ops;
            VkStencilFaceFlags face = f ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
            uint32_t v[7] = {stencil_op(o & 0xF), stencil_op((o >> 8) & 0xF), stencil_op((o >> 4) & 0xF),
                             vk_compare_op(f ? st.ds[4] >> 4 : st.ds[4] & 0xF), st.stencil_vmask[f] & 0xFF, st.stencil_mask[f] & 0xFF,
                             st.stencil_ref[f]};
            if (!st.ds[3]) v[0] = v[1] = v[2] = VK_STENCIL_OP_KEEP, v[3] = VK_COMPARE_OP_ALWAYS, v[4] = 0xFF, v[5] = 0;
            if (!ss_need(f ? SS_SFACE1 : SS_SFACE0, !memcmp(v, ss.sface[f], sizeof v))) continue;
            memcpy(ss.sface[f], v, sizeof v);
            rec_CmdSetStencilOp(cb, face, (VkStencilOp)v[0], (VkStencilOp)v[1], (VkStencilOp)v[2], (VkCompareOp)v[3]);
            rec_CmdSetStencilCompareMask(cb, face, v[4]);
            rec_CmdSetStencilWriteMask(cb, face, v[5]);
            rec_CmdSetStencilReference(cb, face, v[6]);
        }
    } else {
        // Stencil op and masks are dynamic in every game pipeline (DYN), so a command buffer must have them set before
        // its first draw even with the test off (VUID-vkCmdDrawIndexed-None-07848): defaults, once per state forget.
        static const uint32_t d[7] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS, 0xFF, 0xFF, 0};
        if (ss_need(SS_SFACE0 | SS_SFACE1, (ss.known & (SS_SFACE0 | SS_SFACE1)) == (SS_SFACE0 | SS_SFACE1))) {
            memcpy(ss.sface[0], d, sizeof d); memcpy(ss.sface[1], d, sizeof d);
            rec_CmdSetStencilOp(cb, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP,
                              VK_COMPARE_OP_ALWAYS);
            rec_CmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
            rec_CmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
            rec_CmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
        }
    }
    if (ss_need(SS_BC, !memcmp(ss.bc, st.blend_color, sizeof ss.bc))) { memcpy(ss.bc, st.blend_color, sizeof ss.bc); rec_CmdSetBlendConstants(cb, st.blend_color); }

    // ---- rasterizer
    uint8_t cull = st.poly[0];
    if (vkey.flip_x) cull = 0;  // (mirror mode's composite: one full-screen quad, either winding)
    VkCullModeFlags cm = cull == 1 ? VK_CULL_MODE_FRONT_BIT : cull == 2 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    if (ss_need(SS_CULL, ss.cull == cm)) { ss.cull = cm; rec_CmdSetCullMode(cb, cm); }
    bool ccw = st.poly[1] == 1;
    static int flipw = -1;  // NXGLUE_DEBUG_TEST=flip_winding: invert the front-face mapping (A/B against Metal)
    if (flipw < 0) flipw = gfxhost__getenv("NXGLUE_DEBUG_TEST:flip_winding") != NULL;
    bool front_ccw = (ccw != vkey.flip_y) != (flipw != 0);
    VkFrontFace ff = front_ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    if (ss_need(SS_FF, ss.ff == ff)) { ss.ff = ff; rec_CmdSetFrontFace(cb, ff); }
    VkPrimitiveTopology tp = native ? topo : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if (ss_need(SS_TOPO, ss.topo == tp)) { ss.topo = tp; rec_CmdSetPrimitiveTopology(cb, tp); }
    VkBool32 pre = st.prim_restart && native && (mode == 3 || mode == 5);
    if (ss_need(SS_PRE, ss.pre == pre)) { ss.pre = pre; rec_CmdSetPrimitiveRestartEnable(cb, pre); }
    {
        float f[3] = {0, 0, 0};
        static int off = -1;
        if (off < 0) off = gfxhost__getenv("NXGLUE_DEBUG_TEST:no_depth_bias") != NULL;
        bool on = (st.poly[3] & 4) && !off;
        if (on) memcpy(f, st.poly_offset, sizeof f);
        if (equal_tol) { f[1] -= 8; on = true; }  // (see the EQUAL comment above: a few depth ulps nearer)
        if (ss_need(SS_DBE, ss.dbe == (VkBool32)on)) { ss.dbe = on; rec_CmdSetDepthBiasEnable(cb, on); }
        if (ss_need(SS_DB, !memcmp(ss.db, f, sizeof f))) { memcpy(ss.db, f, sizeof f); rec_CmdSetDepthBias(cb, f[1], f[2], f[0]); }
    }

    // ---- textures first (their scales feed the widescreen decision and the rscale table), then the viewport
    float *vp = st.viewport[0];
    float zn = st.depth_range[0][0], zf = st.depth_range[0][1];
    vp_sx = pass_sx; vp_sy = pass_sy; vp_ox = 0; vp_oy = 0;
    // fragment textures are bound before deciding the viewport (tex_sc / tex_wh), rscale depends on the decision:
    // build the vertex set now and the fragment set after the decision (stage_set fills tex_sc for stage 1).
    if (prof) prof_dyn += gfxhost__now_ns() - prof_td_;
    PROF_T0();
    uint32_t dyn[2 * MAX_BIND], ndyn = 0;  // (set reuse: the sets' dynamic offsets, vertex then fragment)
    bool dh_done = false;
    if (__builtin_expect(mvi >= 0, 0)) {   // (exec_mv.c) last frame's blocks for the previous run, the jitter block
        mv_draw_blocks(pr->vi, dh_record(r, indexed, pr), vp, mv_cur_cbuf);
        dh_done = true;
    }
    if (__builtin_expect(vkey.rt_cap, 0)) rt_draw_capture(r, indexed);   // (exec_rt.c: the slots, the mesh; RTD_BINDING's block)
    VkDescriptorSet vset = stage_set(pr, pr->set_layout[0], 0, 0, pr->vi, NULL, 0, 0, 0, NULL, dyn, &ndyn);
    PROF_ADD(prof_sets);
    VkDescriptorImageInfo fii[64];
    uint64_t prof_tx_ = prof ? gfxhost__now_ns() : 0;
    for (int i = 0; i < pr->fi->ntex && i < 64; i++) {
        float sc[2], fr[2]; uint32_t wh[2];
        texture_info(1, pr->fi, i, &fii[i], sc, wh, fr);
        tex_sc[1][i][0] = sc[0]; tex_sc[1][i][1] = sc[1]; tex_wh[1][i][0] = wh[0]; tex_wh[1][i][1] = wh[1];
        tex_fr[1][i][0] = fr[0]; tex_fr[1][i][1] = fr[1];
    }
    if (prof) prof_tex += gfxhost__now_ns() - prof_tx_;
    const TexBackend *asq = NULL;   // (aspect crop / zoom: the presented texture's latched UI squeeze)
    // (the presented image, or a target of the split's final chain: a UI base the port composites into the presented image)
    if (__builtin_expect(g_asp_live.on, 0) && st.rt.ncolor && (renderer_texture_presented(st.rt.color[0]) || split_chain_member(st.rt.color[0])))
        asq = aspect_latch(st.rt.color[0]);
    if (asq || (fabsf(pass_sx - pass_sy) > 0.01f * pass_sy && st.rt.ncolor && renderer_texture_presented(st.rt.color[0]))) {
        // Draws into the swapchain image (see renderer.m): composites fill the window, UI goes in a centred 16:9 box
        // (fill), or in the box of the fit scale around the window's centre (crop / zoom: k = fit / scene scale).
        bool reads_scene = false, reads_self = false;
        if (asq) {   // (crop / zoom) a composite samples a target the split classed scene (its scale may be 1)
            for (int i = 0; i < pr->fi->ntex && i < 16 && !reads_scene; i++) {
                const NvnTexture *x = shader_texture_object(1, (ShaderTexture *)&pr->fi->tex[i]);
                reads_scene = split_scene_class(x);
                // (or the target's own picture through another texture over its storage: a full-frame filter of the
                // composited frame, drawn whole like the composite; squeezed, it put a fit-size copy over the crop)
                reads_self |= x && x->addr && x->addr == st.rt.color[0]->addr;
            }
        } else
            for (int i = 0; i < pr->fi->ntex && i < 64; i++)
                if ((tex_sc[1][i][0] != 1 || tex_sc[1][i][1] != 1) && tex_wh[1][i][0] == st.rt.color[0]->width &&
                    tex_wh[1][i][1] == st.rt.color[0]->height)
                    reads_scene = true;
        bool fullscreen_quad = r->x[2] <= 6 && st.viewport[0][0] == 0 && st.viewport[0][1] == 0 &&
                               st.viewport[0][2] >= st.rt.color[0]->width && st.viewport[0][3] >= st.rt.color[0]->height;
        bool fullscreen_fill = pr->fi->ntex == 0 && fullscreen_quad;
        if (!asq && fullscreen_quad && !reads_scene && pr->fi->ntex == 1 && (tex_sc[1][0][0] != 1 || tex_sc[1][0][1] != 1)) reads_scene = true;
        static uint64_t wide_frame = ~0ull;
        extern uint64_t renderer_exec_frame(void);  // (the frame being translated)
        if (reads_scene || (asq && split_kind == 'c')) wide_frame = renderer_exec_frame();
        bool fade_fill = false;
        if (fullscreen_fill && st.ubuf[1][0].addr && st.ubuf[1][0].size >= 12) {
            const float *c = (const float *)(uintptr_t)st.ubuf[1][0].addr;
            bool black = c[0] < 0.01f && c[1] < 0.01f && c[2] < 0.01f, white = c[0] > 0.99f && c[1] > 0.99f && c[2] > 0.99f;
            fade_fill = black || white;
        }
        bool composite = asq ? aspect_draw_composite(split_kind, reads_scene || (fullscreen_quad && reads_self), fade_fill, fullscreen_fill && wide_frame == renderer_exec_frame())
                             : reads_scene || fade_fill || (fullscreen_fill && wide_frame == renderer_exec_frame());
        if (!composite) wide_frame = ~0ull;
        if (!composite) {
            int pw, ph;
            pass_size(&pw, &ph);
            float u = fminf(pass_sx, pass_sy);
            if (asq) {   // (crop / zoom) the UI box: the fit scale, centred on the window's centre in the image
                u *= asq->asp_k;
                vp_sx = vp_sy = u;
                vp_ox = asq->asp_cx * pw - st.rt.color[0]->width * u * 0.5f;
                vp_oy = asq->asp_cy * ph - st.rt.color[0]->height * u * 0.5f;
            } else {
                vp_sx = vp_sy = u;
                vp_ox = (pw - st.rt.color[0]->width * u) * 0.5f;
                vp_oy = (ph - st.rt.color[0]->height * u) * 0.5f;
            }
        }
    }
    {
        const float k = 1.0f;   // (the draw's viewport stretch: none; logged below)
        float vx = vp[0] * vp_sx + vp_ox, vw = vp[2] * vp_sx;
        set_viewport(vx, vp[1] * vp_sy + vp_oy, vw, vp[3] * vp_sy, zn, zf);
        if (__builtin_expect(vkey.rt_cap, 0)) rt_draw_viewport();   // (exec_rt.c: the check's pixel -> ray mapping)
        if (g_debug_frame) {
            VkRect2D sr = scissor_rect();
            LOG("[draw]   vp %.2f %.2f %.2f %.2f (stretch %.3f, fs hash %016llx) scissor %d %d %u %u | guest sc %d %d %d %d | pass %ux%u s %.4f %.4f\n",
                vx, vp[1] * vp_sy + vp_oy, vw, vp[3] * vp_sy, k, (unsigned long long)g_cur_fs_hash, sr.offset.x, sr.offset.y,
                sr.extent.width, sr.extent.height, st.scissor[0][0], st.scissor[0][1], st.scissor[0][2], st.scissor[0][3], pass_w, pass_h,
                vp_sx, vp_sy);
        }
    }
    apply_scissor();
    float rs0[4] = {vp_sx, vp_sy, vp_ox, vp_oy};
    uint64_t prof_t1_ = prof ? gfxhost__now_ns() : 0;
    VkDescriptorSet fset = stage_set(pr, pr->set_layout[1], 1, 1, pr->fi, rs0, 0, 0, 0, fii, dyn, &ndyn);
    if (prof) prof_sets += gfxhost__now_ns() - prof_t1_;
    VkDescriptorSet sets[2] = {vset, fset};
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr->layout, 0, 2, sets, ndyn, ndyn ? dyn : NULL);
    if (pset) rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr->layout, POOL_SET(STAGE_FRAGMENT), 1, &pset, 0, NULL), vk_pool_bound(pset);
    for (int sg = 0; sg < 2; sg++) {  // (NXGLUE_DEBUG_FEATURE=push_cb) the promoted words, from the bound ranges as the draw sees them now
        const ShaderInfo *si = sg ? pr->fi : pr->vi;
        if (!si->npush) continue;
        uint32_t pw[64];
        for (int i = 0; i < si->npush; i++) {
            Range r = st.ubuf[sg][si->push_cb[i] - 3];
            uint32_t o = si->push_off[i];
            pw[i] = r.addr && o + 4 <= (r.size ? r.size : 0x10000) ? *(const uint32_t *)(uintptr_t)(r.addr + o) : 0;  // (as cbuf_info)
        }
        rec_CmdPushConstants(cb, pr->layout, sg ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, si->push_base,
                             si->npush * 4u, pw);
    }
    if (gc_shift && (pr->vi->uses_gmem || pr->fi->uses_gmem))
        gmem_chunk_bind(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr->layout, GMEM_CHUNK_SET(STAGE_FRAGMENT),
                        (pr->vi->uses_gmem ? 1u << STAGE_VERTEX : 0) | (pr->fi->uses_gmem ? 1u << STAGE_FRAGMENT : 0));
    if (pr->vi->uses_gmem_store) vc_mark_sbufs(0);
    if (pr->fi->uses_gmem_store) vc_mark_sbufs(1);

    uint64_t prof_t2_ = prof ? gfxhost__now_ns() : 0;
    {   // (NXGLUE_DEBUG_TRACE=drawhist) the draw history: nothing but this branch while it is off
        static int dh = -1;
        if (__builtin_expect(dh < 0, 0)) dh = gfxhost__dh_enabled();
        if (__builtin_expect(dh, 0) && !dh_done) dh_record(r, indexed, pr);
    }
    // ---- indices (copied; the largest index bounds the vertex data copied below)
    uint32_t first = 0, count = (uint32_t)r->x[2], inst, base_inst, max_index = 0;
    int32_t base_vertex = 0;
    VkSpan ib = {0};
    VkIndexType itype_vk = VK_INDEX_TYPE_UINT32;
    uint32_t icount = 0;
    bool use_index = indexed || !native;
    const void *scan_src = NULL;  // deferred index scan (index buffer in place, mirrored or copied: max_index only if a stream gets copied)
    uint32_t scan_isz = 0, scan_restart = 0;
    bool scan_cp = false;         // (NXGLUE_DEBUG_LOG=prof: the deferred scan is of a mirrored / copied index buffer)
    if (g_ind.on) {  // (ind_draw, GPU path: the counts are on the GPU; indices and streams bound as far as they can reach)
        base_inst = 0; inst = IND_REACH_MIN; max_index = IND_REACH_MIN;
        if (indexed) {
            uint32_t isz = (uint32_t)r->x[1] == 1 ? 2 : 4;
            uint64_t iaddr = r->x[3], isize = ind_index_reach(iaddr, isz, g_ind.hint);
            itype_vk = isz == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            icount = 0;
            if (!guest_direct(1, iaddr, isize, &ib.buf, &ib.off) && !mirror_bind(iaddr, isize, &ib.buf, &ib.off))
                ib = guest_copy(iaddr, isize);
        }
    } else if (!indexed) {
        first = (uint32_t)r->x[1]; base_inst = (uint32_t)r->x[3]; inst = (uint32_t)r->x[4] ? (uint32_t)r->x[4] : 1;
        if (native) count = draw_vertex_clamp(&vl, mode, first, count);  // (vertices past a buffer's end: none on the console)
        max_index = first + count;
        if (!native) {
            uint32_t *e = expand_indices(mode, count, NULL, 0, first, &icount);
            ib = vk_transient_copy(e, (uint64_t)icount * 4 + 4, 4);
            free(e);
        }
    } else {
        uint32_t itype = (uint32_t)r->x[1];
        uint64_t iaddr = r->x[3];
        base_vertex = (int32_t)r->x[4];
        base_inst = (uint32_t)r->x[5];
        inst = (uint32_t)r->x[6] ? (uint32_t)r->x[6] : 1;
        const void *src = (const void *)(uintptr_t)iaddr;
        uint32_t restart = st.prim_restart ? st.restart_index : 0xFFFFFFFFu;
        if (native && itype != 0) {
            uint32_t isz = itype == 1 ? 2 : 4;
            itype_vk = itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            icount = count;
            if (iaddr % isz == 0 && guest_direct(1, iaddr, (uint64_t)count * isz, &ib.buf, &ib.off)) {
                scan_src = src; scan_isz = isz; scan_restart = restart;  // max_index only if a stream gets copied
            } else {
                if (!(iaddr % isz == 0 && mirror_bind(iaddr, (uint64_t)count * isz, &ib.buf, &ib.off)))
                    ib = vk_transient_copy(src, (uint64_t)count * isz + 4, 4);
                scan_src = src; scan_isz = isz; scan_restart = restart;  // (as above: the scan reads guest memory, not the copy)
                scan_cp = true, prof_iscan_cp++;
            }
        } else if (native) {  // 8-bit indices: widen to 16
            ib = vk_transient((uint64_t)count * 2 + 4, 4);
            uint16_t *w = ib.ptr;
            const uint8_t *s = src;
            for (uint32_t i = 0; i < count; i++) { w[i] = s[i] == 0xFF && st.prim_restart ? 0xFFFF : s[i]; if (s[i] > max_index && w[i] != 0xFFFF) max_index = s[i]; }
            itype_vk = VK_INDEX_TYPE_UINT16;
            icount = count;
        } else {
            uint32_t *e = expand_indices(mode, count, src, (int)itype, 0, &icount);
            for (uint32_t i = 0; i < icount; i++) if (e[i] > max_index) max_index = e[i];
            ib = vk_transient_copy(e, (uint64_t)icount * 4 + 4, 4);
            free(e);
        }
        if (!scan_src) {
            max_index += 1;
            if (base_vertex > 0) max_index += (uint32_t)base_vertex;
        }
    }
    if (use_index && ss_need(SS_IB, ss.ib == ib.buf && ss.io == ib.off && ss.it == itype_vk)) {
        ss.ib = ib.buf; ss.io = ib.off; ss.it = itype_vk;
        rec_CmdBindIndexBuffer(cb, ib.buf, ib.off, itype_vk);
    }

    // ---- vertex streams: the range this draw can read, copied once per submission. New order: one bind call, then
    // the vertex input (vb_new_order)
    VkBuffer vbb[17];
    VkDeviceSize vbo[17];
    uint32_t vb_new = 0;  // streams bound anew
#define VB_BIND(s_, b_, o_) do { vbb[s_] = (b_); vbo[s_] = (o_); vb_new |= 1u << (s_); if (!vb_order_new) { \
        rec_CmdBindVertexBuffers(cb, (uint32_t)(s_), 1, &vbb[s_], &vbo[s_]); vbm_bind(cb, &vl, (uint32_t)(s_), 1, &vbo[s_]); } } while (0)
    for (int s = 0; s < 17; s++) {
        if (!(vl.used_streams & (1u << s))) continue;
        VkSpan sp;
        if ((uint32_t)s == vl.zero_bind) {
            static const float zero[4] = {0, 0, 0, 1};
            sp = vk_transient_copy(zero, 16, 16);
        } else {
            Range v = st.vbuf[s];
            VkBuffer dbuf;
            VkDeviceSize doff;
            if (v.addr && v.size && guest_direct(0, v.addr, v.size, &dbuf, &doff)) {
                if (ss_on && (ss.vb_known >> s & 1) && ss.vb[s] == dbuf && ss.vo[s] == doff) continue;
                ss.vb[s] = dbuf; ss.vo[s] = doff; ss.vb_known |= 1u << s;
                VB_BIND(s, dbuf, doff);
                continue;
            }
            if (scan_src) {  // copying after all: the index scan bounds the copy
                uint32_t m = scan_isz == 2 ? index_max16(scan_src, icount, (uint16_t)scan_restart) : index_max32(scan_src, icount, scan_restart);
                if (m > max_index) max_index = m;
                if (scan_cp) prof_iscan_cp_run++;
                max_index += 1;
                if (base_vertex > 0) max_index += (uint32_t)base_vertex;
                scan_src = NULL;
            }
            uint64_t stride = vl.stride[s], need;
            if (!stride) need = 256;
            else if (vl.divisor[s]) need = ((uint64_t)base_inst + inst + vl.divisor[s] - 1) / vl.divisor[s] * stride + 256;
            else need = (uint64_t)max_index * stride + 256;
            if (v.size && need > v.size) need = v.size;
            if (!v.addr) { static const uint8_t zero[256]; sp = vk_transient_copy(zero, 256, 16); }
            else if (mirror_bind(v.addr, need ? need : 16, &dbuf, &doff)) sp = (VkSpan){dbuf, doff, NULL};
            else sp = guest_copy(v.addr, need ? need : 16);
        }
        VkDeviceSize off = sp.off;
        if (ss_on && (ss.vb_known >> s & 1) && ss.vb[s] == sp.buf && ss.vo[s] == off) continue;
        ss.vb[s] = sp.buf; ss.vo[s] = off; ss.vb_known |= 1u << s;
        VB_BIND(s, sp.buf, off);
    }
#undef VB_BIND
    if (vb_order_new && vb_new) {  // the draw's stream range in one call: the rest as bound, a gap as bound or the first's
        int lo = __builtin_ctz(vl.used_streams), hi = 31 - __builtin_clz(vl.used_streams);
        for (int s = lo; s <= hi; s++) {
            if (vb_new >> s & 1) continue;
            if (!(ss.vb_known >> s & 1)) { ss.vb[s] = ss.vb[lo]; ss.vo[s] = ss.vo[lo]; ss.vb_known |= 1u << s; }
            vbb[s] = ss.vb[s]; vbo[s] = ss.vo[s];
        }
        rec_CmdBindVertexBuffers(cb, (uint32_t)lo, (uint32_t)(hi - lo + 1), &vbb[lo], &vbo[lo]);
        vbm_bind(cb, &vl, (uint32_t)lo, (uint32_t)(hi - lo + 1), &vbo[lo]);
    }
    if (vb_order_new && g_vk.vids && ss_need(SS_VI, !memcmp(&ss.vi, &vl, sizeof vl) && !(pipe_new && vb_vi_on_pipe()))) {
        ss.vi = vl;
        set_vertex_input(cb, &vl);
        vbm_set_vi(cb, &vl);
    }
    if (vbm_on > 0) {
        for (int s = 0; s < 17; s++) if ((vl.used_streams >> s & 1) && !(vb_new >> s & 1)) vbo[s] = ss.vo[s];
        vbm_draw(cb, &vl, vbo);
    }

    if (prof) prof_vtx += gfxhost__now_ns() - prof_t2_;
    // ---- draw
    uint32_t xfb_n = xfb_draw_begin(cb, pr);  // (transform feedback on and the program captures: its buffers bound)
    if (g_ind.on && use_index) rec_CmdDrawIndexedIndirect(cb, g_ind.buf, g_ind.off, 1, 20);
    else if (g_ind.on) rec_CmdDrawIndirect(cb, g_ind.buf, g_ind.off, 1, 16);
    else if (!use_index) rec_CmdDraw(cb, count, inst, first, base_inst);
    else rec_CmdDrawIndexed(cb, icount, inst, 0, base_vertex, base_inst);
    if (xfb_n) xfb_draw_end(cb, xfb_n);
    if (__builtin_expect(vkey.rt_cap, 0)) rt_draw_commit();   // (exec_rt.c: the draw was made: its mesh joins the frame)
    stat_draws++;
    cum_draws++;
    if (g_gpuprof_frame && exec_gp_n) {
        if (!exec_gp_draws[exec_gp_n - 1]) {  // first draw of the row: its fragment shader hash
            size_t l = strlen(exec_gp_label[exec_gp_n - 1]);
            snprintf(exec_gp_label[exec_gp_n - 1] + l, sizeof exec_gp_label[0] - l, ", first fs %016llx", (unsigned long long)g_cur_fs_hash);
        }
        exec_gp_draws[exec_gp_n - 1]++;
    }
}

static void debug_draw(Prog *pr, CmdRec *r, bool indexed) {
    LOG("[draw] %s inst %llu mode %llu count %llu prog vs=%llx fs=%llx | vs cb %#x fs cb %#x | rt %d", indexed ? "e" : "a",
        (unsigned long long)(indexed ? r->x[6] : r->x[4]), (unsigned long long)r->x[0], (unsigned long long)r->x[2],
        (unsigned long long)st.program->stages[0].code_addr, (unsigned long long)st.program->stages[1].code_addr,
        pr->vi->cbuf_mask, pr->fi->cbuf_mask, st.rt.ncolor);
    for (int i = 0; i < st.rt.ncolor; i++) if (st.rt.color[i]) LOG(" %ux%u/f%#x %p", st.rt.color[i]->width, st.rt.color[i]->height, st.rt.color[i]->format, (void *)st.rt.color[i]);
    if (st.rt.depth) LOG(" d%ux%u/f%#x %p", st.rt.depth->width, st.rt.depth->height, st.rt.depth->format, (void *)st.rt.depth);
    LOG(" | vp %.0f %.0f %.0f %.0f | attrs %#x blend %#x ds %02x%02x%02x poly %02x%02x chmask %08x\n", st.viewport[0][0], st.viewport[0][1],
        st.viewport[0][2], st.viewport[0][3], pr->vi->attr_mask, st.color_state[0], st.ds[0], st.ds[1], st.ds[2], st.poly[0], st.poly[1],
        st.channel_mask);
    LOG("[draw]   fs out_mask %#x vs out_mask %#llx ms en %u samples %u raster %u a2c %u\n", (unsigned)pr->fi->out_mask, (unsigned long long)pr->vi->out_mask, st.ms[0], *(uint32_t *)(st.ms + 4), *(uint32_t *)(st.ms + 8), st.ms[0xC]);
    LOG("[draw]   attr0 %#x (fmt %#x stream %u off %u) stride0 %u nattrib %u\n", st.nattrib ? st.attrib[0] : 0, st.nattrib ? st.attrib[0] & 0xFF : 0,
        st.nattrib ? (st.attrib[0] >> 8) & 0x1F : 0, st.nattrib ? st.attrib[0] >> 13 : 0, st.nstream ? st.stream[0][0] : 0, st.nattrib);
    LOG("[draw]   blend0 %02x %02x %02x %02x %02x %02x %02x %02x color %02x%02x%02x%02x zr %g %g\n", st.blend[0][0], st.blend[0][1], st.blend[0][2], st.blend[0][3], st.blend[0][4], st.blend[0][5], st.blend[0][6], st.blend[0][7], st.color_state[0], st.color_state[1], st.color_state[2], st.color_state[3], st.depth_range[0][0], st.depth_range[0][1]);
    LOG("[draw]   ds %02x%02x%02x%02x%02x%02x%02x%02x ref %x/%x mask %x/%x vmask %x/%x\n", st.ds[0], st.ds[1], st.ds[2], st.ds[3],
        st.ds[4], st.ds[5], st.ds[6], st.ds[7], st.stencil_ref[0], st.stencil_ref[1], st.stencil_mask[0], st.stencil_mask[1],
        st.stencil_vmask[0], st.stencil_vmask[1]);
    if (gfxhost__getenv("NXGLUE_DEBUG_TRACE:debug_data")) {  // vertex streams 0-1 and fragment cbufs: the first floats
        for (int s = 0; s < 2; s++) {
            if (!st.vbuf[s].addr) continue;
            const float *v = (const float *)(uintptr_t)st.vbuf[s].addr;
            LOG("[draw]   vbuf%d %llx size %llu:", s, (unsigned long long)st.vbuf[s].addr, (unsigned long long)st.vbuf[s].size);
            for (int k = 0; k < 16; k++) LOG(" %.4g", v[k]);
            LOG("\n");
        }
        for (int c = 0; c < 18; c++) {  // vertex cbufs: size and the floats at 256-336 bytes too (past a 256-byte bind)
            if (c < 3 || !((pr->vi->cbuf_mask >> c) & 1) || !st.ubuf[0][c - 3].addr) continue;  // (c[k] = slot k - 3)
            const float *u = (const float *)(uintptr_t)st.ubuf[0][c - 3].addr;
            LOG("[draw]   vcb%d %llx size %u:", c, (unsigned long long)st.ubuf[0][c - 3].addr, (unsigned)st.ubuf[0][c - 3].size);
            for (int k = 0; k < 84 && k * 4 < (int)st.ubuf[0][c - 3].size; k++) LOG(" %.6g", u[k]);
            LOG("\n");
        }
        for (int c = 0; c < 18; c++) {
            if (c < 3 || !((pr->fi->cbuf_mask >> c) & 1) || !st.ubuf[1][c - 3].addr) continue;
            const float *u = (const float *)(uintptr_t)st.ubuf[1][c - 3].addr;
            LOG("[draw]   fcb%d %llx size %u:", c, (unsigned long long)st.ubuf[1][c - 3].addr, (unsigned)st.ubuf[1][c - 3].size);
            for (int k = 0; k < 96 && k * 4 < (int)st.ubuf[1][c - 3].size; k++) LOG(" %.6g", u[k]);
            LOG("\n");
        }
    }
    for (int i = 0; i < pr->vi->ntex && i < 64; i++) {  // vertex textures
        NvnTexture *t = shader_texture_object(0, &pr->vi->tex[i]);
        int sl = ((int)pr->vi->tex[i].handle_offset - 0x20) / 8;
        uint64_t h = sl >= 0 && sl < 32 ? st.tex[0][sl] : 0;
        uint32_t tsc = (uint32_t)(h >> 20) & 0xFFF;
        const NvnSamplerDesc *sd = st.spool && tsc < (uint32_t)st.spool->count ? &((const NvnSamplerDesc *)st.spool->entries)[tsc] : NULL;
        if (t) LOG("[draw]   vtex%d: %p %ux%u f%#x | tsc %u filter %u/%u wrap %u %u lod %g %g bias %g aniso %g\n", i, (void *)t, t->width, t->height, t->format, tsc,
                   sd ? sd->min_filter : 99, sd ? sd->mag_filter : 99, sd ? sd->wrap[0] : 99, sd ? sd->wrap[1] : 99, sd ? sd->lod_min : 0, sd ? sd->lod_max : 0,
                   sd ? sd->lod_bias : 0, sd ? sd->max_aniso : 0);
    }
    for (int i = 0; i < pr->fi->ntex && i < 64; i++) {  // fragment textures: guest size / format, allocation, scale
        NvnTexture *t = shader_texture_object(1, &pr->fi->tex[i]);
        const TexBackend *b = t ? (const TexBackend *)t->backend : NULL;
        if (!t) {
            int sl = ((int)pr->fi->tex[i].handle_offset - 0x20) / 8;
            uint64_t h = sl >= 0 && sl < 32 ? st.tex[1][sl] : 0;
            const NvnTexEntry *e = st.tpool && (h & 0xFFFFF) < (uint64_t)st.tpool->count ? &((const NvnTexEntry *)st.tpool->entries)[h & 0xFFFFF] : NULL;
            LOG("[draw]   tex%d: none (slot %d handle %#llx, entry dead fmt %#x %ux%u)\n", i, sl, (unsigned long long)h,
                e && e->dead_format ? e->dead_format - 1 : 0, e ? e->dead_w : 0, e ? e->dead_h : 0);
            continue;
        }
        LOG("[draw]   tex%d: %p %ux%u f%#x lv %u -> %ux%u scale %.4f %.4f%s\n", i, (void *)t, t->width, t->height, t->format,
            b ? b->levels : 0, b ? b->width : 0, b ? b->height : 0, b ? b->sx : 0, b ? b->sy : 0, b && b->scalable ? " scalable" : "");
        {
            int sl = ((int)pr->fi->tex[i].handle_offset - 0x20) / 8;
            uint64_t h = sl >= 0 && sl < 32 ? st.tex[1][sl] : 0;
            uint32_t tsc = (uint32_t)(h >> 20) & 0xFFF;
            const NvnSamplerDesc *sd = st.spool && tsc < (uint32_t)st.spool->count ? &((const NvnSamplerDesc *)st.spool->entries)[tsc] : NULL;
            LOG("[draw]     handle %#llx (tic %llu)%s\n", (unsigned long long)h, (unsigned long long)(h & 0xFFFFF), st.tpool && (h & 0xFFFFF) < (uint64_t)st.tpool->count && ((NvnTexEntry *)st.tpool->entries)[h & 0xFFFFF].dead_format ? " dead" : "");
            if (sd) LOG("[draw]     tsc %u filter %u/%u wrap %u %u %u compare %u func %u shadow-ref %d type %d lod %g %g bias %g aniso %g\n", tsc, sd->min_filter, sd->mag_filter,
                        sd->wrap[0], sd->wrap[1], sd->wrap[2], sd->compare_mode, sd->compare_func, pr->fi->tex[i].shadow, pr->fi->tex[i].type,
                        sd->lod_min, sd->lod_max, sd->lod_bias, sd->max_aniso);
        }
    }
}

