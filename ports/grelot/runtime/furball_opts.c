// Fur Ball game option read in the game's projection set: the field of view, a hook row of the values table
// (runtime/values.tsv, NxgluePort.values; the library holds the rows: ini [game], the menu). The Wii U movement switch
// and the 360-degree stick are write rows there (the library writes them each game tick and puts the game's values
// back when switched off; the stick row checks first that the two snap angles hold the game's).
//
// Design after 3dnew-world (MIT, gminustwo/3dnew-world 59509dcb: runtime/hle/smooth.c step_options, game.c
// rt_projection_aspect), reimplemented from the description, no code copied. The sites were found again in our 1.2.0
// main from our own dump (no symbol table: offsets into the main of build 891687f016a18f17 only; names are ours).
//  - field of view: the game cameras (3D World's two, Bowser's Fury's one) hand their projection to its set each frame
//    (near s0, far s1, vertical field of view s2, aspect s3). The set's first instruction calls furball_proj_set
//    (tools/game_patches.tsv: the cameras call it with a direct BL, which an hle_override never sees); calls from the
//    cameras (by their return address) get s2 times the row; every other caller keeps its own.
// SPDX-License-Identifier: MIT
#include <string.h>

#include "rt.h"
#include "nxglue_cheats.h"
#include "furball.h"

static const uint32_t k_cam_lr[] = {0x9022d0, 0x9023a4, 0x99e97c};  // 3D World's cameras (2), Bowser's Fury's (1)

static int32_t g_h_fov = -2;   // value handle (-2: not looked up yet, -1: no row)

// the set's first instruction (game_patches.tsv): x30 = the caller's return address, v2 = its vertical field of view
void furball_proj_set(Cpu *c) {
    { const NxrtBuildId *b = nxrt_build(); if (!b || b->tag != GAME_FURBALL) return; }
    if (g_h_fov == -2) g_h_fov = nxrt_cheat_handle("field_of_view");
    int32_t pct = g_h_fov >= 0 ? nxrt_cheat_get(g_h_fov) : 0;
    if (pct == 100 || pct <= 0) return;   // (0: the row is gated off)
    uint64_t lr = c->x[30];
    float k = (float)pct / 100.0f;
    for (unsigned i = 0; i < sizeof k_cam_lr / sizeof k_cam_lr[0]; i++) {
        if (lr != MAIN_BASE + k_cam_lr[i]) continue;
        uint32_t b = (uint32_t)c->v[2];
        float fov;
        memcpy(&fov, &b, 4);
        float lo = fov < 3.2f ? 0.1f : 5.0f, hi = fov < 3.2f ? 2.6f : 150.0f;   // (radians, or degrees)
        fov *= k;
        fov = fov < lo ? lo : fov > hi ? hi : fov;
        memcpy(&b, &fov, 4);
        c->v[2] = b;   // (a scalar write: the rest of the register cleared, as the game's own fmov would)
        break;
    }
}
