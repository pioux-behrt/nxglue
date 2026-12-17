// Hat Trick warp backend (front end: sys-host syshost_warp.h): stage warps, the kingdom unlocks, and two save tools.
// Odyssey 1.0.0's main keeps its symbol table: every function is found by the game's own (retail) name, written here
// by hand; the save offsets (GameDataFile fields) are 1.0.0's, so the backend is gated on that main build.
//  - point forms (HATTRICK_WARP=<point>[@frame][;...], the backend's parse): [world:]<stage>[:<entrance>[:<scenario>]]
//    (e.g. CapWorldTowerStage, world:SandWorldHomeStage). A plain stage changes stage within the kingdom as a door does;
//    world: flies the Odyssey to another kingdom's home stage. Table rows: kind world / stage, scene = stage name,
//    key = entrance, b = scenario (0 = the game picks it).
//  - the request (StageScene::control, once the stage scene has a player and runs for 60 frames): a ChangeStageInfo
//    on the guest stack -> GameDataFunction::tryChangeNextStage, then the game's own end of a scene after a door
//    (rs::tryChangeNextStage, the scene's kill). world: tryChangeNextStageWithDemoWorldWarp + the change flag, and the
//    flight's state is loaded without the cabin demo (HakoniwaStateDemoWorldWarp::setNoDemo, which needs no input).
//  - a new save opens on the mode choice (SceneStateSelectMode): with a warp armed the game's own Decide nerve takes
//    the default choice (and its confirm window decides): no input, no save file.
//  - arrival: the target stage's scene in its Play state (the nerve execute next to StageScene::exePlay ran this frame)
//    with no active demo (rs::isActiveDemo) is the control probe (syshost_warp_controllable: held 120 frames ->
//    "[warp] arrived <stage> controllable frame=N").
//  - unlocks (declared once, hattrick_unlocks): HATTRICK_UNLOCK=<all|kingdom number|home stage> and the player's
//    Gameplay > Cheats row; GameDataFile::unlockWorld for that kingdom (all: every one), run in StageScene::control
//    once a stage scene is under way.
//  - HATTRICK_SAVE_COMPLETE=<frame> (a save tool: scratch saves only): the playing save becomes a completed one the
//    game's own way, then the game writes it. HATTRICK_LOG_SAVE=1: each kingdom's state once a scene runs.
//  - HATTRICK_MOTION_TRACE=1: one line for the first hits of the game states the motion moves start (flawfix Brief F).
// SPDX-License-Identifier: MIT
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "syshost_warp.h"
#include "hooks.h"
#include "rt.h"
#include "nxglue_rt_hooks.h"
#include "nxglue_rt_al.h"
#include "gfxhost_camera.h"
#include "hattrick.h"

#define STAGE_SCENE_HOLDER 0x2d0      // StageScene::mGameDataHolder (control() loads it)
#define CHANGE_STAGE_INFO_SIZE 0x278

// a game function by its own (retail) name, called from a hook with the caller's registers kept (nxrt_guest_call)
static uint64_t gcall(Cpu *c, const char *sym, uint64_t a0, uint64_t a1) {
    return nxrt_guest_call(c, guest_sym(sym), 2, (const uint64_t[]){a0, a1});
}

// ---- the point form: [world:]<stage>[:<entrance>[:<scenario>]]
static bool ht_parse(const char *spec, SyshostWarpPoint *out) {
    char s[256];
    snprintf(s, sizeof s, "%s", spec);
    bool world = !strncmp(s, "world:", 6);
    char *p = world ? s + 6 : s;
    if (!*p || (p[0] >= '0' && p[0] <= '9')) return false;   // (a raw <a>:<b> key is the library's)
    char *ent = strchr(p, ':'), *scn = ent ? strchr(ent + 1, ':') : NULL;
    if (scn) *scn++ = 0;
    if (ent) *ent++ = 0;
    snprintf(out->kind, sizeof out->kind, "%s", world ? "world" : "stage");
    snprintf(out->name, sizeof out->name, "%s", p);
    snprintf(out->key, sizeof out->key, "%s", ent ? ent : "");
    out->a = world, out->b = scn ? atoi(scn) : -1;
    return true;
}
static bool point_world(const SyshostWarpPoint *p) { return !strcmp(p->kind, "world") || (!strcmp(p->kind, "level") && p->a == 1); }   // (level-table rows are kind "level"; the parse set a)
static int point_scenario(const SyshostWarpPoint *p) { return !strcmp(p->kind, "raw") || p->b == 0 ? -1 : p->b; }

static bool g_world_nodemo;   // a world warp was requested: its flight state loads without the cabin demo
static char g_target[96];      // the requested stage: the control probe counts only there
static char g_scene_name[96];  // the running stage scene's stage name

static void warp_now(Cpu *c, uint64_t scene, const SyshostWarpPoint *w) {
    uint64_t holder = *(uint64_t *)(uintptr_t)(scene + STAGE_SCENE_HOLDER);
    if (!holder) return;
    bool world = point_world(w);
    uint64_t sp = c->sp;
    // below the caller's frame: the ChangeStageInfo, then both names; the calls' frames go below all of it
    uint64_t base = (sp - 0x400) & ~0xFull, info = base, entrance = base + 0x280, stage = base + 0x300;
    memset((void *)(uintptr_t)base, 0, sp - base);
    memcpy((void *)(uintptr_t)entrance, w->key, strlen(w->key) + 1);
    memcpy((void *)(uintptr_t)stage, w->name, strlen(w->name) + 1);
    c->sp = base;
    bool ok;
    if (world) {
        gcall(c, "_ZN16GameDataFunction35tryChangeNextStageWithDemoWorldWarpE20GameDataHolderWriterPKc", holder, stage);
        *(uint8_t *)(uintptr_t)(holder + 0x49) = 1;   // (the stage-change flag: rs::tryChangeNextStage ends the scene)
        g_world_nodemo = true;
        ok = true;
    } else {   // (not a return, the scenario, no sub scenario)
        nxrt_guest_call(c, guest_sym("_ZN15ChangeStageInfoC1EPK14GameDataHolderPKcS4_biNS_15SubScenarioTypeE"), 7,
                        (const uint64_t[]){info, holder, entrance, stage, 0, (uint32_t)point_scenario(w), 0});
        ok = gcall(c, "_ZN16GameDataFunction18tryChangeNextStageE20GameDataHolderWriterPK15ChangeStageInfo", holder, info) & 1;
    }
    bool ended = false;
    if (ok && (gcall(c, "_ZN2rs18tryChangeNextStageEP14GameDataHolderPN2al5SceneE", holder, scene) & 1)) {
        // the game's own end of a scene after an accepted change: rs::tryChangeNextStage, then the scene's kill
        nxrt_guest_call(c, *(uint64_t *)(uintptr_t)(*(uint64_t *)(uintptr_t)scene + 0x28), 1, (const uint64_t[]){scene});
        ended = true;
    }
    c->sp = sp;
    if (!ok) { syshost_warp_failed(w, "the game refused the stage change (tryChangeNextStage)"); return; }
    snprintf(g_target, sizeof g_target, "%s", w->name);
    syshost_warp_requested(w, world ? (ended ? "world warp, scene ended" : "world warp, scene not ended")
                                    : (ended ? "stage change, scene ended" : "stage change, scene not ended"));
    syshost_warp_arrival_name(w->name);
}

// ---- the kingdoms of the holder's WorldList
static uint64_t world_list(Cpu *c, uint64_t file) {
    (void)c;
    return *(uint64_t *)(uintptr_t)(*(uint64_t *)(uintptr_t)(file + 0x850) + 0x190);
}
static Cpu *g_unlock_cpu;        // (set around syshost_warp_unlock_run: the backend's unlock runs on this game thread)
static uint64_t g_unlock_scene;
static bool ht_unlock(const char *id, char *why, size_t n) {
    Cpu *c = g_unlock_cpu;
    uint64_t holder = c ? *(uint64_t *)(uintptr_t)(g_unlock_scene + STAGE_SCENE_HOLDER) : 0;
    if (!holder) { snprintf(why, n, "no game data holder (no stage scene)"); return false; }
    uint64_t file = gcall(c, "_ZN16GameDataFunction15getGameDataFileE20GameDataHolderWriter", holder, 0);
    uint64_t worlds = world_list(c, file);
    int nworld = (int32_t)gcall(c, "_ZNK9WorldList11getWorldNumEv", worlds, 0), done = 0;
    char *end = NULL;
    long want = strtol(id, &end, 10);
    bool all = !strcmp(id, "all") || !strcmp(id, "kingdoms"), num = !all && end && end != id && !*end;
    for (int w = 0; w < nworld; w++) {
        const char *name = (const char *)(uintptr_t)gcall(c, "_ZNK9WorldList16getMainStageNameEi", worlds, (uint32_t)w);
        if (ct_env("UNLOCK_LIST")) LOG("[unlock] id %d %s\n", w, name ? name : "?");
        if (!all && !(num && want == w) && !(name && !strcmp(name, id))) continue;
        gcall(c, "_ZN12GameDataFile11unlockWorldEi", file, (uint32_t)w);
        done++;
    }
    if (!done) { snprintf(why, n, "no such kingdom (HATTRICK_UNLOCK_LIST=1 names them)"); return false; }
    LOG("[unlock] %s: %d of %d kingdoms unlocked\n", id, done, nworld);
    return true;
}

// ---- HATTRICK_SAVE_COMPLETE=<frame>: from that frame, once, the playing save becomes a completed one, done the game's
// own way: every Power Moon of its moon list (hints at +0x9a0, 0x238 bytes each: setGotShine(index)), every kingdom
// unlocked, the game cleared, all moons paid to the Odyssey, each kingdom in its state after the ending (the moon rock
// open where it has one, +0x7d8), every shop item bought and the coins full; then the game writes the save.
static uint64_t g_complete_at;   // (frame + 1; 0: off)
static void complete_save(Cpu *c, uint64_t scene) {
    uint64_t holder = *(uint64_t *)(uintptr_t)(scene + STAGE_SCENE_HOLDER);
    if (!holder) return;
    uint64_t file = gcall(c, "_ZN16GameDataFunction15getGameDataFileE20GameDataHolderWriter", holder, 0);
    uint64_t hints = *(uint64_t *)(uintptr_t)(file + 0x9a0);
    int moons = 0, before = (int32_t)gcall(c, "_ZNK12GameDataFile11getShineNumEv", file, 0);
    for (int i = 0; i < 1024 && hints; i++) {
        const char *stage = *(const char **)(uintptr_t)(hints + (uint64_t)i * 0x238 + 8);   // (HintInfo::stageName)
        if (!stage || !stage[0]) continue;
        gcall(c, "_ZN12GameDataFile11setGotShineEi", file, (uint32_t)i);
        moons++;
    }
    LOG("[save] moons got: %d before, %d after setting %d\n", before, (int32_t)gcall(c, "_ZNK12GameDataFile11getShineNumEv", file, 0), moons);
    uint64_t worlds = world_list(c, file);
    int nworld = (int32_t)gcall(c, "_ZNK9WorldList11getWorldNumEv", worlds, 0);
    for (int w = 0; w < nworld; w++) gcall(c, "_ZN12GameDataFile11unlockWorldEi", file, (uint32_t)w);
    gcall(c, "_ZN12GameDataFile12setGameClearEv", file, 0);
    gcall(c, "_ZN12GameDataFile21addPayShineCurrentAllEv", file, 0);
    int32_t *scenario = *(int32_t **)(uintptr_t)(file + 0x7d8);
    for (int w = 0; w < nworld && scenario; w++) {
        int rock = (int32_t)gcall(c, "_ZNK9WorldList21getMoonRockScenarioNoEi", worlds, (uint32_t)w);
        int after = (int32_t)gcall(c, "_ZNK9WorldList24getAfterEndingScenarioNoEi", worlds, (uint32_t)w);
        scenario[w] = rock > 0 ? rock : after > 0 ? after : scenario[w];
    }
    gcall(c, "_ZN12GameDataFile10buyItemAllEv", file, 0);
    gcall(c, "_ZN12GameDataFile7addCoinEi", file, 9999);
    // each moon got blocks saving until its moon-get demo ends (setGotShine: invalidateSaveForMoonGet)
    gcall(c, "_ZN14GameDataHolder22validateSaveForMoonGetEv", holder, 0);
    gcall(c, "_ZN22SaveDataAccessFunction18startSaveDataWriteEP14GameDataHolder", holder, 0);
    LOG("[save] frame %llu: completed save - %d moons of the moon list got, %d kingdoms; writing it\n",
        (unsigned long long)gfxhost_present_count(), moons, nworld);
}
static void log_save(Cpu *c, uint64_t scene) {
    uint64_t holder = *(uint64_t *)(uintptr_t)(scene + STAGE_SCENE_HOLDER);
    if (!holder) return;
    uint64_t file = gcall(c, "_ZN16GameDataFunction15getGameDataFileE20GameDataHolderWriter", holder, 0);
    uint64_t worlds = world_list(c, file);
    int nworld = (int32_t)gcall(c, "_ZNK9WorldList11getWorldNumEv", worlds, 0);
    for (int w = 0; w < nworld; w++) {
        const char *name = (const char *)(uintptr_t)gcall(c, "_ZNK9WorldList16getMainStageNameEi", worlds, (uint32_t)w);
        int unlocked = (int)(gcall(c, "_ZNK12GameDataFile15isUnlockedWorldEi", file, (uint32_t)w) & 1);
        int moons = (int32_t)gcall(c, "_ZNK12GameDataFile11getShineNumEi", file, (uint32_t)w);
        LOG("[save] kingdom %d %s: unlocked %d, scenario %d, moons %d\n", w, name ? name : "?", unlocked,
            (*(int32_t **)(uintptr_t)(file + 0x7d8))[w], moons);
    }
}

// ---- the stage scene hooks
static GuestFn g_control, g_init, g_play, g_ww_appear, g_sel_wait, g_sel_confirm;
static uint64_t g_scene_start, g_play_at;   // (frames + 1)
static bool g_scene_new;
static int g_log_save = -1;

static void stage_scene_init(Cpu *c) { g_scene_new = true; g_init(c); }

static void stage_scene_control(Cpu *c) {
    uint64_t now = gfxhost_present_count() + 1, scene = c->x[0];
    if (g_scene_new) {
        g_scene_new = false;
        g_scene_start = now;
        uint64_t holder = *(uint64_t *)(uintptr_t)(scene + STAGE_SCENE_HOLDER);
        const char *name = NULL;
        if (holder && syshost_warp_active()) {
                    name = (const char *)(uintptr_t)gcall(c, "_ZN16GameDataFunction19getCurrentStageNameE22GameDataHolderAccessor", holder, 0);
                }
        snprintf(g_scene_name, sizeof g_scene_name, "%s", name ? name : "");
        if (syshost_warp_active()) syshost_warp_scene_started(name);
    }
    bool under_way = now - g_scene_start > 60;
    if (g_complete_at && now >= g_complete_at && under_way) { g_complete_at = 0; complete_save(c, scene); }
    if (under_way) {
        const char *id = syshost_warp_unlock_due();   // (HATTRICK_UNLOCK, then the queued Cheats rows)
        if (id) { g_unlock_cpu = c, g_unlock_scene = scene; syshost_warp_unlock_run(id); g_unlock_cpu = NULL; }
    }
    if (g_log_save < 0) g_log_save = ct_env("LOG_SAVE") != NULL;
    if (g_log_save == 1 && under_way) { g_log_save = 2; log_save(c, scene); }
    g_control(c);
    const SyshostWarpPoint *p = under_way && !g_scene_new ? syshost_warp_due() : NULL;
    if (p) {   // (a scene with a player: the game's end of a scene reads it)
            uint64_t ph = gcall(c, "_ZN2al20getScenePlayerHolderEPKNS_5SceneE", scene, 0);
        uint64_t pa = ph ? gcall(c, "_ZN2al14getPlayerActorEPKNS_12PlayerHolderEi", ph, 0) : 0;
            if (pa) warp_now(c, scene, p);
    }
    if (syshost_warp_arrival_pending()) {   // control: the target stage's Play state ran this frame or the last, no demo
        bool in_target = g_target[0] && !strcmp(g_scene_name, g_target);
        bool demo = false;
        if (in_target) {
                    demo = nxrt_al_is_active_demo(c, scene);
                }
        syshost_warp_controllable(in_target && g_play_at && now - g_play_at <= 1 && !demo);
    }
}

// The scene's Play state: the nerve's execute thunk next to StageScene::exePlay (the library's nxrt_al_nerve_site: found
// by its shape from the symbol, no fixed address). The same finds the other states' executes.
static void stage_scene_play(Cpu *c) { g_play_at = gfxhost_present_count() + 1; g_play(c); }

// A new save opens on the game's mode choice (FirstSequenceScene's select-mode state), which waits for a button. With
// a warp armed, the warp takes the game's own decide step there on the default choice: the state's Wait nerve is
// switched to its Decide nerve (read from Wait's own code), and the confirm window decides (cursor on "yes").
static uint64_t g_sel_decide_nerve;
static int g_sel_frames, g_sel_done;
static uint64_t sel_call(Cpu *c, const char *sym, uint64_t a0) { return gcall(c, sym, a0, g_sel_decide_nerve); }
static void select_mode_wait(Cpu *c) {
    uint64_t state = *(uint64_t *)(uintptr_t)c->x[1];   // (the thunk's NerveKeeper: its first field is the state)
    g_sel_wait(c);
    if (!syshost_warp_active() || g_sel_done || !g_sel_decide_nerve || ++g_sel_frames < 30) return;
    g_sel_done = 1;
    LOG("[warp] new save: mode choice decided by the game's own Decide nerve frame=%llu\n", (unsigned long long)gfxhost_present_count());
    nxrt_al_set_nerve(c, state, g_sel_decide_nerve);
}
static void select_mode_confirm(Cpu *c) {
    uint64_t state = *(uint64_t *)(uintptr_t)c->x[1];
    g_sel_confirm(c);
    uint64_t win = *(uint64_t *)(uintptr_t)(state + 0x50);
    if (!syshost_warp_active() || g_sel_done != 1 || !win || ++g_sel_frames < 90) return;
    g_sel_done = 2;
    int idx = *(int32_t *)(uintptr_t)(win + 0x134);
    LOG("[warp] new save: mode confirm window decided (cursor %d) frame=%llu\n", idx, (unsigned long long)gfxhost_present_count());
    if (idx) sel_call(c, "_ZN2al13WindowConfirm5tryUpEv", win);
    sel_call(c, "_ZN2al13WindowConfirm9tryDecideEv", win);
}
// A world warp's flight plays the Odyssey cabin demo, whose talk waits for a button; the game's own setNoDemo loads
// the next kingdom without it (what HakoniwaSequence uses after the game is cleared).
static void world_warp_appear(Cpu *c) {
    uint64_t state = c->x[0];
    g_ww_appear(c);
    if (!g_world_nodemo) return;
    g_world_nodemo = false;
    gcall(c, "_ZN26HakoniwaStateDemoWorldWarp9setNoDemoEv", state, 0);
    LOG("[warp] world warp: flight without the cabin demo (the game's setNoDemo) frame=%llu\n", (unsigned long long)gfxhost_present_count());
}

// HATTRICK_MOTION_TRACE=1 (a test tool): the first hits of the cap throws, Mario's spins, swimming and the swim spins
static const char *const k_mt_syms[] = {
    "_ZN7HackCap8exeThrowEv", "_ZN7HackCap14exeThrowSpiralEv", "_ZN7HackCap15exeThrowTornadoEv",
    "_ZN7HackCap15exeThrowRollingEv", "_ZN7HackCap13exeSpinAttackEv", "_ZN18PlayerStateSpinCap13exeSpinGroundEv",
    "_ZN18PlayerStateSpinCap10exeSpinAirEv", "_ZN15PlayerStateSwim14exeSwimSpinCapEv",
    "_ZN15PlayerStateSwim21exeSwimSpinCapSurfaceEv", "_ZN15PlayerStateSwim14exeSwimSurfaceEv",
    "_ZN15PlayerStateSwim11exeSwimDiveEv",
};
enum { MT_N = sizeof k_mt_syms / sizeof k_mt_syms[0] };
static uint64_t g_mt_last[MT_N];
static int g_mt_hits[MT_N];
static void mt_hit(int i) {   // (a state runs every frame while it lasts: a new hit after a gap of 10 frames)
    uint64_t f = gfxhost_present_count();
    if ((!g_mt_last[i] || f > g_mt_last[i] + 10) && ++g_mt_hits[i] <= 20)
        LOG("[motion-trace] %s hit %d frame=%llu\n", k_mt_syms[i], g_mt_hits[i], (unsigned long long)f);
    g_mt_last[i] = f ? f : 1;
}
static void mt_hook(Cpu *c, GuestFn orig, void *ctx) { mt_hit((int)(intptr_t)ctx); orig(c); }

// a nerve execute's site (from the state's exe symbol): a row by offset in main, on the 1.0.0 main only
static bool nerve_row(NxrtHookSite *r, const char *exe_sym) { return nxrt_al_nerve_site(r, exe_sym, GAME_ODYSSEY); }
// the stage scene hooks (unlocks, save tools, the arrival probe): a normal run with the Cheats rows needs these too
static bool g_scene_hooked, g_warp_hooked;
static bool ht_install_unlocks(void) {
    static const NxrtHookSite k_scene[] = {
        {.build_tag = GAME_ODYSSEY, .symbol = "_ZN10StageScene7controlEv", .fn = stage_scene_control, .orig = &g_control,
         .name = "StageScene::control (warp, unlocks)"},
        {.build_tag = GAME_ODYSSEY, .symbol = "_ZN10StageScene4initERKN2al13SceneInitInfoE", .fn = stage_scene_init,
         .orig = &g_init, .name = "StageScene::init (warp)"},
    };
    if (!g_scene_hooked) g_scene_hooked = nxrt_hook_sites(k_scene, 2, "stage-scene") == 2;
    return g_scene_hooked;
}
static bool ht_install(void) {
    if (!ht_install_unlocks()) return false;
    if (g_warp_hooked) return true;
    g_warp_hooked = true;
    NxrtHookSite r[4] = {{.build_tag = GAME_ODYSSEY, .flags = NXRT_HOOK_OPTIONAL, .symbol = "_ZN26HakoniwaStateDemoWorldWarp6appearEv",
                          .fn = world_warp_appear, .orig = &g_ww_appear, .name = "HakoniwaStateDemoWorldWarp::appear (warp: no cabin demo)"}};
    uint32_t n = 1;
    uint64_t sw = nxrt_symbol("_ZN20SceneStateSelectMode7exeWaitEv");
    uint64_t trig = nxrt_symbol("_ZN2rs17isTriggerUiDecideEPKN2al18IUseSceneObjHolderE");
    g_sel_decide_nerve = nxrt_al_nerve_after_call(sw, trig, 0x100);   // (Wait's decide nerve: the first x1 nerve after its
                                                                       // call to rs::isTriggerUiDecide)
    if (g_sel_decide_nerve && nerve_row(&r[n], "_ZN20SceneStateSelectMode7exeWaitEv")) {
        r[n].fn = select_mode_wait, r[n++].orig = &g_sel_wait;
        if (nerve_row(&r[n], "_ZN20SceneStateSelectMode16exeDecideConfirmEv")) r[n].fn = select_mode_confirm, r[n++].orig = &g_sel_confirm;
    }
    if (nerve_row(&r[n], "_ZN10StageScene7exePlayEv")) r[n].fn = stage_scene_play, r[n++].orig = &g_play;
    nxrt_hook_sites(r, n, "warp");
    if (!g_ww_appear) LOG("[warp] a world warp plays the cabin demo\n");
    if (!g_sel_wait) LOG("[warp] the mode choice's Wait state not found: a new save waits there\n");
    if (!g_play) LOG("[warp] no arrival line\n");
    return true;
}

// ---- the warp unlocks, declared once (owner 12-06): HATTRICK_UNLOCK ids and the player's Gameplay > Cheats rows
const SyshostWarpUnlock hattrick_unlocks[] = {
    {"all", "Unlock all kingdoms", "Unlocks every kingdom on the Odyssey's map (GameDataFile::unlockWorld each; unlock all)",
     "Every kingdom on the Odyssey's map can be flown to. Changes the playing save file; the game saves it. Takes effect a "
     "moment after a stage is under way."},
};
_Static_assert(sizeof hattrick_unlocks / sizeof hattrick_unlocks[0] == HATTRICK_NUNLOCKS, "HATTRICK_NUNLOCKS");
// (NxgluePort.warp: the entry runs syshost_warp_init on the builds of .rt.builds, after port.c's on_boot)
const SyshostWarpBackend hattrick_warp_backend = {.name = "odyssey-stage-scene", .install = ht_install, .unlock = ht_unlock,
                                                  .parse = ht_parse, .install_unlocks = ht_install_unlocks};

void hattrick_warp_boot(void) {   // (port.c on_boot, kernel ready: dispatch tables up, no guest code ran yet)
    g_world_nodemo = false, g_target[0] = 0, g_sel_frames = g_sel_done = 0, g_log_save = -1;
    const char *sc = ct_env("SAVE_COMPLETE");
    g_complete_at = sc && *sc ? strtoull(sc, NULL, 10) + 1 : 0;
    static bool mt;
    if (!mt && ct_env("MOTION_TRACE")) {
        mt = true;
        NxrtHookSite r[MT_N];
        uint32_t n = 0;
        for (int i = 0; i < MT_N; i++)
            if (nerve_row(&r[n], k_mt_syms[i])) r[n].hook = mt_hook, r[n++].ctx = (void *)(intptr_t)i;
        nxrt_hook_sites(r, n, "motion-trace");
    }
    if (g_complete_at || ct_env("LOG_SAVE")) ht_install_unlocks();   // (the save tools need the stage hooks)
}
