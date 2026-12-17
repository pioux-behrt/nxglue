// tests/unit/t_font_os.c: the real OS font source (src/back/font*.c) over scratch folders, alone and under syshost_pl_font.
// SPDX-License-Identifier: MIT
//
// The helper's cases about WHERE a font is found (user folders by file name, depth and case, ranks, port fonts folder,
// fontconfig absent or present over a config of our own, system folders) run here; the cases about WHAT is a usable font
// are in t_font.c. The dynamic query (fontconfig) is made absent by naming a library that does not exist.
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"

#define NOLIB "libsyshost-no-such-fontconfig.so.0"
#define MAXC 48

static void path_in(char *out, size_t n, const char *rel) { snprintf(out, n, "%s/%s", th_tmpdir(), rel); }
static void mkdirs(const char *path) {
    char p[512];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}
static void put_file(const char *rel, uint32_t ver, const char *tag, int faces) {
    char p[512], d[512];
    path_in(p, sizeof p, rel);
    snprintf(d, sizeof d, "%s", p);
    *strrchr(d, '/') = 0;
    mkdirs(d);
    const char *tags[] = {"cmap", "glyf", "head", tag, NULL};
    if (ver == 0x4F54544F) tags[1] = "CFF ";
    uint64_t n;
    uint8_t *data = fake_font_sfnt(ver, tags, faces, &n);
    FILE *f = fopen(p, "wb");
    CHECKF(f != NULL, "cannot write %s", p);
    CHECK(fwrite(data, 1, n, f) == n);
    fclose(f);
    free(data);
}
static void put_tt(const char *rel, const char *tag) { put_file(rel, 0x00010000, tag, 1); }
static void put_cff(const char *rel) { put_file(rel, 0x4F54544F, "CFFF", 1); }

static char g_user[512], g_user2[512], g_sys[512], g_fonts[512];
static const char *g_udirs[3], *g_sdirs[2];
static SyshostBackFontOs g_os;
// an OS source over scratch folders: user folders home/a and home/b, system folder sys, the port's fonts/ folder
static void os_make(uint32_t flags, const char *lib) {
    path_in(g_user, sizeof g_user, "home/a");
    path_in(g_user2, sizeof g_user2, "home/b");
    path_in(g_sys, sizeof g_sys, "sys");
    path_in(g_fonts, sizeof g_fonts, "fonts");
    mkdirs(g_user), mkdirs(g_user2), mkdirs(g_sys), mkdirs(g_fonts);
    g_udirs[0] = g_user, g_udirs[1] = g_user2, g_udirs[2] = NULL;
    g_sdirs[0] = g_sys, g_sdirs[1] = NULL;
    SyshostBackFontOsConfig c = {g_udirs, g_sdirs, lib, flags};
    syshost__back_font_os_init(&g_os, &c);
}
static int q(const char *lang, const char *extra, SyshostBackFontCandidate *c) { return g_os.src.query(g_os.src.ctx, lang, extra, c, MAXC); }
static int has(const SyshostBackFontCandidate *c, int n, const char *needle) {
    for (int i = 0; i < n; i++) if (strstr(c[i].path, needle)) return 1;
    return 0;
}

// a front-end instance whose font source is the real one over scratch folders
typedef struct { FakeHost f; SyshostInstance *inst; } Front;
static void front_make(Front *r) {
    unsetenv("NXGLUE_FONT"), unsetenv("NXGLUE_FONT_SOURCE"), unsetenv("NXGLUE_FONT_DIR");
    setenv("NXGLUE_FONT_DIR", g_fonts, 1);
    fake_host_init(&r->f, SYSHOST_GUEST_LP64, 64u << 20);
    r->inst = fake_instance(&r->f, "TPORT");
    SyshostBack b;
    fake_back(&b, NULL, NULL, NULL, NULL);
    b.fonts = &g_os.src;
    syshost__test_set_back(r->inst, &b);
}
static int front_font(Front *r, uint32_t type, uint64_t *size, const uint8_t **p) {
    uint64_t ga = 0;
    int rc = syshost_pl_font(r->inst, type, &ga, size);
    *p = rc == SYSHOST_OK ? (const uint8_t *)r->f.host.g2h(&r->f, ga, *size, 0) : NULL;
    return rc;
}
static int tag_is(const uint8_t *p, const char *tag) { return p && memcmp(p + 12 + 16 * 3, tag, 4) == 0; }
static void front_done(Front *r) { CHECK_EQ(r->f.fatal_calls, 0); syshost_destroy(r->inst); fake_host_free(&r->f); }

static void t_user_dir_by_name_depth_case(void) {   // a sub-folder, and the name matched case-insensitively
    os_make(SYSHOST_BACK_FONT_OS_NO_SYSTEM_QUERY, NOLIB);
    put_tt("home/a/sub/deeper/DEJAVUSANS.TTF", "DEJA");
    SyshostBackFontCandidate c[MAXC];
    int n = q("", NULL, c);
    CHECK_EQ(n, 1);
    CHECK_EQ(c[0].source, SYSHOST_BACK_FONT_SRC_USER);
    CHECK(strstr(c[0].path, "DEJAVUSANS.TTF") != NULL);
    CHECK_EQ(c[0].face_index, 0);
}
static void t_default_user_dirs_from_home(void) {   // no config: ~/.local/share/fonts and ~/.fonts, XDG_DATA_HOME if set
    char home[512], xdg[512];
    path_in(home, sizeof home, "h");
    setenv("HOME", home, 1);
    unsetenv("XDG_DATA_HOME");
    put_tt("h/.local/share/fonts/DejaVuSans.ttf", "HOME");
    put_tt("h/.fonts/Arial.ttf", "DOTF");
    SyshostBackFontOsConfig c = {NULL, NULL, NOLIB, SYSHOST_BACK_FONT_OS_NO_SYSTEM_QUERY};
    syshost__back_font_os_init(&g_os, &c);
    SyshostBackFontCandidate cc[MAXC];
    int n = q("", NULL, cc);
    CHECK_EQ(n, 2);
    CHECK(has(cc, n, "h/.local/share/fonts/DejaVuSans.ttf") && has(cc, n, "h/.fonts/Arial.ttf"));
    path_in(xdg, sizeof xdg, "xdg");
    put_tt("xdg/fonts/Roboto-Regular.ttf", "XDGF");
    setenv("XDG_DATA_HOME", xdg, 1);
    n = q("", NULL, cc);
    CHECK(has(cc, n, "xdg/fonts/Roboto-Regular.ttf") && !has(cc, n, ".local/share"));
    unsetenv("XDG_DATA_HOME");
}
static void t_extra_dir_is_a_user_folder(void) {   // the port's fonts/ folder (a font the player put there under a known name)
    os_make(SYSHOST_BACK_FONT_OS_NO_SYSTEM_QUERY, NOLIB);
    put_tt("fonts/LiberationSans-Regular.ttf", "LIBE");
    SyshostBackFontCandidate c[MAXC];
    CHECK_EQ(q("", NULL, c), 0);
    int n = q("", g_fonts, c);
    CHECK_EQ(n, 1);
    CHECK_EQ(c[0].source, SYSHOST_BACK_FONT_SRC_USER);
}
static void t_rank_decides_not_the_folder(void) {   // the name list orders candidates; user folders come before system ones
    os_make(0, NOLIB);
    put_tt("home/b/LiberationSans-Regular.ttf", "LIBE");   // rank 4, second user folder
    put_tt("home/a/DejaVuSans.ttf", "DEJA");               // rank 3, first user folder
    put_tt("sys/x/Arial.ttf", "ARIA");                     // a system font, even at a better rank than nothing
    SyshostBackFontCandidate c[MAXC];
    int n = q("", NULL, c);
    CHECK_EQ(n, 3);
    CHECK(strstr(c[0].path, "DejaVuSans.ttf") && strstr(c[1].path, "LiberationSans") && strstr(c[2].path, "Arial.ttf"));
    CHECK_EQ(c[0].source, SYSHOST_BACK_FONT_SRC_USER);
    CHECK_EQ(c[2].source, SYSHOST_BACK_FONT_SRC_SYSTEM);
}
static void t_language_lists(void) {   // each language asks for its own files; an unknown tag gets nothing
    os_make(0, NOLIB);
    put_tt("sys/msyh.ttc", "CNNN");
    put_tt("sys/malgun.ttf", "KORE");
    put_tt("sys/DejaVuSans.ttf", "DEJA");
    SyshostBackFontCandidate c[MAXC];
    int n = q("zh-cn", NULL, c);
    CHECK(n == 1 && strstr(c[0].path, "msyh.ttc"));
    n = q("ko", NULL, c);
    CHECK(n == 1 && strstr(c[0].path, "malgun.ttf"));
    CHECK_EQ(q("zh-tw", NULL, c), 0);
    CHECK_EQ(q("xx", NULL, c), 0);
    n = q("", NULL, c);
    CHECK(n == 1 && strstr(c[0].path, "DejaVuSans.ttf"));
}
static void t_no_system_query_flag(void) {
    os_make(SYSHOST_BACK_FONT_OS_NO_SYSTEM_QUERY, NOLIB);
    put_tt("sys/DejaVuSans.ttf", "DEJA");
    SyshostBackFontCandidate c[MAXC];
    CHECK_EQ(q("", NULL, c), 0);
}
static void t_no_fontconfig_is_not_fatal(void) {   // dlopen fails: the folders still answer
    os_make(0, NOLIB);
    put_tt("sys/deep/er/DejaVuSans.ttf", "DEJA");
    SyshostBackFontCandidate c[MAXC];
    int n = q("", NULL, c);
    CHECK_EQ(n, 1);
    CHECK_EQ(c[0].source, SYSHOST_BACK_FONT_SRC_SYSTEM);
}
static void t_read_file(void) {
    os_make(0, NOLIB);
    put_tt("sys/a.ttf", "AAAA");
    char p[512];
    path_in(p, sizeof p, "sys/a.ttf");
    uint8_t *d = NULL;
    uint64_t n = 0;
    CHECK_EQ(g_os.src.read_file(g_os.src.ctx, p, &d, &n), 0);
    CHECK_EQ(n, 12 + 16 * 4 + 12 + FAKE_FONT_CMAP_LEN);
    for (int i = 0; i < 16; i++) CHECK_EQ(d[n + i], 0);      // 16 zero bytes past the end
    free(d);
    CHECK_EQ(g_os.src.read_file(g_os.src.ctx, "/nonexistent/x.ttf", &d, &n), -1);
}

// ---- through syshost_pl_font
static void t_cff_user_then_lower_rank_tt(void) {   // the best-ranked name is CFF: the next TrueType name is used
    os_make(0, NOLIB);
    put_cff("home/b/DejaVuSans.ttf");
    put_tt("home/b/LiberationSans-Regular.ttf", "LIBE");
    Front r;
    front_make(&r);
    uint64_t size;
    const uint8_t *p;
    CHECK_EQ(front_font(&r, 0, &size, &p), SYSHOST_OK);
    CHECK(tag_is(p, "LIBE"));
    CHECK(fake_host_log_has(&r.f, "user fonts"));
    front_done(&r);
}
static void t_cff_only_gives_bundled(void) {
    os_make(0, NOLIB);
    put_cff("home/a/DejaVuSans.ttf");
    put_cff("home/b/NotoSans-Regular.ttf");
    Front r;
    front_make(&r);
    uint64_t size;
    const uint8_t *p;
    CHECK_EQ(front_font(&r, 0, &size, &p), SYSHOST_OK);
    CHECK(fake_host_log_has(&r.f, "bundled"));
    // a TrueType without a cmap is no better
    syshost_reset(r.inst);
    char path[512];
    path_in(path, sizeof path, "home/b/Arial.ttf");
    const char *nocmap[] = {"glyf", "head", NULL};
    uint64_t n;
    uint8_t *d = fake_font_sfnt(0x00010000, nocmap, 1, &n);
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(d, 1, n, f) == n);
    fclose(f);
    free(d);
    CHECK_EQ(front_font(&r, 0, &size, &p), SYSHOST_OK);
    CHECK(fake_host_log_has(&r.f, "bundled"));
    front_done(&r);
}
static void t_user_font_before_system_before_bundled(void) {
    os_make(0, NOLIB);
    put_tt("sys/DejaVuSans.ttf", "SYST");
    Front r;
    front_make(&r);
    uint64_t size;
    const uint8_t *p;
    CHECK_EQ(front_font(&r, 0, &size, &p), SYSHOST_OK);
    CHECK(tag_is(p, "SYST"));
    front_done(&r);
    put_tt("fonts/Roboto-Regular.ttf", "PORT");     // the port's fonts/ folder is a user folder: it wins over the system
    front_make(&r);
    CHECK_EQ(front_font(&r, 0, &size, &p), SYSHOST_OK);
    CHECK(tag_is(p, "PORT"));
    front_done(&r);
}
static void t_chinese_from_folder_korean_missing(void) {
    os_make(0, NOLIB);
    put_tt("sys/msjh.ttc", "TWWW");
    put_tt("sys/DejaVuSans.ttf", "STDF");
    Front r;
    front_make(&r);
    uint64_t s0, s1, s2;
    const uint8_t *p0, *p1, *p2;
    CHECK_EQ(front_font(&r, 3, &s1, &p1), SYSHOST_OK);   // Chinese traditional
    CHECK(tag_is(p1, "TWWW"));
    CHECK_EQ(front_font(&r, 4, &s2, &p2), SYSHOST_OK);   // Korean: no ko font: Standard
    CHECK_EQ(front_font(&r, 0, &s0, &p0), SYSHOST_OK);
    CHECK(tag_is(p2, "STDF") && tag_is(p0, "STDF"));
    front_done(&r);
}

// ---- fontconfig present: the files come from a real system font (a synthetic one does not parse in FreeType)
static const char *find_real(const char *const *cands) {
    for (; *cands; cands++)
        if (access(*cands, R_OK) == 0) return *cands;
    return NULL;
}
static void copy_file(const char *src, const char *dst) {
    FILE *a = fopen(src, "rb"), *b = fopen(dst, "wb");
    CHECK(a && b);
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, a)) > 0) CHECK(fwrite(buf, 1, n, b) == n);
    fclose(a);
    fclose(b);
}
static void fc_config(const char *dir) {   // a fontconfig of our own that sees only `dir`
    char cfg[512], cache[512];
    path_in(cfg, sizeof cfg, "fonts.conf");
    path_in(cache, sizeof cache, "fccache");
    mkdirs(cache);
    FILE *f = fopen(cfg, "w");
    CHECK(f != NULL);
    fprintf(f, "<?xml version=\"1.0\"?><!DOCTYPE fontconfig SYSTEM \"fonts.dtd\"><fontconfig><dir>%s</dir><cachedir>%s</cachedir></fontconfig>\n", dir, cache);
    fclose(f);
    setenv("FONTCONFIG_FILE", cfg, 1);
}
static void t_fontconfig_finds_unlisted_name(void) {   // only fontconfig can find a font under a name nobody lists
    static const char *const real[] = {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                       "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf",
                                       "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
                                       "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", NULL};
    const char *src = find_real(real);
    if (!src) TH_SKIP("ENV: no TrueType system font file to copy");
    void *h = dlopen("libfontconfig.so.1", RTLD_NOW);
    if (!h) TH_SKIP("ENV: libfontconfig.so.1 is not installed");
    dlclose(h);
    char dir[512], dst[600];
    path_in(dir, sizeof dir, "fcfonts");
    mkdirs(dir);
    snprintf(dst, sizeof dst, "%s/Obscure-Face-Name.ttf", dir);
    copy_file(src, dst);
    fc_config(dir);
    os_make(0, NULL);                                // the default library name, our scratch folders for the walk
    SyshostBackFontCandidate c[MAXC];
    int n = q("", NULL, c);
    CHECK(n >= 1);
    CHECK_STR(c[0].path, dst);
    CHECK_EQ(c[0].source, SYSHOST_BACK_FONT_SRC_SYSTEM);
    Front r;
    front_make(&r);
    uint64_t size;
    const uint8_t *p;
    CHECK_EQ(front_font(&r, 0, &size, &p), SYSHOST_OK);
    // the copied system font may be Latin-only (DejaVu): then the coverage rule rejects it with a log line and the
    // embedded font answers; either way the file was found by fontconfig and is named in the log
    CHECK(fake_host_log_has(&r.f, "Obscure-Face-Name.ttf"));
    CHECK(size > 10000);
    front_done(&r);
    // the same config with fontconfig forced absent: the unlisted name is not found by the folder walk
    os_make(0, NOLIB);
    n = q("", NULL, c);
    CHECK_EQ(n, 0);
}
static void t_fontconfig_skips_cff(void) {   // a CFF-only fontconfig set (Noto Sans CJK, Source Han): not a candidate
    static const char *const cff[] = {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
                                      "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc", "/usr/share/fonts/OTF/NotoSansCJK-Regular.ttc", NULL};
    const char *src = find_real(cff);
    if (!src) TH_SKIP("ENV: no CFF system font file to copy");
    void *h = dlopen("libfontconfig.so.1", RTLD_NOW);
    if (!h) TH_SKIP("ENV: libfontconfig.so.1 is not installed");
    dlclose(h);
    char dir[512], dst[600];
    path_in(dir, sizeof dir, "fcfonts");
    mkdirs(dir);
    snprintf(dst, sizeof dst, "%s/Obscure-Cff-Name.ttc", dir);
    copy_file(src, dst);
    fc_config(dir);
    os_make(0, NULL);
    SyshostBackFontCandidate c[MAXC];
    int n = q("", NULL, c);
    CHECK(!has(c, n, "Obscure-Cff-Name.ttc"));
}

static const th_case cases[] = {
    TH_CASE(t_user_dir_by_name_depth_case, "back font user"),
    TH_CASE(t_default_user_dirs_from_home, "back font user"),
    TH_CASE(t_extra_dir_is_a_user_folder, "back font user"),
    TH_CASE(t_rank_decides_not_the_folder, "back font rank"),
    TH_CASE(t_language_lists, "back font lang"),
    TH_CASE(t_no_system_query_flag, "back font system"),
    TH_CASE(t_no_fontconfig_is_not_fatal, "back font system"),
    TH_CASE(t_read_file, "back font read"),
    TH_CASE(t_cff_user_then_lower_rank_tt, "4.1 TrueType only"),
    TH_CASE(t_cff_only_gives_bundled, "4.1 TrueType only"),
    TH_CASE(t_user_font_before_system_before_bundled, "4.1 order 3"),
    TH_CASE(t_chinese_from_folder_korean_missing, "4.1 per type"),
    TH_CASE(t_fontconfig_finds_unlisted_name, "back font fontconfig"),
    TH_CASE(t_fontconfig_skips_cff, "back font fontconfig"),
};
TH_MAIN(cases)
