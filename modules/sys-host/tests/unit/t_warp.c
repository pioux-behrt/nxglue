// tests/unit/t_warp.c: warp points and the route arrival line (include/syshost_warp.h) with a fake frame counter, a
// fake backend and a synthetic table written by the test. No game files.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_warp.h"
#include "settings_desc.h"

static uint64_t g_frame;
static uint64_t fake_frame(void) { return g_frame; }
static char g_log[16384];
static void fake_log(const char *line) { strncat(g_log, line, sizeof g_log - strlen(g_log) - 1); }
static int g_installs;
static bool inst_ok(void) { g_installs++; return true; }
static bool inst_no(void) { g_installs++; return false; }
static bool unl(const char *id, char *why, size_t n) { snprintf(why, n, "flags for %s", id); return true; }
static bool parse_name(const char *spec, SyshostWarpPoint *out) {
    if (strncmp(spec, "name:", 5)) return false;
    snprintf(out->kind, sizeof out->kind, "stage");
    snprintf(out->name, sizeof out->name, "%s", spec + 5);
    snprintf(out->key, sizeof out->key, "%s", spec + 5);
    return true;
}
static const uint8_t k_builds[][8] = {{1, 2, 3, 4, 5, 6, 7, 8}};
static SyshostWarpBackend g_be = {"fake", inst_ok, unl, parse_name, k_builds, 1, NULL};
static int g_unl_installs;
static bool inst_unl(void) { g_unl_installs++; return true; }
static SyshostWarpBackend g_be2 = {"fake2", inst_ok, unl, parse_name, k_builds, 1, inst_unl};
static const SyshostWarpUnlock k_unl[] = {
    {"odyssey", "Unlock bonus levels", "Opens the bonus levels", NULL},
    {"courses", "Unlock all courses", "Opens every course", "Takes effect at the course book."},
};

static SyshostWarpPort port(const char *root) {
    SyshostWarpPort p = {.size = sizeof(SyshostWarpPort), .version = NXGLUE_ABI, .prefix = "TW", .data_root = root,
                         .frame = fake_frame, .log = fake_log, .main_build = {1, 2, 3, 4, 5, 6, 7, 8}, .has_main_build = 1};
    return p;
}
static void table(const char *root) {
    char p[600];
    snprintf(p, sizeof p, "%s/warp", root);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/warp/warp-table.tsv", root);
    FILE *f = fopen(p, "w");
    CHECK(f != NULL);
    fputs("# id\tkind\ta\tb\tscene\tstatus\tat\tkey\n", f);
    fputs("lv1\tentry\t1\t2\tLevelOne\tok\n", f);
    fputs("play\tentry\t3\t4\tLevelTwo\tok\t500\n", f);
    fputs("stress\tcourse\t5\t6\tBigLevel\tok\t\tdoor-a\n", f);
    fclose(f);
}
static void reset(void) {
    g_frame = 0, g_log[0] = 0, g_installs = 0, g_unl_installs = 0;
    const char *n[] = {"TW_WARP", "TW_ROUTE", "TW_ROUTE_SCENE", "TW_UNLOCK", "TW_WARP_LIST", "TW_UNLOCK_LIST", "TW_WARP_TABLE"};
    for (size_t i = 0; i < sizeof n / sizeof *n; i++) unsetenv(n[i]);
}
#define HAS(s) (strstr(g_log, s) != NULL)

static void t_off_without_env(void) {
    reset();
    SyshostWarpPort p = port(th_tmpdir());
    CHECK(!syshost_warp_init(&p, &g_be));
    CHECK(g_installs == 0 && g_log[0] == 0 && !syshost_warp_active() && syshost_warp_build_ok());
    CHECK(syshost_warp_due() == NULL);
}

static void t_warp_table_point_arrives(void) {
    reset();
    table(th_tmpdir());
    setenv("TW_WARP", "lv1@100", 1);
    setenv("TW_ROUTE", "play", 1);
    SyshostWarpPort p = port(th_tmpdir());
    CHECK(syshost_warp_init(&p, &g_be));
    CHECK(g_installs == 1 && HAS("[warp] table ") && HAS("3 points") && HAS("[warp] armed: lv1 (entry 1:2 \"LevelOne\") from frame 100"));
    g_frame = 50;
    CHECK(syshost_warp_due() == NULL);
    g_frame = 120;
    const SyshostWarpPoint *w = syshost_warp_due();
    CHECK(w && w->a == 1 && w->b == 2);
    syshost_warp_requested(w, "test");
    syshost_warp_scene_started("Title");  // another scene: ignored
    g_frame = 200;
    syshost_warp_scene_started("LevelOne");
    CHECK(HAS("[warp] scene changed: lv1 -> LevelOne at frame 200 (requested at 120): ok"));
    CHECK(HAS("[route] arrived play scene=LevelOne frame=200\n"));
    CHECK(syshost_warp_due() == NULL);
}

static void t_route_name_arms_table_row(void) {
    reset();
    table(th_tmpdir());
    setenv("TW_ROUTE", "play", 1);
    SyshostWarpPort p = port(th_tmpdir());
    CHECK(syshost_warp_init(&p, &g_be));
    CHECK(HAS("[warp] armed: play (entry 3:4 \"LevelTwo\") from frame 500") && HAS("[route] play: by warp"));
    g_frame = 499;
    CHECK(syshost_warp_due() == NULL);
    g_frame = 500;
    const SyshostWarpPoint *w = syshost_warp_due();
    CHECK(w && !strcmp(w->id, "play"));
    syshost_warp_requested(w, "x");
    syshost_warp_scene_started("LevelTwo");
    CHECK(HAS("[route] arrived play scene=LevelTwo frame=500"));
}

static void t_table_key_column(void) {
    reset();
    table(th_tmpdir());
    setenv("TW_WARP", "stress", 1);
    SyshostWarpPort p = port(th_tmpdir());
    CHECK(syshost_warp_init(&p, &g_be));
    const SyshostWarpPoint *w = syshost_warp_due();
    CHECK(w && !strcmp(w->key, "door-a") && w->at == 0 && !strcmp(w->name, "BigLevel"));
    syshost_warp_requested(w, "x");
    syshost_warp_scene_started("BigLevel");
    CHECK(HAS("[route] arrived stress scene=BigLevel"));  // (no route name: the point id names the line)
}

static void t_route_without_row_fails(void) {
    reset();
    table(th_tmpdir());
    setenv("TW_ROUTE", "nosuch", 1);
    SyshostWarpPort p = port(th_tmpdir());
    CHECK(!syshost_warp_init(&p, &g_be));
    CHECK(HAS("[route] failed nosuch: no warp-table row") && g_installs == 0);
}

static void t_retry_then_fail(void) {
    reset();
    setenv("TW_WARP", "7:8", 1);
    setenv("TW_ROUTE", "play", 1);
    SyshostWarpPort p = port(th_tmpdir());
    CHECK(syshost_warp_init(&p, &g_be));
    CHECK(HAS("not found (raw points only") && HAS("[warp] armed: 7:8 (raw 7:8"));
    g_frame = 1;
    for (int i = 0; i < SYSHOST_WARP_MAX_TRIES + 1; i++) {
        const SyshostWarpPoint *w = syshost_warp_due();
        if (!w) break;
        syshost_warp_requested(w, "x");
        g_frame += SYSHOST_WARP_RETRY_FRAMES;
    }
    CHECK(HAS("[warp] retry 1: 7:8") && HAS("[warp] failed: 7:8 at frame") && HAS("no scene change after the retries"));
    CHECK(HAS("[route] failed play: warp 7:8 failed"));
    syshost_warp_scene_started("Anything");
}

static void t_build_mismatch_off(void) {
    reset();
    setenv("TW_WARP", "1:1", 1);
    setenv("TW_ROUTE", "play", 1);
    SyshostWarpPort p = port(th_tmpdir());
    p.main_build[0] = 9;
    CHECK(!syshost_warp_init(&p, &g_be));
    CHECK(HAS("[warp] off: backend fake was written for main build 0102030405060708, loaded main is 0902030405060708"));
    CHECK(!HAS("[warp] armed:") && HAS("[warp] nothing armed: WARP ignored") && HAS("[route] failed play") && g_installs == 0);
    CHECK(!syshost_warp_build_ok());
}

static void t_install_refused(void) {
    reset();
    setenv("TW_WARP", "1:1", 1);
    SyshostWarpBackend b = g_be;
    b.install = inst_no;
    SyshostWarpPort p = port(th_tmpdir());
    CHECK(!syshost_warp_init(&p, &b));
    CHECK(HAS("backend fake not available on this build") && syshost_warp_due() == NULL);
}

static void t_backend_parse(void) {
    reset();
    setenv("TW_WARP", "name:Castle@10;2:3", 1);
    SyshostWarpPort p = port(NULL);
    CHECK(syshost_warp_init(&p, &g_be));
    CHECK(HAS("[warp] armed: name:Castle (stage 0:0 \"Castle\") from frame 10") && HAS("[warp] armed: 2:3 (raw 2:3"));
    g_frame = 10;
    const SyshostWarpPoint *w = syshost_warp_due();
    CHECK(w && !strcmp(w->key, "Castle"));
    syshost_warp_requested(w, "x");
    syshost_warp_scene_started("Castle");
    w = syshost_warp_due();
    CHECK(w && w->a == 2);
    syshost_warp_requested(w, "x");
    syshost_warp_scene_started(NULL);  // (name unknown: matches a point without a scene name)
    CHECK(HAS("[route] arrived 2:3 scene=?"));
}

static void t_route_scene(void) {
    reset();
    setenv("TW_ROUTE", "play", 1);
    setenv("TW_ROUTE_SCENE", "LevelOne", 1);
    SyshostWarpPort p = port(th_tmpdir());
    CHECK(syshost_warp_init(&p, &g_be));
    CHECK(HAS("[route] play: waits for its scene") && g_installs == 1);
    g_frame = 40;
    syshost_warp_scene_started("Title");
    g_frame = 900;
    syshost_warp_scene_started("LevelOne");
    CHECK(HAS("[route] arrived play scene=LevelOne frame=900"));
}

static void t_unlock(void) {
    reset();
    setenv("TW_UNLOCK", "all@5", 1);
    SyshostWarpPort p = port(th_tmpdir());
    CHECK(syshost_warp_init(&p, &g_be));
    CHECK(syshost_warp_unlock_due() == NULL);
    g_frame = 5;
    const char *id = syshost_warp_unlock_due();
    CHECK(id && !strcmp(id, "all"));
    syshost_warp_unlock_run(id);
    CHECK(HAS("[unlock] done: all: flags for all") && syshost_warp_unlock_due() == NULL);
}

static void t_bad_port(void) {
    reset();
    SyshostWarpPort p = port(NULL);
    p.version = 99;
    CHECK(!syshost_warp_init(&p, &g_be));
    CHECK(!syshost_warp_init(NULL, &g_be));
}

// ---- version 2: arrival hold, unlock rows, needs=
static SyshostWarpPort port2(const char *root) {
    SyshostWarpPort p = port(root);
    p.unlocks = k_unl, p.nunlocks = 2;
    return p;
}
static void t_v1_port_size(void) {  // a v1-size port (shorter struct, no unlocks) still inits; no rows
    reset();
    SyshostWarpPort p = port2(th_tmpdir());
    p.version = NXGLUE_ABI, p.size = (uint32_t)offsetof(SyshostWarpPort, unlocks);
    CHECK(!syshost_warp_init(&p, &g_be2));
    CHECK(g_installs == 0 && g_unl_installs == 0 && g_log[0] == 0 && syshost_warp_unlock_settings(NULL, 0) == NULL);
    setenv("TW_WARP", "1:2", 1);
    CHECK(syshost_warp_init(&p, &g_be2) && g_installs == 1);
}
static void t_arrival_hold(void) {
    reset();
    table(th_tmpdir());
    setenv("TW_WARP", "lv1", 1);
    SyshostWarpPort p = port(th_tmpdir());
    CHECK(syshost_warp_init(&p, &g_be));
    syshost_warp_controllable(true);  // nothing requested yet: ignored
    CHECK(!syshost_warp_arrival_pending());
    g_frame = 10;
    const SyshostWarpPoint *w = syshost_warp_due();
    CHECK(w != NULL);
    syshost_warp_requested(w, "test");
    syshost_warp_arrival_name("Level One");
    CHECK(syshost_warp_arrival_pending());
    for (g_frame = 11; g_frame < 100; g_frame++) syshost_warp_controllable(true);
    g_frame = 105;  // a gap of 6 frames: the hold restarts
    for (; g_frame < 224; g_frame++) syshost_warp_controllable(true);
    g_frame = 225;  // = 105 + 120 (a 2-frame step still holds)
    syshost_warp_controllable(true);
    CHECK(HAS("[warp] arrived Level One controllable frame=225 (play since frame 105)\n") && !syshost_warp_arrival_pending());
    syshost_warp_controllable(false);
}
static void t_arrival_timeout(void) {
    reset();
    setenv("TW_WARP", "1:2", 1);
    setenv("TW_ROUTE", "play", 1);
    SyshostWarpPort p = port2(th_tmpdir());
    p.arrive_hold = 10, p.arrive_timeout = 50;
    CHECK(syshost_warp_init(&p, &g_be2));
    g_frame = 1;
    syshost_warp_requested(syshost_warp_due(), "test");
    for (g_frame = 2; g_frame <= 51; g_frame++) syshost_warp_controllable(g_frame % 5 != 0);
    CHECK(!HAS("failed"));
    syshost_warp_controllable(false);  // 52 > 1 + 50
    CHECK(HAS("[warp] failed: 1:2 at frame 52: not controllable 50 frames after the request\n"));
    CHECK(HAS("[route] failed play: 1:2 not controllable 50 frames after the warp\n"));
    g_frame = 100;
    for (int i = 0; i < 20; i++, g_frame++) syshost_warp_controllable(true);
}
static void t_unlock_rows_normal_run(void) {
    reset();
    SyshostWarpPort p = port2(th_tmpdir());
    CHECK(!syshost_warp_init(&p, &g_be2));  // nothing armed: only the unlock hooks
    CHECK(g_installs == 0 && g_unl_installs == 1 && HAS("[unlock] cheat rows on (2 rows, backend fake2)"));
    const SetdescList *l = syshost_warp_unlock_settings(k_unl, 2);
    CHECK(l && l->count == 2 && !strcmp(l->owner, "syshost") && !strcmp(l->section, "cheats"));
    const SetdescItem *it = &l->items[1];
    CHECK(it->type == SETDESC_ACTION && (it->flags & SETDESC_F_NO_PERSIST) && it->audience == SETDESC_AUD_PLAYER);
    CHECK(!strcmp(it->key, "unlock_courses") && !strcmp(it->page, "cheats") && !strcmp(it->label, "Unlock all courses"));
    CHECK(!strcmp(it->player_help, "Takes effect at the course book.") && l->items[0].player_help[0]);
    SetdescState st = {.size = sizeof st};
    CHECK(l->state(l->ctx, 0, &st) == SETDESC_OK && st.available == 1 && st.pending == 0);
    CHECK(syshost_warp_unlock_due() == NULL);
    CHECK(l->set(l->ctx, 1, 1, SETDESC_ORIGIN_MENU) == SETDESC_OK);
    CHECK(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU) == SETDESC_OK);
    CHECK(l->set(l->ctx, 0, 0, SETDESC_ORIGIN_MENU) == SETDESC_E_INVALID);
    CHECK(HAS("[unlock] queued: courses source=menu"));
    CHECK(l->state(l->ctx, 1, &st) == SETDESC_OK && st.pending == 1);
    g_frame = 7;
    const char *id = syshost_warp_unlock_due();  // in order: courses, then odyssey
    CHECK(id && !strcmp(id, "courses"));
    CHECK(syshost_warp_unlock_due() == id);  // (not run yet: stays due)
    syshost_warp_unlock_run(id);
    CHECK(HAS("[unlock] requested: courses at frame 7 source=menu\n") && HAS("[unlock] done: courses source=menu: flags for courses\n"));
    id = syshost_warp_unlock_due();
    CHECK(id && !strcmp(id, "odyssey"));
    syshost_warp_unlock_run(id);
    CHECK(syshost_warp_unlock_due() == NULL);
    CHECK(l->state(l->ctx, 1, &st) == SETDESC_OK && st.pending == 0);
}
static void t_unlock_rows_off(void) {
    reset();
    SyshostWarpPort p = port2(th_tmpdir());
    p.main_build[0] = 9;  // another build
    CHECK(!syshost_warp_init(&p, &g_be2));
    CHECK(g_unl_installs == 0 && HAS("[unlock] cheat rows off: not the build"));
    const SetdescList *l = syshost_warp_unlock_settings(k_unl, 2);
    SetdescState st = {.size = sizeof st};
    CHECK(l && l->state(l->ctx, 0, &st) == SETDESC_OK && st.available == 0);
    CHECK(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU) == SETDESC_E_LOCKED && syshost_warp_unlock_due() == NULL);
    // no install_unlocks: the full install is used
    reset();
    SyshostWarpBackend b = g_be;
    SyshostWarpPort p2 = port2(th_tmpdir());
    CHECK(!syshost_warp_init(&p2, &b) && g_installs == 1 && HAS("cheat rows on"));
    // bad declarations are refused one by one
    reset();
    static const SyshostWarpUnlock bad[] = {{"a,b", "x", "", NULL}, {"ok", "Fine", "", NULL}, {"long", "a label that is far too long!", "", NULL}, {"ok", "Again", "", NULL}};
    SyshostWarpPort p3 = port(th_tmpdir());
    p3.unlocks = bad, p3.nunlocks = 4;
    syshost_warp_init(&p3, &g_be2);
    l = syshost_warp_unlock_settings(bad, 4);
    CHECK(l && l->count == 1 && HAS("refused: bad id (1-40") && HAS("refused: bad label") && HAS("refused: bad id (declared twice)"));
}
static void t_unlock_rows_menu_first(void) {  // the menu takes the list before init; a reboot (second init) keeps it
    reset();
    SyshostWarpPort v1 = port(th_tmpdir());
    syshost_warp_init(&v1, &g_be);  // (no unlocks: clears what an earlier case left)
    const SetdescList *l = syshost_warp_unlock_settings(k_unl, 2);
    SetdescState st = {.size = sizeof st};
    CHECK(l && l->count == 2 && l->state(l->ctx, 0, &st) == SETDESC_OK && st.available == 0);
    uint32_t gen0 = l->generation(l->ctx);
    SyshostWarpPort p = port2(th_tmpdir());
    syshost_warp_init(&p, &g_be2);
    CHECK(l->state(l->ctx, 0, &st) == SETDESC_OK && st.available == 1 && l->generation(l->ctx) != gen0);
    syshost_warp_init(&p, &g_be2);  // reboot
    CHECK(syshost_warp_unlock_settings(k_unl, 2) == l && l->count == 2 && !HAS("declaration changed"));
    CHECK(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU) == SETDESC_OK && !strcmp(syshost_warp_unlock_due(), "odyssey"));
}
static void t_unlock_list_and_env(void) {
    reset();
    setenv("TW_UNLOCK_LIST", "1", 1);
    SyshostWarpPort p = port2(th_tmpdir());
    syshost_warp_init(&p, &g_be2);
    CHECK(HAS("[unlock]   odyssey\tUnlock bonus levels (Cheats row)\n") && HAS("[unlock]   courses\t"));
    reset();
    setenv("TW_UNLOCK", "all", 1);
    CHECK(syshost_warp_init(&p, &g_be2) && HAS("[unlock] cheat rows on (2 rows; backend installed by the warp)"));
    const SetdescList *l = syshost_warp_unlock_settings(k_unl, 2);
    CHECK(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU) == SETDESC_OK);
    const char *id = syshost_warp_unlock_due();  // the env one first
    CHECK(id && !strcmp(id, "all"));
    syshost_warp_unlock_run(id);
    CHECK(HAS("[unlock] done: all: flags for all\n"));
    id = syshost_warp_unlock_due();
    CHECK(id && !strcmp(id, "odyssey"));
    syshost_warp_unlock_run(id);
    CHECK(HAS("[unlock] done: odyssey source=menu") && syshost_warp_unlock_due() == NULL);
}
static void t_needs(void) {
    reset();
    char path[600];
    snprintf(path, sizeof path, "%s/warp", th_tmpdir());
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/warp/warp-table.tsv", th_tmpdir());
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    fputs("bonus\tcourse\t9\t0\tBonus\tok\t\t\todyssey,courses\n", f);
    fputs("b2\tcourse\t8\t0\tB2\tok\t\tneeds=courses\n", f);
    fputs("bad\tcourse\t7\t0\tB3\tok\t\t\tnosuch\n", f);
    fclose(f);
    setenv("TW_WARP", "bonus;b2", 1);
    SyshostWarpPort p = port2(th_tmpdir());
    CHECK(syshost_warp_init(&p, &g_be2));
    CHECK(HAS("[warp] table: row bad refused: needs nosuch is not a declared unlock") && HAS("2 points"));
    CHECK(HAS("[warp] armed: bonus (course 9:0 \"Bonus\") from frame 0 needs odyssey,courses\n"));
    g_frame = 1;
    CHECK(syshost_warp_due() == NULL);  // its unlocks first
    CHECK(HAS("[unlock] queued: odyssey source=warp (needed by bonus)") && HAS("[unlock] queued: courses source=warp"));
    const char *id = syshost_warp_unlock_due();
    CHECK(id && !strcmp(id, "odyssey"));
    syshost_warp_unlock_run(id);
    CHECK(HAS("[unlock] done: odyssey source=warp"));
    CHECK(syshost_warp_due() == NULL);
    syshost_warp_unlock_run(syshost_warp_unlock_due());
    const SyshostWarpPoint *w = syshost_warp_due();
    CHECK(w && !strcmp(w->id, "bonus") && !strcmp(w->key, ""));
    syshost_warp_requested(w, "t");
    syshost_warp_scene_started("Bonus");
    // b2: needs courses (column 8 form); never run: requested anyway after the wait
    g_frame = 10;
    CHECK(syshost_warp_due() == NULL);
    g_frame = 10 + SYSHOST_WARP_NEEDS_WAIT;
    w = syshost_warp_due();
    CHECK(w && !strcmp(w->id, "b2") && HAS("[warp] needs: b2: unlocks courses not run 1800 frames after they were queued"));
}

// ---- level select (12-15): the port's level table
static const char k_levels[] =
    "# test level table\n"
    "#build_id\t0102030405060708\n"
    "#id\tlabel\tpoint\tscene\tneeds\thelp\n"
    "first\tFirst level\t1:2\tLevelOne\t-\t-\n"
    "named\tNamed stage\tname:Castle\tCastle\tcourses\tOpens at the next course start\n";
static void t_levels_menu(void) {   // a normal run: the whole install, the menu's pick armed at the next due, arrival
    reset();
    SyshostWarpPort p = port2(th_tmpdir());
    p.levels = k_levels;
    const SetdescList *l = syshost_warp_level_settings(k_levels);   // (the menu first, as core/port does)
    CHECK(l && l->count == 2 && !strcmp(l->owner, "syshost") && !strcmp(l->section, "level_select"));
    SetdescState st = {.size = sizeof st};
    CHECK(l->state(l->ctx, 0, &st) == SETDESC_OK && st.available == 0);
    CHECK(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU) == SETDESC_E_LOCKED);   // (no hooks before init)
    CHECK(!syshost_warp_init(&p, &g_be2));
    CHECK(syshost_warp_level_settings(k_levels) == l);   // (the same text: the same list)
    CHECK(g_installs == 1 && g_unl_installs == 0 && HAS("[warp] level select on (2 destinations, backend fake2)"));
    CHECK(HAS("[unlock] cheat rows on (2 rows, backend fake2)"));
    const SetdescItem *it = &l->items[1];
    CHECK(it->type == SETDESC_ACTION && (it->flags & SETDESC_F_NO_PERSIST) && !strcmp(it->key, "warp_named"));
    CHECK(!strcmp(it->page, "level_select") && !strcmp(it->label, "Named stage") && !strcmp(it->help, "Opens at the next course start"));
    CHECK(!strcmp(l->items[0].help, "First level") && l->items[0].player_help[0]);
    CHECK(l->state(l->ctx, 1, &st) == SETDESC_OK && st.available == 1 && st.pending == 0);
    CHECK(syshost_warp_due() == NULL);
    CHECK(l->set(l->ctx, 1, 1, SETDESC_ORIGIN_MENU) == SETDESC_OK && HAS("[warp] level select: named queued source=menu"));
    CHECK(l->state(l->ctx, 1, &st) == SETDESC_OK && st.pending == 1);
    g_frame = 10;
    CHECK(syshost_warp_due() == NULL);   // (its needs= unlock runs first)
    CHECK(HAS("[warp] armed: named (level 0:0 \"Castle\") source=menu needs courses"));
    const char *id = syshost_warp_unlock_due();
    CHECK(id && !strcmp(id, "courses"));
    syshost_warp_unlock_run(id);
    const SyshostWarpPoint *w = syshost_warp_due();
    CHECK(w && !strcmp(w->id, "named") && !strcmp(w->kind, "level") && !strcmp(w->key, "Castle"));
    syshost_warp_requested(w, "test");
    syshost_warp_scene_started("Castle");
    CHECK(HAS("[warp] scene changed: named -> Castle") && !HAS("[route] arrived"));
    CHECK(l->state(l->ctx, 1, &st) == SETDESC_OK && st.pending == 0);
    for (g_frame = 20; g_frame <= 20 + SYSHOST_WARP_ARRIVE_HOLD; g_frame++) syshost_warp_controllable(true);
    CHECK(HAS("[warp] arrived Castle controllable frame="));
    CHECK(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU) == SETDESC_OK);   // a second pick after the first arrived
    w = syshost_warp_due();
    CHECK(w && !strcmp(w->id, "first") && w->a == 1 && w->b == 2 && !strcmp(w->name, "LevelOne"));
}
static void t_levels_env_id(void) {   // the env and the bench routes name a level row by id
    reset();
    setenv("TW_WARP", "first@5", 1);
    setenv("TW_ROUTE", "bench", 1);
    setenv("TW_WARP_LIST", "1", 1);
    SyshostWarpPort p = port2(th_tmpdir());
    p.levels = k_levels;
    CHECK(syshost_warp_init(&p, &g_be2));
    CHECK(HAS("[warp] list: 2 levels") && HAS("[warp]   first\t1:2\tLevelOne\tFirst level\n"));
    CHECK(HAS("[warp] armed: first (level 1:2 \"LevelOne\") from frame 5") && HAS("[warp] level select on (2 destinations; backend installed by the warp)"));
    g_frame = 6;
    const SyshostWarpPoint *w = syshost_warp_due();
    CHECK(w && !strcmp(w->id, "first"));
    syshost_warp_requested(w, "test");
    syshost_warp_scene_started("LevelOne");
    CHECK(HAS("[route] arrived bench scene=LevelOne"));
    reset();
    setenv("TW_ROUTE", "first", 1);   // a route named after a level row arms it
    p = port2(th_tmpdir());
    p.levels = k_levels;
    CHECK(syshost_warp_init(&p, &g_be2) && HAS("[warp] armed: first (level 1:2"));
}
static void t_levels_gate_and_refusals(void) {
    reset();
    SyshostWarpPort p = port2(th_tmpdir());
    p.levels = k_levels;
    p.main_build[0] = 9;   // another main: the backend's gate and the table's are shut
    CHECK(!syshost_warp_init(&p, &g_be2) && g_installs == 0 && HAS("[warp] level select off: the loaded main 0902030405060708"));
    const SetdescList *l = syshost_warp_level_settings(k_levels);
    SetdescState st = {.size = sizeof st};
    CHECK(l && l->state(l->ctx, 0, &st) == SETDESC_OK && st.available == 0 && l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU) == SETDESC_E_LOCKED);
    static const uint8_t any[][8] = {{9, 2, 3, 4, 5, 6, 7, 8}};
    SyshostWarpBackend b = g_be2;   // the backend takes any build, the table does not: still off
    b.builds = any;
    reset();
    CHECK(!syshost_warp_init(&p, &b) && g_installs == 0 && HAS("level select off") && HAS("[unlock] cheat rows on"));
    reset();   // bad tables: one line, no list
    CHECK(syshost_warp_level_settings("a\tA\t1:2\t-\t-\t-\n") == NULL && HAS("no #build_id line"));
    CHECK(syshost_warp_level_settings("#build_id\t0102030405060708\nA b\tA\t1:2\t-\t-\t-\n") == NULL && HAS("line 2 column 1: id"));
    CHECK(syshost_warp_level_settings("#build_id\t0102030405060708\na\tA\t1:2\t-\t-\n") == NULL && HAS("5 columns, a row has 6"));
    CHECK(syshost_warp_level_settings("#build_id\t0102030405060708\na\tA\t1:2;3:4\t-\t-\t-\n") == NULL && HAS("column 3: point"));
    CHECK(syshost_warp_level_settings("#build_id\t0102\na\tA\t1:2\t-\t-\t-\n") == NULL && HAS("16 hex digits"));
    CHECK(syshost_warp_level_settings("#build_id\t0102030405060708\na\tA\t1:2\t-\t-\t-\na\tB\t1:3\t-\t-\t-\n") == NULL && HAS("used twice"));
    reset();   // needs= of an undeclared unlock: that row is off, the others stay
    static const char bad_needs[] = "#build_id\t0102030405060708\na\tA\t1:2\t-\tnope\t-\nb\tB\t1:3\t-\t-\t-\n";
    p = port2(th_tmpdir());
    p.levels = bad_needs;
    l = syshost_warp_level_settings(bad_needs);
    CHECK(!syshost_warp_init(&p, &g_be2) && HAS("[warp] level a off: needs nope is not a declared unlock"));
    CHECK(l->state(l->ctx, 0, &st) == SETDESC_OK && st.available == 0 && l->state(l->ctx, 1, &st) == SETDESC_OK && st.available == 1);
    CHECK(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU) == SETDESC_E_LOCKED);
    reset();   // a v2-size port has no levels: nothing read past its size
    p = port2(th_tmpdir());
    p.size = offsetof(SyshostWarpPort, levels);
    p.levels = k_levels;
    syshost_warp_level_settings(NULL);
    CHECK(!syshost_warp_init(&p, &g_be2) && !HAS("level select") && g_unl_installs == 1);
}
static const th_case cases[] = {
    TH_CASE(t_off_without_env, "docs/WARP.md"),
    TH_CASE(t_warp_table_point_arrives, "docs/WARP.md"),
    TH_CASE(t_route_name_arms_table_row, "docs/WARP.md"),
    TH_CASE(t_table_key_column, "docs/WARP.md"),
    TH_CASE(t_route_without_row_fails, "docs/WARP.md"),
    TH_CASE(t_retry_then_fail, "docs/WARP.md"),
    TH_CASE(t_build_mismatch_off, "docs/WARP.md"),
    TH_CASE(t_install_refused, "docs/WARP.md"),
    TH_CASE(t_backend_parse, "docs/WARP.md"),
    TH_CASE(t_route_scene, "docs/WARP.md"),
    TH_CASE(t_unlock, "docs/WARP.md"),
    TH_CASE(t_bad_port, "docs/WARP.md"),
    TH_CASE(t_v1_port_size, "docs/WARP.md"),
    TH_CASE(t_arrival_hold, "docs/WARP.md"),
    TH_CASE(t_arrival_timeout, "docs/WARP.md"),
    TH_CASE(t_unlock_rows_normal_run, "docs/WARP.md"),
    TH_CASE(t_unlock_rows_off, "docs/WARP.md"),
    TH_CASE(t_unlock_rows_menu_first, "docs/WARP.md"),
    TH_CASE(t_unlock_list_and_env, "docs/WARP.md"),
    TH_CASE(t_needs, "docs/WARP.md"),
    TH_CASE(t_levels_menu, "docs/WARP.md"),
    TH_CASE(t_levels_env_id, "docs/WARP.md"),
    TH_CASE(t_levels_gate_and_refusals, "docs/WARP.md"),
};
TH_MAIN(cases)
