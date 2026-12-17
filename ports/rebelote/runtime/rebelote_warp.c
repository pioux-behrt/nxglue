// The course warp (a dev tool; sys-host's warp front end, syshost_warp.h, declared in NxgluePort.warp): REBELOTE_WARP=
// <world>-<course> starts that course through the game's own steps, on the game tick
// (NxgluePort.on_game_tick: the game thread's pad poll, once per presented frame):
//   1. the title's course has run 300 frames: the title's own "start pressed" step;
//   2. the file select runs: its own "file chosen, start the game" step (a new file: the opening); a played file (a reload)
//      is chosen with A presses (input-host), which load it first (the start step alone: map fault null + 0x48, 12-11);
//   3. the opening runs: the game's own task change to the world map (as the opening makes it when it ends);
//   4. the world map runs: the map's "start course (world, course)" request = syshost_warp_requested.
// Each step waits until the game's task manager has no task change pending, then 60 frames (120 before the course
// request). The course file read (route.c) is the scene start; arrival = the target course still running and the
// game's player-control byte set, held by the library (syshost_warp_controllable): "[warp] arrived <w>-<c> controllable".
// Game addresses: hand-written for main 1.0.2 below (owner 11-15: individual offsets by build id in the C file); the
// entry opens the warp only on a main of .rt.builds.
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hle.h"
#include "inputhost.h"
#include "nxglue_port.h"
#include "nxglue_rt_hooks.h"
#include "syshost_warp.h"

// ---- the game (main 1.0.2, build aee6dccc06d9c05b): guest addresses
enum {
    A_TASK_MGR = 0x10c62e4,      // the game's task manager (slot); +0x5c its pending-change word (changes refused while set)
    A_COURSE_TASK = 0x1099dd4,   // the running course task (slot); [[task + 0x10] + 0x10] = the scene's parent task
    A_TITLE_START = 0x80bb08,    // the title's "start pressed" step (no arguments)
    A_START_GAME = 0xbed4b4,     // the file select's "start the game" step (this = the scene's parent task)
    A_CHANGE_TASK = 0xbf5ff8,    // the task manager's change (mgr, parent, request*, 0, 0): 5 arguments, the 5th on the stack
    A_MAP_TASK = 0x4248e8,       // the world map task's factory (request = {2, factory})
    A_START_COURSE = 0xbf65e0,   // the map's "start course" (mgr, parent, world - 1, course - 1) -> 1 accepted
    A_COURSE_INFO = 0x109a684,   // the course info (slot); +0x10 world, +0x11 course (0-based) of the running course
    A_PLAYER_CTRL = 0x10c6b64,   // [slot] + 0x18: the player-control byte, 1 = the player has control
    O_PLAYER_CTRL = 0x18,
    A_FILES_GOT = 0x10661b0,     // GOT slot: [[[slot]] + 0x28] = the files; +7 current (u8), file i +0x10 + i*0x208, +0x10 played
};

static uint32_t rd32(uint32_t a) { uint32_t v = 0; return nxrt_guest_peek(a, &v, 4) ? v : 0; }
static int played_file(void) {   // the current file: 1 played, 0 new, -1 unread
    uint32_t files = rd32(rd32(rd32(A_FILES_GOT)) + 0x28);
    uint8_t i = 0, p = 0;
    return files && nxrt_guest_peek(files + 7, &i, 1) && nxrt_guest_peek(files + 0x10 + i * 0x208u, &p, 1) ? p != 0 : -1;
}

static int course_now(int *w, int *c) {   // 0 = read
    uint32_t info = rd32(A_COURSE_INFO);
    uint8_t b[2];
    if (!info || !nxrt_guest_peek(info + 0x10, b, 2)) return -1;
    *w = b[0] + 1, *c = b[1] + 1;
    return 0;
}
static bool control_now(void) {
    uint32_t p = rd32(A_PLAYER_CTRL);
    uint8_t b = 0;
    return p && nxrt_guest_peek(p + O_PLAYER_CTRL, &b, 1) && b == 1;
}

enum { P_IDLE, P_TITLE, P_FILE, P_PRESS, P_OPENING, P_MAP, P_REQUESTED };
static const SyshostWarpPoint *g_pt;
static int g_phase;
static uint64_t g_f0;
static uint32_t g_root;
static unsigned g_nref, g_npress;

static void fail(const char *why) {
    syshost_warp_failed(g_pt, why);
    g_pt = NULL, g_phase = P_IDLE;
}

void rebelote_tick(void *cpu, uint64_t f) {   // NxgluePort.on_game_tick
    if (!syshost_warp_active()) return;
    Cpu32 *c = cpu;
    if (g_phase == P_IDLE || g_phase == P_REQUESTED) {
        const SyshostWarpPoint *p = syshost_warp_due();   // (again after a retry: the map request is made again)
        if (p && (p != g_pt || g_phase == P_REQUESTED)) {
            g_pt = p, g_f0 = 0;
            g_phase = g_phase == P_REQUESTED ? P_MAP : P_TITLE;
        }
    }
    if (!g_pt) return;
    uint32_t task = rd32(A_COURSE_TASK);
    int w = 0, cc = 0;
    bool have = !course_now(&w, &cc);
    if (g_phase == P_REQUESTED) {
        if (syshost_warp_arrival_pending())
            syshost_warp_controllable(task && have && w == g_pt->a && cc == g_pt->b && control_now());
        return;
    }
    if (g_phase == P_TITLE) {
        if (!task || !have) { g_f0 = 0; return; }
        if (!g_f0) g_f0 = f, syshost_warp_log("[warp] title course %d-%d running (task %x) frame=%llu\n", w, cc, task, (unsigned long long)f);
        if (f < g_f0 + 300) return;
        g_root = rd32(rd32(task + 0x10) + 0x10);   // the scene's parent task: the title, file select and map change from it
        if (!g_root) { fail("no parent task on the title"); return; }
        nxrt_guest_call(c, A_TITLE_START, 0, NULL);
        syshost_warp_log("[warp] title start requested frame=%llu (parent task %x)\n", (unsigned long long)f, g_root);
        g_f0 = 0, g_phase = P_FILE;
        return;
    }
    uint32_t mgr = rd32(A_TASK_MGR);
    if (!mgr) { fail("no task manager"); return; }
    if (rd32(mgr + 0x5c)) {   // a task change is pending
        if (g_phase == P_OPENING && g_f0) {   // the opening ended by itself and changes to the map: take that change
            syshost_warp_log("[warp] the opening ended by itself frame=%llu (%u map requests refused before)\n", (unsigned long long)f, g_nref);
            g_phase = P_MAP;
        }
        if (g_phase == P_PRESS)   // the played file started: the game changes to the world map
            syshost_warp_log("[warp] game started frame=%llu (a played file, %u A presses)\n", (unsigned long long)f, g_npress), g_phase = P_MAP;
        g_f0 = 0;
        return;
    }
    if (!g_f0) g_f0 = f;
    if (f < g_f0 + (g_phase == P_MAP ? 120u : 60u)) return;
    if (g_phase == P_FILE || g_phase == P_PRESS) {   // the file select runs: start the game (a new file: the opening)
        int played = played_file();
        if (played < 0) { fail("no save files on the file select"); return; }
        if (played) {   // a played file: A (the player's own choice) loads it, then starts it
            InputhostInstance *ih = nxglue_port_inputhost();
            if (!ih || g_npress++ >= 12 || inputhost_inject(ih, 0, INPUTHOST_BTN_EAST, 8) != INPUTHOST_OK) { fail("played file: no start"); return; }
            g_f0 = f, g_phase = P_PRESS;
            return;
        }
        nxrt_guest_call(c, A_START_GAME, 1, (const uint64_t[]){g_root});
        syshost_warp_log("[warp] game started frame=%llu (the file select's own start step)\n", (unsigned long long)f);
        g_f0 = 0, g_phase = P_OPENING;
        return;
    }
    if (g_phase == P_OPENING) {   // the opening runs: change to the world map as the opening does when it ends
        // the request {2, map factory} is game data the call points at: it goes on the guest stack below the caller's
        // frame (nxrt_guest_call puts the 5th argument below it and restores sp)
        uint32_t osp = c->r[13], sp = (osp - 0x10) & ~7u, req[2] = {2, A_MAP_TASK};
        memcpy(nxrt_g2h(sp), req, 8);
        c->r[13] = sp;
        uint64_t r = nxrt_guest_call(c, A_CHANGE_TASK, 5, (const uint64_t[]){mgr, g_root, sp, 0, 0});
        c->r[13] = osp;
        if (r != 1) { g_nref++, g_f0 = f; return; }   // the opening refuses changes while busy: again 60 frames on
        syshost_warp_log("[warp] world map requested frame=%llu (%u refused before)\n", (unsigned long long)f, g_nref);
        g_f0 = 0, g_phase = P_MAP;
        return;
    }
    // P_MAP: the world map runs: its own course request
    uint64_t r = nxrt_guest_call(c, A_START_COURSE, 4, (const uint64_t[]){mgr, g_root, (uint32_t)(g_pt->a - 1), (uint32_t)(g_pt->b - 1)});
    if (r != 1) { char why[64]; snprintf(why, sizeof why, "the game refused the course request (%u)", (unsigned)r); fail(why); return; }
    syshost_warp_requested(g_pt, "the world map's start-course request");
    g_phase = P_REQUESTED;
}

static bool install(void) {   // nothing to hook: the steps run from the game tick
    g_pt = NULL, g_phase = P_IDLE, g_nref = 0, g_npress = 0;
    return true;
}
static bool parse(const char *spec, SyshostWarpPoint *out) {   // <world>-<course>, e.g. 4-1
    int w, c;
    char tail;
    if (sscanf(spec, "%d-%d%c", &w, &c, &tail) != 2 || w < 1 || w > 99 || c < 1 || c > 99) return false;
    snprintf(out->id, sizeof out->id, "%d-%d", w, c);
    snprintf(out->kind, sizeof out->kind, "course");
    snprintf(out->name, sizeof out->name, "%d-%d", w, c);   // (the course file the game reads: Course/<w>-<c>.sarc)
    out->a = w, out->b = c;
    return true;
}
const SyshostWarpBackend rebelote_backend = {.name = "rebelote", .install = install, .parse = parse, .builds = (const uint8_t[][8]){{0xae, 0xe6, 0xdc, 0xcc, 0x06, 0xd9, 0xc0, 0x5b}}, .nbuilds = 1};  // (the build the offsets were written for = port.c port_builds)
