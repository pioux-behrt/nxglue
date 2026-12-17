// gfx-host Vulkan executor: the scene / UI split's detection, S1 of research/scene-ui-split-20261129.md (logging only:
// nothing here changes what is drawn or at which size). Library-internal: no public header, no HOST_ABI or CONTRACTS
// change; a developer setting, off by default.
//
// NXGLUE_DEBUG_LOG=split_log=1: while the frame executes, each colour-writing draw and each texture copy is recorded into this
// frame's pass list (fixed tables: 64 targets, 512 passes; a target's index this frame is kept on its TexBackend).
// At the present, split_rule.c (§3.3) reads the list: the final chain, the UI base, the scene depth, the shape (A / B
// / none) and the classes. One [split] line when the answer changes (16 a window at most) and one every 300 frames:
// shape, chain (guest size, format, scalable or why not), UI base, U's draws by class, scene depth, marker hash,
// how long the answer held and the flips in the window, and what the classes would cost in MB (UI class at s_ui,
// scene class at s).
// Off: nothing here runs (split_on() false; one cached branch in draw_ and copy_texture, one int at the present).
// SPDX-License-Identifier: MIT
#include "exec_int.h"
#include "../split_rule.h"
#include "../game_size.h"

int g_split_on = -1;   // NXGLUE_DEBUG_LOG=split_log, GFXHOST_ASPECT_CROP or GFXHOST_UI_TARGETS=auto, read once
int g_split_rec;       // (exec_int.h split_on) this frame's draws and copies are recorded (auto alone: 1 frame in SPLIT_AUTO_EVERY once held)
static int g_split_log;   // NXGLUE_DEBUG_LOG=split_log: the [split] lines (the aspect crop runs the detection without them)
static int g_split_crop;  // GFXHOST_ASPECT_CROP: every frame
static bool g_split_auto; // GFXHOST_UI_TARGETS=auto (textures.c renderer_ui_auto): the chain found joins the UI image group
// GFXHOST_UI_TARGETS=auto: the chain joins after SPLIT_AUTO_HOLD recorded frames with one shape A answer. Once one joined,
// only one frame in SPLIT_AUTO_EVERY is recorded (the detection's cost per draw; a later chain - a new game size, a new
// presented target - joins after SPLIT_AUTO_HOLD2 frames in a row: a sampled frame that sees it records every frame again)
#define SPLIT_AUTO_HOLD 30
#define SPLIT_AUTO_HOLD2 8
#define SPLIT_AUTO_EVERY 32
static uint64_t g_auto_key;      // the answer whose chain joined last (0: none yet)
static uint64_t g_auto_frames;   // presents seen while recording is sampled
uint64_t g_split_prev_tag;   // the last answered frame's tag (TexBackend.split_scene_tag: classed scene there)
int g_split_crop_ok;         // (device.c) the aspect crop may cut: the answer held SPLIT_CROP_HOLD frames, shape A
#define SPLIT_CROP_HOLD 30
AspectLive g_asp_live;       // (device.c publishes at each present) the layout the next frame's draws latch
uint32_t g_asp_gen = 1;      // (device.c: +1 at each present that is not a repeat)
uint32_t g_asp_frame_gen;    // the generation in which some target's draws were squeezed (the frame's latch: the present
                             // uses it when the UI base reached the presented image by a copy, aspect_present_source)

// The aspect crop / zoom (research/aspect-narrow-design-20261202.md §4.2): the presented texture t's layout this frame,
// latched at the frame's first draw or copy into it, so a layout change at a present never moves half a frame's UI
const TexBackend *aspect_latch(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    if (!b) return NULL;
    if (b->asp_gen != g_asp_gen) {
        b->asp_gen = g_asp_gen;
        const AspectLive *l = &g_asp_live;
        b->asp_k = l->on ? l->k : 1.0f, b->asp_cx = l->cx, b->asp_cy = l->cy;
        memcpy(b->asp_uv, l->uv, sizeof b->asp_uv), memcpy(b->asp_vis, l->vis, sizeof b->asp_vis);
    }
    if (b->asp_k >= 0.999f) return NULL;
    g_asp_frame_gen = g_asp_gen;
    return b;
}

static SplitTarget g_t[SPLIT_MAX_TARGETS];
static TexBackend *g_b[SPLIT_MAX_TARGETS];   // (the scene tags at the answer)
static uint8_t g_ttype[SPLIT_MAX_TARGETS], g_tsamples[SPLIT_MAX_TARGETS];   // (auto) the texture type and samples
static float g_sc[SPLIT_MAX_TARGETS];      // each target's scale now (1: not scalable)
static bool g_written[SPLIT_MAX_TARGETS];  // drawn or copied into earlier this frame
static SplitPass g_p[SPLIT_MAX_PASSES];
static int g_nt, g_np;
static bool g_over;
static uint64_t g_tag = 1;   // this frame's tag on TexBackend.split_frame (never 0: a new backend is zeroed)

// window state
static uint64_t g_key, g_held, g_nframe;
static uint32_t g_flips, g_logged, g_unlogged, g_shapes[3];

int split_read_settings(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:split_log"), *c = gfxhost__getenv("GFXHOST_ASPECT_CROP");
    g_split_log = e && *e && atoi(e) != 0;
    g_split_crop = c && *c && atoi(c) > 0;   // (the aspect crop's classes and its doubt rule)
    g_split_auto = renderer_ui_auto();
    if (g_split_log) LOG("[split] scene / UI split detection on (NXGLUE_DEBUG_LOG=split_log): logging only, nothing changes\n");
    else if (g_split_crop) LOG("[split] scene / UI split detection on for the aspect crop (GFXHOST_ASPECT_CROP)\n");
    else if (g_split_auto) LOG("[split] scene / UI split detection on for GFXHOST_UI_TARGETS=auto\n");
    g_split_rec = g_split_log || g_split_crop || g_split_auto;
    g_split_on = g_split_rec;
    return g_split_rec;
}

static int tgt_index(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    if (!b) return -1;
    if (b->split_frame == g_tag) return b->split_idx;
    if (g_nt >= SPLIT_MAX_TARGETS) { g_over = true; return -1; }
    int i = g_nt++;
    bool depth = (b->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
    g_t[i] = (SplitTarget){.id = t->addr ^ ((uint64_t)t->format << 48), .w = t->width, .h = t->height, .fmt = t->format,
                           .bpp = vk_texel_bytes(b->format), .depth = depth,
                           .why = (uint8_t)(depth ? SPLIT_WHY_SCALABLE : renderer_texture_split_why(t))};
    g_sc[i] = b->scalable ? b->sy : 1;
    g_b[i] = b;
    g_ttype[i] = (uint8_t)t->target, g_tsamples[i] = (uint8_t)(t->samples > 255 ? 255 : t->samples);
    g_written[i] = false;
    b->split_frame = g_tag;
    b->split_idx = (uint16_t)i;
    return i;
}
static int idx_of(const NvnTexture *t) {
    const TexBackend *b = t ? (const TexBackend *)t->backend : NULL;
    return b && b->split_frame == g_tag ? b->split_idx : -1;
}
static SplitPass *new_pass(void) {
    if (g_np >= SPLIT_MAX_PASSES) { g_over = true; return NULL; }
    SplitPass *p = &g_p[g_np++];
    memset(p, 0, sizeof *p);
    p->src = p->depth = SPLIT_NO;
    return p;
}

// draw_: a draw that will be recorded (after begin_pass: pass_depth is the pass's). Returns its class ('c' composite,
// 'z' depth-tested, 'm' mixed, 'u' UI-like; 0 not recorded): the aspect crop's composite test (aspect_draw_composite)
char split_draw(const Prog *pr) {
    NvnTexture *c0 = st.rt.ncolor ? st.rt.color[0] : NULL;
    if (!c0 || !(st.channel_mask & 0xF) || g_over) return 0;
    int ti = tgt_index(c0);
    if (ti < 0) return 0;
    int di = st.rt.depth ? tgt_index(st.rt.depth) : -1;
    uint16_t dd = di < 0 ? SPLIT_NO : (uint16_t)di;
    bool z = di >= 0 && st.ds[0] && pass_depth != VK_FORMAT_UNDEFINED;
    bool full = st.viewport[0][0] <= 0 && st.viewport[0][1] <= 0 && st.viewport[0][2] >= c0->width &&
                fabsf(st.viewport[0][3]) >= c0->height;
    int src = -1, nsrc = 0;
    for (int i = 0; i < pr->fi->ntex && i < 16; i++) {
        int si = idx_of(shader_texture_object(1, (ShaderTexture *)&pr->fi->tex[i]));
        if (si < 0 || si == ti || !g_written[si] || g_t[si].depth) continue;
        if (src != si) nsrc++, src = nsrc > 1 ? (int)SPLIT_MANY : si;
    }
    char k = full && nsrc ? 'c' : z ? 'z' : nsrc ? 'm' : 'u';
    SplitPass *p = g_np ? &g_p[g_np - 1] : NULL;
    if (!p || p->copy || p->tgt != ti || p->depth != dd) {
        if (!(p = new_pass())) return k;
        p->tgt = (uint16_t)ti, p->depth = dd;
    }
    uint64_t fs = g_cur_fs_hash;
    if (!p->draws) p->first_fs = fs;
    p->draws++;
    if (k == 'c') {
        p->comp++;
        uint16_t s = (uint16_t)src;
        p->src = p->src == SPLIT_NO ? s : p->src == s ? s : SPLIT_MANY;
    } else if (k == 'z') {
        p->ztest++;
        if (!p->comp) p->z_before_comp++;
    } else if (k == 'm') p->mixed++;
    else p->ui++;
    if (k != 'u') p->tail_z = 0, p->tail_z_fs = 0;
    else if (!p->tail_z++) p->tail_z_fs = fs;
    if (k == 'c' || k == 'm') p->tail_nz = 0, p->tail_nz_fs = 0;
    else if (!p->tail_nz++) p->tail_nz_fs = fs;
    g_written[ti] = true;
    return k;
}

// copy_texture: a copy dst <- src (colour or depth)
void split_copy(NvnTexture *src, NvnTexture *dst) {
    if (g_over) return;
    int si = tgt_index(src), di = tgt_index(dst);
    if (si < 0 || di < 0) return;
    SplitPass *p = new_pass();
    if (!p) return;
    p->tgt = (uint16_t)di, p->src = (uint16_t)si, p->copy = 1;
    g_written[di] = true;
}

static const char *shape_name(int s) { return s == SPLIT_SHAPE_A ? "A" : s == SPLIT_SHAPE_B ? "B" : "none"; }

static void log_line(const SplitOut *o, uint64_t frame, const char *why) {
    char chain[640];
    int n = 0;
    chain[0] = 0;
    for (int k = 0; k < o->nchain && n < (int)sizeof chain - 96; k++) {
        const SplitTarget *t = &g_t[o->chain[k]];
        n += snprintf(chain + n, sizeof chain - n, "%s%ux%u fmt %#x %s%s%s", k ? " <- " : "", t->w, t->h, t->fmt,
                      t->why == SPLIT_WHY_SCALABLE ? "scalable" : "not scalable (", t->why == SPLIT_WHY_SCALABLE ? "" : split_why_name(t->why),
                      t->why == SPLIT_WHY_SCALABLE ? "" : ")");
    }
    float sx, sy;
    renderer_get_scale(&sx, &sy);
    double s = sy, s_ui = gfxhost__gs_s_ui();
    double ui_now = 0, ui_at = 0, sc_now = 0;
    uint32_t by_size = 0;
    for (int i = 0; i < g_nt; i++) {
        double px = (double)g_t[i].w * g_t[i].h * g_t[i].bpp;
        if (o->cls[i] == SPLIT_CLASS_UI) ui_now += px * g_sc[i] * g_sc[i], ui_at += px * s_ui * s_ui, by_size += o->by_size[i];
        else if (o->cls[i] == SPLIT_CLASS_SCENE) sc_now += px * s * s;
    }
    const double mb = 1.0 / 1048576.0;
    const SplitTarget *u = o->ui_base >= 0 ? &g_t[o->ui_base] : NULL, *sd = o->scene_depth >= 0 ? &g_t[o->scene_depth] : NULL;
    char unl[48] = "";
    if (g_unlogged) snprintf(unl, sizeof unl, ", %u changes not logged", g_unlogged);
    if (o->shape == SPLIT_SHAPE_NONE) {
        LOG("[split] frame %llu (%s): shape none (%s); %d targets, %d passes; held %llu frames, %u flips in the last %llu frames "
            "(A %u, B %u, none %u)%s\n", (unsigned long long)frame, why, split_none_name(o->why_none), g_nt, g_np,
            (unsigned long long)g_held, g_flips, (unsigned long long)(g_nframe % 300 ? g_nframe % 300 : 300), g_shapes[1],
            g_shapes[2], g_shapes[0], unl);
        return;
    }
    LOG("[split] frame %llu (%s): shape %s; UI base %ux%u fmt %#x%s; chain %d: %s; U draws %u composite, %u scene, %u UI; "
        "scene depth %ux%u (%u draws); marker %016llx (fs %016llx); held %llu frames, %u flips in the last %llu frames "
        "(A %u, B %u, none %u)%s; classes: UI %u targets%s%.1f MB at s_ui %.2f (now %.1f MB), scene %u targets %.1f MB at s %.2f; "
        "%d targets, %d passes\n",
        (unsigned long long)frame, why, shape_name(o->shape), u ? u->w : 0, u ? u->h : 0, u ? u->fmt : 0,
        o->ui_base == o->chain[0] ? " (presented)" : "", o->nchain, chain, o->u_comp, o->u_scene, o->u_ui, sd ? sd->w : 0,
        sd ? sd->h : 0, o->scene_depth_draws, (unsigned long long)o->marker, (unsigned long long)o->marker_fs,
        (unsigned long long)g_held, g_flips, (unsigned long long)(g_nframe % 300 ? g_nframe % 300 : 300), g_shapes[1],
        g_shapes[2], g_shapes[0], unl, o->n_ui, by_size ? " (some by size) " : " ", ui_at * mb, s_ui, ui_now * mb, o->n_scene,
        sc_now * mb, s, g_nt, g_np);
}

// (GFXHOST_UI_TARGETS=auto, split_frame_end) a held shape A answer: its chain's colour targets of the presented size join
// the UI image group (textures.c renderer_ui_auto_add; their images are made again at their next use: vk_tex_ui_mark).
// The answer is told by the chain's identities (a new presented memory joins too), the hold by g_held (recorded frames).
// Shape B (scene and UI in one target: making it the window's size would draw the scene there) and none: nothing joins.
static void split_auto(const SplitOut *o, uint64_t frame) {
    uint64_t k = 0xcbf29ce484222325ull;   // (FNV-1a over the chain's identities)
    for (int c = 0; c < o->nchain; c++) k = (k ^ g_t[o->chain[c]].id) * 0x100000001b3ull;
    if (o->shape != SPLIT_SHAPE_A || !o->nchain || o->chain[0] < 0 || k == g_auto_key) {
        if (o->shape == SPLIT_SHAPE_B && g_held == SPLIT_AUTO_HOLD) {
            static int nlog;
            if (nlog++ < 4)
                LOG("[split] UI images (auto): frame %llu: shape B (the scene and the UI share one target): nothing joins\n",
                    (unsigned long long)frame);
        }
        if (g_auto_key && !g_split_log && !g_split_crop) g_split_rec = 0;   // (the next frames: sampled again)
        return;
    }
    if (g_held < (g_auto_key ? SPLIT_AUTO_HOLD2 : SPLIT_AUTO_HOLD)) return;   // (recorded frames go on until it held)
    const SplitTarget *p0 = &g_t[o->chain[0]];
    int joined = 0, marked = 0;
    for (int c = 0; c < o->nchain; c++) {
        int i = o->chain[c];
        const SplitTarget *t = &g_t[i];
        if (t->depth) continue;
        if (t->w != p0->w || t->h != p0->h) {   // (one scale for the group: the presented size's)
            LOG("[split] UI images (auto): chain target %ux%u fmt %#x is not the presented size %ux%u: not joined\n", t->w, t->h,
                t->fmt, p0->w, p0->h);
            continue;
        }
        bool in = renderer_ui_auto_add(t->id ^ ((uint64_t)t->fmt << 48), t->fmt, t->w, t->h, g_ttype[i], g_tsamples[i], p0->w, p0->h);
        joined += in;
        if (in || renderer_ui_auto_has(t->id ^ ((uint64_t)t->fmt << 48), t->fmt, t->w, t->h)) marked += vk_tex_ui_mark(g_b[i]);
    }
    LOG("[split] UI images (auto): frame %llu: chain of %d (presented %ux%u fmt %#x) held %llu recorded frames: %d joined, %d images "
        "made again at their next use\n", (unsigned long long)frame, o->nchain, p0->w, p0->h, p0->fmt, (unsigned long long)g_held,
        joined, marked);
    g_auto_key = k;
    if (!g_split_log && !g_split_crop) g_split_rec = 0;   // (from the next frame: 1 in SPLIT_AUTO_EVERY recorded)
}

// backend_present_now (device.c), once a frame that is not a repeat: the answer for the frame, the log, a new table
void split_frame_end(NvnTexture *presented, uint64_t frame) {
    if (!g_split_rec) {   // (auto alone, a chain joined: a frame not recorded)
        g_split_rec = ++g_auto_frames % SPLIT_AUTO_EVERY == 0;
        return;
    }
    int pi = g_over ? -1 : tgt_index(presented);
    SplitIn in = {.t = g_t, .nt = g_nt, .p = g_p, .np = g_np, .presented = pi, .overflow = g_over};
    static int ui_lines = -1;
    if (ui_lines < 0) {
        const char *e = gfxhost__getenv("GFXHOST_UI_LINES");
        ui_lines = e && *e ? atoi(e) : 1080;
        if (ui_lines < 100) ui_lines = 1080;
    }
    in.ui_lines = (uint32_t)ui_lines;
    SplitOut o;
    split_rule(&in, &o);
    g_nframe++;
    bool changed = o.key != g_key;
    if (changed) {
        if (g_nframe > 1) g_flips++;
        g_key = o.key;
        g_held = 0;
    }
    g_held++;
    g_shapes[o.shape]++;
    // (the aspect crop) the scene class for the next frame's draws, and the doubt rule: crop only on a held shape A
    // answer (shape B's marker transform is not built: such frames stay fit), else fit (k 1) for the frame
    for (int i = 0; i < g_nt; i++)
        if (o.cls[i] == SPLIT_CLASS_SCENE) g_b[i]->split_scene_tag = g_tag;
    for (int k = 0; k < o.nchain; k++)
        if (o.chain[k] >= 0 && o.chain[k] < g_nt) g_b[o.chain[k]]->split_chain_tag = g_tag;
    g_split_prev_tag = g_tag;
    g_split_crop_ok = o.shape == SPLIT_SHAPE_A && g_held >= SPLIT_CROP_HOLD;
    if (g_split_auto) split_auto(&o, frame);
    if (!g_split_log) {
        g_nt = g_np = 0;
        g_over = false;
        if (!++g_tag) g_tag = 1;
        return;
    }
    if (changed) {
        if (g_logged < 16) log_line(&o, frame, "change"), g_logged++;
        else g_unlogged++;
    }
    if (g_nframe % 300 == 0) {
        log_line(&o, frame, "300 frames");
        g_flips = g_logged = g_unlogged = 0;
        memset(g_shapes, 0, sizeof g_shapes);
    }
    g_nt = g_np = 0;
    g_over = false;
    if (!++g_tag) g_tag = 1;
}
