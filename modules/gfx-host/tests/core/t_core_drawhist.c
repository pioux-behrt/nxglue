// The draw history (src/nvn/drawhist.c, drawhist.h): off by default and then
// nothing is kept; draw keys with ordinals (a repeated draw, a changed draw order); the content store (a block bound
// to many draws is kept once); matched / moved / same; last frame's bytes of a matched draw's block and the shared
// fallback for an unmatched one; the cut heuristic (unmatched share, a jump of the most shared block) and its mark on
// the frame record; the key mask; two frames only. Made-up draws; no GPU.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "host.h"
#include "fg.h"
#include "drawhist.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static uint64_t T = 1000;
static uint64_t f_now(void *ctx) { (void)ctx; return T += 10; }
static const char *set_on, *set_key, *set_cut;
static const char *f_setting(void *ctx, const char *k) {
    (void)ctx;
    if (!strcmp(k, "NXGLUE_DEBUG_TRACE:drawhist")) return set_on;
    if (!strcmp(k, "NXGLUE_DEBUG_TRACE:drawhist_key")) return set_key;
    if (!strcmp(k, "NXGLUE_DEBUG_TRACE:drawhist_cut")) return set_cut;
    if (!strcmp(k, "NXGLUE_DEBUG_LOG:drawhist_log")) return "0";
    return NULL;
}

static float cam[64], obj1[16], obj2[16], obj3[16];
static GfxhostDhDraw mk(uint64_t vs, uint32_t first, uint32_t count, bool scene) {
    GfxhostDhDraw d = {0};
    d.vs = vs, d.vs_hash = vs * 7, d.vbuf = 0x1000 * vs, d.vbuf_size = 0x400;
    d.args[0] = 4, d.args[1] = first, d.args[2] = count;
    d.scene = scene;
    return d;
}
static int draw2(uint64_t vs, uint32_t first, const float *o) {   // a draw with the camera (slot 3) and an object block (slot 4)
    GfxhostDhDraw d = mk(vs, first, 36, true);
    GfxhostDhBlock b[2] = {{3, sizeof cam, cam}, {4, 64, o}};
    return gfxhost__dh_draw(&d, b, 2);
}

int main(void) {
    gfxhost__host.now_ns = f_now, gfxhost__host.setting = f_setting;
    for (int i = 0; i < 64; i++) cam[i] = 1.0f + i;
    for (int i = 0; i < 16; i++) obj1[i] = (float)i, obj2[i] = 100.0f + i, obj3[i] = 200.0f + i;

    // off (the default): nothing kept, nothing matched, frame_end does nothing
    CHECK(!gfxhost__dh_enabled() && gfxhost__dh_level() == 0);
    CHECK(draw2(1, 0, obj1) == GFXHOST_DH_NEW);
    gfxhost__dh_frame_end(1);
    CHECK(gfxhost__dh_last()->frame == 0 && gfxhost__dh_last()->draws == 0);
    CHECK(gfxhost__dh_prev(4, NULL) == NULL);

    // on
    set_on = "1";
    gfxhost__dh_reset();
    CHECK(gfxhost__dh_enabled() && gfxhost__dh_level() == 1);
    // frame 1: A, B, B again (the same arguments: ordinal 1)
    CHECK(draw2(1, 0, obj1) == GFXHOST_DH_NEW);
    CHECK(draw2(1, 36, obj2) == GFXHOST_DH_NEW);
    CHECK(draw2(1, 36, obj2) == GFXHOST_DH_NEW);
    gfxhost__dh_frame_end(1);
    const GfxhostDhStats *s = gfxhost__dh_last();
    CHECK(s->frame == 1 && s->draws == 3 && s->scene_draws == 3 && s->matched == 0 && s->blocks == 6);
    CHECK(s->unique_blocks == 3 && s->store_bytes == sizeof cam + 64 + 64);   // the camera once, obj2 once
    CHECK(!s->cut && s->mem_bytes > s->store_bytes);

    // frame 2: A moved (obj1 changed), the two B the same
    obj1[3] += 0.5f;
    CHECK(draw2(1, 0, obj1) == GFXHOST_DH_MOVED);
    uint32_t len = 0;
    const float *pv = gfxhost__dh_prev(4, &len);   // last frame's block of A
    CHECK(pv && len == 64 && pv[3] == 3.0f);
    pv = gfxhost__dh_prev(3, &len);
    CHECK(pv && len == sizeof cam && pv[0] == 1.0f);
    CHECK(gfxhost__dh_prev(5, &len) == NULL);   // (not bound)
    CHECK(draw2(1, 36, obj2) == GFXHOST_DH_SAME);
    CHECK(draw2(1, 36, obj2) == GFXHOST_DH_SAME);
    CHECK(draw2(2, 0, obj3) == GFXHOST_DH_NEW);   // a new draw: no match, the shared fallback for the camera slot
    CHECK(gfxhost__dh_prev(3, &len) == NULL);
    const float *sh = gfxhost__dh_prev_shared(3, sizeof cam);
    CHECK(sh && sh[1] == 2.0f);
    CHECK(gfxhost__dh_prev_shared(3, 16) == NULL);   // (another length: not that block)
    gfxhost__dh_frame_end(2);
    s = gfxhost__dh_last();
    CHECK(s->draws == 4 && s->matched == 3 && s->same == 2 && !s->cut);
    CHECK(s->jump == 0.0f || s->jump == -1.0f);   // (the camera block unchanged; under 8 uses it is not "shared")

    // frame 3: the order changes (B, A, B): keys and ordinals still match; frame 1's blocks are gone
    CHECK(draw2(1, 36, obj2) == GFXHOST_DH_SAME);
    CHECK(draw2(1, 0, obj1) == GFXHOST_DH_SAME);
    pv = gfxhost__dh_prev(4, &len);
    CHECK(pv && pv[3] == 3.5f);   // frame 2's bytes, not frame 1's
    CHECK(draw2(1, 36, obj2) == GFXHOST_DH_SAME);
    gfxhost__dh_frame_end(3);
    CHECK(gfxhost__dh_last()->matched == 3);

    // the content store: 2,000 draws on one camera block keep it once
    for (uint32_t i = 0; i < 2000; i++) { GfxhostDhDraw d = mk(3, i * 3, 3, true); GfxhostDhBlock b = {3, sizeof cam, cam}; gfxhost__dh_draw(&d, &b, 1); }
    gfxhost__dh_frame_end(4);
    s = gfxhost__dh_last();
    CHECK(s->draws == 2000 && s->unique_blocks == 1 && s->store_bytes == sizeof cam && s->blocks == 2000);
    CHECK(!s->cut);   // (the previous frame had 3 draws: under the 16 the share needs)

    // a jump of the shared block (2,000 uses) is a cut; a small change is not
    gfxhost__fg_record()->flags = 0;
    for (int i = 0; i < 64; i++) cam[i] *= 1.01f;
    for (uint32_t i = 0; i < 2000; i++) { GfxhostDhDraw d = mk(3, i * 3, 3, true); GfxhostDhBlock b = {3, sizeof cam, cam}; gfxhost__dh_draw(&d, &b, 1); }
    gfxhost__dh_frame_end(5);
    s = gfxhost__dh_last();
    CHECK(s->matched == 2000 && s->same == 0 && s->jump > 0.005f && s->jump < 0.02f && !s->cut);
    CHECK(!(gfxhost__fg_record()->flags & GFXHOST_FG_CUT));
    for (int i = 0; i < 64; i++) cam[i] = -cam[i] * 3;
    for (uint32_t i = 0; i < 2000; i++) { GfxhostDhDraw d = mk(3, i * 3, 3, true); GfxhostDhBlock b = {3, sizeof cam, cam}; gfxhost__dh_draw(&d, &b, 1); }
    gfxhost__dh_frame_end(6);
    s = gfxhost__dh_last();
    CHECK(s->matched == 2000 && s->jump > 3.0f && s->cut);
    CHECK(gfxhost__fg_record()->flags & GFXHOST_FG_CUT);

    // more than half the scene draws unmatched is a cut (the default 50 %); NXGLUE_DEBUG_TRACE=drawhist_cut moves it
    gfxhost__fg_record()->flags = 0;
    for (uint32_t i = 0; i < 40; i++) { GfxhostDhDraw d = mk(5, i, 3, true); gfxhost__dh_draw(&d, NULL, 0); }
    gfxhost__dh_frame_end(7);
    CHECK(gfxhost__dh_last()->cut && gfxhost__dh_last()->matched == 0);   // (frame 6 had other draws)
    gfxhost__fg_record()->flags = 0;
    for (uint32_t i = 0; i < 40; i++) { GfxhostDhDraw d = mk(i < 20 ? 5 : 6, i, 3, true); gfxhost__dh_draw(&d, NULL, 0); }
    gfxhost__dh_frame_end(8);
    CHECK(gfxhost__dh_last()->matched == 20 && !gfxhost__dh_last()->cut);   // (half unmatched: not more than half)
    CHECK(!(gfxhost__fg_record()->flags & GFXHOST_FG_CUT));
    set_cut = "25";
    gfxhost__dh_reset();
    for (int f = 0; f < 2; f++) {
        for (uint32_t i = 0; i < 40; i++) { GfxhostDhDraw d = mk(f == 0 || i < 20 ? 5 : 6, i, 3, true); gfxhost__dh_draw(&d, NULL, 0); }
        gfxhost__dh_frame_end(9 + (uint64_t)f);
    }
    CHECK(gfxhost__dh_last()->matched == 20 && gfxhost__dh_last()->cut);
    set_cut = NULL;

    // draws without a depth target (a 2D screen) never count for the unmatched share: all new, no cut
    gfxhost__fg_record()->flags = 0;
    for (int f = 0; f < 2; f++) {
        for (uint32_t i = 0; i < 58; i++) { GfxhostDhDraw d = mk(f ? 70 + i : 7, i, 3, i < 4); gfxhost__dh_draw(&d, NULL, 0); }
        gfxhost__dh_frame_end(20 + (uint64_t)f);
    }
    CHECK(gfxhost__dh_last()->matched == 0 && !gfxhost__dh_last()->cut && !(gfxhost__fg_record()->flags & GFXHOST_FG_CUT));

    // the key mask: program only (4): draws with other arguments match by their ordinal
    set_key = "4";
    gfxhost__dh_reset();
    CHECK(draw2(1, 0, obj1) == GFXHOST_DH_NEW);
    gfxhost__dh_frame_end(1);
    CHECK(draw2(1, 999, obj1) == GFXHOST_DH_SAME);
    gfxhost__dh_frame_end(2);
    set_key = NULL;
    gfxhost__dh_reset();
    CHECK(draw2(1, 0, obj1) == GFXHOST_DH_NEW);
    gfxhost__dh_frame_end(1);
    CHECK(draw2(1, 999, obj1) == GFXHOST_DH_NEW);   // (the default key has the arguments)
    gfxhost__dh_frame_end(2);
    // a block with no data or no length is not kept
    { GfxhostDhDraw d = mk(9, 0, 3, false); GfxhostDhBlock b[2] = {{3, 0, cam}, {4, 64, NULL}}; gfxhost__dh_draw(&d, b, 2); }
    gfxhost__dh_frame_end(3);
    CHECK(gfxhost__dh_last()->blocks == 0 && gfxhost__dh_last()->scene_draws == 0);

    if (fails) { printf("t_core_drawhist: %d FAIL\n", fails); return 1; }
    printf("t_core_drawhist: PASS\n");
    return 0;
}
