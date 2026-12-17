// G0 (settings-env-scope, owner 12-07): every library settings list the port entry joins in one settings layer, with
// a default port table (no game rows): gfx-host's [video], sys-host's [audio] and [system], input-host's [input] and
// the setup's [setup] rows (without Build speed: sys-host's [system] has it, NXGLUE_SETUP_LIST_NO_JOBS). A key twice
// in one section or an env suffix twice across lists fails here, in the library, before any port sees
// "config-check: env suffix X twice": the port alias <P>_<X> is one flat name per port. Main 4c80bcc22 failed it with
// LANGUAGE in [video] (Menu language) and [system] (game language). SPDX-License-Identifier: MIT
#include "th.h"
#include <string.h>
#include "config.h"
#include "setdesc_conformance.h"
#include "gfxhost_settings.h"
#include "syshost.h"
#include "syshost_setdesc.h"
#include "inputhost_setdesc.h"
#include "switch_layout.h"
#include "nxglue_setup.h"

#define MAXL 16
static const SetdescList *all[MAXL];
static uint32_t nall;

// the entry's lists, in its order (core/port/src/defaults.c d_settings_init)
static void entry_lists(void) {
    nall = 0;
    uint32_t n = 0;
    const SetdescList *st = gfxhost_settings_static(&n);
    for (uint32_t i = 0; i < n && nall < MAXL; i++) all[nall++] = &st[i];
    const SetdescList *in = inputhost_setdesc_static(&inputhost_switch_layout);
    CHECK(in != NULL);
    all[nall++] = in;
    for (int s = 0; s < SYSHOST_MENU_SECTIONS; s++) {
        const SetdescList *sh = syshost_setdesc_static(s);
        CHECK(sh != NULL);
        all[nall++] = sh;
    }
    all[nall++] = nxglue_setup_settings(NXGLUE_SETUP_LIST_NO_JOBS);
}

static void t_entry_lists_aggregate(void) {
    entry_lists();
    cfg_reset_for_tests();
    for (uint32_t i = 0; i < nall; i++) CHECK(cfg_add_list(all[i], all[i] == all[nall - 1]) == 0);
    CHECK(cfg_check(stdout) == 0);
}
static void t_entry_lists_conformance(void) {
    entry_lists();
    SetdescConfOpts o;
    memset(&o, 0, sizeof o);
    o.out = stdout, o.name = "t_port_lists";
    CHECK(setdesc_conf_lists(all, nall, &o) == 0);
}
// both language rows are there, each with its own name and key: NXGLUE_GAME_LANGUAGE (system.game_language) the game's, NXGLUE_MENU_LANGUAGE (video.menu_language) the menu's
static void t_language_rows(void) {
    entry_lists();
    cfg_reset_for_tests();
    for (uint32_t i = 0; i < nall; i++) CHECK(cfg_add_list(all[i], 0) == 0);
    CHECK(cfg_env_known("GAME_LANGUAGE") == 1);
    CHECK(cfg_env_known("LANGUAGE") == 0);
    CHECK(cfg_env_known("MENU_LANGUAGE") == 1);
}
// The ini migration rows (S2L F1c): a saved fps_cap, hud_scale and the two language keys are read as their new keys,
// the new key's own line wins on either side of the old one, a cap of off leaves fps_target alone, and a save writes the
// new keys only.
static void migrate_case(const char *ini, const char *key, const char *want) {
    char path[600], buf[CFG_TEXT_SIZE];
    snprintf(path, sizeof path, "%s/migrate.ini", th_tmpdir());
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    fputs(ini, f);
    fclose(f);
    entry_lists();
    cfg_reset_for_tests();
    for (uint32_t i = 0; i < nall; i++) CHECK(cfg_add_list(all[i], all[i] == all[nall - 1]) == 0);
    CfgPort p;
    memset(&p, 0, sizeof p);
    p.size = sizeof p, p.prefix = "TMIG", p.ini_name = path;
    cfg_resolve(&p, NULL, 0, 0, NULL);
    CHECK(cfg_text(key, buf, sizeof buf) != NULL);
    if (strcmp(buf, want)) printf("FAIL migrate %s = '%s', want '%s' (ini: %s)\n", key, buf, want, ini);
    CHECK(!strcmp(buf, want));
}
static void t_ini_migration(void) {
    migrate_case("[video]\nfps_cap = 30\n", "video.fps_target", "30");
    migrate_case("[video]\nfps_cap = 30\nfps_target = 60\n", "video.fps_target", "60");
    migrate_case("[video]\nfps_target = 60\nfps_cap = 30\n", "video.fps_target", "60");
    migrate_case("[video]\nfps_cap = off\n", "video.fps_target", "auto");
    migrate_case("[video]\nhud_scale = 1.5\n", "video.hud_size", "medium");
    migrate_case("[video]\nhud_scale = 2\nhud_size = small\n", "video.hud_size", "small");
    migrate_case("[video]\nlanguage = de\n", "video.menu_language", "de");
    migrate_case("[system]\nlanguage = ja\n", "system.game_language", "ja");
    migrate_case("language = fr\n[video]\nhud = fps\n", "system.game_language", "fr");
    // a save writes the new keys and drops the old ones
    migrate_case("[video]\nfps_cap = 45\nlanguage = de\n[system]\nlanguage = ja\n", "video.fps_target", "45");
    CHECK(cfg_save_now() == 0);
    FILE *f = fopen(cfg_ini_path(), "r");
    CHECK(f != NULL);
    char line[512];
    int old = 0, nw = 0;
    while (f && fgets(line, sizeof line, f)) {
        if (!strncmp(line, "fps_cap", 7) || !strncmp(line, "language", 8)) old++;
        if (!strncmp(line, "fps_target = 45", 15) || !strncmp(line, "menu_language = de", 18) || !strncmp(line, "game_language = ja", 18)) nw++;
    }
    if (f) fclose(f);
    if (old || nw != 3) printf("FAIL migrate save: %d old keys, %d of 3 new keys\n", old, nw);
    CHECK(old == 0 && nw == 3);
}
// the check itself fails on a repeated suffix (a guard that cannot fail guards nothing)
static void t_repeat_fails(void) {
    static const SetdescItem a = {.size = sizeof(SetdescItem), .id = 1, .type = SETDESC_BOOL, .audience = SETDESC_AUD_PLAYER,
                                  .key = "x", .env = "DUP_X", .label = "X", .page = "system", .help = "x"};
    static const SetdescItem b = {.size = sizeof(SetdescItem), .id = 1, .type = SETDESC_BOOL, .audience = SETDESC_AUD_PLAYER,
                                  .key = "y", .env = "DUP_X", .label = "Y", .page = "system", .help = "y"};
    static const SetdescList la = {.size = sizeof(SetdescList), .version = NXGLUE_ABI, .owner = "ta", .section = "ta",
                                   .items = &a, .count = 1, .item_stride = sizeof(SetdescItem)};
    static const SetdescList lb = {.size = sizeof(SetdescList), .version = NXGLUE_ABI, .owner = "tb", .section = "tb",
                                   .items = &b, .count = 1, .item_stride = sizeof(SetdescItem)};
    cfg_reset_for_tests();
    CHECK(cfg_add_list(&la, 0) == 0 && cfg_add_list(&lb, 0) == 0);
    FILE *f = fopen("/dev/null", "w");
    CHECK(f && cfg_check(f) == 1);
    fclose(f);
    const SetdescList *two[2] = {&la, &lb};
    SetdescConfOpts o;
    memset(&o, 0, sizeof o);
    o.quiet = 1;
    CHECK(setdesc_conf_lists(two, 2, &o) != 0);
}

static const th_case cases[] = {
    TH_CASE(t_entry_lists_aggregate, "settings-env-scope (cfg_check over the entry's lists)"),
    TH_CASE(t_entry_lists_conformance, "settings-env-scope (setdesc_conf_lists)"),
    TH_CASE(t_language_rows, "settings-env-scope (GAME_LANGUAGE + MENU_LANGUAGE)"),
    TH_CASE(t_repeat_fails, "settings-env-scope (the guard fails on a repeat)"),
    TH_CASE(t_ini_migration, "S2L F1c ini migration rows (fps_cap, hud_scale, two languages)"),
};
TH_MAIN(cases)
