// Built-in cheats table (CONTRACTS 13): parse errors, the build-ID gate, writes under in_play, the settings list.
// SPDX-License-Identifier: MIT
#include "th.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "nxglue_cheats.h"
#include "settings_desc.h"

static uint8_t mem[0x1000];          // a fake guest window (a guest address is a host address)
static uint8_t anchor_buf[64];
static const uint8_t BUILD[16] = {0x8f, 0x75, 0xc9, 0xb8, 0xb7, 0xff, 0x69, 0xd9, 1, 2, 3, 4, 5, 6, 7, 8};
static int playing = 1, applied_id = -1, applied_v = -99, applies = 0;
static int64_t max_hp = 12;

static uint64_t anchor(void *ctx, const char *n) { (void)ctx; return !strcmp(n, "save") ? (uint64_t)(uintptr_t)anchor_buf : 0; }
static int64_t value(void *ctx, const char *n) { (void)ctx; return !strcmp(n, "max_hp") ? max_hp : 0; }
static void apply(void *ctx, uint32_t id, int32_t v) { (void)ctx; applied_id = (int)id; applied_v = v; applies++; }
static int in_play(void *ctx) { (void)ctx; return playing; }
static NxrtCheatPort port(int good_build) {
    NxrtCheatPort p = {.size = sizeof p, .build_id = BUILD, .build_id_len = good_build ? 16 : 0,
                       .main_base = (uint64_t)(uintptr_t)mem, .anchor = anchor, .value = value, .apply = apply, .in_play = in_play};
    return p;
}
static const char TABLE[] =
    "# hand-written for a test game\n"
    "#build_id\t8f75c9b8b7ff69d9\n"
    "#id\tpage\ttype\tlabel\tchoices\tdefault\tpersist\tapply\thelp\n"
    "inf_hp\tcheats\ttoggle\tInfinite health\t-\t0\tyes\twrite:anchor.save+0x10:u16:=max_hp\tKeeps hearts full\n"
    "ammo\tcheats\taction\tRefill ammo\t-\t-\tno\tcall\tFills owned bags\n"
    "damage\tgameplay\tenum\tDamage taken\t0=Normal,1=Half,2=Double,3=One-hit KO\t0\tyes\thook\tWhere damage is computed\n"
    "speed\tgameplay\trange\tRun speed\t50..200\t100\tyes\thook\t-\n"
    "moon\tcheats\ttoggle\tAll moons\t-\t0\tyes\twrite:module.main+0x20:u32:0xff\t-\n"
    "jump\tcheats\ttoggle\tMoon jump\t-\t0\tyes\thook\t-\taddr\r\n";

static const SetdescList *L(void) { const SetdescList *l = nxrt_cheats_list(); CHECK(l); return l; }

static void t_parse_ok(void) {
    nxrt_cheats_unload();
    NxrtCheatPort p = port(1);
    CHECK_EQ(nxrt_cheats_parse(TABLE, sizeof TABLE - 1, &p, "t.tsv"), NXRT_CHEATS_OK);
    CHECK_EQ(nxrt_cheats_count(), 6);
    const SetdescList *l = L();
    CHECK_EQ(l->version, NXGLUE_ABI); CHECK(!strcmp(l->owner, "port")); CHECK(!strcmp(l->section, "cheats"));
    CHECK_EQ(l->item_stride, sizeof(SetdescItem));
    const SetdescItem *d = SETDESC_ITEM_AT(l, 2);
    CHECK(!strcmp(d->key, "damage")); CHECK(!strcmp(d->page, "gameplay")); CHECK_EQ(d->type, SETDESC_ENUM);
    CHECK_EQ(d->choice_count, 4); CHECK(!strcmp(d->choices[3].label, "One-hit KO")); CHECK(!strcmp(d->choices[3].text, "one_hit_ko"));
    CHECK_EQ(SETDESC_ITEM_AT(l, 1)->type, SETDESC_ACTION); CHECK(SETDESC_ITEM_AT(l, 1)->flags & SETDESC_F_NO_PERSIST);
    CHECK_EQ(SETDESC_ITEM_AT(l, 3)->min, 50); CHECK_EQ(SETDESC_ITEM_AT(l, 3)->max, 200); CHECK_EQ(SETDESC_ITEM_AT(l, 3)->def, 100);
    CHECK(!strcmp(nxrt_cheats_note(), ""));
    CHECK_EQ(nxrt_cheat_handle("speed"), 3); CHECK_EQ(nxrt_cheat_handle("nope"), (uint64_t)-1);
    CHECK_EQ(nxrt_cheat_get(3), 100);
}

static void t_set_get_text(void) {
    nxrt_cheats_unload();
    NxrtCheatPort p = port(1);
    CHECK_EQ(nxrt_cheats_parse(TABLE, sizeof TABLE - 1, &p, "t.tsv"), NXRT_CHEATS_OK);
    const SetdescList *l = L(); char b[32]; int32_t v;
    CHECK_EQ(l->set_text(l->ctx, 2, "one_hit_ko", SETDESC_ORIGIN_INI), SETDESC_OK);
    CHECK_EQ(nxrt_cheat_get(2), 3);
    l->get_text(l->ctx, 2, b, sizeof b); CHECK(!strcmp(b, "one_hit_ko"));
    CHECK_EQ(l->set(l->ctx, 2, 7, SETDESC_ORIGIN_MENU), (uint64_t)SETDESC_E_RANGE);
    CHECK_EQ(l->set(l->ctx, 3, 201, SETDESC_ORIGIN_MENU), (uint64_t)SETDESC_E_RANGE);
    CHECK_EQ(l->set_text(l->ctx, 3, "150", SETDESC_ORIGIN_MENU), SETDESC_OK);
    CHECK_EQ(l->get(l->ctx, 3, &v), SETDESC_OK); CHECK_EQ(v, 150);
    CHECK_EQ(l->set_text(l->ctx, 0, "on", SETDESC_ORIGIN_INI), SETDESC_OK); CHECK_EQ(nxrt_cheat_get(0), 1);
    CHECK_EQ(l->set(l->ctx, 1, 1, SETDESC_ORIGIN_MENU), SETDESC_OK);          // action -> apply(id 1)
    CHECK_EQ(applied_id, 1); CHECK_EQ(applied_v, 1);
    CHECK_EQ(l->set(l->ctx, 1, 0, SETDESC_ORIGIN_MENU), (uint64_t)SETDESC_E_RANGE);
    SetdescState s = {.size = sizeof s};
    CHECK_EQ(l->state(l->ctx, 0, &s), SETDESC_OK); CHECK_EQ(s.available, 1); CHECK_EQ(s.locked, 0);
}

static void t_tick_writes(void) {
    nxrt_cheats_unload();
    NxrtCheatPort p = port(1);
    CHECK_EQ(nxrt_cheats_parse(TABLE, sizeof TABLE - 1, &p, "t.tsv"), NXRT_CHEATS_OK);
    const SetdescList *l = L();
    memset(mem, 0, sizeof mem); memset(anchor_buf, 0, sizeof anchor_buf);
    nxrt_cheats_tick();                                                     // nothing on: nothing written
    CHECK_EQ(anchor_buf[0x10], 0);
    CHECK_EQ(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU), SETDESC_OK);
    CHECK_EQ(l->set(l->ctx, 4, 1, SETDESC_ORIGIN_MENU), SETDESC_OK);
    playing = 0; nxrt_cheats_tick();                                        // title screen: no writes
    CHECK_EQ(anchor_buf[0x10], 0);
    playing = 1; nxrt_cheats_tick();
    uint16_t hp; memcpy(&hp, anchor_buf + 0x10, 2); CHECK_EQ(hp, 12);
    uint32_t m; memcpy(&m, mem + 0x20, 4); CHECK_EQ(m, 0xff);
    max_hp = 20; anchor_buf[0x10] = 3; nxrt_cheats_tick();
    memcpy(&hp, anchor_buf + 0x10, 2); CHECK_EQ(hp, 20);
    CHECK_EQ(l->set(l->ctx, 0, 0, SETDESC_ORIGIN_MENU), SETDESC_OK);       // off: no more writes
    anchor_buf[0x10] = 3; anchor_buf[0x11] = 0; nxrt_cheats_tick();
    memcpy(&hp, anchor_buf + 0x10, 2); CHECK_EQ(hp, 3);
}

static void t_build_gate(void) {
    nxrt_cheats_unload();
    NxrtCheatPort p = port(0);                                              // build unknown: address rows locked
    CHECK_EQ(nxrt_cheats_parse(TABLE, sizeof TABLE - 1, &p, "t.tsv"), NXRT_CHEATS_OK);
    const SetdescList *l = L();
    CHECK(!strcmp(nxrt_cheats_note(), "Cheats need game build 8f75c9b8b7ff69d9"));
    SetdescState s = {.size = sizeof s};
    CHECK_EQ(l->state(l->ctx, 0, &s), SETDESC_OK); CHECK_EQ(s.locked, 1); CHECK_EQ(s.available, 1);
    CHECK_EQ(l->state(l->ctx, 5, &s), SETDESC_OK); CHECK_EQ(s.locked, 1);  // hook row flagged addr
    CHECK_EQ(l->state(l->ctx, 2, &s), SETDESC_OK); CHECK_EQ(s.locked, 0);  // plain hook rows keep working
    CHECK_EQ(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU), (uint64_t)SETDESC_E_LOCKED);
    CHECK_EQ(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_INI), SETDESC_OK);        // the saved value is kept ...
    CHECK_EQ(nxrt_cheat_get(0), 0);                                         // ... but not in effect
    memset(anchor_buf, 0, sizeof anchor_buf); nxrt_cheats_tick(); CHECK_EQ(anchor_buf[0x10], 0);
    CHECK_EQ(l->set(l->ctx, 5, 1, SETDESC_ORIGIN_INI), SETDESC_OK); CHECK_EQ(nxrt_cheat_get(5), 0);
    CHECK_EQ(l->set(l->ctx, 2, 1, SETDESC_ORIGIN_MENU), SETDESC_OK); CHECK_EQ(nxrt_cheat_get(2), 1);
    // another build: locked too
    static const uint8_t other[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    p.build_id = other; p.build_id_len = 8;
    CHECK_EQ(nxrt_cheats_parse(TABLE, sizeof TABLE - 1, &p, "t.tsv"), NXRT_CHEATS_OK);
    CHECK_EQ(nxrt_cheat_get(0), 0); CHECK(nxrt_cheats_note()[0]);
}

static int32_t parse1(const char *row) {
    char t[512]; snprintf(t, sizeof t, "#build_id\t8f75c9b8b7ff69d9\n%s\n", row);
    NxrtCheatPort p = port(1);
    return nxrt_cheats_parse(t, strlen(t), &p, "bad.tsv");
}
static void t_parse_errors(void) {
    CHECK_EQ(parse1("Bad\tcheats\ttoggle\tX\t-\t0\tyes\thook\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);           // id case
    CHECK_EQ(parse1("a\tcheats\tswitch\tX\t-\t0\tyes\thook\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);          // type
    CHECK_EQ(parse1("a\tcheats\ttoggle\tA label that is far too long\t-\t0\tyes\thook\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);
    CHECK_EQ(parse1("a\tcheats\tenum\tX\t0=One\t0\tyes\thook\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);        // one choice
    CHECK_EQ(parse1("a\tcheats\tenum\tX\t0=A,1=B\t2\tyes\thook\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);      // default
    CHECK_EQ(parse1("a\tcheats\trange\tX\t5..1\t3\tyes\thook\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);        // min > max
    CHECK_EQ(parse1("a\tcheats\taction\tX\t-\t-\tyes\tcall\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);          // action persists
    CHECK_EQ(parse1("a\tcheats\tenum\tX\t0=A,1=B\t0\tyes\twrite:module.main+0:u8:1\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);
    CHECK_EQ(parse1("a\tcheats\ttoggle\tX\t-\t0\tyes\twrite:heap+0:u8:1\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);
    CHECK_EQ(parse1("a\tcheats\ttoggle\tX\t-\t0\tyes\twrite:module.main+0:u24:1\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);
    CHECK_EQ(parse1("a\tcheats\ttoggle\tX\t-\t0\tyes\twrite:module.main+0:u8:1:\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);    // empty off
    CHECK_EQ(parse1("a\tcheats\ttoggle\tX\t-\t0\tyes\twrite:module.main+0:u8:1:0:2\t-"), (uint64_t)NXRT_CHEATS_E_PARSE); // 2 offs
    CHECK_EQ(parse1("a\tcheats\ttoggle\tX\t-\t0\tyes\twrite:module.main+0:f32:1.5:x\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);
    CHECK_EQ(parse1("#section Game\na\tcheats\ttoggle\tX\t-\t0\tyes\thook\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);       // name
    CHECK_EQ(parse1("#section game\n#section cheats\na\tcheats\ttoggle\tX\t-\t0\tyes\thook\t-"), (uint64_t)NXRT_CHEATS_E_PARSE);
    CHECK_EQ(parse1("a\tcheats\ttoggle\tX\t-\t0\tyes\thook\t-\n#section game"), (uint64_t)NXRT_CHEATS_E_PARSE);       // after a row
    CHECK_EQ(parse1("a\tcheats\ttoggle\tX\t-\t0\tyes\thook"), (uint64_t)NXRT_CHEATS_E_PARSE);             // 8 columns
    CHECK_EQ(parse1("a\tcheats\ttoggle\tX\t-\t0\tyes\thook\t-\nb\tcheats\ttoggle\tY\t-\t0\tyes\thook\t-\na\tcheats\ttoggle\tZ\t-\t0\tyes\thook\t-"),
             (uint64_t)NXRT_CHEATS_E_PARSE);                                                             // id twice
    CHECK(nxrt_cheats_list() == NULL);                                                                   // nothing loaded
    CHECK_EQ(parse1("# only comments"), NXRT_CHEATS_NONE);
    CHECK_EQ(parse1("a\tcheats\ttoggle\tX\t-\t0\tyes\thook\t-"), NXRT_CHEATS_OK);
}

// `#section <name>`: the list's ini section (default cheats); rows keep their own pages
static void t_section(void) {
    nxrt_cheats_unload();
    static const char T[] = "#build_id\t8f75c9b8b7ff69d9\n#section game\n"
        "move\tgameplay\ttoggle\tAlt movement\t-\t0\tyes\twrite:module.main+0x40:u8:1:0\t-\n"
        "fov\tgameplay\trange\tField of view\t40..90\t60\tyes\thook\t-\n";
    NxrtCheatPort p = port(1);
    CHECK_EQ(nxrt_cheats_parse(T, sizeof T - 1, &p, "s.tsv"), NXRT_CHEATS_OK);
    CHECK(!strcmp(L()->section, "game"));
    CHECK(!strcmp(SETDESC_ITEM_AT(L(), 1)->page, "gameplay"));
    static const char U[] = "#section\tsettings_x\na\tcheats\ttoggle\tX\t-\t0\tyes\thook\t-\n";   // tab form too
    CHECK_EQ(nxrt_cheats_parse(U, sizeof U - 1, &p, "s2.tsv"), NXRT_CHEATS_OK);
    CHECK(!strcmp(L()->section, "settings_x"));
    CHECK_EQ(parse1("a\tcheats\ttoggle\tX\t-\t0\tyes\thook\t-"), NXRT_CHEATS_OK);
    CHECK(!strcmp(L()->section, "cheats"));                                  // no line: cheats
}

// a write row's off value: written once when the row goes from on to off (in play; then never again)
static void t_off_value(void) {
    nxrt_cheats_unload();
    static const char T[] = "#build_id\t8f75c9b8b7ff69d9\n"
        "s1\tgameplay\ttoggle\tStick A\t-\t0\tyes\twrite:module.main+0x80:f32:0.25:0.75\t-\n"
        "s2\tgameplay\ttoggle\tStick B\t-\t0\tyes\twrite:module.main+0x84:u32:=max_hp:7\t-\n"
        "s3\tgameplay\ttoggle\tNo off\t-\t0\tyes\twrite:module.main+0x88:u8:9\t-\n";
    NxrtCheatPort p = port(1);
    CHECK_EQ(nxrt_cheats_parse(T, sizeof T - 1, &p, "o.tsv"), NXRT_CHEATS_OK);
    const SetdescList *l = L();
    memset(mem, 0, sizeof mem); max_hp = 12; playing = 1;
    float f; uint32_t u;
    nxrt_cheats_tick();                                                      // default off: the off value is not written
    memcpy(&f, mem + 0x80, 4); CHECK(f == 0.0f);
    CHECK_EQ(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU), SETDESC_OK);
    CHECK_EQ(l->set(l->ctx, 1, 1, SETDESC_ORIGIN_MENU), SETDESC_OK);
    CHECK_EQ(l->set(l->ctx, 2, 1, SETDESC_ORIGIN_MENU), SETDESC_OK);
    nxrt_cheats_tick();
    memcpy(&f, mem + 0x80, 4); CHECK(f == 0.25f);
    memcpy(&u, mem + 0x84, 4); CHECK_EQ(u, 12);
    CHECK_EQ(mem[0x88], 9);
    CHECK_EQ(l->set(l->ctx, 0, 0, SETDESC_ORIGIN_MENU), SETDESC_OK);
    CHECK_EQ(l->set(l->ctx, 1, 0, SETDESC_ORIGIN_MENU), SETDESC_OK);
    CHECK_EQ(l->set(l->ctx, 2, 0, SETDESC_ORIGIN_MENU), SETDESC_OK);
    playing = 0; nxrt_cheats_tick();                                         // not in play: still due
    memcpy(&f, mem + 0x80, 4); CHECK(f == 0.25f);
    playing = 1; nxrt_cheats_tick();
    memcpy(&f, mem + 0x80, 4); CHECK(f == 0.75f);                            // the game's own constant back
    memcpy(&u, mem + 0x84, 4); CHECK_EQ(u, 7);
    CHECK_EQ(mem[0x88], 9);                                                  // no off value: left as it was
    memset(mem, 0, sizeof mem); nxrt_cheats_tick();                          // once only
    memcpy(&f, mem + 0x80, 4); CHECK(f == 0.0f);
    memcpy(&u, mem + 0x84, 4); CHECK_EQ(u, 0);
    // on -> off -> on before a tick: the on value, no off write
    CHECK_EQ(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU), SETDESC_OK); nxrt_cheats_tick();
    CHECK_EQ(l->set(l->ctx, 0, 0, SETDESC_ORIGIN_MENU), SETDESC_OK);
    CHECK_EQ(l->set(l->ctx, 0, 1, SETDESC_ORIGIN_MENU), SETDESC_OK); nxrt_cheats_tick();
    memcpy(&f, mem + 0x80, 4); CHECK(f == 0.25f);
    playing = 1;
}

// the same text again with a new port (the entry's second parse at kernel ready): rows, list pointer and values stay,
// the gate follows the new build ID; other text: a fresh table
static void t_reparse(void) {
    nxrt_cheats_unload();
    NxrtCheatPort p = port(0);                                               // before the main is loaded
    CHECK_EQ(nxrt_cheats_parse(TABLE, sizeof TABLE - 1, &p, "t.tsv"), NXRT_CHEATS_OK);
    const SetdescList *l = L();
    const SetdescItem *it0 = SETDESC_ITEM_AT(l, 0);
    CHECK(SETDESC_HAS(it0, player_help) && it0->player_help && strstr(it0->player_help, "Cheats need game build"));
    CHECK_EQ(l->set_text(l->ctx, 0, "on", SETDESC_ORIGIN_INI), SETDESC_OK);   // the ini value, kept while locked
    CHECK_EQ(l->set(l->ctx, 3, 150, SETDESC_ORIGIN_INI), SETDESC_OK);
    CHECK_EQ(nxrt_cheat_get(0), 0);
    uint32_t gen = l->generation(l->ctx);
    p = port(1);                                                             // kernel ready: the build is known
    CHECK_EQ(nxrt_cheats_parse(TABLE, sizeof TABLE - 1, &p, "t.tsv"), NXRT_CHEATS_OK);
    CHECK(nxrt_cheats_list() == l); CHECK(SETDESC_ITEM_AT(l, 0) == it0);
    CHECK(!strcmp(it0->key, "inf_hp"));
    CHECK(it0->player_help == NULL); CHECK(!strcmp(nxrt_cheats_note(), ""));
    CHECK_EQ(nxrt_cheat_get(0), 1); CHECK_EQ(nxrt_cheat_get(3), 150);
    CHECK(l->generation(l->ctx) != gen);
    memset(anchor_buf, 0, sizeof anchor_buf); max_hp = 12; playing = 1; nxrt_cheats_tick();
    uint16_t hp; memcpy(&hp, anchor_buf + 0x10, 2); CHECK_EQ(hp, 12);
    static const char OTHER[] = "a\tcheats\ttoggle\tX\t-\t0\tyes\thook\t-\n";  // other text: fresh
    CHECK_EQ(nxrt_cheats_parse(OTHER, sizeof OTHER - 1, &p, "o.tsv"), NXRT_CHEATS_OK);
    CHECK_EQ(nxrt_cheats_count(), 1);
    CHECK_EQ(nxrt_cheats_parse(TABLE, sizeof TABLE - 1, &p, "t.tsv"), NXRT_CHEATS_OK);
    CHECK_EQ(nxrt_cheat_get(3), 100);
}

// SHAPE text-crawl: nxrt_cheat_lock: one row off with its note; a write row stops; the same text keeps it; other
// text drops it
static void t_lock(void) {
    nxrt_cheats_unload();
    NxrtCheatPort p = port(1);
    CHECK_EQ(nxrt_cheats_parse(TABLE, sizeof TABLE - 1, &p, "t.tsv"), NXRT_CHEATS_OK);
    const SetdescList *l = L();
    CHECK_EQ(l->set(l->ctx, 2, 1, SETDESC_ORIGIN_INI), SETDESC_OK);           // damage = Half (a hook row)
    CHECK_EQ(l->set(l->ctx, 4, 1, SETDESC_ORIGIN_INI), SETDESC_OK);           // moon on (a write row)
    CHECK_EQ(nxrt_cheat_get(2), 1);
    uint32_t gen = l->generation(l->ctx);
    nxrt_cheat_lock(2, "Not in this build");
    nxrt_cheat_lock(4, NULL);
    nxrt_cheat_lock(-1, "x"); nxrt_cheat_lock(99, "x");                      // unknown handles: nothing
    CHECK(l->generation(l->ctx) != gen);
    CHECK_EQ(nxrt_cheat_get(2), 0); CHECK_EQ(nxrt_cheat_get(3), 100);         // only the locked rows
    const SetdescItem *d = SETDESC_ITEM_AT(l, 2);
    CHECK(d->player_help && !strcmp(d->player_help, "Not in this build"));
    CHECK(SETDESC_ITEM_AT(l, 4)->player_help && SETDESC_ITEM_AT(l, 4)->player_help[0]);
    SetdescState st = {.size = sizeof st};
    CHECK_EQ(l->state(l->ctx, 2, &st), SETDESC_OK); CHECK_EQ(st.locked, 1);
    CHECK_EQ(l->set(l->ctx, 2, 2, SETDESC_ORIGIN_MENU), (uint64_t)SETDESC_E_LOCKED);
    int32_t v = -1; CHECK_EQ(l->get(l->ctx, 2, &v), SETDESC_OK); CHECK_EQ(v, 1);   // the ini value is kept
    memset(mem, 0, sizeof mem); playing = 1; nxrt_cheats_tick();
    uint32_t w; memcpy(&w, mem + 0x20, 4); CHECK_EQ(w, 0);                    // the locked write row does not write
    CHECK_EQ(nxrt_cheats_parse(TABLE, sizeof TABLE - 1, &p, "t.tsv"), NXRT_CHEATS_OK);   // same text: still locked
    CHECK_EQ(nxrt_cheat_get(2), 0); CHECK(!strcmp(d->player_help, "Not in this build"));
    static const char OTHER[] = "a\tcheats\ttoggle\tX\t-\t0\tyes\thook\t-\n";
    CHECK_EQ(nxrt_cheats_parse(OTHER, sizeof OTHER - 1, &p, "o.tsv"), NXRT_CHEATS_OK);
    CHECK_EQ(nxrt_cheats_parse(TABLE, sizeof TABLE - 1, &p, "t.tsv"), NXRT_CHEATS_OK);   // other text: unlocked
    CHECK_EQ(nxrt_cheat_get(2), 0); CHECK(SETDESC_ITEM_AT(L(), 2)->player_help == NULL);
    CHECK_EQ(L()->set(L()->ctx, 2, 2, SETDESC_ORIGIN_MENU), SETDESC_OK); CHECK_EQ(nxrt_cheat_get(2), 2);
}

static void t_preset(void) {   // a difficulty preset: an enum row whose choices set other rows (menu, env); not at ini load
    nxrt_cheats_unload();
    NxrtCheatPort p = port(1);
    static const char tab[] =
        "#build_id\t8f75c9b8b7ff69d9\n"
        "difficulty\tgameplay\tenum\tDifficulty\t0=Custom,1=Easy,2=Hard\t0\tyes\tpreset:1=damage:50+lives:9+inf_hp:1|2=damage:200+lives:1+inf_hp:0\tSets the rows below\n"
        "damage\tgameplay\tenum\tDamage taken\t50=Half,100=Normal,200=Double\t100\tyes\thook\t-\n"
        "lives\tgameplay\trange\tStarting lives\t1..9\t3\tyes\thook\t-\n"
        "inf_hp\tcheats\ttoggle\tInfinite health\t-\t0\tyes\twrite:anchor.save+0x10:u16:=max_hp\t-\n";
    CHECK(nxrt_cheats_parse(tab, sizeof tab - 1, &p, "t") == NXRT_CHEATS_OK);
    const SetdescList *l = L();
    int32_t d = nxrt_cheat_handle("difficulty"), dm = nxrt_cheat_handle("damage"), lv = nxrt_cheat_handle("lives"), hp = nxrt_cheat_handle("inf_hp");
    CHECK(l->items[d].type == SETDESC_ENUM && nxrt_cheat_get(dm) == 100);
    CHECK(l->set(l->ctx, (uint32_t)d, 1, SETDESC_ORIGIN_MENU) == SETDESC_OK);
    CHECK(nxrt_cheat_get(d) == 1 && nxrt_cheat_get(dm) == 50 && nxrt_cheat_get(lv) == 9 && nxrt_cheat_get(hp) == 1);
    CHECK(l->set(l->ctx, (uint32_t)d, 2, SETDESC_ORIGIN_ENV) == SETDESC_OK);
    CHECK(nxrt_cheat_get(dm) == 200 && nxrt_cheat_get(lv) == 1 && nxrt_cheat_get(hp) == 0);
    CHECK(l->set(l->ctx, (uint32_t)d, 0, SETDESC_ORIGIN_MENU) == SETDESC_OK && nxrt_cheat_get(dm) == 200);   // Custom: nothing
    CHECK(l->set(l->ctx, (uint32_t)lv, 5, SETDESC_ORIGIN_MENU) == SETDESC_OK);
    CHECK(l->set(l->ctx, (uint32_t)d, 1, SETDESC_ORIGIN_INI) == SETDESC_OK && nxrt_cheat_get(lv) == 5);    // ini: the row only
    static const char *const bad[] = {
        "a\tg\ttoggle\tA\t-\t0\tyes\tpreset:1=b:1\t-\nb\tg\ttoggle\tB\t-\t0\tyes\thook\t-\n",                  // not an enum
        "a\tg\tenum\tA\t0=X,1=Y\t0\tyes\tpreset:1=zz:1\t-\nb\tg\ttoggle\tB\t-\t0\tyes\thook\t-\n",             // no such row
        "a\tg\tenum\tA\t0=X,1=Y\t0\tyes\tpreset:1=b:7\t-\nb\tg\tenum\tB\t0=X,1=Y\t0\tyes\thook\t-\n",          // not a choice
        "a\tg\tenum\tA\t0=X,1=Y\t0\tyes\tpreset:5=b:1\t-\nb\tg\ttoggle\tB\t-\t0\tyes\thook\t-\n",              // choice 5
        "a\tg\tenum\tA\t0=X,1=Y\t0\tyes\tpreset:1=a:0\t-\n",                                                   // itself
        "a\tg\tenum\tA\t0=X,1=Y\t0\tyes\tpreset:1=b\t-\nb\tg\ttoggle\tB\t-\t0\tyes\thook\t-\n",                // no value
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(nxrt_cheats_parse(bad[i], strlen(bad[i]), &p, "bad") == NXRT_CHEATS_E_PARSE);
    nxrt_cheats_unload();
}
static void t_load_file(void) {
    NxrtCheatPort p = port(1);
    CHECK_EQ(nxrt_cheats_load("none", &p), NXRT_CHEATS_NONE);
    CHECK_EQ(nxrt_cheats_load(NULL, &p), NXRT_CHEATS_NONE);
    CHECK_EQ(nxrt_cheats_load("/nonexistent/cheats.tsv", &p), NXRT_CHEATS_NONE);
    char path[] = "/tmp/t_cheats.XXXXXX"; int fd = mkstemp(path); CHECK(fd >= 0);
    FILE *f = fdopen(fd, "w"); fputs(TABLE, f); fclose(f);
    CHECK_EQ(nxrt_cheats_load(path, &p), NXRT_CHEATS_OK); CHECK_EQ(nxrt_cheats_count(), 6);
    unlink(path);
    NxrtCheatPort small = p; small.size = 8;
    CHECK_EQ(nxrt_cheats_load("none", &small), (uint64_t)NXRT_CHEATS_E_ARG);
    nxrt_cheats_unload(); CHECK(nxrt_cheats_list() == NULL); CHECK_EQ(nxrt_cheat_get(0), 0);
}

static const th_case cases[] = {
    TH_CASE(t_parse_ok, "CONTRACTS 13 format"),
    TH_CASE(t_set_get_text, "CONTRACTS 13 list"),
    TH_CASE(t_tick_writes, "CONTRACTS 13 writes under in_play"),
    TH_CASE(t_build_gate, "CONTRACTS 13 build-ID gate"),
    TH_CASE(t_parse_errors, "CONTRACTS 13 errors"),
    TH_CASE(t_load_file, "CONTRACTS 13 load"),
    TH_CASE(t_section, "CONTRACTS 13 #section line"),
    TH_CASE(t_off_value, "CONTRACTS 13 write row off value"),
    TH_CASE(t_reparse, "CONTRACTS 13 the same text again keeps the rows"),
    TH_CASE(t_lock, "CONTRACTS 13 nxrt_cheat_lock (text-crawl)"),
    TH_CASE(t_preset, "CONTRACTS 13.2 preset rows"),
};
TH_MAIN(cases)
