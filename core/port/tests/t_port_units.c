// G0: port units (ports-in-monorepo U1, CONTRACTS core/port 2.4): two fake units in one binary (the link's unit
// section), selection by code, by exe label and by the game folder's title id (a fake exefs/main.npdm), the "another
// port's game" message, the one-unit rule, --port taken out of argv by nxglue_app_main, and each unit's own HLE and
// reset rows in its own section (core/rt/binders/tests/unit_rows.c compiled twice: -DNXGLUE_UNIT=ua / ub); U2: the game
// folder's main build id against the unit's builds (refusal, rc 2), the run's profile file and the unit data folder
// (nxglue_port_unit_dir: its nxglue.profile becomes the profile file). SPDX-License-Identifier: MIT
#include "tp.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static NxgluePort port_a, port_b;
static char ran[64];
static int ran_argc;
static char *ran_argv[8];
static int run_rec(const NxglueUnit *u, int argc, char **argv) {
    snprintf(ran, sizeof ran, "%s", u->code);
    ran_argc = argc;
    for (int i = 0; i < argc && i < 8; i++) ran_argv[i] = argv[i];
    return 7;
}
static const NxglueUnit unit_a = {.size = sizeof(NxglueUnit), .abi = NXGLUE_ABI, .code = "ua", .port = &port_a, .run = run_rec,
                                  .module_aliases = ""};
static const NxglueUnit unit_b = {.size = sizeof(NxglueUnit), .abi = NXGLUE_ABI, .code = "ub", .port = &port_b, .run = run_rec,
                                  .module_aliases = ""};
__attribute__((used, section(NXGLUE_UNIT_SECTION))) static const NxglueUnit *const ref_a = &unit_a;
__attribute__((used, section(NXGLUE_UNIT_SECTION))) static const NxglueUnit *const ref_b = &unit_b;

// core/rt/binders/tests/unit_rows.c, once per unit
uint32_t unit_rows_ua(const char **name, int *reset_count);
uint32_t unit_rows_ub(const char **name, int *reset_count);
// core/port src/port_int.h (internal): what the entry reads
const char *nxglue_port__profile_path(void);
const char *nxglue_port__unit_dir_path(void);
const char *nxglue_port__list_library(void);

static char dir[256];
static void setup(void) {   // (each case runs on its own: th.h)
    port_a = tp_port(), port_b = tp_port();
    port_a.names.exe_label = "Tport-a", port_b.names.exe_label = "Tport-b";
    port_b.rt.title_id = 0x0100A5C00D162000ull;
    snprintf(dir, sizeof dir, "%s", th_tmpdir());
    setenv("XDG_CONFIG_HOME", dir, 1);   // (U3: the default game list folder stays in the test folder)
}
static void write_npdm(uint64_t title) {
    char p[300];
    snprintf(p, sizeof p, "%s/exefs", dir);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/exefs/main.npdm", dir);
    uint8_t buf[0x100] = {0};
    memcpy(buf, "META", 4);
    uint32_t off = 0x80;
    memcpy(buf + 0x70, &off, 4);
    memcpy(buf + 0x80, "ACI0", 4);
    memcpy(buf + 0x90, &title, 8);
    FILE *f = fopen(p, "wb");
    CHECK(f && fwrite(buf, 1, sizeof buf, f) == sizeof buf);
    if (f) fclose(f);
}

static void t_units_listed(void) {
    setup();
    uint32_t n = 0;
    const NxglueUnit *const *u = nxglue_app_units(&n);
    CHECKF(n == 2, "n=%u", n);
    bool a = false, b = false;
    for (uint32_t i = 0; i < n; i++) a |= u[i] == &unit_a, b |= u[i] == &unit_b;
    CHECK(a && b);
}
static void t_select(void) {
    setup();
    uint32_t n;
    const NxglueUnit *const *u = nxglue_app_units(&n);
    const NxglueUnit *other;
    const char *why;
    CHECK(nxglue_app_select(u, n, "ub", 0, &other, &why) == &unit_b && !other);
    CHECK(nxglue_app_select(u, n, "Tport-a", 0, &other, &why) == &unit_a);   // (the exe label)
    CHECK(nxglue_app_select(u, n, NULL, port_b.rt.title_id, &other, &why) == &unit_b);
    CHECK(nxglue_app_select(u, n, "ua", port_a.rt.title_id, &other, &why) == &unit_a);
    CHECK(nxglue_app_select(u, n, "ua", 0x0100000000999000ull, &other, &why) == &unit_a);   // (no unit's: the boot check logs it)
    CHECK(!nxglue_app_select(u, n, "ua", port_b.rt.title_id, &other, &why) && other == &unit_b && strstr(why, "another port"));
    CHECK(!nxglue_app_select(u, n, "zz", 0, &other, &why) && strstr(why, "no port of that code"));
    CHECK(!nxglue_app_select(u, n, NULL, 0, &other, &why) && strstr(why, "--port"));
    CHECK(!nxglue_app_select(u, n, NULL, 0x0100000000999000ull, &other, &why) && !other && strstr(why, "no port of this app"));
    CHECK(nxglue_app_select(u, 1, NULL, 0, &other, &why) == u[0]);   // one unit: that one, as a port executable
    CHECK(nxglue_app_select(u, 1, NULL, 0x0100000000999000ull, &other, &why) == u[0]);
    CHECK(!nxglue_app_select(NULL, 0, NULL, 0, &other, &why) && strstr(why, "no port"));
}
static void t_npdm(void) {
    setup();
    CHECK(nxglue_app_npdm_title_id(dir) == 0);   // (no exefs yet)
    write_npdm(port_b.rt.title_id);
    CHECK(nxglue_app_npdm_title_id(dir) == port_b.rt.title_id);
    CHECK(nxglue_app_npdm_title_id(NULL) == 0);
}
static void t_main(void) {
    setup();
    char a0[] = "app", a1[] = "--port", a2[] = "ua", a3[] = "--set", a4[] = "video.fullscreen=0", a5[] = "--windowed";
    char *v1[] = {a0, a1, a2, a3, a4, a5, NULL};
    CHECK(nxglue_app_main(6, v1) == 7 && !strcmp(ran, "ua") && ran_argc == 4);
    CHECK(!strcmp(ran_argv[1], "--set") && !strcmp(ran_argv[2], "video.fullscreen=0") && !strcmp(ran_argv[3], "--windowed"));
    char b1[] = "--port=ub";
    char *v2[] = {a0, b1, NULL};
    ran[0] = 0;
    CHECK(nxglue_app_main(2, v2) == 7 && !strcmp(ran, "ub") && ran_argc == 1);
    write_npdm(port_b.rt.title_id);
    char *v3[] = {a0, dir, NULL};   // the game folder (title id of b)
    ran[0] = 0;
    CHECK(nxglue_app_main(2, v3) == 7 && !strcmp(ran, "ub") && ran_argc == 2 && !strcmp(ran_argv[1], dir));
    char c1[] = "--build-dir";
    char *v4[] = {a0, c1, dir, NULL};
    ran[0] = 0;
    CHECK(nxglue_app_main(3, v4) == 7 && !strcmp(ran, "ub"));
    char *v5[] = {a0, a1, a2, dir, NULL};   // --port ua on b's game: refused, rc 2
    ran[0] = 0;
    CHECK(nxglue_app_main(4, v5) == 2 && !ran[0]);
    char *v6[] = {a0, a3, a4, NULL};          // two units, nothing named, other options: refused, rc 2
    CHECK(nxglue_app_main(3, v6) == 2 && !ran[0]);
    char *v7[] = {a0, NULL};                  // nothing at all (U3): the game list, in the first unit's window
    CHECK(nxglue_app_main(1, v7) == 7 && !strcmp(ran, "ua") && ran_argc == 3 && !strcmp(ran_argv[1], "--data-root"));
}
static void write_nso(const uint8_t id[8]) {
    char p[300];
    snprintf(p, sizeof p, "%s/exefs", dir);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/exefs/main", dir);
    uint8_t buf[0x100] = {0};
    memcpy(buf, "NSO0", 4);
    memcpy(buf + 0x40, id, 8);
    FILE *f = fopen(p, "wb");
    CHECK(f && fwrite(buf, 1, sizeof buf, f) == sizeof buf);
    if (f) fclose(f);
}
static void t_build(void) {
    setup();
    static const NxrtBuildId builds[2] = {{.id = {1, 2, 3, 4, 5, 6, 7, 8}, .version = "1.0.0"},
                                          {.id = {9, 9, 9, 9, 9, 9, 9, 9}, .version = "1.2.0"}};
    port_b.rt.builds = builds, port_b.rt.nbuilds = 2;
    uint8_t got[8], other[8] = {7, 7, 7, 7, 7, 7, 7, 7};
    CHECK(nxglue_app_main_build_id(dir, got) == -1);   // (no exefs/main)
    CHECK(nxglue_app_main_build_id(NULL, got) == -1);
    write_nso(builds[1].id);
    CHECK(nxglue_app_main_build_id(dir, got) == 0 && !memcmp(got, builds[1].id, 8));
    CHECK(nxglue_app_build_known(&unit_b, got) && !nxglue_app_build_known(&unit_b, other));
    port_a.rt.nbuilds = 0;
    CHECK(nxglue_app_build_known(&unit_a, other));   // (a unit without a build table: the entry decides)
    write_npdm(port_b.rt.title_id);
    char a0[] = "app", a1[] = "--port", a2[] = "ub";
    char *v1[] = {a0, a1, a2, dir, NULL};   // b's game, a build b plays
    ran[0] = 0;
    CHECK(nxglue_app_main(4, v1) == 7 && !strcmp(ran, "ub"));
    write_nso(other);                        // b's game, a build b does not play: refused, rc 2
    char *v2[] = {a0, a1, a2, dir, NULL};
    ran[0] = 0;
    CHECK(nxglue_app_main(4, v2) == 2 && !ran[0]);
    char *v3[] = {a0, dir, NULL};            // (by title id: the same check)
    ran[0] = 0;
    CHECK(nxglue_app_main(2, v3) == 2 && !ran[0]);
}
static void t_unit_dir(void) {
    setup();
    char d[400], p[460], got[1024];
    CHECK(nxglue_app_unit_dir(&unit_a, got, sizeof got) == -1 && !got[0]);   // (the test binary has no share/nxglue/ports/ua)
    CHECK(nxglue_port_unit_dir(NULL) == 0 && nxglue_port_profile_file(NULL) == 0);
    snprintf(d, sizeof d, "%s/unit-ua", dir);
    mkdir(d, 0755);
    CHECK(nxglue_port_unit_dir(d) == 0);     // no nxglue.profile there: the profile file stays the default
    CHECK(!nxglue_port__profile_path() && nxglue_port__unit_dir_path() && !strcmp(nxglue_port__unit_dir_path(), d));
    snprintf(p, sizeof p, "%s/nxglue.profile", d);
    FILE *f = fopen(p, "w");
    CHECK(f != NULL);
    if (f) fputs("[port]\n", f), fclose(f);
    CHECK(nxglue_port_unit_dir(d) == 0);     // with one: it becomes the run's profile file
    CHECK(nxglue_port__profile_path() && !strcmp(nxglue_port__profile_path(), p));
    char big[1100];
    memset(big, 'x', sizeof big - 1), big[sizeof big - 1] = 0;
    CHECK(nxglue_port_unit_dir(big) == -1);  // too long: nothing changes
    CHECK(nxglue_port_unit_dir(NULL) == 0 && nxglue_port_profile_file(NULL) == 0);
}
static void t_rows(void) {
    setup();
    const char *na = NULL, *nb = NULL;
    int ra = 0, rb = 0;
    CHECK(unit_rows_ua(&na, &ra) == 1 && na && !strcmp(na, "row_of_ua") && ra == 1);
    CHECK(unit_rows_ub(&nb, &rb) == 2 && nb && !strcmp(nb, "row_of_ub") && rb == 0);
}

// ---- U3: the game list (identification from the dump's own title id + build id, the registry, the command line)
static const NxrtBuildId b_builds[2] = {{.id = {1, 2, 3, 4, 5, 6, 7, 8}, .version = "1.0.0"},
                                        {.id = {9, 9, 9, 9, 9, 9, 9, 9}, .version = "1.2.0"}};
static bool has_msg(const NxglueAppGame *g, const char *s) {
    for (uint32_t i = 0; i < g->n_msg; i++) if (strstr(g->msg[i], s)) return true;
    return false;
}
static void t_identify(void) {
    setup();
    port_b.rt.builds = b_builds, port_b.rt.nbuilds = 2;
    uint32_t n;
    const NxglueUnit *const *u = nxglue_app_units(&n);
    static NxglueAppGame g;
    char probe[300], nested[300], p[400];
    snprintf(probe, sizeof probe, "%s/probe", dir);
    CHECK(nxglue_app_identify(u, n, NULL, probe, &g) == NXGLUE_APP_GAME_E_NOT_FOUND);
    CHECK(nxglue_app_identify(u, n, "/nonexistent/u3", probe, &g) == NXGLUE_APP_GAME_E_NOT_FOUND && g.n_msg);
    CHECK(nxglue_app_identify(u, n, dir, probe, &g) == NXGLUE_APP_GAME_E_NOT_FOUND && has_msg(&g, "exefs"));   // (no exefs)
    CHECK(nxglue_app_identify(u, n, dir, probe, NULL) == NXGLUE_APP_GAME_E_INVALID);
    // corrupt dumps: exefs/ with no main.npdm, a main.npdm that is not META, an exefs/main that is not an NSO
    snprintf(p, sizeof p, "%s/exefs", dir);
    mkdir(p, 0755);
    CHECKF(nxglue_app_identify(u, n, dir, probe, &g) == NXGLUE_APP_GAME_E_DAMAGED && has_msg(&g, "main.npdm"), "st %d", g.status);
    snprintf(p, sizeof p, "%s/exefs/main.npdm", dir);
    FILE *f = fopen(p, "wb");
    CHECK(f != NULL);
    if (f) fputs("garbage, not a META header at all ...........................................................................................", f), fclose(f);
    CHECK(nxglue_app_identify(u, n, dir, probe, &g) == NXGLUE_APP_GAME_E_DAMAGED);
    write_npdm(port_b.rt.title_id);
    CHECK(nxglue_app_identify(u, n, dir, probe, &g) == NXGLUE_APP_GAME_E_DAMAGED && has_msg(&g, "exefs/main"));   // (no main)
    snprintf(p, sizeof p, "%s/exefs/main", dir);
    f = fopen(p, "wb");
    if (f) fputs("ELF? no", f), fclose(f);
    CHECK(nxglue_app_identify(u, n, dir, probe, &g) == NXGLUE_APP_GAME_E_DAMAGED);
    // the unit's title, a build it plays: found, by the dump's own ids (the folder's name means nothing)
    write_nso(b_builds[1].id);
    CHECKF(nxglue_app_identify(u, n, dir, probe, &g) == NXGLUE_APP_GAME_OK, "st %d", g.status);
    CHECK(g.unit == &unit_b && !strcmp(g.code, "ub") && g.version && !strcmp(g.version, "1.2.0") && g.title_id == port_b.rt.title_id);
    CHECK(!strcmp(g.root, dir) && !strcmp(g.dump, dir));
    // another version: refused, naming the versions the port plays
    static const uint8_t other[8] = {7, 7, 7, 7, 7, 7, 7, 7};
    write_nso(other);
    CHECK(nxglue_app_identify(u, n, dir, probe, &g) == NXGLUE_APP_GAME_E_VERSION && g.unit == &unit_b);
    CHECK(has_msg(&g, "1.0.0, 1.2.0") && has_msg(&g, "0707070707070707"));
    // an unsupported title; an update's own id (the base game is what is played)
    write_npdm(0x0100000000999000ull);
    CHECK(nxglue_app_identify(u, n, dir, probe, &g) == NXGLUE_APP_GAME_E_UNSUPPORTED && !g.unit && has_msg(&g, "0100000000999000"));
    write_npdm(port_b.rt.title_id + 0x800);
    CHECK(nxglue_app_identify(u, n, dir, probe, &g) == NXGLUE_APP_GAME_E_UPDATE_ONLY && !strcmp(g.code, "ub"));
    // a dump two levels below the folder given
    write_npdm(port_b.rt.title_id);
    write_nso(b_builds[0].id);
    snprintf(nested, sizeof nested, "%s/up", dir);
    mkdir(nested, 0755);
    snprintf(p, sizeof p, "%s/up/My Games", dir);
    mkdir(p, 0755);
    char moved[460];
    snprintf(moved, sizeof moved, "%s/up/My Games/dump", dir);
    char ex[300];
    snprintf(ex, sizeof ex, "%s/exefs", dir);
    mkdir(moved, 0755);
    snprintf(p, sizeof p, "%s/exefs", moved);
    CHECK(rename(ex, p) == 0);
    CHECK(nxglue_app_identify(u, n, nested, probe, &g) == NXGLUE_APP_GAME_OK && !strcmp(g.root, moved) && !strcmp(g.version, "1.0.0"));
    // a game file without sys-host's reader (this test links none): a plain message, never a crash
    snprintf(p, sizeof p, "%s/game.nsp", dir);
    f = fopen(p, "wb");
    if (f) fputs("PFS0", f), fclose(f);
    CHECK(nxglue_app_identify(u, n, p, probe, &g) == NXGLUE_APP_GAME_E_PACKAGED && g.n_msg);
}
static void t_registry(void) {
    setup();
    char lib[400], got[1100];
    snprintf(lib, sizeof lib, "%s/lib", dir);
    CHECK(nxglue_app_library_dir(lib, got, sizeof got) == 0 && !strcmp(got, lib));
    static NxglueAppGame g, rows[8];
    CHECK(nxglue_app_games_load(lib, rows, 8) == 0);
    memset(&g, 0, sizeof g);
    snprintf(g.code, sizeof g.code, "ub");
    g.title_id = port_b.rt.title_id;
    memcpy(g.build, b_builds[1].id, 8);
    g.version = "1.2.0";
    snprintf(g.dump, sizeof g.dump, "/games/b dump");
    snprintf(g.title, sizeof g.title, "Game B");
    CHECK(nxglue_app_games_put(lib, &g) == 0);
    snprintf(g.code, sizeof g.code, "ua");
    CHECK(nxglue_app_games_put(lib, &g) == 0);
    snprintf(g.code, sizeof g.code, "ub");
    snprintf(g.dump, sizeof g.dump, "/games/b again");
    CHECK(nxglue_app_games_put(lib, &g) == 0);   // (one row per port: replaced)
    CHECK(nxglue_app_games_load(lib, rows, 8) == 2);
    CHECK(!strcmp(rows[0].code, "ub") && !strcmp(rows[0].dump, "/games/b again") && !strcmp(rows[0].title, "Game B"));
    CHECK(!strcmp(rows[0].version_text, "1.2.0") && !memcmp(rows[0].build, b_builds[1].id, 8) && rows[0].title_id == port_b.rt.title_id);
    CHECK(!strcmp(rows[1].code, "ua"));
}
static void t_cli(void) {
    setup();
    port_b.rt.builds = b_builds, port_b.rt.nbuilds = 2;
    char lib[400], game[400], a0[] = "app", a1[] = "--library", a2[] = "--add-game", a3[] = "--no-build", a4[] = "--games";
    snprintf(lib, sizeof lib, "%s/lib", dir);
    snprintf(game, sizeof game, "%s/g", dir);
    mkdir(game, 0755);
    char *keep = dir;   // (write_npdm / write_nso write into `dir`)
    char save[256];
    snprintf(save, sizeof save, "%s", keep);
    snprintf(dir, sizeof dir, "%s", game);
    write_npdm(0x0100000000999000ull);
    write_nso(b_builds[1].id);
    char *v1[] = {a0, a1, lib, a2, game, a3, NULL};   // unsupported: not added, rc 3 (SYSHOST_EXIT_NO_GAMEDATA), no unit ran
    ran[0] = 0;
    CHECK(nxglue_app_main(6, v1) == 3 && !ran[0]);
    static NxglueAppGame rows[8];
    CHECK(nxglue_app_games_load(lib, rows, 8) == 0);
    write_npdm(port_b.rt.title_id);
    char *v2[] = {a0, a1, lib, a2, game, a3, NULL};   // b's game: added, rc 0, still no unit run (--no-build)
    CHECK(nxglue_app_main(6, v2) == 0 && !ran[0]);
    CHECK(nxglue_app_games_load(lib, rows, 8) == 1 && !strcmp(rows[0].code, "ub") && !strcmp(rows[0].version_text, "1.2.0"));
    char *v3[] = {a0, a1, lib, a4, NULL};
    CHECK(nxglue_app_main(4, v3) == 0 && !ran[0]);
    // `app` alone: the game list in the first unit's window (its own data root under the list folder)
    char *v4[] = {a0, a1, lib, NULL};
    CHECK(nxglue_app_main(3, v4) == 7 && !strcmp(ran, "ua") && ran_argc == 3 && !strcmp(ran_argv[1], "--data-root"));
    CHECK(strstr(ran_argv[2], "/lib/list") && nxglue_port__list_library() && !strcmp(nxglue_port__list_library(), lib));
    // `app --data-root d` (the game list launcher, owner walk 12-10): still the list; d is the list's own root, the
    // registry stays in the library folder; window flags and --list-settings (the launcher --check) ride along
    char a5[] = "--data-root", a6[] = "--fullscreen", a7[] = "--list-settings", droot[400];
    snprintf(droot, sizeof droot, "%s/data", save);
    char *v5[] = {a0, a5, droot, NULL};
    ran[0] = 0;
    CHECK(nxglue_app_main(3, v5) == 7 && !strcmp(ran, "ua") && ran_argc == 3 && !strcmp(ran_argv[1], "--data-root"));
    CHECK(!strcmp(ran_argv[2], droot) && nxglue_port__list_library() && strcmp(nxglue_port__list_library(), lib));
    char *v6[] = {a0, a1, lib, a5, droot, a6, a7, NULL};
    ran[0] = 0;
    CHECK(nxglue_app_main(7, v6) == 7 && !strcmp(ran, "ua") && ran_argc == 5 && !strcmp(ran_argv[2], droot));
    CHECK(!strcmp(ran_argv[3], "--fullscreen") && !strcmp(ran_argv[4], "--list-settings"));
    CHECK(!strcmp(nxglue_port__list_library(), lib));
    char *v7[] = {a0, a5, droot, game, NULL};   // a game folder as well: that game's port runs, not the list
    ran[0] = 0;
    CHECK(nxglue_app_main(4, v7) == 7 && !strcmp(ran, "ub") && !strcmp(ran_argv[1], "--data-root"));
    snprintf(dir, sizeof dir, "%s", save);
}
// 12-10 owner walk (rock5 ROCKNIX, Hat Trick from the list): Add game through a symlinked path, run from another
// working directory: the registry row and the run's --dump are the real absolute folder (its romfs/ opens from any cwd),
// and the game's data root is <list root>/games/<code>, absolute and never the app's install folder (CONTRACTS 2.5)
static void t_list_run(void) {
    setup();
    port_b.rt.builds = b_builds, port_b.rt.nbuilds = 2;
    char save[256], real[400], link[400], other[400], romfs[460], cwd0[1024];
    snprintf(save, sizeof save, "%s", dir);
    CHECK(getcwd(cwd0, sizeof cwd0) != NULL);
    snprintf(real, sizeof real, "%s/games-external", save);
    mkdir(real, 0755);
    snprintf(dir, sizeof dir, "%s/games-external/g", save);   // (write_npdm / write_nso write into `dir`)
    mkdir(dir, 0755);
    write_npdm(port_b.rt.title_id);
    write_nso(b_builds[1].id);
    snprintf(romfs, sizeof romfs, "%s/romfs", dir);
    mkdir(romfs, 0755);
    snprintf(link, sizeof link, "%s/roms", save);   // (ROCKNIX: /storage/roms -> /storage/games-external/roms)
    CHECK(symlink(real, link) == 0);
    snprintf(other, sizeof other, "%s/elsewhere", save);
    mkdir(other, 0755);
    CHECK(chdir(save) == 0);
    char a0[] = "app", a1[] = "--library", a2[] = "--add-game", a3[] = "--no-build", a4[] = "--data-root";
    char rlib[] = "lib", rgame[] = "roms/g", rdata[] = "data";   // (all relative to the start folder)
    char *v1[] = {a0, a1, rlib, a2, rgame, a3, NULL};
    ran[0] = 0;
    CHECK(nxglue_app_main(6, v1) == 0 && !ran[0]);
    static NxglueAppGame rows[8];
    char lib[400], want[1024];
    snprintf(lib, sizeof lib, "%s/lib", save);
    CHECK(realpath(dir, want) != NULL);
    CHECK(nxglue_app_games_load(lib, rows, 8) == 1 && !strcmp(rows[0].code, "ub"));
    CHECK(rows[0].dump[0] == '/' && !strcmp(rows[0].dump, want));   // (absolute, the symlink resolved)
    // the list, started from the start folder with a relative --data-root; the game then runs from another cwd
    char *v2[] = {a0, a1, rlib, a4, rdata, NULL};
    ran[0] = 0;
    CHECK(nxglue_app_main(5, v2) == 7 && !strcmp(ran, "ua") && ran_argv[2][0] == '/');
    CHECK(chdir(other) == 0);
    char exe[1024], *av[16];
    ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    CHECK(k > 0);
    exe[k > 0 ? k : 0] = 0;
    int n = nxglue_app__unit_argv(exe, "ub", rows[0].dump, av, 16);
    CHECK(n == 7 && !strcmp(av[1], "--port") && !strcmp(av[2], "ub") && !strcmp(av[3], "--data-root") && !strcmp(av[5], "--dump"));
    char droot[600];
    char rsave[1024];   // (getcwd / realpath name the real folder)
    CHECK(realpath(save, rsave) != NULL);
    snprintf(droot, sizeof droot, "%s/data/games/ub", rsave);
    CHECK(!strcmp(av[4], droot));                               // <list root>/games/<code>, absolute
    char *s = strrchr(exe, '/');
    if (s) *s = 0;
    CHECK(strncmp(av[4], exe, strlen(exe)) != 0);               // never the install (the executable's) folder
    CHECK(!strcmp(av[6], want));
    char p[1200];
    struct stat st;
    snprintf(p, sizeof p, "%s/romfs", av[6]);
    CHECK(stat(p, &st) == 0 && S_ISDIR(st.st_mode));           // the game's RomFS folder opens from another cwd
    // a relative dump (as a launcher's), resolved now: absolute; no --data-root on the list: <library>/list/games/<code>
    CHECK(chdir(save) == 0);
    char *v3[] = {a0, a1, rlib, NULL};
    ran[0] = 0;
    CHECK(nxglue_app_main(3, v3) == 7 && !strcmp(ran, "ua"));
    n = nxglue_app__unit_argv(exe, "ub", "roms/g", av, 16);
    snprintf(droot, sizeof droot, "%s/lib/list/games/ub", rsave);
    CHECK(n == 7 && !strcmp(av[4], droot) && !strcmp(av[6], want));
    CHECK(chdir(cwd0) == 0);
    snprintf(dir, sizeof dir, "%s", save);
}
// the app's guest windows (owner 12-13: one executable holds A64 and A32 units): the A64 units' windows (same start,
// different ends) are one range, never two overlapping reservations; an A32 unit's low 4 GB is a range of its own
static void t_window(void) {
    setup();
    port_a.rt.layout.guest_lo = 0x7000000000ull, port_a.rt.layout.guest_hi = 0x7320000000ull;
    port_b.rt.layout.guest_lo = 0x7000000000ull, port_b.rt.layout.guest_hi = 0x75e0000000ull;
    uint64_t lo[4] = {1, 1, 1, 1}, hi[4] = {1, 1, 1, 1};
    const NxgluePort *p = NULL;
    int k = nxglue_app__guest_windows(lo, hi, 4, &p);
    CHECK(p == &port_a || p == &port_b);
    CHECKF(k == 1 && lo[0] == 0x7000000000ull && hi[0] == 0x75e0000000ull, "k=%d lo=%llx hi=%llx", k, (unsigned long long)lo[0],
           (unsigned long long)hi[0]);
    port_b.rt.layout.guest_lo = 0x6800000000ull, port_b.rt.layout.guest_hi = 0x7100000000ull;
    k = nxglue_app__guest_windows(lo, hi, 4, &p);
    CHECK(k == 1 && lo[0] == 0x6800000000ull && hi[0] == 0x7320000000ull);
    port_b.rt.layout.guest_lo = 0x00200000ull, port_b.rt.layout.guest_hi = 0x100000000ull;   // (an A32 unit: NXRT_LAYOUT_A32)
    k = nxglue_app__guest_windows(lo, hi, 4, &p);
    CHECKF(k == 2 && lo[0] == 0x00200000ull && hi[0] == 0x100000000ull && lo[1] == 0x7000000000ull && hi[1] == 0x7320000000ull,
           "k=%d %llx-%llx %llx-%llx", k, (unsigned long long)lo[0], (unsigned long long)hi[0], (unsigned long long)lo[1],
           (unsigned long long)hi[1]);
    CHECK(nxglue_app__guest_windows(lo, hi, 1, &p) == -1);   // (more windows than room)
    // more units than room, but overlapping: room bounds the merged ranges, not the units (12-13: 19 units, cap 8, FATAL)
    port_b.rt.layout.guest_lo = 0x7000000000ull, port_b.rt.layout.guest_hi = 0x75e0000000ull;
    k = nxglue_app__guest_windows(lo, hi, 1, &p);
    CHECKF(k == 1 && lo[0] == 0x7000000000ull && hi[0] == 0x75e0000000ull, "k=%d", k);
    // a later window that bridges two earlier ones merges all three into one
    port_a.rt.layout.guest_lo = 0x7400000000ull, port_a.rt.layout.guest_hi = 0x7500000000ull;
    port_b.rt.layout.guest_lo = 0x7000000000ull, port_b.rt.layout.guest_hi = 0x7100000000ull;
    k = nxglue_app__guest_windows(lo, hi, 4, &p);
    CHECK(k == 2 && lo[0] == 0x7000000000ull && hi[0] == 0x7100000000ull && lo[1] == 0x7400000000ull);
}
static const th_case cases[] = {
    TH_CASE(t_units_listed, "CONTRACTS core/port 2.4 (unit section)"), TH_CASE(t_select, "CONTRACTS core/port 2.4 (selection)"),
    TH_CASE(t_npdm, "CONTRACTS core/port 2.4 (title id)"), TH_CASE(t_main, "CONTRACTS core/port 2.4 (--port, main)"),
    TH_CASE(t_rows, "CONTRACTS core/port 2.4 (unit sections), guest-lifter r17"),
    TH_CASE(t_build, "CONTRACTS core/port 2.4 (build id check, U2)"), TH_CASE(t_unit_dir, "CONTRACTS core/port 2.4 (unit folder, U2)"),
    TH_CASE(t_identify, "CONTRACTS core/port 2.5 (identify a dump, U3)"), TH_CASE(t_registry, "CONTRACTS core/port 2.5 (games.tsv, U3)"),
    TH_CASE(t_cli, "CONTRACTS core/port 2.5 (--add-game, --games, list mode, U3)"),
    TH_CASE(t_list_run, "CONTRACTS core/port 2.5 (a game the list starts: absolute dump, data root outside the install)"),
    TH_CASE(t_window, "CONTRACTS core/port 2.4 (the guest windows: A64 units merged, an A32 unit its own)"),
};
TH_MAIN(cases)
