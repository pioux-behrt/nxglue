// tests/unit/t_identity.c: the game identity (CONTRACTS 6.3): title, publisher, version and icon from a synthetic
// control folder made here (a control.nacp of our own bytes and a JPEG we draw), never from game files.
// SPDX-License-Identifier: MIT
#include <stdlib.h>
#include <sys/stat.h>
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

// entry order of the control data: 0 AmericanEnglish 1 BritishEnglish 2 Japanese 3 French ... 14 SimplifiedChinese
static unsigned char g_nacp[0x4000];
static void nacp_entry(int i, const char *name, const char *pub) {
    memset(g_nacp + i * 0x300, 0, 0x300);
    if (name) memcpy(g_nacp + i * 0x300, name, strlen(name));
    if (pub) memcpy(g_nacp + i * 0x300 + 0x200, pub, strlen(pub));
    uint32_t flag = (uint32_t)g_nacp[0x302C] | (uint32_t)g_nacp[0x302D] << 8;
    if (name) flag |= 1u << i;
    else flag &= ~(1u << i);
    g_nacp[0x302C] = (unsigned char)flag, g_nacp[0x302D] = (unsigned char)(flag >> 8);
}
static void nacp_default(void) {
    memset(g_nacp, 0, sizeof g_nacp);
    nacp_entry(0, "Test Game", "Test Publisher");
    nacp_entry(1, "Test Game UK", "Test Publisher EU");
    nacp_entry(2, "\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88", "Test JP");   // UTF-8 katakana
    nacp_entry(3, "Jeu Test", "Editeur Test");
    memcpy(g_nacp + 0x3060, "1.2.3", 5);
}
static void put(const char *dir, const char *name, const void *p, size_t n) {
    char path[600];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(p, 1, n, f) == n);
    fclose(f);
}
static const char *control_dir(void) {
    static char d[400];
    snprintf(d, sizeof d, "%s/control", th_tmpdir());
    mkdir(d, 0755);
    return d;
}
static int exists(const char *dir, const char *name) {
    char path[600];
    struct stat st;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return stat(path, &st) == 0;
}

// a 256 x 256 JPEG we draw: a red-green gradient, blue 0x40
static unsigned char g_px[256 * 256 * 3];
typedef struct { unsigned char *b; size_t n, cap; } Buf;
static void buf_put(void *ctx, void *data, int size) {
    Buf *o = ctx;
    if (o->n + (size_t)size > o->cap) {
        o->cap = (o->n + (size_t)size) * 2;
        o->b = realloc(o->b, o->cap);
    }
    memcpy(o->b + o->n, data, (size_t)size);
    o->n += (size_t)size;
}
static void put_icon(const char *dir, const char *name) {
    for (int y = 0; y < 256; y++)
        for (int x = 0; x < 256; x++) {
            unsigned char *p = g_px + (y * 256 + x) * 3;
            p[0] = (unsigned char)x, p[1] = (unsigned char)y, p[2] = 0x40;
        }
    Buf o = {0};
    CHECK(stbi_write_jpg_to_func(buf_put, &o, 256, 256, 3, g_px, 95));
    put(dir, name, o.b, o.n);
    free(o.b);
}

static void t_pick_language(void) {
    nacp_default();
    const char *d = control_dir();
    put(d, "control.nacp", g_nacp, sizeof g_nacp);
    SyshostGameIdentity id = {.size = sizeof id};
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 0, &id), SYSHOST_OK);   // no instance: American English first
    CHECK_STR(id.title, "Test Game");
    CHECK_STR(id.publisher, "Test Publisher");
    CHECK_STR(id.display_version, "1.2.3");
    CHECK_EQ(id.language, 2);
    CHECK_STR(id.icon_path, "");
    CHECK_STR(id.source, "control data");
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 1, &id), SYSHOST_OK);   // ja
    CHECK_STR(id.title, "\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88");
    CHECK_EQ(id.language, 1);
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 4, &id), SYSHOST_OK);   // fr: CanadianFrench empty -> French
    CHECK_STR(id.title, "Jeu Test");
    CHECK_EQ(id.language, 4);
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 8, &id), SYSHOST_OK);   // ru: absent -> American English
    CHECK_STR(id.title, "Test Game");
    nacp_entry(0, NULL, NULL);                                            // no American English: the first entry with a title
    nacp_entry(5, "Juego", NULL);
    put(d, "control.nacp", g_nacp, sizeof g_nacp);
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 0, &id), SYSHOST_OK);   // en-US: British English is the second choice
    CHECK_STR(id.title, "Test Game UK");
    nacp_entry(1, NULL, NULL);
    put(d, "control.nacp", g_nacp, sizeof g_nacp);
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 9, &id), SYSHOST_OK);   // ko absent, no English: first present = Japanese
    CHECK_EQ(id.language, 1);
    nacp_entry(2, "A\nB\tC", NULL);                                       // control characters become spaces
    put(d, "control.nacp", g_nacp, sizeof g_nacp);
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 1, &id), SYSHOST_OK);
    CHECK_STR(id.title, "A B C");
}

static void t_instance_language(void) {
    nacp_default();
    const char *d = control_dir();
    put(d, "control.nacp", g_nacp, sizeof g_nacp);
    unsetenv("NXGLUE_GAME_LANGUAGE"), unsetenv("NXGLUE_REGION");
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    SyshostInstance *h = fake_instance(&f, NULL);
    SyshostGameIdentity id = {.size = sizeof id};
    CHECK_EQ(syshost_menu_set(h, "game_language", "ja", SYSHOST_ORIGIN_INI), SYSHOST_OK);
    CHECK_EQ(syshost_game_identity_dir(h, d, 0, &id), SYSHOST_OK);
    CHECK_EQ(id.language, 1);
    CHECK_STR(id.publisher, "Test JP");
    CHECK(h->menu.has_game);   // the same read gave the instance the game's locales
    CHECK_EQ(syshost_menu_set(h, "game_language", "en-US", SYSHOST_ORIGIN_INI), SYSHOST_OK);
    CHECK_EQ(syshost_menu_set(h, "region", "eur", SYSHOST_ORIGIN_INI), SYSHOST_OK);
    CHECK_EQ(syshost_game_identity_dir(h, d, 0, &id), SYSHOST_OK);   // English in Europe: the British entry
    CHECK_STR(id.title, "Test Game UK");
    CHECK_EQ(syshost_menu_set(h, "region", "usa", SYSHOST_ORIGIN_INI), SYSHOST_OK);
    CHECK_EQ(syshost_game_identity_dir(h, d, 0, &id), SYSHOST_OK);
    CHECK_STR(id.title, "Test Game");
    CHECK_EQ(syshost_game_identity_dir(h, d, 4, &id), SYSHOST_OK);   // an explicit choice wins over the instance
    CHECK_STR(id.title, "Jeu Test");
    syshost_destroy(h);
    fake_host_free(&f);
}

static void t_icon_export(void) {
    nacp_default();
    const char *d = control_dir();
    put(d, "control.nacp", g_nacp, sizeof g_nacp);
    put_icon(d, "icon_AmericanEnglish.dat");
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    SyshostInstance *h = fake_instance(&f, NULL);
    SyshostGameIdentity id = {.size = sizeof id};
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 2, &id), SYSHOST_OK);
    CHECK(strstr(id.icon_path, "/icon_AmericanEnglish.dat") != NULL);
    CHECK_EQ(syshost_game_identity_export(h, th_tmpdir(), "test-port"), SYSHOST_E_NOT_FOUND);   // nothing given yet
    CHECK_EQ(syshost_system_game_identity(h, &id), SYSHOST_OK);
    CHECK(fake_host_log_has(&f, "game identity: language 2, icon 256x256"));
    CHECK(!fake_host_log_has(&f, "Test Game"));   // the log never carries the title
    char out[400];
    snprintf(out, sizeof out, "%s/menu", th_tmpdir());
    mkdir(out, 0755);
    CHECK_EQ(syshost_game_identity_export(h, out, "test-port"), SYSHOST_OK);
    CHECK(exists(out, "test-port.png") && exists(out, "test-port.title"));
    CHECK(!exists(out, ".test-port.png.part") && !exists(out, ".test-port.title.part"));
    char path[600], line[600] = {0};
    snprintf(path, sizeof path, "%s/test-port.title", out);
    FILE *t = fopen(path, "rb");
    CHECK(t && fread(line, 1, sizeof line - 1, t) > 0);
    fclose(t);
    CHECK_STR(line, "Test Game\n");
    snprintf(path, sizeof path, "%s/test-port.png", out);
    FILE *p = fopen(path, "rb");
    CHECK(p);
    int w = 0, hh = 0, comp = 0;
    unsigned char *px = stbi_load_from_file(p, &w, &hh, &comp, 3);
    fclose(p);
    CHECK(px && w == 256 && hh == 256);
    int worst = 0;   // the JPEG round trip stays close to what we drew
    for (int i = 0; i < 256 * 256 * 3; i += 97) {
        int dlt = abs((int)px[i] - (int)g_px[i]);
        if (dlt > worst) worst = dlt;
    }
    CHECKF(worst <= 24, "icon differs by %d", worst);
    stbi_image_free(px);
    CHECK_EQ(syshost_system_game_identity(h, NULL), SYSHOST_OK);   // forgotten
    CHECK_EQ(syshost_game_identity_export(h, out, "test-port"), SYSHOST_E_NOT_FOUND);
    syshost_destroy(h);
    fake_host_free(&f);
}

static void t_icon_fallback_and_bad_icon(void) {
    nacp_default();
    const char *d = control_dir();
    put(d, "control.nacp", g_nacp, sizeof g_nacp);
    put_icon(d, "icon_Japanese.dat");   // only the Japanese icon: any entry's title gets it
    SyshostGameIdentity id = {.size = sizeof id};
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 4, &id), SYSHOST_OK);
    CHECK(strstr(id.icon_path, "/icon_Japanese.dat") != NULL);
    static const unsigned char not_jpeg[] = {0x89, 'P', 'N', 'G', 0, 0, 0, 0};
    put(d, "icon_French.dat", not_jpeg, sizeof not_jpeg);   // the French icon wins for French, and does not decode
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 4, &id), SYSHOST_OK);
    CHECK(strstr(id.icon_path, "/icon_French.dat") != NULL);
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    SyshostInstance *h = fake_instance(&f, NULL);
    CHECK_EQ(syshost_system_game_identity(h, &id), SYSHOST_OK);
    CHECK(fake_host_log_has(&f, "does not decode"));
    CHECK_EQ(syshost_game_identity_export(h, th_tmpdir(), "p"), SYSHOST_OK);   // the title only
    CHECK(exists(th_tmpdir(), "p.title") && !exists(th_tmpdir(), "p.png"));
    syshost_destroy(h);
    fake_host_free(&f);
}

static void t_errors(void) {
    SyshostGameIdentity id = {.size = sizeof id};
    char none[400];
    snprintf(none, sizeof none, "%s/none", th_tmpdir());
    CHECK_EQ(syshost_game_identity_dir(NULL, none, 0, &id), SYSHOST_E_NOT_FOUND);   // no control data: silent
    CHECK_EQ(syshost_game_identity_dir(NULL, NULL, 0, &id), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_game_identity_dir(NULL, none, 0, NULL), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_game_identity_dir(NULL, none, 12, &id), SYSHOST_E_INVALID);
    SyshostGameIdentity small = {.size = 8};
    CHECK_EQ(syshost_game_identity_dir(NULL, none, 0, &small), SYSHOST_E_INVALID);
    const char *d = control_dir();
    put(d, "control.nacp", g_nacp, 0x100);   // too short
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 0, &id), SYSHOST_E_NOT_FOUND);
    memset(g_nacp, 0, sizeof g_nacp);        // no entry with a title
    put(d, "control.nacp", g_nacp, sizeof g_nacp);
    CHECK_EQ(syshost_game_identity_dir(NULL, d, 0, &id), SYSHOST_E_NOT_FOUND);
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    SyshostInstance *h = fake_instance(&f, NULL);
    nacp_default();
    put(d, "control.nacp", g_nacp, sizeof g_nacp);
    CHECK_EQ(syshost_game_identity_dir(h, d, 0, &id), SYSHOST_OK);
    CHECK_EQ(syshost_system_game_identity(h, &id), SYSHOST_OK);
    static const char *const bad[] = {"", ".x", "../x", "a/b", "a b", "\xc3\xa9"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        CHECKF(syshost_game_identity_export(h, th_tmpdir(), bad[i]) == SYSHOST_E_INVALID, "stem '%s'", bad[i]);
    CHECK_EQ(syshost_game_identity_export(h, none, "x"), SYSHOST_E_INVALID);   // no such folder
    CHECK_EQ(syshost_game_identity_export(NULL, th_tmpdir(), "x"), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_system_game_identity(NULL, &id), SYSHOST_E_INVALID);
    CHECK_STR(syshost_result_name(SYSHOST_E_IO), "SYSHOST_E_IO");
    syshost_destroy(h);
    fake_host_free(&f);
}

static const th_case cases[] = {
    TH_CASE(t_pick_language, "CONTRACTS 6.3"),
    TH_CASE(t_instance_language, "CONTRACTS 6.3"),
    TH_CASE(t_icon_export, "CONTRACTS 6.3"),
    TH_CASE(t_icon_fallback_and_bad_icon, "CONTRACTS 6.3"),
    TH_CASE(t_errors, "CONTRACTS 6.3"),
};
TH_MAIN(cases)
