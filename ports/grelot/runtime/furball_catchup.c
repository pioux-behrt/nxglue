// Fur Ball catch-up (owner 12-02 "game speed right below 60 fps"): the game steps its world once per frame at a fixed
// 1/60 s (census: class FIXED, VERIFIED), so a frame that took 25 ms played in slow motion. The library's catch-up
// driver (core/rt nxglue_rt_hooks.h nxrt_catchup_install, shape catchup) runs the world step gfxhost_catchup_steps()
// times per drawn frame, so game time follows the wall clock at 30, 40, 45 fps; at a steady 60 it is one step. Knob
// FURBALL_CATCHUP = off | on | <max steps> (the library's; the tick is the world step, runtime/hooks.tsv); off conditions (render skip, frame skip, bench uncap) are
// the library's.
// Game-unique here: extra steps run only inside one scene (none across a scene change, none while no scene is alive:
// active), and each extra step runs the controllers' update again first with the arguments the game gave it this loop
// (same pad state: a press is one "pressed" edge, not one per step: before_extra).
// The 1.2.0 main has no symbol table: the sites are offsets into the main of build 891687f016a18f17 only; names are ours.
// SPDX-License-Identifier: MIT
#include <string.h>

#include "nxglue_port.h"
#include "furball.h"
#include "nxglue_rt_hooks.h"

#define U64(a) (*(uint64_t *)(uintptr_t)(a))
#define U8(a) (*(uint8_t *)(uintptr_t)(a))
#define FRAME_BODY 0x96bd30   // the frame body (calc + draw of one loop; the world step runs inside it)
#define CTRL_CALC 0x735e30    // the controller manager's per-frame update

static GuestFn g_ctrl;               // the game's controllers update
static uint64_t g_ctrl_x[8];         // its arguments this loop
static bool g_have_ctrl;
static bool g_first;                 // a loop started: the next active() call is its first step
static uint64_t g_scene;             // the scene the loop's first step ran in

// game system +0x10 sequence, +0x78 scene (+0x80 alive)
static uint64_t gs_scene(uint64_t gs) {
    uint64_t seq = gs ? U64(gs + 0x10) : 0, scene = seq ? U64(seq + 0x78) : 0;
    return scene && U8(scene + 0x80) ? scene : 0;
}

static void cu_frame(Cpu *c, GuestFn orig, void *ctx) {   // a new loop
    (void)ctx;
    g_have_ctrl = false, g_first = true;
    orig(c);
}

static void cu_ctrl(Cpu *c) {   // capture the controllers' arguments once per loop, then the game's update
    memcpy(g_ctrl_x, c->x, sizeof g_ctrl_x);
    g_have_ctrl = true;
    g_ctrl(c);
}

// asked at the loop's first step and again before each extra step, with the world step's arguments (x0 = the game
// system): active while a scene is alive; an extra step only while it is still the first step's scene (else "cut")
bool furball_cu_active(void *cpu) {
    Cpu *c = cpu;
    uint64_t scene = gs_scene(c->x[0]);
    if (g_first) g_first = false, g_scene = scene;
    return scene && scene == g_scene;
}

void furball_cu_before_extra(void *cpu, uint32_t k) {   // the controllers' update again, same arguments
    Cpu *c = cpu;
    (void)k;
    if (g_have_ctrl) nxrt_guest_call(c, MAIN_BASE + CTRL_CALC, 8, g_ctrl_x);
}

static const NxrtHookSite k_sites[] = {
    {.build_tag = GAME_FURBALL, .offset = FRAME_BODY, .expect = {0xa9be4ff4u, 0xa9017bfdu}, .nexpect = 2,
     .hook = cu_frame, .name = "frame body"},
    {.build_tag = GAME_FURBALL, .offset = CTRL_CALC, .expect = {0xf81c0ff7u, 0xa90157f6u}, .nexpect = 2,
     .fn = cu_ctrl, .orig = &g_ctrl, .name = "controllers"},
};

void furball_loop_boot(void) {   // (port.c on_boot, kernel ready: after the library put the tick row in)
    static bool sites;
    g_have_ctrl = false, g_first = false, g_scene = 0;
    if (!sites) sites = nxrt_hook_sites(k_sites, 2, "catchup-loop") == 2;
    if (!sites) LOG("[catchup] loop sites missing: never an extra tick (active() stays false)\n");
}
