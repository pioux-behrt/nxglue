// G0: NxgluePort.values (CONTRACTS core/port 6.6, SHAPE game-values) and NxgluePort.text_driver (6.7, SHAPE text-crawl): the field checks (rc 2 at the entry); a table with
// one toggle write row (with an off value) and one hook row as settings rows in the aggregator (ini, --list-settings),
// its address rows locked until kernel ready and then open for the right build, the write under the game tick, the off
// value restored once, the hook row read with nxrt_cheat_get; a wrong build ID keeps the address rows locked; a shorter
// struct and a port without a table change nothing. SPDX-License-Identifier: MIT
#include "tp.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "config.h"
#include "nxglue_cheats.h"

static char why[300];
static int check(const NxgluePort *p) { NxgluePortLink l = tp_link(); why[0] = 0; return nxglue_port_check(p, &l, why, sizeof why); }

static uint8_t mem[0x100];   // the fake main module (a guest address is a host address in core/rt's tests)
static const uint8_t BUILD[8] = {0x9f, 0x22, 0x1e, 0x1a, 0xfa, 0x65, 0xba, 0x54};
static const uint8_t OTHER[8] = {1, 2, 3, 4, 5, 6, 7, 8};
static int playing = 1;
static int in_play(void *ctx) { (void)ctx; return playing; }
static const char TABLE[] =
    "# a hand-written test table\n"
    "#build_id\t9f221e1afa65ba54\n"
    "#section game\n"
    "alt_move\tgameplay\ttoggle\tAlt movement\t-\t0\tyes\twrite:module.main+0x40:f32:1.5:0.5\tMoves differently\n"
    "fov\tgameplay\trange\tField of view\t40..90\t60\tyes\thook\tThe camera's field of view\n";

static NxgluePort values_port(void) {
    NxgluePort p = tp_port();
    p.values = (NxgluePortValues){.table = TABLE, .in_play = in_play};
    return p;
}

static char ini[256];
static int resolve(const NxgluePort *p, const char *ini_text) {
    cfg_reset_for_tests();
    nxglue_port__values_reset_for_tests();
    snprintf(ini, sizeof ini, "/tmp/t_port_values_%d.ini", (int)getpid());
    unlink(ini);
    if (ini_text) { FILE *f = fopen(ini, "w"); CHECK(f); fputs(ini_text, f); fclose(f); }
    static CfgPort cp;
    cp = (CfgPort){.size = sizeof cp, .prefix = "TPORT", .ini_name = ini};
    if (nxglue_port__values_add(p)) return -1;
    int r = cfg_resolve(&cp, NULL, 0, 1, (char *[]){"t", NULL});
    nxglue_port__values_bind();
    return r;
}

static void t_check(void) {
    NxgluePort p = values_port();
    CHECKF(check(&p) == 0, "%s", why);
    p = values_port();
    p.values.table = NULL;                         // callbacks without a table
    CHECK(check(&p) && strstr(why, "without a table"));
    p.values.in_play = NULL;                       // all 0: fine
    CHECKF(check(&p) == 0, "%s", why);
    p = values_port();
    p.values.table = "";
    CHECK(check(&p) && strstr(why, "empty"));
    char *big = malloc(NXGLUE_PORT_VALUES_MAX_BYTES + 2); CHECK(big);
    memset(big, '#', NXGLUE_PORT_VALUES_MAX_BYTES + 1); big[NXGLUE_PORT_VALUES_MAX_BYTES + 1] = 0;
    p.values.table = big;
    CHECK(check(&p) && strstr(why, "bytes"));
    free(big);
    p = values_port();
    p.size = (uint32_t)offsetof(NxgluePort, values);   // a shorter struct: the field reads 0
    CHECK(nxglue_port__values(&p) == NULL);
}

static void t_rows_tick_off(void) {
    NxgluePort p = values_port();
    CHECK_EQ(resolve(&p, "[game]\nfov = 75\nalt_move = 1\n"), 0);
    CHECK(nxglue_port__values_on());
    // the rows in the aggregator: [game] section, the table's pages, the ini value in
    CHECK(!strcmp(nxrt_cheats_list()->section, "game"));
    int32_t cv = -1; CHECK_EQ(cfg_get("game.fov", &cv), 0); CHECK_EQ(cv, 75);
    CHECK_EQ(cfg_get("game.alt_move", &cv), 0); CHECK_EQ(cv, 1);
    char lp[256]; snprintf(lp, sizeof lp, "/tmp/t_port_values_%d.list", (int)getpid());
    FILE *lf = fopen(lp, "w+"); CHECK(lf);
    cfg_list_settings(lf); fflush(lf); rewind(lf);
    char buf[8192]; size_t nb = fread(buf, 1, sizeof buf - 1, lf); buf[nb] = 0; fclose(lf); unlink(lp);
    CHECKF(strstr(buf, "[game]") && strstr(buf, "\nalt_move ") && strstr(buf, "\nfov "), "%s", buf);
    int32_t h_fov = nxrt_cheat_handle("fov"), h_move = nxrt_cheat_handle("alt_move");
    CHECK(h_fov >= 0 && h_move >= 0);
    CHECK_EQ(nxrt_cheat_get(h_fov), 75);           // a plain hook row: in effect at once
    // before kernel ready: the write row is locked (the build is not known), nothing is written
    const SetdescList *l = nxrt_cheats_list();
    SetdescState s = {.size = sizeof s};
    CHECK_EQ(l->state(l->ctx, (uint32_t)h_move, &s), SETDESC_OK); CHECK_EQ(s.locked, 1);
    memset(mem, 0, sizeof mem);
    nxglue_port__values_tick();
    float f; memcpy(&f, mem + 0x40, 4); CHECK(f == 0.0f);
    // kernel ready, the right build: open; the values the settings layer stored stay
    nxglue_port__values_boot(BUILD, 8, (uint64_t)(uintptr_t)mem);
    CHECK(nxrt_cheats_list() == l);
    CHECK_EQ(l->state(l->ctx, (uint32_t)h_move, &s), SETDESC_OK); CHECK_EQ(s.locked, 0);
    CHECK_EQ(nxrt_cheat_get(h_fov), 75);
    CHECK_EQ(nxrt_cheat_get(h_move), 1);
    playing = 0; nxglue_port__values_tick();       // not in play: no write
    memcpy(&f, mem + 0x40, 4); CHECK(f == 0.0f);
    playing = 1; nxglue_port__values_tick();
    memcpy(&f, mem + 0x40, 4); CHECK(f == 1.5f);
    // off: the game's own value back, once
    CHECK_EQ(l->set(l->ctx, (uint32_t)h_move, 0, SETDESC_ORIGIN_MENU), SETDESC_OK);
    nxglue_port__values_tick();
    memcpy(&f, mem + 0x40, 4); CHECK(f == 0.5f);
    memset(mem, 0, sizeof mem); nxglue_port__values_tick();
    memcpy(&f, mem + 0x40, 4); CHECK(f == 0.0f);
    // a menu change of the hook row reaches nxrt_cheat_get
    CHECK_EQ(l->set(l->ctx, (uint32_t)h_fov, 50, SETDESC_ORIGIN_MENU), SETDESC_OK);
    CHECK_EQ(nxrt_cheat_get(h_fov), 50);
    unlink(ini);
}

static void t_wrong_build(void) {
    NxgluePort p = values_port();
    CHECK_EQ(resolve(&p, "[game]\nalt_move = 1\n"), 0);
    nxglue_port__values_boot(OTHER, 8, (uint64_t)(uintptr_t)mem);
    const SetdescList *l = nxrt_cheats_list();
    int32_t h_move = nxrt_cheat_handle("alt_move"), h_fov = nxrt_cheat_handle("fov");
    SetdescState s = {.size = sizeof s};
    CHECK_EQ(l->state(l->ctx, (uint32_t)h_move, &s), SETDESC_OK); CHECK_EQ(s.locked, 1);
    CHECK(!strcmp(nxrt_cheats_note(), "Cheats need game build 9f221e1afa65ba54"));
    const SetdescItem *it = SETDESC_ITEM_AT(l, (uint32_t)h_move);
    CHECK(it->player_help && !strcmp(it->player_help, nxrt_cheats_note()));   // the note on the locked row
    CHECK_EQ(nxrt_cheat_get(h_move), 0);
    CHECK_EQ(l->set(l->ctx, (uint32_t)h_move, 1, SETDESC_ORIGIN_MENU), (uint64_t)SETDESC_E_LOCKED);
    memset(mem, 0, sizeof mem); nxglue_port__values_tick();
    float f; memcpy(&f, mem + 0x40, 4); CHECK(f == 0.0f);
    CHECK_EQ(nxrt_cheat_get(h_fov), 60);           // a plain hook row keeps working
    unlink(ini);
}

static void t_none(void) {
    NxgluePort p = tp_port();
    CHECK_EQ(resolve(&p, NULL), 0);
    CHECK(!nxglue_port__values_on());
    CHECK(nxrt_cheats_list() == NULL);
    nxglue_port__values_boot(BUILD, 8, 0); nxglue_port__values_tick();   // no table: nothing
    p = values_port();
    p.values.table = "a\tcheats\ttoggle\tX\t-\t0\tyes\tcall\t-\n";   // `call` without apply: the parse refuses it
    CHECK_EQ(resolve(&p, NULL), -1);
    CHECK(!nxglue_port__values_on());
}

// ---- NxgluePort.text_driver (CONTRACTS core/port 6.7, SHAPE text-crawl): checks; the kernel-ready install through
// the link's text_install with the text_speed row's handle; no row = not installed; not found / no driver = row locked
static const char TTABLE[] =
    "#section game\n"
    "text_speed\tgameplay\tenum\tText speed\t0=Normal,1=Fast,2=Instant\t0\tyes\thook\tHow fast dialogue text appears\n";
static const struct NxrtTextLayout *seen_layout;
static uint32_t seen_driver, text_calls, text_ret;
static int32_t seen_handle;
static uint32_t fake_install(uint32_t driver, const struct NxrtTextLayout *layout, int32_t handle, int log) {
    (void)log;
    text_calls++, seen_driver = driver, seen_layout = layout, seen_handle = handle;
    return text_ret;
}
static NxgluePort text_port(const char *table) {
    NxgluePort p = values_port();
    p.values.table = table, p.values.in_play = NULL;
    p.text_driver = NXGLUE_TEXT_LETTER_ANIM;
    return p;
}
static void t_text_check(void) {
    NxgluePort p = text_port(TTABLE);
    CHECKF(check(&p) == 0, "%s", why);
    p.text_layout = (const struct NxrtTextLayout *)&p;   // (any layout pointer)
    CHECKF(check(&p) == 0, "%s", why);
    p.text_driver = 2;                                   // unknown driver
    CHECK(check(&p) && strstr(why, "unknown driver 2"));
    p.text_driver = 0;                                   // a layout without a driver
    CHECK(check(&p) && strstr(why, "text_layout without a text_driver"));
    p = text_port(TTABLE);
    p.values.table = NULL;                               // a driver needs the values table
    CHECK(check(&p) && strstr(why, "needs the values table"));
    p = tp_port();                                       // a shorter struct (before the fields): fine
    p.size = (uint32_t)offsetof(NxgluePort, text_driver);
    CHECKF(check(&p) == 0, "%s", why);
}
static void t_text_boot(void) {
    NxgluePortLink l = tp_link();
    l.text_install = fake_install;
    // the row is there: installed with its handle and the port's layout; found: the row stays open
    NxgluePort p = text_port(TTABLE);
    static const int layout_tag = 1;
    p.text_layout = (const struct NxrtTextLayout *)&layout_tag;
    CHECK_EQ(resolve(&p, "[game]\ntext_speed = fast\n"), 0);
    nxglue_port__values_boot(BUILD, 8, (uint64_t)(uintptr_t)mem);
    int32_t h = nxrt_cheat_handle("text_speed");
    CHECK(h >= 0); CHECK_EQ(nxrt_cheat_get(h), 1);
    text_calls = 0, text_ret = 2;
    CHECK_EQ(nxglue_port__text_boot(&p, &l), 2);
    CHECK_EQ(text_calls, 1); CHECK_EQ(seen_driver, NXGLUE_TEXT_LETTER_ANIM); CHECK_EQ(seen_handle, h);
    CHECK(seen_layout == p.text_layout);
    CHECK_EQ(nxrt_cheat_get(h), 1);
    // not found in this main: the row shows locked with its note; the ini value stays
    CHECK_EQ(resolve(&p, "[game]\ntext_speed = instant\n"), 0);
    nxglue_port__values_boot(BUILD, 8, (uint64_t)(uintptr_t)mem);
    h = nxrt_cheat_handle("text_speed");
    text_calls = 0, text_ret = 0;
    CHECK_EQ(nxglue_port__text_boot(&p, &l), 0);
    CHECK_EQ(text_calls, 1);
    const SetdescList *sl = nxrt_cheats_list();
    SetdescState s = {.size = sizeof s};
    CHECK_EQ(sl->state(sl->ctx, (uint32_t)h, &s), SETDESC_OK); CHECK_EQ(s.locked, 1);
    CHECK_EQ(nxrt_cheat_get(h), 0);
    CHECK(SETDESC_ITEM_AT(sl, (uint32_t)h)->player_help && strstr(SETDESC_ITEM_AT(sl, (uint32_t)h)->player_help, "Text speed"));
    int32_t cv = -1; CHECK_EQ(cfg_get("game.text_speed", &cv), 0); CHECK_EQ(cv, 2);
    // no driver in the link (an A32 port): locked, nothing called
    CHECK_EQ(resolve(&p, NULL), 0);
    nxglue_port__values_boot(BUILD, 8, (uint64_t)(uintptr_t)mem);
    NxgluePortLink l32 = tp_link();
    l32.text_install = NULL;
    text_calls = 0;
    CHECK_EQ(nxglue_port__text_boot(&p, &l32), 0);
    CHECK_EQ(text_calls, 0);
    sl = nxrt_cheats_list();
    CHECK_EQ(sl->state(sl->ctx, (uint32_t)nxrt_cheat_handle("text_speed"), &s), SETDESC_OK); CHECK_EQ(s.locked, 1);
    // a table without the text_speed row: not installed (one line), nothing called
    p = text_port(TABLE);
    CHECK_EQ(resolve(&p, NULL), 0);
    text_calls = 0, text_ret = 2;
    CHECK_EQ(nxglue_port__text_boot(&p, &l), 0);
    CHECK_EQ(text_calls, 0);
    // no driver: nothing
    p = text_port(TTABLE);
    p.text_driver = 0;
    CHECK_EQ(resolve(&p, NULL), 0);
    CHECK_EQ(nxglue_port__text_boot(&p, &l), 0);
    CHECK_EQ(text_calls, 0);
    unlink(ini);
}

static const th_case cases[] = {
    TH_CASE(t_check, "core/port 6.6 field checks"),
    TH_CASE(t_rows_tick_off, "core/port 6.6 rows, gate at kernel ready, tick writes, off value"),
    TH_CASE(t_wrong_build, "core/port 6.6 wrong build: locked"),
    TH_CASE(t_none, "core/port 6.6 no table / refused table"),
    TH_CASE(t_text_check, "core/port 6.7 text_driver checks"),
    TH_CASE(t_text_boot, "core/port 6.7 text_driver install, no row, not found"),
};
TH_MAIN(cases)
