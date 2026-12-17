// Hook rows as data (CONTRACTS 16): the table's parse errors, the build gate, the write_while walk, skip_if's values row;
// and (CONTRACTS 13) values `write` rows with several targets and `expect`. SPDX-License-Identifier: MIT
#include "th.h"
#include <stdio.h>
#include <string.h>
#include "nxglue_hookrows.h"
#include "nxglue_cheats.h"
#include "settings_desc.h"

static const uint8_t BUILD[8] = {0xff, 0x77, 0x3e, 0x90, 0x97, 0x2d, 0x54, 0x4e};

static int parse(const char *t) { return nxrt_hookrows_parse(t, strlen(t), "t"); }

static void t_parse(void) {
    CHECK(parse("# only comments\n") == NXRT_HOOKROWS_NONE);
    CHECK(parse("") == NXRT_HOOKROWS_NONE);
    CHECK(parse("*\t_ZN4sead3fooEv\tf81e0ff3,a9017bfd\tcatchup_tick\t-\ttick\n") == NXRT_HOOKROWS_OK);
    uint32_t n = 0;
    const NxrtHookRow *r = nxrt_hookrows(&n);
    CHECK(n == 1 && r[0].kind == NXRT_HOOKROW_CATCHUP_TICK && r[0].any_build && r[0].nexpect == 2 && r[0].expect[0] == 0xf81e0ff3u);
    CHECK(r[0].symbol && !strcmp(r[0].symbol, "_ZN4sead3fooEv") && !r[0].module);
    CHECK(nxrt_hookrow_applies(&r[0], NULL) && nxrt_hookrow_applies(&r[0], BUILD));
    CHECK(parse("ff773e90972d544e\tsubsdk0+0x418920\t-\tskip_if\tunlimited_items\tremove\n") == NXRT_HOOKROWS_OK);
    r = nxrt_hookrows(&n);
    CHECK(n == 1 && r[0].kind == NXRT_HOOKROW_SKIP_IF && r[0].offset == 0x418920 && r[0].module && !strcmp(r[0].module, "subsdk0"));
    CHECK(nxrt_hookrow_applies(&r[0], BUILD) && !nxrt_hookrow_applies(&r[0], NULL));
    uint8_t other[8] = {1};
    CHECK(!nxrt_hookrow_applies(&r[0], other));
    CHECK(!nxrt_hookrows_drs_lever());
    // refusals: columns, build, site, expect, kind, args
    CHECK(parse("*\t0x10\t-\tcatchup_tick\t-\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(nxrt_hookrows(&n) == NULL && n == 0);
    CHECK(parse("ff77\t0x10\t-\tcatchup_tick\t-\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0xzz\t-\tcatchup_tick\t-\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t1,2,3,4,5\tcatchup_tick\t-\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\thook\t-\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\tcatchup_tick\tx\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\tskip_if\tBad-Id\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\twrite_while\twhen=drs_off field=f32@0x28\tt\n") == NXRT_HOOKROWS_E_PARSE);   // no set=
    CHECK(parse("*\t0x10\t-\twrite_while\twhen=drs_off field=f32@0x28 set=1 count=u32@8\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\twrite_while\twhen=drs_off field=f32@0x28 set=1 stride=8\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\twrite_while\twhen=drs_off field=f32@0x28 set=1 bogus=1\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\twrite_while\twhen=drs_off field=f32@0x28 set=1 range=1..0\tt\n") == NXRT_HOOKROWS_E_PARSE);
    char big[NXRT_HOOKROWS_MAX_BYTES + 8];
    memset(big, '#', sizeof big - 1); big[sizeof big - 1] = 0;
    CHECK(parse(big) == NXRT_HOOKROWS_E_SIZE);
    char full[(NXRT_HOOKROWS_MAX_ROWS + 1) * 48] = "";
    for (uint32_t i = 0; i <= NXRT_HOOKROWS_MAX_ROWS; i++) strcat(full, "*\t0x10\t-\tcatchup_tick\t-\tt\n");
    CHECK(parse(full) == NXRT_HOOKROWS_E_FULL);
}

// the merveilles shape: x0 -> [+0xac8] -> [+0x3d48] = table (flag u8 +0x1c bit 0, count u32 +8, entries [+0x10], stride
// 0x588, f32 +0x28 held at 1.0 where it reads strictly between 0 and 1)
static uint8_t obj[0xad0], gfx[0x3d50], table[0x20], ents[3 * 0x588];
static void t_write(void) {
    CHECK(parse("ff773e90972d544e\t0x4ee40\td10683ff\twrite_while\twhen=drs_off from=x0 chain=0xac8,0x3d48 test=u8@0x1c&1 "
                "count=u32@0x8 array=@0x10 stride=0x588 max=16 field=f32@0x28 set=1.0 range=0..1\tsizing\n") == NXRT_HOOKROWS_OK);
    CHECK(nxrt_hookrows_drs_lever());
    uint32_t n;
    const NxrtHookRow *r = nxrt_hookrows(&n);
    uint64_t p;
    p = (uint64_t)(uintptr_t)gfx; memcpy(obj + 0xac8, &p, 8);
    p = (uint64_t)(uintptr_t)table; memcpy(gfx + 0x3d48, &p, 8);
    p = (uint64_t)(uintptr_t)ents; memcpy(table + 0x10, &p, 8);
    uint32_t cnt = 3; memcpy(table + 8, &cnt, 4);
    float s[3] = {0.75f, 1.0f, 0.5f};
    for (int i = 0; i < 3; i++) memcpy(ents + i * 0x588 + 0x28, &s[i], 4);
    uint64_t regs[8] = {(uint64_t)(uintptr_t)obj};
    CHECK(nxrt_hookrow_write(r, regs, 8) == 0);   // the flag is clear: nothing
    table[0x1c] = 1;
    CHECK(nxrt_hookrow_write(r, regs, 8) == 2);   // 0.75 and 0.5 -> 1.0; 1.0 stays
    float v;
    for (int i = 0; i < 3; i++) { memcpy(&v, ents + i * 0x588 + 0x28, 4); CHECK(v == 1.0f); }
    CHECK(nxrt_hookrow_write(r, regs, 8) == 0);   // already held
    regs[0] = 0;
    CHECK(nxrt_hookrow_write(r, regs, 8) == 0);   // a NULL link
    // one target, an integer field, from x1
    CHECK(parse("*\t0x10\t-\twrite_while\twhen=god_mode from=x1 chain=0x8 field=u16@0x4 set=999\tt\n") == NXRT_HOOKROWS_OK);
    r = nxrt_hookrows(&n);
    uint8_t a[16] = {0}, b[16] = {0};
    p = (uint64_t)(uintptr_t)b; memcpy(a + 8, &p, 8);
    uint64_t regs2[8] = {0, (uint64_t)(uintptr_t)a};
    CHECK(nxrt_hookrow_write(r, regs2, 8) == 1);
    uint16_t h; memcpy(&h, b + 4, 2); CHECK(h == 999);
    CHECK(r->when == NXRT_HOOKROW_WHEN_VALUE && nxrt_hookrow_value(r) == 0);   // no values table: off
    CHECK(nxrt_hookrow_write(r, regs2, 1) == 0);   // x1 is past the registers given
}

// skip_if and write_while read their values row; values `write` rows: several targets, `expect`
static uint8_t mem[0x100];
static NxrtCheatPort cport(void) {
    return (NxrtCheatPort){.size = sizeof(NxrtCheatPort), .build_id = BUILD, .build_id_len = 8, .main_base = (uint64_t)(uintptr_t)mem};
}
static void t_ortho(void) {
    CHECK(parse("ff773e90972d544e\t0xf18f0\t2d550400\tortho_widen\tfrom=x0 tb=@0xa0 lr=@0xa8 caller=0x1bbbf38\tortho\n") == NXRT_HOOKROWS_OK);
    uint32_t n;
    const NxrtHookRow *r = nxrt_hookrows(&n);
    CHECK(n == 1 && r[0].kind == NXRT_HOOKROW_ORTHO_WIDEN && r[0].tb_off == 0xa0 && r[0].lr_off == 0xa8 && r[0].has_caller && r[0].caller == 0x1bbbf38);
    static uint8_t cam[0x100];
    float tb[2] = {360, -360}, lr[2] = {-640, 640}, info[3];
    memcpy(cam + 0xa0, tb, 8), memcpy(cam + 0xa8, lr, 8);
    uint64_t regs[8] = {(uint64_t)(uintptr_t)cam};
    CHECK(nxrt_hookrow_ortho(r, regs, 8, 16.0f / 9.0f, info) == 0);       // the window is 16:9: nothing
    CHECK(nxrt_hookrow_ortho(r, regs, 8, 21.0f / 9.0f, info) == 1);       // 21:9: left / right widened about the centre
    memcpy(lr, cam + 0xa8, 8);
    CHECK(lr[0] == -840 && lr[1] == 840 && info[0] > 1.77f && info[0] < 1.78f);
    CHECK(nxrt_hookrow_ortho(r, regs, 8, 32.0f / 9.0f, info) == 0);       // no longer 16:9: left as it is
    regs[0] = 0;
    CHECK(nxrt_hookrow_ortho(r, regs, 8, 21.0f / 9.0f, info) == 0);       // a NULL object
    CHECK(parse("*\t0x10\t-\tortho_widen\tfrom=x0 lr=@0xa8\tt\n") == NXRT_HOOKROWS_E_PARSE);     // no tb=
    CHECK(parse("*\t0x10\t-\tortho_widen\ttb=@0xa0 lr=@0xa8 set=1\tt\n") == NXRT_HOOKROWS_E_PARSE);   // unknown key
}
static void t_values(void) {
    static const char V[] =
        "#build_id\tff773e90972d544e\n"
        "unlimited\tcheats\ttoggle\tUnlimited\t-\t0\tyes\thook\t-\n"
        "snap\tcontrols\ttoggle\tNo snap\t-\t0\tyes\twrite:module.main+0x10:f32:0:0.2042035:expect;module.main+0x20:f32:0:0.3141593:expect\t-\n"
        "bad\tcontrols\ttoggle\tBad\t-\t0\tyes\twrite:module.main+0x30:u8:1:0:expect\t-\n";
    float a = 0.2042035f, c = 0.3141593f;
    memcpy(mem + 0x10, &a, 4); memcpy(mem + 0x20, &c, 4); mem[0x30] = 7;   // (0x30 does not hold its off value 0)
    NxrtCheatPort p = cport();
    CHECK(nxrt_cheats_parse(V, sizeof V - 1, &p, "v") == NXRT_CHEATS_OK);
    CHECK(parse("*\t0x10\t-\tskip_if\tunlimited\tt\n") == NXRT_HOOKROWS_OK);
    uint32_t n;
    const NxrtHookRow *r = nxrt_hookrows(&n);
    CHECK(nxrt_hookrow_value(r) == 0);
    const struct SetdescList *l = nxrt_cheats_list();
    CHECK(l && l->set(l->ctx, (uint32_t)nxrt_cheat_handle("unlimited"), 1, 0) == 0);
    CHECK(nxrt_hookrow_value(r) == 1);
    // two targets with expect: on writes both; off puts the game's values back
    CHECK(l->set(l->ctx, (uint32_t)nxrt_cheat_handle("snap"), 1, 0) == 0);
    CHECK(l->set(l->ctx, (uint32_t)nxrt_cheat_handle("bad"), 1, 0) == 0);
    nxrt_cheats_tick();
    float x, y;
    memcpy(&x, mem + 0x10, 4); memcpy(&y, mem + 0x20, 4);
    CHECK(x == 0.0f && y == 0.0f);
    CHECK(mem[0x30] == 7 && nxrt_cheat_get(nxrt_cheat_handle("bad")) == 0);   // locked: the data differs
    CHECK(l->set(l->ctx, (uint32_t)nxrt_cheat_handle("snap"), 0, 0) == 0);
    nxrt_cheats_tick();
    memcpy(&x, mem + 0x10, 4); memcpy(&y, mem + 0x20, 4);
    CHECK(x == a && y == c);
    // on again: the check passed once, the write follows
    CHECK(l->set(l->ctx, (uint32_t)nxrt_cheat_handle("snap"), 1, 0) == 0);
    nxrt_cheats_tick();
    memcpy(&x, mem + 0x10, 4); CHECK(x == 0.0f);
    // refusals: expect without an off value, mixed off values, too many targets
    static const char B1[] = "a\tc\ttoggle\tA\t-\t0\tyes\twrite:module.main+0x10:u8:1:expect\t-\n";
    static const char B2[] = "a\tc\ttoggle\tA\t-\t0\tyes\twrite:module.main+0x10:u8:1:0;module.main+0x11:u8:1\t-\n";
    static const char B3[] = "a\tc\ttoggle\tA\t-\t0\tyes\twrite:module.main+1:u8:1;module.main+2:u8:1;module.main+3:u8:1;module.main+4:u8:1;module.main+5:u8:1\t-\n";
    CHECK(nxrt_cheats_parse(B1, sizeof B1 - 1, &p, "b1") == NXRT_CHEATS_E_PARSE);
    CHECK(nxrt_cheats_parse(B2, sizeof B2 - 1, &p, "b2") == NXRT_CHEATS_E_PARSE);
    CHECK(nxrt_cheats_parse(B3, sizeof B3 - 1, &p, "b3") == NXRT_CHEATS_E_PARSE);
    nxrt_cheats_unload();
    nxrt_hookrows_unload();
}

// S2 game size (CONTRACTS 16.1): a fake pick (the size below), the field writers, the patch helpers, the level tables
static uint32_t pk_w = 1280, pk_h = 720, pk_gen = 1, pk_on = 1;
static uint32_t fake_pick(uint32_t rw, uint32_t rh, uint32_t *w, uint32_t *h) {
    if (!pk_on) { *w = rw, *h = rh; return 0; }
    *w = pk_w, *h = pk_h; return 1;
}
static uint32_t fake_gen(void) { return pk_gen; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void t_scale(void) {   // CONTRACTS 16.2 scale_arg: parse, refusals, the percent of the values row
    CHECK(parse("ff773e90972d544e\t0x1234\t-\tscale_arg\tdamage arg=w1 min=1\tdamage taken\n") == NXRT_HOOKROWS_OK);
    uint32_t n = 0;
    const NxrtHookRow *r = nxrt_hookrows(&n);
    CHECK(n == 1 && r[0].kind == NXRT_HOOKROW_SCALE_ARG && r[0].arg_reg == 1 && r[0].arg_w && r[0].has_min && r[0].arg_min == 1);
    CHECK(r[0].value_id && !strcmp(r[0].value_id, "damage"));
    CHECK(nxrt_hookrow_scale(&r[0], 10, 0) == 10 && nxrt_hookrow_scale(&r[0], 10, 100) == 10);
    CHECK(nxrt_hookrow_scale(&r[0], 10, 50) == 5 && nxrt_hookrow_scale(&r[0], 3, 50) == 2 && nxrt_hookrow_scale(&r[0], 10, 200) == 20);
    CHECK(nxrt_hookrow_scale(&r[0], 1, 25) == 1);                       // min=1: a hit stays a hit
    CHECK(nxrt_hookrow_scale(&r[0], 0xffffffff00000004ull, 50) == 2);   // w: the low 32 bits, zero-extended back
    CHECK(nxrt_hookrow_scale(&r[0], (uint32_t)-10, 50) == (uint32_t)-5);
    CHECK(nxrt_hookrow_scale(&r[0], 0x7fffffff, 400) == 0x7fffffff);   // w: saturates
    CHECK(parse("*\t0x10\t-\tscale_arg\tgold arg=x2 max=999\tgold\n") == NXRT_HOOKROWS_OK);
    r = nxrt_hookrows(&n);
    CHECK(!r[0].arg_w && nxrt_hookrow_scale(&r[0], 600, 200) == 999 && nxrt_hookrow_scale(&r[0], 400, 200) == 800);
    CHECK(nxrt_hookrow_scale(&r[0], 5000000000ull, 300) == 5000000000ull && nxrt_hookrow_scale(&r[0], 2000, 50) == 1000);
    CHECK(parse("*\t0x10\t-\tscale_arg\tBad arg=x1\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\tscale_arg\tdmg\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\tscale_arg\tdmg arg=x8\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\tscale_arg\tdmg arg=x1 min=5 max=2\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\tscale_arg\tdmg arg=x1 by=2\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t-\t-\tscale_arg\tdmg arg=x1\tt\n") == NXRT_HOOKROWS_E_PARSE);   // (a hook site is needed)
    nxrt_hookrows_unload();
}
static void t_size(void) {
    // refusals
    CHECK(parse("*\t0x10\t-\tfield_writer\tw=u32@0x148\tt\n") == NXRT_HOOKROWS_E_PARSE);                  // no h=
    CHECK(parse("*\t0x10\t-\tfield_writer\tw=f32@0 h=u32@4\tt\n") == NXRT_HOOKROWS_E_PARSE);                // a float field
    CHECK(parse("*\t0x10\t-\tfield_writer\tw=u32@0 h=u32@4 live\tt\n") == NXRT_HOOKROWS_E_PARSE);           // live: patch form
    CHECK(parse("*\t-\t-\tfield_writer\tw=u32@0 h=u32@4 from=x1\tt\n") == NXRT_HOOKROWS_E_PARSE);           // from=: hook form
    CHECK(parse("*\t-\t1\tfield_writer\tw=u32@0 h=u32@4\tt\n") == NXRT_HOOKROWS_E_PARSE);                   // expect on site -
    CHECK(parse("*\t0x10\t-\tscale_at_patch\tbase=1600x900\tt\n") == NXRT_HOOKROWS_E_PARSE);                // a hook site
    CHECK(parse("*\t-\t-\tscale_at_patch\tmin=0.5\tt\n") == NXRT_HOOKROWS_E_PARSE);                         // no base=
    CHECK(parse("*\t-\t-\tscale_at_patch\tbase=1600x900 min=2\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t-\t-\tskip_if\tgod\tt\n") == NXRT_HOOKROWS_E_PARSE);                                    // site - : S2 only
    CHECK(parse("*\t0x10\t-\tlevel_table\tbase=1600x900 axis=w size=1920-64 entries=21\tt\n") == NXRT_HOOKROWS_E_PARSE);   // holds=
    CHECK(parse("*\t0x10\t-\tlevel_table\tbase=1920x1080 axis=h size=1080-36 entries=5 holds=level max=16\tt\n") == NXRT_HOOKROWS_E_PARSE);   // was=
    CHECK(parse("*\t0x10\t-\tlevel_table\tbase=1920x1080 axis=h size=1080-36 entries=2 holds=level was=1,2,3 max=16\tt\n") == NXRT_HOOKROWS_E_PARSE);
    CHECK(parse("*\t0x10\t-\tlevel_table\tbase=1600x900 axis=w size=1920-64 entries=21 holds=size write=1..21\tt\n") == NXRT_HOOKROWS_E_PARSE);
    nxrt_game_size_bind(fake_pick, fake_gen);
    // field_writer hook form (the ctoad shape): x1 -> [+0] -> [+0x78] = the object; +0x148 / +0x168 in 8-pixel units
    CHECK(parse("ff773e90972d544e\t0x26d1e0\t-\tfield_writer\tfrom=x1 chain=0,0x78 w=u32@0x148 h=u32@0x168 unit=8\tforced\n") == NXRT_HOOKROWS_OK);
    uint32_t n;
    const NxrtHookRow *r = nxrt_hookrows(&n);
    CHECK(n == 1 && r[0].kind == NXRT_HOOKROW_FIELD_WRITER && !r[0].patch && r[0].unit == 8 && r[0].nchain == 2 && r[0].from == 1);
    CHECK(nxrt_game_size_install(BUILD) == 0);
    static uint8_t keeper[8], ctl[0x80], res[0x170];
    uint64_t p = (uint64_t)(uintptr_t)ctl; memcpy(keeper, &p, 8);
    p = (uint64_t)(uintptr_t)res; memcpy(ctl + 0x78, &p, 8);
    wr32(res + 0x148, 192), wr32(res + 0x168, 108);   // 1536x864 asked
    uint64_t regs[8] = {0, (uint64_t)(uintptr_t)keeper};
    nxrt_game_size_after(r, regs, 8);
    CHECK(rd32(res + 0x148) == 160 && rd32(res + 0x168) == 90);   // 1280x720
    nxrt_game_size_after(r, regs, 8);   // the body wrote nothing: our output stays, the request is the last one
    CHECK(rd32(res + 0x148) == 160 && rd32(res + 0x168) == 90);
    pk_on = 0;   // no ladder: the request
    nxrt_game_size_after(r, regs, 8);
    CHECK(rd32(res + 0x148) == 192 && rd32(res + 0x168) == 108);
    pk_on = 1;
    wr32(res + 0x148, 0);   // not a size: left alone
    nxrt_game_size_after(r, regs, 8);
    CHECK(rd32(res + 0x148) == 0 && rd32(res + 0x168) == 108);
    regs[1] = 0;
    nxrt_game_size_after(r, regs, 8);   // a NULL link
    // field_writer patch form + live (the papier shape)
    CHECK(parse("ff773e90972d544e\t-\t-\tfield_writer\tw=u32@0x3090 h=u32@0x3094 live\tscene size\n") == NXRT_HOOKROWS_OK);
    CHECK(nxrt_game_size_install(BUILD) == 0 && nxrt_game_size_live());
    static uint8_t scene[0x3098];
    uint64_t w = 1600, h = 900;
    nxrt_game_size_field((uint64_t)(uintptr_t)scene, &w, &h);
    CHECK(w == 1280 && h == 720);
    wr32(scene + 0x3090, 1280), wr32(scene + 0x3094, 720);
    nxrt_game_size_tick(10);                       // the generation did not move
    CHECK(rd32(scene + 0x3090) == 1280);
    pk_w = 960, pk_h = 540, pk_gen = 2;
    nxrt_game_size_tick(20);                       // inside the 30-frame window: nothing yet
    CHECK(rd32(scene + 0x3090) == 1280);
    nxrt_game_size_tick(40);
    CHECK(rd32(scene + 0x3090) == 960 && rd32(scene + 0x3094) == 540);
    CHECK(nxrt_game_size_install(NULL) == 0 && !nxrt_game_size_live());   // a build-gated row, no build: none
    w = 1600, h = 900;
    nxrt_game_size_field(0, &w, &h);
    CHECK(w == 1600 && h == 900);
    // scale_at_patch (the chapeau and flan shapes)
    pk_w = 1280, pk_h = 720;
    CHECK(parse("*\t-\t-\tscale_at_patch\tbase=1600x900 min=0.25\tdrawView\n") == NXRT_HOOKROWS_OK);
    CHECK(nxrt_game_size_install(NULL) == 0);
    CHECK(nxrt_game_size_scale(1000) == 800 && nxrt_game_size_scale(0) == 0 && nxrt_game_size_scale(0x80000000u) == 0x80000000u);
    float f; uint32_t b;
    memcpy(&b, &(float){1.0f}, 4);
    b = nxrt_game_size_floor_f32(); memcpy(&f, &b, 4); CHECK(f == 0.8f);   // no floor=: the fraction
    CHECK(parse("*\t-\t-\tscale_at_patch\tbase=1920x1080 min=0.25 floor=0.8333333\tdrs\n") == NXRT_HOOKROWS_OK);
    pk_w = 960, pk_h = 540;
    CHECK(nxrt_game_size_install(NULL) == 0);
    memcpy(&b, &(float){1.0f}, 4);
    b = nxrt_game_size_cap_f32(b); memcpy(&f, &b, 4); CHECK(f == 0.5f);
    memcpy(&b, &(float){0.3f}, 4);
    b = nxrt_game_size_cap_f32(b); memcpy(&f, &b, 4); CHECK(f == 0.3f);   // lower already: kept
    b = nxrt_game_size_floor_f32(); memcpy(&f, &b, 4); CHECK(f == 0.5f);
    pk_w = 1920, pk_h = 1080;
    CHECK(nxrt_game_size_install(NULL) == 0);
    b = nxrt_game_size_floor_f32(); memcpy(&f, &b, 4); CHECK(f == 5.0f / 6.0f);   // the retail floor
    memcpy(&b, &(float){0.9f}, 4);
    b = nxrt_game_size_cap_f32(b); memcpy(&f, &b, 4); CHECK(f == 0.9f);   // fraction 1: nothing capped
    CHECK(nxrt_game_size_scale(1000) == 1000);
    // level_table holds=size (the ombres shape)
    CHECK(parse("*\t0x2948260\t780,740,700,6c0\tlevel_table\tbase=1600x900 axis=w size=1920-64 entries=21 holds=size write=1..20\twidths\n") == NXRT_HOOKROWS_OK);
    r = nxrt_hookrows(&n);
    static int32_t tw[21];
    for (int i = 0; i < 21; i++) tw[i] = 1920 - 64 * i;
    pk_w = 1600, pk_h = 900;
    CHECK(nxrt_game_size_table(r, (uint64_t)(uintptr_t)tw) == 0 && tw[1] == 1856);   // Console: kept
    pk_w = 1280, pk_h = 720;
    CHECK(nxrt_game_size_table(r, (uint64_t)(uintptr_t)tw) == 1);
    CHECK(tw[0] == 1920 && tw[1] == 1280 && tw[9] == 1280 && tw[10] == 1280 && tw[11] == 1216 && tw[20] == 640);
    CHECK(nxrt_game_size_table(r, (uint64_t)(uintptr_t)tw) == 0);   // not the known table any more: kept
    // level_table holds=level (the reves shape)
    CHECK(parse("*\t0x16ed12c\t0,3,6,9\tlevel_table\tbase=1920x1080 axis=h size=1080-36 entries=5 holds=level was=0,3,6,9,10 max=16\tlevels\n") == NXRT_HOOKROWS_OK);
    r = nxrt_hookrows(&n);
    static int32_t tl[5] = {0, 3, 6, 9, 10};
    pk_w = 1920, pk_h = 1080;
    CHECK(nxrt_game_size_table(r, (uint64_t)(uintptr_t)tl) == 0 && tl[0] == 0);
    pk_w = 1280, pk_h = 720;
    CHECK(nxrt_game_size_table(r, (uint64_t)(uintptr_t)tl) == 1);
    CHECK(tl[0] == 10 && tl[1] == 13 && tl[2] == 16 && tl[3] == 16 && tl[4] == 16);
    nxrt_game_size_bind(NULL, NULL);
    nxrt_hookrows_unload();
}

static const th_case cases[] = {
    TH_CASE(t_parse, "CONTRACTS 16 the hook table: parse, refusals, build gate"),
    TH_CASE(t_write, "CONTRACTS 16 write_while: the chain, the test, the counted entries, the range"),
    TH_CASE(t_ortho, "CONTRACTS 16 ortho_widen: parse, the 16:9 test, the widening"),
    TH_CASE(t_values, "CONTRACTS 16 skip_if values row; CONTRACTS 13 write rows: targets, expect"),
    TH_CASE(t_size, "CONTRACTS 16.1 game size rows: field_writer (hook, patch, live), scale_at_patch, level_table"),
    TH_CASE(t_scale, "CONTRACTS 16.2 scale_arg: parse, refusals, the percent"),
};
TH_MAIN(cases)
