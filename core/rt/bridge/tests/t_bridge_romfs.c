// nxrt_bridge_romfs_open / nxrt_bridge_gamedata_open on sys-host's real romfs (src/front/romfs.c, gamedata.c compiled in): core/rt's mods as layers, tallies.
// SPDX-License-Identifier: MIT
#include "th.h"   // (first: it sets _GNU_SOURCE)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "nxglue_rt.h"
#include "nxglue_rt_testing.h"
#include "nxglue_rt_bridge.h"
#include <stdbool.h>
// gamedata_plugin.c (linked for the plug-in reader the game-data opener references) asks the platform layer for the exe path; no plug-in is loaded here
bool syshost_plat_exe_path(char *buf, size_t size) { (void)buf; (void)size; return false; }
#define W (&nxrt_tw)

static void put(const char *p, const char *text) { FILE *f = fopen(p, "wb"); CHECK(f != NULL); fputs(text, f); fclose(f); }
static int64_t read_file(SyshostRomfs *r, const char *path, char *buf, size_t n) {
    int64_t i = syshost_romfs_find(r, path);
    SyshostRomfsFile f;
    if (i < 0 || syshost_romfs_file(r, (uint32_t)i, &f) != 0 || f.size >= n) return -1;
    int64_t got = syshost_romfs_read(r, buf, f.size, f.start);
    if (got >= 0) buf[got] = 0;
    return got;
}

static void t_romfs_mod_layers(void) {
    CHECK(nxrt_test_world(0));
    W->profile.title_id = 0x0100ABCD00001000ull;
    W->mods_off = "Off/romfs";
    CHECK_EQ(nxrt_init(&W->config), NXRT_OK);
    CHECK_EQ(chdir(th_tmpdir()), 0);
    CHECK_EQ(system("mkdir -p base/Data mods/Alpha/romfs/Data mods/Beta/romfs/New mods/Off/romfs"), 0);
    put("base/Data/a.bin", "base-a"); put("base/b.bin", "base-b"); put("base/c.bin", "base-c");
    put("mods/Alpha/romfs/Data/a.bin", "alpha-a");      // replaces a base file
    put("mods/Alpha/romfs/b.bin", "alpha-b");           // replaces; Beta's b.bin is shadowed
    put("mods/Beta/romfs/b.bin", "beta-b");
    put("mods/Beta/romfs/New/n.bin", "beta-n");         // a new file
    put("mods/Off/romfs/c.bin", "off-c");               // switched off: never served
    char why[256], buf[64];
    SyshostRomfs *r = nxrt_bridge_romfs_open("base", 0, why, sizeof why);
    CHECK(r != NULL);
    CHECK_EQ(read_file(r, "Data/a.bin", buf, sizeof buf), 7); CHECK_STR(buf, "alpha-a");
    CHECK_EQ(read_file(r, "b.bin", buf, sizeof buf), 7); CHECK_STR(buf, "alpha-b");
    CHECK_EQ(read_file(r, "c.bin", buf, sizeof buf), 6); CHECK_STR(buf, "base-c");
    CHECK_EQ(read_file(r, "New/n.bin", buf, sizeof buf), 6); CHECK_STR(buf, "beta-n");
    CHECK_EQ(syshost_romfs_file_count(r), 4u);
    const NxrtModInfo *a = nxrt_mods_get(0), *b = nxrt_mods_get(1);
    CHECK_STR(a->name, "Alpha"); CHECK_STR(b->name, "Beta");
    CHECK(a->replaced == 2 && a->added == 0 && a->skipped == 0);
    CHECK(b->replaced == 0 && b->added == 1 && b->shadowed == 1);
    CHECK_EQ(nxrt_mods_applied(), 2);
    int64_t at = syshost_romfs_file_at(r, 0x200);       // (the first data byte belongs to some file)
    CHECK(at >= 0);
    syshost_romfs_close(r);
    CHECK(nxrt_bridge_romfs_open("missing", 0, why, sizeof why) == NULL && why[0]);
    CHECK(nxrt_bridge_romfs_open(NULL, 0, why, sizeof why) == NULL);
    CHECK_EQ(chdir("/"), 0);
}

// ABI 4: the same mods over a game folder whose base is a RomFS image (gamedata.src), and the override
static void t_gamedata_mod_layers(void) {
    CHECK(nxrt_test_world(0));
    W->profile.title_id = 0x0100ABCD00001000ull;
    CHECK_EQ(nxrt_init(&W->config), NXRT_OK);
    CHECK_EQ(chdir(th_tmpdir()), 0);
    CHECK_EQ(system("mkdir -p game/romfs/Data mods/Alpha/romfs/Data mods/Beta/romfs/New"), 0);
    put("game/romfs/Data/a.bin", "base-a"); put("game/romfs/b.bin", "base-b");
    put("mods/Alpha/romfs/Data/a.bin", "alpha-a");
    put("mods/Beta/romfs/New/n.bin", "beta-n");
    char why[256], buf[64], note[512];
    // the folder's image as a file, then the folder moved away: the image alone serves the game
    SyshostRomfsOpen o = {sizeof o, 0, "game/romfs", NULL, 0, 0, NULL};
    SyshostRomfs *f = syshost_romfs_open(&o, why, sizeof why);
    CHECK(f != NULL);
    uint64_t size = syshost_romfs_size(f);
    char *img = malloc(size);
    CHECK(img && syshost_romfs_read(f, img, size, 0) == (int64_t)size);
    syshost_romfs_close(f);
    FILE *w = fopen("game/game.romfs", "wb");
    CHECK(w && fwrite(img, 1, size, w) == size);
    fclose(w), free(img);
    CHECK_EQ(system("mv game/romfs game/romfs-away"), 0);
    put("game/gamedata.src", "source = image\nbase = game.romfs\n");
    SyshostRomfs *r = nxrt_bridge_gamedata_open("game", "TEST", 0, note, sizeof note, why, sizeof why);
    CHECKF(r != NULL, "%s", why);
    CHECK_STR(note, "");
    CHECK_EQ(read_file(r, "Data/a.bin", buf, sizeof buf), 7); CHECK_STR(buf, "alpha-a");
    CHECK_EQ(read_file(r, "b.bin", buf, sizeof buf), 6); CHECK_STR(buf, "base-b");
    CHECK_EQ(read_file(r, "New/n.bin", buf, sizeof buf), 6); CHECK_STR(buf, "beta-n");
    const NxrtModInfo *a = nxrt_mods_get(0), *b = nxrt_mods_get(1);
    CHECK(a->replaced == 1 && a->added == 0);
    CHECK(b->replaced == 0 && b->added == 1);
    syshost_romfs_close(r);
    // NXGLUE_GAMEDATA=folder: romfs/ only (there is none now: the open fails)
    setenv("NXGLUE_GAMEDATA", "folder", 1);
    CHECK(nxrt_bridge_gamedata_open("game", "TEST", 0, note, sizeof note, why, sizeof why) == NULL && why[0]);
    unsetenv("NXGLUE_GAMEDATA");
    CHECK(nxrt_bridge_gamedata_open(NULL, "TEST", 0, note, sizeof note, why, sizeof why) == NULL);
    CHECK_EQ(chdir("/"), 0);
}

// the caller's top layer: above the mods, not tallied; NULL / "" = the plain open
static void t_gamedata_top_layer(void) {
    CHECK(nxrt_test_world(0));
    W->profile.title_id = 0x0100ABCD00001000ull;
    CHECK_EQ(nxrt_init(&W->config), NXRT_OK);
    CHECK_EQ(chdir(th_tmpdir()), 0);
    CHECK_EQ(system("rm -rf game mods run && mkdir -p game/romfs/ini mods/Alpha/romfs/ini run/top/ini"), 0);
    put("game/romfs/ini/dist.ini", "base"); put("game/romfs/b.bin", "base-b");
    put("mods/Alpha/romfs/ini/dist.ini", "alpha");
    put("run/top/ini/dist.ini", "warp"); put("run/top/new.ini", "warp-new");
    char why[256], buf[64], note[512];
    SyshostRomfs *r = nxrt_bridge_gamedata_open_top("game", "TEST", "run/top", "warp", 0, note, sizeof note, why, sizeof why);
    CHECKF(r != NULL, "%s", why);
    CHECK_EQ(read_file(r, "ini/dist.ini", buf, sizeof buf), 4); CHECK_STR(buf, "warp");   // over the mod and the base
    CHECK_EQ(read_file(r, "new.ini", buf, sizeof buf), 8); CHECK_STR(buf, "warp-new");
    CHECK_EQ(read_file(r, "b.bin", buf, sizeof buf), 6); CHECK_STR(buf, "base-b");
    CHECK_EQ(syshost_romfs_file_layer(r, (uint32_t)syshost_romfs_find(r, "ini/dist.ini")), 0);
    const NxrtModInfo *a = nxrt_mods_get(0);
    CHECK(a && a->replaced == 0 && a->added == 0);   // (the mod's file is shadowed by the top layer: never served)
    CHECK_EQ(nxrt_mods_count(), 1);                  // (the top layer is not a mod)
    syshost_romfs_close(r);
    r = nxrt_bridge_gamedata_open_top("game", "TEST", NULL, NULL, 0, note, sizeof note, why, sizeof why);
    CHECKF(r != NULL, "%s", why);
    CHECK_EQ(read_file(r, "ini/dist.ini", buf, sizeof buf), 5); CHECK_STR(buf, "alpha");   // no top: the mod wins
    CHECK(syshost_romfs_find(r, "new.ini") < 0);
    syshost_romfs_close(r);
    CHECK_EQ(chdir("/"), 0);
}

static const th_case cases[] = {
    TH_CASE(t_gamedata_top_layer, "core/rt bridge: nxrt_bridge_gamedata_open_top (a caller's folder above the mods)"),
    TH_CASE(t_gamedata_mod_layers, "core/rt bridge ABI 4: nxrt_bridge_gamedata_open (image base + mods)"),
    TH_CASE(t_romfs_mod_layers, "core/rt bridge: nxrt_bridge_romfs_open (mods as sys-host romfs layers)"),
};
TH_MAIN(cases)
