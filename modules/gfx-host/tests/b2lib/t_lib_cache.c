// White-box tests of the shared cache's SPIR-V entries (src/api/spirv_store.c): the
// layout v<N>/spirv/<2 hex>/<32 hex>.spv, temp + rename (no temporary file left), the key, length and checksum
// verified on read (a damaged or colliding entry is removed and reads as absent), the write faults and the two
// kill points around the rename; the pipeline cache per (driver, game id) (pcache_store.c, D32) and FAST destroy.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

#include <sys/file.h>
#include <sys/wait.h>
#include <time.h>

#include "pc_build.h"
#define XXH_INLINE_ALL
#include "xxhash.h"

#define EXPECTF(c, ...) do { if (!(c)) { th__report(__FILE__, __LINE__, __VA_ARGS__); th__soft_failures++; } } while (0)

static void key_of(uint8_t key[16], uint32_t seed) {
    for (int i = 0; i < 16; i++) key[i] = (uint8_t)(seed * 131u + (uint32_t)i * 17u + 1u);
}
static uint8_t g_data[4096];
static void data_of(uint32_t seed) {
    for (size_t i = 0; i < sizeof g_data; i++) g_data[i] = (uint8_t)(seed + i * 7u);
}
static int temps_in(const char *dir) {   // files whose name has ".tmp-" (a temporary file left behind)
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d))) n += strstr(e->d_name, ".tmp-") != NULL;
    closedir(d);
    return n;
}

static void t_lib_cache_spirv_roundtrip(void) {   // put, the layout, get verified; a second put changes nothing
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    uint8_t key[16];
    key_of(key, 1);
    data_of(1);
    CHECK_EQ(gfxhost__spirv_put(inst, key, g_data, sizeof g_data), 0);
    char path[GFXHOST_CACHE_PATH_MAX], dir[GFXHOST_CACHE_PATH_MAX], want[GFXHOST_CACHE_PATH_MAX];
    CHECK_EQ(gfxhost__spirv_path(inst, key, path, dir), 0);
    snprintf(want, sizeof want, "%s/v%u/spirv/%02x/%02x", e.root, GFXHOST_CACHE_FORMAT, key[0], key[0]);
    EXPECTF(strncmp(path, want, strlen(want)) == 0 && strlen(path) == strlen(want) + 30 + 4 &&
            !strcmp(path + strlen(path) - 4, ".spv"), "entry path %s (want %s<30 hex>.spv)", path, want);
    struct stat st;
    CHECK(stat(path, &st) == 0);
    EXPECT_EQ((uint64_t)st.st_size, 48u + sizeof g_data);
    EXPECT_EQ(temps_in(dir), 0);
    void *out = NULL;
    uint64_t len = 0;
    CHECK_EQ(gfxhost__spirv_get(inst, key, &out, &len), 0);
    EXPECT_EQ(len, sizeof g_data);
    EXPECT(out && memcmp(out, g_data, sizeof g_data) == 0);
    gfxhost__free(out);
    struct timespec m0 = st.st_mtim;
    CHECK_EQ(gfxhost__spirv_put(inst, key, g_data, sizeof g_data), 0);   // (immutable: already there)
    CHECK(stat(path, &st) == 0);
    EXPECT(st.st_mtim.tv_sec == m0.tv_sec && st.st_mtim.tv_nsec == m0.tv_nsec);
    uint8_t other[16];
    key_of(other, 2);
    EXPECT_EQ(gfxhost__spirv_get(inst, other, &out, &len), 1);   // absent
    EXPECT(out == NULL);
    EXPECT_EQ(inst->cache.io_errors, 0);
    b2_destroy(&e);
}

static void t_lib_cache_spirv_damaged(void) {   // a flipped byte, a short file and another key's entry: removed, absent
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    uint8_t key[16], other[16];
    key_of(key, 3), key_of(other, 4);
    data_of(3);
    char path[GFXHOST_CACHE_PATH_MAX], dir[GFXHOST_CACHE_PATH_MAX], opath[GFXHOST_CACHE_PATH_MAX], odir[GFXHOST_CACHE_PATH_MAX];
    CHECK_EQ(gfxhost__spirv_path(inst, key, path, dir), 0);
    CHECK_EQ(gfxhost__spirv_path(inst, other, opath, odir), 0);
    void *out = NULL;
    uint64_t len = 0;
    // a payload byte flipped on disk: the checksum
    CHECK_EQ(gfxhost__spirv_put(inst, key, g_data, sizeof g_data), 0);
    FILE *f = fopen(path, "r+b");
    CHECK(f != NULL);
    fseek(f, 48 + 100, SEEK_SET);
    fputc(g_data[100] ^ 0xff, f);
    fclose(f);
    EXPECT_EQ(gfxhost__spirv_get(inst, key, &out, &len), -1);
    EXPECT(access(path, F_OK) != 0);   // removed
    EXPECT_EQ(gfxhost__spirv_get(inst, key, &out, &len), 1);   // and absent: rebuilt next
    EXPECT_EQ(inst->cache.io_errors, 1);
    // a short file: its size
    CHECK_EQ(gfxhost__spirv_put(inst, key, g_data, sizeof g_data), 0);
    CHECK(truncate(path, 40) == 0);
    EXPECT_EQ(gfxhost__spirv_get(inst, key, &out, &len), -1);
    EXPECT_EQ(inst->cache.io_errors, 2);
    // another key's entry under this name: the stored key
    CHECK_EQ(gfxhost__spirv_put(inst, key, g_data, sizeof g_data), 0);
    CHECK(gfxhost__mkdir_p(odir) == 0);
    CHECK(rename(path, opath) == 0);
    EXPECT_EQ(gfxhost__spirv_get(inst, other, &out, &len), -1);
    EXPECT(access(opath, F_OK) != 0);
    EXPECT_EQ(inst->cache.io_errors, 3);
    EXPECT(out == NULL);
    b2_destroy(&e);
}

static void t_lib_cache_spirv_faults(void) {   // CACHE_WRITE, DISK_FULL: no entry, no temp file; CACHE_CORRUPT on read
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    static GfxhostFault f[3] = {
        { .size = sizeof(GfxhostFault), .point = GFXHOST_FAULT_CACHE_WRITE, .after_n = 0, .count = 1 },
        { .size = sizeof(GfxhostFault), .point = GFXHOST_FAULT_DISK_FULL, .after_n = 0, .count = 1, .arg = 100 },
        { .size = sizeof(GfxhostFault), .point = GFXHOST_FAULT_CACHE_CORRUPT, .after_n = 0, .count = 1, .arg = 70 },
    };
    e.test.faults = f;
    e.test.fault_count = 3;
    GfxhostInstance *inst = b2_create(&e);
    uint8_t key[16];
    key_of(key, 5);
    data_of(5);
    char path[GFXHOST_CACHE_PATH_MAX], dir[GFXHOST_CACHE_PATH_MAX];
    CHECK_EQ(gfxhost__spirv_path(inst, key, path, dir), 0);
    EXPECT_EQ(gfxhost__spirv_put(inst, key, g_data, sizeof g_data), -1);   // EIO
    EXPECT(access(path, F_OK) != 0);
    EXPECT_EQ(temps_in(dir), 0);
    EXPECT_EQ(gfxhost__spirv_put(inst, key, g_data, sizeof g_data), -1);   // ENOSPC after 100 bytes (the failed put never reached it)
    EXPECT(access(path, F_OK) != 0);
    EXPECT_EQ(temps_in(dir), 0);
    EXPECT_EQ(inst->cache.io_errors, 2);
    CHECK_EQ(gfxhost__spirv_put(inst, key, g_data, sizeof g_data), 0);   // the faults are spent
    void *out = NULL;
    uint64_t len = 0;
    EXPECT_EQ(gfxhost__spirv_get(inst, key, &out, &len), -1);   // one bit flipped on the read: removed
    EXPECT_EQ(gfxhost__spirv_get(inst, key, &out, &len), 1);
    b2_destroy(&e);
}

// A kill point stops the process (exit 86): after the temp write the entry is not there (a temp file is, until
// something cleans it: cache_stress); after the rename it is there, whole
static int put_killed(const char *root, uint32_t which, uint8_t key[16]) {
    fflush(stdout), fflush(stderr);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        th__marker_fd = -1;
        B2Env e;
        b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
        snprintf(e.root, sizeof e.root, "%s", root);
        static GfxhostFault k = { .size = sizeof(GfxhostFault), .point = GFXHOST_FAULT_KILL, .count = 1 };
        k.arg = which;
        e.test.faults = &k;
        e.test.fault_count = 1;
        GfxhostInstance *inst = b2_create(&e);
        data_of(6);
        gfxhost__spirv_put(inst, key, g_data, sizeof g_data);
        _exit(0);   // (not reached when the kill point fires)
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
static void t_lib_cache_spirv_kill_points(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    uint8_t k1[16], k2[16];
    key_of(k1, 7), key_of(k2, 8);
    EXPECT_EQ(put_killed(e.root, GFXHOST_KILL_AFTER_TEMP_WRITE, k1), GFXHOST_KILL_EXIT_CODE);
    EXPECT_EQ(put_killed(e.root, GFXHOST_KILL_AFTER_RENAME, k2), GFXHOST_KILL_EXIT_CODE);
    GfxhostInstance *inst = b2_create(&e);
    char path[GFXHOST_CACHE_PATH_MAX], dir[GFXHOST_CACHE_PATH_MAX];
    CHECK_EQ(gfxhost__spirv_path(inst, k1, path, dir), 0);
    EXPECT(access(path, F_OK) != 0);   // killed before its rename: not saved
    EXPECT_EQ(temps_in(dir), 1);
    void *out = NULL;
    uint64_t len = 0;
    data_of(6);
    CHECK_EQ(gfxhost__spirv_get(inst, k2, &out, &len), 0);   // killed after: saved, whole
    EXPECT(len == sizeof g_data && memcmp(out, g_data, sizeof g_data) == 0);
    gfxhost__free(out);
    uint64_t reached = 0, fired = 0;
    CHECK_RES(gfxhost_test_fault_counts(inst, GFXHOST_FAULT_KILL, &reached, &fired), GFXHOST_OK);
    EXPECT_EQ(fired, 0);   // (no kill entry in this instance's table)
    b2_destroy(&e);
}

// ---- the pipeline cache per (driver, game id) (src/api/pcache_store.c, D32). lavapipe keeps nothing in a
// VkPipelineCache (its data is the 32-byte header whatever is built: t_lib_cache_pcache_lavapipe_empty), so these
// runs give their data through the store's test codec (inst->pct: 16-byte records, a merge is their union).
static void id_of(B2Env *e, uint8_t id) {
    e->cfg.game_id_len = 1;
    e->cfg.game_id[0] = id;
}
static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}
static void rec_of(uint8_t r[16], uint32_t seed) {
    for (int i = 0; i < 16; i++) r[i] = (uint8_t)(seed >> (8 * (i & 3))) ^ (uint8_t)(i * 29u);
}
// this run's pipelines: seeds [from, to)
static void pct_set(GfxhostInstance *inst, uint32_t from, uint32_t to) {
    free(inst->pct);
    inst->pct_len = (size_t)(to - from) * 16;
    inst->pct = malloc(inst->pct_len ? inst->pct_len : 1);
    for (uint32_t s = from; s < to; s++) rec_of(inst->pct + (s - from) * 16, s);
    inst->pct_on = 1;
}
// a pipeline file's payload after its header verifies (magic NHPC, length, checksum): its length, -1 if it doesn't
static uint8_t g_pf[1u << 20];
static long long pfile_payload(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(g_pf, 1, sizeof g_pf, f);
    fclose(f);
    uint32_t magic;
    uint64_t len, check;
    if (n < 64) return -1;
    memcpy(&magic, g_pf, 4), memcpy(&len, g_pf + 8, 8), memcpy(&check, g_pf + 16, 8);
    if (magic != 0x4350484eu || len != n - 64 || XXH3_64bits(g_pf + 64, (size_t)len) != check) return -1;
    return (long long)len;
}
static int pfile_has(const char *path, uint32_t from, uint32_t to) {   // every seed's record is in the file
    long long n = pfile_payload(path);
    if (n < 0) return 0;
    for (uint32_t s = from; s < to; s++) {
        uint8_t r[16];
        rec_of(r, s);
        int found = 0;
        for (long long i = 0; i + 16 <= n && !found; i += 16) found = !memcmp(g_pf + 64 + i, r, 16);
        if (!found) return 0;
    }
    return 1;
}
static uint64_t ino_of(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (uint64_t)st.st_ino : 0;
}
static int lock_free(const GfxhostInstance *inst) {   // nobody holds pipelines-<id>.lock
    char lp[GFXHOST_CACHE_PATH_MAX + 8];
    if (gfxhost__pcache_lock_path(inst, lp, sizeof lp)) return 0;
    int fd = open(lp, O_RDWR | O_CLOEXEC);
    if (fd < 0) return 1;
    int ok = flock(fd, LOCK_EX | LOCK_NB) == 0;
    close(fd);
    return ok;
}
// one run of a game in a child (no instance may be live in this process): create, seeds [from, to) as its
// pipelines, destroy; exit 0, or 86 at the kill point which (0: none). go: a pipe the child waits on first (-1: none)
static void child_run(const char *root, uint8_t id, uint32_t from, uint32_t to, uint32_t which, int go) {
    if (go >= 0) {
        char c;
        if (read(go, &c, 1) != 1) _exit(5);
    }
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    rmdir(e.root);
    snprintf(e.root, sizeof e.root, "%s", root);
    id_of(&e, id);
    GfxhostFault f = { .size = sizeof f, .point = GFXHOST_FAULT_KILL, .arg = which, .count = 1 };
    if (which) e.test.faults = &f, e.test.fault_count = 1;
    GfxhostInstance *inst = NULL;
    if (gfxhost_create(&e.cfg, &inst) != GFXHOST_OK) _exit(2);
    pct_set(inst, from, to);
    _exit(gfxhost_destroy(inst, 0, 0) == GFXHOST_OK ? 0 : 4);
}
static int run_child(const char *root, uint8_t id, uint32_t from, uint32_t to, uint32_t which) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) child_run(root, id, from, to, which, -1);
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void t_lib_cache_pcache_lavapipe_empty(void) {   // why the codec: lavapipe's cache data is its header only
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    id_of(&e, 9);
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst->pcache != VK_NULL_HANDLE);
    size_t empty = pcb_size(inst->vk.dev, inst->pcache);
    for (uint32_t s = 1; s <= 3; s++) CHECK_EQ(pcb_build(inst->vk.dev, inst->pcache, s), VK_SUCCESS);
    size_t built = pcb_size(inst->vk.dev, inst->pcache);
    if (built > empty) fprintf(stderr, "    note: " "this driver keeps pipelines in a VkPipelineCache (%zu -> %zu bytes)\n", empty, built);
    char file[GFXHOST_CACHE_PATH_MAX];
    snprintf(file, sizeof file, "%s", inst->cache.pipeline_file);
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e.inst = NULL;
    // nothing new since the load (an empty cache): no file; else the driver's data, verified
    if (built == empty) EXPECT(access(file, F_OK) != 0);
    else EXPECT_EQ(pfile_payload(file), (long long)built);
    b2_destroy(&e);
}

static void t_lib_cache_pcache_save_load(void) {   // destroy saves the file; a save with nothing new writes nothing
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    id_of(&e, 1);
    GfxhostInstance *inst = b2_create(&e);
    char file[GFXHOST_CACHE_PATH_MAX];
    snprintf(file, sizeof file, "%s", inst->cache.pipeline_file);
    EXPECT(strstr(file, "/pipelines-id-01.bin") != NULL);
    pct_set(inst, 1, 4);
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e.inst = NULL;
    EXPECT_EQ(pfile_payload(file), 48);
    EXPECT(pfile_has(file, 1, 4));
    uint64_t ino = ino_of(file);
    inst = b2_create(&e);
    void *d = NULL;
    size_t dl = 0;
    EXPECT_EQ(gfxhost__pcache_read(inst, file, &d, &dl, 0), 0);
    EXPECT_EQ(dl, 48);
    free(d);
    pct_set(inst, 1, 4);   // the same pipelines: the merge changes nothing, so the file is rewritten the same
    inst->pc_saved = 0;
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e.inst = NULL;
    EXPECT_EQ(pfile_payload(file), 48);
    EXPECT(ino_of(file) != ino);
    ino = ino_of(file);
    inst = b2_create(&e);   // and an instance with no new pipeline writes nothing at all
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e.inst = NULL;
    EXPECT_EQ(ino_of(file), ino);
    EXPECT_EQ(temps_in(e.root), 0);
    b2_rmrf(e.root);
}

static void t_lib_cache_pcache_merge(void) {   // a save merges what another process saved meanwhile
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    id_of(&e, 2);
    int go[2];
    CHECK(pipe(go) == 0);
    pid_t pid = fork();   // (before this process has an instance: the child makes its own)
    CHECK(pid >= 0);
    if (pid == 0) child_run(e.root, 2, 10, 13, 0, go[0]);
    GfxhostInstance *inst = b2_create(&e);   // (the file is absent: loads nothing)
    char file[GFXHOST_CACHE_PATH_MAX];
    snprintf(file, sizeof file, "%s", inst->cache.pipeline_file);
    pct_set(inst, 1, 3);
    CHECK(write(go[1], "g", 1) == 1);   // the other process of this game saves first
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    EXPECT(pfile_has(file, 10, 13));
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e.inst = NULL;
    EXPECT(pfile_has(file, 10, 13));   // both keep their entries
    EXPECT(pfile_has(file, 1, 3));
    EXPECT_EQ(pfile_payload(file), 5 * 16);
    close(go[0]), close(go[1]);
    b2_rmrf(e.root);
}

static void t_lib_cache_pcache_kills(void) {   // the kill points: a save killed before its rename leaves the file
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    id_of(&e, 3);
    CHECK_EQ(run_child(e.root, 3, 1, 3, 0), 0);
    GfxhostInstance *inst = b2_create(&e);
    char file[GFXHOST_CACHE_PATH_MAX];
    snprintf(file, sizeof file, "%s", inst->cache.pipeline_file);
    CHECK_RES(gfxhost_destroy(inst, GFXHOST_DESTROY_NO_SAVE, 0), GFXHOST_OK);
    e.inst = NULL;
    uint64_t ino = ino_of(file);
    CHECK(pfile_has(file, 1, 3));
    EXPECT_EQ(run_child(e.root, 3, 20, 23, GFXHOST_KILL_MID_MERGE), GFXHOST_KILL_EXIT_CODE);
    EXPECT_EQ(run_child(e.root, 3, 30, 33, GFXHOST_KILL_IN_DESTROY), GFXHOST_KILL_EXIT_CODE);
    EXPECT_EQ(run_child(e.root, 3, 40, 43, GFXHOST_KILL_AFTER_TEMP_WRITE), GFXHOST_KILL_EXIT_CODE);
    EXPECT_EQ(ino_of(file), ino);
    EXPECT_EQ(pfile_payload(file), 32);   // the previous complete file
    EXPECT_EQ(run_child(e.root, 3, 50, 53, GFXHOST_KILL_AFTER_RENAME), GFXHOST_KILL_EXIT_CODE);
    EXPECT(pfile_has(file, 1, 3) && pfile_has(file, 50, 53));   // renamed before the kill: saved
    EXPECT(!pfile_has(file, 20, 21) && !pfile_has(file, 40, 41));
    inst = b2_create(&e);
    EXPECT(lock_free(inst));   // a killed process holds nothing
    b2_destroy(&e);
    b2_rmrf(e.root);
}

static void t_lib_cache_pcache_damaged(void) {   // a damaged file is not used, counted, and replaced at the save
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    id_of(&e, 4);
    GfxhostInstance *inst = b2_create(&e);
    char file[GFXHOST_CACHE_PATH_MAX];
    snprintf(file, sizeof file, "%s", inst->cache.pipeline_file);
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e.inst = NULL;
    FILE *f = fopen(file, "wb");
    CHECK(f);
    fwrite("not a pipeline cache file, long enough for a header ......................", 1, 72, f);
    fclose(f);
    inst = b2_create(&e);
    GfxhostCacheState cs = { .size = sizeof cs };
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    EXPECT_EQ(cs.io_errors, 1);
    EXPECT(access(file, F_OK) == 0);   // (create writes nothing)
    pct_set(inst, 5, 6);
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e.inst = NULL;
    EXPECT_EQ(pfile_payload(file), 16);
    b2_rmrf(e.root);
}

static void t_lib_cache_private(void) {   // GFXHOST_CACHE_PRIVATE=<dir>: that folder is the root
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char priv[300];
    snprintf(priv, sizeof priv, "%s/own", e.root);
    GfxhostSetting s = { .size = sizeof s, .key = "GFXHOST_CACHE_PRIVATE", .value = priv };
    e.cfg.settings = &s;
    e.cfg.setting_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostCacheState cs = { .size = sizeof cs };
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    EXPECTF(strncmp(cs.pipeline_file, priv, strlen(priv)) == 0, "pipeline file %s not under %s", cs.pipeline_file, priv);
    b2_destroy(&e);
}

// ---- the size cap (src/api/prune.c, D33)
static void cap_mb(B2Env *e, GfxhostSetting *s, const char *mb) {
    *s = (GfxhostSetting){ .size = sizeof *s, .key = "GFXHOST_CACHE_MAX_MB", .value = mb };
    e->cfg.settings = s;
    e->cfg.setting_count = 1;
}
static void age(const char *path, int64_t secs_ago) {
    struct timespec t[2];
    clock_gettime(CLOCK_REALTIME, &t[0]);
    t[0].tv_sec -= secs_ago;
    t[1] = t[0];
    CHECK(utimensat(AT_FDCWD, path, t, 0) == 0);
}
static uint64_t index_total(const char *root) {
    char p[400];
    snprintf(p, sizeof p, "%s/v%u/size", root, GFXHOST_CACHE_FORMAT);
    FILE *f = fopen(p, "r");
    unsigned long long v = UINT64_MAX;
    if (f) {
        if (fscanf(f, "gfxhost-size 1 %llu", &v) != 1) v = UINT64_MAX;
        fclose(f);
    }
    return v;
}
static uint8_t g_big[256u << 10];

static void t_lib_cache_prune_lru(void) {   // over the cap: oldest files first, down to 3/4 of it; the index
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting s;
    cap_mb(&e, &s, "1");
    GfxhostInstance *inst = b2_create(&e);
    char path[8][GFXHOST_CACHE_PATH_MAX], dir[GFXHOST_CACHE_PATH_MAX];
    for (uint32_t i = 0; i < 8; i++) {   // 8 x 256 KB = 2 MB; entry i is (8 - i) hours old
        uint8_t k[16];
        key_of(k, 100 + i);
        memset(g_big, (int)i, sizeof g_big);
        CHECK_EQ(gfxhost__spirv_put(inst, k, g_big, sizeof g_big), 0);
        CHECK_EQ(gfxhost__spirv_path(inst, k, path[i], dir), 0);
        age(path[i], (8 - (int64_t)i) * 3600);
    }
    uint64_t kept = gfxhost__cache_prune(inst, 0);
    EXPECTF(kept <= (3u << 20) / 4, "kept %llu bytes over 3/4 of a 1 MB cap", (unsigned long long)kept);
    EXPECT(access(path[0], F_OK) != 0 && access(path[1], F_OK) != 0);   // the oldest went first
    EXPECT(access(path[7], F_OK) == 0 && access(path[6], F_OK) == 0);   // the newest stay
    EXPECT_EQ(index_total(e.root), kept);
    // a use marks an old entry, so it outlives younger unused ones
    uint8_t k[16];
    key_of(k, 106);
    age(path[6], 2 * 86400);   // (marked at most daily: make its mark old)
    void *out = NULL;
    uint64_t len = 0;
    CHECK_EQ(gfxhost__spirv_get(inst, k, &out, &len), 0);
    gfxhost__free(out);
    struct stat st;
    CHECK(stat(path[6], &st) == 0);
    EXPECT(time(NULL) - st.st_mtime < 60);
    b2_destroy(&e);
}

static void t_lib_cache_prune_per_game(void) {   // pruning one game's pipeline file leaves the other's (F4.9)
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    id_of(&e, 7);
    GfxhostInstance *inst = b2_create(&e);
    char a[GFXHOST_CACHE_PATH_MAX], b[GFXHOST_CACHE_PATH_MAX];
    snprintf(a, sizeof a, "%s", inst->cache.pipeline_file);
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e.inst = NULL;
    CHECK(strstr(a, "pipelines-id-07.bin"));
    snprintf(b, sizeof b, "%.*spipelines-id-08.bin", (int)(strstr(a, "pipelines-id-07.bin") - a), a);
    for (int g = 0; g < 2; g++) {   // two games files, 600 KB each (with valid headers), A used long ago
        FILE *f = fopen(g ? b : a, "wb");
        CHECK(f);
        static uint8_t big[600u << 10];
        memset(big, g ? 'b' : 'a', sizeof big);
        uint8_t h[64] = { 'N', 'H', 'P', 'C', GFXHOST_CACHE_FORMAT };
        uint64_t len = sizeof big, ck = XXH3_64bits(big, sizeof big);
        memcpy(h + 8, &len, 8), memcpy(h + 16, &ck, 8);
        fwrite(h, 1, 64, f), fwrite(big, 1, sizeof big, f);
        fclose(f);
        age(g ? b : a, g ? 60 : 10 * 86400);
    }
    id_of(&e, 9);   // a third game prunes (its own file is never a candidate)
    GfxhostSetting s;
    cap_mb(&e, &s, "1");
    inst = b2_create(&e);
    gfxhost__cache_prune(inst, 0);
    EXPECT(access(a, F_OK) != 0);
    EXPECT(access(b, F_OK) == 0);
    EXPECT(pfile_payload(b) == 600 << 10);
    b2_destroy(&e);
    b2_rmrf(e.root);
}

static void t_lib_cache_prune_stale_temps(void) {   // a temp file of a process that ended is removed; a live one stays
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    pid_t dead = fork();
    CHECK(dead >= 0);
    if (dead == 0) _exit(0);
    CHECK(waitpid(dead, NULL, 0) == dead);
    uint8_t k[16];
    key_of(k, 200);
    char path[GFXHOST_CACHE_PATH_MAX], dir[GFXHOST_CACHE_PATH_MAX], t1[GFXHOST_CACHE_PATH_MAX + 64],
        t2[GFXHOST_CACHE_PATH_MAX + 64];
    CHECK_EQ(gfxhost__spirv_put(inst, k, g_data, sizeof g_data), 0);
    CHECK_EQ(gfxhost__spirv_path(inst, k, path, dir), 0);
    snprintf(t1, sizeof t1, "%s.tmp-%ld-0", path, (long)dead);
    snprintf(t2, sizeof t2, "%s.tmp-%ld-0", path, (long)getpid());
    fclose(fopen(t1, "w")), fclose(fopen(t2, "w"));
    gfxhost__cache_prune(inst, 0);
    EXPECT(access(t1, F_OK) != 0);
    EXPECT(access(t2, F_OK) == 0);
    EXPECT(access(path, F_OK) == 0);   // (under the cap: no entry removed)
    unlink(t2);
    b2_destroy(&e);
}

static void t_lib_cache_index_at_destroy(void) {   // destroy adds this run's writes to the index; over the cap it prunes
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);   // (no index yet: a scan writes it)
    e.inst = NULL;
    EXPECT_EQ(index_total(e.root), 0);
    inst = b2_create(&e);
    uint8_t k[16];
    key_of(k, 300);
    CHECK_EQ(gfxhost__spirv_put(inst, k, g_data, sizeof g_data), 0);
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e.inst = NULL;
    EXPECT_EQ(index_total(e.root), sizeof g_data + 48);
    GfxhostSetting s;
    cap_mb(&e, &s, "1");
    inst = b2_create(&e);
    for (uint32_t i = 0; i < 6; i++) {
        key_of(k, 310 + i);
        CHECK_EQ(gfxhost__spirv_put(inst, k, g_big, sizeof g_big), 0);
    }
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);   // 1.5 MB: over the cap, so it pruned
    e.inst = NULL;
    uint64_t t = index_total(e.root);
    EXPECTF(t <= (3u << 20) / 4, "the index says %llu bytes after the prune", (unsigned long long)t);
    b2_rmrf(e.root);
}

static void t_lib_cache_io_thread_saves(void) {   // D34: the periodic save on the I/O thread, which then ends
    B2Env e;
    b2_env_init(&e, B2_KEEP_DIR);   // (worker threads: the I/O thread may start)
    id_of(&e, 8);
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst->io_on);
    char file[GFXHOST_CACHE_PATH_MAX];
    snprintf(file, sizeof file, "%s", inst->cache.pipeline_file);
    pct_set(inst, 1, 4);
    gfxhost__io_kick(inst, GFXHOST__IO_PCACHE);
    int seen = 0;
    for (int i = 0; i < 300 && !seen; i++) {
        seen = pfile_has(file, 1, 4);
        if (!seen) usleep(10000);
    }
    EXPECT(seen);
    GfxhostThreadInfo io;
    for (int i = 0; i < 300 && gfxhost__io_info(inst, &io); i++) usleep(10000);
    EXPECT(!gfxhost__io_info(inst, &io));   // idle: ended
    EXPECT_EQ(inst->io_starts, 1);
    uint64_t ino = ino_of(file);
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);   // nothing new since: nothing written
    e.inst = NULL;
    EXPECT_EQ(ino_of(file), ino);
    b2_rmrf(e.root);
}

// (the FAST tests are last: a FAST destroy leaves the device to the process's exit, so the end check is off)
static void t_lib_cache_fast_destroy_lock_held(void) {   // F5.10: the lock wait counts against FAST's limit
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    id_of(&e, 5);
    GfxhostInstance *inst = b2_create(&e);
    pct_set(inst, 1, 2);
    char lp[GFXHOST_CACHE_PATH_MAX + 8], file[GFXHOST_CACHE_PATH_MAX];
    snprintf(file, sizeof file, "%s", inst->cache.pipeline_file);
    CHECK_EQ(gfxhost__pcache_lock_path(inst, lp, sizeof lp), 0);
    int fd = open(lp, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    CHECK(fd >= 0 && flock(fd, LOCK_EX) == 0);   // another process mid-merge
    unsigned warns = b2_log_count[GFXHOST_LOG_WARN];
    uint64_t t0 = mono_ms();
    GfxhostResult r = gfxhost_destroy(inst, GFXHOST_DESTROY_FAST, 50);
    uint64_t took = mono_ms() - t0;
    e.inst = NULL;
    EXPECT_RES(r, GFXHOST_E_TIMEOUT);
    EXPECT(strstr(b2_err_text(NULL), "pipeline cache") != NULL);
    EXPECTF(took < 50 + 150, "FAST destroy with a 50 ms limit took %llu ms", (unsigned long long)took);
    EXPECT(b2_log_count[GFXHOST_LOG_WARN] > warns);   // the dropped save is logged
    EXPECT(access(file, F_OK) != 0);
    close(fd);
    b2_destroy(&e);
    b2_no_end_check = 1;
}

static void t_lib_cache_fast_destroy_1gb(void) {   // F5.10: a FAST destroy on a 1 GB cache returns within its limit
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    id_of(&e, 6);
    GfxhostInstance *inst = b2_create(&e);
    pct_set(inst, 1, 2);
    // this game's pipeline file at 1 GB (sparse): the merge has to reload it first
    int fd = open(inst->cache.pipeline_file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0);
    uint8_t h[64] = { 'N', 'H', 'P', 'C', GFXHOST_CACHE_FORMAT };
    uint64_t len = (1ull << 30) - 64;
    memcpy(h + 8, &len, 8);
    CHECK(write(fd, h, sizeof h) == (ssize_t)sizeof h && ftruncate(fd, 1ll << 30) == 0);
    close(fd);
    char file[GFXHOST_CACHE_PATH_MAX];
    snprintf(file, sizeof file, "%s", inst->cache.pipeline_file);
    uint64_t ino = ino_of(file);
    uint64_t t0 = mono_ms();
    GfxhostResult r = gfxhost_destroy(inst, GFXHOST_DESTROY_FAST, 100);
    uint64_t took = mono_ms() - t0;
    e.inst = NULL;
    EXPECTF(r == GFXHOST_E_TIMEOUT || r == GFXHOST_OK, "FAST destroy: %s", b2_code_name(r));
    EXPECTF(took < 100 + 150, "FAST destroy on a 1 GB cache with a 100 ms limit took %llu ms", (unsigned long long)took);
    if (r == GFXHOST_E_TIMEOUT) EXPECT_EQ(ino_of(file), ino);   // dropped: the file as it was
    b2_destroy(&e);
    b2_no_end_check = 1;
}

static const th_case cases[] = {
    TH_CASE(t_lib_cache_pcache_lavapipe_empty, "F4.9 the driver's pipeline cache data; D32"),
    TH_CASE(t_lib_cache_pcache_save_load, "F4.9 pipeline cache per (driver, game id); D32"),
    TH_CASE(t_lib_cache_pcache_merge, "F4.9 merged under flock: both processes keep their entries; D32"),
    TH_CASE(t_lib_cache_pcache_kills, "CONTRACTS §4 KILL_MID_MERGE, KILL_IN_DESTROY, temp / rename; D32"),
    TH_CASE(t_lib_cache_pcache_damaged, "F4.9 a damaged file is never used; D32"),
    TH_CASE(t_lib_cache_private, " GFXHOST_CACHE_PRIVATE; D32"),
    TH_CASE(t_lib_cache_spirv_roundtrip, "F4.9 SPIR-V entries; layout, atomic writes; D30"),
    TH_CASE(t_lib_cache_spirv_damaged, "F4.9 128-bit keys verified on read; D30"),
    TH_CASE(t_lib_cache_spirv_faults, "CONTRACTS §4 CACHE_WRITE, DISK_FULL, CACHE_CORRUPT; D30"),
    TH_CASE(t_lib_cache_spirv_kill_points, "CONTRACTS §4 GFXHOST_KILL_AFTER_TEMP_WRITE / _AFTER_RENAME; D30"),
    TH_CASE(t_lib_cache_prune_lru, "F4.9 size cap, pseudo-LRU per file (no atime); CONTRACTS §6; D33"),
    TH_CASE(t_lib_cache_prune_per_game, "F4.9 pruning one game's file leaves the other's; D33"),
    TH_CASE(t_lib_cache_prune_stale_temps, "F4.9 no temporary file remains; D33"),
    TH_CASE(t_lib_cache_index_at_destroy, " the size index; D33"),
    TH_CASE(t_lib_cache_io_thread_saves, "CONTRACTS §1.8 EV_THREAD's thread; D34"),
    TH_CASE(t_lib_cache_fast_destroy_lock_held, "F5.10 FAST limit, E_TIMEOUT, dropped save logged; D32 (last: leaves the device)"),
    TH_CASE(t_lib_cache_fast_destroy_1gb, "F5.10 FAST destroy on a 1 GB cache; D32 (last: leaves the device)"),
};
TH_MAIN(cases)
