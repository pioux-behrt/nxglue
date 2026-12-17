// B2: the result codes of gfxhost_create and its all-or-nothing postconditions, and the instance state machine.
// (B2: codes; registration failures have their own codes), F5.8 (all or nothing);
// CONTRACTS §0 (C1, C4, C5, unknown bits, reserved fields), §1.2, §2.1, §4 (fault injection)
// (B2: the minimal create and destroy, CONTRACTS §1.12). Codes that need a
// region or a surface are B3.
// SPDX-License-Identifier: MIT
#include "b2.h"

static void t_create_minimal_ok(void) {   // §1.2 Post, §2.1 none -> LIVE
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_OK);
    EXPECT(gfxhost_vk_instance(inst) != VK_NULL_HANDLE);
    GfxhostResult r = gfxhost_destroy(inst, 0, 0);
    e.inst = NULL;
    CHECK_SUCCEEDED(r);
    b2_destroy(&e);
}

static void t_create_minimal_no_testing(void) {   // §1.2 r5: size, host_abi, host, cache_root and nothing else
    B2Env e;
    b2_env_init(&e, B2_NO_TEST);
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_OK);
    b2_destroy(&e);
}

static void t_create_success_clears_last_error(void) {   // §0 r5: a successful call clears the thread's last error
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    b2_leave_error();
    b2_create(&e);
    EXPECT_EQ(b2_err_len(NULL), 0);
    b2_destroy(&e);
}

static void t_create_cache_root_null(void) {   // §1.2 r5 E_INVALID: cache_root NULL (required)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.cache_root = NULL;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    EXPECT_EQ(b2_tree_count(e.root), 0);
    b2_destroy(&e);
}

// a cache root of exactly len bytes under the test's root (nested, so no path component exceeds NAME_MAX)
static void long_root(const char *base, size_t len, char *out) {
    size_t n = strlen(base);
    CHECK(n + 2 < len);
    memcpy(out, base, n);
    while (n < len) {
        out[n++] = '/';
        size_t seg = len - n < 200 ? len - n : 200;
        if (seg == 0) { out[n - 1] = 'x'; break; }   // never end on '/'
        memset(out + n, 'r', seg);
        n += seg;
    }
    out[len] = 0;
    CHECK(strlen(out) == len);
}
static void t_create_cache_root_limit(void) {   // §1.2 r5, §6: strlen(cache_root) > GFXHOST_MAX_CACHE_ROOT_BYTES -> E_LIMIT
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    static char root[GFXHOST_MAX_CACHE_ROOT_BYTES + 2];
    long_root(e.root, GFXHOST_MAX_CACHE_ROOT_BYTES + 1, root);
    e.cfg.cache_root = root;
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    EXPECT_EQ(b2_tree_count(e.root), 0);
    long_root(e.root, GFXHOST_MAX_CACHE_ROOT_BYTES, root);   // exactly the limit: accepted (create makes it, §1.2 r6)
    GfxhostInstance *inst = b2_create(&e);
    GfxhostCacheState cs;
    memset(&cs, 0, sizeof cs);
    cs.size = (uint32_t)sizeof cs;
    EXPECT_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    EXPECT(strlen(cs.pipeline_file) < GFXHOST_CACHE_PATH_MAX);   // §6: "cache_root is capped so the paths fit"
    EXPECT(strncmp(cs.pipeline_file, root, strlen(root)) == 0);
    b2_destroy(&e);
}

// ---- cache folders (§1.2 r6 Post): made like mkdir -p, mode 0700; E_IO with "mkdir <path>: <strerror>"; on error
// the empty folders create made are removed and folders that existed before are kept
static int g_bad_modes;
static int mode_cb(const char *p, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)ftw;
    if (flag == FTW_D && (sb->st_mode & 0777) != 0700) {
        printf("    %s: mode %03o, want 0700\n", p, (unsigned)(sb->st_mode & 0777));
        g_bad_modes++;
    }
    return 0;
}
static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }

// A relative cache_root (§1.2 Pre: any path; the paths in use are GfxhostCacheState's, §3) is joined to the working
// folder. A path create builds from it must never be cut short: one that doesn't fit GFXHOST_CACHE_PATH_MAX is
// E_LIMIT (§6: the paths are what the cache_root cap protects), and nothing is made.
// Makes a working folder len - 1 bytes long under e->root (names of up to 200 fill bytes) and changes into it.
static void deep_cwd(B2Env *e, char *cwd, size_t len, char fill) {
    snprintf(cwd, GFXHOST_CACHE_PATH_MAX, "%s", e->root);
    while (strlen(cwd) + 1 < len) {
        size_t l = strlen(cwd), add = len - l - 1 < 200 ? len - l - 1 : 200;
        cwd[l] = '/';
        memset(cwd + l + 1, fill, add);
        cwd[l + 1 + add] = 0;
        CHECKF(mkdir(cwd, 0700) == 0, "mkdir %s: %s", cwd, strerror(errno));
    }
    CHECKF(chdir(cwd) == 0, "chdir: %s", strerror(errno));
}
// a relative root of len bytes: names of 200 bytes, then the rest
static void rel_root(char *root, size_t len) {
    size_t n = 0;
    while (n < len) {
        size_t add = len - n < 200 ? len - n : 200;
        memset(root + n, 'r', add);
        n += add;
        if (n < len) root[n - 1] = '/';
    }
    root[len] = 0;
}
static void t_create_relative_root_limit(void) {   // §1.2 E_LIMIT, §6 cache_root (paths never cut), §2.5 names
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char cwd[GFXHOST_CACHE_PATH_MAX], root[GFXHOST_MAX_CACHE_ROOT_BYTES + 1];
    deep_cwd(&e, cwd, 447, 'w');
    rel_root(root, 500);                                  // under the 512-byte cap; joined, over 900 bytes
    e.cfg.cache_root = root;
    e.cfg.game_id_len = GFXHOST_MAX_GAME_ID;                // the longest names: games/id-<64 hex>, pipelines-id-...
    memset(e.cfg.game_id, 0xab, GFXHOST_MAX_GAME_ID);
    unsigned before = b2_tree_count(cwd);
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    EXPECT_EQ(b2_tree_count(cwd), before);                // nothing made
    // the root alone over the path cap
    deep_cwd(&e, cwd, 700, 'v');
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    EXPECT_EQ(b2_tree_count(cwd), 0);
    CHECK(chdir("/") == 0);
    b2_destroy(&e);
}
static void t_create_relative_root_ok(void) {   // §1.2, §2.5: a relative root that fits; the paths are whole
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char cwd[GFXHOST_CACHE_PATH_MAX];
    deep_cwd(&e, cwd, 300, 'w');
    e.cfg.cache_root = "rel/root";
    e.cfg.game_id_len = GFXHOST_MAX_GAME_ID;
    memset(e.cfg.game_id, 0xcd, GFXHOST_MAX_GAME_ID);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostCacheState cs;
    memset(&cs, 0, sizeof cs);
    cs.size = (uint32_t)sizeof cs;
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    char want[GFXHOST_CACHE_PATH_MAX + 16];
    snprintf(want, sizeof want, "%s/rel/root/", cwd);
    EXPECT(strncmp(cs.game_dir, want, strlen(want)) == 0);
    EXPECT(strncmp(cs.pipeline_file, want, strlen(want)) == 0);
    char idhex[2 * GFXHOST_MAX_GAME_ID + 1];
    for (unsigned i = 0; i < GFXHOST_MAX_GAME_ID; i++) snprintf(idhex + 2 * i, 3, "cd");
    char tail[GFXHOST_CACHE_ID_NAME_MAX + 32];
    snprintf(tail, sizeof tail, "/id-%s", idhex);
    size_t gl = strlen(cs.game_dir), tl = strlen(tail);
    EXPECT(gl > tl && strcmp(cs.game_dir + gl - tl, tail) == 0);
    snprintf(tail, sizeof tail, "pipelines-id-%s.bin", idhex);
    size_t pl = strlen(cs.pipeline_file);
    tl = strlen(tail);
    EXPECT(pl > tl && strcmp(cs.pipeline_file + pl - tl, tail) == 0);
    EXPECT(is_dir(cs.game_dir));
    CHECK(chdir("/") == 0);
    b2_destroy(&e);
}

static void t_create_makes_cache_folders(void) {   // §1.2 r6: cache_root, driver and per-game folders, mode 0700
    umask(022);                                           // a umask can only clear bits; 0700 survives it
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char top[512], root[512];
    snprintf(top, sizeof top, "%s/made", e.root);
    snprintf(root, sizeof root, "%s/made/by/create", e.root);
    e.cfg.cache_root = root;
    e.cfg.game_id_len = 2;
    e.cfg.game_id[0] = 0xB2;
    e.cfg.game_id[1] = 0x0A;
    GfxhostInstance *inst = b2_create(&e);
    CHECK(is_dir(root));
    GfxhostCacheState cs;
    memset(&cs, 0, sizeof cs);
    cs.size = (uint32_t)sizeof cs;
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    EXPECT(is_dir(cs.game_dir));                          // the per-game folder (CONFIG)
    char driver[GFXHOST_CACHE_PATH_MAX];
    snprintf(driver, sizeof driver, "%s", cs.pipeline_file);
    char *slash = strrchr(driver, '/');
    CHECK(slash != NULL);
    *slash = 0;
    EXPECT(is_dir(driver));                               // the driver folder
    g_bad_modes = 0;
    nftw(top, mode_cb, 16, FTW_PHYS);                     // every folder create made, from made/ down
    EXPECT_EQ(g_bad_modes, 0);
    b2_destroy(&e);
}

static void t_create_cache_root_io_error(void) {   // §1.2 r6 E_IO: "gfxhost_create: GFXHOST_E_IO: mkdir <path>: <strerror>"
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char file[512], root[512];
    snprintf(file, sizeof file, "%s/a-file", e.root);
    b2_write_file(file, "not a folder");
    snprintf(root, sizeof root, "%s/a-file/sub", e.root);   // a path under a regular file can't be made
    e.cfg.cache_root = root;
    b2_create_fails(&e, GFXHOST_E_IO);
    B2_CHECK_NOTHING_LIVE("after the failed create");   // the device it had made is gone (F5.8)
    const char *err = b2_err_text(NULL);
    char head[600];
    snprintf(head, sizeof head, "gfxhost_create: GFXHOST_E_IO: mkdir %s", e.root);
    CHECKF(strncmp(err, head, strlen(head)) == 0, "last_error \"%s\", want it to start \"%s\"", err, head);
    CHECKF(strstr(err, strerror(ENOTDIR)) != NULL, "last_error \"%s\" lacks \"%s\"", err, strerror(ENOTDIR));
    EXPECT_EQ(b2_tree_count(e.root), 1);                  // only the file the test made
    b2_destroy(&e);
}

static void t_create_failed_keeps_old_folders(void) {   // §1.2 r6 Post (error): its own empty folders go, old ones stay
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char p[600];
    snprintf(p, sizeof p, "%s/v%u", e.root, GFXHOST_CACHE_FORMAT);
    CHECK(mkdir(p, 0700) == 0);
    snprintf(p, sizeof p, "%s/v%u/driver", e.root, GFXHOST_CACHE_FORMAT);   // existed before: never removed
    CHECK(mkdir(p, 0700) == 0);
    snprintf(p, sizeof p, "%s/keep-me", e.root);
    CHECK(mkdir(p, 0700) == 0);
    snprintf(p, sizeof p, "%s/v%u/games", e.root, GFXHOST_CACHE_FORMAT);   // a file where the games folder goes
    b2_write_file(p, "blocks the per-game folder");
    unsigned before = b2_tree_count(e.root);
    e.cfg.game_id_len = 1;                                // a config id: the per-game folder is made at create
    e.cfg.game_id[0] = 0x01;
    b2_create_fails(&e, GFXHOST_E_IO);
    EXPECT_EQ(b2_tree_count(e.root), before);             // the driver/<uuid> folder it may have made is gone
    snprintf(p, sizeof p, "%s/v%u/driver", e.root, GFXHOST_CACHE_FORMAT);
    EXPECT(is_dir(p));
    snprintf(p, sizeof p, "%s/keep-me", e.root);
    EXPECT(is_dir(p));
    b2_destroy(&e);
}

// The names made in dir (IN_CREATE on an inotify watch) since b2_watch: a folder create made and removed again
// leaves no trace in the tree, only in the watch.
#include <sys/inotify.h>
static int b2_watch(const char *dir) {
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    CHECKF(fd >= 0, "inotify_init1: %s", strerror(errno));
    CHECKF(inotify_add_watch(fd, dir, IN_CREATE) >= 0, "inotify_add_watch(%s): %s", dir, strerror(errno));
    return fd;
}
static unsigned b2_watch_created(int fd, const char *name) {
    unsigned n = 0;
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    for (ssize_t len; (len = read(fd, buf, sizeof buf)) > 0;)
        for (char *p = buf; p < buf + len;) {
            const struct inotify_event *ev = (const struct inotify_event *)p;
            if (ev->len && strcmp(ev->name, name) == 0) n++;
            p += sizeof *ev + ev->len;
        }
    close(fd);
    return n;
}

// Every host allocation of create fails once in turn (GFXHOST_FAULT_ALLOC, after_n 0 .. the count a create makes).
// Some of them come after create has made folders (the cache-folder list grows with the path, §4: the fault seam
// covers the folders), so the rollback runs: the folders it made are gone, the ones that were there stay.
static void t_create_failed_removes_made_root(void) {   // §1.2 r6 Post (error), each failure point (GFXHOST_FAULT_ALLOC)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char keep[512], top[512], root[512];
    snprintf(keep, sizeof keep, "%s/keep-me", e.root);
    CHECK(mkdir(keep, 0700) == 0);
    snprintf(top, sizeof top, "%s/made", e.root);
    snprintf(root, sizeof root, "%s/made/here", e.root);
    e.cfg.cache_root = root;
    e.cfg.game_id_len = 1;                                // the per-game folder too (CONFIG)
    e.cfg.game_id[0] = 0x2b;
    uint64_t n = b2_create_allocs(&e);
    b2_rmrf(top);
    CHECK(!b2_exists(top));
    unsigned rollbacks = 0;
    for (uint32_t k = 0; k < n; k++) {
        b2_fail_alloc(&e, k);
        int w = b2_watch(e.root);
        GfxhostInstance *inst = NULL;
        GfxhostResult r = gfxhost_create(&e.cfg, &inst);
        unsigned made = b2_watch_created(w, "made");
        CHECKF(r == GFXHOST_E_NO_MEMORY, "k=%u of %llu: %s", k, (unsigned long long)n, b2_code_name(r));
        CHECKF(inst == NULL, "k=%u: *out not NULL", k);
        CHECKF(!b2_exists(top), "k=%u: the folders create made were left behind", k);
        B2_CHECK_NOTHING_LIVE("a create that failed for memory");
        CHECKF(is_dir(keep), "k=%u: a folder that existed before was removed", k);
        if (made) rollbacks++;
    }
    CHECKF(rollbacks > 0, "none of the %llu allocation failures came after create made a folder, so the rollback "
           "never ran (the fault seam must reach the cache folders, §4)", (unsigned long long)n);
    b2_fail_alloc(&e, (uint32_t)n);                       // after the last one: create gets through
    b2_create(&e);
    EXPECT(is_dir(root));
    b2_destroy(&e);
}

// A new cache root 40 folders deep whose last name can't be made (longer than NAME_MAX): create makes the 40, fails
// with E_IO, and removes every one of them again (§1.2 r6: the folders create itself made are removed).
static void t_create_failed_removes_deep_root(void) {   // §1.2 r6 Post (error), E_IO
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char root[GFXHOST_MAX_CACHE_ROOT_BYTES + 1];
    int n = snprintf(root, sizeof root, "%s", e.root);
    for (int i = 0; i < 40; i++) n += snprintf(root + n, sizeof root - (size_t)n, "/d");
    root[n++] = '/';
    memset(root + n, 'x', 300);                            // over NAME_MAX (255): mkdir fails with ENAMETOOLONG
    root[n + 300] = 0;
    CHECK(strlen(root) <= GFXHOST_MAX_CACHE_ROOT_BYTES);
    e.cfg.cache_root = root;
    b2_create_fails(&e, GFXHOST_E_IO);
    EXPECT_EQ(b2_tree_count(e.root), 0);                  // all 40 folders it made are gone
    b2_destroy(&e);
}

static void t_create_out_ignored_on_input(void) {   // §1.2 Pre: *out is ignored
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = (GfxhostInstance *)(uintptr_t)0x10;
    CHECK_RES(gfxhost_create(&e.cfg, &inst), GFXHOST_OK);
    CHECK(inst != NULL && inst != (GfxhostInstance *)(uintptr_t)0x10);
    e.inst = inst;
    b2_destroy(&e);
}

static void t_create_null_args(void) {   // C1 (required pointer NULL)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = (GfxhostInstance *)(uintptr_t)0x10;
    CHECK_RES(gfxhost_create(NULL, &inst), GFXHOST_E_INVALID);
    CHECK(inst == NULL);
    CHECK_RES(gfxhost_create(&e.cfg, NULL), GFXHOST_E_INVALID);
    CHECK(b2_err_len(NULL) > 0);
    CHECK_EQ(b2_tree_count(e.root), 0);
    b2_destroy(&e);
}

// C1 for the pointers create needs inside the config (cfg->host, the host struct's size, a plugin's name) and
// §0 unknown values in the testing config (force_device_class, force_perf_tier): E_INVALID, nothing made.
static void t_create_host_and_names_required(void) {   // §0 C1, unknown values; §1.2 E_INVALID
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.host = NULL;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.cfg.host = &e.host;
    e.host.size = (uint32_t)sizeof e.host - 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.host.size = (uint32_t)sizeof e.host;
    GfxhostPlugin p;
    b2_plugin(&p, NULL);
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.cfg.plugin_count = 0;
    e.test.force_device_class = GFXHOST_DEVCLASS_QCOM + 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.test.force_device_class = 0;
    e.test.force_perf_tier = GFXHOST_TIER_HIGH + 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.test.force_perf_tier = 0;
    EXPECT_EQ(b2_tree_count(e.root), 0);
    b2_create(&e);                                        // the same config, fixed
    b2_destroy(&e);
}

static void t_create_cfg_size_small(void) {   // C1 (size smaller than the version-1 struct)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.size = (uint32_t)sizeof e.cfg - 8;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.cfg.size = 0;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    b2_destroy(&e);
}

static void t_create_array_count_without_pointer(void) {   // C1 (count over its array / required pointer NULL)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.plugin_count = 1;            // plugins NULL
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.cfg.plugin_count = 0;
    e.cfg.setting_count = 2;           // settings NULL
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.cfg.setting_count = 0;
    e.cfg.thread_count = 1;            // threads NULL
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.cfg.thread_count = 0;
    e.cfg.region_count = 1;            // regions NULL (C1 r5 "a nonzero count with a NULL array"; no region needed)
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.cfg.region_count = 0;
    e.cfg.effect_count = 1;            // effects NULL
    b2_create_fails(&e, GFXHOST_E_INVALID);
    b2_destroy(&e);
}

static void t_create_plugin_size_small(void) {   // C1 for a struct reached through the config
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-small");
    p.size = 8;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    b2_destroy(&e);
}

// C1: a struct reached through the config whose size is smaller than its version-1 size: the host's optional
// platform table too (it is copied, so its size is read).
static uint64_t b2_now(void *ctx) { (void)ctx; return 1; }
static void b2_sleep(void *ctx, uint64_t t) { (void)ctx; (void)t; }
static void t_create_platform_size_small(void) {   // C1; §1.2 E_INVALID; header GfxhostHost.platform
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlatform pf = { .size = sizeof pf - 1, .now_ns = b2_now, .sleep_until_ns = b2_sleep };
    e.host.platform = &pf;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    pf.size = sizeof pf;
    b2_create(&e);
    b2_destroy(&e);
}

// The port's instance extensions are all passed to Vulkan, however many (none is dropped): 65 copies of one the
// loader has are fine, and one the loader lacks fails create even after 64 good ones.
static void t_create_instance_extensions_all_used(void) {   // §1.2 E_DEVICE; GfxhostVkConfig.instance_extensions
    const char *ext[66];
    for (unsigned i = 0; i < 66; i++) ext[i] = "VK_KHR_surface";
    GfxhostVkConfig vk = { .size = sizeof vk, .instance_extensions = ext, .instance_extension_count = 65 };
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.vk = &vk;
    b2_create(&e);
    b2_destroy(&e);
    ext[64] = "VK_B2_no_such_extension";
    b2_env_init(&e, B2_SYNC);
    e.cfg.vk = &vk;
    b2_create_fails(&e, GFXHOST_E_DEVICE);
    b2_destroy(&e);
}

// GfxhostConfig.vk (gfxhost_vulkan.h) is optional; when set it follows C1 like every config struct: its size, a count
// with a NULL array, a NULL name. An empty one (size only) is the same as none.
static void t_create_vk_config_c1(void) {   // §1.2 E_INVALID (C1); §1.13 GfxhostVkConfig
    const char *ext[2] = { "VK_KHR_surface", NULL };
    GfxhostVkConfig vk = { .size = sizeof vk };
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.vk = &vk;
    b2_create(&e);
    b2_destroy(&e);
    GfxhostVkConfig bad[3] = {
        { .size = 4 },
        { .size = sizeof vk, .instance_extension_count = 1 },
        { .size = sizeof vk, .instance_extensions = ext, .instance_extension_count = 2 },
    };
    for (unsigned i = 0; i < 3; i++) {
        b2_env_init(&e, B2_SYNC);
        e.cfg.vk = &bad[i];
        b2_create_fails(&e, GFXHOST_E_INVALID);
        b2_destroy(&e);
    }
}

static void t_create_busy(void) {   // §2.1 none -> none with E_BUSY; §6 instances per process 1
    B2Env a, b;
    b2_env_init(&a, B2_SYNC);
    b2_env_init(&b, B2_SYNC);
    GfxhostInstance *first = b2_create(&a);
    b2_create_fails(&b, GFXHOST_E_BUSY);
    CHECK_EQ(b2_tree_count(b.root), 0);
    EXPECT_EQ(gfxhost_device_state(first), GFXHOST_DEVICE_OK);   // the first instance is untouched
    b2_destroy(&a);
    GfxhostInstance *again = b2_create(&b);                      // gone -> a new instance may be made
    CHECK(again != NULL);
    b2_destroy(&b);
}

static void t_create_reserved_device_recreate(void) {   // §0 exceptions, §1.2 E_UNSUPPORTED;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.flags |= GFXHOST_CFG_RESERVED_DEVICE_RECREATE;
    b2_create_fails(&e, GFXHOST_E_UNSUPPORTED);
    e.cfg.flags &= ~GFXHOST_CFG_RESERVED_DEVICE_RECREATE;
    e.cfg.device_recreate_reserved = 1;
    b2_create_fails(&e, GFXHOST_E_UNSUPPORTED);
    b2_destroy(&e);
}

static void t_create_unknown_bits_and_reserved_ignored(void) {   // §0: unknown flags ignored, reserved ignored on input
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.flags |= (1u << 20) | (1u << 27);
    e.host.reserved0 = 0xFFFFFFFFu;
    e.test.reserved0 = 0xFFFFFFFFu;
    e.test.flags |= 1u << 30;
    GfxhostPlugin p;
    b2_plugin(&p, "b2-unknown-bits");
    p.flags = 1u << 29;
    p.exclusive = 1ull << 60;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
}

static void t_create_conflict(void) {   // §1.2 E_CONFLICT; Registration; F6.5
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin a, b;
    b2_plugin(&a, "b2-viewport-a");
    b2_plugin(&b, "b2-viewport-b");
    a.exclusive = GFXHOST_EXCL_VIEWPORT | GFXHOST_EXCL_SCISSOR;
    b.exclusive = GFXHOST_EXCL_VIEWPORT;
    const GfxhostPlugin *pl[2] = { &a, &b };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 2;
    b2_create_fails(&e, GFXHOST_E_CONFLICT);
    CHECK_EQ(b2_tree_count(e.root), 0);
    b.exclusive = GFXHOST_EXCL_SPLIT | GFXHOST_EXCL_TARGET;    // disjoint claims compose
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
}

static void t_create_conflict_with_effect_module(void) {   // E_CONFLICT across a plugin and an effect module
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin a, mp;
    b2_plugin(&a, "b2-class");
    b2_plugin(&mp, "b2-fx-class");
    a.exclusive = GFXHOST_EXCL_CLASS;
    mp.exclusive = GFXHOST_EXCL_CLASS;
    const GfxhostPlugin *pl[1] = { &a };
    GfxhostEffectModule m = { .size = sizeof m, .api = 1, .name = "b2fx", .plugin = &mp };
    const GfxhostEffectModule *em[1] = { &m };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    e.cfg.effects = em;
    e.cfg.effect_count = 1;
    b2_create_fails(&e, GFXHOST_E_CONFLICT);
    b2_destroy(&e);
}

static void module_cfg(B2Env *e, GfxhostPlugin *game, GfxhostModuleReq *req, GfxhostPlugin *mp, GfxhostEffectModule *m,
                       const GfxhostPlugin **pl, const GfxhostEffectModule **em, uint32_t have_api, uint32_t need_api,
                       const char *need_name) {
    b2_plugin(game, "b2-game");
    b2_plugin(mp, "b2-fx");
    memset(req, 0, sizeof *req);
    req->size = (uint32_t)sizeof *req;
    req->min_api = need_api;
    req->module = need_name;
    game->needs = req;
    game->need_count = 1;
    memset(m, 0, sizeof *m);
    m->size = (uint32_t)sizeof *m;
    m->api = have_api;
    m->name = "b2fx";
    m->plugin = mp;
    pl[0] = game;
    em[0] = m;
    e->cfg.plugins = pl;
    e->cfg.plugin_count = 1;
    e->cfg.effects = em;
    e->cfg.effect_count = 1;
}

static void t_create_module_version(void) {   // §1.2 E_MODULE_VERSION; F6.7
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin game, mp;
    GfxhostModuleReq req;
    GfxhostEffectModule m;
    const GfxhostPlugin *pl[1];
    const GfxhostEffectModule *em[1];
    module_cfg(&e, &game, &req, &mp, &m, pl, em, 1, 2, "b2fx");       // needs 2, has 1
    b2_create_fails(&e, GFXHOST_E_MODULE_VERSION);
    CHECK_EQ(b2_tree_count(e.root), 0);
    module_cfg(&e, &game, &req, &mp, &m, pl, em, 3, 2, "b2fx");       // needs 2, has 3: met
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
}

static void t_create_module_missing(void) {   // §1.2: "a GfxhostModuleReq that isn't met" (module absent)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin game, mp;
    GfxhostModuleReq req;
    GfxhostEffectModule m;
    const GfxhostPlugin *pl[1];
    const GfxhostEffectModule *em[1];
    module_cfg(&e, &game, &req, &mp, &m, pl, em, 1, 1, "b2-no-such-module");
    b2_create_fails(&e, GFXHOST_E_MODULE_VERSION);
    b2_destroy(&e);
}

// The bad text is snippet 1 (after a good snippet 0), so the message must name that index. construct: the word
// last_error must contain for the construct (§1.2: "last_error names the plugin, the snippet or rule index, and
// the construct"; §0 r5 example "plugin \"x\" snippet 0: #version"; the §5.4 corpus names constructs the same way).
static void glsl_case(const char *text, const char *construct) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-glsl-plugin");
    static const char good[] = "vec4 b2_ok(vec4 c) { return c * 0.5; }\n";
    GfxhostSnippet sn[2] = {
        { .size = sizeof sn[0], .kind = GFXHOST_SNIP_INSERT, .glsl = good, .len = (uint32_t)strlen(good) },
        { .size = sizeof sn[1], .kind = GFXHOST_SNIP_FS_EPILOGUE, .glsl = text, .len = (uint32_t)strlen(text) },
    };
    p.snippets = sn;
    p.snippet_count = 2;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    b2_create_fails(&e, GFXHOST_E_GLSL_ABI);
    const char *err = b2_err_text(NULL);         // "gfxhost_create: GFXHOST_E_GLSL_ABI: plugin ..." (§0 r5)
    CHECKF(strstr(err, "b2-glsl-plugin") != NULL, "%s: last_error \"%s\" doesn't name the plugin (§1.2)", construct, err);
    CHECKF(strstr(err, "snippet 1") != NULL, "%s: last_error \"%s\" doesn't name snippet 1 (§1.2)", construct, err);
    CHECKF(strstr(err, construct) != NULL, "last_error \"%s\" doesn't name the construct \"%s\" (§1.2)", err, construct);
    CHECK_EQ(b2_tree_count(e.root), 0);
    b2_destroy(&e);
}
static void t_create_glsl_abi_version_line(void) { glsl_case("#version 450\n", "#version"); }        // §1.2, §5.4
static void t_create_glsl_abi_extension_line(void) {                                                 // §5.4
    glsl_case("#extension GL_KHR_shader_subgroup_arithmetic : require\n", "#extension");
}
static void t_create_glsl_abi_subgroup(void) { glsl_case("float b2v = subgroupAdd(1.0);\n", "subgroup"); }
static void t_create_glsl_abi_double(void) {   // §5.4 double: the scalar and every double vector / matrix type
    glsl_case("double b2d = 1.0;\n", "double");
    glsl_case("dvec3 b2d = dvec3(1.0);\n", "double");
    glsl_case("dmat4 b2m;\n", "double");
    glsl_case("dmat2x3 b2m;\n", "double");
}
static void t_create_glsl_abi_int64(void) {
    glsl_case("int64_t b2i = 1;\n", "int64");
    glsl_case("u64vec2 b2u;\n", "int64");
}
static void t_create_glsl_abi_image(void) {   // §5.4 image2D; images also through their access functions
    glsl_case("layout(rgba8) uniform image2D b2img;\n", "image");
    glsl_case("vec4 b2f() { return imageLoad(b2img, ivec2(0)); }\n", "image");
}
static void t_create_glsl_abi_binding(void) {
    glsl_case("layout(set = 0, binding = 1) uniform sampler2D b2s;\n", "binding");
}
static void t_create_glsl_abi_blocks(void) {   // §5.4 "a uniform block": no uniform or buffer blocks
    glsl_case("uniform B2Block { vec4 v; } b2b;\n", "uniform");
    glsl_case("layout(std430) buffer B2Buf { uint w[]; };\n", "buffer");
}
// An unknown snippet kind is an unknown value (§0: refused, E_INVALID where the row gives no code); the message
// names the plugin.
static void t_create_snippet_kind_unknown(void) {   // §0 unknown values; §1.2 E_INVALID
    const uint32_t kinds[] = { 0, GFXHOST_SNIP_PATCH + 1, 0x80000000u };
    for (int i = 0; i < 3; i++) {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        GfxhostPlugin p;
        b2_plugin(&p, "b2-snip-kind");
        static const char t[] = "vec4 b2_ok(vec4 c) { return c; }\n";
        GfxhostSnippet sn = { .size = sizeof sn, .kind = kinds[i], .glsl = t, .len = (uint32_t)strlen(t) };
        p.snippets = &sn;
        p.snippet_count = 1;
        const GfxhostPlugin *pl[1] = { &p };
        e.cfg.plugins = pl;
        e.cfg.plugin_count = 1;
        b2_create_fails(&e, GFXHOST_E_INVALID);
        EXPECT(strstr(b2_err_text(NULL), "b2-snip-kind") != NULL);
        b2_destroy(&e);
    }
    for (uint32_t k = GFXHOST_SNIP_VS_PROLOGUE; k <= GFXHOST_SNIP_PATCH; k++) {   // every known kind is accepted
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        GfxhostPlugin p;
        b2_plugin(&p, "b2-snip-kind");
        static const char t[] = "vec4 b2_ok(vec4 c) { return c; }\n";
        GfxhostSnippet sn = { .size = sizeof sn, .kind = k, .glsl = t, .len = (uint32_t)strlen(t) };
        p.snippets = &sn;
        p.snippet_count = 1;
        const GfxhostPlugin *pl[1] = { &p };
        e.cfg.plugins = pl;
        e.cfg.plugin_count = 1;
        b2_create(&e);
        b2_destroy(&e);
    }
}
static void t_create_glsl_abi_push_constant(void) {
    glsl_case("layout(push_constant) uniform B2P { vec4 v; } b2p;\n", "push_constant");
}

static void t_create_no_device(void) {   // §1.2 E_DEVICE: no usable Vulkan device; F5.9
    setenv("VK_ICD_FILENAMES", "/nonexistent/b2-no-icd.json", 1);
    setenv("VK_DRIVER_FILES", "/nonexistent/b2-no-icd.json", 1);
    unsetenv("VK_ADD_DRIVER_FILES");
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    b2_create_fails(&e, GFXHOST_E_DEVICE);
    CHECK_EQ(b2_tree_count(e.root), 0);
    B2_CHECK_NOTHING_LIVE("after the failed create");
    b2_destroy(&e);
}

// E_DEVICE after the VkInstance exists: the loader has no physical device to offer, or vkCreateDevice fails. Either
// way create destroys the instance it made (F5.8 "no device left", nothing allocated) and writes nothing.
static void t_create_no_physical_device(void) {   // §1.2 E_DEVICE, Post (error); F5.8
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    b2_vk_hide_devices = 1;
    b2_create_fails(&e, GFXHOST_E_DEVICE);
    b2_vk_hide_devices = 0;
    EXPECT_EQ(b2_tree_count(e.root), 0);
    B2_CHECK_NOTHING_LIVE("after create found no device");
    b2_create(&e);                                        // the same config with the device back
    b2_destroy(&e);
}
static void t_create_device_creation_fails(void) {   // §1.2 E_DEVICE / E_NO_MEMORY, Post (error); F5.8
    static const VkResult vr[2] = { VK_ERROR_INITIALIZATION_FAILED, VK_ERROR_OUT_OF_HOST_MEMORY };
    static const GfxhostResult want[2] = { GFXHOST_E_DEVICE, GFXHOST_E_NO_MEMORY };
    for (int i = 0; i < 2; i++) {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        b2_vk_create_device_error = vr[i];
        b2_create_fails(&e, want[i]);
        b2_vk_create_device_error = VK_SUCCESS;
        EXPECT_EQ(b2_tree_count(e.root), 0);
        B2_CHECK_NOTHING_LIVE("after vkCreateDevice failed");
        b2_destroy(&e);
    }
}

// §1.2 Post on error: nothing left allocated, no thread left running, nothing written to the cache root. A config
// with something of every kind create copies (settings, a plugin with rules, a replacement, a snippet, variant text,
// a game id), so its allocations cover the copy, the Vulkan setup and the cache folders (§4: GFXHOST_FAULT_ALLOC is
// any host allocation in the library). Each one fails in turn (after_n 0 .. the count a create makes).
static void t_create_no_memory_all_or_nothing(void) {   // C4, C5, §1.2 E_NO_MEMORY / Post, §4; F5.8
    unsigned base_threads = b2_thread_count();
    B2Env e;
    b2_env_init(&e, 0);    // real threads, so a leaked one would show
    GfxhostSetting set[2] = { { .size = sizeof set[0], .key = "GFXHOST_B2_ONE", .value = "1" },
                            { .size = sizeof set[1], .key = "GFXHOST_B2_TWO", .value = "two" } };
    e.cfg.settings = set;
    e.cfg.setting_count = 2;
    static const char rep[] = "void main() {}\n";
    GfxhostShaderRule rules[2];
    b2_rule(&rules[0], GFXHOST_STAGE_FS, b2_hash(1), GFXHOST_Q_SKIP);
    b2_rule(&rules[1], GFXHOST_STAGE_FS, b2_hash(2), 0);
    rules[1].replace = rep;
    rules[1].replace_len = (uint32_t)strlen(rep);
    static const char snip[] = "float b2_snip(float x) { return x; }\n";
    GfxhostSnippet sn = { .size = sizeof sn, .kind = GFXHOST_SNIP_INSERT, .glsl = snip, .len = (uint32_t)strlen(snip) };
    static const char seed[] = "# b2 seed\n";
    GfxhostPlugin p;
    b2_plugin(&p, "b2-no-memory");
    p.rules = rules;
    p.rule_count = 2;
    p.snippets = &sn;
    p.snippet_count = 1;
    p.variants = seed;
    p.variants_len = strlen(seed);
    p.variants_format = GFXHOST_VARIANTS_FMT_V1;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    e.cfg.game_id_len = 4;
    memcpy(e.cfg.game_id, "\xb2\x00\x0a\x11", 4);
    uint64_t n = b2_create_allocs(&e);
    b2_rmrf(e.root);                                       // the counting create made the folders: start empty
    CHECK(mkdir(e.root, 0700) == 0);
    CHECKF(n > 0, "a create makes no host allocation that GFXHOST_FAULT_ALLOC sees");
    for (uint32_t k = 0; k < n; k++) {
        b2_fail_alloc(&e, k);
        GfxhostInstance *inst = (GfxhostInstance *)(uintptr_t)0x10;
        GfxhostResult r = gfxhost_create(&e.cfg, &inst);
        CHECKF(r == GFXHOST_E_NO_MEMORY, "fault after %u of %llu allocations: create returned %s", k,
               (unsigned long long)n, b2_code_name(r));
        CHECKF(inst == NULL, "k=%u: *out not NULL after a failed create", k);
        CHECKF(b2_err_len(NULL) > 0, "k=%u: no last error", k);
        unsigned threads = b2_thread_count_settled(base_threads);
        CHECKF(threads == base_threads, "k=%u: %u threads left running (had %u)", k, threads, base_threads);
        CHECKF(b2_tree_count(e.root) == 0, "k=%u: %u entries written to the cache root", k, b2_tree_count(e.root));
        char where[64];
        snprintf(where, sizeof where, "create failed at allocation %u of %llu", k, (unsigned long long)n);
        B2_CHECK_NOTHING_LIVE(where);                      // F5.8: nothing is left allocated, no device left
    }
    b2_fail_alloc(&e, (uint32_t)n);
    b2_create(&e);
    b2_destroy(&e);
    CHECK_EQ(b2_thread_count_settled(base_threads), base_threads);   // destroy joined every library thread (§1.2 destroy Post)
    B2_CHECK_NOTHING_LIVE("after destroy");
}

// F5.8 as counts: what a create makes (one instance, its VkInstance and VkDevice, host memory) is alive until
// destroy, an open queue counts until it is closed, and destroy takes everything back (gfxhost_test_live, §4).
static void t_create_destroy_leaves_nothing(void) {   // §1.2 destroy Post; F5.8; gfxhost_test_live
    B2_CHECK_NOTHING_LIVE("before create");
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    static const char rep[] = "void main() {}\n";
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(3), 0);
    r.replace = rep;
    r.replace_len = (uint32_t)strlen(rep);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-live");
    p.rules = &r;
    p.rule_count = 1;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    B2Live l = b2_live();
    CHECK(l.have_lib);
    EXPECT_EQ(l.vk_instances, 1);
    EXPECT_EQ(l.vk_devices, 1);
    EXPECT_EQ(l.lib.instances, 1);
    EXPECT_EQ(l.lib.event_queues, 0);
    EXPECT(l.lib.host_allocs > 0);
    EXPECT_EQ(l.lib.size, sizeof l.lib);
    uint64_t at_create = l.lib.host_allocs;
    GfxhostEventQueue *q[2] = { NULL, NULL };
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &q[0]), GFXHOST_OK);
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &q[1]), GFXHOST_OK);
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, NULL), GFXHOST_OK);
    CHECK_RES(gfxhost_add_variants(inst, 1, "# b2\n", 5, GFXHOST_VARIANTS_FMT_V1), GFXHOST_OK);
    l = b2_live();
    EXPECT_EQ(l.lib.event_queues, 2);
    EXPECT(l.lib.host_allocs > at_create);
    gfxhost_events_close(q[0]);
    EXPECT_EQ(b2_live().lib.event_queues, 1);
    b2_destroy(&e);                                       // q[1] is still open: destroy closes it (§1.2 Post)
    B2_CHECK_NOTHING_LIVE("after destroy");
    GfxhostTestLive bad;
    memset(&bad, 0, sizeof bad);
    bad.size = (uint32_t)sizeof bad - 1;
    EXPECT_RES(gfxhost_test_live(&bad), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_test_live(NULL), GFXHOST_E_INVALID);
}

// The thread half passes against any B2 library (no library thread exists before B3, §1.12): it becomes a real
// check in B3. The B2 half is the empty cache root and the end-of-test check that nothing is left alive.
static void t_create_error_leaves_no_thread(void) {   // §1.2 Post (error), with real threads; F5.8
    unsigned base_threads = b2_thread_count();
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostPlugin a, b;
    b2_plugin(&a, "b2-x");
    b2_plugin(&b, "b2-y");
    a.exclusive = b.exclusive = GFXHOST_EXCL_TEX_SUBST;
    const GfxhostPlugin *pl[2] = { &a, &b };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 2;
    b2_create_fails(&e, GFXHOST_E_CONFLICT);
    CHECK_EQ(b2_thread_count_settled(base_threads), base_threads);
    CHECK_EQ(b2_tree_count(e.root), 0);
    b2_destroy(&e);
}

static void t_destroy_joins_threads(void) {   // §1.2 destroy Post: the library's threads are joined
    unsigned base_threads = b2_thread_count();
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostInstance *inst = b2_create(&e);
    CHECK(gfxhost_threads(inst, NULL, 0) > 0);
    b2_destroy(&e);
    CHECK_EQ(b2_thread_count_settled(base_threads), base_threads);
}

static void t_create_regions_invalid(void) {   // §1.2 E_INVALID: region zero length, misaligned, overlapping
    const uint64_t mb2 = 2ull << 20;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostGuestRegion r[2];
    b2_region(&r[0], 1, 0x80000000ull, mb2);
    e.cfg.regions = r;
    e.cfg.region_count = 1;
    r[0].reserved_len = 0;                                           // zero length
    b2_create_fails(&e, GFXHOST_E_INVALID);
    r[0].reserved_len = mb2;
    r[0].host_base = (uint8_t *)r[0].host_base + 4096;               // not 2 MB aligned
    b2_create_fails(&e, GFXHOST_E_INVALID);
    b2_region(&r[0], 1, 0x80000000ull, 2 * mb2);
    b2_region(&r[1], 2, 0x80000000ull + mb2, 2 * mb2);              // guest ranges overlap
    e.cfg.region_count = 2;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    r[1].guest_base = 0x80000000ull + 4 * mb2;                       // disjoint: accepted
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
}

static void hook_shader(GfxhostWorkerCtx *c, const GfxhostShaderInfo *s, GfxhostShaderEdit *e) { (void)c; (void)s; (void)e; }
static unsigned g_draw_calls;
static uint32_t hook_draw(GfxhostInlineCtx *c, const GfxhostDraw *d, GfxhostDrawEdit *e) {
    (void)c; (void)d; (void)e;
    g_draw_calls++;
    return 0;
}
static uint32_t hook_texture(GfxhostInlineCtx *c, const GfxhostTexEvent *t, GfxhostTexEdit *e) {
    (void)c; (void)t; (void)e;
    g_draw_calls++;
    return 0;
}
static void hook_target(GfxhostInlineCtx *c, const GfxhostTargetDesc *t, GfxhostTargetPolicy *p) {
    (void)c; (void)t; (void)p;
    g_draw_calls++;
}
static void hook_texture_data(GfxhostWorkerCtx *c, const GfxhostTexData *t, GfxhostTexEdit *e) {
    (void)c; (void)t; (void)e;
    g_draw_calls++;
}
static uint32_t hook_pass_enabled(GfxhostInlineCtx *c, const GfxhostFrameInfo *fi) {
    (void)c; (void)fi;
    g_draw_calls++;
    return 1;
}
static void hook_pass_record(GfxhostInlineCtx *c, GfxhostRec *r, const GfxhostPassCtx *pc) {
    (void)c; (void)r; (void)pc;
    g_draw_calls++;
}
#define H_DRAW (1u << 0)
#define H_TEXTURE (1u << 1)
#define H_TARGET (1u << 2)
#define H_SHADER (1u << 3)
#define H_TEXTURE_DATA (1u << 4)
static void set_hooks(GfxhostPlugin *p, unsigned hooks) {
    p->on_draw = (hooks & H_DRAW) ? hook_draw : NULL;
    p->on_texture = (hooks & H_TEXTURE) ? hook_texture : NULL;
    p->on_target_create = (hooks & H_TARGET) ? hook_target : NULL;
    p->on_shader = (hooks & H_SHADER) ? hook_shader : NULL;
    p->on_texture_data = (hooks & H_TEXTURE_DATA) ? hook_texture_data : NULL;
}
static void interest_hooks_case(uint64_t interest, unsigned hooks, GfxhostResult want) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-interest");
    p.interest = interest;
    set_hooks(&p, hooks);
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    if (want == GFXHOST_OK) b2_create(&e);
    else {
        b2_create_fails(&e, want);
        CHECKF(strstr(b2_err_text(NULL), "b2-interest") != NULL, "interest 0x%llx hooks 0x%x: last_error \"%s\"",
               (unsigned long long)interest, hooks, b2_err_text(NULL));
    }
    b2_destroy(&e);
}
static void interest_case(uint64_t interest, int with_draw, int with_shader, GfxhostResult want) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-interest");
    p.interest = interest;
    if (with_draw) p.on_draw = hook_draw;
    if (with_shader) p.on_shader = hook_shader;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    if (want == GFXHOST_OK) b2_create(&e);
    else b2_create_fails(&e, want);
    b2_destroy(&e);
}
static void t_create_target_rule_readback(void) {   // §1.7 r12 readback surfaces in target rules;
    GfxhostTargetRule tr[2];
    memset(tr, 0, sizeof tr);
    for (int i = 0; i < 2; i++) {
        tr[i].size = (uint32_t)sizeof tr[i];
        tr[i].max_w = tr[i].max_h = 0xFFFFu;
        tr[i].max_aspect = 100.0f;
    }
    tr[0].rule_flags = GFXHOST_TARGET_RULE_READBACK;
    tr[1].rule_flags = GFXHOST_TARGET_RULE_READBACK | 0x80000000u;   // unknown bits ignored (§0)
    tr[1].reserved0 = 7;                                                // reserved: ignored on input (§0)
    EXPECT_EQ(sizeof(GfxhostTargetRule), 56);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-readback-rule");
    p.target_rules = tr;                                                // no WANT_TARGET needed for the flag
    p.target_rule_count = 2;
    const GfxhostPlugin *pl[1] = { &p };
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    EXPECT(inst != NULL);
    b2_destroy(&e);
    tr[1].size = 48;                                                    // the r11 layout: refused like any size
    B2Env f;
    b2_env_init(&f, B2_SYNC);
    f.cfg.plugins = pl;
    f.cfg.plugin_count = 1;
    b2_create_fails(&f, GFXHOST_E_INVALID);
    EXPECT(strstr(b2_err_text(NULL), "target rule 1") != NULL);
    b2_destroy(&f);
}

static void t_create_interest_hook_mismatch(void) {   // §1.2 r5 E_INVALID; ABI rule 5
    interest_case(GFXHOST_WANT_SHADER, 0, 0, GFXHOST_E_INVALID);                       // a WANT bit without its hook
    interest_case(0, 1, 0, GFXHOST_E_INVALID);                                       // a hook without its bit
    interest_case(GFXHOST_WANT_DRAW, 1, 1, GFXHOST_E_INVALID);                         // on_shader without WANT_SHADER
    interest_case(GFXHOST_WANT_DRAW | GFXHOST_WANT_SHADER, 1, 1, GFXHOST_OK);             // they agree
    interest_case(GFXHOST_WANT_DRAW | (1ull << 50), 1, 0, GFXHOST_OK);                // unknown interest bits ignored (§0)
    // every WANT bit and its hook (ABI rule 5): the bit alone, the hook alone, both
    static const struct { uint64_t want; unsigned hook; } pairs[] = {
        { GFXHOST_WANT_DRAW, H_DRAW }, { GFXHOST_WANT_TEXTURE, H_TEXTURE }, { GFXHOST_WANT_TARGET, H_TARGET },
        { GFXHOST_WANT_SHADER, H_SHADER },
    };
    for (int i = 0; i < 4; i++) {
        interest_hooks_case(pairs[i].want, 0, GFXHOST_E_INVALID);
        interest_hooks_case(0, pairs[i].hook, GFXHOST_E_INVALID);
        interest_hooks_case(pairs[i].want, pairs[i].hook, GFXHOST_OK);
    }
    // on_texture_data is a texture hook: it needs WANT_TEXTURE (and so on_texture)
    interest_hooks_case(0, H_TEXTURE_DATA, GFXHOST_E_INVALID);
    interest_hooks_case(GFXHOST_WANT_TEXTURE, H_TEXTURE | H_TEXTURE_DATA, GFXHOST_OK);
    interest_hooks_case(GFXHOST_WANT_DRAW | GFXHOST_WANT_TEXTURE | GFXHOST_WANT_TARGET | GFXHOST_WANT_SHADER,
                        H_DRAW | H_TEXTURE | H_TARGET | H_SHADER | H_TEXTURE_DATA, GFXHOST_OK);
    interest_hooks_case(GFXHOST_WANT_DRAW | GFXHOST_WANT_TEXTURE | GFXHOST_WANT_TARGET | GFXHOST_WANT_SHADER,
                        H_DRAW | H_TEXTURE | H_TARGET, GFXHOST_E_INVALID);   // one bit (SHADER) without its hook
}

static void t_create_hooks_not_called(void) {   // §1.2 Post r5: registered, no hook called; §1.8 hook_stats records
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p, q;
    b2_plugin(&p, "b2-hooks");
    p.interest = GFXHOST_WANT_DRAW | GFXHOST_WANT_SHADER;
    p.on_draw = hook_draw;
    p.on_shader = hook_shader;
    // a second plugin with every other hook, and a pass with both pass hooks: none of them is called either
    b2_plugin(&q, "b2-hooks-all");
    q.interest = GFXHOST_WANT_DRAW | GFXHOST_WANT_TEXTURE | GFXHOST_WANT_TARGET | GFXHOST_WANT_SHADER;
    set_hooks(&q, H_DRAW | H_TEXTURE | H_TARGET | H_SHADER | H_TEXTURE_DATA);
    GfxhostPassDesc pass;
    memset(&pass, 0, sizeof pass);
    pass.size = (uint32_t)sizeof pass;
    pass.name = "b2-pass";
    pass.enabled = hook_pass_enabled;
    pass.record = hook_pass_record;
    q.passes = &pass;
    q.pass_count = 1;
    const GfxhostPlugin *pl[2] = { &p, &q };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 2;
    g_draw_calls = 0;
    q.exclusive = p.exclusive = GFXHOST_EXCL_TEX_SUBST;      // first a create that fails (E_CONFLICT): no hook called
    b2_create_fails(&e, GFXHOST_E_CONFLICT);
    EXPECT_EQ(g_draw_calls, 0);
    q.exclusive = p.exclusive = 0;
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_EQ(g_draw_calls, 0);
    GfxhostCaps caps = { .size = sizeof caps };             // other calls don't call them either
    EXPECT_RES(gfxhost_caps(inst, &caps), GFXHOST_OK);
    gfxhost_reset(inst);
    EXPECT_EQ(g_draw_calls, 0);
    EXPECT_EQ(gfxhost_hook_stats(inst, NULL, 0), 2 + 7);    // p: 2 hooks; q: 5 hooks + pass enabled + pass record
    GfxhostHookStats hs[4];
    memset(hs, 0, sizeof hs);
    CHECK_EQ(gfxhost_hook_stats(inst, hs, 4), 9);           // one per (plugin, hook) set; the total, 4 written
    EXPECT_EQ(hs[0].size, (uint32_t)sizeof hs[0]);        // §0 C1 r5: written by the library
    EXPECT_EQ(hs[0].plugin_id, 1);
    EXPECT_EQ(hs[0].hook, GFXHOST_HOOK_ON_DRAW);            // ordered by plugin_id, then GFXHOST_HOOK_*
    EXPECT_EQ(hs[1].plugin_id, 1);
    EXPECT_EQ(hs[1].hook, GFXHOST_HOOK_ON_SHADER);
    EXPECT_EQ(hs[2].plugin_id, 2);
    EXPECT_EQ(hs[2].hook, GFXHOST_HOOK_ON_DRAW);
    for (int k = 0; k < 4; k++) EXPECT_EQ(hs[k].calls, 0);
    b2_destroy(&e);
    EXPECT_EQ(g_draw_calls, 0);                           // nor destroy
}

static const th_case cases[] = {
    TH_CASE(t_create_minimal_ok, "CONTRACTS §1.2 Post, §2.1"),
    TH_CASE(t_create_minimal_no_testing, "CONTRACTS §1.2 r5 minimal config; F5.16"),
    TH_CASE(t_create_success_clears_last_error, "CONTRACTS §0 r5 last_error, §1.1"),
    TH_CASE(t_create_cache_root_null, "CONTRACTS §1.2 r5 cache_root; F5.4"),
    TH_CASE(t_create_cache_root_limit, "CONTRACTS §1.2 r5, §6 cache_root"),
    TH_CASE(t_create_relative_root_limit, "CONTRACTS §1.2 E_LIMIT, §6 cache_root; §2.5"),
    TH_CASE(t_create_relative_root_ok, "CONTRACTS §1.2, §2.5 names, §3"),
    TH_CASE(t_create_makes_cache_folders, "CONTRACTS §1.2 r6 cache folders"),
    TH_CASE(t_create_cache_root_io_error, "CONTRACTS §1.2 r6 E_IO, §0 text"),
    TH_CASE(t_create_failed_keeps_old_folders, "CONTRACTS §1.2 r6 Post (error); F5.8"),
    TH_CASE(t_create_failed_removes_made_root, "CONTRACTS §1.2 r6 Post (error), §4 faults; F5.8"),
    TH_CASE(t_create_failed_removes_deep_root, "CONTRACTS §1.2 r6 Post (error), E_IO; F5.8"),
    TH_CASE(t_create_out_ignored_on_input, "CONTRACTS §1.2 Pre"),
    TH_CASE(t_create_null_args, "CONTRACTS §0 C1, §1.2; F5.9"),
    TH_CASE(t_create_host_and_names_required, "CONTRACTS §0 C1, unknown values; §1.2 E_INVALID"),
    TH_CASE(t_create_cfg_size_small, "CONTRACTS §0 C1; F5.9"),
    TH_CASE(t_create_array_count_without_pointer, "CONTRACTS §0 C1; F5.9"),
    TH_CASE(t_create_plugin_size_small, "CONTRACTS §0 C1; F5.9"),
    TH_CASE(t_create_platform_size_small, "CONTRACTS §0 C1, §1.2 E_INVALID"),
    TH_CASE(t_create_instance_extensions_all_used, "CONTRACTS §1.2 E_DEVICE; GfxhostVkConfig.instance_extensions"),
    TH_CASE(t_create_vk_config_c1, "CONTRACTS §1.2 E_INVALID (C1), §1.13 GfxhostVkConfig"),
    TH_CASE(t_create_busy, "CONTRACTS §2.1, §6, §1.2 E_BUSY; F5.9"),
    TH_CASE(t_create_reserved_device_recreate, "CONTRACTS §0; F5.9"),
    TH_CASE(t_create_unknown_bits_and_reserved_ignored, "CONTRACTS §0 unknown bits, reserved"),
    TH_CASE(t_create_conflict, "CONTRACTS §1.2 E_CONFLICT, F6.5"),
    TH_CASE(t_create_conflict_with_effect_module, "CONTRACTS §1.2 E_CONFLICT; F5.9"),
    TH_CASE(t_create_module_version, "CONTRACTS §1.2 E_MODULE_VERSION; F5.9, F6.7"),
    TH_CASE(t_create_module_missing, "CONTRACTS §1.2 r5 E_MODULE_VERSION (module absent); F5.9"),
    TH_CASE(t_create_glsl_abi_version_line, "CONTRACTS §1.2 E_GLSL_ABI, §5.4; F5.9, F6.11"),
    TH_CASE(t_create_glsl_abi_extension_line, "CONTRACTS §1.2, §5.4; F6.11"),
    TH_CASE(t_create_glsl_abi_subgroup, "CONTRACTS §1.2, §5.4; F6.11"),
    TH_CASE(t_create_glsl_abi_double, "CONTRACTS §1.2, §5.4; F6.11"),
    TH_CASE(t_create_glsl_abi_int64, "CONTRACTS §1.2, §5.4; F6.11"),
    TH_CASE(t_create_glsl_abi_image, "CONTRACTS §1.2, §5.4; F6.11"),
    TH_CASE(t_create_glsl_abi_binding, "CONTRACTS §1.2, §5.4; F6.11"),
    TH_CASE(t_create_glsl_abi_push_constant, "CONTRACTS §1.2, §5.4; F6.11"),
    TH_CASE(t_create_glsl_abi_blocks, "CONTRACTS §1.2; "),
    TH_CASE(t_create_snippet_kind_unknown, "CONTRACTS §0 unknown values, §1.2 E_INVALID"),
    TH_CASE(t_create_no_device, "CONTRACTS §1.2 E_DEVICE; F5.9"),
    TH_CASE(t_create_no_physical_device, "CONTRACTS §1.2 E_DEVICE, Post; F5.8"),
    TH_CASE(t_create_device_creation_fails, "CONTRACTS §1.2 E_DEVICE, E_NO_MEMORY, Post; F5.8"),
    TH_CASE(t_create_no_memory_all_or_nothing, "CONTRACTS §0 C4 C5, §1.2, §4; F5.8, F5.9"),
    TH_CASE(t_create_destroy_leaves_nothing, "CONTRACTS §1.2 destroy Post, §4 gfxhost_test_live; F5.8"),
    TH_CASE(t_create_error_leaves_no_thread, "CONTRACTS §1.2 Post; F5.8"),
    TH_CASE(t_destroy_joins_threads, "CONTRACTS §1.2 destroy Post (B3)"),
    TH_CASE(t_create_regions_invalid, "CONTRACTS §1.2 E_INVALID (regions) (B3)"),
    TH_CASE(t_create_target_rule_readback, "CONTRACTS §1.7 r12 readback target rules; "),
    TH_CASE(t_create_interest_hook_mismatch, "CONTRACTS §1.2 r5; ABI rule 5"),
    TH_CASE(t_create_hooks_not_called, "CONTRACTS §1.2 Post r5, §1.8 hook_stats, §1.12; F5.16"),
};
TH_MAIN(cases)
