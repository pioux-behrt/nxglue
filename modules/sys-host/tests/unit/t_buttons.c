// tests/unit/t_buttons.c: button prompts (r13, CONTRACTS 4.11): the type-5 font is sys-host's own glyph bank, and the
// cmap follows the row value and the device facts: glyph(code) = drawing[set][host control bound to the console
// control the code names][style]. SPDX-License-Identifier: MIT
//
// The expected glyphs are read from the bank's NXBG table here (a second reader), and the served font's cmap is
// looked up like a font engine would (format 4), so the test checks what a game would draw.
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"

static const char *const ENVS[] = {"NXGLUE_FONT", "NXGLUE_FONT_DIR", "NXGLUE_FONT_SOURCE", "NXGLUE_BUTTON_PROMPTS", NULL};
typedef struct { FakeHost f; FakeFonts ff; SyshostInstance *inst; } Rig;
static void rig_init(Rig *r) {
    for (const char *const *e = ENVS; *e; e++) unsetenv(*e);
    fake_host_init(&r->f, SYSHOST_GUEST_LP64, 64u << 20);
    fake_fonts_init(&r->ff);
    r->inst = fake_instance(&r->f, "TPORT");
    SyshostBack b;
    fake_back(&b, NULL, NULL, NULL, &r->ff);
    syshost__test_set_back(r->inst, &b);
}
static void rig_done(Rig *r) { CHECK_EQ(r->f.fatal_calls, 0); syshost_destroy(r->inst); fake_fonts_free(&r->ff); fake_host_free(&r->f); }

static uint32_t u16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static const uint8_t *table(const uint8_t *d, const char *tag) {
    for (uint32_t i = 0; i < u16(d + 4); i++)
        if (!memcmp(d + 12 + 16 * i, tag, 4)) return d + u32(d + 12 + 16 * i + 8);
    return NULL;
}
// a format-4 lookup, as a font engine does it
static uint32_t gid_of(const uint8_t *font, uint32_t cp) {
    const uint8_t *cm = table(font, "cmap");
    CHECK(cm != NULL);
    const uint8_t *s = cm + u32(cm + 8);
    CHECK_EQ(u16(s), 4u);
    uint32_t seg = u16(s + 6) / 2;
    for (uint32_t i = 0; i < seg; i++) {
        if (cp > u16(s + 14 + 2 * i)) continue;
        if (cp < u16(s + 16 + 2 * seg + 2 * i)) return 0;
        CHECK_EQ(u16(s + 16 + 6 * seg + 2 * i), 0u);    // (the bank uses idDelta only)
        return (cp + u16(s + 16 + 4 * seg + 2 * i)) & 0xFFFF;
    }
    return 0;
}
// the bank's own answer: family f (0 nintendo, 1 xbox, 2 playstation, 3 positional), host button h, style
static uint32_t want_pad(uint32_t f, uint32_t h, uint32_t style) {
    uint64_t n;
    const uint8_t *nx = table(syshost__back_font_buttons(&n), "NXBG");
    return u16(nx + 18 + 4 * (f * u16(nx + 8) + h) + 2 * style);
}
static uint32_t want_key(uint32_t usage, uint32_t style) {
    uint64_t n;
    const uint8_t *nx = table(syshost__back_font_buttons(&n), "NXBG");
    const uint8_t *k = nx + 18 + 4 * u16(nx + 6) * u16(nx + 8);
    for (uint32_t i = 0; i < u16(nx + 10); i++) if (u16(k + 6 * i) == usage) return u16(k + 6 * i + 2 + 2 * style);
    return 0xFFFF;
}
static uint32_t want_none(uint32_t style) {
    uint64_t n;
    const uint8_t *nx = table(syshost__back_font_buttons(&n), "NXBG");
    return u16(nx + 18 + 4 * u16(nx + 6) * u16(nx + 8) + 6 * u16(nx + 10) + 2 * style);
}
static const uint8_t *serve(Rig *r) {
    uint64_t ga = 0, size = 0;
    CHECK_EQ(syshost_pl_font(r->inst, 5, &ga, &size), SYSHOST_OK);
    return (const uint8_t *)r->f.host.g2h(&r->f, ga, size, 0);
}
// the console's own positions, as input-host's Switch layout binds them by default
static SyshostButtonFacts facts(uint32_t device, uint32_t family) {
    SyshostButtonFacts f;
    memset(&f, 0, sizeof f);
    f.size = sizeof f, f.device = device, f.family = family;
    for (int i = 0; i < SYSHOST_BTN_CONTROLS; i++) f.pad[i] = -1;
    f.pad[SYSHOST_BTN_A] = SYSHOST_BTN_POS_EAST, f.pad[SYSHOST_BTN_B] = SYSHOST_BTN_POS_SOUTH;
    f.pad[SYSHOST_BTN_X] = SYSHOST_BTN_POS_NORTH, f.pad[SYSHOST_BTN_Y] = SYSHOST_BTN_POS_WEST;
    f.pad[SYSHOST_BTN_PLUS] = SYSHOST_BTN_POS_START, f.pad[SYSHOST_BTN_ZL] = SYSHOST_BTN_POS_L2;
    f.key[SYSHOST_BTN_A] = 14, f.key[SYSHOST_BTN_B] = 13;   // K, J
    return f;
}
enum { NIN, XBOX, PS, POS };
#define SOUTH 0
#define EAST 1
#define NORTH 3
#define START 9
#define L2 6
#define CP_A 0xE0A0
#define CP_B 0xE0A1
#define CP_ZL 0xE0A6
#define CP_A_FILLED 0xE0E0
#define CP_PLUS 0xE0EF

static void t_no_facts_is_the_console_picture(void) {   // a program without input facts: Nintendo letters at the console's positions
    Rig r;
    rig_init(&r);
    const uint8_t *p = serve(&r);
    CHECK_EQ(gid_of(p, CP_A), want_pad(NIN, EAST, 0));
    CHECK_EQ(gid_of(p, CP_A_FILLED), want_pad(NIN, EAST, 1));
    CHECK_EQ(gid_of(p, CP_B), want_pad(NIN, SOUTH, 0));
    CHECK_EQ(gid_of(p, CP_PLUS), want_pad(NIN, START, 1));
    CHECK(fake_host_log_has(&r.f, "font source: sys-host button prompts"));
    CHECK(fake_host_log_has(&r.f, "button prompts: nintendo (auto, no device facts)"));
    rig_done(&r);
}
static void t_unmapped_code_keeps_hex_ring(void) {
    Rig r;
    rig_init(&r);
    uint64_t n;
    const uint8_t *bank = syshost__back_font_buttons(&n);
    const uint8_t *p = serve(&r);
    CHECK_EQ(gid_of(p, 0xE000), gid_of(bank, 0xE000));
    CHECK_EQ(gid_of(p, 0xE0FF), gid_of(bank, 0xE0FF));
    CHECK(gid_of(p, 0xE000) != 0);
    rig_done(&r);
}
static void t_auto_follows_the_family(void) {   // design 3: the label printed on the button to press
    static const struct { uint32_t fam; int set; } cases[] = {
        {SYSHOST_BTN_FAM_NINTENDO, NIN}, {SYSHOST_BTN_FAM_XBOX, XBOX}, {SYSHOST_BTN_FAM_STEAM, XBOX},
        {SYSHOST_BTN_FAM_PLAYSTATION, PS}, {SYSHOST_BTN_FAM_GENERIC, POS}, {SYSHOST_BTN_FAM_BUILTIN, POS}};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        Rig r;
        rig_init(&r);
        SyshostButtonFacts f = facts(SYSHOST_BTN_DEV_PAD, cases[i].fam);
        CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_OK);
        const uint8_t *p = serve(&r);
        CHECKF(gid_of(p, CP_A) == want_pad((uint32_t)cases[i].set, EAST, 0), "family %u", cases[i].fam);
        CHECKF(gid_of(p, CP_ZL) == want_pad((uint32_t)cases[i].set, L2, 0), "family %u", cases[i].fam);
        rig_done(&r);
    }
}
static void t_rebinding_moves_the_label(void) {   // Xbox pad, console A rebound to south: the prompt shows that pad's A
    Rig r;
    rig_init(&r);
    SyshostButtonFacts f = facts(SYSHOST_BTN_DEV_PAD, SYSHOST_BTN_FAM_XBOX);
    f.pad[SYSHOST_BTN_A] = SYSHOST_BTN_POS_SOUTH, f.pad[SYSHOST_BTN_B] = SYSHOST_BTN_POS_EAST;
    CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_OK);
    const uint8_t *p = serve(&r);
    CHECK_EQ(gid_of(p, CP_A), want_pad(XBOX, SOUTH, 0));
    CHECK_EQ(gid_of(p, CP_B), want_pad(XBOX, EAST, 0));
    rig_done(&r);
}
static void t_builtin_letters_device_fact(void) {   // a built-in pad shows letters only when a device fact names them
    Rig r;
    rig_init(&r);
    SyshostButtonFacts f = facts(SYSHOST_BTN_DEV_PAD, SYSHOST_BTN_FAM_BUILTIN);
    f.letters = SYSHOST_BTN_FAM_XBOX;
    CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_OK);
    CHECK_EQ(gid_of(serve(&r), CP_A), want_pad(XBOX, EAST, 0));
    CHECK(fake_host_log_has(&r.f, "device fact: Xbox letters"));
    rig_done(&r);
}
static void t_keyboard_shows_bound_keys(void) {
    Rig r;
    rig_init(&r);
    SyshostButtonFacts f = facts(SYSHOST_BTN_DEV_KEYBOARD, SYSHOST_BTN_FAM_GENERIC);
    CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_OK);
    const uint8_t *p = serve(&r);
    CHECK(want_key(14, 0) != 0xFFFF);
    CHECK_EQ(gid_of(p, CP_A), want_key(14, 0));
    CHECK_EQ(gid_of(p, CP_A_FILLED), want_key(14, 1));
    CHECK_EQ(gid_of(p, CP_ZL), want_none(0));            // ZL has no key in these facts: the "?" mark
    rig_done(&r);
}
static void t_unbound_control_is_marked(void) {
    Rig r;
    rig_init(&r);
    SyshostButtonFacts f = facts(SYSHOST_BTN_DEV_PAD, SYSHOST_BTN_FAM_NINTENDO);
    f.pad[SYSHOST_BTN_A] = -1;
    CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_OK);
    CHECK_EQ(gid_of(serve(&r), CP_A), want_none(0));
    rig_done(&r);
}
static void t_forced_sets_keep_position(void) {   // every row value; a forced set still goes through the binding
    static const struct { const char *row; int set; } cases[] = {
        {"nintendo", NIN}, {"xbox", XBOX}, {"playstation", PS}, {"positional", POS}};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        Rig r;
        rig_init(&r);
        SyshostButtonFacts f = facts(SYSHOST_BTN_DEV_PAD, SYSHOST_BTN_FAM_PLAYSTATION);
        f.pad[SYSHOST_BTN_A] = SYSHOST_BTN_POS_NORTH;
        CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_OK);
        CHECK_EQ(syshost_menu_set(r.inst, "button_prompts", cases[i].row, SYSHOST_ORIGIN_INI), SYSHOST_OK);
        CHECKF(gid_of(serve(&r), CP_A) == want_pad((uint32_t)cases[i].set, NORTH, 0), "row %s", cases[i].row);
        rig_done(&r);
    }
    Rig r;   // Keyboard forced while a pad is in use
    rig_init(&r);
    SyshostButtonFacts f = facts(SYSHOST_BTN_DEV_PAD, SYSHOST_BTN_FAM_XBOX);
    CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_OK);
    setenv("NXGLUE_BUTTON_PROMPTS", "Keyboard", 1);   // (the environment, any case, the label form)
    syshost_destroy(r.inst);
    r.inst = fake_instance(&r.f, "TPORT");
    SyshostBack b;
    fake_back(&b, NULL, NULL, NULL, &r.ff);
    syshost__test_set_back(r.inst, &b);
    CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_OK);
    CHECK_EQ(gid_of(serve(&r), CP_A), want_key(14, 0));
    unsetenv("NXGLUE_BUTTON_PROMPTS");
    rig_done(&r);
}
static void t_later_change_rewrites_in_place(void) {   // facts after the request, then a row change: same guest copy
    Rig r;
    rig_init(&r);
    const uint8_t *p = serve(&r);
    CHECK_EQ(gid_of(p, CP_A), want_pad(NIN, EAST, 0));
    SyshostButtonFacts f = facts(SYSHOST_BTN_DEV_PAD, SYSHOST_BTN_FAM_PLAYSTATION);
    CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_OK);
    CHECK_EQ(gid_of(p, CP_A), want_pad(PS, EAST, 0));
    CHECK_EQ(syshost_menu_set(r.inst, "button_prompts", "positional", SYSHOST_ORIGIN_MENU), SYSHOST_OK);
    CHECK_EQ(gid_of(p, CP_A), want_pad(POS, EAST, 0));
    CHECK_EQ(syshost_pl_buttons(r.inst, NULL), SYSHOST_OK);
    CHECK_EQ(gid_of(p, CP_A), want_pad(POS, EAST, 0));    // (still forced)
    uint64_t n;
    const uint8_t *bank = syshost__back_font_buttons(&n);
    size_t diff = 0;
    for (uint64_t i = 0; i < n; i++) diff += p[i] != bank[i];
    CHECK(diff > 0 && diff <= 512);                        // only idDelta bytes move
    rig_done(&r);
}
static void t_console_font_row(void) {   // ours by default; "Console font" listed only with a dump Ext font
    Rig r;
    rig_init(&r);
    SyshostMenuRow rows[SYSHOST_MENU_MAX_ROWS];
    for (int i = 0; i < SYSHOST_MENU_MAX_ROWS; i++) rows[i].size = sizeof rows[i];
    int n = 0, k = -1;
    CHECK_EQ(syshost_menu_rows(r.inst, SYSHOST_MENU_SYSTEM, rows, SYSHOST_MENU_MAX_ROWS, &n), SYSHOST_OK);
    for (int i = 0; i < n; i++) if (!strcmp(rows[i].name, "button_prompts")) k = i;
    CHECK(k >= 0);
    CHECK_EQ(rows[k].choice_count, 6u);
    const char *label = NULL;
    CHECK_EQ(syshost_menu_choice(&rows[k], 5, NULL, &label, NULL), SYSHOST_OK);
    CHECK_STR(label, "Positional");                        // the last value every player sees
    // Console font chosen without a dump: ours
    CHECK_EQ(syshost_menu_set(r.inst, "button_prompts", "console", SYSHOST_ORIGIN_INI), SYSHOST_OK);
    uint64_t bn;
    syshost__back_font_buttons(&bn);
    uint64_t ga, size;
    CHECK_EQ(syshost_pl_font(r.inst, 5, &ga, &size), SYSHOST_OK);
    CHECK_EQ(size, bn);
    CHECK(fake_host_log_has(&r.f, "dump has no Ext font"));
    rig_done(&r);
    // with a dump Ext font: listed (7 values) and served only when chosen
    rig_init(&r);
    uint64_t dn;
    const char *tags[] = {"cmap", "glyf", "head", "DEXT", NULL};
    uint8_t *d = fake_font_sfnt(0x00010000, tags, 1, &dn);
    fake_fonts_add_file(&r.ff, "fonts/nintendo_ext_003.ttf", d, dn);
    free(d);
    CHECK_EQ(syshost_menu_rows(r.inst, SYSHOST_MENU_SYSTEM, rows, SYSHOST_MENU_MAX_ROWS, &n), SYSHOST_OK);
    CHECK_EQ(rows[k].choice_count, 7u);
    CHECK_EQ(syshost_menu_choice(&rows[k], 6, NULL, &label, NULL), SYSHOST_OK);
    CHECK_STR(label, "Console font");
    CHECK_EQ(syshost_pl_font(r.inst, 5, &ga, &size), SYSHOST_OK);   // default auto: ours, the dump is not used
    CHECK_EQ(size, bn);
    rig_done(&r);
}
static void t_player_file_wins(void) {   // NXGLUE_FONT=ext:<file>: the player's own file over everything
    Rig r;
    rig_init(&r);
    uint64_t dn;
    const char *tags[] = {"cmap", "glyf", "head", "MINE", NULL};
    uint8_t *d = fake_font_sfnt(0x00010000, tags, 1, &dn);
    fake_fonts_add_file(&r.ff, "/e/mine.ttf", d, dn);
    free(d);
    setenv("NXGLUE_FONT", "ext:/e/mine.ttf", 1);
    const uint8_t *p = serve(&r);
    CHECK(!memcmp(p + 12 + 16 * 3, "MINE", 4));
    SyshostButtonFacts f = facts(SYSHOST_BTN_DEV_PAD, SYSHOST_BTN_FAM_XBOX);
    CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_OK);   // never rewrites a font that is not the bank
    CHECK(!memcmp(p + 12 + 16 * 3, "MINE", 4));
    unsetenv("NXGLUE_FONT");
    rig_done(&r);
}
static void t_bad_arguments(void) {
    Rig r;
    rig_init(&r);
    SyshostButtonFacts f = facts(SYSHOST_BTN_DEV_PAD, SYSHOST_BTN_FAM_XBOX);
    CHECK_EQ(syshost_pl_buttons(NULL, &f), SYSHOST_E_INVALID);
    f.size = 8;
    CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_pl_buttons(r.inst, NULL), SYSHOST_OK);
    rig_done(&r);
}
static void t_reset_serves_again(void) {   // reset: the guest heap is gone; the next request makes a new copy
    Rig r;
    rig_init(&r);
    serve(&r);
    CHECK_EQ(syshost_reset(r.inst), SYSHOST_OK);
    SyshostButtonFacts f = facts(SYSHOST_BTN_DEV_PAD, SYSHOST_BTN_FAM_XBOX);
    CHECK_EQ(syshost_pl_buttons(r.inst, &f), SYSHOST_OK);   // (no copy to rewrite: nothing touched)
    CHECK_EQ(gid_of(serve(&r), CP_A), want_pad(XBOX, EAST, 0));
    rig_done(&r);
}

static const th_case cases[] = {
    TH_CASE(t_no_facts_is_the_console_picture, "CONTRACTS 4.11 default"),
    TH_CASE(t_unmapped_code_keeps_hex_ring, "4.11 bank"),
    TH_CASE(t_auto_follows_the_family, "4.11 auto"),
    TH_CASE(t_rebinding_moves_the_label, "4.11 binding"),
    TH_CASE(t_builtin_letters_device_fact, "4.11 auto, device fact"),
    TH_CASE(t_keyboard_shows_bound_keys, "4.11 keyboard"),
    TH_CASE(t_unbound_control_is_marked, "4.11 binding"),
    TH_CASE(t_forced_sets_keep_position, "4.11 row"),
    TH_CASE(t_later_change_rewrites_in_place, "4.11 rewrite"),
    TH_CASE(t_console_font_row, "4.11 Console font"),
    TH_CASE(t_player_file_wins, "4.11 order"),
    TH_CASE(t_bad_arguments, "4.11 arguments"),
    TH_CASE(t_reset_serves_again, "4.11 reset"),
};
TH_MAIN(cases)
