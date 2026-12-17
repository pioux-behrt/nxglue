// Valiant Fungus warp backend (front end: sys-host syshost_warp.h): debug unlocks and course warps.
// The 1.4.0 main keeps its symbol table, so the hooks are found by the game's own (retail) names; each name below is
// written by hand. The hooked functions are reached only through a vtable (no direct calls in the lifted code,
// checked in generated-lazy-vl), so hle_override sees them; all of them run on a save_0 boot (fnprof, run uf):
//  - ProductSequence's game data holder factory returns the holder (what the accessor functions read);
//  - the unlock runs on the game thread when the course-select state appears (or, if the playing file is not set
//    yet then, when the course-select scene inits), BEFORE the original, so the book is built from the unlocked
//    data; it goes through the game's own setters, and the game's own getters are logged before and after.
//    (The earlier holder hooks setPlayingFile / isNewFile / checkValid never ran on a loaded save.)
//  unlock ids (each one only calls the game's own setters; nothing is marked cleared):
//   odyssey = the bonus levels the game opens itself after a cleared season (its own flag setter).
//   seasons = the opening course of every later season (episode) set open: a season counts as open when its opening
//             course is open (the game's own isOpenSeason2/3 getters read exactly that). The special episode opens
//             in the game when the season 3 ending course is CLEARED, so seasons leaves it as it is (logged).
//   courses = every course id 1..stage total set open and unlocked (what the game does course by course as the
//             player clears the one before and collects the gems a locked course asks for).
//   all = odyssey + seasons + courses.
//  course warps: the stage state's appear (vtable only) reads the course id from its stage start param
//  (state + 0x28 -> {int course id, holder}); before the original, the armed point's course id is written there, so
//  the game starts that course as if it was picked in the book. A point is <course id>:0 (raw) or a table row whose
//  scene column is the stage name (key 0:0: the id is found by name through the game's own stage list). The
//  course-select book may start a course (e.g. SHROOM_UNLOCK=courses and an A press on the book), or, with no input (owner
//  11-29: warps use the game's own request, no input routes, no seed saves), the title decides by itself:
//  - title: while a point is due and the title scene's season select waits (60 frames), the warp does what the season
//    select's "decide end" message does: the game's own season setter with the point's season, then the title scene's
//    end nerve (the one its message handler sets). The title then ends as if a season was picked; on a new file the
//    product sequence goes straight to its stage state (the game's own season-opening path), else to the book.
//  - stage state appear: the game's direct paths (season opening, trick art) write their own course id into the start
//    param inside appear, so after the original the point's course id is written there again and the game's own
//    season/stage start setter is called for it (the scene is loaded later from that param).
//  - arrival: the stage scene's control, every frame while sys-host waits for an arrival: its play nerve (the gameplay
//    state, not start demo, pause, miss, goal...) and no active demo in the scene is the control probe
//    (syshost_warp_controllable: the library holds it 120 frames -> "[warp] arrived <stage> controllable frame=N").
//  - unlocks: declared once (ctoad_unlocks below): SHROOM_UNLOCK ids and the player's Gameplay > Cheats rows
//    (sys-host syshost_warp_unlock_settings); either runs on the game thread at the next course-book hook.
//  The nerve objects are not in the symbol table: they are read from the adrp+add pairs of named functions at boot
//  (title season-select / end nerves: TitleScene::receiveSequenceMsg pairs 0 / 1; stage play nerve: the first pair of
//  StageScene::isEnableTimeOver) and logged.
//  <PREFIX>_WARP_LIST=1 also logs every course id with its season (episode) id and stage name at the first stage start
//  (the ids for the local warp table: <course id>:0 rows; never committed).
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "syshost_warp.h"
#include "rt.h"
#include "nxglue_port.h"
#include "gfxhost_camera.h"
#include "nxglue_rt_hooks.h"
#include "nxglue_rt_al.h"
#include "ctoad.h"

static const char *const k_hooks[] = {
    "_ZN15ProductSequence20createGameDataHolderEv",          // after: holder = return value
    "_ZN24ProductStateCourseSelect6appearEv",                  // before: unlock (course-select state)
    "_ZN17CourseSelectScene4initERKN2al13SceneInitInfoE",      // before: unlock (fallback: scene init)
    "_ZN17ProductStateStage6appearEv",                         // before + after: course warp (stage start param)
    "_ZN10TitleScene7controlEv",                               // before: no-input title decide
    "_ZN10StageScene7controlEv",                               // before: arrival (play nerve, no demo, 120 frames)
};
#define N_HOOKS (sizeof k_hooks / sizeof *k_hooks)
static GuestFn g_orig[N_HOOKS];
static uint64_t g_is_odyssey, g_on_odyssey;
// game setters/getters for seasons and courses (accessor/writer = the holder pointer, as above)
static uint64_t g_stage_total, g_season_of, g_opening_of, g_ending_of, g_set_open, g_set_unlock, g_is_open, g_is_clear,
    g_is_lock, g_open_s2, g_open_s3, g_open_sp, g_find_name;
// no-input entry + arrival: game functions, and nerve objects read from code (see the header)
static uint64_t g_ss_wait, g_set_season, g_calc_ss, g_start_stage;
static uint64_t g_nrv_select, g_nrv_title_end, g_nrv_play;
static uint64_t g_holder;

static bool call_bool(Cpu *c, uint64_t fn, uint64_t a0) {
    uint64_t save[2] = {c->x[0], c->x[1]};
    c->x[0] = a0;
    guest_call(c, fn);
    bool r = c->x[0] & 1;
    c->x[0] = save[0], c->x[1] = save[1];
    return r;
}

static uint64_t call2(Cpu *c, uint64_t fn, uint64_t a0, uint64_t a1) {
    uint64_t save[2] = {c->x[0], c->x[1]};
    c->x[0] = a0, c->x[1] = a1;
    guest_call(c, fn);
    uint64_t r = c->x[0];
    c->x[0] = save[0], c->x[1] = save[1];
    return r;
}
#define FILE_OF(h) (*(uint64_t *)(uintptr_t)((h) + 0x10))  // the playing file (GameDataFile)
#define STAGES_OF(h) (*(uint64_t *)(uintptr_t)((h) + 0x18))  // the stage list holder

static Cpu *g_cpu;  // (the game thread's Cpu during the hook that runs the unlock)
static void season_flags(char *b, size_t n) {
    uint64_t f = FILE_OF(g_holder);
    snprintf(b, n, "s2 %d s3 %d sp %d", call_bool(g_cpu, g_open_s2, f), call_bool(g_cpu, g_open_s3, f),
             call_bool(g_cpu, g_open_sp, f));
}
static int unlock_seasons(void) {
    int total = (int)call2(g_cpu, g_stage_total, STAGES_OF(g_holder), 0), maxs = 0, n = 0;
    for (int id = 1; id <= total; id++) {
        int s = (int)call2(g_cpu, g_season_of, STAGES_OF(g_holder), (uint64_t)id);
        if (s > maxs) maxs = s;
    }
    for (int s = 2; s <= maxs; s++) {
        int o = (int)call2(g_cpu, g_opening_of, g_holder, (uint64_t)s);
        bool was = o > 0 && (call2(g_cpu, g_is_open, g_holder, (uint64_t)o) & 1);
        if (s == 4) {  // (special episode: opened by the game when the season 3 ending course is cleared)
            int e = (int)call2(g_cpu, g_ending_of, g_holder, 3);
            LOG("[unlock] season 4 (special): opening course %d open %d; left to the game (season 3 ending course %d clear %d)\n",
                o, was, e, e > 0 ? (int)(call2(g_cpu, g_is_clear, g_holder, (uint64_t)e) & 1) : -1);
            continue;
        }
        if (o <= 0) { LOG("[unlock] season %d: no opening course\n", s); continue; }
        if (!was) call2(g_cpu, g_set_open, g_holder, (uint64_t)o), n++;
        LOG("[unlock] season %d: opening course %d open %d -> %d\n", s, o, was,
            (int)(call2(g_cpu, g_is_open, g_holder, (uint64_t)o) & 1));
    }
    return n;
}
static int unlock_courses(int *locked) {
    int total = (int)call2(g_cpu, g_stage_total, STAGES_OF(g_holder), 0), n = 0;
    *locked = 0;
    for (int id = 1; id <= total; id++) {
        if (!(call2(g_cpu, g_is_open, g_holder, (uint64_t)id) & 1)) call2(g_cpu, g_set_open, g_holder, (uint64_t)id), n++;
        if (call2(g_cpu, g_is_lock, g_holder, (uint64_t)id) & 1) call2(g_cpu, g_set_unlock, g_holder, (uint64_t)id), (*locked)++;
    }
    int still = 0;
    for (int id = 1; id <= total; id++) still += !(call2(g_cpu, g_is_open, g_holder, (uint64_t)id) & 1);
    LOG("[unlock] courses: %d of %d set open, %d unlocked, %d still closed\n", n, total, *locked, still);
    return still;
}
static bool ct_unlock(const char *id, char *why, size_t n) {
    bool all = !strcmp(id, "all"), od = all || !strcmp(id, "odyssey"), se = all || !strcmp(id, "seasons"),
         co = all || !strcmp(id, "courses");
    if (!od && !se && !co) { snprintf(why, n, "unknown id (known: all, odyssey, seasons, courses)"); return false; }
    char fb[64], fa[64];
    season_flags(fb, sizeof fb);
    bool ok = true;
    int ob = -1, oa = -1, ns = 0, locked = 0;
    if (od) {
        ob = call_bool(g_cpu, g_is_odyssey, g_holder);
        call_bool(g_cpu, g_on_odyssey, g_holder);  // (the writer is the holder pointer, as the accessor)
        oa = call_bool(g_cpu, g_is_odyssey, g_holder);
        ok &= oa == 1;
    }
    if (se) ns = unlock_seasons();
    if (co) ok &= unlock_courses(&locked) == 0;
    season_flags(fa, sizeof fa);
    if (se) ok &= strstr(fa, "s2 1 s3 1") != NULL;
    snprintf(why, n, "odyssey getter %d -> %d; seasons set %d; season getters [%s] -> [%s] (holder %llx)", ob, oa, ns,
             fb, fa, (unsigned long long)g_holder);
    return ok;
}

static void try_unlock(Cpu *c, int i) {
    const char *id = syshost_warp_unlock_due();  // (SHROOM_UNLOCK, then the queued Cheats rows)
    if (!id) return;
    // the playing file pointer (holder + 0x10, what the accessor functions read) must be set before an unlock
    if (!g_holder || !FILE_OF(g_holder)) {
        LOG("[unlock] %s: holder %llx, no playing file yet\n", k_hooks[i], (unsigned long long)g_holder);
        return;
    }
    LOG("[unlock] trigger: %s (holder %llx, file %llx)\n", k_hooks[i], (unsigned long long)g_holder,
        (unsigned long long)FILE_OF(g_holder));
    uint64_t save[8];
    memcpy(save, c->x, sizeof save);  // (the original still gets its own arguments)
    g_cpu = c;
    syshost_warp_unlock_run(id);
    memcpy(c->x, save, sizeof save);
}
static void hook0(Cpu *c) {
    g_orig[0](c);
    if (c->x[0]) g_holder = c->x[0], LOG("[unlock] game data holder %llx\n", (unsigned long long)g_holder);
}
static void hook1(Cpu *c) { try_unlock(c, 1); g_orig[1](c); }
static void hook2(Cpu *c) { try_unlock(c, 2); g_orig[2](c); }

static const char *course_name(Cpu *c, uint64_t holder, int id) {
    uint64_t s = call2(c, g_find_name, holder, (uint64_t)id);
    return s ? (const char *)(uintptr_t)s : "?";
}
static uint64_t call4(Cpu *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    uint64_t save[4] = {c->x[0], c->x[1], c->x[2], c->x[3]};
    c->x[0] = a0, c->x[1] = a1, c->x[2] = a2, c->x[3] = a3;
    guest_call(c, fn);
    uint64_t r = c->x[0];
    memcpy(c->x, save, sizeof save);
    return r;
}
// a point's course id: raw <course id>:0, or the table row's stage name looked up in the game's stage list; 0 = none
static int point_course(Cpu *c, uint64_t holder, const SyshostWarpPoint *p) {
    int total = (int)call2(c, g_stage_total, STAGES_OF(holder), 0), id = p->a;
    if (id <= 0 && p->name[0])
        for (int i = 1; i <= total && id <= 0; i++) if (!strcmp(course_name(c, holder, i), p->name)) id = i;
    return id >= 1 && id <= total ? id : 0;
}
static bool g_title_done;
static int g_title_wait;
// stage state appear: x0 = state; [state+0x18] = sequence, [sequence+0xc0] = holder; [state+0x28] = start param
static void hook3(Cpu *c) {
    uint64_t st = c->x[0], seq = *(uint64_t *)(uintptr_t)(st + 0x18), holder = seq ? *(uint64_t *)(uintptr_t)(seq + 0xc0) : 0;
    uint64_t prm = *(uint64_t *)(uintptr_t)(st + 0x28);
    if (!holder || !prm) { LOG("[warp] stage appear: no holder/param (%llx %llx)\n", (unsigned long long)holder, (unsigned long long)prm); g_orig[3](c); return; }
    int *cid = (int *)(uintptr_t)prm, total = (int)call2(c, g_stage_total, STAGES_OF(holder), 0);
    static bool listed;
    if (!listed && nxglue_port_env("WARP_LIST")) {
        listed = true;
        for (int id = 1; id <= total; id++)
            LOG("[warp]   course %d\tseason %d\t%s\n", id, (int)call2(c, g_season_of, STAGES_OF(holder), (uint64_t)id),
                course_name(c, holder, id));
    }
    const SyshostWarpPoint *p = syshost_warp_due();
    int id = 0, was = *cid;
    if (p) {
        id = point_course(c, holder, p);
        if (id < 1) syshost_warp_failed(p, "course id not in 1..stage total (or stage name not in the stage list)"), p = NULL;
        else *cid = id;  // (the book path: appear starts the course in the param)
    }
    int now = *cid;
    g_orig[3](c);   // (the game's own trick-art / season-opening paths write their own course id here)
    if (p) {
        char how[200];
        if (*cid != id) {  // a direct path picked its course: start the point's course instead, with the game's own setters
            int season = 0, stage = 0, picked = *cid;
            *cid = id;
            call4(c, g_calc_ss, holder, (uint64_t)(uintptr_t)&season, (uint64_t)(uintptr_t)&stage, (uint64_t)id);
            call4(c, g_set_season, holder, (uint64_t)season, 0, 0);
            call4(c, g_start_stage, holder, (uint64_t)season, (uint64_t)stage, 0);
            snprintf(how, sizeof how, "stage appear (direct path, the game picked %d %s): course -> %d (%s), season %d stage %d",
                     picked, course_name(c, holder, picked), id, course_name(c, holder, id), season, stage);
        } else
            snprintf(how, sizeof how, "stage appear: course %d (%s) -> %d (%s)", was, course_name(c, holder, was), id,
                     course_name(c, holder, id));
        syshost_warp_requested(p, how);
        syshost_warp_arrival_name(course_name(c, holder, id));
    } else if (*cid != now) LOG("[warp] stage appear: the game changed the course %d -> %d\n", now, *cid);
    syshost_warp_scene_started(course_name(c, holder, *cid));
}
// title scene control (x0 = scene): no-input decide while a point is due (see the header)
static void hook4(Cpu *c) {
    uint64_t sc = c->x[0];
    const SyshostWarpPoint *p;
    if (!g_title_done && g_holder && FILE_OF(g_holder) && (p = syshost_warp_due())) {
        uint64_t ss = *(uint64_t *)(uintptr_t)(sc + 264);  // the season select (what the scene's season-select nerve asks)
        bool sel = nxrt_al_is_nerve(c, sc, g_nrv_select), wait = ss && (call4(c, g_ss_wait, ss, 0, 0, 0) & 1);
        g_title_wait = sel && wait ? g_title_wait + 1 : 0;
        if (g_title_wait >= 60) {
            int id = point_course(c, g_holder, p);
            int season = id > 0 ? (int)call2(c, g_season_of, STAGES_OF(g_holder), (uint64_t)id) : 1;
            if (season < 1) season = 1;
            call4(c, g_set_season, g_holder, (uint64_t)season, 0, 0);
            nxrt_al_set_nerve(c, sc, g_nrv_title_end);
            g_title_done = true;
            LOG("[warp] title: season %d decided with no input (the season select's decide-end path) frame=%llu\n", season,
                (unsigned long long)gfxhost_present_count());
        }
    }
    g_orig[4](c);
}
// stage scene control (x0 = scene): the arrival probe = play nerve + no active demo (sys-host holds it 120 frames)
static void hook5(Cpu *c) {
    if (syshost_warp_arrival_pending()) {
        uint64_t sc = c->x[0];
        syshost_warp_controllable(nxrt_al_scene_playing(c, sc, g_nrv_play));
    }
    g_orig[5](c);
}
static const HostFn k_fns[N_HOOKS] = {hook0, hook1, hook2, hook3, hook4, hook5};

static bool ct_resolve(void) {  // the game functions and nerve objects (no hooks yet)
    g_is_odyssey = loader_find_symbol("_ZN16GameDataFunction21isUnlockOdysseyLevelsE22GameDataHolderAccessor");
    g_on_odyssey = loader_find_symbol("_ZN16GameDataFunction21onUnlockOdysseyLevelsE20GameDataHolderWriter");
    if (!g_is_odyssey || !g_on_odyssey) { LOG("[warp] unlock functions not in the symbol table\n"); return false; }
    static const struct { uint64_t *p; const char *name; } k_fn[] = {
        {&g_stage_total, "_ZNK15StageListHolder16getStageTotalNumEv"},
        {&g_season_of, "_ZNK15StageListHolder12calcSeasonIdEi"},
        {&g_opening_of, "_ZN16GameDataFunction25calcSeasonOpeningCourseIdE22GameDataHolderAccessori"},
        {&g_ending_of, "_ZN16GameDataFunction24calcSeasonEndingCourseIdE22GameDataHolderAccessori"},
        {&g_set_open, "_ZN18CourseInfoFunction7setOpenE20GameDataHolderWriteri"},
        {&g_set_unlock, "_ZN18CourseInfoFunction9setUnlockE20GameDataHolderWriteri"},
        {&g_is_open, "_ZN18CourseInfoFunction6isOpenE22GameDataHolderAccessori"},
        {&g_is_clear, "_ZN18CourseInfoFunction7isClearE22GameDataHolderAccessori"},
        {&g_is_lock, "_ZN18CourseInfoFunction6isLockE22GameDataHolderAccessori"},
        {&g_open_s2, "_ZNK12GameDataFile13isOpenSeason2Ev"},
        {&g_open_s3, "_ZNK12GameDataFile13isOpenSeason3Ev"},
        {&g_open_sp, "_ZNK12GameDataFile14isOpenSeasonSpEv"},
        {&g_find_name, "_ZN16GameDataFunction13findStageNameE22GameDataHolderAccessori"},
        {&g_ss_wait, "_ZNK12SeasonSelect6isWaitEv"},
        {&g_set_season, "_ZN16GameDataFunction18setCurrentSeasonIdE20GameDataHolderWriteri"},
        {&g_calc_ss, "_ZN16GameDataFunction20calcSeasonAndStageIdE22GameDataHolderAccessorPiS1_i"},
        {&g_start_stage, "_ZN16GameDataFunction10startStageE20GameDataHolderWriterii"},
    };
    for (size_t i = 0; i < sizeof k_fn / sizeof *k_fn; i++)
        if (!(*k_fn[i].p = loader_find_symbol(k_fn[i].name))) { LOG("[warp] %s not in the symbol table\n", k_fn[i].name); return false; }
    uint64_t rx = loader_find_symbol("_ZN10TitleScene18receiveSequenceMsgEPK11SequenceMsg"),
             te = loader_find_symbol("_ZNK10StageScene16isEnableTimeOverEv");
    if (!nxrt_al_ready()) return false;   // (al::isNerve, al::setNerve, al::isActiveDemo: the library's, by name)
    // (the nerve argument: the n-th x1 nerve the function loads in its first 96 instructions)
    g_nrv_select = nxrt_al_nerve_ref(rx, 0, 96), g_nrv_title_end = nxrt_al_nerve_ref(rx, 1, 96);
    g_nrv_play = nxrt_al_nerve_ref(te, 0, 96);
    LOG("[warp] nerves (main offsets): title season select %llx, title end %llx, stage play %llx\n",
        (unsigned long long)(g_nrv_select - MAIN_BASE), (unsigned long long)(g_nrv_title_end - MAIN_BASE),
        (unsigned long long)(g_nrv_play - MAIN_BASE));
    if (!g_nrv_select || !g_nrv_title_end || !g_nrv_play) { LOG("[warp] nerve objects not found in the code\n"); return false; }
    return true;
}
static bool ct_hooks(size_t n) {  // hooks 0..n-1 (0-2: holder + the unlock points; 3-5: course warp, title, arrival)
    for (size_t i = 0; i < n; i++) {
        uint64_t a = loader_find_symbol(k_hooks[i]);
        if (!a || !(g_orig[i] = dispatch_lookup(a))) { LOG("[warp] hook %s not found\n", k_hooks[i]); return false; }
        hle_override(a, k_fns[i], k_hooks[i]);
    }
    return true;
}
static bool ct_install(void) { return ct_resolve() && ct_hooks(N_HOOKS); }
static bool ct_install_unlocks(void) { return ct_resolve() && ct_hooks(3); }  // a normal run: holder + course-book hooks only

// ---- the warp unlocks, declared once (owner 12-06: "any unlocks needed for warps should also be explicitly listed on
// the port's cheats menu for the player to unlock"): ids of ct_unlock (all = these three). sys-host serves them as
// Gameplay > Cheats rows (NxgluePort.warp.unlocks: the library adds them) and as SHROOM_UNLOCK / warp-table needs= ids; a
// row queues the unlock, which runs at the next course-book hook (try_unlock). It changes the playing save.
#define CT_UNLOCK_WHEN "Changes the playing save file; the game saves it. Takes effect the next time the course book opens."
const SyshostWarpUnlock ctoad_unlocks[] = {
    {"odyssey", "Unlock bonus levels", "Opens the bonus levels the game opens itself after a cleared episode (unlock odyssey)", CT_UNLOCK_WHEN},
    {"seasons", "Unlock all episodes", "Opens the first course of every later episode; the special episode stays the game's own (unlock seasons)", CT_UNLOCK_WHEN},
    {"courses", "Unlock all courses", "Opens and unlocks every course; nothing is marked cleared (unlock courses)", CT_UNLOCK_WHEN},
};
_Static_assert(sizeof ctoad_unlocks / sizeof *ctoad_unlocks == CTOAD_NUNLOCKS, "CTOAD_NUNLOCKS");

// Written for the Valiant Fungus 1.4.0 main (the symbol names are looked up, but the holder field offsets are fixed).
static const uint8_t k_ct_builds[][8] = {{0x8f, 0x75, 0xc9, 0xb8, 0xb7, 0xff, 0x69, 0xd9}};   // (= port.c port_builds)
const SyshostWarpBackend ctoad_warp_backend = {.name = "ctoad-product-sequence", .install = ct_install, .unlock = ct_unlock,
                                               .builds = k_ct_builds, .nbuilds = 1, .install_unlocks = ct_install_unlocks};
