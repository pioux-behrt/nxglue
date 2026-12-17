// tests/unit/t_mods.c: the mods scan, mod.toml format 1, the state file and the layers (include/syshost_mods.h,
// CONTRACTS 4.12), on synthetic folders made here and the hand-written fixture in tests/mods/: no game files.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_mods.h"
#include "settings_desc.h"
#include "../../src/front/nxglue_debug.h"

#include <sys/stat.h>

#define TID 0x0100ABCD12340000ull
#define TID_S "0100ABCD12340000"
#define BUILD "3CA12DFAAF9C82DA00112233"

static void mkdirs(const char *path) {   // mkdir -p
    char p[4096];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}
static void put(const char *root, const char *rel, const char *text) {
    char p[4096];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    char d[4096];
    snprintf(d, sizeof d, "%s", p);
    char *slash = strrchr(d, '/');
    if (slash) *slash = 0, mkdirs(d);
    FILE *f = fopen(p, "wb");
    CHECKF(f != NULL, "can't write %s", p);
    fputs(text, f);
    fclose(f);
}
static char g_mods[1024], g_state[1024];
static void dirs(void) {
    snprintf(g_mods, sizeof g_mods, "%s/mods", th_tmpdir());
    snprintf(g_state, sizeof g_state, "%s/mods-state.ini", th_tmpdir());
    mkdirs(g_mods);
}
static SyshostMods *scan_t(uint32_t tier, const char *state) {
    SyshostModsScan s = {.size = sizeof s, .tier = tier, .dir = g_mods, .state_file = state, .title_id = TID,
                         .build_id_hex = BUILD, .api = 1};
    char why[256];
    SyshostMods *m = syshost_mods_scan(&s, why, sizeof why);
    CHECKF(m != NULL, "scan: %s", why);
    return m;
}
static SyshostMods *scan(void) { return scan_t(SYSHOST_MODS_DATA, g_state); }
static SyshostMod get(const SyshostMods *m, const char *id) {
    SyshostMod d = {.size = sizeof d};
    int64_t i = syshost_mods_find(m, id);
    CHECKF(i >= 0, "no mod %s", id);
    CHECK(syshost_mods_get(m, (uint32_t)i, &d) == 0);
    return d;
}
static uint32_t status_of(const SyshostMods *m, const char *id) { return get(m, id).status; }
static void manifest(const char *mod, const char *text) {
    char rel[512];
    snprintf(rel, sizeof rel, "%s/mod.toml", mod);
    put(g_mods, rel, text);
}

// off: nothing read, even with a state file that says full
static void t_off(void) {
    dirs();
    put(g_mods, "a/romfs/x.txt", "x");
    put(th_tmpdir(), "mods-state.ini", "[mods]\ntier = full\n");
    SyshostMods *m = scan_t(SYSHOST_MODS_OFF, g_state);
    EXPECT_EQ(syshost_mods_count(m), 0);
    EXPECT_EQ(syshost_mods_tier(m), SYSHOST_MODS_OFF);
    const SyshostRomfsLayer *L;
    uint32_t n = 9;
    CHECK(syshost_mods_layers(m, &L, &n) == 0);
    EXPECT_EQ(n, 0);
    char line[256];
    syshost_mods_describe(m, line, sizeof line);
    EXPECT_STR(line, "mods: off");
    syshost_mods_free(m);
    // a missing folder: an empty list
    snprintf(g_mods, sizeof g_mods, "%s/nowhere", th_tmpdir());
    m = scan_t(SYSHOST_MODS_DATA, NULL);
    EXPECT_EQ(syshost_mods_count(m), 0);
    syshost_mods_free(m);
}

// the tier from the setting (env), and the state file's tier winning over it
static void t_tier_setting(void) {
    dirs();
    put(g_mods, "a/romfs/x.txt", "x");
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:mods_tier", "off");
    SyshostMods *m = scan_t(SYSHOST_MODS_PROFILE, g_state);
    EXPECT_EQ(syshost_mods_tier(m), SYSHOST_MODS_OFF);
    EXPECT_EQ(syshost_mods_count(m), 0);
    syshost_mods_free(m);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:mods_tier", "full");
    m = scan_t(SYSHOST_MODS_PROFILE, g_state);
    EXPECT_EQ(syshost_mods_tier(m), SYSHOST_MODS_FULL);
    EXPECT_EQ(syshost_mods_count(m), 1);
    CHECK(syshost_mods_set_tier(m, SYSHOST_MODS_DATA) == 0);
    syshost_mods_free(m);
    m = scan_t(SYSHOST_MODS_PROFILE, g_state);
    EXPECT_EQ(syshost_mods_tier(m), SYSHOST_MODS_DATA);
    syshost_mods_free(m);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:mods_tier", NULL);
    m = scan_t(SYSHOST_MODS_PROFILE, NULL);
    EXPECT_EQ(syshost_mods_tier(m), SYSHOST_MODS_DATA);   // the default
    syshost_mods_free(m);
    // NXGLUE_MODS_DIR wins over the port's folder
    char other[1024];
    snprintf(other, sizeof other, "%s/other-mods", th_tmpdir());
    put(other, "b/romfs/y.txt", "y");
    setenv("NXGLUE_MODS_DIR", other, 1);
    m = scan_t(SYSHOST_MODS_DATA, NULL);
    EXPECT_EQ(syshost_mods_count(m), 1);
    EXPECT(syshost_mods_find(m, "b") == 0);
    syshost_mods_free(m);
    unsetenv("NXGLUE_MODS_DIR");
    EXPECT_EQ(syshost_mods_tier_parse("full"), 2);
    EXPECT_EQ(syshost_mods_tier_parse("1"), 1);
    EXPECT_EQ(syshost_mods_tier_parse("all"), (uint64_t)(int64_t)-1);
}

// every accepted folder layout, another game's, code-only and loose files
static void t_layouts(void) {
    dirs();
    put(g_mods, "Plain Mod/romfs/a.txt", "a");
    put(g_mods, "Plain Mod/exefs/main.npdm", "c");
    put(g_mods, "Console/contents/" TID_S "/romfs/b.txt", "b");
    put(g_mods, "Atmo/atmosphere/contents/" TID_S "/romfs/c.txt", "c");
    put(g_mods, "contents/" TID_S "/Ryu Mod/romfs/d.txt", "d");
    put(g_mods, "contents/0100FFFF00000000/Elsewhere/romfs/e.txt", "e");
    put(g_mods, "Other/contents/0100FFFF00000000/romfs/f.txt", "f");
    put(g_mods, "CodeOnly/exefs/main", "x");
    put(g_mods, "romfs/loose.txt", "l");
    put(g_mods, "NotAMod/readme.txt", "nothing");
    put(g_mods, ".hidden/romfs/h.txt", "h");
    SyshostMods *m = scan();
    EXPECT_EQ(syshost_mods_count(m), 8);
    SyshostMod d = get(m, "plain-mod");
    EXPECT_EQ(d.status, SYSHOST_MOD_ST_OK);
    EXPECT_EQ(d.layout, SYSHOST_MOD_LAYOUT_PLAIN);
    EXPECT_EQ(d.has_code, 1);
    EXPECT_EQ(d.files, 1);
    EXPECT_STR(d.name, "Plain Mod");
    d = get(m, "console");
    EXPECT_EQ(d.status, SYSHOST_MOD_ST_OK);
    EXPECT_EQ(d.layout, SYSHOST_MOD_LAYOUT_CONTENTS);
    EXPECT(strstr(d.romfs, "/contents/" TID_S "/romfs") != NULL);
    d = get(m, "atmo");
    EXPECT_EQ(d.status, SYSHOST_MOD_ST_OK);
    EXPECT_EQ(d.layout, SYSHOST_MOD_LAYOUT_CONTENTS);
    d = get(m, "ryu-mod");
    EXPECT_EQ(d.status, SYSHOST_MOD_ST_OK);
    EXPECT_EQ(d.layout, SYSHOST_MOD_LAYOUT_RYUJINX);
    EXPECT_EQ(status_of(m, "elsewhere"), SYSHOST_MOD_ST_OTHER_GAME);
    EXPECT_EQ(status_of(m, "other"), SYSHOST_MOD_ST_OTHER_GAME);
    d = get(m, "codeonly");
    EXPECT_EQ(d.status, SYSHOST_MOD_ST_CODE_ONLY);
    EXPECT(strstr(d.why, "code patches") != NULL);
    d = get(m, "loose");
    EXPECT_EQ(d.status, SYSHOST_MOD_ST_OK);
    EXPECT_EQ(d.layout, SYSHOST_MOD_LAYOUT_LOOSE);
    const SyshostRomfsLayer *L;
    uint32_t n;
    CHECK(syshost_mods_layers(m, &L, &n) == 0);
    EXPECT_EQ(n, 5);   // plain, console, atmo, ryu, loose
    for (uint32_t i = 0; i < n; i++) {
        int64_t k = syshost_mods_layer_mod(m, i);
        CHECK(k >= 0);
        SyshostMod x = {.size = sizeof x};
        syshost_mods_get(m, (uint32_t)k, &x);
        EXPECT_STR(L[i].name, x.id);
    }
    syshost_mods_free(m);
}

static const char *FULL_MANIFEST =
    "# a manifest with every key\n"
    "api = 1\n"
    "id = \"every-key\"   # trailing comment\n"
    "name = \"Every key \\u00e9\\t\\\"q\\\"\"\n"
    "version = \"1.2.10\"\n"
    "authors = [\"one\", \"two\",]\n"
    "description = \"All of them.\"\n"
    "title = \"" TID_S "\"\n"
    "build = \"3ca12dfaaf9c82da\"\n"
    "priority = 1_000\n"
    "requires = []\n"
    "conflicts = [\"nobody\"]\n"
    "permissions = [\"mem_write\", \"hooks\"]\n"
    "saves = \"own\"\n"
    "colour = \"blue\"\n"
    "\n"
    "[[romfs.alias]]\n"
    "path = \"Text/en/a.txt\"\n"
    "from = \"Text/fr/a.txt\"\n"
    "[[option]]\n"
    "key = \"lang\"\n"
    "type = \"choice\"\n"
    "choices = [\"fr\", \"es\"]\n"
    "default = \"fr\"\n"
    "live = false\n"
    "[[watch]]\n"
    "at = \"main+0x1234560\"\n"
    "size = 0x4\n"
    "on_change = \"toast\"\n"
    "[[hud]]\n"
    "text = \"Coins {u32 main+0x10}\"\n"
    "anchor = \"top_right\"\n"
    "[[hook]]\n"
    "at = \"main+0x456780\"\n"
    "when = \"before\"\n"
    "action = \"toast\"\n"
    "sparkle = 1\n"
    "[[texture]]\n"
    "key = \"x\"\n";

static void t_manifest_keys(void) {
    dirs();
    manifest("folder", FULL_MANIFEST);
    put(g_mods, "folder/romfs/x.txt", "x");
    SyshostMods *m = scan_t(SYSHOST_MODS_FULL, g_state);
    SyshostMod d = get(m, "every-key");
    EXPECT_EQ(d.status, SYSHOST_MOD_ST_NEEDS_GRANT);
    EXPECT_STR(d.name, "Every key \xc3\xa9\t\"q\"");
    EXPECT_STR(d.version, "1.2.10");
    EXPECT_STR(d.authors, "one,two");
    EXPECT_STR(d.description, "All of them.");
    EXPECT_STR(d.title, TID_S);
    EXPECT_EQ(d.priority, 1000);
    EXPECT_EQ(d.perms_wanted, SYSHOST_MOD_PERM_MEM_WRITE | SYSHOST_MOD_PERM_HOOKS);
    EXPECT_EQ(d.perms_granted, 0);
    EXPECT_EQ(d.saves_own, 1);
    EXPECT_EQ(d.n_aliases, 1);
    EXPECT_EQ(d.n_options, 1);
    EXPECT_EQ(d.n_watches, 1);
    EXPECT_EQ(d.n_huds, 1);
    EXPECT_EQ(d.n_hooks, 1);
    EXPECT(d.manifest_hash != 0);
    EXPECT_EQ(d.n_warnings, 3);   // colour, sparkle, [[texture]]
    EXPECT(strstr(d.warnings, "line 15: unknown key 'colour'") != NULL);
    EXPECT(strstr(d.warnings, "unknown key 'sparkle' in [[hook]]") != NULL);
    EXPECT(strstr(d.warnings, "[[texture]] needs a newer host") != NULL);
    uint32_t i = (uint32_t)syshost_mods_find(m, "every-key");
    EXPECT_EQ(syshost_mods_table_count(m, i, "watch"), 1);
    EXPECT_STR(syshost_mods_table_value(m, i, "watch", 0, "size"), "4");
    EXPECT_STR(syshost_mods_table_value(m, i, "option", 0, "choices"), "fr\nes");
    EXPECT_STR(syshost_mods_table_value(m, i, "option", 0, "live"), "false");
    EXPECT_STR(syshost_mods_table_value(m, i, "romfs.alias", 0, "from"), "Text/fr/a.txt");
    EXPECT(syshost_mods_table_value(m, i, "watch", 1, "at") == NULL);
    EXPECT(syshost_mods_table_value(m, i, "hook", 0, "nothing") == NULL);
    syshost_mods_free(m);
    // data tier: asks for more than the tier allows
    m = scan();
    EXPECT_EQ(status_of(m, "every-key"), SYSHOST_MOD_ST_NEEDS_TIER);
    syshost_mods_free(m);
}

typedef struct { const char *text; uint32_t status; const char *why; } Bad;
static void t_manifest_errors(void) {
    static const Bad bad[] = {
        {"id = \"a\"\nid = \"b\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "line 2: duplicate key 'id'"},
        {"name = nope\n", SYSHOST_MOD_ST_BAD_MANIFEST, "line 1: bad value for 'name'"},
        {"a.b = 1\n", SYSHOST_MOD_ST_BAD_MANIFEST, "dotted keys"},
        {"priority = 1.5\n", SYSHOST_MOD_ST_BAD_MANIFEST, "bad value"},
        {"x = 1979-05-27\n", SYSHOST_MOD_ST_BAD_MANIFEST, "bad value"},
        {"x = { a = 1 }\n", SYSHOST_MOD_ST_BAD_MANIFEST, "inline tables"},
        {"x = \"\"\"long\"\"\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "one-line strings"},
        {"name = \"open\n", SYSHOST_MOD_ST_BAD_MANIFEST, "bad value"},
        {"name = \"bad \\q escape\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "bad value"},
        {"authors = [\"a\", 1]\n", SYSHOST_MOD_ST_BAD_MANIFEST, "bad value"},
        {"name = 5\n", SYSHOST_MOD_ST_BAD_MANIFEST, "'name' must be a string"},
        {"api = \"1\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "'api' must be an integer"},
        {"id = \"Bad Id\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "id must be"},
        {"title = \"0100\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "title must be 16 hex"},
        {"build = \"xyz\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "build must be"},
        {"saves = \"mine\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "saves must be"},
        {"permissions = [\"root\"]\n", SYSHOST_MOD_ST_BAD_MANIFEST, "unknown permission 'root'"},
        {"[[watch]]\nat = \"main+0x10\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "build is required"},
        {"build = \"3ca12dfaaf9c82da\"\n[[hook]]\nat = \"main+0x10\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "needs permissions = [\"hooks\"]"},
        {"[[romfs.alias]]\npath = \"a\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "needs path and from"},
        {"[romfs.alias]\npath = \"a\"\nfrom = \"b\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "must be an array of tables"},
        {"[x]\n[x]\n", SYSHOST_MOD_ST_BAD_MANIFEST, "line 2: table [x] defined twice"},
        {"[[option]]\nkey = \"k\"\n[[option]]\nkey = \"k\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "option 'k' defined twice"},
        {"[[option]]\nkey = \"k\"\ntype = \"float\"\n", SYSHOST_MOD_ST_BAD_MANIFEST, "option type"},
        {"api = 0\n", SYSHOST_MOD_ST_BAD_MANIFEST, "api must be 1 or more"},
        {"api = 2\n", SYSHOST_MOD_ST_API_TOO_NEW, "written for modding API 2"},
        {"title = \"0100FFFF00000000\"\n", SYSHOST_MOD_ST_OTHER_GAME, "another game"},
        {"build = \"0000000000000000\"\n", SYSHOST_MOD_ST_WRONG_BUILD, "another version"},
        {"just text\n", SYSHOST_MOD_ST_BAD_MANIFEST, "expected key = value"},
        {"x = 99999999999999999999\n", SYSHOST_MOD_ST_BAD_MANIFEST, "bad value"},
    };
    dirs();
    char name[64];
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        snprintf(name, sizeof name, "bad%02zu", i);
        manifest(name, bad[i].text);
        char rel[128];
        snprintf(rel, sizeof rel, "%s/romfs/x.txt", name);
        put(g_mods, rel, "x");
    }
    manifest("utf8", "name = \"\xff\xfe\"\n");
    put(g_mods, "utf8/romfs/x.txt", "x");
    char *big = malloc(SYSHOST_MODS_MANIFEST_MAX + 100);
    CHECK(big != NULL);
    memset(big, '#', SYSHOST_MODS_MANIFEST_MAX + 10);
    big[SYSHOST_MODS_MANIFEST_MAX + 10] = 0;
    manifest("big", big);
    free(big);
    put(g_mods, "big/romfs/x.txt", "x");
    SyshostMods *m = scan();
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        snprintf(name, sizeof name, "bad%02zu", i);
        SyshostMod d = {.size = sizeof d};
        int64_t k = -1;
        for (uint32_t j = 0; j < syshost_mods_count(m); j++) {   // (by folder: an id may come from the manifest)
            syshost_mods_get(m, j, &d);
            if (strstr(d.folder, name) && strlen(strstr(d.folder, name)) == strlen(name)) { k = j; break; }
        }
        CHECKF(k >= 0, "no mod for %s", name);
        if (d.status != bad[i].status || !strstr(d.why, bad[i].why))
            th__report(__FILE__, __LINE__, "case %zu (%s): status %s why \"%s\", want %s \"%s\"", i, bad[i].text,
                       syshost_mods_status_name(d.status), d.why, syshost_mods_status_name(bad[i].status), bad[i].why),
                th__soft_failures++;
    }
    EXPECT_EQ(status_of(m, "utf8"), SYSHOST_MOD_ST_BAD_MANIFEST);
    EXPECT_EQ(status_of(m, "big"), SYSHOST_MOD_ST_BAD_MANIFEST);
    EXPECT(strstr(get(m, "big").why, "over 65536 bytes") != NULL);
    const SyshostRomfsLayer *L;
    uint32_t n;
    syshost_mods_layers(m, &L, &n);
    EXPECT_EQ(n, 0);   // none of them contributes
    syshost_mods_free(m);
}

// ids: from the folder (lower case, other characters '-'), unique
static void t_ids(void) {
    dirs();
    put(g_mods, "Fr Menus (v2)!/romfs/a", "a");
    manifest("one", "id = \"same\"\n");
    put(g_mods, "one/romfs/a", "a");
    manifest("two", "id = \"same\"\n");
    put(g_mods, "two/romfs/a", "a");
    SyshostMods *m = scan();
    EXPECT(syshost_mods_find(m, "fr-menus--v2--") >= 0);
    EXPECT_EQ(status_of(m, "same"), SYSHOST_MOD_ST_OK);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < syshost_mods_count(m); i++) {
        SyshostMod d = {.size = sizeof d};
        syshost_mods_get(m, i, &d);
        if (d.status == SYSHOST_MOD_ST_BAD_MANIFEST && strstr(d.why, "already used")) bad++;
    }
    EXPECT_EQ(bad, 1);
    syshost_mods_free(m);
}

// requires (missing, older, cascading), conflicts (the lower one is out)
static void t_requires_conflicts(void) {
    dirs();
    manifest("base", "id = \"base\"\nversion = \"1.2.0\"\n");
    put(g_mods, "base/romfs/a", "a");
    manifest("needs-new", "requires = [\"base>=1.10\"]\n");
    put(g_mods, "needs-new/romfs/b", "b");
    manifest("needs-ok", "requires = [\"base >= 1.2\"]\n");
    put(g_mods, "needs-ok/romfs/c", "c");
    manifest("needs-gone", "requires = [\"ghost\"]\n");
    put(g_mods, "needs-gone/romfs/d", "d");
    manifest("cascade", "requires = [\"needs-gone\"]\n");
    put(g_mods, "cascade/romfs/e", "e");
    manifest("x-hates", "conflicts = [\"needs-ok\"]\n");
    put(g_mods, "x-hates/romfs/f", "f");
    SyshostMods *m = scan();
    EXPECT_EQ(status_of(m, "base"), SYSHOST_MOD_ST_OK);
    EXPECT_EQ(status_of(m, "needs-new"), SYSHOST_MOD_ST_MISSING_DEP);
    EXPECT(strstr(get(m, "needs-new").why, "1.10 or newer (found 1.2.0)") != NULL);
    EXPECT_EQ(status_of(m, "needs-ok"), SYSHOST_MOD_ST_OK);
    EXPECT_EQ(status_of(m, "needs-gone"), SYSHOST_MOD_ST_MISSING_DEP);
    EXPECT_EQ(status_of(m, "cascade"), SYSHOST_MOD_ST_MISSING_DEP);
    EXPECT_EQ(status_of(m, "x-hates"), SYSHOST_MOD_ST_MOD_CONFLICT);   // below needs-ok in the (id) order
    // switching base off takes needs-ok with it
    CHECK(syshost_mods_set_on(m, (uint32_t)syshost_mods_find(m, "base"), 0) == 0);
    syshost_mods_free(m);
    m = scan();
    EXPECT_EQ(status_of(m, "base"), SYSHOST_MOD_ST_OFF);
    EXPECT_EQ(status_of(m, "needs-ok"), SYSHOST_MOD_ST_MISSING_DEP);
    EXPECT_EQ(status_of(m, "x-hates"), SYSHOST_MOD_ST_OK);
    syshost_mods_free(m);
}

static void order_is(const SyshostMods *m, const char *want) {
    char got[512] = "";
    for (uint32_t i = 0; i < syshost_mods_count(m); i++) {
        SyshostMod d = {.size = sizeof d};
        syshost_mods_get(m, i, &d);
        size_t k = strlen(got);
        snprintf(got + k, sizeof got - k, "%s%s", i ? " " : "", d.id);
    }
    EXPECT_STR(got, want);
}
// the load order: new mods by priority then id; the state file keeps the player's order and switches
static void t_order_state(void) {
    dirs();
    put(g_mods, "bbb/romfs/a", "a");
    put(g_mods, "aaa/romfs/a", "a");
    manifest("ccc", "priority = 5\n");
    put(g_mods, "ccc/romfs/a", "a");
    SyshostMods *m = scan();
    order_is(m, "ccc aaa bbb");
    EXPECT_EQ(syshost_mods_changed(m), 0);
    CHECK(syshost_mods_move(m, 2, 0) == 0);   // bbb to the top
    order_is(m, "bbb ccc aaa");
    CHECK(syshost_mods_set_on(m, 1, 0) == 0);  // ccc off
    EXPECT_EQ(syshost_mods_changed(m), 1);
    const SyshostRomfsLayer *L;
    uint32_t n;
    syshost_mods_layers(m, &L, &n);
    EXPECT_STR(L[0].name, "bbb");   // (move rebuilds the list; switches apply at the next start)
    syshost_mods_free(m);
    m = scan();
    order_is(m, "bbb ccc aaa");
    EXPECT_EQ(status_of(m, "ccc"), SYSHOST_MOD_ST_OFF);
    EXPECT_EQ(get(m, "ccc").on, 0);
    syshost_mods_layers(m, &L, &n);
    CHECK_EQ(n, 2);
    EXPECT_STR(L[0].name, "bbb");
    EXPECT_STR(L[1].name, "aaa");
    syshost_mods_free(m);
    // new mods: priority 9 above every known lower one; priority 0 at the bottom
    manifest("top9", "priority = 9\n");
    put(g_mods, "top9/romfs/a", "a");
    put(g_mods, "zzz/romfs/a", "a");
    m = scan();
    order_is(m, "top9 bbb ccc aaa zzz");
    syshost_mods_free(m);
    // a mod that went away is dropped at the next write; its place is not kept
    FILE *f = fopen(g_state, "rb");
    CHECK(f != NULL);
    char text[1024] = "";
    size_t got = fread(text, 1, sizeof text - 1, f);
    text[got] = 0;
    fclose(f);
    EXPECT(strstr(text, "[order]\nbbb = on\nccc = off\naaa = on\n") != NULL);
}

// review F10 (11-21): the tier turned back on from an instance that never scanned (tier off) keeps the saved order,
// the off switches and the rest of the state file; only its tier changes.
static void t_tier_back_on_keeps_state(void) {
    dirs();
    put(g_mods, "bbb/romfs/a", "a");
    put(g_mods, "aaa/romfs/a", "a");
    SyshostMods *m = scan();
    order_is(m, "aaa bbb");
    CHECK(syshost_mods_move(m, 1, 0) == 0);   // bbb to the top
    CHECK(syshost_mods_set_on(m, 1, 0) == 0);  // aaa off
    CHECK(syshost_mods_set_tier(m, SYSHOST_MODS_OFF) == 0);
    syshost_mods_free(m);
    m = scan();   // (the state file says off: nothing scanned)
    EXPECT_EQ(syshost_mods_tier(m), SYSHOST_MODS_OFF);
    EXPECT_EQ(syshost_mods_count(m), 0);
    CHECK(syshost_mods_set_tier(m, SYSHOST_MODS_DATA) == 0);
    syshost_mods_free(m);
    m = scan();
    EXPECT_EQ(syshost_mods_tier(m), SYSHOST_MODS_DATA);
    order_is(m, "bbb aaa");
    EXPECT_EQ(get(m, "aaa").on, 0);
    syshost_mods_free(m);
}

// tiers and grants: a grant holds for one version + manifest; a change asks again
static void t_grants(void) {
    dirs();
    manifest("writer", "version = \"1.0\"\npermissions = [\"mem_write\"]\n");
    put(g_mods, "writer/romfs/a", "a");
    SyshostMods *m = scan_t(SYSHOST_MODS_FULL, g_state);
    EXPECT_EQ(status_of(m, "writer"), SYSHOST_MOD_ST_NEEDS_GRANT);
    const SyshostRomfsLayer *L;
    uint32_t n;
    syshost_mods_layers(m, &L, &n);
    EXPECT_EQ(n, 1);   // (its data part still loads)
    EXPECT(syshost_mods_grant(m, 0, 8) < 0);
    CHECK(syshost_mods_grant(m, 0, SYSHOST_MOD_PERM_MEM_WRITE) == 0);
    syshost_mods_free(m);
    m = scan_t(SYSHOST_MODS_FULL, g_state);
    SyshostMod d = get(m, "writer");
    EXPECT_EQ(d.status, SYSHOST_MOD_ST_OK);
    EXPECT_EQ(d.perms_granted, SYSHOST_MOD_PERM_MEM_WRITE);
    syshost_mods_free(m);
    manifest("writer", "version = \"1.1\"\npermissions = [\"mem_write\"]\n");
    m = scan_t(SYSHOST_MODS_FULL, g_state);
    EXPECT_EQ(status_of(m, "writer"), SYSHOST_MOD_ST_NEEDS_GRANT);
    CHECK(syshost_mods_grant(m, 0, SYSHOST_MOD_PERM_MEM_WRITE) == 0);
    CHECK(syshost_mods_grant(m, 0, 0) == 0);   // revoked again
    syshost_mods_free(m);
    m = scan_t(SYSHOST_MODS_FULL, g_state);
    EXPECT_EQ(status_of(m, "writer"), SYSHOST_MOD_ST_NEEDS_GRANT);
    syshost_mods_free(m);
}

static void t_options(void) {
    dirs();
    manifest("opt", "[[option]]\nkey = \"lang\"\ntype = \"choice\"\nchoices = [\"fr\", \"es\"]\ndefault = \"fr\"\n"
                    "[[option]]\nkey = \"n\"\ntype = \"int\"\ndefault = 3\n[[option]]\nkey = \"b\"\ntype = \"bool\"\n");
    SyshostMods *m = scan();
    EXPECT_EQ(status_of(m, "opt"), SYSHOST_MOD_ST_OK);   // (options only: a mod, no layer)
    char v[64];
    CHECK(syshost_mods_option_get(m, 0, "lang", v, sizeof v) == 0);
    EXPECT_STR(v, "fr");
    CHECK(syshost_mods_option_get(m, 0, "n", v, sizeof v) == 0);
    EXPECT_STR(v, "3");
    EXPECT(syshost_mods_option_get(m, 0, "none", v, sizeof v) < 0);
    EXPECT(syshost_mods_option_set(m, 0, "lang", "de") < 0);
    EXPECT(syshost_mods_option_set(m, 0, "n", "x") < 0);
    EXPECT(syshost_mods_option_set(m, 0, "b", "yes") < 0);
    CHECK(syshost_mods_option_set(m, 0, "lang", "es") == 0);
    CHECK(syshost_mods_option_set(m, 0, "n", "0x10") == 0);
    CHECK(syshost_mods_option_set(m, 0, "b", "true") == 0);
    const SyshostRomfsLayer *L;
    uint32_t n;
    syshost_mods_layers(m, &L, &n);
    EXPECT_EQ(n, 0);
    syshost_mods_free(m);
    m = scan();
    CHECK(syshost_mods_option_get(m, 0, "lang", v, sizeof v) == 0);
    EXPECT_STR(v, "es");
    CHECK(syshost_mods_option_get(m, 0, "n", v, sizeof v) == 0);
    EXPECT_STR(v, "0x10");
    syshost_mods_free(m);
}

// limits and unsafe-only mods
static void t_limits(void) {
    dirs();
    char rel[2048] = "deep/romfs";
    for (int i = 0; i < (int)SYSHOST_MODS_DEPTH_MAX + 2; i++) strcat(rel, "/d");
    strcat(rel, "/f.txt");
    put(g_mods, rel, "x");
    put(g_mods, "unsafe/romfs/back\\slash", "x");
    put(g_mods, "unsafe/romfs/gone.nxmod-delete", "x");
    SyshostMods *m = scan();
    EXPECT_EQ(status_of(m, "deep"), SYSHOST_MOD_ST_TOO_BIG);
    EXPECT_EQ(status_of(m, "unsafe"), SYSHOST_MOD_ST_UNSAFE_PATH);
    syshost_mods_free(m);
}

// describe and the mod-set hash
static void t_describe_hash(void) {
    dirs();
    put(g_mods, "a/romfs/x", "x");
    put(g_mods, "b/romfs/x", "x");
    manifest("c", "permissions = [\"hooks\"]\n");
    put(g_mods, "c/romfs/x", "x");
    SyshostMods *m = scan();
    char line[512];
    syshost_mods_describe(m, line, sizeof line);
    EXPECT_STR(line, "mods: 3 found, 2 on (a, b), 1 needs permission, 0 off, 0 not used (tier data)");
    uint64_t h1 = syshost_mods_set_hash(m);
    CHECK(syshost_mods_set_on(m, 1, 0) == 0);
    syshost_mods_free(m);
    m = scan();
    uint64_t h2 = syshost_mods_set_hash(m);
    EXPECT(h1 != h2);
    syshost_mods_free(m);
    SyshostMods *e = scan_t(SYSHOST_MODS_DATA, NULL);
    EXPECT(syshost_mods_set_hash(e) != 0);
    syshost_mods_free(e);
    EXPECT_STR(syshost_mods_status_name(SYSHOST_MOD_ST_NEEDS_REGEN), "NEEDS_REGEN");
    EXPECT_STR(syshost_mods_status_name(99), "?");
}

// the hand-written fixture (tests/mods/): sample-text over base, end to end through syshost_romfs_open
static void copy_file(const char *from, const char *to) {
    FILE *a = fopen(from, "rb");
    CHECKF(a != NULL, "fixture %s missing (run from modules/sys-host)", from);
    char d[4096];
    snprintf(d, sizeof d, "%s", to);
    char *slash = strrchr(d, '/');
    if (slash) *slash = 0, mkdirs(d);
    FILE *b = fopen(to, "wb");
    CHECK(b != NULL);
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, a)) > 0) CHECK(fwrite(buf, 1, n, b) == n);
    fclose(a), fclose(b);
}
static void read_path(SyshostRomfs *r, const char *path, char *out, size_t n) {
    int64_t i = syshost_romfs_find(r, path);
    CHECKF(i >= 0, "%s not in the image", path);
    SyshostRomfsFile f;
    CHECK(syshost_romfs_file(r, (uint32_t)i, &f) == 0 && f.size < n);
    CHECK_EQ(syshost_romfs_read(r, out, f.size, f.start), f.size);
    out[f.size] = 0;
}
static void slurp(const char *path, char *out, size_t n) {
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    size_t k = fread(out, 1, n - 1, f);
    out[k] = 0;
    fclose(f);
}
static void t_fixture(void) {
    dirs();
    char base[1024], p[2048];
    snprintf(base, sizeof base, "%s/base", th_tmpdir());
    snprintf(p, sizeof p, "%s/Text/en/menu.txt", base), copy_file("tests/mods/base/Text/en/menu.txt", p);
    snprintf(p, sizeof p, "%s/Text/fr/menu.txt", base), copy_file("tests/mods/base/Text/fr/menu.txt", p);
    snprintf(p, sizeof p, "%s/sample-text/mod.toml", g_mods), copy_file("tests/mods/sample-text/mod.toml", p);
    snprintf(p, sizeof p, "%s/sample-text/romfs/Text/en/menu.txt", g_mods);
    copy_file("tests/mods/sample-text/files/Text/en/menu.txt", p);
    snprintf(p, sizeof p, "%s/sample-text/romfs/Extra/new.txt", g_mods), copy_file("tests/mods/sample-text/files/Extra/new.txt", p);
    SyshostMods *m = scan();
    CHECK_EQ(syshost_mods_count(m), 1);
    SyshostMod d = get(m, "sample-text");
    EXPECT_EQ(d.status, SYSHOST_MOD_ST_OK);
    EXPECT_STR(d.name, "Sample text mod");
    EXPECT_EQ(d.files, 2);
    EXPECT_EQ(d.n_aliases, 1);
    const SyshostRomfsLayer *L;
    uint32_t n;
    CHECK(syshost_mods_layers(m, &L, &n) == 0 && n == 1);
    SyshostRomfsOpen o = {sizeof o, 0, base, L, n, 0, NULL};
    char why[256];
    SyshostRomfs *r = syshost_romfs_open(&o, why, sizeof why);
    CHECKF(r != NULL, "open: %s", why);
    char got[512], want[512];
    read_path(r, "Text/en/menu.txt", got, sizeof got);
    slurp("tests/mods/sample-text/files/Text/en/menu.txt", want, sizeof want);
    EXPECT_STR(got, want);
    read_path(r, "Extra/new.txt", got, sizeof got);
    slurp("tests/mods/sample-text/files/Extra/new.txt", want, sizeof want);
    EXPECT_STR(got, want);
    read_path(r, "Text/en/menu-fr.txt", got, sizeof got);
    slurp("tests/mods/base/Text/fr/menu.txt", want, sizeof want);
    EXPECT_STR(got, want);
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    EXPECT_EQ(s.mod_replaced, 1);
    EXPECT_EQ(s.mod_added, 2);
    EXPECT_EQ(s.mod_shadowed, 0);
    uint64_t with = syshost_romfs_size(r);
    syshost_romfs_close(r);
    // a copy under a second id, below it: every path shadowed, the report names both
    snprintf(p, sizeof p, "%s/zz-copy/romfs/Text/en/menu.txt", g_mods), copy_file("tests/mods/sample-text/files/Text/en/menu.txt", p);
    snprintf(p, sizeof p, "%s/zz-copy/romfs/Extra/new.txt", g_mods), copy_file("tests/mods/sample-text/files/Extra/new.txt", p);
    syshost_mods_free(m);
    m = scan();
    CHECK(syshost_mods_layers(m, &L, &n) == 0 && n == 2);
    o.layers = L, o.n_layers = n;
    r = syshost_romfs_open(&o, why, sizeof why);
    CHECK(r != NULL);
    const SyshostRomfsConflict *rows;
    CHECK_EQ(syshost_romfs_conflicts(r, &rows), 2);
    for (uint32_t i = 0; i < 2; i++) {
        EXPECT_STR(syshost_romfs_layer_name(r, rows[i].winner), "sample-text");
        EXPECT_STR(syshost_romfs_layer_name(r, rows[i].losers[0]), "zz-copy");
    }
    EXPECT_EQ(syshost_romfs_size(r), with);
    syshost_romfs_close(r);
    // off again (state file): no layer, the image of base alone
    CHECK(syshost_mods_set_on(m, 0, 0) == 0 && syshost_mods_set_on(m, 1, 0) == 0);
    syshost_mods_free(m);
    m = scan();
    CHECK(syshost_mods_layers(m, &L, &n) == 0);
    EXPECT_EQ(n, 0);
    SyshostRomfsOpen o0 = {sizeof o0, 0, base, NULL, 0, 0, NULL};
    r = syshost_romfs_open(&o0, why, sizeof why);
    CHECK(r != NULL);
    EXPECT(syshost_romfs_find(r, "Extra/new.txt") < 0);
    syshost_romfs_close(r);
    syshost_mods_free(m);
}

// the Mods page list (syshost_mods_settings): rows, values, locks, pending marks, writes to the state file
static void t_page(void) {
    dirs();
    put(g_mods, "a-mod/romfs/x.txt", "x");
    manifest("a-mod", "api = 1\nname = \"French menus (sample) with a long name\"\nversion = \"1.2\"\nauthors = [\"me\"]\n"
                      "description = \"Text.\"\n");
    put(g_mods, "b-mod/romfs/y.txt", "y");
    manifest("other", "api = 1\ntitle = \"0100000000000001\"\n");
    put(g_mods, "other/romfs/z.txt", "z");
    SyshostMods *m = scan();
    const SetdescList *l = syshost_mods_settings(m, "/x/mods");
    CHECK(l != NULL);
    EXPECT(syshost_mods_settings(m, NULL) == l);   // (built once)
    EXPECT_EQ(l->version, NXGLUE_ABI);
    EXPECT_STR(l->owner, "syshost");
    EXPECT_STR(l->section, "mods");
    CHECK_EQ(l->count, 2 + syshost_mods_count(m));
    for (uint32_t i = 0; i < l->count; i++) {
        const SetdescItem *it = SETDESC_ITEM_AT(l, i);
        EXPECT_STR(it->page, "mods");
        EXPECT(it->flags & SETDESC_F_NO_PERSIST);
        EXPECT(strlen(it->label) <= SETDESC_LABEL_MAX);
        for (const char *c = it->key; *c; c++) EXPECT((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_');
    }
    const SetdescItem *tier = SETDESC_ITEM_AT(l, 0);
    EXPECT_EQ(tier->type, SETDESC_ENUM);
    EXPECT(tier->flags & SETDESC_F_RESTART);
    int32_t v = -1;
    EXPECT_EQ(l->get(l->ctx, 0, &v), SETDESC_OK);
    EXPECT_EQ(v, SYSHOST_MODS_DATA);
    char t[256];
    l->get_text(l->ctx, 1, t, sizeof t);
    EXPECT_STR(t, "/x/mods");
    // a usable mod: on, switch off -> pending, state file written
    int64_t a = syshost_mods_find(m, "a-mod");
    CHECK(a >= 0);
    const SetdescItem *ia = SETDESC_ITEM_AT(l, 2 + (uint32_t)a);
    EXPECT_EQ(ia->type, SETDESC_BOOL);
    EXPECT_STR(ia->key, "mod_a_mod");
    EXPECT(strncmp(ia->label, "French menus (sample) wi", 24) == 0);
    EXPECT(SETDESC_HAS(ia, player_help) && ia->player_help && strstr(ia->player_help, "Version 1.2") && strstr(ia->player_help, "By me"));
    SetdescState s = {.size = sizeof s};
    EXPECT_EQ(l->state(l->ctx, ia->id, &s), SETDESC_OK);
    EXPECT(!s.locked && !s.pending && s.available);
    EXPECT_EQ(l->get(l->ctx, ia->id, &v), SETDESC_OK);
    EXPECT_EQ(v, 1);
    EXPECT_EQ(l->set(l->ctx, ia->id, 0, SETDESC_ORIGIN_MENU), SETDESC_PENDING);
    EXPECT_EQ(l->state(l->ctx, ia->id, &s), SETDESC_OK);
    EXPECT(s.pending);
    EXPECT(syshost_mods_changed(m));
    EXPECT_EQ(l->set_text(l->ctx, ia->id, "1", SETDESC_ORIGIN_MENU), SETDESC_PENDING);   // (back: no longer pending)
    EXPECT_EQ(l->state(l->ctx, ia->id, &s), SETDESC_OK);
    EXPECT(!s.pending);
    EXPECT_EQ(l->set(l->ctx, ia->id, 0, SETDESC_ORIGIN_MENU), SETDESC_PENDING);
    // another game's mod: off and locked, status in the help text
    int64_t o = syshost_mods_find(m, "other");
    CHECK(o >= 0);
    const SetdescItem *io = SETDESC_ITEM_AT(l, 2 + (uint32_t)o);
    EXPECT_EQ(l->get(l->ctx, io->id, &v), SETDESC_OK);
    EXPECT_EQ(v, 0);
    EXPECT_EQ(l->state(l->ctx, io->id, &s), SETDESC_OK);
    EXPECT(s.locked);
    EXPECT_EQ(l->set(l->ctx, io->id, 1, SETDESC_ORIGIN_MENU), SETDESC_E_LOCKED);
    EXPECT(strncmp(io->player_help, "For another game", 16) == 0);
    // the tier row: full, pending
    EXPECT_EQ(l->set_text(l->ctx, 0, "full", SETDESC_ORIGIN_MENU), SETDESC_PENDING);
    EXPECT_EQ(l->state(l->ctx, 0, &s), SETDESC_OK);
    EXPECT(s.pending);
    EXPECT_EQ(l->set(l->ctx, 0, 7, SETDESC_ORIGIN_MENU), SETDESC_E_RANGE);
    syshost_mods_free(m);
    // next start: the choices took effect (a-mod off, tier full), nothing pending
    m = scan();
    EXPECT_EQ(syshost_mods_tier(m), SYSHOST_MODS_FULL);
    EXPECT_EQ(get(m, "a-mod").on, 0);
    l = syshost_mods_settings(m, NULL);
    CHECK(l != NULL);
    l->get_text(l->ctx, 1, t, sizeof t);
    EXPECT_STR(t, "mods");
    a = syshost_mods_find(m, "a-mod");
    EXPECT_EQ(l->state(l->ctx, 2 + (uint32_t)a, &s), SETDESC_OK);
    EXPECT(!s.pending && !s.locked);
    EXPECT_EQ(l->state(l->ctx, 0, &s), SETDESC_OK);
    EXPECT(!s.pending);
    syshost_mods_free(m);
    // tier off: the page still has the tier row (the way back on) and the folder row
    m = scan_t(SYSHOST_MODS_OFF, NULL);
    l = syshost_mods_settings(m, NULL);
    CHECK(l != NULL);
    EXPECT_EQ(l->count, 2);
    EXPECT(syshost_mods_settings(NULL, NULL) == NULL);
    syshost_mods_free(m);
}

static const th_case cases[] = {
    TH_CASE(t_off, "CONTRACTS 4.12: tier off reads nothing; missing folder"),
    TH_CASE(t_tier_setting, "CONTRACTS 4.12: NXGLUE_DEBUG_TEST=mods_tier, NXGLUE_MODS_DIR, saved tier"),
    TH_CASE(t_tier_back_on_keeps_state, "CONTRACTS 4.12: saved tier; review F10"),
    TH_CASE(t_layouts, "CONTRACTS 4.12: folder layouts"),
    TH_CASE(t_manifest_keys, "CONTRACTS 4.12: mod.toml keys, tables, warnings"),
    TH_CASE(t_manifest_errors, "CONTRACTS 4.12: mod.toml errors and statuses"),
    TH_CASE(t_ids, "CONTRACTS 4.12: ids"),
    TH_CASE(t_requires_conflicts, "CONTRACTS 4.12: requires, conflicts"),
    TH_CASE(t_order_state, "CONTRACTS 4.12: load order, state file"),
    TH_CASE(t_grants, "CONTRACTS 4.12: tiers, grants"),
    TH_CASE(t_options, "CONTRACTS 4.12: options"),
    TH_CASE(t_limits, "CONTRACTS 4.12: limits, unsafe-only"),
    TH_CASE(t_describe_hash, "CONTRACTS 4.12: describe, mod-set hash"),
    TH_CASE(t_fixture, "CONTRACTS 4.12: tests/mods fixture end to end"),
    TH_CASE(t_page, "CONTRACTS 4.12: the Mods page list (syshost_mods_settings)"),
};
TH_MAIN(cases)
