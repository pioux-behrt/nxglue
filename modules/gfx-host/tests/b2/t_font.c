// B2: the system font lookup (gfxhost_font_find / _read, include/gfxhost_util.h, util/font.c). Port-side helper:
// no instance, no GPU. Fake folders under th_tmpdir(); fontconfig is made absent by naming a library that does not
// exist (GfxhostFontQuery.fontconfig_lib) and made present, over a config of our own, for the fontconfig case.
// Covers the lookup order (env, dump, user folders, system, bundled), the TrueType-only rule (a CFF font is skipped
// in steps 3 and 4 and refused as the bundled one), .bfttf decoding, a .ttc cut to one face, and "never a fatal".
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "gfxhost_font.h"

#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

#define NOLIB "libgfxhost-no-such-fontconfig.so.0"

// ---- synthetic sfnt files: a table directory with the named tables, each holding 4 bytes
static size_t make_sfnt(uint8_t *out, uint32_t version, const char *const *tags, unsigned n) {
    memset(out, 0, 12 + 16 * n + 4 * n);
    out[0] = version >> 24; out[1] = version >> 16; out[2] = version >> 8; out[3] = version;
    out[4] = (uint8_t)(n >> 8); out[5] = (uint8_t)n;
    for (unsigned i = 0; i < n; i++) {
        uint8_t *e = out + 12 + 16 * i;
        memcpy(e, tags[i], 4);
        uint32_t off = 12 + 16 * n + 4 * i;
        e[8] = off >> 24; e[9] = off >> 16; e[10] = off >> 8; e[11] = off;
        e[15] = 4;
        memset(out + off, (int)(0x41 + i), 4);
    }
    return 12 + 16 * n + 4 * n;
}
static size_t make_tt(uint8_t *out) {
    static const char *const t[] = {"cmap", "glyf", "head"};
    return make_sfnt(out, 0x00010000u, t, 3);
}
static size_t make_cff(uint8_t *out) {
    static const char *const t[] = {"CFF ", "cmap", "head"};
    return make_sfnt(out, 0x4F54544Fu, t, 3);
}
static size_t make_tt_nocmap(uint8_t *out) {
    static const char *const t[] = {"glyf", "head"};
    return make_sfnt(out, 0x00010000u, t, 2);
}
static void put(const char *path, const uint8_t *d, size_t n) {
    FILE *f = fopen(path, "wb");
    CHECKF(f != NULL, "cannot write %s", path);
    CHECK(fwrite(d, 1, n, f) == n);
    fclose(f);
}
static void mkdirs(const char *path) {
    char p[512];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}
static void path_in(char *out, size_t n, const char *rel) { snprintf(out, n, "%s/%s", th_tmpdir(), rel); }
static void put_tt_at(const char *rel) {
    uint8_t b[256];
    char p[512], d[512];
    path_in(p, sizeof p, rel);
    snprintf(d, sizeof d, "%s", p);
    char *sl = strrchr(d, '/');
    *sl = 0;
    mkdirs(d);
    put(p, b, make_tt(b));
}
static void put_cff_at(const char *rel) {
    uint8_t b[256];
    char p[512], d[512];
    path_in(p, sizeof p, rel);
    snprintf(d, sizeof d, "%s", p);
    char *sl = strrchr(d, '/');
    *sl = 0;
    mkdirs(d);
    put(p, b, make_cff(b));
}

// a clean environment for one case: HOME and the data folder inside the scratch folder, no variables of ours
static char g_home[512], g_fonts[512], g_bundled[512];
static void env_clean(void) {
    path_in(g_home, sizeof g_home, "home");
    path_in(g_fonts, sizeof g_fonts, "fonts");
    path_in(g_bundled, sizeof g_bundled, "bundled/Bundled.ttf");
    mkdirs(g_home);
    mkdirs(g_fonts);
    setenv("HOME", g_home, 1);
    unsetenv("XDG_DATA_HOME");
    unsetenv("TESTFONT_ENV");
}
static void put_bundled(void) { put_tt_at("bundled/Bundled.ttf"); }

static const char *const k_dump[] = {"nintendo_udsg-r_std_003.bfttf", "nintendo_udsg-r_std_003.ttf", NULL};
static GfxhostFontQuery query(uint32_t flags) {
    GfxhostFontQuery q;
    memset(&q, 0, sizeof q);
    q.size = sizeof q;
    q.flags = flags | GFXHOST_FONT_NO_COVERAGE;   // the synthetic fonts have no kana; the coverage cases clear it
    q.env_name = "TESTFONT_ENV";
    q.fonts_dir = g_fonts;
    q.dump_names = k_dump;
    q.bundled_path = g_bundled;
    q.fontconfig_lib = NOLIB;
    return q;
}
static GfxhostFont newfont(void) {
    GfxhostFont f;
    memset(&f, 0, sizeof f);
    f.size = sizeof f;
    return f;
}

static void t_font_env_first(void) {   // 1 wins over every other source; a CFF env font is taken (the player asked)
    env_clean();
    put_bundled();
    char p[512];
    path_in(p, sizeof p, "mine.otf");
    uint8_t b[256];
    put(p, b, make_cff(b));
    setenv("TESTFONT_ENV", p, 1);
    put_tt_at("fonts/nintendo_udsg-r_std_003.ttf");
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_ENV);
    CHECK_EQ(f.outlines, GFXHOST_FONT_OUTLINES_CFF);
    CHECK_STR(f.path, p);
    gfxhost_font_free(&f);
    CHECK(f.data == NULL && f.size == sizeof f);
}

static void t_font_env_bad_falls_through(void) {   // an env file that is missing or not a font is skipped, no error
    env_clean();
    put_bundled();
    setenv("TESTFONT_ENV", "/nonexistent/font.ttf", 1);
    put_tt_at("fonts/nintendo_udsg-r_std_003.ttf");
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_DUMP);
    gfxhost_font_free(&f);
    char junk[512];
    path_in(junk, sizeof junk, "junk.ttf");
    put(junk, (const uint8_t *)"not a font at all", 17);
    setenv("TESTFONT_ENV", junk, 1);
    f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_DUMP);
    gfxhost_font_free(&f);
}

// the console's obfuscated .bfttf, REAL layout (checked against a console dump): bytes 0-3 magic 7F 9A 02 18, bytes 4-7 the
// size big-endian (= file length - 8), both XORed byte-wise with the key 49 62 18 06; then the sfnt XORed with the same key
static size_t bfttf_of(const uint8_t *ttf, size_t n, uint8_t *enc) {
    static const uint8_t key[4] = {0x49, 0x62, 0x18, 0x06};
    const uint8_t hdr[8] = {0x7F, 0x9A, 0x02, 0x18, (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
    for (int i = 0; i < 8; i++) enc[i] = hdr[i] ^ key[i & 3];
    for (size_t i = 0; i < n; i++) enc[8 + i] = ttf[i] ^ key[i & 3];
    return 8 + n;
}

static void t_font_dump_bfttf_decoded(void) {   // 2: the console's obfuscated .bfttf is decoded to the sfnt
    env_clean();
    uint8_t ttf[256], enc[512];
    size_t n = make_tt(ttf);
    while (n % 4) ttf[n++] = 0;
    bfttf_of(ttf, n, enc);
    char p[512];
    path_in(p, sizeof p, "fonts/nintendo_udsg-r_std_003.bfttf");
    put(p, enc, 8 + n);
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_DUMP);
    CHECK_EQ(f.outlines, GFXHOST_FONT_OUTLINES_TRUETYPE);
    CHECK_EQ(f.len, n);
    CHECK(!memcmp(f.data, ttf, n));
    gfxhost_font_free(&f);
    // a damaged .bfttf is not a font: the next source (bundled here) answers
    enc[9] ^= 0x55;   // (data byte: the magic and size still pass, the sfnt check rejects it)
    put(p, enc, 8 + n);
    put_bundled();
    f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_BUNDLED);
    gfxhost_font_free(&f);
}

static void t_font_user_dir_before_bundled(void) {   // 3: ~/.local/share/fonts (a sub-folder too), by file name
    env_clean();
    put_bundled();
    put_tt_at("home/.local/share/fonts/sub/deeper/DEJAVUSANS.TTF");   // case-insensitive name
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_USER);
    CHECK(strstr(f.path, "DEJAVUSANS.TTF") != NULL);
    gfxhost_font_free(&f);
}

static void t_font_user_dir_in_port_fonts(void) {   // 3: a font the player put in the port's fonts/ under a known name
    env_clean();
    put_bundled();
    put_tt_at("fonts/LiberationSans-Regular.ttf");
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_USER);
    gfxhost_font_free(&f);
}

static void t_font_user_dir_prefer_rank(void) {   // q->prefer names rank before the built-in list; the rank, not the folder, decides
    env_clean();
    put_tt_at("home/.local/share/fonts/DejaVuSans.ttf");
    put_tt_at("home/.fonts/MyPreferred.ttf");
    static const char *const prefer[] = {"MyPreferred.ttf", NULL};
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    q.prefer = prefer;
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK(strstr(f.path, "MyPreferred.ttf") != NULL);
    gfxhost_font_free(&f);
}

static void t_font_cff_only_system(void) {   // a CFF-only font set: skipped in 3, bundled TrueType answers
    env_clean();
    put_bundled();
    put_cff_at("home/.local/share/fonts/DejaVuSans.ttf");   // CFF under a wanted name
    put_cff_at("home/.fonts/NotoSans-Regular.ttf");
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_BUNDLED);
    CHECK_EQ(f.outlines, GFXHOST_FONT_OUTLINES_TRUETYPE);
    gfxhost_font_free(&f);
    // a TrueType without a cmap is no better
    uint8_t b[256];
    char p[512];
    path_in(p, sizeof p, "home/.fonts/Arial.ttf");
    put(p, b, make_tt_nocmap(b));
    f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_BUNDLED);
    gfxhost_font_free(&f);
}

static void t_font_cff_user_then_lower_rank_tt(void) {   // the best-ranked name is CFF: the next TrueType name is used
    env_clean();
    put_cff_at("home/.fonts/DejaVuSans.ttf");
    put_tt_at("home/.fonts/LiberationSans-Regular.ttf");
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_USER);
    CHECK(strstr(f.path, "LiberationSans-Regular.ttf") != NULL);
    gfxhost_font_free(&f);
}

static void t_font_no_fontconfig_is_not_fatal(void) {   // fontconfig missing (dlopen fails): 4 goes on to the folders, then bundled
    env_clean();
    put_bundled();
    GfxhostFontQuery q = query(0);   // system query ON, fontconfig library absent
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK(f.source == GFXHOST_FONT_SRC_SYSTEM || f.source == GFXHOST_FONT_SRC_BUNDLED);
    CHECK_EQ(f.outlines, GFXHOST_FONT_OUTLINES_TRUETYPE);
    CHECK(f.len > 12 && f.data != NULL);
    gfxhost_font_free(&f);
}

static void t_font_nothing_is_an_error_not_a_crash(void) {   // no source at all: NOT_FOUND with a reason, out stays empty
    env_clean();
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_E_NOT_FOUND);
    CHECK(f.data == NULL && f.len == 0 && f.size == sizeof f);
    CHECK(strstr(gfxhost_font_last_error(), "bundled font") != NULL);
    // a CFF bundled font is refused too
    put_cff_at("bundled/Bundled.ttf");
    f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_E_NOT_FOUND);
}

static void t_font_invalid_args(void) {
    GfxhostFontQuery q = query(0);
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(NULL, &f), GFXHOST_FONT_E_INVALID);
    CHECK_EQ(gfxhost_font_find(&q, NULL), GFXHOST_FONT_E_INVALID);
    q.size = 8;
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_E_INVALID);
    q = query(0);
    f.size = 4;
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_E_INVALID);
    f = newfont();
    CHECK_EQ(gfxhost_font_read(NULL, 0, &f), GFXHOST_FONT_E_INVALID);
    CHECK_EQ(gfxhost_font_read("/nonexistent/x.ttf", 0, &f), GFXHOST_FONT_E_NOT_FOUND);
    gfxhost_font_free(NULL);
}

static void t_font_read_ttc_face_cut(void) {   // font_read: a .ttc comes out as a standalone sfnt of face 0
    env_clean();
    uint8_t face[256], ttc[1024];
    size_t fn = make_tt(face);   // table offsets in `face` are relative to the file start (0): shift them for the ttc
    size_t hdr = 16;             // 'ttcf', version, numFonts=1, offset[0]
    memset(ttc, 0, sizeof ttc);
    memcpy(ttc, "ttcf", 4);
    ttc[5] = 1; ttc[7] = 0;      // version 1.0 (0x00010000)
    ttc[11] = 1;
    ttc[15] = (uint8_t)hdr;
    memcpy(ttc + hdr, face, fn);
    for (int i = 0; i < 3; i++) {
        uint8_t *e = ttc + hdr + 12 + 16 * i;
        uint32_t off = (uint32_t)(e[8] << 24 | e[9] << 16 | e[10] << 8 | e[11]) + (uint32_t)hdr;
        e[8] = off >> 24; e[9] = off >> 16; e[10] = off >> 8; e[11] = off;
    }
    char p[512];
    path_in(p, sizeof p, "face.ttc");
    put(p, ttc, hdr + fn);
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_read(p, 1, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.outlines, GFXHOST_FONT_OUTLINES_TRUETYPE);
    CHECK(f.len == fn && !memcmp(f.data, "\0\1\0\0", 4));
    gfxhost_font_free(&f);
    // require_truetype refuses CFF; 0 accepts it
    uint8_t b[256];
    path_in(p, sizeof p, "c.otf");
    put(p, b, make_cff(b));
    f = newfont();
    CHECK_EQ(gfxhost_font_read(p, 1, &f), GFXHOST_FONT_E_BAD_FONT);
    CHECK_EQ(gfxhost_font_read(p, 0, &f), GFXHOST_FONT_OK);
    gfxhost_font_free(&f);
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

static void t_font_fontconfig_finds_unlisted_name(void) {   // only fontconfig can find a font under a name nobody lists
    static const char *const real[] = {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                       "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf",
                                       "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
                                       "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", NULL};
    const char *src = find_real(real);
    if (!src) TH_SKIP("ENV: no TrueType system font file to copy");
    void *h = dlopen("libfontconfig.so.1", RTLD_NOW);
    if (!h) TH_SKIP("ENV: libfontconfig.so.1 is not installed");
    dlclose(h);
    env_clean();
    char dir[512], dst[600];
    path_in(dir, sizeof dir, "fcfonts");
    mkdirs(dir);
    snprintf(dst, sizeof dst, "%s/Obscure-Face-Name.ttf", dir);
    copy_file(src, dst);
    fc_config(dir);
    GfxhostFontQuery q = query(0);
    q.fontconfig_lib = NULL;   // the default library name
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_SYSTEM);
    CHECK_STR(f.path, dst);
    CHECK_EQ(f.outlines, GFXHOST_FONT_OUTLINES_TRUETYPE);
    gfxhost_font_free(&f);
    // the same config with fontconfig forced absent: the unlisted name is not found by the folder walk of the
    // scratch config (it is not under /usr/share/fonts), so the answer is a system folder font or the bundled one
    q.fontconfig_lib = NOLIB;
    put_bundled();
    f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK(strcmp(f.path, dst) != 0);
    gfxhost_font_free(&f);
}

static void t_font_fontconfig_skips_cff(void) {   // a CFF-only fontconfig set (Noto Sans CJK, Source Han): not taken
    static const char *const cff[] = {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
                                      "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc", "/usr/share/fonts/OTF/NotoSansCJK-Regular.ttc", NULL};
    const char *src = find_real(cff);
    if (!src) TH_SKIP("ENV: no CFF system font file to copy");
    void *h = dlopen("libfontconfig.so.1", RTLD_NOW);
    if (!h) TH_SKIP("ENV: libfontconfig.so.1 is not installed");
    dlclose(h);
    env_clean();
    char dir[512], dst[600];
    path_in(dir, sizeof dir, "fcfonts");
    mkdirs(dir);
    snprintf(dst, sizeof dst, "%s/Obscure-Cff-Name.ttc", dir);
    copy_file(src, dst);
    fc_config(dir);
    put_bundled();
    GfxhostFontQuery q = query(0);
    q.fontconfig_lib = NULL;
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK(strcmp(f.path, dst) != 0);
    CHECK_EQ(f.outlines, GFXHOST_FONT_OUTLINES_TRUETYPE);
    gfxhost_font_free(&f);
}

// ---- 11-13 fixes: rejection log lines, bfttf magic, script coverage, the real console dump
// stderr is captured into a file for the "[font] skip" lines
static int g_save_fd = -1;
static char g_cap[512];
static void cap_begin(void) {
    path_in(g_cap, sizeof g_cap, "stderr.txt");
    fflush(stderr);
    g_save_fd = dup(2);
    FILE *f = freopen(g_cap, "w", stderr);
    CHECK(f != NULL);
}
static int cap_has(const char *needle) {   // ends the capture and reports whether the text was there
    fflush(stderr);
    dup2(g_save_fd, 2);
    close(g_save_fd);
    clearerr(stderr);
    FILE *f = fopen(g_cap, "rb");
    char buf[4096] = {0};
    if (f) { size_t n = fread(buf, 1, sizeof buf - 1, f); buf[n] = 0; fclose(f); }
    return strstr(buf, needle) != NULL;
}
// a TrueType with a real format-12 cmap: ASCII always, kana + kanji + Hangul when cjk
static size_t make_tt_cmap(uint8_t *out, int cjk) {
    static const char *const t[] = {"cmap", "glyf", "head"};
    unsigned n = 3, cm = 88, off = 12 + 16 * n;
    size_t total = off + cm + 8;
    memset(out, 0, total);
    out[1] = 1;
    out[5] = (uint8_t)n;
    uint32_t offs[3] = {off, off + cm, off + cm + 4}, lens[3] = {cm, 4, 4};
    for (unsigned i = 0; i < n; i++) {
        uint8_t *e = out + 12 + 16 * i;
        memcpy(e, t[i], 4);
        for (int k = 0; k < 4; k++) { e[8 + k] = (uint8_t)(offs[i] >> (24 - 8 * k)); e[12 + k] = (uint8_t)(lens[i] >> (24 - 8 * k)); }
    }
    uint8_t *c = out + off;
    c[3] = 1, c[5] = 3, c[7] = 10, c[11] = 12;      // one record: platform 3, encoding 10, subtable at 12
    uint8_t *g = c + 12;
    g[1] = 12, g[7] = 76, g[15] = 5;                // format 12, length, 5 groups
    static const uint32_t r[5][2] = {{0x20, 0x7E}, {0x3041, 0x30FF}, {0x4E00, 0x9FFF}, {0xAC00, 0xD7A3}, {0xFF00, 0xFFEF}};
    for (int i = 0; i < 5; i++) {
        uint32_t a = r[i][0], b = r[i][1], gl = 1 + (uint32_t)i * 0x10000;
        if (i >= 1 && i <= 3 && !cjk) a = 1, b = 0;   // empty group
        if (i == 0 && cjk == 2) a = 1, b = 0;           // cjk == 2: kana and kanji but no ASCII (DroidSansFallback)
        for (int k = 0; k < 4; k++) {
            g[16 + 12 * i + k] = (uint8_t)(a >> (24 - 8 * k));
            g[20 + 12 * i + k] = (uint8_t)(b >> (24 - 8 * k));
            g[24 + 12 * i + k] = (uint8_t)(gl >> (24 - 8 * k));
        }
    }
    return total;
}
static void put_cmap_tt_at(const char *rel, int cjk) {
    uint8_t b[256];
    char p[512], d[512];
    path_in(p, sizeof p, rel);
    snprintf(d, sizeof d, "%s", p);
    *strrchr(d, '/') = 0;
    mkdirs(d);
    put(p, b, make_tt_cmap(b, cjk));
}

static void t_font_bfttf_bad_magic_logged(void) {   // a .bfttf with a wrong magic is skipped with a reason, bundled answers
    env_clean();
    put_bundled();
    uint8_t ttf[256], enc[512];
    size_t n = make_tt(ttf);
    bfttf_of(ttf, n, enc);
    enc[0] ^= 1;
    char p[512];
    path_in(p, sizeof p, "fonts/nintendo_udsg-r_std_003.bfttf");
    put(p, enc, 8 + n);
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    GfxhostFont f = newfont();
    cap_begin();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK(cap_has("[font] skip "));
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_BUNDLED);
    gfxhost_font_free(&f);
    // bad magic is the reason named
    cap_begin();
    f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK(cap_has("bad magic"));
    gfxhost_font_free(&f);
}

static void t_font_missing_env_and_dump_logged(void) {   // an env file that is missing, and no dump at all: one line each
    env_clean();
    put_bundled();
    setenv("TESTFONT_ENV", "/nonexistent/f.ttf", 1);
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    GfxhostFont f = newfont();
    cap_begin();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK(cap_has("[font] skip /nonexistent/f.ttf: missing file"));
    gfxhost_font_free(&f);
    cap_begin();
    f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK(cap_has("no console dump file"));
    gfxhost_font_free(&f);
}

static void t_font_latin_only_os_font_rejected(void) {   // coverage rule: DejaVu-like (no kana/kanji) is skipped; a covering one wins
    env_clean();
    put_bundled();
    put_cmap_tt_at("home/.local/share/fonts/DejaVuSans.ttf", 0);
    GfxhostFontQuery q = query(GFXHOST_FONT_NO_SYSTEM_QUERY);
    q.flags &= ~GFXHOST_FONT_NO_COVERAGE;
    GfxhostFont f = newfont();
    cap_begin();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_BUNDLED);
    CHECK(cap_has("DejaVuSans.ttf: no coverage"));
    gfxhost_font_free(&f);
    // a covering font under a lower-ranked name is found after the Latin one is skipped
    put_cmap_tt_at("home/.local/share/fonts/NotoSans-Regular.ttf", 1);
    f = newfont();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_USER);
    CHECK(strstr(f.path, "NotoSans-Regular.ttf") != NULL);
    gfxhost_font_free(&f);
    // kana + kanji but no Latin letters (DroidSansFallback crashed the game): skipped too
    put_cmap_tt_at("home/.local/share/fonts/NotoSans-Regular.ttf", 2);
    f = newfont();
    cap_begin();
    CHECK_EQ(gfxhost_font_find(&q, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.source, GFXHOST_FONT_SRC_BUNDLED);
    CHECK(cap_has("NotoSans-Regular.ttf: no coverage"));
    gfxhost_font_free(&f);
}

// the real console dump, from a local path only: GFXHOST_TEST_BFTTF=<.bfttf> (optional GFXHOST_TEST_BFTTF_EXPECT=<decoded .ttf>).
// Never copied into the repo, never committed.
static void t_font_real_console_dump(void) {
    const char *path = getenv("GFXHOST_TEST_BFTTF"), *expect = getenv("GFXHOST_TEST_BFTTF_EXPECT");
    if (!path || !*path) TH_SKIP("ENV: GFXHOST_TEST_BFTTF not set (a real console .bfttf, local only)");
    GfxhostFont f = newfont();
    CHECK_EQ(gfxhost_font_read(path, 1, &f), GFXHOST_FONT_OK);
    CHECK_EQ(f.outlines, GFXHOST_FONT_OUTLINES_TRUETYPE);
    CHECK(f.data && !memcmp(f.data, "\0\1\0\0", 4));
    if (expect && *expect) {
        FILE *e = fopen(expect, "rb");
        CHECK(e != NULL);
        uint8_t *ex = malloc(f.len + 1);
        CHECK_EQ(fread(ex, 1, f.len + 1, e), (size_t)f.len);   // same length: no extra byte
        fclose(e);
        CHECK(!memcmp(f.data, ex, f.len));
        free(ex);
    }
    gfxhost_font_free(&f);
}

static const th_case cases[] = {
    TH_CASE(t_font_env_first, "util font 1"),
    TH_CASE(t_font_env_bad_falls_through, "util font 1"),
    TH_CASE(t_font_dump_bfttf_decoded, "util font 2"),
    TH_CASE(t_font_user_dir_before_bundled, "util font 3"),
    TH_CASE(t_font_user_dir_in_port_fonts, "util font 3"),
    TH_CASE(t_font_user_dir_prefer_rank, "util font 3"),
    TH_CASE(t_font_cff_only_system, "util font TrueType only"),
    TH_CASE(t_font_cff_user_then_lower_rank_tt, "util font TrueType only"),
    TH_CASE(t_font_no_fontconfig_is_not_fatal, "util font 4"),
    TH_CASE(t_font_nothing_is_an_error_not_a_crash, "util font 5"),
    TH_CASE(t_font_invalid_args, "util font C1"),
    TH_CASE(t_font_read_ttc_face_cut, "util font read"),
    TH_CASE(t_font_fontconfig_finds_unlisted_name, "util font 4 fontconfig"),
    TH_CASE(t_font_fontconfig_skips_cff, "util font 4 fontconfig"),
    TH_CASE(t_font_bfttf_bad_magic_logged, "util font 2 log"),
    TH_CASE(t_font_missing_env_and_dump_logged, "util font log"),
    TH_CASE(t_font_latin_only_os_font_rejected, "util font coverage"),
    TH_CASE(t_font_real_console_dump, "util font 2 real dump"),
};
TH_MAIN(cases)
