// B2: gfxhost_util_cache_clear (gfxhost_util.h r7, CONTRACTS §2.5 r7): removes every v<N>/ subtree under root and keeps
// root, <root>/.lock and anything it doesn't recognise. It takes <root>/.lock LOCK_EX | LOCK_NB (E_BUSY while a
// writer holds it); an idle instance holds nothing. Port-side utility: no instance is needed.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "gfxhost_util.h"
#include <sys/file.h>
#include <unistd.h>

static void fill_version(const char *root, unsigned v) {
    char p[600];
    snprintf(p, sizeof p, "%s/v%u/spirv/ab/ab00.spv", root, v);
    b2_write_file(p, "spv");
    snprintf(p, sizeof p, "%s/v%u/driver/b2-driver/pipelines-id-b2.bin", root, v);
    b2_write_file(p, "pso");
    snprintf(p, sizeof p, "%s/v%u/driver/b2-driver/pipelines-_noid.bin", root, v);
    b2_write_file(p, "noid");
    snprintf(p, sizeof p, "%s/v%u/games/id-b2/seen.txt", root, v);
    b2_write_file(p, "b2");
    snprintf(p, sizeof p, "%s/v%u/games/fb-c3/seen.txt", root, v);
    b2_write_file(p, "c3");
}
static int version_exists(const char *root, unsigned v) {
    char p[600];
    snprintf(p, sizeof p, "%s/v%u", root, v);
    return b2_exists(p);
}

static void t_cache_clear_null_root(void) {   // gfxhost_util.h: E_INVALID root NULL
    EXPECT_RES(gfxhost_util_cache_clear(NULL, 0), GFXHOST_E_INVALID);
}
static void t_cache_clear_all_versions(void) {   // gfxhost_util.h: every v<N>/ folder, all games, all drivers
    char root[256];
    b2_mkdtemp(root, sizeof root);
    fill_version(root, 1);
    fill_version(root, GFXHOST_CACHE_FORMAT);
    fill_version(root, GFXHOST_CACHE_FORMAT + 7);
    EXPECT_RES(gfxhost_util_cache_clear(root, 0), GFXHOST_OK);
    EXPECT(!version_exists(root, 1));
    EXPECT(!version_exists(root, GFXHOST_CACHE_FORMAT));
    EXPECT(!version_exists(root, GFXHOST_CACHE_FORMAT + 7));
    b2_rmrf(root);
}
static void t_cache_clear_empty_root(void) {   // nothing to clear is not an error (OK is the only success code)
    char root[256];
    b2_mkdtemp(root, sizeof root);
    EXPECT_RES(gfxhost_util_cache_clear(root, 0), GFXHOST_OK);
    EXPECT_RES(gfxhost_util_cache_clear(root, 0), GFXHOST_OK);   // a second clear is also OK
    b2_rmrf(root);
}
static void t_cache_clear_io_keeps_going(void) {   // gfxhost_util.h: E_IO, "the rest is still removed"
    if (geteuid() == 0) TH_SKIP("root ignores directory permissions; run as a normal user");
    char root[256], locked[400], kept[600];
    b2_mkdtemp(root, sizeof root);
    fill_version(root, GFXHOST_CACHE_FORMAT);
    snprintf(locked, sizeof locked, "%s/v%u/games/id-b2", root, GFXHOST_CACHE_FORMAT);
    snprintf(kept, sizeof kept, "%s/seen.txt", locked);
    CHECK(chmod(locked, 0500) == 0);                       // seen.txt can't be unlinked
    EXPECT_RES(gfxhost_util_cache_clear(root, 0), GFXHOST_E_IO);
    EXPECT(b2_exists(kept));
    char p[600];
    snprintf(p, sizeof p, "%s/v%u/spirv/ab/ab00.spv", root, GFXHOST_CACHE_FORMAT);
    EXPECT(!b2_exists(p));
    snprintf(p, sizeof p, "%s/v%u/driver/b2-driver/pipelines-id-b2.bin", root, GFXHOST_CACHE_FORMAT);
    EXPECT(!b2_exists(p));
    snprintf(p, sizeof p, "%s/v%u/games/fb-c3/seen.txt", root, GFXHOST_CACHE_FORMAT);
    EXPECT(!b2_exists(p));
    if (b2_exists(locked)) chmod(locked, 0700);
    b2_rmrf(root);
}
// (The audit suggested E_BUSY while an instance is live; §2.5 r7 says an instance holds the root lock only while it
// writes, and an idle B2 instance writes nothing, so clear could succeed then too: not asserted either way.)
static void t_cache_clear_after_destroy(void) {   // §1.3 Post: caches saved under flock, then the lock is gone
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    e.cfg.game_id_len = 1;
    e.cfg.game_id[0] = 0xB2;
    b2_create(&e);
    b2_destroy(&e);
    EXPECT_RES(gfxhost_util_cache_clear(e.root, 0), GFXHOST_OK);
    EXPECT(!version_exists(e.root, GFXHOST_CACHE_FORMAT));
    b2_rmrf(e.root);
}
static void busy_with(int how) {
    char root[256], lock[300], p[600];
    b2_mkdtemp(root, sizeof root);
    fill_version(root, GFXHOST_CACHE_FORMAT);
    snprintf(lock, sizeof lock, "%s/.lock", root);
    int fd = open(lock, O_RDWR | O_CREAT, 0600);
    CHECK(fd >= 0);
    CHECK(flock(fd, how | LOCK_NB) == 0);                  // a writer, as the test (§2.5 r7 Locks)
    unsigned before = b2_tree_count(root);
    EXPECT_RES(gfxhost_util_cache_clear(root, 0), GFXHOST_E_BUSY);
    EXPECT_EQ(b2_tree_count(root), before);                // nothing removed
    snprintf(p, sizeof p, "%s/v%u/spirv/ab/ab00.spv", root, GFXHOST_CACHE_FORMAT);
    EXPECT(b2_exists(p));
    CHECK(flock(fd, LOCK_UN) == 0);
    EXPECT_RES(gfxhost_util_cache_clear(root, 0), GFXHOST_OK); // released: the clear goes ahead
    EXPECT(!version_exists(root, GFXHOST_CACHE_FORMAT));
    close(fd);
    b2_rmrf(root);
}
static void t_cache_clear_busy(void) {   // gfxhost_util.h r7 E_BUSY; §2.5 r7: a test holds <root>/.lock itself
    busy_with(LOCK_SH);
}
static void t_cache_clear_busy_exclusive(void) {   // §2.5 r7: "shared or exclusive"
    busy_with(LOCK_EX);
}
static void t_cache_clear_idle_instance(void) {   // §2.5 r7: an idle running instance holds nothing; clearing is allowed
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.game_id_len = 1;
    e.cfg.game_id[0] = 0xB2;
    b2_create(&e);
    EXPECT_RES(gfxhost_util_cache_clear(e.root, 0), GFXHOST_OK);
    EXPECT(!version_exists(e.root, GFXHOST_CACHE_FORMAT));
    b2_destroy(&e);
}
static void t_cache_clear_flags(void) {   // gfxhost_util.h r7: flags reserved, E_INVALID
    char root[256];
    b2_mkdtemp(root, sizeof root);
    fill_version(root, GFXHOST_CACHE_FORMAT);
    unsigned before = b2_tree_count(root);
    EXPECT_RES(gfxhost_util_cache_clear(root, 1u), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_util_cache_clear(root, 0x80000000u), GFXHOST_E_INVALID);
    EXPECT_EQ(b2_tree_count(root), before);
    b2_rmrf(root);
}
static void t_cache_clear_keeps_unknown(void) {   // gfxhost_util.h r7: keeps root, .lock and what it doesn't recognise
    char root[256], p[600];
    b2_mkdtemp(root, sizeof root);
    fill_version(root, 1);
    fill_version(root, 12);
    const char *keep[] = { ".lock", "debug/b2.txt", "vfoo/b2.txt", "v1x/b2.txt", "v/b2.txt", "port-own.cfg" };
    for (unsigned i = 0; i < sizeof keep / sizeof keep[0]; i++) {
        snprintf(p, sizeof p, "%s/%s", root, keep[i]);
        b2_write_file(p, "keep");
    }
    EXPECT_RES(gfxhost_util_cache_clear(root, 0), GFXHOST_OK);
    EXPECT(b2_exists(root));
    EXPECT(!version_exists(root, 1));
    EXPECT(!version_exists(root, 12));
    for (unsigned i = 0; i < sizeof keep / sizeof keep[0]; i++) {
        snprintf(p, sizeof p, "%s/%s", root, keep[i]);
        CHECKF(b2_exists(p), "cache_clear removed %s, which it doesn't recognise", keep[i]);
    }
    b2_rmrf(root);
}
static void t_cache_clear_missing_root(void) {   // gfxhost_util.h r7: OK when root doesn't exist
    char root[256], p[300];
    b2_mkdtemp(root, sizeof root);
    snprintf(p, sizeof p, "%s/not-there", root);
    EXPECT_RES(gfxhost_util_cache_clear(p, 0), GFXHOST_OK);
    b2_rmrf(root);
}
static void t_cache_clear_root_is_file(void) {   // gfxhost_util.h r7: E_IO, root is not a folder
    char root[256], p[300];
    b2_mkdtemp(root, sizeof root);
    snprintf(p, sizeof p, "%s/a-file", root);
    b2_write_file(p, "file");
    EXPECT_RES(gfxhost_util_cache_clear(p, 0), GFXHOST_E_IO);
    EXPECT(b2_exists(p));
    b2_rmrf(root);
}

static const th_case cases[] = {
    TH_CASE(t_cache_clear_null_root, "gfxhost_util.h r7 cache_clear E_INVALID"),
    TH_CASE(t_cache_clear_all_versions, "gfxhost_util.h r7 cache_clear; CONTRACTS §2.5 r7"),
    TH_CASE(t_cache_clear_empty_root, "gfxhost_util.h r7 cache_clear OK"),
    TH_CASE(t_cache_clear_io_keeps_going, "gfxhost_util.h r7 cache_clear E_IO"),
    TH_CASE(t_cache_clear_after_destroy, "gfxhost_util.h r7; CONTRACTS §1.3 Post"),
    TH_CASE(t_cache_clear_busy, "gfxhost_util.h r7 E_BUSY; CONTRACTS §2.5 r7 Locks"),
    TH_CASE(t_cache_clear_busy_exclusive, "CONTRACTS §2.5 r7 Locks"),
    TH_CASE(t_cache_clear_idle_instance, "CONTRACTS §2.5 r7 Locks (idle instance)"),
    TH_CASE(t_cache_clear_flags, "gfxhost_util.h r7 flags E_INVALID"),
    TH_CASE(t_cache_clear_keeps_unknown, "gfxhost_util.h r7 keeps root, .lock, unknown entries"),
    TH_CASE(t_cache_clear_missing_root, "gfxhost_util.h r7 missing root OK"),
    TH_CASE(t_cache_clear_root_is_file, "gfxhost_util.h r7 E_IO root not a folder"),
};
TH_MAIN(cases)
