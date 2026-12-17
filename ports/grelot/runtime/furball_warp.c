// Fur Ball dev warp points: the backend of sys-host's warp front end (syshost_warp.h, docs/WARP.md there; NxgluePort.warp).
// Off unless FURBALL_WARP / FURBALL_ROUTE is set (nothing armed: no hooks are installed).
// No input and no seed save (owner 11-29): from a new (scratch) file every step is the game's own, driven from hooks on
// nerve execute functions (reached by indirect calls, so a dispatch-table hook sees them):
//  picker (3D World / Bowser's Fury): the picker's choice field + its decide-end nerve (FURBALL_WARP_PICK=1: Bowser's Fury);
//  title: the title menu's decide nerve (what A starts) after 30 frames in its wait nerve;
//  character select: player 1's panel, 30 frames in its wait nerve, calls the panel's own choose method with its cursor
//    character (what A reaches; the game's decide-all path calls it the same way);
//  world map: the opening demo plays by itself; 30 frames into the map's play nerve the map's own course enter is called
//    with the target's course point (points are collected from an empty virtual of the point's receiver, which the map
//    calls once per point while it builds; [point+448] = {+16 world id, +20 stage id}); without such a point the first
//    point is entered and the stage start below redirects it.
//  stage start (the sequence's stage nerve, first step): the stage info {world id, stage id, list*} at sequence+0x28 gets
//    the point's ids (a no-op when the map entered the point itself), so the game loads the point with its own data.
// Arrival: the stage scene's play nerve is the control probe (syshost_warp_controllable, once per frame; the library
// holds it 120 frames -> "[warp] arrived <stage> controllable frame=N").
// The 1.2.0 main has no symbol table: all offsets are into the main of build 891687f016a18f17 only (the builds[] gate below:
// another main arms nothing); names are ours, after the role. A point is a raw <world id>:<stage id> or an id of the local
// warp table (<data_root>/warp/warp-table.tsv or FURBALL_WARP_TABLE, made from the user's dump, never committed).
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nxglue_port.h"
#include "gfxhost_camera.h"
#include "furball.h"
#include "nxglue_rt_hooks.h"

#define STAGE_STEP 0x403650
#define SEQ_SELECT_STEP 0x3fda50
#define FIRST_STEP 0x880ab0
#define SET_NERVE 0x880950
#define IS_NERVE 0x880a30
#define STAGE_NAME 0x3fdc50
#define SEQ_STAGE_INFO 0x28
// picker (3D World / Bowser's Fury) scene: select nerve, end nerve; selector [scene+256], cursor [scene+308]
#define NRV_PICK_SELECT 0x138cc80
#define NRV_PICK_END 0x138cc98
// title scene: press-A wait, character select; its menu [scene+280]: wait, decide (what A starts)
#define NRV_TITLE_WAIT 0x138c978
#define NRV_CHARSEL 0x138c9a8
#define NRV_MENU_WAIT 0x12f32f8
#define NRV_MENU_DECIDE 0x12f3310
// character select player panel: a joined panel's wait nerve; the panel's own choose method (panel, character, decide,
// flag; it sets the panel's chosen nerve 0x12ee5b8, what A reaches) and its cursor character query
#define NRV_PANEL_WAIT 0x12ee590
#define PANEL_CHOOSE 0x18ab60
#define PANEL_CURSOR 0x18ab20
// course select state: map scene [state+56] running. Map scene: play nerve (after the opening demo), course enter
// (scene, course point: the map's own entry, what A on a point calls). A course point's receiver (vtable slot 0x83970,
// called once per point when the map is built; receiver+8 = the point, [point+448] = its info {+16 world, +20 course})
#define NRV_MAP_RUN 0x138d460
#define NRV_MAP_PLAY 0x128ea78
#define MAP_COURSE_ENTER 0x95e00
#define POINT_RECV_SLOT 0x83970
// stage scene play nerve
#define NRV_STAGE_PLAY 0x138c398

#define U64(a) (*(uint64_t *)(uintptr_t)(a))
#define I32(a) (*(int32_t *)(uintptr_t)(a))

static uint64_t frame(void) { return gfxhost_present_count(); }
static uint64_t gcall(Cpu *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    const uint64_t a[4] = {a0, a1, a2, a3};
    return nxrt_guest_call(c, MAIN_BASE + fn, 4, a);
}
static bool first_step(Cpu *c, uint64_t owner) { return gcall(c, FIRST_STEP, owner, 0, 0, 0) & 1; }
static bool is_nerve(Cpu *c, uint64_t o, uint64_t n) { return gcall(c, IS_NERVE, o, MAIN_BASE + n, 0, 0) & 1; }
static void set_nerve(Cpu *c, uint64_t o, uint64_t n) { gcall(c, SET_NERVE, o, MAIN_BASE + n, 0, 0); }

static uint64_t g_pick_owner;
static int g_pick_wait, g_pick_done;
static int g_title_wait, g_title_done, g_cs_wait, g_cs_done, g_map_n, g_map_done;
static uint64_t g_cs_frame, g_play_frame;
typedef struct { uint64_t pt; int32_t w, c; } Pt;
static Pt g_pts[256];
static int g_npts;

// one body for every hooked nerve execute function and the two sequence steps (ctx = the hooked main offset)
static void nerve_hook(Cpu *c, GuestFn orig, void *ctx) {
    uint64_t rel = (uint64_t)(uintptr_t)ctx, nrv = c->x[0], keeper = c->x[1], owner = keeper ? U64(keeper) : 0;
    if (rel == STAGE_STEP && owner && first_step(c, owner)) {
        uint64_t info = U64(owner + SEQ_STAGE_INFO);
        const SyshostWarpPoint *p = syshost_warp_due();
        if (p && info) {
            int32_t *ids = (int32_t *)(uintptr_t)info;
            char how[96];
            snprintf(how, sizeof how, "stage start redirected (was %d:%d)", ids[0], ids[1]);
            ids[0] = p->a, ids[1] = p->b;
            syshost_warp_requested(p, how);
        } else if (p) syshost_warp_failed(p, "stage start without a stage info");
        if (info) {
            const char *nm = (const char *)(uintptr_t)gcall(c, STAGE_NAME, info, 0, 0, 0);
            syshost_warp_scene_started(nm ? nm : "?");
        }
    } else if (rel == SEQ_SELECT_STEP && owner && first_step(c, owner))
        syshost_warp_scene_started("CourseSelect (world map)");
    orig(c);
    uint64_t nr = nrv - MAIN_BASE;
    if (nr == NRV_TITLE_WAIT && owner && !g_title_done && syshost_warp_due()) {
        uint64_t menu = U64(owner + 280);
        if (menu && is_nerve(c, menu, NRV_MENU_WAIT) && ++g_title_wait >= 30) {
            set_nerve(c, menu, NRV_MENU_DECIDE);
            g_title_done = 1;
            LOG("[warp] title: decided with no input (the title menu's decide nerve; file %d) frame=%llu\n", I32(menu + 348),
                (unsigned long long)frame());
        }
    } else if (nr == NRV_CHARSEL && owner) {
        g_cs_frame = frame();  // the title scene is in its character select
    } else if (nr == NRV_PANEL_WAIT && owner && !g_cs_done && g_cs_frame + 2 >= frame() && syshost_warp_due()) {
        // a joined player's panel waiting for its choice (only player 1 has joined in a no-input run)
        if (++g_cs_wait >= 30) {
            uint32_t ch = (uint32_t)gcall(c, PANEL_CURSOR, owner, 0, 0, 0);
            uint32_t ok = (uint32_t)gcall(c, PANEL_CHOOSE, owner, ch, 1, 0) & 1;
            g_cs_done = 1;
            LOG("[warp] character select: player 1 chose character %u with no input (the panel's choose method, rc %u) "
                "frame=%llu\n", ch, ok, (unsigned long long)frame());
        }
    } else if (nr == NRV_MAP_RUN && owner && !g_map_done && syshost_warp_due()) {
        uint64_t sc = U64(owner + 56);
        const SyshostWarpPoint *p = syshost_warp_due();
        if (sc && is_nerve(c, sc, NRV_MAP_PLAY) && ++g_map_n >= 30) {
            // enter the point's own course when the map has it; else the first point (the course the new save stands
            // on), and the stage start above redirects it
            const Pt *t = NULL, *first = NULL;
            for (int i = 0; i < g_npts; i++) {
                if (g_pts[i].w == p->a && g_pts[i].c == p->b) t = &g_pts[i];
                if (!first || g_pts[i].w < first->w || (g_pts[i].w == first->w && g_pts[i].c < first->c)) first = &g_pts[i];
            }
            if (!t) t = first;
            g_map_done = 1;
            if (!t) { syshost_warp_failed(p, "world map has no course point"); return; }
            LOG("[warp] map: course enter %d:%d (the map's own course enter; %d points) frame=%llu\n", t->w, t->c, g_npts,
                (unsigned long long)frame());
            gcall(c, MAP_COURSE_ENTER, sc, t->pt, 0, 0);
        }
    } else if (nr == NRV_STAGE_PLAY) {
        uint64_t f = frame();
        if (f != g_play_frame) g_play_frame = f, syshost_warp_controllable(true);   // (the control probe, once a frame)
    }
    if (nrv == MAIN_BASE + NRV_PICK_SELECT && owner && !g_pick_owner) g_pick_owner = owner;
    if (nrv == MAIN_BASE + NRV_PICK_SELECT && owner && !g_pick_done && syshost_warp_due()) {
        if (owner != g_pick_owner) g_pick_owner = owner, g_pick_wait = 0;
        if (++g_pick_wait >= 60) {
            const char *e = nxglue_port_env("WARP_PICK");
            int pick = e ? atoi(e) : 0;
            I32(owner + 248) = pick ? 2 : 1;  // (the picker's choice field: 1 = 3D World, 2 = Bowser's Fury)
            set_nerve(c, owner, NRV_PICK_END);
            g_pick_done = 1;
            LOG("[warp] picker: entry %d decided with no input (the picker's decide-end nerve) frame=%llu\n", pick,
                (unsigned long long)frame());
        }
    }
}

// course point receiver slot (an empty virtual the map calls once per point while it builds): collect the points
static bool gaddr(uint64_t a) { return a >= 0x1000000ull && !(a & 7); }
static void point_recv(Cpu *c, GuestFn orig, void *ctx) {
    (void)ctx;
    uint64_t rc = c->x[0], pt = gaddr(rc) ? U64(rc + 8) : 0, inf = gaddr(pt) ? U64(pt + 448) : 0;
    if (inf == rc + 24 && g_npts < (int)(sizeof g_pts / sizeof g_pts[0])) {
        int32_t w = I32(inf + 16), cs = I32(inf + 20);
        int i = 0;
        while (i < g_npts && g_pts[i].pt != pt) i++;
        if (i == g_npts) g_npts++;
        g_pts[i] = (Pt){pt, w, cs};
    }
    orig(c);
}

// the execute function of a nerve object (main offset): its vtable's slot 0, as a main offset (0: none)
static uint64_t nerve_exec(uint64_t nrv) {
    uint64_t vt = U64(MAIN_BASE + nrv), x = vt ? U64(vt) : 0;
    return x > MAIN_BASE ? x - MAIN_BASE : 0;
}

static bool fb_install(void) {
    static const uint64_t k_nerves[] = {NRV_PICK_SELECT, NRV_TITLE_WAIT, NRV_CHARSEL, NRV_PANEL_WAIT, NRV_MAP_RUN, NRV_STAGE_PLAY};
    enum { NROWS = 3 + sizeof k_nerves / sizeof k_nerves[0] };
    NxrtHookSite r[NROWS];
    uint32_t n = 0;
    r[n++] = (NxrtHookSite){.build_tag = GAME_FURBALL, .offset = STAGE_STEP, .hook = nerve_hook, .ctx = (void *)(uintptr_t)STAGE_STEP, .name = "stage step"};
    r[n++] = (NxrtHookSite){.build_tag = GAME_FURBALL, .offset = SEQ_SELECT_STEP, .hook = nerve_hook, .ctx = (void *)(uintptr_t)SEQ_SELECT_STEP, .name = "course select step"};
    r[n++] = (NxrtHookSite){.build_tag = GAME_FURBALL, .offset = POINT_RECV_SLOT, .hook = point_recv, .name = "course point receiver"};
    for (unsigned i = 0; i < sizeof k_nerves / sizeof k_nerves[0]; i++) {
        uint64_t x = nerve_exec(k_nerves[i]);
        if (!x) { LOG("[warp] nerve %llx has no execute function\n", (unsigned long long)k_nerves[i]); return false; }
        bool dup = false;   // (two nerves may share one execute function: one row each address)
        for (uint32_t j = 0; j < n; j++) dup |= r[j].offset == x;
        if (!dup) r[n++] = (NxrtHookSite){.build_tag = GAME_FURBALL, .offset = x, .hook = nerve_hook, .ctx = (void *)(uintptr_t)x, .name = "nerve execute"};
    }
    return nxrt_hook_sites(r, n, "warp") == n;
}

// Written for the 3D World + Bowser's Fury 1.2.0 main only (all the offsets above).
static const uint8_t k_fb_builds[][8] = {{0x89, 0x16, 0x87, 0xf0, 0x16, 0xa1, 0x8f, 0x17}};
const SyshostWarpBackend furball_warp_backend = {.name = "furball-3dw", .install = fb_install, .builds = k_fb_builds, .nbuilds = 1};
