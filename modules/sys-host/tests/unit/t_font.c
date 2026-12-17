// tests/unit/t_font.c: the shared font (pl), M1. SPDX-License-Identifier: MIT
//
// Upstream issue (super-odyssey-pc-recomp #16, 11-12) and all seven ports: "FATAL: no usable system font substitute" on
// a Linux without the hard-coded font paths. sys-host's rule (CONTRACTS 4.1): syshost_pl_font never calls
// SyshostHost.fatal; with no env font, no dump, no user or OS font it answers with the embedded fallback
// (M PLUS 1p Regular, OFL) for every SharedFontType. Inputs are fakes (FakeFonts: candidates, an in-memory file map,
// synthetic sfnt files): no font file of any OS is read. The helper's 14 cases from the graphics library
// are split: the file-finding half is in t_font_os.c, the rest is here.
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"

static const char *const ENVS[] = {"NXGLUE_FONT", "NXGLUE_FONT_DIR", "NXGLUE_FONT_SOURCE", "NXGLUE_BUTTON_PROMPTS",
                                   NULL};
typedef struct { FakeHost f; FakeFonts ff; SyshostInstance *inst; } Rig;

static void rig_init(Rig *r, uint32_t guest_abi) {
    for (const char *const *e = ENVS; *e; e++) unsetenv(*e);
    fake_host_init(&r->f, guest_abi, 64u << 20);
    fake_fonts_init(&r->ff);
    r->inst = fake_instance(&r->f, "TPORT");
    SyshostBack b;
    fake_back(&b, NULL, NULL, NULL, &r->ff);
    syshost__test_set_back(r->inst, &b);
}

// a synthetic sfnt whose 4th table is named `tag`, so a test can tell which file it got
static uint8_t *mk(uint32_t ver, const char *tag, int faces, uint64_t *len) {
    const char *tags[] = {"cmap", "glyf", "head", tag, NULL};
    if (ver == 0x4F54544F) tags[1] = "CFF ";
    return fake_font_sfnt(ver, tags, faces, len);
}
static void put(Rig *r, const char *path, uint32_t ver, const char *tag) {
    uint64_t n;
    uint8_t *d = mk(ver, tag, 1, &n);
    fake_fonts_add_file(&r->ff, path, d, n);
    free(d);
}
static void put_tt(Rig *r, const char *path, const char *tag) { put(r, path, 0x00010000, tag); }
static const uint8_t *guest(Rig *r, uint64_t ga, uint64_t n) { return (const uint8_t *)r->f.host.g2h(&r->f, ga, n, 0); }
static int tag_is(const uint8_t *p, const char *tag) { return memcmp(p + 12 + 16 * 3, tag, 4) == 0; }
static int is_bundled(Rig *r, uint64_t ga, uint64_t size) {
    uint64_t bn;
    const uint8_t *b = syshost__back_font_bundled(&bn);
    const uint8_t *p = guest(r, ga, size);
    return size == bn && p && memcmp(p, b, bn) == 0;
}
static uint64_t pl(Rig *r, uint32_t type, uint64_t *size) {
    uint64_t ga = 0;
    *size = 0;
    int rc = syshost_pl_font(r->inst, type, &ga, size);
    CHECKF(rc == SYSHOST_OK, "type %u: %s", type, syshost_result_name(rc));
    CHECK(ga && *size >= 12);
    return ga;
}
static void rig_done(Rig *r) { CHECK_EQ(r->f.fatal_calls, 0); syshost_destroy(r->inst); fake_fonts_free(&r->ff); fake_host_free(&r->f); }

static int is_truetype_sfnt(const uint8_t *p, uint64_t n) {
    if (n < 12) return 0;
    return (p[0] == 0 && p[1] == 1 && p[2] == 0 && p[3] == 0) || memcmp(p, "true", 4) == 0;
}

// ---- the two cases that were expected failures in M0
static void t_standard_font_without_system_fonts(void) {
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);   // no OS fonts, no files
    uint64_t size;
    uint64_t ga = pl(&r, 0, &size);     // Standard
    CHECK(size > 1000);
    const uint8_t *p = guest(&r, ga, size);
    CHECK(p && is_truetype_sfnt(p, size));          // the guest gets a plain TrueType sfnt
    CHECK(is_bundled(&r, ga, size));
    CHECK(fake_host_log_has(&r.f, "[pl]"));         // the one [pl] line names the source
    CHECK(fake_host_log_has(&r.f, "bundled"));
    rig_done(&r);
}
static void t_every_type_answers_without_system_fonts(void) {
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    for (uint32_t type = 0; type <= 5; type++) {    // Standard ... NintendoExt
        uint64_t size;
        pl(&r, type, &size);
    }
    rig_done(&r);
}
static void t_bad_arguments(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    SyshostInstance *inst = fake_instance(&f, NULL);
    uint64_t a, s;
    CHECK_EQ(syshost_pl_font(NULL, 0, &a, &s), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_pl_font(inst, 0, NULL, &s), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_pl_font(inst, 6, &a, &s), SYSHOST_E_INVALID);
    CHECK_EQ(f.fatal_calls, 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}

// ---- the embedded font itself
static void t_embedded_font_is_static_truetype(void) {
    uint64_t n;
    const uint8_t *b = syshost__back_font_bundled(&n);
    CHECK_EQ(n, 1758688);                            // MPLUS1p-Regular.ttf, third_party/fonts
    CHECK(is_truetype_sfnt(b, n));
    int has_glyf = 0, has_cmap = 0, has_fvar = 0, has_cff = 0;
    uint32_t nt = (uint32_t)b[4] << 8 | b[5];
    for (uint32_t i = 0; i < nt; i++) {
        const uint8_t *e = b + 12 + 16 * i;
        has_glyf |= !memcmp(e, "glyf", 4), has_cmap |= !memcmp(e, "cmap", 4), has_fvar |= !memcmp(e, "fvar", 4);
        has_cff |= !memcmp(e, "CFF ", 4) || !memcmp(e, "CFF2", 4);
    }
    CHECK(has_glyf && has_cmap && !has_fvar && !has_cff);
}

// ---- env, dump
static void t_env_first(void) {   // NXGLUE_FONT (std) wins over every other source; a CFF env font is taken (the player asked)
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put(&r, "/e/mine.otf", 0x4F54544F, "ENVF");
    put_tt(&r, "fonts/nintendo_udsg-r_std_003.ttf", "DUMP");
    put_tt(&r, "/sys/a.ttf", "SYST");
    fake_fonts_add_system(&r.ff, "", "/sys/a.ttf", 0);
    setenv("NXGLUE_FONT", "/e/mine.otf", 1);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "ENVF"));
    CHECK(fake_host_log_has(&r.f, "environment"));
    CHECK(fake_host_log_has(&r.f, "CFF"));
    rig_done(&r);
}
static void t_font_list_slots(void) {   // NXGLUE_FONT: a bare file is std, slot words pick the type, the first entry wins
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "/e/a.ttf", "AAAA");
    put_tt(&r, "/e/b.ttf", "BBBB");
    setenv("NXGLUE_FONT", "/e/a.ttf", 1);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "AAAA"));
    rig_done(&r);
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "/e/a.ttf", "AAAA");
    put_tt(&r, "/e/b.ttf", "BBBB");
    setenv("NXGLUE_FONT", "ko:/e/a.ttf,std:/e/b.ttf,std:/e/a.ttf", 1);
    ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "BBBB"));
    ga = pl(&r, 4, &size);
    CHECK(tag_is(guest(&r, ga, size), "AAAA"));
    rig_done(&r);
}
static void t_env_bad_falls_through(void) {   // a missing or non-font env file is skipped, no error
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "fonts/nintendo_udsg-r_std_003.ttf", "DUMP");
    fake_fonts_add_file(&r.ff, "/e/junk.ttf", "not a font at all", 17);
    setenv("NXGLUE_FONT", "/nonexistent/font.ttf", 1);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "DUMP"));
    rig_done(&r);
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "fonts/nintendo_udsg-r_std_003.ttf", "DUMP");
    fake_fonts_add_file(&r.ff, "/e/junk.ttf", "not a font at all", 17);
    setenv("NXGLUE_FONT", "/e/junk.ttf", 1);
    ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "DUMP"));
    rig_done(&r);
}
// the console's obfuscated .bfttf, REAL layout (checked against a console dump): bytes 0-3 magic 7F 9A 02 18 and 4-7 the
// size, big-endian (= file length - 8), both XORed byte-wise with the key 49 62 18 06; then the sfnt XORed with the same key
static size_t bfttf_of(const uint8_t *ttf, size_t n, uint8_t *enc) {
    static const uint8_t key[4] = {0x49, 0x62, 0x18, 0x06};
    const uint8_t hdr[8] = {0x7F, 0x9A, 0x02, 0x18, (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
    for (int i = 0; i < 8; i++) enc[i] = hdr[i] ^ key[i & 3];
    for (size_t i = 0; i < n; i++) enc[8 + i] = ttf[i] ^ key[i & 3];
    return 8 + n;
}
static void t_dump_bfttf_decoded(void) {   // the obfuscated .bfttf is decoded to the sfnt; a damaged one falls through to bundled
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    uint64_t n;
    uint8_t *ttf = mk(0x00010000, "BFTT", 1, &n);
    uint8_t *enc = (uint8_t *)malloc(n + 16);
    size_t el = bfttf_of(ttf, (size_t)n, enc);
    fake_fonts_add_file(&r.ff, "fonts/nintendo_udsg-r_std_003.bfttf", enc, el);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK_EQ(size, n);
    CHECK(!memcmp(guest(&r, ga, size), ttf, (size_t)n));
    CHECK(fake_host_log_has(&r.f, "console dump"));
    rig_done(&r);
    rig_init(&r, SYSHOST_GUEST_LP64);
    enc[9] ^= 0x55;
    fake_fonts_add_file(&r.ff, "fonts/nintendo_udsg-r_std_003.bfttf", enc, el);
    ga = pl(&r, 0, &size);
    CHECK(is_bundled(&r, ga, size));
    rig_done(&r);
    free(ttf), free(enc);
}
static void t_dump_dir_setting(void) {   // NXGLUE_FONT_DIR names the folder of the dump
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "/data/dump/nintendo_udsg-r_std_003.ttf", "DDIR");
    setenv("NXGLUE_FONT_DIR", "/data/dump", 1);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "DDIR"));
    rig_done(&r);
}

// ---- the OS candidates and the outline rules
static void t_os_candidate_used(void) {
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "/sys/a.ttf", "SYST");
    fake_fonts_add_system(&r.ff, "", "/sys/a.ttf", 0);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "SYST"));
    CHECK(fake_host_log_has(&r.f, "system font: /sys/a.ttf"));
    rig_done(&r);
}
static void t_cff_and_no_cmap_and_variable_skipped(void) {   // 'OTTO', no cmap, fvar: next candidate; all bad: bundled
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put(&r, "/sys/cff.ttf", 0x4F54544F, "CFFF");
    const char *nocmap[] = {"glyf", "head", NULL};
    uint64_t n;
    uint8_t *d = fake_font_sfnt(0x00010000, nocmap, 1, &n);
    fake_fonts_add_file(&r.ff, "/sys/nocmap.ttf", d, n);
    free(d);
    const char *var[] = {"cmap", "glyf", "fvar", "VARF", NULL};
    d = fake_font_sfnt(0x00010000, var, 1, &n);
    fake_fonts_add_file(&r.ff, "/sys/var.ttf", d, n);
    free(d);
    fake_fonts_add_system(&r.ff, "", "/sys/cff.ttf", 0);
    fake_fonts_add_system(&r.ff, "", "/sys/nocmap.ttf", 0);
    fake_fonts_add_system(&r.ff, "", "/sys/var.ttf", 0);
    fake_fonts_add_system(&r.ff, "", "/sys/missing.ttf", 0);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(is_bundled(&r, ga, size));                 // none of the four is usable
    put_tt(&r, "/sys/good.ttf", "GOOD");
    fake_fonts_add_system(&r.ff, "", "/sys/good.ttf", 0);   // a fifth candidate, TrueType
    syshost_reset(r.inst);
    ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "GOOD"));      // the best-ranked ones were skipped, not the whole OS list
    rig_done(&r);
}
static void t_ttc_face_index_cut(void) {   // a .ttc candidate comes out as a standalone sfnt of its face
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    const char *tags[] = {"cmap", "glyf", "head", "TTCF", NULL};
    uint64_t n;
    uint8_t *ttc = fake_font_sfnt(0x00010000, tags, 2, &n);
    fake_fonts_add_file(&r.ff, "/sys/a.ttc", ttc, n);
    fake_fonts_add_system(&r.ff, "", "/sys/a.ttc", 1);
    uint64_t size, ga = pl(&r, 0, &size);
    const uint8_t *p = guest(&r, ga, size);
    CHECK(p && !memcmp(p, "\0\1\0\0", 4) && tag_is(p, "TTCF"));
    CHECK(size == 12 + 16 * 4 + 12 + FAKE_FONT_CMAP_LEN);   // one face, not the collection
    CHECK(p[4] == 0 && p[5] == 4);
    free(ttc);
    rig_done(&r);
}
// a two-face collection whose faces carry a name table with PostScript names (id 6), for face_index -1
static uint8_t *named_ttc(const char *ps0, const char *ps1, uint64_t *len) {
    const char *ps[2] = {ps0, ps1};
    uint32_t head = 12 + 8, dir = 12 + 16 * 3, nl[2], total = head;
    for (int i = 0; i < 2; i++) { nl[i] = 18 + 2 * (uint32_t)strlen(ps[i]); total += dir + FAKE_FONT_CMAP_LEN + 4 + nl[i]; total = (total + 3) & ~3u; }
    uint8_t *p = (uint8_t *)calloc(1, total + 16);
    memcpy(p, "ttcf", 4);
    p[5] = 1, p[11] = 2;
    uint32_t pos = head;
    for (int i = 0; i < 2; i++) {
        uint32_t o = pos;
        p[12 + 4 * i + 2] = (uint8_t)(o >> 8), p[12 + 4 * i + 3] = (uint8_t)o;
        p[o + 1] = 1, p[o + 5] = 3;                                          // 0x00010000, 3 tables
        uint32_t data = o + dir;
        const char *tg[3] = {"cmap", "glyf", "name"};
        uint32_t sz[3] = {FAKE_FONT_CMAP_LEN, 4, nl[i]};
        for (int t = 0; t < 3; t++) {
            uint8_t *e = p + o + 12 + 16 * t;
            memcpy(e, tg[t], 4);
            e[10] = (uint8_t)(data >> 8), e[11] = (uint8_t)data, e[15] = (uint8_t)sz[t];
            e[14] = (uint8_t)(sz[t] >> 8);
            if (t == 0) fake_font_fill_cmap(p + data);
            if (t == 2) {                                                    // name table
                uint8_t *nt = p + data;
                nt[3] = 1, nt[5] = 18;                                      // format 0, count 1, string offset 18
                nt[6 + 1] = 3, nt[6 + 3] = 1, nt[6 + 5] = 9, nt[6 + 4] = 4;   // platform 3, enc 1, lang 0x0409
                nt[6 + 7] = 6;                                               // name id 6
                nt[6 + 9] = (uint8_t)(2 * strlen(ps[i]));
                for (size_t k = 0; k < strlen(ps[i]); k++) nt[18 + 2 * k + 1] = (uint8_t)ps[i][k];
            }
            data += (sz[t] + 3) & ~3u;
        }
        pos = (data + 3) & ~3u;
    }
    *len = pos;
    return p;
}
static void t_ttc_face_by_postscript_name(void) {   // face_index -1 + ps_name: the face whose name matches (macOS CoreText gives no index)
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    uint64_t n;
    uint8_t *ttc = named_ttc("SampleSC-Regular", "SampleTC-Regular", &n);
    fake_fonts_add_file(&r.ff, "/sys/s.ttc", ttc, n);
    fake_fonts_add_system(&r.ff, "zh-tw", "/sys/s.ttc", -1);
    strcpy(r.ff.cand[0].c.ps_name, "SampleTC-Regular");
    uint64_t size, ga = pl(&r, 3, &size);            // Chinese traditional
    const uint8_t *p = guest(&r, ga, size);
    CHECK(p && p[0] == 0 && p[1] == 1 && size > 0);
    // face 1 is the second in the file: its name table holds "SampleTC"
    CHECK(memmem(p, size, "\0S\0a\0m\0p\0l\0e\0T\0C", 16) != NULL);
    CHECK(fake_host_log_has(&r.f, "system font: /sys/s.ttc"));
    free(ttc);
    rig_done(&r);
}

// ---- per type
static void t_per_type_os_fonts(void) {   // Chinese and Korean come from the OS query for their own language
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "/sys/std.ttf", "STDF");
    put_tt(&r, "/sys/cn.ttf", "CNNN");
    put_tt(&r, "/sys/tw.ttf", "TWWW");
    put_tt(&r, "/sys/ko.ttf", "KOOO");
    fake_fonts_add_system(&r.ff, "", "/sys/std.ttf", 0);
    fake_fonts_add_system(&r.ff, "zh-cn", "/sys/cn.ttf", 0);
    fake_fonts_add_system(&r.ff, "zh-tw", "/sys/tw.ttf", 0);
    fake_fonts_add_system(&r.ff, "ko", "/sys/ko.ttf", 0);
    static const char *const want[5] = {"STDF", "CNNN", "CNNN", "TWWW", "KOOO"};
    for (uint32_t t = 0; t < 5; t++) {
        uint64_t size, ga = pl(&r, t, &size);
        CHECKF(tag_is(guest(&r, ga, size), want[t]), "type %u", t);
    }
    CHECK(fake_host_log_has(&r.f, "[type 3]"));
    uint64_t size, ga = pl(&r, 5, &size), bn;     // NintendoExt: no dump, so sys-host's own button bank (r13), not Standard
    const uint8_t *bank = syshost__back_font_buttons(&bn);
    CHECK(size == bn && !memcmp(guest(&r, ga, size), bank, 12));
    CHECK(fake_host_log_has(&r.f, "sys-host button prompts"));
    CHECK(!fake_host_log_has(&r.f, "type 5: no font of its own"));
    rig_done(&r);
}
static void t_typed_without_own_font_shares_standard(void) {   // no zh-cn font: the Standard copy (same guest address)
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "/sys/std.ttf", "STDF");
    fake_fonts_add_system(&r.ff, "", "/sys/std.ttf", 0);
    uint64_t s0, s1, a0 = pl(&r, 0, &s0), a1 = pl(&r, 1, &s1);
    CHECK(a0 == a1 && s0 == s1);
    uint64_t again = pl(&r, 1, &s1);                 // asked twice: the same copy, no second allocation
    CHECK_EQ(again, a1);
    syshost_destroy(r.inst);
    CHECK_EQ(r.f.guest_frees, 1);                    // one copy given back, not two
    r.inst = fake_instance(&r.f, NULL);
    rig_done(&r);
}
static void t_typed_same_bytes_as_standard_share_a_copy(void) {   // the OS answers zh-cn with the Standard file: one guest copy
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "/sys/std.ttf", "STDF");
    fake_fonts_add_system(&r.ff, "", "/sys/std.ttf", 0);
    fake_fonts_add_system(&r.ff, "zh-cn", "/sys/std.ttf", 0);
    fake_fonts_add_system(&r.ff, "ko", "/sys/std.ttf", 0);
    uint64_t s0, s1, s4, a1 = pl(&r, 1, &s1), a0 = pl(&r, 0, &s0), a4 = pl(&r, 4, &s4);
    CHECK(a0 == a1 && a0 == a4 && s0 == s1 && s0 == s4);
    CHECK(fake_host_log_has(&r.f, "the same font as Standard"));
    syshost_destroy(r.inst);
    CHECK_EQ(r.f.guest_frees, 1);
    r.inst = fake_instance(&r.f, NULL);
    rig_done(&r);
}
static void t_typed_env_files(void) {   // NXGLUE_FONT slots cn / ko / ext, any sfnt
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "/e/cn.ttf", "ECNN");
    put(&r, "/e/ext.otf", 0x4F54544F, "EEXT");
    put_tt(&r, "/e/ko.ttf", "EKOO");
    setenv("NXGLUE_FONT", "cn:/e/cn.ttf,ko:/e/ko.ttf,ext:/e/ext.otf", 1);
    uint64_t size, ga = pl(&r, 2, &size);
    CHECK(tag_is(guest(&r, ga, size), "ECNN"));
    ga = pl(&r, 4, &size);
    CHECK(tag_is(guest(&r, ga, size), "EKOO"));
    ga = pl(&r, 5, &size);
    CHECK(tag_is(guest(&r, ga, size), "EEXT"));
    ga = pl(&r, 3, &size);                           // traditional: nothing set, Standard (bundled here)
    CHECK(is_bundled(&r, ga, size));
    rig_done(&r);
}
static void t_ext_font_from_dump(void) {   // the button glyph font from the player's dump (row "Console font"); other types never use it
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "fonts/nintendo_ext_003.ttf", "BTNS");
    CHECK_EQ(syshost_menu_set(r.inst, "button_prompts", "console", SYSHOST_ORIGIN_INI), SYSHOST_OK);
    uint64_t size, ga = pl(&r, 5, &size);
    CHECK(tag_is(guest(&r, ga, size), "BTNS"));
    ga = pl(&r, 0, &size);
    CHECK(is_bundled(&r, ga, size));
    rig_done(&r);
}

// ---- NXGLUE_FONT_SOURCE
static void t_source_setting(void) {
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "/e/a.ttf", "AAAA");
    put_tt(&r, "/sys/s.ttf", "SYST");
    fake_fonts_add_system(&r.ff, "", "/sys/s.ttf", 0);
    setenv("NXGLUE_FONT", "/e/a.ttf", 1);
    setenv("NXGLUE_FONT_SOURCE", "system", 1);      // no environment file, no dump
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "SYST"));
    rig_done(&r);
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "/e/a.ttf", "AAAA");
    put_tt(&r, "/sys/s.ttf", "SYST");
    fake_fonts_add_system(&r.ff, "", "/sys/s.ttf", 0);
    setenv("NXGLUE_FONT", "/e/a.ttf", 1);
    setenv("NXGLUE_FONT_SOURCE", "bundled", 1);     // only the embedded font
    ga = pl(&r, 0, &size);
    CHECK(is_bundled(&r, ga, size));
    CHECK_EQ(r.ff.queries, 0);                       // the OS was not even asked
    rig_done(&r);
}

// ---- never a fatal error
static void t_broken_install_is_an_error_not_a_crash(void) {   // no bundled font at all, or a CFF one: NOT_FOUND, no fatal
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    fake_fonts_set_bundled(&r.ff, NULL, 0);
    uint64_t ga = 0, size = 0;
    CHECK_EQ(syshost_pl_font(r.inst, 0, &ga, &size), SYSHOST_E_NOT_FOUND);
    CHECK_EQ(syshost_pl_font(r.inst, 3, &ga, &size), SYSHOST_E_NOT_FOUND);
    CHECK(fake_host_log_has(&r.f, "[pl] no usable font"));
    uint64_t n;
    uint8_t *cff = mk(0x4F54544F, "CFFF", 1, &n);
    fake_fonts_set_bundled(&r.ff, cff, n);           // a CFF bundled font is refused too
    syshost_reset(r.inst);
    CHECK_EQ(syshost_pl_font(r.inst, 0, &ga, &size), SYSHOST_E_NOT_FOUND);
    free(cff);
    rig_done(&r);
}
static void t_reset_looks_up_again(void) {
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "/e/a.ttf", "AAAA");
    put_tt(&r, "/e/b.ttf", "BBBB");
    setenv("NXGLUE_FONT", "/e/a.ttf", 1);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "AAAA"));
    setenv("NXGLUE_FONT", "/e/b.ttf", 1);
    uint64_t ga2 = pl(&r, 0, &size);                 // cached until a reset
    CHECK_EQ(ga2, ga);
    CHECK_EQ(syshost_reset(r.inst), SYSHOST_OK);
    ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "BBBB"));
    rig_done(&r);
}
// ---- font fixes of 11-13: bfttf magic, rejection log lines, script coverage, request log
static void t_bfttf_bad_magic_logged(void) {   // a file named .bfttf with a wrong magic is skipped, with a reason, never silently
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    uint64_t n;
    uint8_t *ttf = mk(0x00010000, "BFTT", 1, &n);
    uint8_t *enc = (uint8_t *)malloc(n + 16);
    size_t el = bfttf_of(ttf, (size_t)n, enc);
    enc[0] ^= 0x01;                                  // magic damaged
    fake_fonts_add_file(&r.ff, "fonts/nintendo_udsg-r_std_003.bfttf", enc, el);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(is_bundled(&r, ga, size));
    CHECK(fake_host_log_has(&r.f, "skip fonts/nintendo_udsg-r_std_003.bfttf: bad magic"));
    rig_done(&r);
    free(ttf), free(enc);
}
static void t_missing_sources_logged(void) {   // no env file named a missing file, no dump: lines say so
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    setenv("NXGLUE_FONT", "/nonexistent/f.ttf", 1);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(is_bundled(&r, ga, size));
    CHECK(fake_host_log_has(&r.f, "skip /nonexistent/f.ttf: missing file"));
    CHECK(fake_host_log_has(&r.f, "no console dump file"));
    rig_done(&r);
}
static void t_latin_only_os_font_rejected_for_standard(void) {   // DejaVu-like (no kana, no kanji): skipped with a reason, bundled answers
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    uint64_t n;
    const char *tags[] = {"cmap", "glyf", "head", "LATN", NULL};
    uint8_t *d = fake_font_sfnt(0x00010000, tags, 1, &n);
    fake_font_strip_cjk(d, n);
    fake_fonts_add_file(&r.ff, "/sys/latin.ttf", d, n);
    free(d);
    fake_fonts_add_system(&r.ff, "", "/sys/latin.ttf", 0);
    fake_fonts_add_system(&r.ff, "ja", "/sys/latin.ttf", 0);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(is_bundled(&r, ga, size));
    CHECK(fake_host_log_has(&r.f, "skip /sys/latin.ttf: no coverage"));
    CHECK(fake_host_log_has(&r.f, "bundled M+ 1p"));
    // a ja-query font that covers kana + kanji beats the general query; the Latin one in the general list is never reached first
    put_tt(&r, "/sys/jp.ttf", "JPJP");
    fake_fonts_add_system(&r.ff, "ja", "/sys/jp.ttf", 0);
    syshost_reset(r.inst);
    ga = pl(&r, 0, &size);
    CHECK(tag_is(guest(&r, ga, size), "JPJP"));
    rig_done(&r);
}
static void t_cjk_only_os_font_without_latin_rejected(void) {   // kana + kanji but no Latin (DroidSansFallback-like): skipped with a reason
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    uint64_t n;
    const char *tags[] = {"cmap", "glyf", "head", "CJKO", NULL};
    uint8_t *d = fake_font_sfnt(0x00010000, tags, 1, &n);
    fake_font_strip_latin(d, n);
    fake_fonts_add_file(&r.ff, "/sys/cjkonly.ttf", d, n);
    free(d);
    fake_fonts_add_system(&r.ff, "ja", "/sys/cjkonly.ttf", 0);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(is_bundled(&r, ga, size));
    CHECK(fake_host_log_has(&r.f, "skip /sys/cjkonly.ttf: no coverage"));
    CHECK(fake_host_log_has(&r.f, "Latin"));
    rig_done(&r);
}
static void t_typed_needs_script_coverage(void) {   // Korean from a Latin-only OS font is refused: the type falls back to Standard
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    uint64_t n;
    const char *tags[] = {"cmap", "glyf", "head", "LATN", NULL};
    uint8_t *d = fake_font_sfnt(0x00010000, tags, 1, &n);
    fake_font_strip_cjk(d, n);
    fake_fonts_add_file(&r.ff, "/sys/ko-latin.ttf", d, n);
    free(d);
    fake_fonts_add_system(&r.ff, "ko", "/sys/ko-latin.ttf", 0);
    uint64_t size, ga = pl(&r, 4, &size), s0, ga0 = pl(&r, 0, &s0);
    CHECK_EQ(ga, ga0);
    CHECK(fake_host_log_has(&r.f, "skip /sys/ko-latin.ttf: no coverage"));
    CHECK(fake_host_log_has(&r.f, "type 4: no font of its own"));
    rig_done(&r);
}
static void t_typed_cjk_only_os_font_without_latin_rejected(void) {   // zh-tw from a font with Hanzi but no '?' (DroidSansFallbackFull): Standard
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    uint64_t n;
    const char *tags[] = {"cmap", "glyf", "head", "CJKO", NULL};
    uint8_t *d = fake_font_sfnt(0x00010000, tags, 1, &n);
    fake_font_strip_latin(d, n);
    fake_fonts_add_file(&r.ff, "/sys/droidfb.ttf", d, n);
    free(d);
    fake_fonts_add_system(&r.ff, "zh-tw", "/sys/droidfb.ttf", 0);
    fake_fonts_add_system(&r.ff, "zh-cn", "/sys/droidfb.ttf", 0);
    fake_fonts_add_system(&r.ff, "ko", "/sys/droidfb.ttf", 0);
    uint64_t s0, ga0 = pl(&r, 0, &s0);
    for (uint32_t t = 1; t <= 4; t++) {
        uint64_t size, ga = pl(&r, t, &size);
        CHECKF(ga == ga0, "type %u", t);
    }
    CHECK(fake_host_log_has(&r.f, "skip /sys/droidfb.ttf: no coverage"));
    CHECK(fake_host_log_has(&r.f, "type 3: no font of its own"));
    rig_done(&r);
}
static void t_typed_fonts_from_dump(void) {   // the console dump's Chinese / Korean files, by their console names, before the OS
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    put_tt(&r, "fonts/nintendo_udsg-r_org_zh-cn_003.ttf", "CNOR");
    put_tt(&r, "fonts/nintendo_udsg-r_ext_zh-cn_003.ttf", "CNEX");
    put_tt(&r, "fonts/nintendo_udjxh-db_zh-tw_003.ttf", "TWDB");
    put_tt(&r, "fonts/nintendo_udsg-r_ko_003.ttf", "KODU");
    put_tt(&r, "/sys/ko.ttf", "KOOS");
    fake_fonts_add_system(&r.ff, "ko", "/sys/ko.ttf", 0);
    static const char *const want[5] = {NULL, "CNOR", "CNEX", "TWDB", "KODU"};
    for (uint32_t t = 1; t <= 4; t++) {
        uint64_t size, ga = pl(&r, t, &size);
        CHECKF(tag_is(guest(&r, ga, size), want[t]), "type %u", t);
    }
    CHECK(fake_host_log_has(&r.f, "console dump: fonts/nintendo_udsg-r_ko_003.ttf"));
    rig_done(&r);
}
static void t_request_log_once_per_type(void) {   // every type the game asks for is logged, once
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    uint64_t size;
    pl(&r, 0, &size);
    pl(&r, 4, &size);
    pl(&r, 4, &size);
    CHECK(fake_host_log_has(&r.f, "game requests shared font type 0 (Standard)"));
    CHECK(fake_host_log_has(&r.f, "game requests shared font type 4 (Korean)"));
    CHECK(!fake_host_log_has(&r.f, "game requests shared font type 1 "));
    rig_done(&r);
}
// the real console dump, from a local path only: SYSHOST_TEST_BFTTF=<.bfttf>, optionally SYSHOST_TEST_BFTTF_EXPECT=<decoded .ttf>.
// Never copied into the repo, never committed.
static void t_real_console_dump(void) {
    const char *path = getenv("SYSHOST_TEST_BFTTF"), *expect = getenv("SYSHOST_TEST_BFTTF_EXPECT");
    if (!path || !*path) TH_SKIP("ENV: SYSHOST_TEST_BFTTF not set (real console .bfttf, local only)");
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *enc = (uint8_t *)malloc((size_t)n + 16);
    CHECK_EQ(fread(enc, 1, (size_t)n, f), (size_t)n);
    fclose(f);
    Rig r;
    rig_init(&r, SYSHOST_GUEST_LP64);
    fake_fonts_add_file(&r.ff, "fonts/nintendo_udsg-r_std_003.bfttf", enc, (uint64_t)n);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(fake_host_log_has(&r.f, "console dump"));
    CHECK_EQ(size, (uint64_t)n - 8);
    const uint8_t *p = guest(&r, ga, size);
    CHECK(p && !memcmp(p, "\0\1\0\0", 4));
    if (expect && *expect) {
        FILE *e = fopen(expect, "rb");
        CHECK(e != NULL);
        uint8_t *ex = (uint8_t *)malloc(size + 1);
        CHECK_EQ(fread(ex, 1, size + 1, e), (size_t)size);   // same length (the extra byte must not exist)
        fclose(e);
        CHECK(!memcmp(p, ex, size));
        free(ex);
    }
    rig_done(&r);
    free(enc);
}

static void t_ilp32_guest(void) {   // the 32-bit guest window: the address is below 4 GB
    Rig r;
    rig_init(&r, SYSHOST_GUEST_ILP32);
    uint64_t size, ga = pl(&r, 0, &size);
    CHECK(ga < (1ull << 32) && ga + size <= (1ull << 32));
    CHECK(is_bundled(&r, ga, size));
    rig_done(&r);
}

static const th_case cases[] = {
    TH_CASE(t_standard_font_without_system_fonts, "CONTRACTS 4.1 pl"),
    TH_CASE(t_every_type_answers_without_system_fonts, "CONTRACTS 4.1 pl"),
    TH_CASE(t_bad_arguments, "CONTRACTS 4.1 pl"),
    TH_CASE(t_embedded_font_is_static_truetype, "CONTRACTS 4.1 bundled"),
    TH_CASE(t_env_first, "4.1 order 1"),
    TH_CASE(t_font_list_slots, "4.1 order 1, the font list"),
    TH_CASE(t_env_bad_falls_through, "4.1 order 1"),
    TH_CASE(t_dump_bfttf_decoded, "4.1 order 2"),
    TH_CASE(t_dump_dir_setting, "4.1 order 2"),
    TH_CASE(t_os_candidate_used, "4.1 order 3"),
    TH_CASE(t_cff_and_no_cmap_and_variable_skipped, "4.1 TrueType only"),
    TH_CASE(t_ttc_face_index_cut, "4.1 ttc"),
    TH_CASE(t_ttc_face_by_postscript_name, "4.1 ttc"),
    TH_CASE(t_per_type_os_fonts, "4.1 per type"),
    TH_CASE(t_typed_without_own_font_shares_standard, "4.1 per type"),
    TH_CASE(t_typed_same_bytes_as_standard_share_a_copy, "4.1 per type"),
    TH_CASE(t_typed_env_files, "4.1 per type"),
    TH_CASE(t_ext_font_from_dump, "4.1 per type"),
    TH_CASE(t_source_setting, "4.1 NXGLUE_FONT_SOURCE"),
    TH_CASE(t_broken_install_is_an_error_not_a_crash, "4.1 never fatal"),
    TH_CASE(t_reset_looks_up_again, "4.1 reset"),
    TH_CASE(t_ilp32_guest, "4.1 ILP32"),
    TH_CASE(t_bfttf_bad_magic_logged, "4.1 order 2, log"),
    TH_CASE(t_missing_sources_logged, "4.1 log"),
    TH_CASE(t_latin_only_os_font_rejected_for_standard, "4.1 coverage"),
    TH_CASE(t_cjk_only_os_font_without_latin_rejected, "4.1 coverage"),
    TH_CASE(t_typed_needs_script_coverage, "4.1 coverage"),
    TH_CASE(t_typed_cjk_only_os_font_without_latin_rejected, "4.1 coverage"),
    TH_CASE(t_typed_fonts_from_dump, "4.1 per type"),
    TH_CASE(t_request_log_once_per_type, "4.1 request log"),
    TH_CASE(t_real_console_dump, "4.1 order 2, real dump"),
};
TH_MAIN(cases)
