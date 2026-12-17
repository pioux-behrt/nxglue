// The scene / UI split's classifier (split_rule.c): the rule as a pure
// function over recorded pass lists. The six frames of the research table 3.2 that had a usable dump (frames A1-A6, see
// the research note), rebuilt from their pass tables as made-up lists (no game data: sizes, formats, counts
// and order only), plus the no-answer cases. No GPU.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "split_rule.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static SplitTarget T[SPLIT_MAX_TARGETS];
static SplitPass P[SPLIT_MAX_PASSES];
static int nt, np;
static void reset(void) { memset(T, 0, sizeof T); memset(P, 0, sizeof P); nt = np = 0; }
static int tgt(uint32_t w, uint32_t h, uint32_t fmt, int why) {
    T[nt] = (SplitTarget){.id = 0x1000u * (nt + 1), .w = w, .h = h, .fmt = fmt, .bpp = 4, .why = (uint8_t)why};
    return nt++;
}
static int dep(uint32_t w, uint32_t h) {
    T[nt] = (SplitTarget){.id = 0x1000u * (nt + 1), .w = w, .h = h, .fmt = 0x47, .bpp = 4, .depth = 1};
    return nt++;
}
// one draw into colour target t with depth d (-1: none); kind: 'z' depth-tested, 'c' composite of src, 'm' mixed, 'u' UI
static void draw(int t, int d, char kind, int src, uint64_t fs) {
    uint16_t dd = d < 0 ? SPLIT_NO : (uint16_t)d;
    SplitPass *p = np ? &P[np - 1] : NULL;
    if (!p || p->copy || p->tgt != t || p->depth != dd) {
        p = &P[np++];
        *p = (SplitPass){.tgt = (uint16_t)t, .depth = dd, .src = SPLIT_NO};
    }
    if (!p->draws) p->first_fs = fs;
    p->draws++;
    bool nonui_z = kind != 'u', nonui_nz = kind == 'c' || kind == 'm';
    if (kind == 'z') { p->ztest++; if (!p->comp) p->z_before_comp++; }
    if (kind == 'm') p->mixed++;
    if (kind == 'u') p->ui++;
    if (kind == 'c') {
        p->comp++;
        if (p->src == SPLIT_NO) p->src = (uint16_t)src;
        else if (p->src != src) p->src = SPLIT_MANY;
    }
    if (nonui_z) p->tail_z = 0, p->tail_z_fs = 0;
    else if (!p->tail_z++) p->tail_z_fs = fs;
    if (nonui_nz) p->tail_nz = 0, p->tail_nz_fs = 0;
    else if (!p->tail_nz++) p->tail_nz_fs = fs;
}
static void draws(int n, int t, int d, char kind, int src, uint64_t fs) { for (int i = 0; i < n; i++) draw(t, d, kind, src, fs + i); }
static void copy(int dst, int src) { P[np++] = (SplitPass){.tgt = (uint16_t)dst, .depth = SPLIT_NO, .src = (uint16_t)src, .copy = 1}; }
static SplitOut run(int presented, uint32_t ui_lines) {
    SplitIn in = {.t = T, .nt = nt, .p = P, .np = np, .presented = presented, .ui_lines = ui_lines};
    SplitOut o;
    split_rule(&in, &o);
    return o;
}
// a bloom-style post chain from src: n passes of one full composite each, halving; returns the last target
static int post_chain(int src, int n, uint32_t w, uint32_t h, uint32_t fmt) {
    int last = src;
    for (int i = 0; i < n; i++) {
        w = w > 2 ? w / 2 : 1, h = h > 2 ? h / 2 : 1;
        int t = tgt(w, h, fmt, SPLIT_WHY_SCALABLE);
        draw(t, -1, 'c', last, 0x700 + i);
        last = t;
    }
    return last;
}

int main(void) {
    SplitOut o;

    // case A1: title with a 3D scene: scene 1920x1080 fmt 0x3f with depth, a 24-pass post chain at scene scale,
    // then one pass into the presented 1920x1080 fmt 0x38: a composite of scene + bloom, then 12 UI draws. Shape A.
    reset();
    {
        int s = tgt(1920, 1080, 0x3f, SPLIT_WHY_SCALABLE), d = dep(1920, 1080);
        draws(800, s, d, 'z', -1, 0x100);
        int b = post_chain(s, 24, 1920, 1080, 0x3f);
        int pr = tgt(1920, 1080, 0x38, SPLIT_WHY_SCALABLE);
        draw(pr, -1, 'c', s, 0x900);
        draw(pr, -1, 'c', b, 0x901);   // (the composite reads two targets: one pass, src many)
        draws(12, pr, -1, 'u', -1, 0xA00);
        o = run(pr, 1080);
        CHECK(o.shape == SPLIT_SHAPE_A);
        CHECK(o.nchain == 1 && o.ui_base == pr && o.scene_depth == d && o.scene_depth_draws == 800);
        CHECK(o.u_comp == 2 && o.u_scene == 0 && o.u_ui == 12);
        CHECK(o.cls[pr] == SPLIT_CLASS_UI && o.cls[s] == SPLIT_CLASS_SCENE && o.cls[b] == SPLIT_CLASS_SCENE && o.cls[d] == SPLIT_CLASS_NONE);
        CHECK(o.n_ui == 1 && o.n_scene == 25 && o.marker == 0);
    }

    // case A2: intro card: no depth test in the frame; scene 0x3f, an 8-pass post chain, the final pass
    // into the presented 0x38: a composite + one full-screen draw (a fade, samples nothing of this frame). Shape A.
    reset();
    {
        int s = tgt(1920, 1080, 0x3f, SPLIT_WHY_SCALABLE);
        draws(4, s, -1, 'u', -1, 0x100);
        int b = post_chain(s, 8, 1920, 1080, 0x3f);
        int pr = tgt(1920, 1080, 0x38, SPLIT_WHY_SCALABLE);
        draw(pr, -1, 'c', b, 0x900);
        draw(pr, -1, 'u', -1, 0x901);
        o = run(pr, 1080);
        CHECK(o.shape == SPLIT_SHAPE_A && o.ui_base == pr && o.scene_depth == -1 && o.u_comp == 1 && o.u_ui == 1);
        CHECK(o.cls[s] == SPLIT_CLASS_SCENE && o.cls[pr] == SPLIT_CLASS_UI);
    }

    // case A3: 3D scene: scene 0x3f (115 depth-tested draws), post chain, pass 24 composites into a fresh
    // 1920x1080 0x3f, pass 25 draws 18 UI quads into it depth-tested on a separate depth; a copy presents it. Shape A:
    // the UI pass's depth is first used after U's composite, so it is not the scene depth.
    reset();
    {
        int s = tgt(1920, 1080, 0x3f, SPLIT_WHY_SCALABLE), d = dep(1920, 1080);
        draws(115, s, d, 'z', -1, 0x100);
        int b = post_chain(s, 21, 1920, 1080, 0x3f);
        int f = tgt(1920, 1080, 0x3f, SPLIT_WHY_SCALABLE), du = dep(1920, 1080);
        draw(f, -1, 'c', b, 0x900);
        draws(18, f, du, 'z', -1, 0xA00);
        int pr = tgt(1920, 1080, 0x38, SPLIT_WHY_SCALABLE);
        copy(pr, f);
        o = run(pr, 1080);
        CHECK(o.shape == SPLIT_SHAPE_A);
        CHECK(o.nchain == 2 && o.chain[0] == pr && o.chain[1] == f && o.ui_base == f);
        CHECK(o.scene_depth == d && o.u_comp == 1 && o.u_scene == 0 && o.u_ui == 18);
        CHECK(o.cls[f] == SPLIT_CLASS_UI && o.cls[pr] == SPLIT_CLASS_UI && o.cls[s] == SPLIT_CLASS_SCENE && o.n_ui == 2);
    }

    // case A4: gameplay with HUD: the scene at 1408x792 (the game's own size) with its depth, pass 26 upscales it
    // into a 1920x1080 0x3f, pass 27 draws 35 UI quads there depth-tested on a 1920x1080 depth (larger area and more
    // than 16 draws: the area rule picks it; this rule does not). Presented directly. Shape A; size shortcut: none
    // needed (the scene targets are 792 lines, the chain is 1080).
    reset();
    {
        int s = tgt(1408, 792, 0x3f, SPLIT_WHY_SCALABLE), d = dep(1408, 792);
        draws(120, s, d, 'z', -1, 0x100);
        int b = post_chain(s, 4, 1408, 792, 0x3f);
        int f = tgt(1920, 1080, 0x3f, SPLIT_WHY_SCALABLE), du = dep(1920, 1080);
        draw(f, -1, 'c', s, 0x900);
        draws(35, f, du, 'z', -1, 0xA00);
        o = run(f, 1080);
        CHECK(o.shape == SPLIT_SHAPE_A && o.nchain == 1 && o.ui_base == f && o.scene_depth == d && o.scene_depth_draws == 120);
        CHECK(o.u_comp == 1 && o.u_scene == 0 && o.u_ui == 35);
        CHECK(o.cls[f] == SPLIT_CLASS_UI && o.cls[s] == SPLIT_CLASS_SCENE && o.cls[b] == SPLIT_CLASS_SCENE && !o.by_size[s]);
    }

    // case A5: title: scene layers 1600x900 with their depth; a 1920x1080 fmt 0x3d layer with its own 1920x1080
    // depth takes them (composites first, then depth-tested draws at layer size); one copy into the presented image.
    // Shape A, chain = presented + layer; the size shortcut makes a 1080-line scene-class target UI.
    reset();
    {
        int l1 = tgt(1600, 900, 0x3d, SPLIT_WHY_SCALABLE), d = dep(1600, 900);
        draws(60, l1, d, 'z', -1, 0x100);
        int l2 = tgt(1600, 900, 0x3d, SPLIT_WHY_SCALABLE);
        draw(l2, -1, 'c', l1, 0x300);
        int side = tgt(1920, 1080, 0x3d, SPLIT_WHY_SCALABLE);   // (a 1080-line target outside the chain)
        draws(3, side, -1, 'u', -1, 0x400);
        int y = tgt(1920, 1080, 0x3d, SPLIT_WHY_SCALABLE), dy = dep(1920, 1080);
        draw(y, dy, 'c', l1, 0x900);
        draw(y, dy, 'c', l2, 0x901);
        draws(80, y, dy, 'z', -1, 0xA00);   // (more than the scene's 60: draw count alone would pick dy)
        int pr = tgt(1920, 1080, 0x3d, SPLIT_WHY_SCALABLE);
        copy(pr, y);
        o = run(pr, 1080);
        CHECK(o.shape == SPLIT_SHAPE_A && o.nchain == 2 && o.ui_base == y && o.scene_depth == d);
        CHECK(o.u_comp == 2 && o.u_scene == 0 && o.u_ui == 80);
        CHECK(o.cls[l1] == SPLIT_CLASS_SCENE && o.cls[l2] == SPLIT_CLASS_SCENE && o.cls[y] == SPLIT_CLASS_UI);
        CHECK(o.cls[side] == SPLIT_CLASS_UI && o.by_size[side] && !o.by_size[y]);
    }

    // case A6: title with a 3D scene: scene geometry straight into the presented RGBA8, a post composite
    // into the same target with the scene depth still bound, then one pass of 2 blended UI draws with another depth.
    // Shape B; the marker: the UI pass's first fragment shader, the depth binding leaving the scene depth.
    reset();
    {
        int pr = tgt(1920, 1080, 0x25, SPLIT_WHY_SCALABLE), d = dep(1920, 1080);
        int bl = tgt(480, 270, 0x25, SPLIT_WHY_SCALABLE);
        draws(5, bl, -1, 'u', -1, 0x50);   // (a small target drawn first; the composite reads it)
        draws(100, pr, d, 'z', -1, 0x100);
        draw(pr, d, 'c', bl, 0x900);
        int du = dep(1920, 1080);
        draws(2, pr, du, 'z', -1, 0xBEEF);
        o = run(pr, 1080);
        CHECK(o.shape == SPLIT_SHAPE_B && o.ui_base == pr && o.scene_depth == d);
        CHECK(o.u_scene == 100 && o.u_comp == 1 && o.u_ui == 2);
        CHECK(o.marker_pass == 1 && o.marker_fs == 0xBEEF && o.marker != 0);
        SplitOut o2 = o;
        // the same frame with the UI draws in the scene pass (no depth change): another marker, same shape
        P[2].depth = (uint16_t)d;   // (now merged by hand: pass 2 keeps its own record but on the scene depth)
        P[2].ztest = 0, P[2].ui = 2, P[2].tail_z = P[2].tail_nz = 0;
        o = run(pr, 1080);
        CHECK(o.shape == SPLIT_SHAPE_B && o.marker_fs == 0xBEEF && o.marker != o2.marker && o.key != o2.key);
        // UI draws in the scene pass's own tail: marker from the tail
        reset();
        pr = tgt(1920, 1080, 0x25, SPLIT_WHY_SCALABLE), d = dep(1920, 1080);
        draws(50, pr, d, 'z', -1, 0x100);
        draws(3, pr, d, 'u', -1, 0xCAFE);
        o = run(pr, 1080);
        CHECK(o.shape == SPLIT_SHAPE_B && o.marker_pass == 0 && o.marker_fs == 0xCAFE && o.u_scene == 50 && o.u_ui == 3);
    }

    // a mixed draw (samples a frame target, not full, no depth test) in U counts as scene (the bias)
    reset();
    {
        int s = tgt(1920, 1080, 0x3f, SPLIT_WHY_SCALABLE), d = dep(1920, 1080);
        draws(40, s, d, 'z', -1, 0x100);
        int pr = tgt(1920, 1080, 0x38, SPLIT_WHY_SCALABLE);
        draw(pr, -1, 'c', s, 0x900);
        draw(pr, -1, 'm', -1, 0x901);
        draws(4, pr, -1, 'u', -1, 0xA00);
        o = run(pr, 1080);
        CHECK(o.shape == SPLIT_SHAPE_B && o.u_scene == 1 && o.marker_fs == 0xA00);
    }

    // case B1: static title menu: a UI layer of 11 draws, one copy into the presented image: no scene
    reset();
    {
        int l = tgt(1920, 1080, 0x3d, SPLIT_WHY_FLAG);
        draws(11, l, -1, 'u', -1, 0x100);
        int pr = tgt(1920, 1080, 0x38, SPLIT_WHY_FLAG);
        copy(pr, l);
        o = run(pr, 1080);
        CHECK(o.shape == SPLIT_SHAPE_NONE && o.why_none == SPLIT_NONE_NO_SCENE && o.key != 0);
        SplitOut n = o;
        o = run(-1, 1080);
        CHECK(o.shape == SPLIT_SHAPE_NONE && o.why_none == SPLIT_NONE_NO_PRESENT && o.key != n.key);
        SplitIn in = {.t = T, .nt = nt, .p = P, .np = np, .presented = pr, .overflow = true};
        split_rule(&in, &o);
        CHECK(o.why_none == SPLIT_NONE_OVERFLOW);
        np = 0;
        o = run(pr, 1080);
        CHECK(o.why_none == SPLIT_NONE_NO_DRAWS);
    }

    // a chain of copies: presented <- copy of A <- A is a pure composite of B (same size) <- B holds composite + UI
    reset();
    {
        int s = tgt(1280, 720, 0x3f, SPLIT_WHY_SCALABLE), d = dep(1280, 720);
        draws(30, s, d, 'z', -1, 0x100);
        int b = tgt(1920, 1080, 0x38, SPLIT_WHY_SCALABLE);
        draw(b, -1, 'c', s, 0x900);
        draws(6, b, -1, 'u', -1, 0xA00);
        int a = tgt(1920, 1080, 0x38, SPLIT_WHY_SCALABLE);
        draw(a, -1, 'c', b, 0xB00);
        int pr = tgt(1920, 1080, 0x38, SPLIT_WHY_SCALABLE);
        copy(pr, a);
        o = run(pr, 1080);
        CHECK(o.shape == SPLIT_SHAPE_A && o.nchain == 3 && o.ui_base == b && o.u_ui == 6 && o.n_ui == 3);
        // a copy from a different size is not pure: the chain stops at the presented image
        T[a].w = 1280, T[a].h = 720;
        o = run(pr, 1080);
        CHECK(o.nchain == 1 && o.ui_base == pr && o.shape == SPLIT_SHAPE_A);
        // the same answer twice has the same key
        SplitOut o1 = run(pr, 1080);
        CHECK(o1.key == o.key);
        // the next frame presents from the other swap image (other ids, same sizes and formats): the same key
        for (int i = 0; i < nt; i++) T[i].id ^= 0x5A5A0000u;
        o1 = run(pr, 1080);
        CHECK(o1.key == o.key);
        // a different chain format is a different answer
        T[pr].fmt = 0x25;
        o1 = run(pr, 1080);
        CHECK(o1.key != o.key);
    }

    printf("%s t_core_split: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails ? 1 : 0;
}
